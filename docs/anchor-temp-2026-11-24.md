# result - temperature anchors in a run, and what the first one measured

**The anchor mechanism works, and its first use found something.** Run 88, a
BD139 curve family, 72 points in 41 s, verdict clean. Raw anchors in
[`anchor-temp-run88-2026-11-24.capture.csv`](anchor-temp-run88-2026-11-24.capture.csv)
(unedited, as `/api/run/temp?id=88` served it).

Plan: `mclass=0 vbe=0.60,0.62,0.64 vce_min=0 vce_max=8 n_vce=24 vce_n_low=12
ilim_coll_a=0.020 ilim_base_a=0.002 p_max_w=0.300 cool_ms=0 cool_per_w_ms=0`.

## The anchors fired exactly where they were designed to

| | t | seq | curve | Why this one |
|---|---|---|---|---|
| 1 | +0.0 s | 1 | 0 | **first point**, anchored unconditionally |
| 2 | +30.5 s | 58 | 2 | **the 30 s clock** |
| 3 | +38.6 s | 72 | 2 | **last point**, anchored unconditionally |

Gaps of 30.5 s and 8.1 s: the clock fired on time, then the final point
anchored 8 s later regardless, which is what guarantees a run has both ends.
Every plausibility flag on every row is 1 - all four converters were really in
temperature mode, all four reported a temperature.

## What it measured: the converters warm, and the host cannot see it

Rise from the first anchor to the last, at 131 µK per code:

| Sensor | First | Last | Rise |
|---|---|---|---|
| slot 0 V converter | 2158227 | 2163046 | **+632 mK** |
| slot 0 I converter | 2135870 | 2147823 | **+1567 mK** |
| slot 1 V converter | 2148846 | 2154041 | **+681 mK** |
| slot 1 I converter | 2150732 | 2161500 | **+1412 mK** |
| host die | 39.30 °C | 39.30 °C | **nothing** |

Three things worth keeping.

**The rise is real, by a wide margin.** Repeatability was measured the same day
at 5-30 mK ([`converter-die-temp`](converter-die-temp-2026-11-24.md)), so a
632-1567 mK rise is 20 to 300 times the noise. A 39 s sweep warms its own
converters by one to one and a half degrees.

**The current converters warm about 2.2x more than the voltage converters**, on
both boards and by a similar ratio. That is the physically expected answer
rather than a surprise: the current channel's 10 Ω shunt carries the DUT
current, and the output stage delivering it sits beside that converter. The
pattern repeating across two independent boards is what makes it a property of
the card rather than of one part.

**The host's own die reported 39.30 °C at every anchor - three identical
readings while the measuring elements moved more than a degree.** That is this
instrument's weakest sensor demonstrating its own limit in the clearest
possible way: ~1 °C quantization on a different board cannot see a 0.6-1.6 °C
rise happening inside the converters. The argument for reading the converters'
own sensors was made on paper the day before; this is the measurement that
settles it.

## What it does not say

`[PENDING: whether any of this moves a reading. A sweep's drift is now
attributable in principle, but no run has yet been reduced against its own
anchor series to show how much of a V or I drift is instrument and how much is
DUT. That is the next use of this file, not a result of it.]`

Absolute temperature is still PENDING for the same reason as everywhere else:
no R0 per converter, so these are codes and deltas. Nothing above needs an
absolute value - every claim is a change.

## Two things the run found that are not about temperature

### The board's saved defaults were un-runnable - fixed

The first dry-run refused with
`settle_floor: cool_per_w_ms=100000 exceeds 60000 ms/W`, so **a run started
from the saved defaults with nothing overridden was refused by a gate.**

Where the fault was is worth being exact about, because all three candidates
were defensible and two were innocent:

- **The gate is right.** `GATE_COOL_PER_W_MAX` is 60000 ms/W.
- **The compiled default is right.** `seqPlanCompiled()` sets
  `cool_per_w_ms = 0`, commented "the power-scaled part, also off by default".
- **The value saved in this board's non-volatile storage was wrong**, at
  100000. Since it exceeds the cap, no run using it can ever have passed a
  gate, so it was never a working setting - a value saved during thermal work
  and left behind.

Fixed by posting `cool_per_w_ms=0` alone. `ctPlanFromArgs()` bases a posted
plan on the *stored* defaults, so one field could be corrected without
disturbing `n_vce=40`, `vce_max=12`, the four-value `vbe` list or anything
else that was deliberate. A dry-run from untouched defaults now passes:
160 points, 92 s.

**And the design behaved correctly throughout.** The defaults route saves
without gating on purpose - its own comment says so, because the gates need
the link up and the inventory read, and "a default that would be refused gets
refused by name at dry run, where the refusal can say which gate and why".
That is exactly what happened. The mechanism worked; only the stored number
was stale.

### A plan argument that is not understood is silently ignored

Found by getting it wrong. This run was started with
`ilim_coll_a=0.020 ilim_base_a=0.002`, which are the **struct field and JSON
output names** - the accepted *input* names are `ilim_c` and `ilim_b`
(`ctweb.h:102-103`). So both arguments were dropped and the run used the
stored limits instead. They happened to be the same 0.02 A and 0.002 A, so
run 88 is exactly the run that was intended - by luck, not by construction.

The defense exists and is documented: `/api/sweep/plan` returns the plan **as
accepted**, which is where a dropped argument becomes visible. It was not
consulted here. [Correction, 2026-12-23: there is no `/api/sweep/plan` route.
The accepted plan comes back as the `plan` object of `GET /api/sweep` and
`/api/status`.]

**Closed the same day: unrecognized arguments are now refused.** The asymmetry
is what decided it - a misspelled current limit silently ran at the stored
one, which may be HIGHER than the limit asked for, and no gate can catch that
because every gate sees the value actually loaded. A typo that widens a limit
cannot announce itself.

`ctPlanArgsOk()` in `ctweb.h` checks every received argument against the 25
plan names plus `token` and `clear`, on all three plan routes, and answers
**400** with the offending name. 400 rather than 422 because 422 here means a
plan that parsed and then failed a gate; an argument nobody can read is an
unintelligible request, not a rule violation.

The whitelist was derived twice - from `ctPlanFromArgs()` and from
`web/app.js`'s `planParams()` - and the two agreed exactly, which is what
makes a list like this safe to add. A name read but not listed makes a field
unreachable; a name listed but not read is accepted and does nothing, which is
the bug being fixed.

Proved on hardware, 12 checks, both directions:

| | Result |
|---|---|
| `ilim_coll_a`, `ilim_base_a` - the run 88 mistake | refused by name |
| `ilimc`, `n_vcee` - ordinary typos | refused |
| `TOKEN` - right name, wrong case | refused, so the match is case-sensitive |
| unknown argument on the sweep START route | refused |
| unknown argument on the defaults SAVE route | refused |
| an argument name containing a quote | refused, and **the reply still parses** |
| the page's own 18-field curve plan | accepted, 48 points |
| `clear=yes` beside a plan | accepted |
| `token` alone, pure stored defaults | accepted, 160 points |
| stored defaults after the REFUSED save | **unchanged** |

That last row is the one worth keeping: a refusal that half-applied its plan
before rejecting it would be worse than no check at all, so it was tested
rather than argued from reading the order of two function calls.
