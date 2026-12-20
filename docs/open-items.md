# Open items

What is not done, and what is known to be rough. The top-level README carries
a one-line summary of the main ones; this is the full list. Paths are relative
to the repository root.

How each one gets closed, in what order, and what "done" means for it, is in
[`closeout-2026-12-18.md`](closeout-2026-12-18.md).

## Next flash

Flashed 2026-12-19: the waveform mode, a memory line in `?`, and each
converter's temperature code at 298 K at the end of the `c` line. Still to go:

- **The RA4M1's stack runs past its 1 KB block, 432 bytes now.** Measured
  2026-12-19: peak 1,608 bytes within 30 s of boot, with 19,988 bytes of the
  fill below it untouched and 44 bytes of heap allocated, at the far end. The
  block's size is `BSP_CFG_STACK_MAIN_BYTES` in the board core, which a
  sketch cannot change, and nothing stops the stack at its end, so the
  overshoot lands in unused heap. **Harmless while the heap stays empty; it
  corrupts what the heap holds if it ever grows up to it.** The `?` memory line
  watches both.
  The deep path is the identity report (`W?`), which the host asks for at
  every boot: `handleLine` 440 bytes, then the vendored `whoami_render` 200,
  `whoami_special` 296 and `line` 288 (`-fstack-usage`). The vendored 784
  cannot be edited here. **Done 2026-12-19:** `iowhoReport()` was inlined
  into `handleLine`, so its buffers sat in that frame for every command;
  they are static now and the function `noinline`. The frames add to about
  1,170 bytes, and the board measured **1,456**, 432 past the block; the
  difference is below the frames `-fstack-usage` lists, in the C library's
  `snprintf` under the vendored core. Getting under 1,024 needs the vendored
  core to use less stack, which is an upstream change.
- **A few failed DAC writes in slow waves.** 2026-12-19, after every point
  became computed: 1 failed write in 24,272 on a 1 Hz sine, 3 in 24,490 on a
  1 Hz exponential, none at 0.1 Hz or 1 kHz, and none in any wave before the
  change. A failed point is retried on the next pass, about 100 us later,
  and 20 in a row take the outputs safe, so the output is late by one write,
  not wrong. Cause unknown.
