# CurveTracer architecture

A web-driven multi-channel source-measure instrument built on one Arduino UNO R4
WiFi driving two or more EasySMU (DC2591A) boards over I2C.

**Current state: Phase 0.** Only the read-only probe sketch exists. Nothing
writes a DAC yet, and no measurement below has been made on this bench — every
number in this document is either from a vendor document, from the reference
firmware, or derived arithmetic, and is labeled as such.

## What it is for

Current measurement is the product. One channel forces a bias (a transistor's
base, an op amp's supply, a converter's input) while another measures the
resulting current and voltage. One engine serves transistor curve families,
op-amp open-loop DC gain and PSRR, low-frequency noise, and DUT converter
linearity.

It is slow by construction and that is accepted: roughly one settled point per
second. The design spends that time on averaging and drift tracking rather than
trying to go faster.

The instrument's job is to record what was actually measured, not what was
planned, and to refuse to report numbers it cannot resolve.

## The hardware, as documented

Per board: an LTC2655-H16 quad 16-bit DAC (4.096 V full scale, internal
reference) with channel A the output voltage, B the source current limit, C the
sink current limit, and D the LT1970A output enable used as one bit. An LT1970A
output stage at a gain of 11 from DAC to output, set by an LT5400-3 matched
network. Two separate LTC2485 24-bit delta-sigma ADCs, both differential against
an LTC6655-3.3 reference.

| Quantity | Value | Source |
|---|---|---|
| Source step at the output | 685 µV | derived: `4.096/65536 × 11` |
| Source range | ±12 V | demo manual |
| Measure V resolution | 2.158354 µV/code | reference firmware constant |
| Measure V window | −14.8 … +21.4 V | derived; zero at Vout = +3.3 V, ÷11 |
| Measure I resolution | 6.538718 nA/code | reference firmware constant |
| Measure I window | ±54.9 mA | derived |
| Shunt | 10 Ω, 0.1% (R23) | schematic parts list |
| Current sense gain | 3 V/V (LT1991) → 30 V/A | demo manual |
| Compliance | 0.627 µA/code, usable 1–40 mA | demo manual |
| Conversion time | 150 ms (1X, 60 Hz rejection) | reference firmware |

`tools/test_probe_parse.py` asserts the derived figures against the reference
firmware's own calibration constants, so the table above is checked rather than
asserted.

**You can measure about 318× finer than you can set.** Every precision budget
here is measure-limited and drift-limited, never DAC-code-limited. That asymmetry
is the single most important fact about this hardware.

Up to eight boards share one bus through an LTC4316 address translator, its mask
set by a 3-way DIP switch that is **read only at power-on**.

## Decision log

A decision point is a choice where the obvious reading of the code is the wrong
one. The test: *would removing this look like an improvement to someone who did
not make it?* Each row names what, why, and where it is enforced, and the code
site carries a comment pointing back here. Two links, so neither can be read
alone and misunderstood.

