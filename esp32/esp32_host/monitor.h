/**************************************************************************
monitor.h - a live rolling trace of V and I: force it, or just read it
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

FORCING IS TWO MODES, ONE CIRCUIT, AND THE ONLY DIFFERENCE IS WHICH LOOP IS
IN CONTROL.

A current source is a voltage source whose feedback servos the output until
the sensed current matches a setpoint, and that is precisely what the
LT1970A's limit does.  So force-I here is not an approximation of current
forcing - while the current loop has control the part IS regulating current.
Force V and force I are the same hardware with the roles swapped:

  * FORCE V - the voltage loop regulates, the current limit sits unreached.
  * FORCE I - park the voltage at a rail past where the DUT will sit, so the
    current loop takes control and regulates at the limit.

WHAT ACTUALLY NEEDS REPORTING IS WHICH LOOP WON, and `limited_by` says so for
both modes with no inversion:

  * force V, limited_by current - the current limit took over, so the voltage
    is NOT what was asked for.  This is "in compliance" in the instrument
    sense, and it is the bad case.
  * force I, limited_by current - the current loop is regulating, so the
    current IS what was asked for.  This is the good case.
  * force I, limited_by voltage - the DUT never drew enough to reach the
    limit, so the output is sitting at the rail and the current is whatever
    the DUT passes there.  The set current was never delivered.

ONE FIELD RATHER THAN A FLAG CALLED `in_compliance`, which this carried first
and which was backwards: in instrument usage being in compliance means having
HIT the limit on the other quantity, so in force-I mode it names the failure,
while the flag here was true on success.  A boolean whose name means the
opposite of its value to anyone who knows the convention is worse than no
flag.

WHERE THIS HARDWARE IS GENUINELY WEAKER AT FORCING CURRENT THAN AT FORCING
VOLTAGE, and it is not the loop: it is the resolution of the thing being set.
The limit DAC is about 0.627 uA per code and its calibration is not trusted
below 1 mA, which is why GATE_ILIM_MIN_A exists.  Current is MEASURED at
6.5 nA per code.  So a forced current is set roughly a hundred times more
coarsely than it is read back - force coarse, measure fine - and the measured
value is the one to believe.

TWO MORE MODES THAT DRIVE NOTHING, FOR READING AN EXTERNAL SOURCE.  Forcing
and metering are the same circuit again, and again the only difference is
data: WHICH CARDS ARE ENABLED.

  * VOLTMETER - neither card enabled.  Each card reads the voltage at its own
    terminal, so one card measures a source against the stack's ground and
    the difference between the two measures a floating one.
  * AMMETER - both cards enabled and commanded to 0 V.  Current has to pass
    through a shunt to be measured at all, and a shunt whose far end drives
    nothing measures nothing, so an ammeter here is a pair of stiff 0 V nodes
    with the source between them.  Both cards measure and the two readings
    must be equal and opposite; any difference is current going somewhere
    neither card accounts for, which is the same free check the diode class
    gets from its return.

THE VOLTMETER IS NOT HIGH IMPEDANCE, AND CALLING IT A VOLTMETER WITHOUT
SAYING SO WOULD BE THE WHOLE LIE.  A disabled output on this hardware sits at
about 2.77 V behind roughly 50 kOhm, so every reading is of a node this
instrument is itself pulling on - about 55 uA into a grounded source.  What
saves it is that the current converter reads at the same moment: the pull
current IS measured, so the loading is reported rather than assumed, and a
source stiff enough for the reading to mean anything shows a loading current
near zero.

The 50 kOhm half of that is still the demo manual's number rather than a
measured one - phase 0 question 4 was only ever half answered.  This mode is
the instrument that answers the other half, because a known voltage through a
known resistor into a disabled card is exactly what the voltmeter does.

WHY THE AMMETER HAS A GATE AND THE VOLTMETER DOES NOT.  Enabling a 0 V output
is the one action here that commits to current before anything is known about
what is connected.  The hardware bounds that current - the limits are written
before the enable, structurally, and the limiter has been measured holding
the operating point into a dead short at every setting from 1 to 41 mA - so
the gate is not about survival.  It is about whether the number means
anything, because a card sitting in its own current limit is reporting the
limit and not the source.

So the burden closes only onto a node already at the card's OWN off state:
MON_V_OFFSTATE +- MON_V_OFFTOL, measured on this bench at 2.76518 V and
2.77173 V.  A node held anywhere else is held by something stiff, and a stiff
voltage source across an ammeter is the classic way to read a limit and write
it down as a measurement.  Every real source - 0 V, 3.3 V, 5 V, either rail -
is refused by this, which is why the procedure is to arm the ammeter and THEN
connect.

WHAT THAT GATE CANNOT DO, said beside it because that is where a control's
blind spot belongs.  No passive reading can tell a current source sitting at
its compliance from a voltage source at the same voltage, and a stiff source
that happens to sit within MON_V_OFFTOL of the off state passes the gate.
Both are caught after the burden closes instead: off the 0 V command by
MON_COMPLY_V, or within MON_LIMIT_FRAC of the limit, means the card is
regulating rather than measuring, and that is reported for as long as it is
true rather than latched once.
 **************************************************************************/
