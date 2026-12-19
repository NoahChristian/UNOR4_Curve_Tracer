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

// THE INSTRUMENT'S DECLARED ENVELOPE.  In the header rather than beside the
// gate that first used them, because they now have a second user: a manual
// setpoint applied from the live monitor must be held to the SAME limits as a
// planned one. The DUT does not know which route the volts arrived by, and a
// second copy of these numbers would make the gates advisory the first time
// one of the two was edited.
//
// The compliance window is what the hardware can actually do. Below 1 mA the
// limit DAC is uncalibrated and the limit is not trustworthy; above 40 mA is
// past the part. DUT power is NOT loosened by this - p_max_w is a separate
// gate with no default that passes.
#define GATE_ILIM_MIN_A     0.001f
#define GATE_ILIM_MAX_A     0.040f

// The source range.  WAS +-11 V, WHICH WAS A GUESS; this is the measured
// figure.  See docs/envelope-2026-11-21.md.
//
// The output compresses softly rather than clipping, so "the range" is where
// it still follows its setpoint, not where it stops moving.  Measured as the
// last commanded point staying within 5 mV of the linear fit:
//
//     slot 0   +13.300 V   -12.900 V     (stops moving at +13.744 / -13.089)
//     slot 1   +13.200 V   -12.800 V     (stops moving at +13.661 / -12.990)
//
// The NEGATIVE side binds, at -12.800 V, so +-12.5 V leaves 300 mV on the
// worst corner of the two boards on this bench. Kept symmetric although the
// positive side would allow +13.0: the gate applies to both channels and
// either polarity, slot roles change between plans, and a curve family gains
// nothing from asymmetric headroom.
//
// Margin is still wanted even though the clamp flag already marks any point
// whose setpoint was not reached - a third board could be worse than these
// two, and compression is gradual enough that data near the limit is subtly
// wrong rather than obviously missing.
#define GATE_V_MIN         -12.5f
#define GATE_V_MAX          12.5f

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
  SQ_COOL,

  // APPENDED FOR THE SAME REASON SQ_COOL WAS, and it belongs between RECORD
  // and ADVANCE.  The phase number is published on /api/status and stored by
  // health.h across a reset, so inserting these would make every run and
  // crash report written before today decode as a different phase.
  SQ_TEMP_REQ, SQ_TEMP_WAIT
} SeqPhase;

// THE TEMPERATURE ANCHOR INTERVAL, on a clock rather than a point count.
//
// Drift is a time phenomenon and point durations are not uniform: a static
// step reads every ~200 ms while a cooled step can take seconds, so "every
// N points" would oversample one and undersample the other. Anchoring on
// elapsed time gives a series with a usable axis whatever the plan does.
//
// 30 s against a 550 ms sample is under 2% of the run, and the first point
// and the last are anchored regardless so that every run has both ends.
#define SEQ_TEMP_MS   30000UL

// How the V_CE axis distributes its points.
//
// NAMED AFTER THE FIELD'S OWN VOCABULARY, not after what it is for.  SPICE has
// said LIN, DEC and OCT since the 1970s and every SMU says "linear /
// logarithmic / list", so a sweep that crowds its points gets described in
// those terms rather than in a word coined here.  An earlier version of this
// carried a single exponent called `vce_warp`; "warp" is established for
// distorting an axis in DSP and imaging but not for placing sweep points, and
// one exponent could not serve several curves at once anyway.
//
// THE PIECEWISE KINDS EXIST BECAUSE THE KNEE MOVES.  V_CE(sat) rises with
// collector current - measured on a BD139 at 0.12 V on the 0.7 mA curve and
// past 0.27 V at 32 mA - so the interesting span is not the same for every
// curve in a family, and a single smooth warp over-resolves the bottom curves
// while under-resolving the top ones.  A breakpoint with its own point budget
// lets the dense region be placed where the knees actually are.
typedef enum {
  CT_SWEEP_LIN = 0,      // even spacing; the default and the previous behavior
  CT_SWEEP_LOG,          // logarithmic; needs vce_min > 0
  CT_SWEEP_LIN_LIN,      // dense linear below the break, coarse linear above
  CT_SWEEP_LIN_LOG,      // dense linear below, logarithmic above
  CT_SWEEP_LOG_LIN,      // logarithmic below, linear above
  CT_SWEEP_LOG_LOG,      // logarithmic both sides of the break
  CT_SWEEP__COUNT
} CtSweepKind;

