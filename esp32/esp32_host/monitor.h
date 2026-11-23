/**************************************************************************
monitor.h - a live rolling trace of V and I, with a manual setpoint
SPDX-License-Identifier: MIT

WHAT THIS IS FOR.  Every other mode here is a PLAN: declare it, gate it, run
it, store it.  That is right for a measurement and wrong for the thing you do
first - put a part on the bench, apply something, and watch what it does.
Until now the only way to apply a setpoint at all was to start a sweep, which
means declaring a grid and a power ceiling to look at one operating point.

NOTHING IT RECORDS IS A RUN.  The ring is in RAM, it is overwritten
continuously, and it is never written to flash.  That is deliberate and not a
shortcoming: a trace with no plan behind it has no gates, no declared power
ceiling, no ordering policy and no anchors, so storing it beside real runs
would put a file in /runs that looks like a measurement and is not.  What it
is good for is seeing; what a result needs is a plan.

IT YIELDS TO THE SEQUENCER, ALWAYS.  A sweep owns the outputs from ARM to
DONE.  While one runs this refuses to change a setpoint and stops driving the
link itself - the sweep is already reading every converter far more carefully
than this would, so a second reader would only add I2C traffic and skew its
timing.  Yielding is checked on every pass rather than latched at start,
because a sweep can begin while this is live.

TWO MODES, AND ONLY ONE OF THEM IS WHAT IT LOOKS LIKE.

  * FORCE V is literal.  The channel is a voltage source; it is told a
    voltage and a compliance limit, and it holds that voltage until the
    current would exceed the limit.
  * FORCE I IS NOT A CURRENT SOURCE.  The LT1970A cannot be told a current.
    What happens instead is that the voltage is parked at a rail far past
    where the DUT will sit, and the COMPLIANCE LIMIT becomes the operating
    point.  The current is then the set value only while the part is actually
    limiting.

That second mode's honest failure is the important one.  If the DUT never
draws enough to reach the limit, the output simply sits at the rail and the
current is whatever the DUT passes at the rail voltage - which may be nothing
like the number in the box.  THE ONE TEST THAT DETECTS IT is whether the
measured voltage is still near the commanded rail: if it is, the limit was
never reached and the "set current" is fiction.  So every sample carries
whether it was in compliance, and the reported mode says `force_i (NOT in
compliance)` rather than quietly showing the number that was typed in.
 **************************************************************************/
#pragma once

#include <Arduino.h>
#include "link.h"
#include "sweep.h"

// About 0.45 s per group read, so this is a little over seven minutes of
// history.  20 bytes a sample, ~20 kB, against ~220 kB free - affordable, and
// the ceiling is RAM rather than a guess about what anyone wants to see.
#define MON_CAP        1024

// How far from the commanded rail the output has to sit before force-I mode
// will claim the current is the set one.  The same 50 mV the plan's
// compliance rule uses, for the same reason and deliberately not a second
// number that could drift away from it.
#define MON_COMPLY_V   0.050f

#define MON_MODE_V     0
#define MON_MODE_I     1

typedef struct {
  uint32_t t_ms;
  float    v, i;          // the driven channel
  float    v2, i2;        // the return channel, which must mirror it
} MonSample;

static MonSample gMonRing[MON_CAP];
static uint16_t  gMonHead  = 0;      // next write index
static uint32_t  gMonSeq   = 0;      // total ever written; the ring's clock
static bool      gMonOn    = false;
static uint8_t   gMonSlot  = 0;      // driven
static uint8_t   gMonRet   = 1;      // held at 0 V
static uint8_t   gMonMode  = MON_MODE_V;
static float     gMonV     = 0.0f;   // commanded volts (the rail, in force-I)
static float     gMonIlim  = 0.001f;
static uint32_t  gMonWinS  = 60;     // what the caller asked to keep
static uint32_t  gMonDue   = 0;
static bool      gMonWait  = false;  // a group read is outstanding
static uint32_t  gMonPerMs = 0;      // measured, not assumed
static uint32_t  gMonLastMs = 0;
static bool      gMonComply = false;