- **Use the temperature codes on the host.** `MON_TEMP_MK_PER_CODE` in
  `esp32/esp32_host/monitor.h` and `TEMP_MK_PER_CODE` in
  `esp32/esp32_host/web/app.js` are one borrowed value, `298000 / 2272596`,
  for all four converters. With each converter's own code, which now arrives
  on the `c` line, temperature is absolute, `298 K × code / tdie_code`, and a
  change in it is about 5 % larger than the borrowed slope reports
  (2272596 / 2157500 = 1.053 on slot 0's voltage converter). Nothing
  converts the RA4M1's own sensor codes yet; the same pass can, with its
  reference at 1.493 V from the cold start.

## To do

- **Measure the two tempco coefficients.** `tools/tempco.py` carries
  placeholders, and every absolute °C and °C/W figure rests on them at ≥10%
  systematic. Time constants are unaffected, which is why they are the numbers
  worth quoting today. Blocked: the method steps the ambient temperature, and
  there is no temperature chamber on this bench.
- **Read the coprocessor's own die temperature** — written 2026-12-18 and
  not yet run on hardware: `ra4m1/ra4m1_io/mcutemp.h`, recorded in
  `temp.csv`. The calibration temperature turned out to be in the manual
  (125 °C at AVCC0 = 3.3 V); one thermometer reading is still needed for the
  absolute offset, because this board's 5 V supply is canceled against a
  reference good only to ±5 %. The original entry follows. The better of the
  two microcontroller sensors, since the RA4M1 sits with the cards. Less urgent
  than it was: the four converter sensors now read, and they are better still
  because each is inside the part doing its own conversion. The Flexible Software
  Package supplies both the slope and the factory calibration value at
  runtime, so the only missing number is the temperature that calibration
  value is defined at. **One reading against an external thermometer pins it**,
  since the slope is already known. The work itself is reconfiguring the ADC
  scan on the chip that owns the outputs, which wants its own verification
  pass. [`docs/die-temperature-2026-11-23.md`](die-temperature-2026-11-23.md).
- **Give each converter an absolute temperature**, which is one bench action:
  a single code per converter at a known temperature fixes its R0, after which
  the datasheet's ratio form is exact and needs no reference value ever again.
  The four sensors read 3.7 °C apart today purely because they share one
  borrowed R0 from another unit. The same thermometer reading closes the RA4M1
  item above. Until then every temperature here is a **change**, never a
  temperature. [`docs/converter-die-temp-2026-11-24.md`](converter-die-temp-2026-11-24.md).
- **A timed step can end without a final temperature anchor.** The anchor on
  the last point keys off the point count, and a `CT_STEP_TIME` step ends on
  the clock instead, so such a run's last anchor is whatever the 30 s clock
  last produced. A guaranteed end anchor wants a state on the disable path,
  and nothing should be inserted into the path whose job is to stop current
  without its own verification pass.
- **Measure slot 1's pull impedance.** Slot 0's is done — 47.47 kΩ,
  [`docs/pull-impedance-2026-11-23.md`](pull-impedance-2026-11-23.md) —
  but the transistor wired for that measurement clamps slot 1's node, so the
  method has no lever on that card. A known resistor, or driving the
  collector negative to shift the base node, would settle it.
- **A mode that drives one card while another only watches**, which is what
  the plan called `ROLE_PROBE`. Every live-trace mode is symmetric — the
  supply pair drive both cards, the voltmeter neither, the ammeter both — so
  the asymmetric case has no route through the web interface at all, and
  `tools/pullfit.py` had to go at the coprocessor over USB to take a
  measurement the instrument should be able to take of itself.
- **Fire the ammeter's admission gate.** It has never been seen to refuse on
  hardware — the refusal path needs a source holding one card's terminal, so
  `tools/metercheck.py --stiff <slot>` is the way, and until it has been run
  that gate is code nobody has watched work.
- **Self-linearity ran on hardware** (run 101, 2026-12-19): about 2 ppm of
  span left after offset, gain and the shunt taps, in
  [`bench-2026-12-18.md`](bench-2026-12-18.md) section 5. Wiring is still not
  declared, but a run with an output in its limit is now `invalid` rather
  than `clean`. **Not yet checked: that a miswired run reads `invalid`**; the
  check was written after run 100 and has not seen one.
- **Per-device power accounting beyond two cards.** The anchor and drift logic
  still assumes one swept axis.
- `CLASS_GAIN` — op-amp open-loop gain and PSRR. Needs a buffering fixture, and
  buffering rather than gain is the binding constraint: these SMUs have no
  high-impedance sense input, so a disabled channel used as a voltmeter loads
  the node with ~50 kΩ to 2.76 V.
- **A second producer of step lists**, which is what would let the four
  unexercised engine-tier refusals be fired at all.

## Rough edges

- **The host's own die sensor quantizes at about 1 °C**, measured: 82 samples
  over 60 s returned exactly two values a degree apart. It is logged and
  published because a coarse attributed temperature beats none, but it cannot
  see what the converters see — during a 39 s sweep it reported one unchanged
  number while the converter dies rose 0.6–1.6 °C.
- **The idle temperature ring has gaps by design.** Its sampler stands down
  whenever the sequencer is running, because the link has one owner and a
  sweep's temperatures belong in that run's own `temp.csv`. So the trend on
  the page is the *bench between runs*, and a run's thermal history is a
  separate record — `/api/temp` and `/api/run/temp` must not be conflated.
- **Two copies of the asset generator now exist**, this repository's vendored
  `tools/mkhtml.py` and the library's. `tools/vendorcheck.py` refuses a local
  edit to this copy; nothing can see the library moving on, so comparing
  against it stays a refresh-time step. The hazard and the refresh procedure
  are in [`tools/vendored.md`](../tools/vendored.md).
- Slot presence is inferred from the EEPROM or DAC answering, because a
  converter mid-conversion answers not acknowledged (NAK), so one absent ping
  is not proof of an absent part.
- **The DIP switch check is written, not yet run on hardware** (2026-12-18).
  Each slot's record is classified blank, real, corrupt or unread
  (`smuCalReadState()` in `shared/smuio.h`), and its `unit_id` is reported on
  a `u` line, in `/api/smu` and in every run's `meta.json`. A corrupt record
  is how two calibrated boards on one DIP setting read, and the slave then
  refuses to enable that slot and the host gate refuses the plan. **One case
  it cannot see:** a calibrated board and a blank one on the same setting,
  because the blank EEPROM's `0xFF` leaves the other record intact; the slot
  then reports one `unit_id` where two boards sit.
- **Resistance is reported, not yet checked on hardware** (2026-12-18):
  `c<N>_r` and `c<N>_r_sd` at the end of `points.csv`, and `r`, `r_sd` per
  slot in `/api/smu`. R = V/I on one card, with a noise-only SD from the
  measured floor, refused below 0.5 µA (`esp32/esp32_host/ctres.h`). The
  known-resistor reading in the bench session is what tests its accuracy.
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
