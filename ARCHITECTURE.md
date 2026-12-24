# CurveTracer architecture

A web-driven multi-channel source-measure instrument built on one Arduino UNO R4
WiFi driving one to eight EasySMU (DC2591A) boards over the Inter-Integrated
Circuit (I2C) bus.

Every abbreviation is expanded the first time this file uses it; the full list
is in [`acronyms.md`](acronyms.md).

**Current state: running instrument.** Both halves are written and flashed,
both are updatable over the air, and all five measurement classes have run on
hardware. Beside them sit a live trace (supply, meters, thermometer) and a
waveform generator. Each board carries calibration in an electrically erasable
programmable read-only memory (EEPROM) of its own. Runs are stored
on LittleFS at record version 4, and the sequencer executes a step list it
builds from the plan rather than branching on the measurement class.

Every number below is labeled with where it came from, and that labeling is
load-bearing: a vendor figure, a reference-firmware constant, derived
arithmetic and a measurement on this bench are four different kinds of claim.
Measured values live in `docs/` beside the captures they came from.

## What it is for

Current measurement is the product. One channel forces a bias (a transistor's
base, an op amp's supply, a converter's input) while another measures the
resulting current and voltage. One engine serves transistor curve families,
op-amp open-loop direct current (DC) gain and power-supply rejection ratio
(PSRR), low-frequency noise, and device under test (DUT) converter linearity.

It is slow by construction and that is accepted: roughly one settled point per
second. The design spends that time on averaging and drift tracking rather than
trying to go faster.

The instrument's job is to record what was actually measured, not what was
planned, and to refuse to report numbers it cannot resolve.

## What it can honestly claim

**Precision is what makes a response repeatable. Accuracy is what makes it
comparable** — across operators, instruments and domains. A measurement can
have either without the other, and most results here currently have the first
and not the second. The voltage reference on the board is reasonably stable;
what is missing is a calibration standard. Calibration, with date and
traceability, lives in each EasySMU board's own EEPROM.

**Time constants come from the SHAPE of a curve, so every scale error
cancels**: a 10% error in the current scale does not move where an exponential
bends. They are limited by resolution and by the time base, both good here — a
thermal relaxation on this bench fits to 13 m°C over 210 points, and its slow
constant agrees within 3% with the same system measured under the opposite
drive condition. The step response and the relaxation after it are one linear
system under two drive conditions, which is why one engine can measure a
thermal impedance, a settling time or a relaxation spectrum as well as draw a
family. That formalism is domain-neutral: it assumes nothing about mechanism.

**Absolute figures are a different matter**, because they depend on every scale
factor between the quantity and the number. A junction-to-ambient thermal
resistance in °C/W rests on the current scale, the voltage scale, and the
coefficient that converts current into temperature. On this bench the first two
are partly calibrated and the third is a textbook figure never measured on the
DUT — so the thermal resistance moved 101 → 106 → 126 °C/W as the method
improved, while the conversion factor underneath it never changed.

The rule that follows: **report shapes and ratios freely; report absolutes
with their calibration state attached.** The v2 record's provenance bitmap
exists for exactly this, naming which constants were measured on the unit and
which are carried-over typicals.

The limits follow from the same frame. One conversion is 150 ms, so any
process faster than that is outside the window entirely — no averaging, fitting
or cleverness recovers information that was never sampled.

## The hardware, as documented

