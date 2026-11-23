# Channels, steps, and versioned records

2026-11-22, with stages 2 to 4 recorded as they landed. A design note written
before any of it was built, so the argument could be had against prose rather
than a diff. All four stages are now implemented; the staging section at the
bottom says what each one turned out to cost and what it exposed.

## The problem

`CtPlan` is one flat struct naming exactly two roles:

```c
uint8_t  slot_base;
uint8_t  slot_coll;
```

and carrying every measurement class's fields side by side — 27 of them, no
unions, no per-class payload. The class selects which fields are *read*, never
which exist.

Three consequences, all of them already visible rather than predicted:

**Adding a class taxes every other class.** A field meaningful to one class is
carried by all five and recorded in every run. A diode run on this bench
stores `base_s:150, step_s:300, relax_s:300, hold_power:1, n_samples:256,
noise_v:0.0, selflin_ilim_a:0.001` — seven fields it never reads.

**Two roles is a ceiling, not a default.** The diode class already had to
press `slot_coll` into service as "the drive" and `slot_base` as "the return".
A quad op-amp wants V+, V-, output force and an error readback; eight cards
holding eight independent stimuli cannot be named at all. The link layer is
not the obstacle — `S <slot> ...`, `R <slotmask>`, `LINK_MAX_SLOTS 8` and the
slave's `gSt[8]` are already card-agnostic and already 8-wide. **The ceiling is
entirely in the plan layer**, in 43 references across 4 files.

**The row format is transistor-shaped and fixed-width.**

```
seq,curve,visit,idx,t_ms,vbe_cmd,vce_cmd,vbe,ib,vce,ic,
vbe_code,ib_code,vce_code,ic_code,skew_ms,clamp
```

A diode run is not padding those with NaN; it is filling `vbe` and `ib` with
the *return channel* under a name that means nothing for a diode. That is
worse than emptiness, because a reader cannot see it. And 17 fixed columns
cannot express 8 cards however they are named.

**None of this is new.** The plan this project started from specified
`bound[8]` with roles bound per sweep — `ROLE_FORCE_V`, `ROLE_SUPPLY`,
`ROLE_PROBE`, `ROLE_STIMULUS` — so that a card's job is a property of the plan
rather than of its name. The implementation shipped two hardcoded slots. This
note is mostly a plan to undo that shortcut.

## The shape

Three layers, each ignorant of the one above it.

```
  wrapper        knows the DEVICE: a BJT, a diode, a quad op-amp.
  (versioned)    Generates a step list; knows how to present the result.
       |
       v  step list + bindings
  engine         knows POINTS and ACTIONS. Executes bindings and dwells,
                 enumerates the list, enforces the envelope. Never learns
                 what a transistor is.
       |
       v  S <slot> <v> <isrc> <isnk>  /  R <slotmask>
  cards          know VOLTS and AMPS, set and read, per card.
```

The bottom layer already works this way. The top layer does not exist. The
middle layer exists but branches on `mclass` in four places — `seqGate()`,
`seqPlanPoints()`, `SQ_SET`, `SQ_ADVANCE`. **If the wrapper emits the step
list, all four branches disappear**, and the engine stands in the same
relation to the measurement as the RA4M1 already stands to the host: it owns
the mechanism and has no opinion about the purpose.

**As built, three of the four did.** `SQ_SET`, `SQ_ADVANCE` and
`seqPlanPoints()` have no `mclass`; `seqGate()` kept its class knowledge and
was *split* instead, into the two tiers below plus a hardware tier — because
"is one bias right for a thermal run" is a question only the wrapper can
answer, and deleting it would have deleted a check rather than moved one. The
prediction was right about the engine and wrong about the gate, and the gate
is the half that mattered.

### What a step is

A step binds cards and says what to do and for how long. Roughly:

```
step {
  bind[]   : (card, role, v_set, i_src_lim, i_snk_lim)
  action   : SET | SETTLE | READ | HOLD | SAFE
  dwell_ms
  read_mask
  tag              // carried through to the row, for the wrapper to read back
}
```

`tag` is the seam that keeps the engine type-blind: the wrapper stamps each
step with whatever it will need to make sense of the rows, and the engine
copies it through without interpreting it. That is what `curve` does today
for the thermal class's three phases, generalized.

### Generators, not expressions

