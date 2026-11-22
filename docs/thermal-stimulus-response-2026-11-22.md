# result - thermal stimulus and relaxation on a BD139, 2026-11-22

Captures: `isothermal-bd139-step-2026-11-22.capture.txt` (the good run),
`thermalstep-bd139-stable-2026-11-22.capture.txt` and
`thermalstep-bd139-freeair-2026-11-22.capture.txt` (earlier, both flawed, kept
because the flaws are the lesson). Tools: `tools/isothermal.py` to run it,
`tools/fitthermal.py` to fit a step response.

## 1. The formalism

A linear system driven by a step responds, and when the step is removed it
relaxes. Both are governed by the same set of time constants, because those
belong to the system rather than to the direction the drive moved.

```
stimulus on      P(t) = P_on        T(t) = T_0 + dT * (1 - exp(-t/tau))
stimulus off     P(t) = P_off       T(t) = T_0 + dT *      exp(-t/tau)
steady state     power in = heat out      theta = dT / dP
```

Two consequences used throughout:

- **theta comes from a DIFFERENCE, not from an absolute.** The off state does
  not have to be zero power, only known and steady, because any rise it causes
  is present in both states and cancels. This matters because measuring at all
  requires some bias - the thermometer IS a current - so a true zero would end
  the measurement.
- **A thermal RC has the same tau charging and discharging.** So a stimulus
  response and a relaxation that disagree are not two phenomena; one of them is
  wrong, or something outside the model is acting. That is what caught the
  errors in section 5.

**Why this vocabulary rather than heating and cooling.** Nothing cools the
device. It loses heat through theta_JA continuously, the whole time, whenever
the junction is above ambient. What changes between phases is only whether
power is being ADDED. Calling the phases heating and cooling made two
different time constants feel unremarkable - they sounded like two processes.
Calling them a response and a relaxation makes it plain they are one system
under two drive conditions, so a discrepancy demands an explanation instead of
being absorbed by a label.

## 2. What is held and what is free

The device is its own thermometer: at fixed V_BE the collector current rises
about 7.7% per degree. That is the whole measurement chain, and it is also the
problem, because P = V_CE x I_C then rises with temperature too.

| quantity | held by | why |
|---|---|---|
| V_BE | fixed DAC setpoint | makes I_C a function of temperature alone |
| I_C | nothing - it is the instrument | 6.5 nA resolution, about 2e-5 degC |
| P | servo trimming V_CE | removes the feedback; makes the step a step |

**Servo the variable you are NOT using as the instrument.** An earlier version
held I_C by moving V_BE, which also holds power - and destroyed the
measurement, because the thermometer in that arrangement is V_BE itself, set by
a DAC whose 685 uV step is 0.34 degC. The temperature column came out quantized
in 0.36 degC steps on a 2 degC signal. Holding power with V_CE instead leaves
I_C free, and V_CE's own quantization is 0.017% of 4 V, which power does not
notice.

## 3. The measurement

Three phases, 5.00 mA held throughout, V_BE frozen after acquisition.

```
phase 1   V_CE = 0.4 V   150 s     baseline, P_off = 1.854 mW
phase 2   V_CE = 4.0 V   300 s     stimulus on, P held by servo
phase 3   V_CE = 0.4 V   300 s     stimulus off, relaxation
```

`P_on = 18.889 mW`, so the step is **dP = 17.036 mW**.

**The off state is 0.4 V and not lower for a specific reason.** Below about
0.2 V the collector enters saturation - measured on this part at 0.13 V at
0.7 mA and 0.17 V at 7 mA - and inside saturation I_C stops being independent
of V_CE. The thermometer would be reading the thing being stepped. The floor is
saturation, not noise.

### Phase 2, the response (selected rows)

```
      t_s    vce_set   vbe_meas      ic_mA      vce_V      P_mW      dT_C
    15.90    3.81838    0.64871    4.98665     3.8355    19.126     0.998
    41.33    3.64991    0.64867    5.18952     3.6564    18.975     1.567
    66.80    3.56607    0.64869    5.31180     3.5720    18.974     1.910
   117.68    3.50480    0.64867    5.39717     3.5075    18.930     2.149
   194.18    3.48551    0.64862    5.42246     3.4868    18.907     2.220
   245.10    3.47585    0.64863    5.43191     3.4758    18.880     2.247
```

Power held to **18.95 +/- 0.09 mW, about +/-0.25%**, against +15% drift under a
fixed bias. V_CE walks down 3.84 to 3.48 V absorbing the rising current. V_BE
moves 90 uV across the whole run, confirming it is genuinely fixed.