Per board: an LTC2655-H16 quad 16-bit digital-to-analog converter (DAC;
4.096 V full scale, internal
reference) with channel A the output voltage, B the source current limit, C the
sink current limit, and D the LT1970A output enable used as one bit. An LT1970A
output stage at a gain of 11 from DAC to output, set by an LT5400-3 matched
network. Two separate LTC2485 24-bit delta-sigma analog-to-digital converters
(ADCs), both differential against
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
| Conversion time | 131–132 ms | **measured**, `docs/phase0-2026-11-21.md` §3 |
| Conversion time | 157.2 / 160.3 / 163.5 ms min/typ/max | datasheet, 1X 50 Hz |
| Group read, 4 converters, no discard pass | 153 ms, 7 ms window skew | **measured**, `docs/phase0-2026-11-21.md` §3 |
| Noise floor, 0.0016–3 Hz | ~21 µV root mean square (RMS) V, ~50 nA RMS I | **measured**, `docs/noise-floor-2026-11-22.md` |
| Series resistance, output path | ≤ 0.086 Ω, two-wire | **measured**, `docs/envelope-2026-11-21.md` §4b |
| Disabled-output voltage | +2.76518 V / +2.77173 V | **measured**, `docs/phase0-2026-11-21.md` §5 |
| Disabled-output impedance | 47.47 kΩ slot 0, 48.02 kΩ slot 1 | **measured**, `docs/pull-impedance-2026-11-23.md`; slot 1 `docs/bench-2026-12-18.md` §3 |
| Disabled-output pull current | 58 µA into ground | **measured**, same fit |
| Converter die temperature | reads on all four; **5–30 mK** repeatability, n=8 | **measured**, `docs/converter-die-temp-2026-11-24.md` |
| Converter die, absolute | each converter's code at 298 K, in its board's record | **measured**, cold start against a thermometer, `docs/bench-2026-12-18.md` §1; the host converts with each converter's own, T = 298 K × code / R0 (`linkTempC()`), and labels a converter still on the typical R0, which reads 14 to 17 °C low |
| RA4M1 die, absolute | internal reference 1.4930 V, set against a thermometer; slope −3.65 mV/°C | reference **measured** at one cold start on this board (`LINK_MCU_VREF`, `linkMcuTempC()`), slope **typical**; about 0.09 °C a code |
| Self-linearity, both channels summed | 44.5 µV RMS over 24 V, about 2 parts per million (ppm) of span | **measured**, run 101, `docs/bench-2026-12-18.md` §5 |
| Waveform write rate | at most one DAC write per tick of at least 130 µs, about 7,690/s, at 400 kHz with the clock-low time in spec (a bit rate low (BRL) of 28); from 9 Hz up the tick is stretched to fit whole points a cycle, 143 µs at 1 kHz. The longest gap between ticks measured 115 to 125 µs on 2026-12-20, on the earlier tick of at least 110 µs, and has not been re-measured since the tick went to 130 µs | **measured**, `Details.md`, "As a waveform generator" |
| Converter warming, 39 s sweep | **+0.6 to +1.6 K**, I converters ~2× the V converters | **measured**, `docs/anchor-temp-2026-11-24.md` |
| Host die temperature | ~1 °C quantization | **measured**, 82 samples, `docs/die-temperature-2026-11-23.md` §1 |
| `Tm` group, 2 slots | 550 ms, four conversion windows | **measured**, `docs/converter-die-temp-2026-11-24.md` |

`tools/test_probe_parse.py` asserts the derived figures against the reference
firmware's own calibration constants, so the table above is checked rather than
asserted.

Three of the measured rows contradict what the plan assumed, and all three
contradictions were in the instrument's favor: the group read is twice as fast
as budgeted, the conversion is faster than the reference bound, and the voltage
tap is *not* before the shunt — so the 200 mV-at-20 mA series error that would
have tilted every output-conductance number does not exist. The one that went
the other way is noise: 21 µV against a 6–10 µV estimate quoted from memory.

**You can measure about 318× finer than you can set.** Every precision budget
here is measure-limited and drift-limited, never DAC-code-limited. That asymmetry
is the single most important fact about this hardware.

Up to eight boards share one bus through an LTC4316 address translator, its mask
set by a 3-way dual in-line package (DIP) switch that is **read only at
power-on**.

## Decision log

A decision point is a choice where the obvious reading of the code is the wrong
one. The test: *would removing this look like an improvement to someone who did
not make it?* Each row names what, why, and where it is enforced, and the code
site carries a comment pointing back here. Two links, so neither can be read
alone and misunderstood.

