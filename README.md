# CurveTracer

A web-driven, multi-channel source-measure instrument. One Arduino UNO R4 WiFi
drives one to eight EasySMU (DC2591A) boards — Linear Tech, later Analog
Devices, no longer in production — over the Inter-Integrated Circuit (I2C) bus,
and runs them as an embedded source-measure unit (SMU) engine. Slow, but fairly
precise.

It measures transistor curve families, diode curves, thermal step responses
and low-frequency noise, with op-amp open-loop direct current (DC) gain,
power-supply rejection ratio (PSRR) and device under test (DUT) converter
linearity planned. Everything is driven from one measurement engine, and it
states plainly what the hardware can and cannot claim.

Every abbreviation is expanded on first use in each file; the full list is in
[`acronyms.md`](acronyms.md).

## Sample output

A BD139 in common emitter: five V_BE steps, 21 V_CE points per curve on a
piecewise grid, dense below 0.6 V so the saturation knee is sampled. Run 85,
105 rows, verdict `clean`, 55 s. This is the instrument's own chart, captured
from the control page.

![I_C against V_CE, five curves by V_BE](docs/curvefamily-bd139-run85.png)

Dragging a box over the first few hundred millivolts zooms into the knee:

![the saturation knee, V_CE in millivolts](docs/curvefamily-bd139-run85-knee.png)

Reduced from the committed capture:

```
python tools/reduce_family.py \
    docs/curvefamily-bd139-knee-record4-2026-11-23.capture.csv 4.0

curve vbe_cmd  vce       ic_mA     beta     ib_uA span (active)    clamped
0     0.6000   4.3013    0.73202   128.3        5.62 ..     5.81   0
1     0.6200   4.3012    1.65545   132.5       12.37 ..    12.58   0
2     0.6400   4.3011    3.68633   137.0       26.53 ..    27.20   0
3     0.6550   4.3010    6.79502   140.8       47.25 ..    49.17   0
4     0.6700   4.3009    12.45412  144.1       82.72 ..    89.27   0
```

Reproduced end to end:

```
python tools/runclass.py . curvetracer.local fam.csv \
    mclass=0 vbe=0.60,0.62,0.64,0.655,0.67 \
    vce_min=0 vce_max=8 n_vce=21 vce_sweep=2 vce_break=0.6 vce_n_low=9 \
    ilim_c=0.020 ilim_b=0.002 p_max_w=0.300 cool_per_w_ms=600
```

- **The curves start below zero, and that is real.** At V_CE = 0 the collector
  junction conducts and current runs out of the collector.
- **`clamped` is 0 on every curve**, so no row is the compliance limit
  rather than the device.
- **`cool_per_w_ms=600`** rests longer after the points that dissipated more.
  The small bumps that remain are self-heating. Points are visited in
  bit-reversed order, so the heating shows up as scatter rather than as a slope
  along the sweep.

The same family on an evenly spaced grid agrees within 0.5% on every curve:
[`docs/curvefamily-grid-invariance-2026-11-23.md`](docs/curvefamily-grid-invariance-2026-11-23.md).

## What it is, and what it can claim

It behaves more like an SMU than a classic analog curve tracer: every point is
programmed, settled and measured, and each channel has its own source and sink
current limits. That removes the series resistor that low-cost alternatives
need to limit current, along with the accuracy that resistor costs. It also
costs far less than a commercial SMU.