#define CT_SWEEP_IS_PIECEWISE(k) ((k) >= CT_SWEEP_LIN_LIN)

typedef enum {
  CT_VERDICT_RUNNING = 0, CT_VERDICT_CLEAN, CT_VERDICT_PARTIAL,
  CT_VERDICT_ABORTED, CT_VERDICT_FAULTED,

  // FINISHED, AND THE ROWS DO NOT MEASURE WHAT THE CLASS SAYS.  Today only a
  // self-linearity run where an output sat in its current limit: tied
  // outputs agree, so a limited one means they are not tied, or not only to
  // each other, and the difference recorded is a load, not a linearity.
  // Appended, so the values above keep their numbers.
  CT_VERDICT_INVALID
} CtVerdict;

// WHICH MEASUREMENT THIS PLAN IS, which decides the gates and the reduction
// and NOTHING about the control flow.
//
// Both classes set a bias, settle, read a group and record a row.  They
// differ in what moves between points: a curve family walks a V_BE x V_CE
// grid, a thermal run holds one bias and lets TIME be the axis.  That is why
// the row format needs no new fields - `curve` carries the phase instead of
// the curve index, and t_ms was always recorded.
typedef enum {
  CT_CLASS_CURVE = 0,     // I_C against V_CE, a family per V_BE
  CT_CLASS_THERMAL,       // I_C against time, through a power step

  // Instrument noise floor.  ZERO AXES - one setpoint, N samples - which is
  // the test of whether this abstraction is real rather than a curve engine
  // wearing extra fields.  It needs no new control flow: the thermal advance
  // rule already returns to a reading without moving the bias, and a noise
  // run is that with one phase and no step.
  //
  // IT MEASURES THE INSTRUMENT, NOT A DEVICE, which is why it is not an
  // optional extra: a noise figure for a DUT, a gain floor, and the outlier
  // threshold that marks a point unstable all divide by this number.  Until it
  // is measured each of those is PENDING rather than wrong.
  CT_CLASS_NOISE,

  // Cross-channel linearity.  Both channels are commanded to the SAME voltage
  // and both measure the node, so the difference between them is the sum of
  // their two errors.
  //
  // THE SUM, WHICH IS WHY THE RESULT IS NAMED inl_consistency_v AND NEVER inl.
  // Two channels cross-measured cannot separate their own contributions, and
  // three do not fix it either - the three pairwise differences are linearly
  // dependent (d12 + d23 + d31 = 0), the three-cornered-hat problem - so each
  // channel's INL is determined only up to a common additive function.  An
  // absolute figure needs an external reference this instrument does not have.
  // Reporting this as INL would be reporting half a measurement under the name
  // of a whole one.
  CT_CLASS_SELFLIN,

  // A two-terminal I-V: forward and reverse characteristic of a diode, an
  // LED, a junction, a varistor - anything with two leads and no control
  // terminal.  It is the curve class with the family removed, which is why it
  // needs no new engine: one V axis, current as the result.
  //
  // THE CATHODE RETURNS THROUGH THE SECOND CHANNEL HELD AT 0 V, NOT TO
  // GROUND, and that is the whole design decision here.  A disabled channel
  // on this hardware is not open - it pulls to about 2.76 V through roughly
  // 50 kOhm - so leaving the far end on a disabled output would put an
  // uncontrolled ~55 uA source across the DUT.  An ENABLED channel commanded
  // to 0 V is a stiff, known return instead.
  //
  // It buys a free check as well: both channels measure their own current, so
  // the two readings must be equal and opposite.  Any difference is current
  // going somewhere neither channel accounts for - a leakage path, a probe,
  // or a wiring mistake - and that is visible per point rather than inferred
  // at the end.
  //
  // ADDED AT THE END OF THIS ENUM DELIBERATELY.  `mclass` crosses HTTP as an
  // integer and is stored in every run's meta.json, so inserting a class in
  // the middle would silently relabel every run already on the board.
  CT_CLASS_DIODE,

  CT_CLASS__COUNT
} CtClass;

