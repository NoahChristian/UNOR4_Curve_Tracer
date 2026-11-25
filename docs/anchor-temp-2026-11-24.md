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

## One thing the run found that is not about temperature

**The board's stored plan defaults are themselves un-runnable.** The first
dry-run refused with `settle_floor: cool_per_w_ms=100000 exceeds 60000 ms/W`,
and `cool_per_w_ms` is 100000 in the stored defaults - so a run started from
them, with nothing overridden, is refused by a gate. The gate is right and
the stored value is wrong. Overriding it to 0 passed every gate.

`[PENDING: fix the stored default, or raise the gate's limit if 100000 ms/W
was deliberate. Not touched here because which one is wrong is a decision, and
a sweep that needed its defaults overridden to start is worth recording as
found rather than quietly corrected.]`
