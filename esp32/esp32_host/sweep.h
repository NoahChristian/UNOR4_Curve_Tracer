/**************************************************************************
The sweep sequencer - one phase per loop() pass, never blocking
SPDX-License-Identifier: MIT

A sweep here is a nest of axes, not a list of points.  The outer axis steps
the forced base voltage, the inner axis steps the forced collector voltage,
and a point's setpoints are decoded from its index on demand.  So RAM is
O(axes) and INDEPENDENT OF POINT COUNT: a 4096-point run costs no more than a
10-point one, and there is no arrayed point structure to size, overflow or
run out of.

WHY A PUMP AND NOT A LOOP.  A sweep takes minutes.  A blocking loop would
stop serving HTTP, stop feeding the slave's watchdog and stop answering the
one request that matters most - the request to stop.  So seqPump() advances
exactly one phase per pass and returns, and every wait is a deadline compared
against millis() rather than a delay.

TWO SAFETY PROPERTIES ARE STRUCTURAL, NOT COMMENTED:

  * SQ_ENABLE IS REACHABLE ONLY FROM SQ_LIMITS, which is reachable only from
    SQ_ARM with the gates passed.  "Compliance before enable" is a property of
    the transition table.  There is no path that energizes an output without
    having set its limits first, because no such edge exists.
  * seqPanic() IS SYNCHRONOUS where seqAbort() is cooperative.  An abort is
    acted on at the next phase boundary, because the pump is the only thing
    that talks to the link and cutting into a multi-line group read desyncs
    the reply.  A panic cannot wait: a compliance violation found BY
    MEASUREMENT, or a link that has gone away, must drop the bias now.
    Waiting up to a second to remove a destructive bias is not a safety
    property, so the two are different functions and not one with a flag.
 **************************************************************************/
#pragma once

#include <Arduino.h>

#define SEQ_MAX_CURVES   8
#define SEQ_MAX_VCE    128

typedef enum {
  SQ_IDLE = 0, SQ_ARM, SQ_SAFE_PRE, SQ_LIMITS, SQ_ENABLE,
  SQ_SET, SQ_SETTLE, SQ_READ_REQ, SQ_READ_WAIT, SQ_RECORD, SQ_ADVANCE,
  SQ_DISABLE, SQ_SAFE_POST, SQ_DONE, SQ_ABORT, SQ_FAULT,

  // APPENDED, THOUGH IT BELONGS BETWEEN ADVANCE AND SET.  Inserting it in
  // logical order would renumber every phase after it, and the phase number
  // is published on /api/status and recorded by health.h across a reset - so
  // a stored run or a crash report from before the change would silently
  // decode as a different phase.  Appending keeps every existing number
  // meaning what it meant.  Same append-only reasoning as cfg_migrate().
  SQ_COOL
} SeqPhase;

typedef enum {
  CT_VERDICT_RUNNING = 0, CT_VERDICT_CLEAN, CT_VERDICT_PARTIAL,
  CT_VERDICT_ABORTED, CT_VERDICT_FAULTED
} CtVerdict;

typedef struct {
  uint8_t  slot_base;
  uint8_t  slot_coll;

  float    vbe[SEQ_MAX_CURVES];
  uint8_t  n_vbe;

  float    vce_min, vce_max;
  uint8_t  n_vce;

  // Point spacing along the V_CE axis: v = vce_min + span * t^vce_warp.
  // 1.0 is even spacing and is the default; above 1 crowds points toward
  // vce_min, where the knee is.  See vceAt() for why an exponent rather than
  // log spacing.
  float    vce_warp;

  float    ilim_coll_a;
  float    ilim_base_a;

  uint8_t  order;            // ctVisitIndex() policy
  uint32_t settle_ms;

  // Thermal recovery between points: both channels are driven to 0 V for this
  // long before each point's setpoint is applied.  0 disables it.
  //
  // WHAT IT FIXES.  Under ORD_INTERLEAVED adjacent-in-V_CE points are visited
  // far apart in time, so each one inherits whatever dissipation happened to
  // precede it, and on a curve drawing tens of milliwatts that shows up as
  // point-to-point chop in V_CE order.  Resting at 0 V first makes every
  // point start from a comparable thermal state, which is what removes the
  // scatter - not a longer settle, which only waits in the hot state.
  //
  // WHAT IT DOES NOT FIX, and this must not be oversold: the device is still
  // fully biased throughout the 150 ms conversion, so the junction still heats
  // DURING the measurement.  This makes the starting temperature repeatable;
  // it does not make the measurement isothermal, and it is not pulsed
  // measurement.
  uint32_t cool_ms;

  // Declared, never defaulted.  A plan that does not say what the DUT can
  // dissipate is refused rather than assigned a guess, because the guess is
  // the number that would let a gate pass.
  float    p_max_w;
} CtPlan;

// Fill a plan with the bring-up defaults.  Convenience for the HTTP layer,
// not a substitute for the gates - a defaulted plan is still gated.
void        seqPlanDefaults(CtPlan *p);

// Run every gate against a plan without touching hardware.  Returns 0 on
// pass, or a non-zero gate id; seqGateName() names it and seqGateWhy() gives
// the measured-against-limit detail.  THIS IS THE SAME FUNCTION the ARM phase
// calls - a gate you can only exercise by starting a real sweep is a gate
// nobody tests, so it is reachable from /api/sweep/dryrun as well.
uint8_t     seqGate(const CtPlan *p);
const char *seqGateName(uint8_t gate);
const char *seqGateWhy(void);

bool        seqStart(const CtPlan *p, uint32_t *runIdOut);
void        seqAbort(const char *why);      // cooperative
void        seqPanic(const char *why);      // immediate: outputs off now
void        seqPump(void);

SeqPhase    seqPhase(void);
bool        seqRunning(void);
uint32_t    seqRunId(void);
uint16_t    seqPointsDone(void);
uint16_t    seqPointsTotal(void);
uint32_t    seqElapsedMs(void);
uint32_t    seqEstimateMs(const CtPlan *p);
CtVerdict   seqVerdict(void);
const char *seqVerdictName(CtVerdict v);
const char *seqWhy(void);
const CtPlan *seqPlan(void);

// True while this sweep owns the channel, from ARM to DONE.  Manual force
// yields to a running sweep rather than fighting it for the DAC.
bool        seqOwns(uint8_t slot);
