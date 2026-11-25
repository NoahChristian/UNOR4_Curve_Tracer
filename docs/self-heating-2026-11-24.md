# result - reading the converters warms them, and a sweep warms them more

Two heat sources were separated on 2026-11-24, both measured with the
converters' own die sensors and neither visible to this instrument before that
day. Repeatability is 5-30 mK
([`converter-die-temp`](converter-die-temp-2026-11-24.md)), so everything below
is tens to hundreds of times the noise.

## 1. The act of reading is itself a heat source

The thermometer mode traces all four converter dies while **nothing is
enabled** - no output closed, no current anywhere. It still warms:

| Sensor | Rate |
|---|---|
| slot 0 V converter | **+489 mK/min** |
| slot 1 V converter | **+380 mK/min** |
| slot 0 I converter | **+144 mK/min** |
| slot 1 I converter | **+88 mK/min** |

Taken from a 42 s trace at a 738 ms cadence, starting from a flat band of
+/-50 mK scatter for the first ~15 s and then lifting together.

**The voltage converters lead the current converters by 2.7 to 4x**, which is
the reverse of the sweep result below. That reversal is the evidence that this
is a different mechanism rather than the same one: with nothing enabled there
is no shunt current to heat the current channel, and what is left is the
conversion itself - and a `Tm` group reads the voltage converter first in each
pass.

Both boards show the same shape with slot 0 above slot 1, which makes it a
property of the read pattern rather than one part drifting.

## 2. A sweep warms them differently, and the ratio inverts

From the run anchors, three independent runs:

| Run | Points | Span | slot 0 V | slot 0 I | slot 1 V | slot 1 I |
|---|---|---|---|---|---|---|
| 88 | 72 | 39 s | +632 mK | **+1567 mK** | +681 mK | **+1412 mK** |
| 89 | 24 | 13 s | +233 mK | **+496 mK** | +164 mK | **+437 mK** |
| 91 | 72 | 42 s | +714 mK | **+1624 mK** | +628 mK | **+1510 mK** |

**Here the CURRENT converters lead, by about 2.2 to 2.7x, on both boards in
all three runs.** That is the expected direction: the current channel's 10 Ohm
shunt carries the device current and the output stage delivering it sits
beside that converter.

## Why this matters more than the numbers

**A temperature anchor is itself a heat source.** The sensor that exists to
attribute drift perturbs the thing it measures, and the measurement above is
what says by how much. At one anchor per 30 s the duty cycle is low - about
550 ms in 30 s, under 2% - against a trace that reads continuously and warms
at up to 0.4 K/min.

So the anchor's own contribution is small but **not zero**, and it is now a
number rather than an assumption.

`[PENDING: the step response. Every figure here is a rate over tens of
seconds, which cannot separate a fast rise settling to a plateau from a slow
ramp that is still climbing. A trace left running for ten minutes with nothing
enabled would settle it, and would also give the thermal time constant of the
card - which is the quantity a cool_ms policy should be chosen from rather
than guessed at.]`

`[PENDING: whether any of this moves a reading. A converter whose die is 1.6 K
warmer may or may not report a different voltage for the same input; the
tempco that would answer it is itself unmeasured - see the to-do in the
README.]`

## What was used

The thermometer mode (`mode=temp` on `/api/monitor`) for section 1, and
`/api/run/temp?id=` for section 2. Raw anchors for run 88 are in
[`anchor-temp-run88-2026-11-24.capture.csv`](anchor-temp-run88-2026-11-24.capture.csv);
runs 89 and 91 are reductions of the same endpoint taken the same day.