A step list may contain **bounded generators** - "sweep card 0 from a to b in
n points, reading mask M". It may not contain expressions, conditionals or
loops.

That line is not aesthetic. The gates can only run at ARM, before any output
is enabled, if the run's full extent is computable in advance. A generator is
finite and enumerable; a conditional is not. **A plan descriptor that grows
into a scripting language makes the gates advisory**, and the gates are the
only thing between a plan and a cooked part.

## Where the gates live

Two tiers, and the split is the point.

| Tier | Checks | Needs to know |
|---|---|---|
| **Engine** | voltage window, compliance window, per-card power, settle floor, point count, free flash | nothing about the device |
| **Wrapper** | is this `p_max_w` right for this part, is a probe loading a summing node, is the reference warm | everything about the device |

With one rule that must not bend:

> **The engine never trusts the wrapper.** A wrapper is a generator - possibly
> a future one, possibly someone else's - so the engine re-checks the envelope
> on every step it was handed, by enumeration, at ARM.

Today both tiers are tangled in one `seqGate()` that branches on class. The
split is better than what exists, independent of whether anything else here
gets built.

## The RAM constraint, and two ways past it

Measured on the running host: **95 kB free heap, 71 kB minimum, 53 kB largest
block**, against `GATE_POINTS_MAX` of 4096.

A fully materialized step list at eight bindings per step is about **512 kB**.
Two bindings is about 164 kB. **A step list cannot live in RAM at this
instrument's scale.** That is precisely why the current engine decodes points
on demand by mixed-radix decomposition and keeps RAM at O(axes) rather than
O(points).

Two resolutions, both preserving "extent knowable at ARM":

1. **Generators in the list.** The list stays short - one entry per axis
   rather than per point - and the extent is computed, not stored. Less work,
   and the engine already does this.
2. **The list lives in LittleFS.** Scanned once at ARM to gate it, then
   streamed during the run. 512 kB fits the 1.5 MB filesystem, and a file is
   as enumerable as an array.

(2) is the more faithful reading of a step list and the storage is there.
(1) is cheaper and is what exists. They are not exclusive: generators keep the
common case in RAM, and a file handles a list that cannot be generated.

## Reporting is polymorphic, and the record has to say so

The result shape depends on the device and the test, so a fixed schema is
either padded or lying. Today it is lying, as above.

The shape this wants:

- **`points.csv` header generated from the bindings** - `t_ms,seq,idx` then
  `c<N>_v,c<N>_i,c<N>_vcode,c<N>_icode` for each bound card, then `skew_ms`,
  `clamp`, `tag`. Mechanical, and it widens to eight cards without inventing
  names.
- **`meta.json` carries the binding table**, so a reader learns that `c0` was
  the collector of a BJT rather than having to infer it from a column name.

The CSV stops asserting semantics; the wrapper supplies them. A diode run
carries two cards' columns and no thermal fields at all.

### Two versions, not one

- **`dut`** - which device package this is, and its version. This is what lets
  a parser written today read a record written by hardware that does not exist
  yet, and read an old record after the package has moved on.
- **`record`** - the meta/CSV format itself. Without this a 1.x record meeting
  a 2.x reader has no defined behavior.

A step-list format version joins them when stage 4 lands, for the same reason:
an engine must be able to refuse a list it does not speak, cleanly, rather
than half-execute it.

**There is a worked example on this bench already.** whoami, schema 1.0005,
negotiates a major version and answers one it cannot emit with the preamble
alone - which counts as a *successful read*, not an error. The same discipline
applies here: a reader that knows version N reads every N.xxx, and anything
else is refused by name.

**A MISSING `schema` BLOCK IS A VERSION, NOT A GAP.** Records written before
stage 1 have no `schema` key, and that is the defined reading of record
version 0 — a transistor-shaped fixed-width CSV with `dut` inferable only
from `mclass`. Verified against a real pre-change run still on the board
beside three versioned ones. A reader therefore needs no heuristics: key
absent means 0, and every later record says what it is.

**`mclass` is an unversioned integer today**, stored in every `meta.json`.
`CT_CLASS_DIODE` was appended at the end of the enum specifically because
inserting one would have silently relabeled every run already on the board.
That is a comment doing a schema's job.

## Staging

