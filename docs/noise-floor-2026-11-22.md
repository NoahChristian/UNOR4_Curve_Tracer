# The instrument noise floor, and two things that were measuring something else

2026-11-22. First runs of `CT_CLASS_NOISE` on hardware, slot 1 base / slot 0
collector, BD139 still wired to the collector channel.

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
what the conversion filter passes. Every figure below names its own band.

## Run 42 — the class was biasing the DUT

| | SD | predicted | |
|---|---|---|---|
| `ic` | **4529 nA** | 25–45 nA | 100× high |
| `vce` | **150 uV** | 4.4–6.6 uV | 25× high |

And the record was not stationary: splitting it in half gave `ic` SD 3788 nA
then 998 nA, with the mean moving 7160 nA between halves.

`SQ_SET`'s noise branch set the **base** channel to `gPlan.vbe[0]`, which
defaults to 0.600 V. The noise form never offers a V_BE field, so the caller
had not set it — the firmware read a field belonging to a different class and
forward-biased whatever was on the bench. With the BD139 connected that was
159 uA through the junction, and the first-half/second-half asymmetry is the
junction coming to temperature.

This is the hazard `control.html` warns about with the polarity reversed. The
comment there is about a field the caller sets and the instrument ignores;
this is a field the caller never set and the instrument used anyway, which is
worse, because nothing on the screen is wrong.

Fixed by parking the base at 0 V. A noise run has no DUT.

## Run 43/44 — current fixed, voltage still not a floor

With the base parked:

| | run 42 | run 43 | run 44 |
|---|---|---|---|
| `ic` SD | 4529 nA | **75 nA** | **62 nA** |
| `ic` half-to-half | 3788 → 998 nA | 62 → 58 nA | 58 → 55 nA |
| `vce` SD | 150 uV | 148 uV | 112 uV |
| `vce` half-to-half | 124 → 46 uV | 135 → 40 uV | 100 → 36 uV |

Current is fixed and stationary. **Voltage is not**, and run 44 rules out the
obvious cause: it started with the channel already at 0 V from run 43, so it
is not a setpoint settling tail.

Block-wise, run 44's `vce` mean decays monotonically and is still decaying at
the end of the record:

```
   t(s)    vce mean(uV)   vce sd(uV)     ic mean(nA)   ic sd(nA)
    6.8         573.50        73.91          54.38       37.27
   20.8         455.09        30.43          10.81       47.06
   34.8         376.44        17.33         -47.59       35.59
   49.1         335.06        23.30         -48.72       36.60
   63.5         308.53        14.31         -80.81       60.32
   78.1         284.06        18.74         -82.12       47.90
   92.6         255.09        21.82         -49.91       43.52
  107.5         226.00        21.10         -27.19       46.99
```

Last quarter: `ic` SD **46 nA**, inside the predicted 25–45 nA band, which is
the first figure here the instrument may quote. `vce` SD 26 uV over the same
stretch, still ~5× predicted and still contaminated by the decay within each
block, so the **voltage floor is PENDING, not 26 uV**.

## What the decay is

Thermal, and the runs were taken during one long cool-down rather than from a
settled start: run 42 had the DUT dissipating, 43 followed it immediately, 44
followed 43. Each record begins hotter than it ends. An SD taken across that
reports the cooling, not the noise — which is the same error as quoting a
step response measured from a baseline taken after the step, recorded in
[thermal-stimulus-response-2026-11-22.md](thermal-stimulus-response-2026-11-22.md).

The decay has no business being attributed to any one mechanism yet. What is
established is that it is **not** the setpoint settling (run 44) and **not**
the DUT bias (runs 43/44 have the base parked).

## Pending

- A record from a genuinely cold start, after a long idle at 0 V, to separate
  the cool-down from the floor. Until then the **voltage** floor is unmeasured
  and must be reported as pending rather than as the figure above.
- The current floor, 46 nA RMS over 0.009–3 Hz, is provisional for the same
  reason: it is the quietest stretch of a record that was still drifting.
- Both figures are per-channel and were taken with one DUT attached. A floor
  with nothing connected is a different and probably lower number.