#pragma once

#include <Arduino.h>
#include "link.h"
#include "sweep.h"

// About 0.45 s per group read, so this is a little over seven minutes of
// history.  20 bytes a sample, ~20 kB, against ~220 kB free - affordable, and
// the ceiling is RAM rather than a guess about what anyone wants to see.
#define MON_CAP        1024

// How far the output has to sit from its commanded voltage before the
// current loop is judged to have taken control.  The same 50 mV the plan's
// compliance rule uses, for the same reason and deliberately not a second
// number that could drift away from it.
#define MON_COMPLY_V   0.050f

// How close to its own limit a card has to read before it is called
// regulating rather than measuring.  The limiter's error at the bottom of its
// range is about 150 uA of 1 mA, so a threshold tighter than a few percent
// would fire on a card that is merely near the limit without being held by
// it.  5% at the 1 mA floor is 50 uA, comfortably outside that error.
#define MON_LIMIT_FRAC 0.95f

// WHAT A DISABLED OUTPUT SITS AT, which is the ammeter's whole admission
// test.  Measured on both cards on this bench - 2.76518 V and 2.77173 V,
// docs/phase0-2026-11-21.md section 5 - against the demo manual's
// "approximately 2.76 V".
//
// THE TOLERANCE IS WIDE ON PURPOSE AND REFUSES IN THE SAFE DIRECTION.  The
// two cards here differ by 6.6 mV and a third is unmeasured, so a window of
// a few millivolts would refuse good cards; 100 mV admits any card near this
// value and still refuses every source anyone would connect, the nearest
// being a 3.3 V rail at five times the window.  A card whose off state is
// genuinely elsewhere is refused rather than admitted, and the refusal names
// the voltage it read, so the cause is on screen rather than inferred.
#define MON_V_OFFSTATE 2.770f
#define MON_V_OFFTOL   0.100f

#define MON_MODE_V        0
#define MON_MODE_I        1
#define MON_MODE_METER_V  2     // voltmeter: neither card enabled
#define MON_MODE_METER_I  3     // ammeter: both cards enabled at 0 V

// A FIFTH MODE, AND IT IS A METER LIKE THE OTHER TWO.
//
// It traces the converters' own die temperature instead of the DUT, on the
// same engine, in the same ring, on the same chart.  That is the point: a
// temperature is something to WATCH while turning a knob, not a number to go
// and look up, and this panel is already the thing that watches.
//
// IT ENABLES NOTHING, so MON_MODE_IS_METER covers it and every consequence
// follows for free - no commanded voltage, both cards left disabled, no
// admission gate needed.  A `Tm` group reads converters and puts their mode
// back; it cannot move an output.
//
// THE FOUR SAMPLE FIELDS KEEP THEIR CONVERTERS AND CHANGE THEIR UNITS.
// v, i, v2, i2 are the driven slot's voltage and current converters and then
// the return slot's two - in this mode each one carries THAT converter's own
// die temperature, as a change in millikelvin from the first sample of the
// trace.  The mapping is one-to-one rather than a reinterpretation, and the
// mode name plus the `units` field in the state block say which it is.
//
// A CHANGE, NOT A TEMPERATURE, because the conversion to degrees needs one
// code per converter at a known temperature and both calibration EEPROMs are
// blank.  A ratio of codes is already a temperature ratio, so a delta is
// exact up to the slope's few percent while an absolute is not available at
// all.  Zero at the left edge of the trace is therefore honest, not a
// convenience.
#define MON_MODE_TEMP     4