| # | Decision | Why | Enforced at |
|---|---|---|---|
| 1 | ESP32-S3 is the host; the RA4M1 owns the I2C bus, the EasySMU driver and the code↔SI conversion | Native web serving measured ~7× faster with ~10× the free RAM in a sibling project on this bench. The conversion belongs where the per-board calibration is read from, which is the I2C side. | `esp32/esp32_host/`, `ra4m1/` split |
| 2 | **SI values cross the link, not only raw codes** | Per-board cal lives in each board's own EEPROM, on the bus the RA4M1 owns. Converting there uses cal where it is read instead of shipping it across the link to be used on the far side. A sibling project on this bench makes the opposite choice for good reasons of its own; this is not an oversight in either. | link verbs; `smucal.h` |
| 3 | Readings carry **both** the raw code and the SI value | ~8 bytes per reading buys back the one real advantage of a codes-only link: historical runs stay recalibratable, because the codes they were derived from are still in the record. | `points.csv` columns |
| 4 | `smucal.h` is one header compiled into **both** chips | The RA4M1 applies it to readings; the host uses it only to predict code ranges for gates. Two copies of a transform that must agree is a failure mode already paid for on this bench. Do not let this become two files. | shared include |
| 5 | The EEPROM cal record is unpacked **byte-wise against the AVR layout**, never read as a struct | It was written by ATmega328 code where the record packs to 48 bytes at 1-byte alignment. The same declaration on this Cortex-M4 pads to 52 and shifts seven of fourteen fields. A struct read returns plausible garbage — floats assembled from the wrong four bytes are still floats. | `tools/probe_parse.py`, `CAL_FMT`; `smueeprom` when written |
| 6 | Fail-safe is **dark**, on a 10 s slave watchdog | A sibling project on this bench holds its last output on host loss, because going dark is worse for a plant. Here a stuck bias cooks a DUT, and 300 s of it at 20 mA destroys a small-signal part. | `IO_LINK_TIMEOUT_MS`; `ioSafeAll()` |
| 7 | `ioSafeAll()` disables **before** zeroing | Channel D is the only write that stops current. Zeroing the voltage DAC first leaves the output live for the duration of three more I2C transactions. | `ioSafeAll()` order |
| 8 | A disabled output is **not** called safe | It is pulled to ~2.76 V through ~50 kΩ — about 55 µA into a grounded DUT, enough to forward-bias a junction or charge a gate believed to be off. The value is unmeasured on this bench, so it reports as PENDING. | `dut.guard`; `meta.json` `isolation` |
| 9 | No output is restored after a reset | The host issues a safe-all once the link is up and waits for a plan. Re-asserting a remembered bias into an unknown DUT state is worse than doing nothing. | host boot path |
| 10 | Overrange sentinels are never clipped to a number | The ADC returns `±2147483647` as a flag, not a reading. A saturating transistor produces them routinely, and clipping would draw a plausible flat top. | `adcRead()`; `WHY_OVERRANGE` |
| 11 | There is no function that converts a current code without its voltage code | Current is cross-coupled to voltage by design (`i_meas_rout` multiplies the *voltage* code), so the two must come from one settled moment. Making the voltage code a required argument means the wrong call does not compile. | `smuAmpsFromCode()` signature |
| 12 | The link has **no single-read verb** | The LTC2485 returns the conversion that just finished and starts a new one, so a reading taken right after a setpoint change straddles the step. A flush-then-collect pair is the only correct recipe; a protocol that cannot express a single read cannot be misused. | `R` / `N` verbs |
| 13 | The probe sketch never writes a DAC | It runs before anything is known about which boards are present or how they are calibrated, and the output enable is a DAC channel. | `ra4m1/ra4m1_probe/` |
| 14 | Point order defaults to bit-reversal interleaving | Drift becomes a high-frequency residual instead of a slope correlated with the sweep axis; it stays deterministic so two runs compare point-for-point; and a truncated run is still a valid coarse sweep of the whole axis. | `ctVisitIndex()` |

## Things that are easy to break

- **The stale-by-one-conversion rule.** Set, wait, read, **discard**, read, keep.
  The delay buys settling; the discard buys a clean window. After a long idle the
  first read can return a conversion from minutes ago.
- **The group read.** One flush pass across every converter, then one collect
  pass — not a flush/collect pair per channel. Per-channel pairs cost ~2.3× the
  time and leave the windows ~400 ms apart, which makes the voltage-to-current
  cross-coupling compensation unsound across channels.
- **`settle_ms` is a bound, not a measurement.** The 150 ms integration window
  cannot resolve anything faster than itself, so a flat step response is not
  proof of fast settling.
- **A board added after power-on is invisible**, because the address translator's
  DIP switch is read only then. Slot numbers must never renumber.
- **One loop, no threads.** Any per-row computation in the loop risks the
  watchdog; analysis folds must be incremental and bounded, never a pass over the
  stored record.

## Companion documents

- `README.md` — what it does, how to build it, and the rough edges.
- `docs/` — measured results, with the raw captures kept beside the fits.