// WHAT A CARD IS DOING IN THIS PLAN.
//
// A role, not a slot number, because two cards named `base` and `collector`
// is a ceiling rather than a default: a diode has neither, a quad op-amp
// wants four terminals, and eight cards holding eight independent stimuli
// cannot be named at all.  The link layer was never the obstacle - `S <slot>`
// and `R <slotmask>` have always been card-agnostic - so this is the plan
// layer catching up with it.
//
// ROLES ARE THE ENGINE'S VOCABULARY AND DELIBERATELY SMALL.  They say what a
// card does electrically, never what the part is: `DRIVE` and `RETURN` serve
// a diode, a resistor and a capacitor alike, and the device's identity lives
// one layer up in the record's `dut` field.
typedef enum {
  CT_ROLE_NONE = 0,
  CT_ROLE_BASE,        // control terminal of a three-terminal part
  CT_ROLE_COLLECTOR,   // the terminal whose current is the result
  CT_ROLE_DRIVE,       // two-terminal: the driven end
  CT_ROLE_RETURN,      // two-terminal: held at 0 V, the way home
  CT_ROLE_PEER,        // tied to another card and driven with it
  CT_ROLE__COUNT
} CtRole;

#define CT_MAX_BIND  8      // the link's LINK_MAX_SLOTS; one card per slot

// One card's job and its own compliance.
//
// THE LIMIT LIVES HERE, PER CARD, and that is the part that does not scale
// any other way.  Two plan-wide limits worked only while there were exactly
// two cards with fixed roles; eight stimuli need eight limits, and a limit
// that belongs to a card is one the engine can check without knowing which
// class asked for it.
typedef struct {
  uint8_t card;        // slot number, as the inventory reports it
  uint8_t role;        // CtRole
  float   ilim_a;      // source and sink limit for this card
} CtBind;

/* ----------------------------------------------------------- step list --- */
//
// WHAT THE ENGINE ACTUALLY RUNS.  A step list is a short, bounded sequence of
// steps; a step says where every bound card sits, which one of them moves,
// what ends the step, and nothing about what is connected.  The class-shaped
// branches that used to live in SQ_SET and SQ_ADVANCE became a wrapper -
// seqStepsBuild() - that turns a plan into one of these, and the pump lost
// every mention of mclass.  See docs/architecture-channels-and-steps.md.
//
// GENERATORS, NOT MATERIALIZED POINTS, and that is forced rather than
// preferred.  Measured free heap on this host is 95 kB against a 4096-point
// ceiling; a point list at eight bindings would be about 512 kB.  So a step
// carries a GRID - ends, count, shape - and the engine decodes one index at a
// time, which is what keeps RAM at O(steps) and independent of point count.
//
// AND NO EXPRESSIONS, CONDITIONALS OR LOOPS.  The gates can only run at ARM,
// before any output is live, if the run's full extent is computable in
// advance.  A generator is finite and enumerable; a conditional is not.  A
// plan descriptor that grows into a scripting language makes the gates
// advisory, and the gates are the only thing between a plan and a cooked
// part.  The one place feedback enters is `servo` below, which cannot change
// the extent and carries a clamp the gate checks.

typedef enum {
  // Ends after `n` rows.  A grid sweep and a fixed-sample record are both
  // this; they differ only in whether anything moves between rows.
  CT_STEP_COUNT = 0,

  // Ends after `ms`, OR after `n` rows, whichever comes first.
  //
  // BOTH, DELIBERATELY.  The clock is the axis of a thermal record, so the
  // clock has to be what ends it - but a duration is not an extent, and the
  // flash and point-count gates need a number before the run starts.  So `n`
  // is the BOUND the gate was given and the clock is the intent, and the
  // guarantee the gate relies on (rows <= n) holds whichever fires.
  CT_STEP_TIME
} CtStepKind;

// The only feedback the engine performs, named rather than expressed.
//
// A servo reads a measurement and moves a setpoint, which is exactly the
// thing the static-extent rule forbids in general - so it is allowed only in
// this closed form: a known law, one card, and a clamp the engine verified at
// ARM.  It cannot add a row, remove a row, or leave the envelope.
typedef enum {
  CT_SERVO_NONE = 0,
  CT_SERVO_HOLD_POWER     // trim the card to hold its own V x I constant
} CtServo;