| # | Decision | Why | Enforced at |
|---|---|---|---|
| 1 | ESP32-S3 is the host; the RA4M1 owns the I2C bus, the EasySMU driver and the conversion between raw codes and the International System of Units (SI) | Native web serving measured ~7× faster with ~10× the free random-access memory (RAM) in a sibling project on this bench. The conversion belongs where the per-board calibration is read from, which is the I2C side. | `esp32/esp32_host/`, `ra4m1/` split |
| 2 | **SI values cross the link, not only raw codes** | Per-board cal lives in each board's own EEPROM, on the bus the RA4M1 owns. Converting there uses cal where it is read instead of shipping it across the link to be used on the far side. A sibling project on this bench makes the opposite choice for good reasons of its own; this is not an oversight in either. | link verbs; `smucal.h` |
| 3 | Readings carry **both** the raw code and the SI value | ~8 bytes per reading buys back the one real advantage of a codes-only link: historical runs stay recalibratable, because the codes they were derived from are still in the record. | `points.csv` columns |
| 4 | `smucal.h` is one header compiled into **both** chips | The RA4M1 applies it to readings; the host uses it only to predict code ranges for gates. Two copies of a transform that must agree is a failure mode already paid for on this bench. Do not let this become two files. | shared include |
| 5 | The EEPROM cal record is unpacked **byte-wise against the AVR layout**, never read as a struct | It was written by ATmega328 code where the record packs to 48 bytes at 1-byte alignment. The same declaration on this Cortex-M4 pads to 52 and shifts seven of fourteen fields. A struct read returns plausible garbage — floats assembled from the wrong four bytes are still floats. The v2 record this bench now writes keeps the same discipline for the same reason — stated byte offsets, never a struct read — because it is an I2C part shared with other tools and built for two different chips. | `tools/probe_parse.py`, `CAL_FMT`; `shared/smucalrec.h` offsets; `shared/smuio.h` |
| 6 | Fail-safe is **dark**, on a 10 s slave watchdog | A sibling project on this bench holds its last output on host loss, because going dark is worse for a plant. Here a stuck bias cooks a DUT, and 300 s of it at 20 mA destroys a small-signal part. | `IO_LINK_TIMEOUT_MS`; `ioSafeAll()` |
| 7 | `ioSafeAll()` disables **before** zeroing | Channel D is the only write that stops current. Zeroing the voltage DAC first leaves the output live for the duration of three more I2C transactions. | `ioSafeAll()` order |
| 8 | A disabled output is **not** called safe | It is pulled to ~2.77 V through ~48 kΩ — about 58 µA into a grounded DUT, enough to forward-bias a junction or charge a gate believed to be off. Both halves are now measured on slot 0 — +2.76518 V directly, and 2.775 V behind **47.47 kΩ** by a 13-point fit — so the pull current is **58 µA** and no longer a quotation from the manual. **The word "safe" still does not appear, and the number was never the reason:** 58 µA into a junction a reader believes is off is the reason, and measuring it precisely does not make it smaller. Slot 1 measured 48.02 kΩ to 2.7695 V on 2026-12-18 with known resistors. | `dut.guard`; `meta.json` `isolation`; `docs/pull-impedance-2026-11-23.md` |
| 9 | No output is restored after a reset | The host issues a safe-all once the link is up and waits for a plan. Re-asserting a remembered bias into an unknown DUT state is worse than doing nothing. | host boot path |
| 10 | Overrange sentinels are never clipped to a number | The ADC returns `±2147483647` as a flag, not a reading. A saturating transistor produces them routinely, and clipping would draw a plausible flat top. | `adcRead()`; `WHY_OVERRANGE` |
| 11 | There is no function that converts a current code without its voltage code | Current is cross-coupled to voltage by design (`i_meas_rout` multiplies the *voltage* code), so the two must come from one settled moment. Making the voltage code a required argument means the wrong call does not compile. | `smuAmpsFromCode()` signature |
| 12 | The link has **no single-read verb** | The LTC2485 returns the conversion that just finished and starts a new one, so a reading taken right after a setpoint change straddles the step. A flush-then-collect pair is the only correct recipe; a protocol that cannot express a single read cannot be misused. | `R` / `N` verbs |
| 13 | The probe sketch never writes a DAC | It runs before anything is known about which boards are present or how they are calibrated, and the output enable is a DAC channel. | `ra4m1/ra4m1_probe/` |
| 14 | Point order defaults to bit-reversal interleaving | Drift becomes a high-frequency residual instead of a slope correlated with the sweep axis; it stays deterministic so two runs compare point-for-point; and a truncated run is still a valid coarse sweep of the whole axis. | `ctVisitIndex()` |
| 15 | The sequencer is built in **three layers**: cards know volts and amps, the engine knows points and actions, a versioned wrapper knows the device | A measurement class was a `switch` in five places, so adding the diode class meant copying an advance rule into a fifth. The classes differ in exactly three things — which card has which role, the grid, and what to compute after — and all three are data. | `docs/architecture-channels-and-steps.md` |
| 16 | The engine executes a **step list** and never learns the class | `seqStepsBuild()` is the only function left that knows what a class means; `SQ_SET`, `SQ_ADVANCE`, the grid, the point count, the time estimate and the engine gate contain no `mclass` at all. Eight branches became two questions: is this step over, and did anything move. | `CtStepList`; `sweep.cpp` |
| 17 | A step carries a **generator**, not a materialized point list | Eight bindings at the 4096-point ceiling is ~512 kB of points against 95 kB of free heap. A step holds ends, a count and a shape, and the engine decodes one index at a time — RAM is O(steps) and independent of point count. | `seqStepVoltage()` |
| 18 | The gate runs in **three tiers**, and the engine tier does not trust the wrapper | Hardware, then device semantics, then the envelope. The engine tier **enumerates** every index of every step and asks what voltage will actually be commanded, rather than checking the declared end points and trusting the grid between them — a few thousand float evaluations, once, at ARM. That is what makes "the engine never trusts the wrapper" a mechanism instead of a sentence. | `gateEngine()` |
| 19 | `tag` on a step is **opaque to the engine** | The wrapper stamps each step and the engine copies it into the row without interpreting it, which is the seam that keeps the engine type-blind while the chart can still label a thermal run's three phases. | `CtStep.tag` → `RunRow.curve` |
| 20 | A measurement may move a setpoint only in **closed form** | `CT_SERVO_HOLD_POWER` is the one place a reading feeds back into a command: a named law, one binding, and a clamp the engine gate verified. It cannot add a row, remove a row, or leave the envelope. An open-ended feedback rule would make every gate advisory. | `CtServo`; `gateEngine()` |
| 21 | The run directory carries `steps.json` — what was executed, beside the plan it came from | A plan is an intent and a step list is the thing that ran; after a wrapper change the two differ, and only the second explains a stored row. Written as its own file because the meta record is read, patched and rewritten through four buffers, where a short read writes a truncation back in silence. | `runstoreOpen()`; `GET /api/run/steps` |
| 22 | Per-slot reset counts for each over-the-air (OTA) image slot live in **non-volatile storage (NVS)**, and the cause is charged to the slot that was running **before** this boot | The rollback window was a timer with no evidence behind it: nothing could say whether a freshly flashed image restarts more than the one it replaced. `esp_reset_reason()` describes how the *previous* run ended, and after an OTA or a revert that run was in the other slot — so attributing by the running slot would credit every new image with its predecessor's last restart, on exactly the boot anyone reads this for. | `slotstat.h`; `GET /api/ota/slots` |
| 23 | The supply and the meters are **one panel and one engine**; the modes differ only in which cards are enabled | Forcing and metering are the same circuit. The forcing pair differ in which loop regulates; the probe enables only the drive card, the voltmeter neither and the ammeter both at 0 V. A separate supply panel would be a second copy of the yield-to-the-sweep rule and the let-go-on-stop rule, and on the day they disagreed the one that mattered would be whichever the operator had open. | `MON_MODE_*`; `monSet()` |
| 24 | The ammeter's burden closes only onto a node already at the card's **own off state** | Enabling a 0 V output is the one manual action that commits to current before anything is known about what is connected. The hardware already bounds that current — limits are written before the enable, and the limiter was measured holding the operating point into a dead short at every setting from 1 to 41 mA — so this gate is about whether the number *means* anything, not about survival: a card sitting in its own limit reports the limit and not the source. A node held anywhere but 2.770 ± 0.100 V is held by something stiff, so every real source is refused and the procedure is to arm, then connect. **What it cannot do:** no passive reading separates a current source at compliance from a voltage source at the same voltage, so a stiff source inside the window passes — caught after closing by the 50 mV and 95%-of-limit tests instead. | `monArmCheck()` |
| 25 | The voltmeter is a **±12 V bench meter whose loading is measured**, and claims no high-impedance input | A disabled terminal sits at ~2.77 V behind ~48 kΩ, so reading one pulls about 58 µA on it. At this instrument's scale that is immaterial against what it is for — a rail, a supply output, a divider, another card — and it is not immaterial against a high-impedance node, so the difference is **reported rather than assumed**: the current converter reads at the same moment and the loading sits beside every voltage. Phase 0 §5 once forbade using a disabled output as a voltmeter at all, which was the right guard while the loading could only be guessed from an unmeasured impedance and is not one now; the safety half of that sentence stands, and a disabled output is still never called safe. | `MON_MODE_METER_V`; `docs/phase0-2026-11-21.md` §5 |
| 26 | The admission test runs in the **pump**, not in the request handler | It needs a reading, and a reading takes about half a second to arrive; testing it in the web request handler would block the server on a converter. So arming is a state rather than a step: the mode is applied with nothing enabled, the ordinary read path produces the open-terminal sample, and the sample that caused a refusal stays in the ring where it can be looked at. | `MON_ARM_READ`; `monPump()` |
| 27 | Converter die temperature crosses the link and lands in the record **as codes, never degrees** | The datasheet's conversion needs `R0` — one code per converter at a known temperature — and both calibration EEPROMs were blank when this was decided. Since 2026-12-18 each record holds its converters' codes at 298 K, so a reader can convert; the run record still keeps the code. A degree computed without it carries another unit's proportional to absolute temperature (PTAT) initial-value variation, which is exactly what the one-time calibration exists to remove; converted with the one typical `R0`, the four sensors read 3.7 °C apart for that reason while sitting side by side, and with each converter's own stored code they read about 0.8 °C apart (24.6 to 25.4 °C, 2026-12-20). A code is the measurement, and a *ratio* of codes is already a temperature ratio, so the drift figure these exist for needs no calibration at all. | `LinkTemp`; `RunTempRow`; `doTempRead()` |
| 28 | The temperature sampler **stands down while the sequencer runs**, and a run keeps its own anchors | The link has exactly one owner, and a `Tm` group costs about 550 ms. A free-running ring that interleaved itself into a sweep would both fight for the link and scatter one run's thermal history into a buffer that outlives it. So there are two records on purpose: `/api/temp` is the bench between runs, `/api/run/temp` is what happened during one. | `thermPump()`; `SQ_TEMP_REQ` |
| 29 | The temperature anchor is diverted from the **tail of `SQ_RECORD`**, and anchors on a **clock** | One way in and one way out: `SQ_ADVANCE` has four exits and threading a detour through all of them would be four chances to lose a point. Taking it after the row is written means an anchor can never sit between a measurement and its record. The clock rather than a point count because drift is a time phenomenon and point durations are not uniform — a static step reads every ~200 ms where a cooled one takes seconds. | `SEQ_TEMP_MS`; `SQ_TEMP_WAIT` |
| 30 | A missing temperature anchor **does not fail the run** | A timed-out point read makes a run partial because that reading *is* the measurement. A temperature sits beside the measurement to explain it, so a lost anchor costs one sample and the sweep carries on. Marking a curve family partial over a missing temperature would be the diagnostic damaging the thing it exists to explain. | `SQ_TEMP_WAIT` |
| 31 | An **unrecognized plan argument is refused**, not ignored | The hazard is asymmetric: a misspelled current limit silently ran at the *stored* limit, which may be higher than the one asked for, and no gate can catch that because every gate sees the value actually loaded. A typo that widens a limit cannot announce itself. Found by making the mistake — a run was started with `ilim_coll_a`, the struct field name rather than the argument name `ilim_c`, and both limits were dropped. 400 rather than 422, because 422 means a plan that parsed and then broke a rule. | `kCtPlanArgs`; `ctPlanArgsOk()` |
| 32 | The asset generator is **vendored into this repository**, and the library's copy is the fallback | A clone should build its own web assets without resolving a second checkout, and a template-specification change should be taken up deliberately rather than arriving with whatever the library is at that moment. The ordering matters: were the library preferred, the vendored copy would never run and would rot unnoticed — the cost of two copies with none of the reproducibility. | `tools/mkhtml.py`; `tools/vendored.md` |
| 33 | The thermometer is a **fifth mode of the live trace**, not a panel of its own | Watching a temperature move while turning a knob is the same act as watching a current move, so it belongs on the engine that already does that. It sends `Tm` where the others send `R`; both groups end with the same terminator, so the pump's completion test is unchanged. The four sample fields keep their converters and change their units, and the state block **declares** those units rather than letting a client infer them from the mode name — a chart with the wrong unit is read as a measurement, not as a bug. | `MON_MODE_TEMP`; `monPump()` |
| 34 | One predicate answers **"does this mode close an output"** | It was written out as `mode != MON_MODE_METER_V` in three places — the `driving` flag, `limited_by`, and the current-limit check — and a fifth mode that enables nothing made all three wrong at once. The first reported `driving: true` for a thermometer, which is the panel asserting an output is live when nothing is enabled. Not the same question as `MON_MODE_IS_METER`: an ammeter is a meter **and** closes its burden onto the node. | `MON_MODE_ENABLES()` |
| 35 | The temperatures appear **under the trace of the mode that causes them**, from the ring rather than the trace | The link has one owner and the trace is using it, so a second live read is not available — but the background ring already samples during a monitor run, and quadrupling its rate while the panel is up costs the trace about one sample in twenty. The line states its cadence and its sample's age instead of looking live and being a minute stale. | `THERM_PERIOD_WATCH_MS`; `mon-temp` |
| 36 | `GET /api/whoami` is **ungated** | Identity is a claim — anything that can answer on this port can make it — so there is nothing in the report to protect, and requiring a token to learn what a board is defeats the point of asking. Nothing in it may ever carry a secret; `attest` is `none`, and that is honest. | `ctweb.h` route |
| 37 | Every identity value is **assembled once, at boot**; a report is a format operation over bytes already in RAM | The format was implemented three times by hand elsewhere before a shared core existed, and all three independently put I/O on the request path — one of them a 31 KB flash cyclic redundancy check (CRC) on every call to an ungated endpoint. The bug was not in any of the three; it was in there being three. | `whoami.cpp`; `iowhoami.h` |
| 38 | The identity core is **vendored, not depended on** | `shared/whoami_core.{c,h}` are byte-identical copies of the reference emitter, compiled into both images like `smucal.h`. A build that needed a neighboring checkout would break for anyone holding only this repository, and would silently change whenever the neighbor was edited. Kept honest by comparison: `tools/whoami_vendor_check.py`, where exit 2 means nothing was compared and is not a pass. | `shared/whoami_core.*` |
| 39 | The host **relays the slave's report verbatim**, cached from discovery | A relay that reformats is a second emitter whose conformance nobody checks. Fetching per request would mean a synchronous wait inside a Hypertext Transfer Protocol (HTTP) handler for a reply with no terminator; discovery already runs at boot and on every detected slave reboot, which are exactly the moments the answer can change. | `GET /api/whoami?dev=slave` |
| 40 | The slave has **no `previous` field; the host keeps a `slave` field for it** | Every RA4M1 reset runs the resident bootloader at `0x0000` first, and it owns the low static RAM a retained record needs — so that half can say why it restarted, but never how its last run ended. The host survives those resets and detects each one. Its `outputs` is the slave's own echo, because a reset does not reach the EasySMU boards: their DACs hold, so a slave that went while outputs were live left a DUT biased with nobody watching. | `docs/slave-history-2026-11-22.md` |
| 41 | Per-slot reset counts live in **NVS, not real-time clock (RTC) memory**, and keep **two counters** | The slave reboot count is "since the rail came up", and RTC memory dying with the rail makes that true for free. Slot counts are "since this image was flashed", which outlives the rail — in RTC memory they would read zero every morning. `boots` is charged to the slot that started; `ends` to the slot that was running when a run finished (see 22); `reverts` is counted in `otaService()`, the only place that knows a reboot is a rollback. `ledger_off` is reported, never enforced. | `slotstat.cpp`; `otaService()` |
| 42 | A saved default plan **merges** into one stored `CtPlan`, and **the struct size is the version** | `ctPlanFromArgs()` starts from the current defaults and overlays only posted fields, so saving a diode plan keeps the thermal timings. The record is guarded by a magic, a CRC32 and `sizeof(CtPlan)`: add a field and the stored record stops matching, so compiled defaults return rather than the new field reading stray bytes. Saving runs no gates — they need the link up — so a bad default is refused by name at dry run instead. | `seqPlanDefaults()` |
| 43 | Resistance is a **reported measurement with its own spread and refusal**, not arithmetic left to the reader | R = V/I on one card from one reading, reported with one standard deviation from the measured noise floor. Below 0.5 µA, ten times the current noise, the field is **empty rather than a number**: a near-open circuit would otherwise read as a large resistance quoted to many digits. The spread is noise only, and says so, because a gain error moves R without widening it; the known-resistor check is what measures that. | `ctres.h`; `c<N>_r`, `c<N>_r_sd` |
| 44 | A self-linearity run with **any current-limited row is `invalid`**, not `clean` | Tied outputs driven to the same voltage stay within a few millivolts of their commands; a row where an output missed its command means that output went somewhere other than the other card. Run 100 had slot 0's red jack on ground, was limited on all 49 rows, and was recorded `clean`; run 101, wired right, had no limited row. With no fixture declaration, this verdict is the only check on the wiring. | `sweep.cpp`; `docs/bench-2026-12-18.md` §5 |
| 45 | The calibration relay passes **five verbs and nothing else**, and is refused while anything holds the outputs | With no Universal Serial Bus (USB) path to the RA4M1, the record can only be written through the host. A general passthrough would be a second control path around every gate, so the relay names its verbs (`?`, `C?`, `B?`, `G`, `W`); it blocks the loop for its wait and a write takes the bus, so it yields to a run, the supply and a wave. The RA4M1's own refusals of `W` stand unchanged. | `POST /api/cal/cmd`; `tools/writecal.py --host` |
| 46 | The waveform is **generated on the RA4M1, with no readback**, and the host only starts and stops it | A converter read holds the bus for about 160 ms, and a link round trip per point would cap the rate far below the bus. So the host sends one plan and watches a status line. The bus runs at 400 kHz **only while a wave runs**, because raising it changes every transaction on the stacked bus, and no other mode has been verified at that speed. | `wavegen.h`; `wave.h` |
| 47 | Every waveform point is **computed when it is written**, not looked up | A 256-point table caps a slow wave at about 7 effective bits however many writes a period it gets, and the RA4M1's floating-point hardware computes a point in a few microseconds against a write of about 117 to 130 µs. Computed, a slow wave steps one DAC code at a time. | `waveShape()`; `waveCode()` |
| 48 | While a wave runs, the RA4M1's replies **go through the serial driver's interrupt**, from a ring | The board core's serial write waits until its last character has gone, and that wait ran in the loop that then wrote the points: every reply held the wave flat for about 2 ms, seen on a scope. The driver handle is private in the core's class and is reached through an explicit template instantiation, so this depends on the core's layout (see below). The driver does not refuse a transfer while one is in flight (its busy check is compiled out with parameter checking), so the ring checks the driver's unsent count itself; without that, back-to-back replies were cut at 16 bytes. | `linktx.h` |
| 49 | Waveform points are **paced by a hardware timer**, and each write is started without waiting | Written from the main loop, the wave stood still for up to about 390 µs whenever the loop answered the host or did its other work, about 0.3 times a second, measured 2026-12-20. A timer interrupt now advances the phase by a fixed step, computes the point and starts its I2C write through the driver directly; the next tick collects the result. From 9 Hz up the tick is stretched so every cycle has a whole number of points. The interrupt runs below the I2C and serial-port (universal asynchronous receiver-transmitter, UART) interrupts, so it never delays a transfer. It reaches the Wire object's private driver handle and status the same way `linktx.h` reaches the UART's. | `wavegen.h`, `waveIsr()` |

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
- **A timed step honors both its clock and its row bound.** `n` is the bound the
  gates were given, which is what makes the flash and row-count gates true
  rather than approximate; the clock is the real axis and normally fires first.
  So a thermal run that finishes exactly as designed ends *short of* its bound —
  which is why "did it finish" cannot be a row count, and is instead whether the
  engine walked off the end of the step list.
