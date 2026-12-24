# docs

Measured results, and the reasoning behind decisions, kept beside what they
explain. Commit messages are one line; this is where the why goes.

## The convention: raw captures stay, next to the fits

A fitted constant without the sweep it came from cannot be re-fitted, re-checked
against a different model, or explained to someone who doubts it. So a capture
and the numbers derived from it are committed together, and the capture is never
deleted once something has been derived from it.

A file here is one of three things, and says which in its first line:

- **capture** — raw instrument or serial output, unedited. Never reformatted,
  because reformatting is what destroys its value as evidence.
- **result** — numbers derived from named captures, with the derivation stated.
- **note** — reasoning, a decision's background, or a dead end worth recording.

## An unmeasured number is a PENDING marker

Never a plausible-looking figure. If a quantity has not been measured on this
bench, it is written as `[PENDING: <the measurement that closes it>]` and not as
a number that a later reader would mistake for one. A figure taken from a vendor
document or derived by arithmetic is labeled as such, every time, including in
tables where the labeling is tedious.

## Phase 0's five questions, and where each one was answered

All five are closed or explicitly parked, and the file that closes each is
named here so the scorecard does not have to be reassembled by reading
everything. Phase 0 asked them because each either confirms a load-bearing
assumption or changes the design; the answers are the reason the sequencer
looks the way it does.

| # | Question | Answer | Where |
|---|---|---|---|
| 1 | Factory cal in either EEPROM region? | **No — all 256 bytes of both read `0xFF`.** Calibration had to be created, and now is: both boards carry a v2 record with a provenance bitmap saying which fields were measured. | [`phase0`](phase0-2026-11-21.md) §2, [`calibration`](calibration-2026-11-21.md) |
| 2 | Does the group read work? | **Yes, and twice as fast as planned** — 153 ms for four converters, 7 ms window skew, against a planned ~310 ms. That is a read without the discard pass; with it, the group read takes roughly 400 ms (Details.md, "The I/O coprocessor"). One flush pass starts every conversion in parallel, so the group costs one conversion plus I2C traffic. | [`phase0`](phase0-2026-11-21.md) §3 |
| 3 | Where does the voltage ADC tap, relative to the 10 Ω shunt? | **Not before it.** A pre-shunt tap predicts 396 mV at 39.6 mA; the short reads 5.08 mV, rejecting it by 77×. The 200 mV-at-20 mA concern is closed, and the 0.086 Ω measured is an upper bound on the whole two-wire path, **not** a board constant — which is why it gets no calibration field. | [`envelope`](envelope-2026-11-21.md) §4, §4b |
| 4 | What does a disabled output actually do? | **Answered on slot 0: 2.775 V behind 47.47 kΩ, so 58 µA into a grounded device.** The voltage half was settled on 2026-11-21 (+2.76518 V / +2.77173 V, confirming the manual to three digits on both boards); the impedance half is now a 13-point fit whose intercept lands on that independent reading. **Slot 1: 48.02 kΩ to 2.7695 V**, 2026-12-18, from two known resistors; the transistor first wired for this clamped its node. | [`phase0`](phase0-2026-11-21.md) §5, [`pull-impedance`](pull-impedance-2026-11-23.md), [`bench`](bench-2026-12-18.md) §3 |
| 5 | Noise floor, and converter die temperature? | **Both answered.** Floor: ~21 µV RMS on V_CE and ~50 nA RMS on I_C over 0.0016–3 Hz, from a 1024-sample record with nothing connected and a 600 s soak. **All four converter die sensors read, 2026-11-24, with repeatability of order 5–30 mK** — the three days of "blocked on a datasheet" were our own reader testing frame bit 31 as end-of-conversion when it is SIG, the sign of the input, and the temperature signal is a positive PTAT. Each converter's code at a known temperature was taken from a cold start on 2026-12-18 and written into its board's record, and since 2026-12-20 the host converts each converter's die temperature with its own stored code (`linkTempC()` in `esp32/esp32_host/link.cpp`). | [`noise-floor`](noise-floor-2026-11-22.md), [`converter-die-temp`](converter-die-temp-2026-11-24.md), [`die-temperature`](die-temperature-2026-11-23.md) §3.6, [`bench`](bench-2026-12-18.md) §1 |

Two of those answers changed the design rather than confirming it. Question 2
made eight-board stacking cheaper than the plan assumed, because the cost is
I2C traffic and not conversions. Question 5's die-temperature gap **was**
recorded as the one real loss, because without it a sweep's drift number
cannot be split into instrument drift and DUT drift — and it stayed open for
three days against a cause that was in our own reader rather than in the
converter. It is closed now, and the lesson it left is worth more than the
measurement: **a finding can outlive the bug that produced it.** The bug was
diagnosed and fixed in the shipped driver months earlier and never back-fixed
in the probe, so the probe kept reporting a conclusion three sessions then
built upon.

The probe captures those answers came from are named `probe-<date>.json` and
`probe-<date>.txt`, from
`python tools/probe_parse.py --port <PORT> --json docs/probe-<date>.json`, one
pair per bench session. They stay here whatever is derived from them.
