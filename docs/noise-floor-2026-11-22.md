# The instrument noise floor, and the settling tail that was hiding it

2026-11-22. First runs of `CT_CLASS_NOISE` on hardware, slot 1 base / slot 0
collector, BD139 wired to the collector channel throughout.

The noise class exists because four other results divide by it — the
gain-measurement floor, the `dut/floor` ratio test, `instrument_err_lsb`, and
the per-point SD outlier threshold. Until it exists each of those is pending
rather than wrong, so a floor that is quietly too high is worse than no floor:
every one of those gets wider and still looks like a measurement.

## What the class is allowed to claim

The band is **set by the record, not chosen**. The low end is
`1/record_length`; the high end is about 3 Hz, the noise bandwidth of the
150 ms sinc filter. The conventional 0.1–10 Hz figure is **not reachable on
this instrument** and must never be quoted: the 10 Hz end is three times past
what the conversion filter passes.

## The floor

Detrended block SD, 0.0016–3 Hz. Runs 47–49 have the BD139 connected and
start sampling immediately; run 50 has **nothing connected to either
channel** and soaks before the first sample.

| run | n | DUT | soak | `vce` | `ic` | raw/detrended |
|---|---|---|---|---|---|---|
| 47 | 1024 | BD139 | none | 20.6 uV | 50.6 nA | 9x |
| 48 | 256 | BD139 | none | 18.2 uV | 48.2 nA | 6x |
| 49 | 256 | BD139 | none | 17.3 uV | 48.7 nA | 4x |
| 50 | 1024 | **none** | **600 s** | **21.9 uV** | **49.8 nA** | **1.35x** |

**600 s, from a `settle_ms` of 300 s, because the sequencer charges it
twice** — and that is deliberate rather than a doubling bug. `SQ_ENABLE`
starts one settle so the first point has the same thermal history as every
other one; `SQ_SET` then applies the setpoint and starts another. Run 50's
first sample lands at t = 600.6 s, which is what confirmed it.

The split happens to be exactly right for this measurement: the two
transients identified below have different causes, and this gives each its
own settling interval - 300 s after the output is enabled, then 300 s after
the setpoint step. It was not designed for that, and it is recorded here so
the next person does not read `settle_ms` as the soak and get half of one.
`seqEstimateMs()` counts only one of the two, so a long-settle plan finishes
later than the estimate says.

**`vce` ≈ 21 uV RMS, `ic` ≈ 50 nA RMS.**

### Disconnecting the DUT changed nothing; the soak changed everything

This was run to remove the BD139's contribution and there was no
contribution to remove — run 50's figures sit inside the spread of the three
runs taken with it attached. At zero bias the device is invisible to both
converters, which is worth knowing rather than assuming in either direction.

What the soak did is visible in the last column. Run 47's raw SD is 9x its
detrended one; run 50's is 1.35x. Every earlier record was dominated by the
settling tail below, and detrending was recovering the floor from underneath
it. Run 50 does not need the rescue: its block SDs across 556 s are
20.4 21.4 20.8 22.4 25.4 21.9 22.3 19.4 — flat, which is what a floor looks
like and what a transient never does. The exponential fit degenerates (runs
to the end of the tau scan) because there is no longer an exponential in it.

**Both channels agree, which is the first independent check on any of this.**
They are separate LTC2485s against separate references and had never been
compared: `vce` 21.9 uV against `vbe` 21.5 uV, `ic` 49.8 nA against `ib`
55.5 nA.

Current lands just above the 25–45 nA predicted from the datasheet figure.
Voltage is ~3x the 4.4–6.6 uV predicted — and that prediction was explicitly
quoted from memory and is in no local file, so the measurement supersedes it
rather than contradicting it. 18 uV is about 8 LSB of the 2.158 uV voltage
resolution.

**Detrended, and the word is load-bearing.** The raw SD over run 47 is
162 uV, 9x the figure above, and all of that difference is one slow
transient. An SD taken across a drift reports the drift.

## The transient, which is the more useful finding

Every run begins with a settling tail. Between runs the output is DISABLED,
which parks the node at ~2.76 V through ~50 kOhm; `SQ_ENABLE` then drives it
to the setpoint. Fitting `V(t) = Vinf + A*exp(-t/tau)`:

