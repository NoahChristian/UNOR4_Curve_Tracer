# The disabled output's pull impedance — 47.5 kΩ, measured

Phase 0 question 4's second half, open since 2026-11-21 and the reason a
disabled output has never been called safe. The voltage half was settled that
day — 2.76518 V and 2.77173 V, confirming the demo manual to three digits —
while the impedance stayed "~50 kΩ", inherited from the manual and never
measured.

Raw capture: [`pull-impedance-2026-11-23.capture.txt`](pull-impedance-2026-11-23.capture.txt).
Taken with `tools/pullfit.py`.

| | Slot 0 | Phase 0, direct | Demo manual |
|---|---|---|---|
| Pull impedance | **47.47 kΩ** | — | "~50 kΩ" |
| Open-circuit voltage | **2.77494 V** (fit) | 2.76518 V | "approximately 2.76 V" |
| Fit residual | 2.104 mV rms, 4.374 mV worst over a 2.760 V span | — | — |
| Short-circuit current | 58.3 µA | — | — |

**Slot 1 is not measured.** See §4.

## 1. The method needs no known resistor, because the unknown cancels

Model a disabled terminal as a Thevenin source — `V_open` behind `R_pull` —
and the current out of it into any load is

```
I = (V_open - V_node) / R_pull       so       V_node = V_open - I x R_pull
```

Every term on the right is measured: a disabled card reads its own terminal
voltage *and* its own current in the same settled moment, which is what the
group read guarantees. So a line fitted to (I, V_node) has `V_open` as its
intercept and `-R_pull` as its slope, **and the load never enters the
arithmetic**. The load's only job is to move the node.

That is what makes this a five-minute measurement rather than a fixture: the
BD139 already wired between the two cards is a perfectly good variable load,
and walking its base across turn-on walks the probe card's node from its own
open-circuit voltage down to saturation. Nothing was rewired to take this.

## 2. Why a fit, and not the one-point arithmetic

A single (I, V) pair yields a number by *assuming* the model — it is a line
through an assumed intercept, and it cannot report that the assumption is
wrong. The first version of this result was exactly that: two readings taken
while the instrument sat idle gave 47.4 kΩ and 48.1 kΩ on the two cards, which
looks like an answer and is really one point each.

The fit tests the model instead. Three things had to come out right, and did:

- **The points lie on a line.** The three intermediate points — the only ones
  that are neither off nor saturated — sit within 2.6 mV of the fit:

  | I_probe | V_probe | fit | residual |
  |---|---|---|---|
  | 2.5845 µA | 2.654801 V | 2.65220 V | +2.6 mV |
  | 17.0804 µA | 1.965347 V | 1.96390 V | +1.4 mV |
  | 37.2595 µA | 1.005696 V | 1.00559 V | +0.1 mV |

  Over a 2.76 V span that is 0.08%. The pull is a resistor, not a clamp, a
  diode or a current source.

- **The intercept lands on the independently measured open-circuit voltage.**
  2.77494 V fitted against 2.76518 V measured directly on 2026-11-21 — and
  the 9.8 mV gap is itself predicted, not residual error. The direct reading
  was taken with ~0.19 µA still flowing, which across 47.47 kΩ is 8.8 mV of
  droop below the true open-circuit value. The two agree once that is
  accounted for, which is a stronger result than either number alone.

- **The short-circuit current is consistent.** 2.77494 V / 47.47 kΩ = 58.5 µA
  against 58.3 µA measured at saturation.

## 3. What this closes, and what it does not

**Closed:** the pull current into a grounded device is now a measured number
rather than an inherited one — **58 µA**, from 2.775 V behind 47.5 kΩ. Every
statement on this bench that said "about 55 µA, from ~50 kΩ which is the
manual's number" can now say 58 µA and cite this.

**Not changed: a disabled output is still not called safe.** The number was
never the reason — 58 µA into a junction a reader believes is off is the
reason, and measuring it precisely does not make it smaller. What it buys is
that the figure in a `meta.json` is now evidence rather than a quotation.

## 4. Slot 1 is not measured, and the topology is why

Reversing the roles — drive slot 0, probe slot 1 — does not work with a
transistor wired this way. Slot 1 sits on the base, whose node is clamped near
0.57 V by the base-emitter junction against its own pull, and driving the
collector does not move it: the lever arm the method depends on is missing.

Moving it would mean driving the collector *negative* to forward-bias the
base-collector junction and drag the base node down with it. That is a
reverse-active bias on the device, benign at these currents but a different
experiment. The alternative is the textbook version — a known resistor to a
known voltage — which is now the easier of the two anyway.

So: **one card measured, one not**, and the agreement with the manual on the
card that was is not evidence about the other. Expect them to match; do not
record that they do until slot 1 has been measured.