**Stage 1 - version the records. DONE.** `meta.json` carries a `schema`
object naming the record version and the device under test. Ten lines, no
behavior change, and every run from today is self-describing whether or not
anything below is ever built. It gets cheaper the sooner it is done and more
expensive with every run that accumulates without it.

**Stage 2 - roles replace the two named slots. DONE.** `CtBind bind[8]`, each
entry a card, a role and **its own compliance limit**. Derived from the class
and the two named slots, which stay as the API's spelling so no script or
stored plan is stranded; the engine reads the bindings and nothing else. The
pairs that used to be written out twice - set both, enable both, read both -
are loops, and the gates enumerate the list rather than checking two fields,
so a plan binding one card or eight is checked the same way. Record 2.

**Stage 3 - the row format. DONE, in its visible half.** `points.csv` names
one column group per bound card (`c0_vcmd,c0_v,c0_i,c0_vcode,c0_icode`),
**by card rather than by position**, so a column joins to the `bind` table.
Record 3, and this one is breaking: a reader written against `vbe,ib,vce,ic`
finds none of them.

Three things fell out of it:

- **The server reshapes both formats into one.** `/api/run?fmt=json` emits
  `ch:[{card,vcmd,v,i}, ...]` whether the file is record 3 or older, so the
  browser never branches on a version. The legacy branch is selected by
  reading the HEADER, never by counting columns - both are 17 wide for two
  cards, and the old layout puts its two commanded voltages together where
  the new one interleaves them, so a counting parser produces numbers that
  plot.
- **`tools/rowreader.py`** is the one reader for both shapes; `chop.py` and
  `reduce_family.py` go through it. Verified by running both against a
  legacy file and a record-3 file: beta agreed at 131/133 across them.
- **The browser reconstructs a binding table for pre-binding records** from
  `slot_base`/`slot_coll`/`mclass`, mirroring `seqBindDerive()` *as it stood
  at record 2*. It is deliberately frozen: it describes files already
  written, which cannot change.

**Stage 3's other half - per-class payloads - is NOT done, and is deferred
rather than forgotten.** Moving class fields out of the flat `CtPlan` into a
versioned per-class blob would change the saved-defaults NVS layout, every
`k=v` the HTTP API accepts, and both script drivers - a flag day that buys
internal tidiness and no record quality, because the record is already clean.
The inert fields a diode run still stores in `meta.json` (`base_s`,
`n_samples`) are a cosmetic cost in a file nothing parses by position.

**Stage 4 - the step list. DONE.** `CtStepList`: up to eight `CtStep`, each
saying where every bound card sits, which one of them moves over what grid,
and what ends the step - a row count, or a duration with a row count as its
bound. `seqStepsBuild()` is the wrapper and the only thing left that knows
what a class means; the engine below it has **no `mclass` at all**.

Record 4, and the run directory gained `steps.json` - what was executed,
beside the plan it was built from.

### What actually collapsed

Eight branches became two questions.

| Class | Steps | What moves | What ends a step |
|---|---|---|---|
| curve | one per V_BE | the collector | its row count |
| thermal | three | nothing | the clock, bounded by rows |
| noise | one | nothing | its row count |
| selflin | one | one peer, the rest track it | its row count |
| diode | one | the drive | its row count |

`SQ_SET` now holds every card where the step says and moves the one it
sweeps. `SQ_ADVANCE` asks: is the step over, and did anything move. Every
class's advance rule was one of the four combinations of those two answers,
which is why each had to be written out, and why the diode class arrived
carrying its own copy of one of them.

**`seqDriveRole()` is gone, and its absence is the measure of the stage.**
The engine addressed cards by role - `BASE` here, `COLLECTOR` there, `DRIVE`
and `RETURN` for a diode - so every setpoint site had to know which roles its
class had bound. Roles now stop at the wrapper: it writes voltages into a step
by role once, and the engine drives `bind[k]` for every `k` without asking
what `k` is for.

### The gate split, and the one rule that does not bend

Three tiers now, in this order:

- **hardware** - the cards named exist, are on the link, pass their cal
  self-check, and no card is bound twice. Belongs to neither tier below: a
  card's presence is not a device semantic and not an envelope.
- **wrapper** - is this plan a sensible description of the measurement it
  claims to be. One bias for a thermal run; a diode's return limit not below
  its forward limit; enough samples for the band the result will name; a grid
  shape that spans what it says it spans; whether a DUT exists to declare a
  power for at all.
