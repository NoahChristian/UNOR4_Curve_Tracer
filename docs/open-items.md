# Open items

What is not done, and what is known to be rough. The top-level README carries
a one-line summary of the main ones; this is the full list. Paths are relative
to the repository root.

How each one gets closed, in what order, and what "done" means for it, is in
[`closeout-2026-12-18.md`](closeout-2026-12-18.md).

## Closed at the bench, 2026-12-18 and 2026-12-19

Taken off this list; each result is in
[`bench-2026-12-18.md`](bench-2026-12-18.md), under the section named.

- **Each converter's R0**, from a cold start against a thermometer (section
  1), and written into both records as `tdie_vadc_code` and
  `tdie_iadc_code` ("Record fields filled").
- **The RA4M1's die sensor** reads on hardware, and the cold start puts its
  internal reference at 1.4930 V (section 1).
- **Resistance** against a 1 kΩ and a 10 kΩ, both 0.01 % (section 2). Both
  sit within their marking once the current reading's offset and voltage
  slope are fitted, and both slots' current pairs were refitted from the
  10 kΩ sweep and written.
- **Slot 1's pull impedance**: 48.02 kΩ to 2.7695 V (section 3).
- **The ammeter's admission gate** refused on hardware (section 4).
- **Self-linearity** on hardware, run 101: about 2 ppm of span left after
  offset, gain and the shunt taps (section 5).
- **A timed step's final temperature anchor**: a `CT_STEP_TIME` run's
  `temp.csv` now ends after its last point (closeout note, check 2).

## Next firmware work