#define CT_MAX_STEPS        8
#define CT_STEP_NO_SWEEP 0xFF   // this step holds every card; nothing moves

// THE STEP-LIST FORMAT'S OWN VERSION, for the same reason the record has one.
//
// Nothing can refuse a list today - seqStepsBuild() is the only producer and
// it is compiled into this image, so producer and consumer cannot disagree.
// It is here because the check belongs in the engine BEFORE a list can arrive
// from anywhere else: the day one comes over HTTP or out of a file, an engine
// that cannot refuse a dialect it does not speak will half-execute it, and
// half of a bias plan is not a safe fraction of one.
#define CT_STEPLIST_VERSION 1

typedef struct {
  uint8_t  kind;                  // CtStepKind
  uint8_t  tag;                   // OPAQUE TO THE ENGINE; see below

  // Where each bound card sits for the whole step, indexed like CtPlan.bind.
  float    v_hold[CT_MAX_BIND];

  // The one binding that moves, as an INDEX INTO bind[] and never a slot
  // number, or CT_STEP_NO_SWEEP.  An index, because a step is written against
  // the plan's binding list and a slot number would have to be looked up
  // again at every use - and a lookup that misses has to invent an answer.
  uint8_t  sweep_ix;

  // Bindings that take the swept value too, bit k for bind[k].  Cards tied to
  // each other and driven together are peers with no leader, so "the other
  // one" is not addressable by role.
  uint8_t  track_mask;

  // The swept card's grid.  Same vocabulary as CtSweepKind, applied to a step
  // rather than to the plan, so two steps of one run could differ in shape.
  uint8_t  sweep_kind;            // CtSweepKind
  float    v_min, v_max, v_break;
  uint8_t  n_low;
  uint8_t  order;                 // ctVisitIndex() policy

  uint16_t n;                     // rows: the count, or the TIME step's bound
  uint32_t ms;                    // CT_STEP_TIME only

  uint8_t  servo;                 // CtServo
  uint8_t  servo_ix;              // which binding it trims
  float    servo_lo, servo_hi;    // its clamp, verified by the engine gate
} CtStep;

typedef struct {
  uint8_t  version;               // CT_STEPLIST_VERSION
  uint8_t  n_step;

  // HOW MANY BINDINGS THIS LIST WAS WRITTEN AGAINST.  Carried rather than
  // inferred, because v_hold, sweep_ix and track_mask are all indices into
  // the plan's binding list - so a list and a plan that disagree about the
  // count agree about nothing else either, and the engine gate can say so by
  // name instead of indexing past the end of one of them.
  uint8_t  n_bind;

  CtStep   step[CT_MAX_STEPS];
} CtStepList;

// `tag` IS THE SEAM THAT KEEPS THE ENGINE TYPE-BLIND.  The wrapper stamps
// each step with whatever it will need to make sense of the rows afterwards,
// and the engine copies it into RunRow.curve without interpreting it.  A
// curve family tags each step with its curve index; a thermal run tags its
// three steps with CT_TH_*; a run with one step tags it 0.  That is what
// `curve` has always carried - this only says so.

// The functions that build and read a step list are declared below CtPlan,
// with the rest of the sequencer's interface - they take one.

// Thermal phases, stored in RunRow.curve so one run file holds all three.
#define CT_TH_BASE   0    // low power, establishing the baseline
#define CT_TH_STEP   1    // stimulus on
#define CT_TH_RELAX  2    // stimulus off