// THE PROBE: the drive card forces a voltage and the other card stays
// DISABLED and only reads - the asymmetric case no other mode covers, and
// what the plan called ROLE_PROBE.  The watching card is not a
// high-impedance probe: disabled, this hardware pulls to about 2.77 V
// through about 48 kOhm, so it loads the node it watches by
// (2.77 V - V) / 48 kOhm, about 58 uA at 0 V.  Its reading carries that, and
// the page says so.  Every group reads both cards, as in every other mode,
// so the probe costs no read time the others do not.
#define MON_MODE_PROBE    5

// Listed, not a range: a range of mode numbers silently took in every mode
// added after it, and the probe, which forces, is one.
#define MON_MODE_IS_METER(m) ((m) == MON_MODE_METER_V || \
                              (m) == MON_MODE_METER_I || (m) == MON_MODE_TEMP)

// DOES THIS MODE CLOSE AN OUTPUT?  Two of the six do not: the voltmeter
// listens on both cards and the thermometer reads converters.
//
// EVERYTHING THAT ASKS "IS AN OUTPUT LIVE" GOES THROUGH THIS, because what
// it replaces was `mode != MON_MODE_METER_V` written out in three separate
// places - the `driving` flag, the `limited_by` field and the current-limit
// check in the request handler - and adding one mode that enables nothing
// made all three wrong at once.  The first reported `driving: true` for a
// thermometer, which is the panel asserting an output is live when nothing
// is enabled, and that is the one lie this block exists to prevent.
//
// Not the same question as MON_MODE_IS_METER: an ammeter is a meter AND it
// closes its burden onto the node.
#define MON_MODE_ENABLES(m) ((m) != MON_MODE_METER_V && (m) != MON_MODE_TEMP)

// Millikelvin per code comes from each converter's own R0 (its code at
// 298.000 K, from the record), through linkTempMkPerCode(): the sensor is
// proportional to absolute temperature, so 298000 / R0.  The typical R0
// that stood here for all four read these converters' changes about 5 %
// small.

// The ammeter's admission test runs in the PUMP, not in monSet(), because it
// needs a reading and a reading takes about half a second to arrive.  Doing
// it in the request handler would mean blocking the web server on a converter
// - and this file's one contract is that it never blocks.
//
// So arming is a state and not a step: the mode is applied with nothing
// enabled, the ordinary read path produces the open-terminal sample, and the
// check runs when that sample lands.  It needs no second read path, and the
// sample it judges is kept in the ring like any other - the operator can see
// the voltage that caused a refusal instead of being told about it.
#define MON_ARM_LIVE   0        // running; whatever this mode enables is on
#define MON_ARM_READ   1        // nothing enabled, open-terminal read pending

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
static bool      gMonReadAfterEn = false;  // the outstanding read was sent after the last enable

// The temperature trace's zero, captured on its first sample and cleared by
// every monSet() - so restarting the trace rebases it rather than carrying a
// baseline from a different thermal state into a new one.
static bool      gMonTempBase = false;
static int32_t   gMonTB[4]    = { 0, 0, 0, 0 };
static bool      gMonTBok[4]  = { false, false, false, false };
static uint32_t  gMonPerMs = 0;      // measured, not assumed
static uint32_t  gMonLastMs = 0;
static bool      gMonIReg = false;    // the current loop has control
static uint8_t   gMonArm  = MON_ARM_LIVE;
// WIDE ENOUGH FOR THE LONGEST REFUSAL, counted rather than guessed: the
// ammeter's stiff-node message is about 180 characters once its three
// voltages are filled in.  A refusal truncated mid-sentence is still valid
// JSON and still renders, so nothing would have reported the clipping.
static char      gMonWhy[224] = "";   // why driving stopped, in its own words

static const char *monModeName(uint8_t m) {
  switch (m) {
    case MON_MODE_I:       return "force_i";
    case MON_MODE_METER_V: return "meter_v";
    case MON_MODE_METER_I: return "meter_i";
    case MON_MODE_TEMP:    return "temp";
    case MON_MODE_PROBE:   return "probe";
    default:               return "force_v";
  }
}

static void monReset(void) {
  gMonHead = 0;
  gMonSeq  = 0;
  gMonWait = false;
}