- **`settle_ms` is charged twice**, once by `SQ_ENABLE` so the first point has
  the same thermal history as every other one, and again by `SQ_SET`.
  `seqEstimateMs()` charges both, and follows the engine's other waits one for
  one: a static step pays its settle once, not per row.
- **The waveform leans on three private members of the board core**: the
  UART's driver handle (`linktx.h`), and the Wire object's driver handle and
  transfer status (`wavegen.h`). A core update that renames or moves one
  breaks the build, which is the safe way for it to fail. One that changes
  how the drivers behave would not: the UART driver starting to refuse a
  busy write is harmless, but Wire's callback no longer setting its status
  would leave every tick finding a write still running. The status line's
  `gaps` count and `errs` are the checks.
- **Nothing else may use the I2C bus while a wave runs**, because the timer
  interrupt starts writes on it at any moment. `waveVerbAllowed()` is the
  gate, and anything added to it must not touch the bus.
- **The RA4M1 runs on a 4 KB stack of its own**, not the core's 1 KB block,
  which the identity report overran by about 520 bytes. `setup()` moves the
  stack pointer there and never returns, and the chip's stack pointer
  monitor resets the chip if the stack leaves it, with `stack_error` as the
  reset cause (`memStackRun()` in `ra4m1/ra4m1_io/iomem.h`). The `?` memory
  line reports the peak, and a RAM note goes out if less than 512 bytes have
  never been used.

## Companion documents

- `README.md` — what it does, what it has measured, and where to go next.
- `Details.md` — building, flashing, calibrating, running, and troubleshooting.
- `docs/open-items.md` — what is not done, and the known rough edges.
- `docs/` — measured results, with the raw captures kept beside the fits.
- `docs/architecture-channels-and-steps.md` — the three-layer sequencer, stage
  by stage, including what each stage deleted and the four engine-tier refusals
  that are written and cannot yet be fired.
- `docs/envelope-2026-11-21.md` — what the hardware actually does, as against
  what the datasheets say.
- `datasheets/` — the UNO R4 WiFi board documents, and source links for the
  EasySMU schematic and demo manual, every part datasheet on it, and the
  board's two chips: those are their publishers' copyright, so they are
  linked rather than carried. Its README records what the schematic confirms
  in the table above.
- `docs/noise-floor-2026-11-22.md` — the floor, and the settling tail that was
  hiding it.
- `docs/slave-ota.md`, `docs/slave-history-2026-11-22.md` — updating the RA4M1
  over the air, and why its reboot history is kept by the other chip.
