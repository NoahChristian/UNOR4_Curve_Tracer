# Channels, steps, and versioned records

2026-11-22. A design note, written before any of it is built, so the argument
can be had against prose rather than a diff. Stage 1 is implemented; stages
2 to 4 are not.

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

**Stage 2 - roles replace the two named slots.** `bound[8]`, role to card.
This is what actually unblocks eight cards, and it is confined to the 4 files
that mention `slot_base`/`slot_coll`.

**Stage 3 - per-class payloads.** Class-specific fields move out of the flat
struct into a versioned per-class blob, so a diode run stops recording
`base_s`. The CSV header becomes binding-derived at the same time, because
both are the same change seen from two ends.

**Stage 4 - the step list**, with the static-extent rule intact and the gate
split above.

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
