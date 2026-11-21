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

## Phase 0 captures this expects

Named `probe-<date>.json` and `probe-<date>.txt` from
`tools/probe_parse.py --port <PORT> --json docs/probe-<date>.json`, one pair per
bench session, plus a `result` file per question once answered:

1. Whether either calibration region in each board's EEPROM carries the key.
2. Group-read timing and inter-converter skew.
3. Where the voltage ADC taps relative to the 10 ohm shunt. Until this is
   answered, every curve carries an unquantified series error that reaches
   200 mV at 20 mA.
4. What a disabled output actually does, in volts and ohms.
5. The noise floor, and converter die temperature beside it.