typedef struct {
  uint8_t  mclass;        // CtClass

  // THE API'S SPELLING, NOT THE ENGINE'S.  These name two cards by the roles
  // a bipolar transistor gave them, and they are kept because every stored
  // run and every script says `slot_base=`/`slot_coll=`.  They are read ONCE,
  // by seqBindDerive(), and nothing in the sequencer touches them again - it
  // reads bind[] below.  See docs/architecture-channels-and-steps.md.
  uint8_t  slot_base;
  uint8_t  slot_coll;

  // WHICH CARD DOES WHAT, which is what the engine actually runs on.  A card's
  // job is a property of the plan rather than of its name, so a measurement
  // needing one card or eight is the same machinery with a different list -
  // and the pairs that used to be written out twice (set both, enable both,
  // read both) became loops over this.
  CtBind   bind[CT_MAX_BIND];
  uint8_t  n_bind;

  float    vbe[SEQ_MAX_CURVES];
  uint8_t  n_vbe;

  float    vce_min, vce_max;
  uint8_t  n_vce;

  // How the V_CE axis distributes its points.  See CtSweepKind; the grid
  // itself is a step's, built from these by seqStepsBuild().
  //
  // THE PURPOSE IS KNEE GRANULARITY - spending points where a curve bends and
  // saving them where it is flat.  That is deliberately not what the parameter
  // is NAMED, because the mechanism is a sweep type and the field has standard
  // words for those; the intent belongs in the label on the page and in this
  // comment, not in an invented term.
  uint8_t  vce_sweep;        // CtSweepKind
  float    vce_break;        // piecewise breakpoint, volts
  uint8_t  vce_n_low;        // points at or below the breakpoint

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

  // Additional rest, in milliseconds PER WATT the DUT just dissipated.
  //
  // WHY A FIXED REST CANNOT SERVE A FAMILY.  The slow drift is the case
  // warming, which follows AVERAGE power - P times the duty cycle
  // t_bias/(t_bias + t_rest).  Holding that average equal across curves
  // therefore needs t_rest proportional to P.  Measured on a BD139 with a
  // flat 600 ms: the 3.65 mA curve's visit-order drift fell 52% while the
  // 31 mA curve's fell 17%, and the two curves' drifts stood in the same 8.6:1
  // ratio as their powers.  One number cleaned up the bottom of the family and
  // left the top of it ragged.
  //
  // THE POWER USED IS THE ONE JUST MEASURED, not an estimate of what comes
  // next.  The rest exists to shed the heat the previous point deposited, so
  // the previous point's own V x I is not an approximation here - it is the
  // quantity itself.
  uint32_t cool_per_w_ms;

  // --- CT_CLASS_THERMAL only ------------------------------------------------
  //
  // The stimulus is a POWER STEP, and the three phases exist because a step
  // response needs a baseline taken BEFORE it.  Measuring the reference after
  // the stimulus has begun reads the response against a point already partway
  // up itself - on this bench that reported 0.97 degC where the true rise was
  // 2.14 degC.
  //
  // vce_low is the approximated zero.  It is not zero because the thermometer
  // IS a current, so measuring at all needs some bias; it does not have to be
  // zero because theta comes from a DIFFERENCE and any rise it causes is
  // present in both states.  Its floor is not noise but SATURATION: below
  // V_CE(sat) the collector current stops being independent of V_CE and the
  // thermometer starts reading the stimulus.
  float    vce_low;
  uint32_t base_s;        // baseline duration
  uint32_t step_s;        // stimulus on
  uint32_t relax_s;       // stimulus off

  // Trim V_CE to hold V_CE x I_C constant through the step.
  //
  // Without it the step is not a step: at fixed V_BE the current rises with
  // temperature, so the power rises too - measured here as +15% across one
  // run - and the response is to a ramp.  Holding power with V_CE rather than
  // holding current with V_BE is deliberate: it leaves I_C free to act as the
  // thermometer at 6.5 nA, where servoing V_BE would make the thermometer the
  // DAC and quantize it to 0.34 degC.
  uint8_t  hold_power;

  // --- CT_CLASS_NOISE only --------------------------------------------------
  //
  // How many samples to take at one setpoint, and at what voltage.
  //
  // THE BAND IS SET BY THE RECORD, NOT BY A CHOICE.  The low end is
  // 1/(n_samples x sample period) and the high end is the conversion filter's
  // noise bandwidth, about 3 Hz for the 150 ms 1X window.  So the
  // conventional 0.1 to 10 Hz figure is NOT reachable - the 10 Hz end is above
  // the filter - and the report names the band actually measured rather than
  // the one a datasheet would quote.
  uint16_t n_samples;
  float    noise_v;       // the setpoint to sit at while sampling

  // --- CT_CLASS_SELFLIN only ------------------------------------------------
  //
  // Both channels are driven to the same voltage, swept vce_min..vce_max in
  // n_vce steps, and the residual of (v_a - v_b) about a straight line is the
  // result.  No DUT is connected and none may be: the two outputs are wired to
  // each other.
  //
  // THE COMPLIANCE IS THE SAFETY PROPERTY HERE.  Two voltage sources tied
  // together push current at each other in proportion to how much they
  // disagree, so ilim_coll_a bounds what their disagreement can do.  A
  // generous limit on this plan is not generosity, it is two amplifiers
  // fighting.
  float    selflin_ilim_a;

  // Declared, never defaulted.  A plan that does not say what the DUT can
  // dissipate is refused rather than assigned a guess, because the guess is
  // the number that would let a gate pass.
  float    p_max_w;
} CtPlan;

