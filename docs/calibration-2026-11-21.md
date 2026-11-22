# result - first calibration written to the boards' own EEPROMs, 2026-11-21

Both 24LC025s now carry a v2 record and the slave reports `cal_real=1`,
`cal_key=0x1234`, selfcheck passing. Before today both were blank and every
conversion used the reference firmware's typical constants.

Captures: `offstatefit-2026-11-21.capture.txt` (the fit),
`offstatefit-verify-2026-11-21.capture.txt` (after), and
`eeprom-slot*-prior-*.capture.json` (what each region held before each write).
Written with `tools/writecal.py`, fitted with `tools/offstatefit.py`.

## What is in each record

| field | slot 0 | slot 1 | basis |
|---|---|---|---|
| `v_src_lsb` | +0.1115% | +0.1339% | open-circuit fit, gain LUMPED |
| `v_src_offset` | -5 codes | -17 codes | 3.764 mV / 11.503 mV of source offset |
| `v_meas_offset` | typical | +781 codes | 1.685 mV, separated by a short |
| `i_meas_rout` | **0.005569** | **0.006104** | off-state fit, with the offset |
| `i_meas_offset` | **-1483** | **-2002** | off-state fit, with the rout |
| `i_src_pullup_*` | typical | -0.649%, 84 | limiter into a short, near V_out = 0 |
| provenance | `0x4603` | `0x464F` | 4 and 6 of 13 fields measured |

Seven and nine fields respectively are still typicals, and the provenance
bitmap says which. That is the point of it: partial calibration that cannot be
told from full calibration is worse than none, because the first person to
trust it has no way to know which half to doubt.

## The cross-coupling pair, and the mistake that proved it has to be a pair

```
amps = (icode + vcode * i_meas_rout - i_meas_offset) * i_meas_lsb
```

**At any single operating voltage `i_meas_rout` and `i_meas_offset` are
degenerate** - moving either shifts the reading identically - so a measurement
that pins one while assuming the other is not measuring either.

This was established by getting it wrong. `i_meas_rout` was first derived for
slot 1 from a 1 kohm load, as 0.005236, by matching the fit's intercept to the
independently measured converter offset. That derivation fitted the SLOPE and
took `i_meas_offset` on trust at its typical -2420. It was written to the
board, and it broke the channel: base current read 2.5 uA where it should have
been about 30 uA, and beta came out **659 on a BD139**. Backed out within
minutes using the prior contents the writer had saved.

The correct pair for slot 1 is **(0.006104, -2002)**, not (0.005236, -2420).
Both constants were wrong, in compensating directions, which is exactly what
degeneracy produces.

### The measurement that gets both

With the output OPEN the DUT current is zero at every voltage, so the current
channel reads only what the feedback and sense dividers push through the shunt
- which is what `i_meas_rout` exists to cancel. Setting the conversion to zero:

```
icode = i_meas_offset - vcode * i_meas_rout
```

A straight-line fit of `icode` against `vcode` therefore yields
`i_meas_offset` as the intercept and `i_meas_rout` as minus the slope, both
from one fit.

Two properties make it the right measurement rather than merely a convenient
one:

- **It is in RAW CODES on both axes**, so it does not depend on `i_meas_lsb` or
  `v_meas_lsb` - and `i_meas_lsb` is itself still an uncalibrated typical. A
  fit that needed it would be circular.
- **Compression does not matter**, because it uses the measured `vcode` rather
  than the commanded voltage. The sweep only has to produce a spread of codes.

25 points over -12 to +12 V per slot:

| slot | `i_meas_rout` | vs typical | `i_meas_offset` | residual |
|---|---|---|---|---|
| 0 | 0.005569 | -31.5% | -1483 | 7.5 codes, **48.8 nA** rms |
| 1 | 0.006104 | -24.9% | -2002 | 6.1 codes, **40.0 nA** rms |

**Slot 0 reproduces an earlier off-state fit on this bench to four figures** -
0.005569 against 0.005567 - which is the only cross-check either measurement
has, and it also identifies which board that earlier fit was done on.

Residuals of 40 to 49 nA rms sit inside the 25 to 45 nA the plan predicted for
the single-reading current noise floor, so this fit is at the instrument's own
limit rather than at the model's.

## Verification, with nothing connected

The same sweep after writing. True current is zero, so the reported current is
pure error:

| slot | typicals would slope the reading by | measured after |
|---|---|---|
| 0 | 186.3 uA across +/-12 V | flat within **+/-0.16 uA** |
| 1 | 147.4 uA across +/-12 V | flat within **+/-0.20 uA** |

About a thousandfold, and the slope is gone rather than reduced - there is no
residual tilt against voltage, which is the specific defect that made a
transistor's output characteristic read as NEGATIVE output conductance.

Re-fitting the verification sweep returns the written constants: 0.005571
against 0.005569 for slot 0, and 0.006104 exactly for slot 1.

## Separately: the voltage loop-back

Commanding a voltage and reading it back on the same channel, slot 1:

| | |
|---|---|
| before | **+13.79 mV** |
| after | **-0.16 mV** |

Measured through `tools/dutprobe.py`, which compares commanded against measured
V_BE as a by-product of finding an operating point - so it is an independent
check rather than the fit reporting on itself.

## Pending

- **`i_meas_lsb` is still typical on both boards**, measured about 0.41% high
  but by a derivation that also contains the voltage-measure gain error. Fixing
  it needs the gain apportioned first.
- **The gain is LUMPED into `v_src_lsb`** on both boards, with
  `SMU_PROV_GAIN_LUMPED` set. Splitting it between source and measure needs a
  second known voltage - an external source read by this instrument calibrates
  `v_meas_lsb` alone, after which the other follows by division.
- **Slot 0's converter offset is not separated** from its source offset; the
  whole 3.764 mV went into `v_src_offset`. A short on slot 0 would separate it
  the way it did for slot 1.
- **Slot 0's current limiter is unmeasured.** Move the short across.
- **`i_src_pulldown_*` is typical on both** - only the source limit was ever
  swept.
- **No `cal_date` temperature and no die temperature**, because the slave has no
  `Tm` verb. Both fields are present and zero with their provenance bits clear.
- **The BD139 family has not been re-run since the write.** The low-current
  curve that read as negative output conductance should now be flat or gently
  rising; that is the outstanding confirmation and it needs the DUT back on.
