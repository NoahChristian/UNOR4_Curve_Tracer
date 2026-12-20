/**************************************************************************
thermlog.h - the temperature trend: six sensors, one slow ring
SPDX-License-Identifier: MIT

WHAT THIS IS FOR.  Drift, not noise, limits every multi-minute measurement
here, and a drift figure is only actionable when it can be attributed.  That
needs temperature as a TIME SERIES, not as a number on a page: a single
reading says nothing about whether anything is warming.

SO THIS IS A LOG FIRST AND A DISPLAY SECOND.  The ring below is the product;
the readout and the trend chart are views of it.

WHAT IS SAMPLED, and the units are deliberately mixed:

  * the four converter dies, AS CODES.  No degrees, because the conversion
    needs R0 - one code per converter at a known temperature - and both
    EEPROMs are blank.  A degree computed without it carries another unit's
    PTAT initial-value variation, which is why these four read 3.7 degC apart
    while sitting side by side.  A code is the measurement, and a RATIO of
    codes is already a temperature ratio, so a trend needs no calibration at
    all.  Repeatability measured 2026-11-24: 5-30 mK.
  * the host's own die, in degrees, because that sensor's core gives degrees
    and nothing else.  Quantized at about 1 degC - 30 to 200 times coarser
    than the converters, on a different board, with a radio on it.  Logged
    because a weak attributed signal beats none, not because it is good.

Do not plot them on one axis.  They are not the same quantity in the same
units at the same resolution, and a chart that implies they are would be the
most confident wrong thing on the page.

THE INTERLOCK, which is the only subtle part.  A Tm group costs about 550 ms
of link time, and the link has exactly one owner at a time.  So this sampler
stands down whenever the sequencer is running - a sweep owns the link, and a
sweep's temperatures belong at its anchors, in its own record, not in this
ring - and it never opens a group while one is already open.  It is pumped
AFTER monPump() for the same reason monPump() runs after seqPump(): so it
sees this pass's state rather than the previous one's.

It does NOT stand down for the monitor.  A live trace is exactly when
something is warming up, so the once-a-minute 550 ms hiccup is the cost of
the measurement being there at all; the trace already reports its own
sequence numbers, so a skipped sample is visible rather than silent.
 **************************************************************************/
#pragma once

#include <Arduino.h>
#include <math.h>
#include <string.h>

#include "link.h"
#include "dietemp.h"
// SELF-CONTAINED ON PURPOSE.  seqRunning() is the interlock below, and this
// header is included before sweep.h in esp32_host.ino - so relying on the
// sketch's include order would make this file compile or not depending on
// where someone puts it.  Both have include guards, so asking for what is
// actually used costs nothing.
#include "sweep.h"
// And monOn()/gMonMode, for the faster cadence while the live trace is up.
// THE DEPENDENCY RUNS ONE WAY: monitor.h mentions the thermometer only in
// prose and uses nothing from here, so this include cannot close a cycle.
#include "monitor.h"
#include "wave.h"

// Two hours at the default cadence.  9 kB of static RAM against 184 kB free;
// the trend is worth more than the bytes, and a ring that only covers minutes
// cannot show a thermal settle, which is the thing most worth seeing.
#define THERM_RING        120
#define THERM_PERIOD_MS   60000UL

// FASTER WHILE SOMEBODY IS WATCHING.  The live trace panel shows these
// numbers beside the volts and amps, and a reading that changes once a
// minute is not something to watch - it is something to come back to.  So
// while the monitor is running the ring samples four times as often.
//
// IT COSTS THE TRACE ONE SAMPLE EACH TIME.  A Tm group is about 550 ms and
// the link has one owner, so the V/I trace misses roughly one point in
// twenty at a 734 ms cadence.  That is the right trade for the mode that
// drives an output, because warming is exactly what that mode causes and
// a gap of one sample in a scrolling trace is invisible.
//
// It does NOT apply to the thermometer mode itself, which IS the trace and
// needs no second source; monPump() owns the link there and this sampler
// would only fight it for the same reading.
#define THERM_PERIOD_WATCH_MS  15000UL