static void monReset(void) {
  gMonHead = 0;
  gMonSeq  = 0;
  gMonWait = false;
}

// Stop driving and let go of the outputs.  Called on `off`, and on any
// refusal to continue - a monitor that stops sampling while leaving a
// setpoint applied would leave the DUT biased with nothing watching it, which
// is the one thing this file must not do.
static void monStop(void) {
  if (gMonOn) {
    linkEnable(gMonSlot, false);
    linkEnable(gMonRet, false);
    linkSetpoint(gMonSlot, 0.0f, gMonIlim, gMonIlim);
    linkSetpoint(gMonRet, 0.0f, gMonIlim, gMonIlim);
  }
  gMonOn = false;
  gMonWait = false;
}

static bool monOn(void) { return gMonOn; }

// Apply a setpoint.  Returns false and leaves everything alone if the
// sequencer owns the outputs; the caller turns that into a 409.
static bool monSet(bool on, uint8_t slot, uint8_t ret, uint8_t mode,
                   float v, float ilim, uint32_t winS) {
  if (seqRunning()) return false;

  if (!on) { monStop(); return true; }

  const bool moved = (slot != gMonSlot) || (ret != gMonRet) || !gMonOn;

  gMonSlot = slot;
  gMonRet  = ret;
  gMonMode = mode;
  gMonV    = v;
  gMonIlim = ilim;
  gMonWinS = winS;

  // A CHANGED SETPOINT DOES NOT CLEAR THE RING.  Watching the trace step is
  // most of the point of having one, and a buffer that emptied on every edit
  // would destroy the comparison being made.  Moving to a different SLOT does
  // clear it, because then the samples before and after are of different
  // hardware and drawing them as one trace would be a lie.
  if (moved) monReset();

  // Limits before enable, and the return channel first, so there is no
  // instant where the driven side is live against an undriven return.
  linkSetpoint(gMonRet, 0.0f, gMonIlim, gMonIlim);
  linkSetpoint(gMonSlot, gMonV, gMonIlim, gMonIlim);
  linkEnable(gMonRet, true);
  linkEnable(gMonSlot, true);

  gMonOn  = true;
  gMonDue = millis();
  return true;
}

// Call every loop pass.  Never blocks: one group read is outstanding at a
// time and the reply is collected on a later pass, the same contract the
// sequencer works to.
static void monPump(void) {
  if (!gMonOn) return;

  // THE SEQUENCER WINS, CHECKED EVERY PASS.  A sweep can be started while
  // this is running, and two readers on one link would interleave group reads
  // and corrupt both.  Standing down also drops the setpoint, because the
  // sweep is about to apply its own and the two must not overlap.
  if (seqRunning()) { monStop(); return; }

  if (!linkUp()) { monStop(); return; }

  const uint32_t now = millis();

  if (gMonWait) {
    if (linkGroupPending()) {
      if (linkGroupTimedOut()) gMonWait = false;   // try again next pass
      return;
    }
    gMonWait = false;

    const LinkReading *a = linkReading(gMonSlot);
    const LinkReading *b = linkReading(gMonRet);
    if (a && a->valid) {
      MonSample *s = &gMonRing[gMonHead];
      s->t_ms = now;
      s->v  = a->volts;
      s->i  = a->amps;
      s->v2 = (b && b->valid) ? b->volts : NAN;
      s->i2 = (b && b->valid) ? b->amps  : NAN;

      // In compliance means the output has been PULLED OFF its commanded
      // voltage by the limit.  Still sitting at the command means the limit
      // was never reached - see the header on why that matters only in
      // force-I mode, where it decides whether the set current is real.
      gMonComply = fabsf(a->volts - gMonV) >= MON_COMPLY_V;

      if (gMonLastMs) gMonPerMs = now - gMonLastMs;
      gMonLastMs = now;

      gMonHead = (uint16_t)((gMonHead + 1) % MON_CAP);
      gMonSeq++;
    }
    gMonDue = now;      // straight into the next one; the converter paces us
    return;
  }

  if ((int32_t)(now - gMonDue) < 0) return;
  if (linkGroupPending()) return;

  const uint8_t mask = (uint8_t)((1u << gMonSlot) | (1u << gMonRet));
  if (linkReadGroup(mask)) gMonWait = true;
}