// Stop driving and let go of the outputs.  Called on `off`, and on any
// refusal to continue - a monitor that stops sampling while leaving a
// setpoint applied would leave the DUT biased with nothing watching it, which
// is the one thing this file must not do.
// The cards this mode holds live: the drive card, and the return as well in
// every mode but the probe.  A trace that checked the drive card alone went
// on reading `driving: true` with the return off and pulling toward 2.77 V
// through about 48 kohm (code review, 2026-12-23).
static uint8_t monLiveMask(void) {
  uint8_t m = (uint8_t)(1u << gMonSlot);
  if (gMonMode != MON_MODE_PROBE) m |= (uint8_t)(1u << gMonRet);
  return m;
}

static void monStop(void) {
  if (gMonOn) {
    linkEnable(gMonSlot, false);
    linkEnable(gMonRet, false);
    linkSetpoint(gMonSlot, 0.0f, gMonIlim, gMonIlim);
    linkSetpoint(gMonRet, 0.0f, gMonIlim, gMonIlim);
  }
  gMonOn = false;
  gMonWait = false;
  gMonArm = MON_ARM_LIVE;
}

// Stop, and say why in the state block rather than only in a log line.  A
// refusal nobody can see is a mode that mysteriously will not start.
static void monRefuse(const char *why) {
  snprintf(gMonWhy, sizeof(gMonWhy), "%s", why);
  monStop();
}

static bool monOn(void) { return gMonOn; }

// Apply a setpoint.  Returns false and leaves everything alone if the
// sequencer owns the outputs; the caller turns that into a 409.
static bool monSet(bool on, uint8_t slot, uint8_t ret, uint8_t mode,
                   float v, float ilim, uint32_t winS) {
  if (seqRunning()) return false;

  if (!on) { monStop(); return true; }

  const bool moved = (slot != gMonSlot) || (ret != gMonRet) ||
                     (mode != gMonMode) || !gMonOn;

  gMonSlot = slot;
  gMonRet  = ret;
  gMonMode = mode;

  // A METER COMMANDS 0 V AND IS NOT ASKED WHAT TO FORCE.  Taking `v` here
  // would leave a setpoint the caller believes in and the mode never uses,
  // and the voltage a meter happens to carry is the one quantity that must
  // not come from a form field: in the ammeter it IS the burden, and in the
  // voltmeter there is no output to put it on.
  gMonV    = MON_MODE_IS_METER(mode) ? 0.0f : v;
  gMonIlim = ilim;
  gMonWinS = winS;
  gMonWhy[0] = '\0';
  // A NEW TRACE GETS A NEW ZERO.  Carrying the previous baseline across a
  // restart would draw the step between two thermal states as if it had
  // happened during the new trace.
  gMonTempBase = false;

  // A CHANGED SETPOINT DOES NOT CLEAR THE RING.  Watching the trace step is
  // most of the point of having one, and a buffer that emptied on every edit
  // would destroy the comparison being made.  Moving to a different SLOT does
  // clear it, because then the samples before and after are of different
  // hardware and drawing them as one trace would be a lie.
  if (moved) monReset();

  // A METER DISABLES BEFORE IT READS, AND THAT IS NOT TIDINESS.  Nothing
  // here was disabling anything, because for two forcing modes the next act
  // was always to enable - so switching from a supply straight to the
  // voltmeter left the previous output LIVE while the panel said nothing was
  // driven, and the ammeter's open-terminal read would have been taken on an
  // enabled card.  A gate whose input is produced by the state it is
  // supposed to be checking is not a gate.
  //
  // Disable first, then command, which is ioSafeAll()'s order for its
  // reason: the enable is the one write that stops current.
  if (MON_MODE_IS_METER(mode)) {
    linkEnable(gMonSlot, false);
    linkEnable(gMonRet, false);
  }
  // The probe's watching card goes off for the same reason: switching from a
  // supply, it was live at 0 V, and a probe that stayed enabled would be a
  // stiff 0 V source on the node it claims to only watch.
  if (mode == MON_MODE_PROBE) linkEnable(gMonRet, false);

  // Limits before enable, and the return channel first, so there is no
  // instant where the driven side is live against an undriven return.
  //
  // BOTH CARDS ARE COMMANDED EVEN WHEN NEITHER WILL BE ENABLED.  Writing a
  // setpoint to a disabled card changes nothing at its terminal, and that is
  // the point: whatever this mode does next, the register it would come up
  // on already holds zero volts and this mode's limits.
  linkSetpoint(gMonRet, 0.0f, gMonIlim, gMonIlim);
  linkSetpoint(gMonSlot, gMonV, gMonIlim, gMonIlim);

  // WHICH CARDS ARE LIVE IS THE WHOLE DIFFERENCE BETWEEN THE MODES:
  //
  //   force V, force I   both live; the drive card holds gMonV
  //   probe              the drive card live at gMonV; the other only reads
  //   voltmeter          neither live; the cards only listen
  //   ammeter            both live at 0 V - but not yet.  The admission test
  //                      needs an open-terminal reading first, so the enable
  //                      happens in monArmCheck() when that reading lands.
  if (mode == MON_MODE_PROBE) {
    linkEnable(gMonSlot, true);  gMonReadAfterEn = false;
    gMonArm = MON_ARM_LIVE;
  } else if (!MON_MODE_IS_METER(mode)) {
    linkEnable(gMonRet, true);
    linkEnable(gMonSlot, true);  gMonReadAfterEn = false;
    gMonArm = MON_ARM_LIVE;
  } else {
    gMonArm = (mode == MON_MODE_METER_I) ? MON_ARM_READ : MON_ARM_LIVE;
  }

  gMonOn  = true;
  gMonDue = millis();
  return true;
}