// How long after asking before an unanswered group is written off.  Longer
// than LINK_TEMP_TMO_MS so the link's own timeout fires first and reports the
// reason; this is only the backstop against a group that never resolves
// either way.
#define THERM_WAIT_MS     4000UL

typedef struct {
  uint32_t at_ms;                      // host millis() at the sample
  float    host_c;                     // NAN if that sensor did not answer
  int32_t  vcode[LINK_MAX_SLOTS];
  int32_t  icode[LINK_MAX_SLOTS];
  uint16_t okmask;                     // bit 2s = V valid, bit 2s+1 = I valid
  uint8_t  slotmask;                   // which slots this sample asked for
  // The RA4M1 die sensor and its internal reference, raw 14-bit codes from
  // the same Tm group.  In every sample, not only the latest, because the
  // one that calibrates it is the FIRST after a cold power-up.
  int16_t  mcu_tcode, mcu_refcode;
  uint8_t  mcu_state;                  // bit 0 = an rm arrived, bit 1 = its check passed
} ThermSample;

static ThermSample gThermRing[THERM_RING];
static uint16_t    gThermHead  = 0;     // next slot to write
static uint16_t    gThermCount = 0;     // how many are populated, <= THERM_RING
static uint32_t    gThermLastMs = 0;    // when the last sample was STARTED
static uint8_t     gThermPending = 0;   // slotmask of a group in flight, or 0
static uint32_t    gThermSentMs = 0;
static uint32_t    gThermTaken = 0;     // samples appended, ever
static uint32_t    gThermLost  = 0;     // groups asked for and not answered

static inline uint16_t thermCount(void) { return gThermCount; }

// Oldest first, so i = 0 is the start of the trend and a chart can draw it in
// index order without reversing anything.
static const ThermSample *thermAt(uint16_t i) {
  if (i >= gThermCount) return nullptr;
  const uint16_t start = (uint16_t)((gThermHead + THERM_RING - gThermCount)
                                    % THERM_RING);
  return &gThermRing[(start + i) % THERM_RING];
}

static const ThermSample *thermLatest(void) {
  if (!gThermCount) return nullptr;
  return thermAt((uint16_t)(gThermCount - 1));
}

static void thermAppend(uint8_t mask) {
  ThermSample *s = &gThermRing[gThermHead];
  memset(s, 0, sizeof(*s));
  s->at_ms    = millis();
  s->host_c   = dieTempC();
  s->slotmask = mask;

  for (uint8_t i = 0; i < LINK_MAX_SLOTS; i++) {
    if (!(mask & (1u << i))) continue;
    const LinkTemp *t = linkTemp(i);
    if (!t || !t->valid) continue;
    s->vcode[i] = t->vcode;
    s->icode[i] = t->icode;
    // THE ok FLAGS ARE THE SLAVE'S VALUE CHECK.  A code is recorded even when
    // the check failed, because "the mode did not engage and here is what came
    // back instead" is evidence; what must never happen is a failed check
    // being plotted as a temperature, which is what okmask is for.
    if (t->vok) s->okmask |= (uint16_t)(1u << (2 * i));
    if (t->iok) s->okmask |= (uint16_t)(1u << (2 * i + 1));
  }

  const LinkMcuTemp *m = linkMcuTemp();
  if (m && m->valid) {
    s->mcu_tcode   = (int16_t)m->tcode;
    s->mcu_refcode = (int16_t)m->refcode;
    s->mcu_state   = (uint8_t)(1u | (m->ok ? 2u : 0u));
  }

  gThermHead = (uint16_t)((gThermHead + 1) % THERM_RING);
  if (gThermCount < THERM_RING) gThermCount++;
  gThermTaken++;
}

