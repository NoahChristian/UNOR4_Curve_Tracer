# result - the converters' own die temperature, read on hardware 2026-11-24

**Phase 0 question 5's second half is closed.** All four LTC2485 temperature
sensors read, through the new `Tm` verb, on both boards. The three-day
"blocked on a datasheet" state was our own bug; see
[`die-temperature-2026-11-23.md`](die-temperature-2026-11-23.md) §3.6 for the
diagnosis and [`converter-command-sets.md`](converter-command-sets.md) for the
mode table that was right all along.

Derived from [`tm-converter-temp-2026-11-24.capture.txt`](tm-converter-temp-2026-11-24.capture.txt)
(raw, unedited). Reproduce with:

```
python tools/slavetalk.py COMx "R 3" "Tm 3" ... "Tm 3" "R 3"
```

Conditions: two boards, `ra4m1_io` freshly flashed, host on `app0`, outputs
**disabled** by a `/api/smu/safe` immediately before. A BD139 is connected -
slot 1 sits at 0.568 V and 46.0 uA, which is its base-emitter junction on the
disabled output's pull current and is unrelated to what is measured here.
Room temperature not measured, which is the whole of the problem below.

## The four sensors

Eight `Tm 3` groups. Codes as reported; no conversion to degrees is published
by the verb and none is stored.

| Sensor | n | Mean code | Standard deviation | | Apparent °C |
|---|---|---|---|---|---|
| | | | codes | mK | |
| slot 0 V | 8 | 2165285 | 233.0 | **30.6** | 10.93 |
| slot 0 I | 8 | 2137090 | 101.9 | **13.4** | 7.23 |
| slot 1 V | 8 | 2154526 | 182.2 | **23.9** | 9.52 |
| slot 1 I | 8 | 2150259 | 35.7 | **4.7** | 8.96 |

**One code is 131 µK** on the scale used here. A second run of eight, taken
minutes earlier, gave standard deviations of 9.9 / 15.4 / 5.6 / 12.4 mK - the
same order, different by up to 2x, which is what `n = 8` buys. **Each figure
above is itself uncertain by roughly ±25%**, the same caveat phase 0 §4
carries for its noise numbers, and for the same reason.

So: **repeatability of order 5-30 mK.** Against the host's own die sensor,
measured the day before at **~1 °C quantization**, this is 30 to 200 times
finer - and it is taken *inside the part doing the conversion* rather than on
another board with a radio on it.

## The absolute value is wrong, and was predicted to be

**Apparent temperature is 7.2-10.9 °C in a room nearer 20 °C.** That is not a
malfunction and not a surprise.

The degrees in that last column are computed as
`code × 298 / 2272596 − 273`, borrowing the reference firmware's stored 25 °C
code as R0. **That code came from another unit**, and it carries that unit's
PTAT initial-value variation - which the datasheet names as precisely the
error the one-time calibration exists to remove. Borrowing it reintroduces
what it was invented to cancel, so the column is published only to show the
size of the effect.

The same thing shows up across the four sensors: they spread over **3.7 °C**,
which is part-to-part PTAT variation, **not** a 3.7 °C gradient across two
boards sitting side by side. Nothing here is evidence about real temperature
differences between the converters.

`[PENDING: one code per converter at a known temperature, to fix each R0.
After that the ratio form is exact and needs no reference value ever again,
and it belongs in that board's own EEPROM where calibration travels with the
board.]` `cal_temp_c100` and the `SMU_PROV_CAL_TEMP` provenance bit already
exist for it.

## The restore is proved, not assumed

A temperature frame left in an output register would be decoded by the next
reader as about **+4.9 V** - an entirely believable number on a 12 V
instrument, and the frozen-plausible-reading failure in a new costume. So
`Tm` restores normal mode and then flushes, and the capture brackets eight
temperature groups with ordinary group reads:

| | slot 0 voltage code |
|---|---|
| `R 3` before | **−1519070** |
| eight × `Tm 3` | — |
| `R 3` after | **−1519076** |

Six codes apart, about 13 µV. Nothing leaked, and the converters came back in
the mode they started in.

## Cost

| Operation | Measured |
|---|---|
| `Tm 3`, two slots, four converters | **550 ms** |
| `R 3`, two slots, four converters | 195 ms |

Four conversion windows against the group read's two, which is what reading a
different input and putting the old one back costs. Meant for anchors, not for
every point.

## What this does and does not unlock

**Does:** instrument drift can now be separated from DUT drift, which is what
phase 0 asked for and the reason the question was on the list. A 5-30 mK
figure is far below any drift a multi-minute sweep will show, so the sensor is
not the limiting element.

**Does not:** give an absolute temperature, or let a tempco be quoted against
one, until the PENDING above is closed. A ΔT is fully usable today; a T is not.