**Report shapes and ratios freely; report absolutes with their calibration
state attached.** Time constants and curve shapes do not depend on scale
errors. Absolute figures such as °C/W rest on every scale factor, and on this
bench those are only partly calibrated. Each board's electrically erasable
programmable read-only memory (EEPROM) holds a provenance bitmap that says
which constants were measured, and every run carries it. One conversion takes
about 150 ms, so anything faster than that is outside the instrument's window.
Reasoning: [`ARCHITECTURE.md`](ARCHITECTURE.md#what-it-can-honestly-claim).

## State

**A running instrument.** Both processors are flashed and update over the air.
All five measurement classes have run on real devices:

| Class | `mclass` | Run on hardware |
|---|---|---|
| Curve family — I_C against V_CE, one curve per V_BE | 0 | yes, BD139 and 2N2222 |
| Thermal — I_C against time through a power step | 1 | yes, BD139 |
| Noise — the instrument's own floor, or a DUT's | 2 | yes, 1024 samples |
| Self-linearity — two channels against each other | 3 | yes, outputs tied; about 2 parts per million (ppm) of span left after offset and gain |
| Diode — I against V, two terminals | 4 | yes |

The board serves one page per job, under a menu on every page: Home,
Complex Curve (the measurements above), Temperature, DVM (digital voltmeter),
Waveform, Token Admin and WiFi. **Home** asks what you want to do and traces
a diode or a transistor in one click, with the wiring said beside the button.
The **DVM** page is a live trace: a constant-voltage or constant-current
supply, a voltmeter, an ammeter, and a thermometer that reads the converters'
own die temperature. Each card's resistance, V/I with its noise spread, is in
`/api/smu` and in every run's points, checked against 0.01 % resistors. The
**Waveform** page is a generator:
sine, triangle, square, exponential or ramp from 0.01 Hz to 3.8 kHz on one
card, up to ±12.5 V, with nothing measured while it runs. A slow wave keeps
the full resolution of the digital-to-analog converter (DAC); a fast one is
a staircase of up to about 7,700 points a second, paced by a hardware timer.

## Hardware

Each EasySMU channel is a ±12 V / 40 mA voltage source with independent source
and sink current limits, plus two 24-bit converters reading its output voltage
and current. Up to eight boards stack on one bus through an LTC4316 address
translator. Its dual in-line package (DIP) switch is **read only at power-on**.

Resolution is about 2.16 µV and 6.54 nA per code, against a 685 µV source
step. Measuring is roughly 318× finer than sourcing, and that asymmetry drives
the design.

The board schematics, pinouts and part datasheets for both the EasySMU and the
UNO R4 WiFi are listed in [`datasheets/`](datasheets/README.md), each with its
source link. Only the UNO R4 WiFi's own board documents, which Arduino
publishes under a Creative Commons license, are in the repository; the rest
are their publishers' copyright and are linked, and that README says why.
Which other Arduino boards could carry the same bus, and on what conditions,
is in
[`docs/host-compatibility-2026-12-18.md`](docs/host-compatibility-2026-12-18.md).

## Getting started

Everything operational is in [`Details.md`](Details.md):

- [What you need](Details.md#what-you-need) and
  [hooking up the boards](Details.md#hooking-up-the-boards)
- [Building](Details.md#building-both-halves) and
  [the first flash over Universal Serial Bus (USB)](Details.md#the-first-flash-over-usb)
- [Calibration](Details.md#calibration) and
  [over-the-air updates](Details.md#deploying-after-the-first-flash)
- [Running a measurement](Details.md#running-a-measurement), from the page or a script
- [The supply and the meters](Details.md#using-the-supply-and-the-meters),
  and [the waveform generator](Details.md#as-a-waveform-generator)
- [Getting the results off the board](Details.md#getting-the-results-off-the-board)
- [Checks that need no hardware](Details.md#verifying-without-hardware) and
  [troubleshooting](Details.md#when-something-is-wrong)

Design decisions and the reasons behind them are in
[`ARCHITECTURE.md`](ARCHITECTURE.md). Measured results, with the raw captures
beside them, are in [`docs/`](docs/README.md).

## Repository layout

```
shared/          compiled into BOTH chips: calibration, the EEPROM record,
                 the SMU driver, point ordering, the identity emitter
ra4m1/ra4m1_io/  the I/O coprocessor: owns I2C, calibration, the link and
                 the waveform generator
ra4m1/*/         self-test, read-only probe and one-question bring-up sketches
esp32/esp32_host/  web host, sequencer, gates, run storage, OTA, web pages
tools/           workstation side: flashing, OTA, run clients (Python and
                 MATLAB), reductions, fits, calibration
docs/            measured results, raw captures kept beside the fits
datasheets/      UNO R4 WiFi board documents, and source links for the rest
```

**Never copy a file out of `shared/`.** Two copies of a transform that must
agree is a failure this bench has already paid for.

## Open items

The main ones:

- The two tempco coefficients are placeholders, so absolute °C and °C/W
  figures carry ≥10% systematic error. Time constants are unaffected.
- A few DAC writes fail in a wave, about 1 in 30,000 to 1 in 60,000, for a
  reason not yet known. Each is retried at the next tick, about 130 us later.
- The RA4M1's stack peaks about 520 bytes past its 1 KB block, into unused
  heap; the RA4M1 warns if the heap grows to within 128 bytes of it.
- The sequencer, the link and run storage now have behavior tests
  (`tests/host`, run by continuous integration (CI)), but the RA4M1 firmware
  and the web routes do not.
- A miswired self-linearity run has not yet been seen to read `invalid`.
- Op-amp gain and PSRR (`CLASS_GAIN`) need a buffering fixture.

Full list, with rough edges: [`docs/open-items.md`](docs/open-items.md).

## License

The MIT License, named for the Massachusetts Institute of Technology (MIT),
where it was written, as the `SPDX-License-Identifier: MIT` line in each
source file says.