- **engine** - the envelope, **against the step list rather than against a
  description of it**.

> The engine never trusts the wrapper.

Which is now a mechanism and not a sentence. The old gate checked `vce_min`
and `vce_max` and trusted the grid between them. The engine tier walks **every
index of every step** and asks what voltage will actually be commanded - a few
thousand float evaluations, once, at ARM. A generator with a bug (a
logarithmic segment overshooting, a breakpoint splitting wrong, a future
wrapper nobody here wrote) is caught by the thing that computes the setpoints
rather than by the thing that described them.

Three gates that were per-class became one:

- **Row count.** `n_vbe * n_vce` was right for a family and wrong for
  everything else. Thermal had its own ceiling a few lines up; the two no-DUT
  classes had **none at all**, because they returned from the gate before
  reaching it. All five now sum the step list's extent against one number, and
  a sixth class inherits it.
- **Free flash**, for the same reason and off the same sum.
- **Compliance**, per card from its own binding rather than from two named
  plan fields.

### Bounded feedback: the servo is declared, not expressed

The constant-power trim is the one place a measurement moves a setpoint, which
is exactly what the static-extent rule forbids in general. So it is allowed
only in a closed form: a named law (`CT_SERVO_HOLD_POWER`), one binding, and a
clamp the engine tier verified at ARM. It cannot add a row, remove a row, or
leave the envelope. A step list still contains no expressions, conditionals or
loops.

### Three defects the refactor exposed

None of these is a step list; each is something the two-channel shape was
hiding.

- **`v_cmd` was not per card.** The row writer chose between two floats with
  `(k == result) ? vce : vbe`, so every card that was not the result recorded
  the same commanded voltage - true for two cards and silently wrong for
  three, in the column a reader would use to tell a held card from a swept
  one. Nothing has run three cards yet, so no stored file is affected.
- **The compliance panic checked one card against another card's limit.** It
  tested the result card alone, against the plan-wide `ilim_coll_a`. A base
  card driven into its own limiter was not checked, and the one card that was
  got compared against a field belonging to a different card the moment the
  two differed. Now every card against its own limit, and on magnitude: a
  limiter failing into a negative current is still failing.
- **`idx` on a static step was an index into an axis the run never visited.**
  A 256-sample noise record's `idx` column walked a 17-point V_CE grid it had
  no relationship to. It is now the row's position in the step. Part of why
  the record version moved.

**`skew_ms` is now the spread across every bound card** rather than the gap
between two of them - identical at two cards, since the span of two stamps *is*
their difference, and the only definition that keeps meaning the same thing at
eight. A two-card difference generalized would have had to pick a reference
card, and whichever it picked would understate the spread.

### What is NOT proven, and why

Five of the engine tier's refusals can be fired from `/api/sweep/dryrun` by
planting a violation, and were. **Four cannot be fired by any input**, because
`seqStepsBuild()` is the only producer of a step list and it is compiled into
the same image:

- a step list whose version this engine does not speak
- a list built against a different binding count than the plan's
- a step sweeping or tracking a binding the plan does not have
- a servo clamp outside the envelope

They exist for the day a list arrives from somewhere else - over HTTP, or out
of a file, which is resolution (2) in "The RAM constraint" above. **They are
unexercised, and that is recorded here rather than implied to be covered**,
because this bench's own rule is that a control never seen to fire has not
been tested. The way to exercise them is to give the engine a second producer;
until there is one, the correct reading is that the refusal is written but
unproven.

The one structural relation that *is* proven is `CT_MAX_STEPS >=
SEQ_MAX_CURVES`, as a `static_assert` - verified by lowering `CT_MAX_STEPS` to
4 and watching the build fail. Without it a nine-curve family would have been
truncated to eight steps and completed cleanly, short.

## What this does not buy

Going eight-wide is not only a plan-shape change:

- **`dut_power` checks one `p_max_w` against one channel.** Eight independent
  stimuli need per-device power accounting, which is a new gate, not a
  refactor of an old one.
- **`skew_ms` becomes an eight-way spread** rather than a two-way one, and
  what a reader should do with that is an open question.
- **The anchor and drift machinery assumes one axis.** Interleaved ordering,
  anchor cadence and the drift verdict are all defined over a single swept
  axis.

None of those are free consequences of the refactor. They are work it exposes.