### Phase 3, the relaxation (selected rows)

```
      t_s                vbe_meas      ic_mA      vce_V      P_mW      dT_C
     1.29                 0.64862    5.33141     0.4001     2.133     1.965
    21.77                 0.64860    4.99087     0.4000     1.997     1.010
    44.77                 0.64862    4.82457     0.4000     1.930     0.543
    90.67                 0.64857    4.67530     0.4000     1.870     0.125
   136.63                 0.64858    4.62145     0.4000     1.849    -0.026
   297.74                 0.64860    4.59365     0.4001     1.838    -0.104
```

210 usable points. It settles about 0.1 degC BELOW the phase 1 baseline, which
is itself a result: the baseline was captured after the acquisition loop had
already warmed the part slightly, so the reference was about 0.1 degC high.

## 4. The fits

Relaxation, which is the curve to trust - with the stimulus off there is no
term by which temperature feeds back into power.

| model | parameters | residual |
|---|---|---|
| one exponential | tau = 38.9 s, A = 1.980 degC | 20.8 m degC |
| **two exponentials** | **tau1 = 11.5 s (22%), tau2 = 46.4 s (78%)** | **12.6 m degC** |

Two constants are supported: the residual falls 40%. And **tau2 = 46.4 s
agrees with the step response's single-exponential fit of 47.7 s to within
3%** - the same system, the same constant, measured under opposite drive.

No sub-second constant is resolvable. The first relaxation sample is at 1.29 s
and one conversion is 150 ms, so a junction-to-case path in the milliseconds is
outside the window entirely. That is an information limit, not a fitting one -
no averaging recovers what was never sampled.

```
theta_JA = dT / dP = 2.14 degC / 17.036 mW = 126 degC/W
```

## 5. Three earlier attempts, and what each got wrong

Kept because each failure is a specific, repeatable mistake.

- **Fixed V_BE at 8 V: thermal runaway.** I_C doubled in 150 s and was still
  accelerating. At fixed V_BE the loop gain is `V_CE x I_C x 0.077 x theta_JA`,
  which passes 1 near 17 mA at 8 V on this part. There was no steady state to
  measure. Usable as a result in itself: the runaway threshold implies
  theta_JA about 95 degC/W.
- **Probe-based relaxation with a 60 s soak: tau came out 19 s.** Each probe
  was normalized against a fully settled reference while the device had only
  resettled for 60 s against a 47 s constant. Both ends were wrong in opposite
  directions. Fixed by measuring the hot reference per probe - and then made
  moot by recording the relaxation continuously instead.
- **Baseline captured after acquisition: dT read 0.97 degC instead of 2.14.**
  The reference was taken once the servo had already run the device at full
  power for up to a minute, so the response was measured from a point partway
  up itself.

## 6. What is precision and what is accuracy

**The time constants are precision-limited and sound.** They come from the
shape of the curve, so every scale error cancels - a 10% error in the current
scale does not move where an exponential bends. 210 points, 12.6 m degC
residual, cross-checked against the opposite drive condition.

**theta_JA is accuracy-limited and is not yet comparable to anyone else's.**
It rests on three scale factors:

| term | state |
|---|---|
| `i_meas_lsb` | typical, about 0.4% out |
| V_CE scale | gain lumped into the source term |
| **7.7 %/degC tempco** | **textbook, never measured on this device** |

The third dominates, because it converts current into temperature and
therefore scales theta directly. A 10% error there is 10% on every degC/W
here. It also explains why the figure moved 101, 106, 126 degC/W as the method
improved: each fix was real, and none of them touched the conversion factor
underneath.

So this instrument can presently report **tau2 = 46.4 s** to anybody, and
**theta_JA = 126 degC/W** only to itself.

## Pending

- **Measure the tempco** rather than assuming it. This is a TASK, not a
  limit: the bench has a precise thermal setup, so the two coefficients can be
  measured properly rather than carried as textbook figures.
  `tools/tempco.py` holds them as explicit placeholders with the procedure
  written beside them, and both thermal tools print their provenance on every
  run so no absolute number is ever reported without it. Replacing them is the
  single change that turns every degC/W here from an internal figure into one
  comparable with a datasheet or another operator.
- **The fast path stays unresolved** at 150 ms per conversion. JESD51 testers
  sample microseconds after the step for exactly this reason.
- **One device, one mounting.** theta_JA is a property of the pair. A heatsink
  is a different mounting and would give a different, equally valid figure -
  and the difference between the two runs is the heatsink's contribution.