- **Use the temperature codes on the host.** `MON_TEMP_MK_PER_CODE` in
  `esp32/esp32_host/monitor.h` and `TEMP_MK_PER_CODE` in
  `esp32/esp32_host/web/app.js` are one borrowed value, `298000 / 2272596`,
  for all four converters, which reads these converters 14 to 17 °C low.
  Each converter's own code is in its record and arrives on the `c` line, so
  temperature can be absolute, `298 K × code / tdie_code`, and a change in it
  is about 5 % larger than the borrowed slope reports (2272596 / 2157500 =
  1.053 on slot 0's voltage converter). Until then every converter
  temperature on the page and in a run is a **change**. Nothing converts the
  RA4M1's own sensor codes yet either; the same pass can, with its reference
  at 1.4930 V and the formula in the bench note, section 1.
- **A few failed DAC writes in slow waves.** 2026-12-19, after every point
  became computed: 1 failed write in 24,272 on a 1 Hz sine, 3 in 24,490 on a
  1 Hz exponential, none at 0.1 Hz, and 2 in about 200,000 at 1 kHz once
  replies went through the UART driver. None in any wave before points
  were computed. A failed point is retried on the next pass, about 100 us
  later, and 20 in a row take the outputs safe, so the output is late by one
  write, not wrong. Cause unknown.

## To do

- **Measure the two tempco coefficients.** `tools/tempco.py` carries
  placeholders, and every absolute °C and °C/W figure rests on them at ≥10%
  systematic. Time constants are unaffected, which is why they are the numbers
  worth quoting today. Blocked: the method steps the ambient temperature, and
  there is no temperature chamber on this bench.
- **Check that a miswired self-linearity run reads `invalid`.** A run with an
  output in its current limit is now `invalid` rather than `clean`
  (`sweep.cpp`), written after run 100 was recorded `clean` with slot 0's
  red jack on ground. No miswired run has been made since. Wiring is still
  not declared, so this verdict is the only check on it.
- **Swap the two boards' DIP settings and boot.** The slot check reports
  `unit_id` 1000 and 1001 on slots 0 and 1, which is check 1 of the
  closeout note. Checks 5 (a swap: the ids follow the boards) and 6 (two
  boards on one setting: `rec` 2, refused) need boards moved and are not
  run.
- **A mode that drives one card while another only watches**, which is what
  the plan called `ROLE_PROBE`. Every live-trace mode is symmetric — the
  supply pair drive both cards, the voltmeter neither, the ammeter both — and
  the waveform holds its return card at 0 V, so the asymmetric case has no
  route through the web interface at all. `tools/pullfit.py` had to go at
  the coprocessor over USB to take a measurement the instrument should be
  able to take of itself.
- **Per-device power accounting beyond two cards.** The anchor and drift logic
  still assumes one swept axis.
- `CLASS_GAIN` — op-amp open-loop gain and PSRR. Needs a buffering fixture, and
  buffering rather than gain is the binding constraint: these SMUs have no
  high-impedance sense input, so a disabled channel used as a voltmeter loads
  the node with ~50 kΩ to 2.76 V.
- **A second producer of step lists**, which is what would let the four
  unexercised engine-tier refusals be fired at all.

## Rough edges

- **The RA4M1's stack runs past its 1 KB block, by 432 bytes.** Peak
  1,456 bytes, measured 2026-12-19 with the `?` memory line, which watches
  both the stack and the heap. The block's size is `BSP_CFG_STACK_MAIN_BYTES`
  in the board core, which a sketch cannot change, and nothing stops the
  stack at its end, so the overshoot lands in unused heap. **Harmless while
  the heap stays empty; it corrupts what the heap holds if it ever grows up
  to it.** The deep path is the identity report (`W?`), which the host asks
  for at every boot. Its buffers are already off the stack (static, and
  `iowhoReport()` is `noinline`); the frames `-fstack-usage` lists add to
  about 1,170 bytes, and the rest is the C library's `snprintf` under the
  vendored identity core. Getting under 1,024 needs that core to use less
  stack, which is an upstream change.
- **A fast wave is a staircase.** About 10,000 DAC writes a second is the
  bus's limit at 400 kHz, so a 1 kHz sine gets about 10 points a period,
  about 2 effective bits, and each point is held until the next. A wave
  keeps full DAC resolution only while it moves less than one code per write
  (Details.md, "As a waveform generator"). Above that, smoothing needs an
  analog low-pass filter on the output, which is a hardware change.
- **The host's own die sensor quantizes at about 1 °C**, measured: 82 samples
  over 60 s returned exactly two values a degree apart. It is logged and
  published because a coarse attributed temperature beats none, but it cannot
  see what the converters see — during a 39 s sweep it reported one unchanged
  number while the converter dies rose 0.6–1.6 °C.
- **The idle temperature ring has gaps by design.** Its sampler stands down
  whenever the sequencer or a wave is running, because the link has one
  owner and a sweep's temperatures belong in that run's own `temp.csv`. So
  the trend on the page is the *bench between runs*, and a run's thermal
  history is a separate record — `/api/temp` and `/api/run/temp` must not be
  conflated.
- **There is no calibration history on the board.** Each write replaces both
  copies of the record, and its 12 reserved bytes are not room for one. The
  history is the `docs/eeprom-slot<N>-prior-<date-time>.capture.json` files,
  saved by `tools/writecal.py` before every write.
- **Two copies of the asset generator now exist**, this repository's vendored
  `tools/mkhtml.py` and the library's. `tools/vendorcheck.py` refuses a local
  edit to this copy; nothing can see the library moving on, so comparing
  against it stays a refresh-time step. The hazard and the refresh procedure
  are in [`tools/vendored.md`](../tools/vendored.md).
- Slot presence is inferred from the EEPROM or DAC answering, because a
  converter mid-conversion answers not acknowledged (NAK), so one absent ping
  is not proof of an absent part.
- **The slot check cannot see one case:** a calibrated board and a blank one
  on the same DIP setting, because the blank EEPROM's `0xFF` leaves the other
  record intact; the slot then reports one `unit_id` where two boards sit.
  Each slot's record is classified blank, real, corrupt or unread
  (`smuCalReadState()` in `shared/smuio.h`), and a corrupt one is refused by
  the slave at enable and by the host gate at plan time.
- **A current converter once stopped acknowledging and did not recover inside
  3000 ms** (`docs/bringup-2026-11-21.capture.txt`), unexplained at the time.
  The leading candidate is now known — a readout that starts and does not
  finish leaves the part with no conversion running, after which it NAKs
  forever and waiting cannot clear it — and `smuAdcRecover()` exists for it,
  but the original symptom has not been reproduced to confirm the match.
- Per-class run payloads are deliberately not split out: a thermal run and a
  diode run still share one `CtPlan` with fields that mean different things to
  each, and the web form carries the ambiguity rather than resolving it. The
  reasoning is in `docs/architecture-channels-and-steps.md` under stage 3.