// Fill a plan with the bring-up defaults.  Convenience for the HTTP layer,
// not a substitute for the gates - a defaulted plan is still gated.
// What a plan starts as, before the caller's fields are overlaid.  Returns
// the SAVED defaults when there are any, so everything that builds a plan -
// the web form, a dry run, tools/runclass.py - inherits them without knowing
// this exists.
void        seqPlanDefaults(CtPlan *p);

// Load the saved defaults.  Call once from setup(), before anything builds a
// plan; until it runs, seqPlanDefaults() hands out the compiled values.
void        seqDefaultsBegin(void);

// Persist a plan as the new defaults, or drop back to the compiled ones.
// Saving does NOT validate: the gates are the validator and they run where
// the link and the inventory are known, so a bad saved default is refused by
// name when used rather than silently replaced here.
bool        seqDefaultsSave(const CtPlan *p);
bool        seqDefaultsClear(void);
bool        seqDefaultsStored(void);     // true if they came from flash

// THE RECORD FORMAT'S OWN VERSION, carried by every run.
//
// Bumped when the shape of meta.json or points.csv changes - a column added
// or moved, a field renamed, the binding table arriving.  Without it a record
// written today and a reader written later have no defined relationship, and
// the failure is silent: the reader finds the fields it knows and quietly
// misreads the rest.
//
// SEPARATE FROM THE DEVICE VERSION BELOW, because they move independently.
// The format can change while the device package does not, and a new device
// package can be written against an unchanged format.  One number for both
// would force a bump on every run record whenever either moved.
//
// The discipline is whoami's, which this bench already runs: a reader that
// knows major N reads every N.xxx, and anything else is refused by name
// rather than half-parsed.
// 1 -> 2 when meta.json gained the `bind` table.  Additive, so a v1 reader
// that ignores unknown keys still works - but the doc names "the binding
// table arriving" as a bump, and a version that only moves on breaking
// changes tells a reader nothing about what it can expect to find.
//
// 2 -> 3 when points.csv stopped having fixed transistor-named columns and
// started naming one group per bound card.  THIS ONE IS BREAKING: a reader
// written against `vbe,ib,vce,ic` finds none of them. That is the point of
// having the number.
//
// 3 -> 4 when the run directory gained steps.json - the list the engine
// actually executed, beside the plan it was built from.  Additive to a
// reader that ignores a file it does not know, and bumped anyway for the
// reason stage 1 argued: a version that moves only on breaking changes tells
// a reader nothing about what it can expect to find.  One row semantic moved
// with it, and it is why this is not purely cosmetic: `idx` on a step where
// nothing sweeps is now the row's position in that step, where it used to be
// an index into a voltage grid the run never visited.
#define CT_RECORD_VERSION   4

// Fill bind[] from the plan's class and its two named slots.  Call after
// parsing and before gating; the engine reads bind[] and nothing else.
//
// Derivation rather than caller-supplied bindings, for now: every existing
// script and every stored plan speaks slot_base/slot_coll, and a flag day
// would strand them.  A `bind=` argument joins this at stage 3.
void        seqBindDerive(CtPlan *p);

/* -------------------------------------------------- building a step list -- */

// Turn a plan into the list that measures it.  THE WRAPPER, and the only
// place left that knows what a class means.
void        seqStepsBuild(const CtPlan *p, CtStepList *out);