// How many samples the window asks for, bounded by what the ring holds.  The
// clamp is REPORTED rather than applied silently: a caller who asked for ten
// minutes and is being given seven needs to know which it got.
static uint16_t monWindowSamples(void) {
  if (!gMonPerMs) return MON_CAP;
  const uint32_t want = (gMonWinS * 1000UL) / gMonPerMs;
  return (want >= MON_CAP) ? MON_CAP : (uint16_t)(want ? want : 1);
}

static int monStateJson(char *b, size_t cap) {
  const uint16_t have = (gMonSeq < MON_CAP) ? (uint16_t)gMonSeq : MON_CAP;
  const uint16_t win  = monWindowSamples();
  return snprintf(b, cap,
      "{\"on\":%s,\"slot\":%u,\"ret\":%u,\"mode\":\"%s\",\"v\":%.6f,"
      "\"ilim\":%.6f,\"window_s\":%lu,\"period_ms\":%lu,\"cap\":%d,"
      "\"have\":%u,\"window_n\":%u,\"seq\":%lu,\"in_compliance\":%s,"
      "\"held_s\":%.1f,\"blocked\":%s}",
      gMonOn ? "true" : "false", gMonSlot, gMonRet,
      gMonMode == MON_MODE_I ? "force_i" : "force_v",
      (double)gMonV, (double)gMonIlim,
      (unsigned long)gMonWinS, (unsigned long)gMonPerMs, MON_CAP,
      have, win, (unsigned long)gMonSeq,
      gMonComply ? "true" : "false",
      gMonPerMs ? (double)(MON_CAP * gMonPerMs) / 1000.0 : 0.0,
      seqRunning() ? "true" : "false");
}

// Samples newer than `from`, oldest first, bounded by the window and by the
// buffer the caller gave us.  `from` is a SEQUENCE number rather than an
// index, so a client that fell behind past a wrap gets the oldest it can
// still have instead of a silently rotated window.
static int monSamplesJson(char *b, size_t cap, uint32_t from) {
  const uint16_t have = (gMonSeq < MON_CAP) ? (uint16_t)gMonSeq : MON_CAP;
  const uint16_t win  = monWindowSamples();
  uint16_t want = (win < have) ? win : have;

  uint32_t first = gMonSeq - want;         // sequence of the oldest to send
  if (from > first) {
    const uint32_t skip = from - first;
    if (skip >= want) want = 0; else { want -= (uint16_t)skip; first = from; }
  }

  int n = snprintf(b, cap, "{\"seq\":%lu,\"from\":%lu,\"s\":[",
                  (unsigned long)gMonSeq, (unsigned long)first);

  for (uint16_t k = 0; k < want; k++) {
    const uint32_t sq = first + k;
    const uint16_t ix =
        (uint16_t)((gMonHead + MON_CAP - (uint16_t)(gMonSeq - sq)) % MON_CAP);
    const MonSample *s = &gMonRing[ix];

    // Leave the row out rather than emit NaN: snprintf writes `nan`, which is
    // not JSON, and one of them blanks the whole chart at JSON.parse.
    const double v2 = isnan(s->v2) ? 0.0 : (double)s->v2;
    const double i2 = isnan(s->i2) ? 0.0 : (double)s->i2;

    const int w = snprintf(b + n, (n < (int)cap) ? cap - n : 0,
                           "%s[%lu,%.6f,%.9f,%.6f,%.9f]", k ? "," : "",
                           (unsigned long)s->t_ms, (double)s->v, (double)s->i,
                           v2, i2);
    if (w < 0 || n + w >= (int)cap - 4) break;   // room for the closing "]}"
    n += w;
  }

  n += snprintf(b + n, (n < (int)cap) ? cap - n : 0, "]}");
  return n;
}