// The ammeter's admission test, run once on the open-terminal reading.
//
// EVERY CARD THAT WILL CLOSE IS CHECKED, not just the one the caller thinks
// of as the meter.  Both ends of an ammeter commit to current, so a test
// that looked at one of them would be a gate on half the circuit.
static void monArmCheck(const LinkReading *a, const LinkReading *b) {
  const LinkReading *r[2] = { a, b };
  const uint8_t      s[2] = { gMonSlot, gMonRet };
  char w[sizeof(gMonWhy)];

  for (uint8_t k = 0; k < 2; k++) {
    // UNREADABLE IS A REFUSAL, NOT A WAIT.  An overrange or a dropped reply
    // means nothing is known about that terminal, and "nothing is known" is
    // the one state this test must never treat as permission.
    if (!r[k] || !r[k]->valid || !r[k]->vok) {
      snprintf(w, sizeof(w),
               "slot %u could not be read before closing the burden - "
               "overrange or no reply, so nothing is known about that "
               "terminal", (unsigned)s[k]);
      monRefuse(w);
      return;
    }

    const float d = fabsf(r[k]->volts - MON_V_OFFSTATE);
    if (d > MON_V_OFFTOL) {
      snprintf(w, sizeof(w),
               "slot %u reads %.3f V open, not its off state %.3f +-%.3f V - "
               "something stiff is holding it, and an ammeter across that "
               "reads the current limit, not the source. Arm first, then "
               "connect.",
               (unsigned)s[k], (double)r[k]->volts,
               (double)MON_V_OFFSTATE, (double)MON_V_OFFTOL);
      monRefuse(w);
      return;
    }
  }

  // Admitted.  Limits are already written; this only closes the outputs.
  linkEnable(gMonRet, true);
  linkEnable(gMonSlot, true);  gMonReadAfterEn = false;
  gMonArm = MON_ARM_LIVE;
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

    // THE TEMPERATURE TRACE TAKES ITS OWN PATH OUT, because its reply is
    // `rt` rather than `r` and there is no voltage, no current, no
    // compliance and nothing to arm.  Everything after this point in the
    // normal path is about which loop is in control, and in this mode no
    // loop is: nothing is enabled.
    if (gMonMode == MON_MODE_TEMP) {
      const LinkTemp *ta = linkTemp(gMonSlot);
      const LinkTemp *tb = linkTemp(gMonRet);
      if (ta && ta->valid) {
        // BASELINE ON THE FIRST SAMPLE OF THE TRACE, so the trace starts at
        // zero and reads as a change.  A code whose plausibility check failed
        // never becomes a baseline and never becomes a point - it arrives as
        // NAN, which the chart draws as a gap rather than as a step to zero.
        if (!gMonTempBase) {
          gMonTempBase = true;
          gMonTB[0] = ta->vok ? ta->vcode : 0;
          gMonTB[1] = ta->iok ? ta->icode : 0;
          gMonTB[2] = (tb && tb->vok) ? tb->vcode : 0;
          gMonTB[3] = (tb && tb->iok) ? tb->icode : 0;
          gMonTBok[0] = ta->vok;      gMonTBok[1] = ta->iok;
          gMonTBok[2] = (tb && tb->vok);
          gMonTBok[3] = (tb && tb->iok);
        }
        MonSample *s = &gMonRing[gMonHead];
        s->t_ms = now;
        s->v  = (ta->vok && gMonTBok[0])
              ? (float)(ta->vcode - gMonTB[0])
                * linkTempMkPerCode(gMonSlot, false) : NAN;
        s->i  = (ta->iok && gMonTBok[1])
              ? (float)(ta->icode - gMonTB[1])
                * linkTempMkPerCode(gMonSlot, true) : NAN;
        s->v2 = (tb && tb->vok && gMonTBok[2])
              ? (float)(tb->vcode - gMonTB[2])
                * linkTempMkPerCode(gMonRet, false) : NAN;
        s->i2 = (tb && tb->iok && gMonTBok[3])
              ? (float)(tb->icode - gMonTB[3])
                * linkTempMkPerCode(gMonRet, true) : NAN;

        if (gMonLastMs) gMonPerMs = now - gMonLastMs;
        gMonLastMs = now;
        gMonHead = (uint16_t)((gMonHead + 1) % MON_CAP);
        gMonSeq++;
      }
      gMonIReg = false;         // no loop is in control; nothing is enabled
      gMonDue  = now;
      return;
    }

    const LinkReading *a = linkReading(gMonSlot);
    const LinkReading *b = linkReading(gMonRet);
    if (a && a->valid) {
      MonSample *s = &gMonRing[gMonHead];
      s->t_ms = now;
      // EACH CHANNEL ON ITS OWN vok / iok, not on the line having arrived.
      // A conversion that timed out decodes as code 0 - about +3.29 V, and
      // microamps of current - and was drawn as a reading (accuracy review,
      // 2026-12-23).  NAN is printed as null and drawn as a gap; see
      // monSamplesJson().  The sweep's record step makes the same check.
      s->v  = a->vok ? a->volts : NAN;
      s->i  = a->iok ? a->amps  : NAN;
      s->v2 = (b && b->valid && b->vok) ? b->volts : NAN;
      s->i2 = (b && b->valid && b->iok) ? b->amps  : NAN;

      // A CURRENT OVERRANGE STOPS THE TRACE AT ONCE, as it ends a sweep.  The
      // converter reads to about 54.9 mA and the highest limit is 40 mA, so
      // an overrange on a driven card means the limiter is not holding.
      // Before this the supply went on driving - 16 s in the review's
      // simulation - and since the reading above became a gap, there was no
      // longer even an obviously wrong number on screen to see (outside
      // review, 2026-12-23).  Only in modes that drive: a voltmeter has no
      // limiter to fail.  The sample is kept, so the gap that caused the
      // stop stays on the chart beside the reason.
      // AN OUTPUT THE SLAVE TOOK DOWN STOPS THE TRACE, rather than leaving a
      // supply that reads as running while it drives nothing.  The enable
      // echo for this mode's own enable arrives before the readings of any
      // read SENT AFTER it, and gMonReadAfterEn says this one was: a read
      // already in flight when the trace re-enabled answers first, and is not
      // judged.  Only while live: the ammeter's admission read is taken
      // before anything is enabled.
      if (MON_MODE_ENABLES(gMonMode) && gMonArm == MON_ARM_LIVE &&
          gMonReadAfterEn && (linkEnableMask() & monLiveMask()) != monLiveMask()) {
        gMonHead = (uint16_t)((gMonHead + 1) % MON_CAP);
        gMonSeq++;
        monRefuse(linkSlaveState() == 2
                    ? "stopped: the RA4M1's lease expired and it took the outputs down"
                    : "stopped: the RA4M1 reports an output this trace holds live is off");
        return;
      }

      if (MON_MODE_ENABLES(gMonMode)) {
        const bool ovrA = (a->flags & LINK_FLAG_I_OVR) != 0;
        const bool ovrB = b && b->valid && (b->flags & LINK_FLAG_I_OVR);
        if (ovrA || ovrB) {
          gMonHead = (uint16_t)((gMonHead + 1) % MON_CAP);
          gMonSeq++;
          char w[96];
          snprintf(w, sizeof(w),
                   "stopped: slot %u current overrange; the limiter is not holding",
                   (unsigned)(ovrA ? gMonSlot : gMonRet));
          monRefuse(w);
          return;
        }
      }

      // Pulled off its commanded voltage means the CURRENT loop took over;
      // still sitting at the command means the voltage loop still has it.
      // Which of those is the good case depends on the mode, and the header
      // sets out both - this records the fact, not the judgment.
      //
      // THE AMMETER ADDS THE CURRENT TEST AND THE VOLTMETER HAS NO TEST AT
      // ALL.  A burden at 0 V barely moves when it saturates - the whole
      // point of the mode is that it sits at zero - so the voltage test
      // alone would miss a card pinned at its limit, which is exactly the
      // reading that must not be believed.  A voltmeter drives nothing, so
      // there is no loop to be in control and the honest answer is neither.
      // The thermometer never reaches here - it took its own path out above -
      // so this is the same question for the four modes that do, asked
      // through the one predicate rather than by naming a mode again.
      if (!MON_MODE_ENABLES(gMonMode)) {
        gMonIReg = false;
      } else {
        gMonIReg = fabsf(a->volts - gMonV) >= MON_COMPLY_V ||
                   (gMonMode == MON_MODE_METER_I &&
                    fabsf(a->amps) >= MON_LIMIT_FRAC * gMonIlim);
      }

      if (gMonLastMs) gMonPerMs = now - gMonLastMs;
      gMonLastMs = now;

      gMonHead = (uint16_t)((gMonHead + 1) % MON_CAP);
      gMonSeq++;
    }

    // The open-terminal reading the ammeter was waiting for.  Kept in the
    // ring above like any other sample, and judged here - so a refusal
    // leaves the voltage that caused it on screen rather than describing it.
    if (gMonArm == MON_ARM_READ) {
      monArmCheck(a, b);
      if (!gMonOn) return;        // refused; monStop() has let go already
    }

    gMonDue = now;      // straight into the next one; the converter paces us
    return;
  }

  if ((int32_t)(now - gMonDue) < 0) return;
  if (linkGroupPending()) return;

  const uint8_t mask = (uint8_t)((1u << gMonSlot) | (1u << gMonRet));
  // A DIFFERENT VERB, THE SAME WAIT.  Both groups end with `rr`, so
  // linkGroupPending() and the completion test above are unchanged - which is
  // what makes a fifth mode a different read rather than a different engine.
  const bool sent = (gMonMode == MON_MODE_TEMP) ? linkReadTemp(mask)
                                                : linkReadGroup(mask);
  if (sent) { gMonWait = true; gMonReadAfterEn = true; }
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
  // `driving` IS NOT `on`, AND THE DIFFERENCE IS THE WHOLE VOLTMETER.  A
  // voltmeter is on, sampling and drawing a trace while no output of this
  // instrument is live; an ammeter waiting for its admission test is the
  // same for one sample.  A panel that inferred "an output is live" from
  // "the mode is running" would say the wrong one of those four times out of
  // four, so the state block answers both questions separately.
  //
  // AND THE SLAVE SAYS THE OUTPUT IS ON.  This was the mode's intent alone,
  // so an output the RA4M1 took down by itself - a lease expiry, a safe-all -
  // went on reading `driving: true` (outside review, 2026-12-23).  The enable
  // mask is set only by the slave's own echoes.
  const bool driving = gMonOn && gMonArm == MON_ARM_LIVE &&
                       MON_MODE_ENABLES(gMonMode) &&
                       (linkEnableMask() & monLiveMask()) == monLiveMask();

  return snprintf(b, cap,
      "{\"on\":%s,\"driving\":%s,\"arming\":%s,\"slot\":%u,\"ret\":%u,"
      "\"mode\":\"%s\",\"v\":%.6f,"
      "\"ilim\":%.6f,\"window_s\":%lu,\"period_ms\":%lu,\"cap\":%d,"
      "\"have\":%u,\"window_n\":%u,\"seq\":%lu,\"limited_by\":\"%s\","
      "\"held_s\":%.1f,\"blocked\":%s,"
      // THE ADMISSION WINDOW IS PUBLISHED SO NOTHING HAS TO KEEP A SECOND
      // COPY OF IT.  `tools/metercheck.py` has to know what counts as the
      // off state to check that the ammeter admitted or refused for the
      // right reason; a constant pasted into that script would be a second
      // definition of a safety threshold, free to drift the first time this
      // one is retuned - which is the exact failure the two spelling-gate
      // copies on this bench exist to remember.
      // THE UNITS ARE DECLARED, NOT INFERRED FROM THE MODE NAME.  Four modes
      // put volts and amps in these fields and one puts millikelvin, so a
      // client that guessed from `mode` would be one release away from
      // labeling an axis wrongly - and a chart with the wrong unit is read as
      // a measurement, not as a bug.
      "\"units\":{\"a\":\"%s\",\"b\":\"%s\"},"
      "\"off_state_v\":%.3f,\"off_state_tol_v\":%.3f,\"why\":\"%s\"}",
      gMonOn ? "true" : "false", driving ? "true" : "false",
      (gMonOn && gMonArm == MON_ARM_READ) ? "true" : "false",
      gMonSlot, gMonRet, monModeName(gMonMode),
      (double)gMonV, (double)gMonIlim,
      (unsigned long)gMonWinS, (unsigned long)gMonPerMs, MON_CAP,
      have, win, (unsigned long)gMonSeq,
      !MON_MODE_ENABLES(gMonMode) ? "none"
                                  : (gMonIReg ? "current" : "voltage"),
      gMonPerMs ? (double)(MON_CAP * gMonPerMs) / 1000.0 : 0.0,
      seqRunning() ? "true" : "false",
      gMonMode == MON_MODE_TEMP ? "mK" : "V",
      gMonMode == MON_MODE_TEMP ? "mK" : "A",
      (double)MON_V_OFFSTATE, (double)MON_V_OFFTOL, gMonWhy);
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

    // AN UNREAD COMPANION CHANNEL IS `null`, NOT ZERO, AND NOT `nan`.
    // snprintf writes `nan`, which is not JSON and blanks the whole chart at
    // JSON.parse - so this used to substitute 0.0, which is worse in the one
    // mode that leans on the number: a voltmeter prints the DIFFERENCE
    // between its two probes, and a zero that means "not read" makes that
    // difference a plausible wrong answer rather than a visible gap.  null
    // parses, draws nothing, and cannot be mistaken for a reading.
    // ALL FOUR ARE GUARDED, NOT JUST THE COMPANION PAIR.  The first two used
    // to be printed unguarded, which was safe only because the four original
    // modes cannot produce a NAN there - they store a reading or store
    // nothing.  THE THERMOMETER CAN: a converter whose plausibility check
    // failed has no temperature, and one `nan` in this document blanks the
    // whole chart at JSON.parse.  So the guard moved to where the values are
    // rather than where the modes happened to need it.
    //
    // Guarded INDIVIDUALLY, too.  Pairing them meant one unread companion
    // discarded the other, which in the thermometer would hide a working
    // converter because its neighbor failed.
    //
    // PRECISION STAYS PER FIELD: six places on a voltage because the measure
    // resolution is 2.16 uV, nine on a current because it resolves 6.5 nA.
    // In millikelvin both are far finer than the sensor, which costs a few
    // bytes and keeps one format for every mode.
    char f[4][24];
    const float q[4] = { s->v, s->i, s->v2, s->i2 };
    static const char *const kFmt[4] = { "%.6f", "%.9f", "%.6f", "%.9f" };
    for (uint8_t j = 0; j < 4; j++) {
      if (isnan(q[j])) snprintf(f[j], sizeof(f[j]), "null");
      else             snprintf(f[j], sizeof(f[j]), kFmt[j], (double)q[j]);
    }

    const int w = snprintf(b + n, (n < (int)cap) ? cap - n : 0,
                           "%s[%lu,%s,%s,%s,%s]", k ? "," : "",
                           (unsigned long)s->t_ms, f[0], f[1], f[2], f[3]);
    if (w < 0 || n + w >= (int)cap - 4) break;   // room for the closing "]}"
    n += w;
  }

  n += snprintf(b + n, (n < (int)cap) ? cap - n : 0, "]}");
  return n;
}