static void thermPump(void) {
  const uint32_t now = millis();

  // Waiting on a group we asked for.
  if (gThermPending) {
    if (linkGroupPending()) {
      if ((uint32_t)(now - gThermSentMs) >= THERM_WAIT_MS) {
        gThermPending = 0;     // backstop; the link's own timeout should win
        gThermLost++;
      }
      return;
    }
    if (linkGroupTimedOut()) gThermLost++;
    else                     thermAppend(gThermPending);
    gThermPending = 0;
    return;
  }

  // The thermometer mode is its own, better source: it reads at the trace's
  // cadence and owns the link while it does, so this sampler stays out of
  // its way entirely rather than racing it for the same converters.
  const bool watching = monOn() && gMonMode != MON_MODE_TEMP;
  const uint32_t period = watching ? THERM_PERIOD_WATCH_MS : THERM_PERIOD_MS;
  if ((uint32_t)(now - gThermLastMs) < period && gThermCount) return;

  // THE INTERLOCK.  A sweep owns the link; its temperatures belong at its
  // anchors and in its record, not in this ring.
  if (seqRunning())        return;
  // A running wave owns the bus; the RA4M1 refuses reads, and asking would
  // only collect refusals.  See wave.h.
  if (waveOn())            return;
  if (!linkUp())           return;
  if (linkGroupPending())  return;

  const uint8_t mask = linkSlotMask();
  if (!mask) return;

  if (!linkReadTemp(mask)) return;
  gThermPending = mask;
  gThermSentMs  = now;
  gThermLastMs  = now;
}

// The newest sample, for /api/status.  Small and fixed - the trend itself is a
// separate streamed route, because a ring of 120 does not belong in a status
// poll every two seconds.
static int thermLatestJson(char *b, size_t cap) {
  const ThermSample *s = thermLatest();
  int n = snprintf(b, cap, "{\"host_die_c\":");
  const float hc = s ? s->host_c : dieTempC();
  if (isnan(hc)) n += snprintf(b + n, cap - n, "null");
  else           n += snprintf(b + n, cap - n, "%.2f", (double)hc);

  n += snprintf(b + n, cap - n, ",\"samples\":%lu,\"lost\":%lu,\"n\":%u",
                (unsigned long)gThermTaken, (unsigned long)gThermLost,
                (unsigned)gThermCount);

  if (!s) return n + snprintf(b + n, cap - n, ",\"conv\":null}");

  // The RA4M1's die, degC, null unless its codes arrived and passed the
  // coprocessor's own check.  See linkMcuTempC() for where the reference
  // voltage comes from.
  const LinkMcuTemp *m = linkMcuTemp();
  const float mc = ((s->mcu_state & 3u) == 3u && m)
                 ? linkMcuTempC(s->mcu_tcode, s->mcu_refcode, m->cal125) : NAN;
  if (isnan(mc)) n += snprintf(b + n, cap - n, ",\"mcu_c\":null");
  else           n += snprintf(b + n, cap - n, ",\"mcu_c\":%.2f", (double)mc);

  n += snprintf(b + n, cap - n, ",\"age_ms\":%lu,\"conv\":[",
                (unsigned long)(millis() - s->at_ms));
  bool first = true;
  for (uint8_t i = 0; i < LINK_MAX_SLOTS; i++) {
    if (!(s->slotmask & (1u << i))) continue;
    const bool vok = s->okmask & (1u << (2 * i));
    const bool iok = s->okmask & (1u << (2 * i + 1));
    // vc / ic: absolute degC from each converter's own R0, null where the
    // value check failed.  vown / iown: false while the record carries the
    // typical R0, which reads these converters 14 to 17 degC low.
    char vc[16], ic[16];
    if (vok) snprintf(vc, sizeof(vc), "%.3f",
                      (double)linkTempC(i, false, s->vcode[i]));
    else     snprintf(vc, sizeof(vc), "null");
    if (iok) snprintf(ic, sizeof(ic), "%.3f",
                      (double)linkTempC(i, true, s->icode[i]));
    else     snprintf(ic, sizeof(ic), "null");
    n += snprintf(b + n, cap - n,
                  "%s{\"slot\":%u,\"v\":%ld,\"i\":%ld,\"vok\":%s,\"iok\":%s,"
                  "\"vc\":%s,\"ic\":%s,\"vown\":%s,\"iown\":%s}",
                  first ? "" : ",", (unsigned)i,
                  (long)s->vcode[i], (long)s->icode[i],
                  vok ? "true" : "false", iok ? "true" : "false", vc, ic,
                  linkTempOwn(i, false) ? "true" : "false",
                  linkTempOwn(i, true) ? "true" : "false");
    first = false;
  }
  return n + snprintf(b + n, cap - n, "]}");
}