// The swept card's voltage at a position within a step, and the grid index
// the ordering policy mapped it to.  A static step has neither.
float       seqStepVoltage(const CtStep *s, uint16_t visit, uint16_t *idxOut);

// The list as a JSON object, for the run record.  WHAT WAS EXECUTED, as
// against the plan, which is what was asked for.
int         seqStepsJson(const CtStepList *l, char *b, size_t cap);

// The running run's list, or an empty one.  Read-only.
const CtStepList *seqSteps(void);

// Points at or below the piecewise breakpoint, with 0 resolved to half.
// ONE DEFINITION because two users need it - the HTTP layer fills the plan
// field the record stores, and the wrapper fills the step's own grid - and
// the same expression written twice is the drift this repo has paid for.
uint8_t     seqVceNLow(const CtPlan *p);

// The card doing a job, or 0xFF if nothing in this plan does it.  0xFF rather
// than 0, because 0 IS A VALID SLOT and a missing role returning it would
// quietly drive the wrong card.
uint8_t     seqBindCard(const CtPlan *p, uint8_t role);
const CtBind *seqBindOf(const CtPlan *p, uint8_t role);

// Every bound card as a slotmask, for the group read.
uint8_t     seqBindMask(const CtPlan *p);

// Which binding carries the result - the card whose current IS the
// measurement.  By role, never by index.
uint8_t     seqResultBind(const CtPlan *p);

const char *seqRoleName(uint8_t role);

// What was being measured, as a name rather than as an inference from
// `mclass`.  DERIVED from the class today and caller-declared from stage 3;
// see docs/architecture-channels-and-steps.md.  Naming it now means a run
// stored today stays readable when the derivation goes away.
const char *seqDutName(uint8_t mclass);
uint16_t    seqDutVersion(uint8_t mclass);

// The plan as a JSON object, `{...}` with no trailing comma.  ONE
// DEFINITION, used by the run's meta.json and by the defaults route: two
// serializers for one struct is the drift this repo has already paid for.
// Returns the length written, or a value >= cap if it did not fit.
int         seqPlanJson(const CtPlan *p, char *b, size_t cap);

// Run every gate against a plan without touching hardware.  Returns 0 on
// pass, or a non-zero gate id; seqGateName() names it and seqGateWhy() gives
// the measured-against-limit detail.  THIS IS THE SAME FUNCTION the ARM phase
// calls - a gate you can only exercise by starting a real sweep is a gate
// nobody tests, so it is reachable from /api/sweep/dryrun as well.
//
// TWO TIERS INSIDE, AND THE SPLIT IS THE POINT.
//
//   wrapper tier   device semantics: is one bias right for a thermal run, is
//                  a diode's return limit above its forward limit, are there
//                  enough samples for the band this will claim, must this
//                  class declare p_max_w at all.  Knows what the part is.
//   engine tier    the envelope: every voltage the step list will command,
//                  every card's compliance, the declared power, the settle
//                  floor, the row count, free flash.  Knows nothing about
//                  the device, and enumerates rather than trusting a range.
//
// THE ENGINE NEVER TRUSTS THE WRAPPER.  A wrapper is a generator - possibly a
// future one, possibly someone else's - so the engine re-walks the list it
// was handed, step by step and index by index, and checks the voltages that
// will actually be commanded rather than the plan's stated range.  A wrapper
// bug that produced a setpoint outside the window is therefore caught by the
// thing that computes the setpoints, not by the thing that described them.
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

// The longest rest any point was actually given.  Reported because the
// per-watt term is decided from a measurement, so no estimate can state it.
uint32_t    seqCoolMaxSeenMs(void);
uint32_t    seqEstimateMs(const CtPlan *p);

// Rows this plan will produce: the step list's extent, summed.  Use this
// rather than n_vbe * n_vce, which is only the curve family's arithmetic.
uint32_t    seqPlanPoints(const CtPlan *p);
CtVerdict   seqVerdict(void);
const char *seqVerdictName(CtVerdict v);
const char *seqWhy(void);
const CtPlan *seqPlan(void);

// True while this sweep owns the channel, from ARM to DONE.  Manual force
// yields to a running sweep rather than fighting it for the DAC.
bool        seqOwns(uint8_t slot);
