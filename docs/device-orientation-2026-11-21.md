# result - the anomalous base current was a reverse-connected DUT, 2026-11-21

Derived from `curvefamily-run1-2026-11-21.capture.csv` (collector and emitter
leads as originally wired) and `curvefamily-run2-2026-11-21.capture.csv` (the
two leads exchanged at the transistor, nothing else altered). Reduce both with
`python tools/reduce_family.py <capture> 4.0`.

Conditions: 2N2222 in TO-92, common emitter. Slot 1 forces V_BE, slot 0 forces
V_CE. Identical plans - V_BE 0.600 / 0.620 / 0.640 / 0.655 V, V_CE 0 to 8 V in
17 steps, interleaved order, 20 mA collector compliance - so the two runs are
comparable point for point at identical bias.

## The symptom

Run 1's base current did not behave like a base current. At a V_BE held
constant to 0.15 mV across the whole sweep, I_B fell as V_CE rose, crossed
zero, and ran several tens of microamps *out* of the base.

| curve | V_BE cmd | beta at V_CE = 4 V | I_B span over the active region |
|---|---|---|---|
| 0 | 0.600 | 16.7 | -21.50 .. 53.16 uA |
| 1 | 0.620 | 21.2 | -90.19 .. 94.87 uA |
| 2 | 0.640 | 25.5 | -249.46 .. 188.21 uA |
| 3 | 0.655 | 28.0 | -64.51 .. 362.28 uA |

Six rows carry `clamp=1`: the collector channel reached its 20 mA limit and
the output sagged as much as 1.2 V below the commanded 8.0 V.

## Two hypotheses eliminated before the device was touched

Both were eliminated from data already on flash, which is the reason the
`vbe` column exists. It was added to the family rows for exactly this.

**The base channel is not sagging.** `vbe` holds 0.61408 to 0.61395 V across
the entire 8 V sweep of curve 0 - 0.13 mV, about 60 ADC codes. Whatever moved
I_B, it was not the forcing channel losing its grip.

**It is not an instrument artifact.** The off-state fit run holds I_B at 17.46
to 17.57 uA across the same V_CE 0 to 8 V range with the device off. The base
channel's current reading does not track the collector channel's voltage. So
the coupling is through the device, not through the instrument.

That leaves real device behavior: current flowing out of the base, growing with
reverse bias, is carrier multiplication in a junction entering breakdown.

## The diagnosis, and why it was not obvious

A correctly connected 2N2222 reverse-biases its base-collector junction, and
BV_CBO is about 60 V - nothing happens at 8 V. **Reverse-connected, the
junction taking the reverse bias is the base-emitter one, and BV_EBO is about
6 V.** The onset in run 1 sits at 5 to 6 V. That one cause accounts for all
four symptoms at once: low beta, soft output curves, the accelerating I_B
collapse, and I_B changing sign.

The middle TO-92 pin is the base in every 2N2222 variant, which is why the
B-E junction still forward-biased at a sane 0.614 V and passed a plausible
55 uA. **Only the two outer legs were exchanged, and nothing about that looks
wrong until beta is computed.** 2N2222 parts ship in both E-B-C and C-B-E
orderings depending on the manufacturer and the prefix, so assuming one
convention from the package outline gets it wrong a good fraction of the time.

## The confirmation

The two outer leads were exchanged at the transistor. The SMU terminals were
not touched: channel 1 red to base, channel 2 red to collector, both blacks to
the emitter, which was correct throughout.

| curve | V_BE cmd | beta at V_CE = 4 V | I_B span over the active region |
|---|---|---|---|
| 0 | 0.600 | 43.0 | 16.76 .. 16.97 uA |
| 1 | 0.620 | 80.8 | 20.33 .. 20.68 uA |
| 2 | 0.640 | 134.3 | 28.33 .. 30.49 uA |
| 3 | 0.655 | 181.1 | 42.51 .. 52.16 uA |

Zero clamped rows. Verdict `clean`, 35.0 s, skew 7 ms on all 68 points.

**I_B holds flat.** Curve 0 moves 0.21 uA over an 8 V sweep, against an
excursion of 75 uA in the same curve before the swap - a factor of 350. The
breakdown is gone entirely, which is what should happen once the junction
seeing the reverse bias is the one rated for 60 V rather than the one rated
for 6 V.

Beta rising with I_C through this range - 43 at 0.72 mA to 181 at 8.0 mA - is
ordinary low-current recombination behavior, and about 190 at 8.8 mA sits
mid-band for a 2N2222 specified at 100 to 300 at 10 mA.

## What this says about the instrument

**The instrument was right the whole time.** Every number in run 1 was a
correct measurement of what was actually connected. Nothing needed fixing in
firmware, and the two hypotheses that pointed at firmware were both refused by
data the firmware had already recorded.

Three things earned their keep, and each is worth keeping for that reason:

- **Recording `vbe` as measured, not as commanded.** Without it the sagging
  base channel could not have been ruled out, and it is the hypothesis a
  person reaches for first.
- **The off-state fit as a routine phase.** It answered "is this the
  instrument" from stored data, with no bench work and no DUT.
- **`clamp` per row.** Six rows in run 1 are current-limited, not transistor
  saturation. Drawn as an output characteristic without the flag they would
  read as a plausible flat top.

**Beta is the right discriminator and I_B span is a better one.** A low beta
has innocent explanations - low current, a different part number, a hot
device. I_B collapsing and changing sign as V_CE rises has one explanation.
`tools/reduce_family.py` reports both, and excludes each curve's first point,
where V_CE commanded to zero puts the device in hard saturation with both
junctions forward-biased and I_B legitimately several times its active value.

## Pending

- **The knee is unresolved in both runs.** 17 linear points over 0 to 8 V is
  0.5 V spacing, and a 2N2222's knee sits near 0.1 to 0.3 V. Both families
  jump from the saturation corner at V_CE = 0.004 V straight to fully active
  at 0.5 V. A family at `vce_max=1.0` was attempted and is blocked on the
  reboot recorded in `sweep-reboot-2026-11-21.md`.
- **Curve 3's output slope is mostly thermal, not Early effect.** I_C rises
  from 7.63 to 9.3 mA across the sweep at 64 mW of dissipation, and the
  point-to-point alternation in V_CE order (7.63 / 7.43 / 8.11 / 7.50 / 8.13)
  is the interleaved visit order making drift visible as a high-frequency
  residual - which is what `ORD_INTERLEAVED` is for. Curve 0 at 5.8 mW is
  smooth. An Early voltage from this data would be wrong; it needs a
  sequential run to compare against, or lower power.