| run | setpoint | step from rest | A | tau | record |
|---|---|---|---|---|---|
| 47 | 0 V | 2.76 V | 603 uV | 135 s | 619 s |
| 48 | 0 V | 2.76 V | 415 uV | 25 s | 125 s |
| 49 | 2.76 V | ~0 V | 246 uV | 25 s | 126 s |

Two things to read off this.

**It is multi-exponential.** Runs 48 and 49 fit tau = 25 s; run 47, five times
longer, resolves tau = 135 s. A 125 s record cannot constrain a 135 s
constant, so the short fits are seeing the fast component only. The same
lesson as the DUT's two constants — a record shorter than the process does
not measure it faster, it measures a different thing.

**The amplitude depends on the preceding step, and that rules out the
obvious explanation.** Run 49 sets the setpoint AT the disabled rest voltage,
so the enable moves the node hardly at all, and the tail drops from 415 to
246 uV. A thermal or ambient cool-down would not care what the setpoint is.
Step-dependence is the signature of **dielectric absorption**: 603 uV on a
2.76 V step is **0.022%**, squarely in the 0.01–0.1% range such a mechanism
produces.

It is not purely that either — 246 uV survives with almost no step, so
something step-independent (the enable itself) contributes too. Both
components are present and this does not separate them further.

**Why this matters more than the floor.** A tail of 0.02% of the preceding
step, with a time constant of minutes, is an accuracy limit on every
measurement this instrument makes. On a curve family stepping V_CE by 8 V it
is ~1.8 mV decaying over minutes — three orders of magnitude above the
2.16 uV resolution, and far larger than anything the noise floor costs. It is
also an argument for the default `ORD_INTERLEAVED` ordering that was chosen
for a different reason: bit-reversal decorrelates step size from axis
position, so the tail becomes scatter rather than a slope along V_CE.

This is the "long tail beyond 200 ms" the build plan set out to answer, and
the answer is that it exists, it is large, and it is step-dependent.

## Two defects this found, both in code written the same day

**Run 42: the class was biasing the DUT.** `SQ_SET` set the *base* channel to
`gPlan.vbe[0]`, which defaults to 0.600 V. The noise form never offers a V_BE
field, so the caller had not set it — the firmware read a field belonging to
a different class and forward-biased whatever was on the bench. With the
BD139 connected that was 159 uA through the junction.

| | run 42 | after parking the base |
|---|---|---|
| `ic` SD | 4529 nA | 75 nA |
| `ic` first/second half | 3788 → 998 nA | 62 → 58 nA |

This is the hazard `control.html` warns about with the polarity reversed. The
comment there is about a field the caller sets and the instrument ignores;
this is a field the caller never set and the instrument used anyway, which is
worse, because nothing on the screen is wrong.

**`vbe_cmd` recorded a bias that was never applied**, being written from
`gPlan.vbe[gCurve]` regardless of class — so a noise row claimed 0.600 V while
the channel sat at 0. A row describing a measurement that did not happen is
worse than a missing column, because it reads as evidence. Now written from
`gVbeNow`, what was actually commanded.

## How to take one

`settle_ms=300000`, which the sequencer already supports: it is bounded below
(one conversion) and not above, and for a noise run it is paid at the start
rather than per sample. As above, that yields a 600 s soak, not 300.

**That only works because of something that had to be checked first.** The
slave holds a 10 s lease on every enabled output and safes them all when it
expires. A 300 s silent settle would trip it, disable the outputs, and
produce a beautifully quiet record of a dead channel — a false clean of the
worst kind, since quieter is exactly what the measurement is looking for. It
is safe because the lease is renewed by ANY command from the owning stream,
before the verb is dispatched, and the host pings every 2 s against that
10 s lease. Five times margin, and it is checked rather than assumed.

## Pending

- Separating the step-dependent tail from the enable transient, which needs a
  sweep of step sizes rather than the two points taken here.
- Whether the 135 s constant is the longest one. Run 47 reaches within 6 uV
  of its asymptote, but a 619 s record cannot exclude something slower.
