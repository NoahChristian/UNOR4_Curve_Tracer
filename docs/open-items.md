# Open items

What is not done, and what is known to be rough. The top-level README carries
a one-line summary of the main ones; this is the full list. Paths are relative
to the repository root.

[`closeout-2026-12-18.md`](closeout-2026-12-18.md) is the dated plan for
closing the 2026-12-18 list: how each item on it gets closed, in what order,
and what "done" means for it. Where the two differ, this file supersedes it.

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

## Closed 2026-12-20

- **The wave stood still for up to about 390 us between write bursts**,
  about 0.3 times a second: the 3 to 4 times longer flat step seen on the
  scope. Measured: the link pump answering the host's `A?` poll took up to
  202 us, the bookkeeping after each burst 118 us, the rest of the loop
  59 us. A hardware timer now paces the writes (`wavegen.h`); the longest
  time between ticks measured 115 to 125 us, and 2 ticks in three minutes
  found the previous write still running. That was on the earlier tick of
  at least 110 us; the gap has not been re-measured since the tick went to
  at least 130 us.
- **Notes from the RA4M1 reached the host cut to 14 or 15 characters.** The
  serial-port (universal asynchronous receiver-transmitter, UART) driver
  does not refuse a transfer while one is in flight; its busy check is
  compiled out with parameter checking. `linkTxPump()` now checks the
  driver's unsent count first (`linktx.h`). Every note in the runs since
  arrived whole.
- **Converter temperatures are absolute on the host.** Each converter's own
  R0 from its record converts, T = 298 K × code / R0 (`linkTempC()` in
  `esp32/esp32_host/link.cpp`); the one typical R0 that stood in for all four
  read them 14 to 17 °C low and their changes about 5 % small. `/api/status`
  gives `vc` and `ic` in °C per slot, `/api/temp` gives each slot's R0 pair
  as `r0`, and the page's table and trend are in °C, labeling any converter
  still on the typical. First reading, 2026-12-20, with the bench at 71 °F
  (21.7 °C) by the user's thermometer and the stack powered for hours:
  24.6 to 25.4 °C across the four converters, so 2.9 to 3.7 °C above room.
- **The RA4M1's die is in °C on the host** (`linkMcuTempC()`), from its
  reference as set at the cold start, 1.4930 V, and the manual's typical
  slope, −3.65 mV/°C. `/api/status` gives `mcu_c`; `/api/temp` gives
  `mcu_vref` and `mcu_slope` beside `mcu_cal125` so each row converts, and
  the page shows it beside the host die and in the trend. It reproduces the
  cold start's 20.56 °C from that sample's codes, and read 27.6 °C with the
  room at 21.7 °C.
- **The Inter-Integrated Circuit (I2C) bus runs in spec while a wave
  runs**: a bit rate low (BRL) of 28 after `Wire.setClock(400000)`, a
  serial clock (SCL) low of about 1.33 us. The tick went from
  at least 110 to at least 130 us to fit the longer write; an 8 Hz
  ±12.5 V triangle wrote on every one of 234,000 ticks with none skipped.
  The top frequency came down from 5,000 to 3,800 Hz, two points a cycle;
  5,000 had been accepted while the old tick gave it only 1.8, so it
  aliased.
- **A live-trace mode drives one card while the other only watches**:
  `mode=probe`, what the plan called `ROLE_PROBE`. The drive card forces V;
  the other stays disabled and reads. Before it, every live-trace mode was
  symmetric and `tools/pullfit.py` had to reach the coprocessor over
  Universal Serial Bus (USB) for this measurement. Seen on hardware: slot 0
  at 1.000969 V into 10 kΩ at 101.18 µA, slot 1 watching at 2.770 V, its
  off state, one sample every 383 ms. The watching card is not high
  impedance: it pulls toward 2.77 V through about 48 kΩ.
- **Run metadata records each card's R0 pair** as `tdie_v` and `tdie_i`, so
  a stored run's `temp.csv` converts by itself. Seen in run 102 (a 5-point
  diode-class sweep into 10 kΩ on slot 0): both pairs, equal to the records.

## Outside review, 2026-12-23

A review of commit 3158bc7 ran `sweep.cpp`, `link.cpp`, `runstore.cpp` and
`smuio.h` on a PC against a simulated RA4M1 and I2C bus. Each claim was
checked against the code before acting on it.

Fixed in the host firmware the same day:

- **A failed conversion was stored as data.** The record step checked only
  that a reading line arrived, never `vok`/`iok`. It now re-reads up to twice
  and then ends the run `partial`, naming the slot and channel.
- **Rows carried the next command.** The power servo moved `gVNow` before the
  row copied it, which also set the clamp flag on corrections over 50 mV. The
  row now uses a snapshot taken before the servo.
- **The run chart dropped rows** whose cards all had a resistance: the JSON
  reshaper counted fields and did not expect the resistance pairs. It now
  takes the card count from the header and reads empty fields as missing. The
  line buffer went from 192 to 768 characters, enough for eight cards.
- **Delete and rotation left directories behind**: `runstoreRemove()` did not
  delete `temp.csv`. The board held 15 runs against a limit of 12.
- **`POST /api/ota` with no file part rebooted the board without a token.**
  The completion handler now checks the token and reboots only after a
  finished image.

A second review the same day corrected the first, and its items were fixed
in source the same day. The host items are committed and not yet flashed;
the RA4M1 items are built and not yet flashed:

- **A current overrange now ends the run at once.** The first review called
  the fault mislabeled and the retry above was applied to it. The second
  pointed out that the converter reads to about ±54.9 mA and the highest
  limit is 40 mA, so an overrange means the limiter is not holding. Retrying
  it kept the output on for 960 ms in its simulation. Flag 0x0002 now
  panics; only other failed reads are retried.
- **`/api/ota` still rebooted with a token and no file, even mid-sweep.**
  `Update.isFinished()` compares a progress of 0 with a size of 0 when no
  update ran, so it reads true. The handler now uses its own flag, set only
  when `Update.end()` succeeds in the same request, and refuses with 409
  during a sweep.
- **ESP32 core pinned at 3.3.12 or later** by a `static_assert` in
  `esp32_host.ino`. In 3.3.11 and older, `WebServer::upload()` dereferences
  a null pointer on a POST that is not multipart, before any token check, on
  both `/api/ota` and `/api/slave-ota`. 3.3.12 is installed.
- **An RA4M1 reboot now ends the run.** A reboot during a rest still ended
  clean. The host now faults the run, and stops the live trace and the wave,
  when `linkTakeSlaveReboot()` fires. Health records the enable mask first.
- **`smuApply()` stops at the first refused load**, before the update, so a
  refused limit leaves the output exactly as it was.
- **The safe-off writes are retried and checked.** Each is tried three
  times. A present slot whose writes were not all acknowledged stays marked
  enabled, so the ping reports it armed, and a note names it. A refused
  disable tries the safe writes too. The DAC has no readback, so an
  acknowledgment is the most that can be checked.
- **A dead converter is tried once per call.** Each converter call retries a
  conversion apart, four times, about 720 ms when nothing answers; the
  temperature read made four such calls per converter, 3.24 s against the
  2 s watchdog. A converter that fails a whole series is marked dead and then
  gets one attempt per call until it answers again. Restoring normal mode
  after a temperature read still gets the full retry, because a converter
  left in temperature mode reads as a believable voltage. A converter that
  dies partway through a read can therefore still overrun once.
- **The ping state looks at every slot**, not just 0 and 1.
- A comment in `ctweb.h` said the resistance columns came with record 5;
  they arrived within record version 4.

All of the above were flashed the same day. Checked on the board: a POST to
`/api/ota` with the token and no file gives 400 and the board does not
reboot, and a temperature read returns all four converters valid. Not
exercised, because each needs a fault that cannot be made safely from the
bench: a dead converter, a refused off write, and a reboot mid-run.

Fixed in source afterward, and flashed later the same day with the third
review's host image:

- **`runstoreClose()` read 2 KB of a `meta.json` the writer allows to reach
  3,584 bytes**, so a run on more than about four cards would have been
  closed as a prefix of itself. It now reads up to 4 KB, refuses a file that
  does not fit rather than truncating it, and writes the patched record in
  three pieces from that one buffer, which drops three more static buffers.
- **The flash gate's row size is per card now**: 32 bytes plus 64 per card,
  against a measured 126-character row at two cards. It was a flat 128, so
  it underestimated runs on more cards.

Still open:

- The pre-commit hook is not tracked. Continuous integration came later
  the same day (`.github/workflows/ci.yml`, under the third review below);
  the review's PC harness could still be the first automated regression
  test.

## Measurement review, 2026-12-23

A read-only review aimed at the readings rather than at safety. What the
instrument is for is precision and repeatability, which this review did not
dispute: the noise floor is about 50 nA and 21 µV root mean square (RMS),
and calibration turns repeatable readings into accurate ones. Each claim was
checked against the code before acting on it.

Fixed the same day:

- **The DVM trace and `/api/smu` published failed conversions as
  numbers.** Both checked only that a reading line arrived. A conversion
  that timed out decodes as code 0, about +3.29 V. Each channel is now
  gated on its own `vok`/`iok`; a failed one is null, and `/api/smu` also
  serves `vok`, `iok` and `flags`.
- **Negative readings decoded one code high.** The converter's frame is two's
  complement, and its 24-bit code is the frame with the sub-LSB bits
  dropped, which rounds down. The decode divided rounding toward zero, which
  matches for positive readings and gives one code more for negative ones.
  It now rounds down, so it returns the converter's own code for both signs.
  Negative readings come out one code lower than before, 2.16 µV or 6.5 nA,
  against a noise floor about eight codes wide.
- **A refused setpoint went undetected.** The setpoint echo was parsed and
  never consulted. The record step now ends a run `partial` when a bound
  card's setpoint was not acknowledged.
- **"Calibrated" did not say which fields were typical.** The record's
  provenance word now travels on the `u` line to the host. `/api/smu` serves
  it as `prov`, each run's calibration snapshot stores it, and the slots
  table shows how many fields were measured, with the typical ones on hover.
- The bench note's figure for the folded current gain error at 1 kΩ was
  10 times too small: about 0.5 µA at 5 mA, not 50 nA. It is a stable scale
  term, and a fitted `i_meas_lsb` removes it.

Calibration work this points to, for a bench session:

- **Fit `i_meas_lsb`**, rather than folding the current gain error into
  `i_meas_rout`, which is exact only at the 10 kΩ load it was fitted on.
- **Read one known voltage from an external source.** Both converters share
  one reference, so resistor checks cannot separate source gain from measure
  gain. The review also found the two cards' voltmeters differing by
  234 ppm in gain and 1.6 mV in offset in the self-linearity run.
- **A short on slot 0** to measure its voltage converter's offset.

## Third outside review, 2026-12-23

Each claim was checked against the code first; all held. Fixed in source
the same day, built, not yet flashed:

- **A lease that expired mid-sweep ended clean**, with rows recorded at the
  disabled-output voltage. The lease path sent no `x`, so the host still
  believed the outputs were on, and the next setpoint cleared the lease
  state on the RA4M1 without enabling anything. The lease path now sends
  `x`, and the host keeps the ping's state field.
- **A refused enable ended clean**, every row taken with the outputs off.
  The setpoint check could not see it, because a setpoint is acknowledged
  whether or not the output is on. The record step now also requires every
  bound card in the enable mask, which only the RA4M1's echoes set, and
  names the lease when that is why.
- **A refused shutdown was never retried.** Unacknowledged slots now go into
  a pending mask that the RA4M1 retries every 50 ms. Each recovery is
  reported with `e <slot> 0`.
- **The host was not told about a failed shutdown.** Every safe path now
  sends `x <mask>`, the mask being slots whose safe writes were not
  acknowledged, and the warning goes out last so a later note cannot
  replace it. The host keeps those slots in its enable mask.
  `/api/smu/safe` waits up to 1500 ms for that reply. It answers 200 only
  if every output acknowledged, otherwise 503 with `replied` and `unacked`,
  and the page names the slots that may still be live.
- **The live trace did not stop on a current overrange**: 16 s of drive in
  simulation, with the current shown as a gap. It now stops at once, as a
  sweep does, in every mode that drives.
- **`ra4m1_probe` had its own copy of the old decode**; it now matches the
  firmware.

All of the above were flashed the same day. Checked on the board: the link
came back with both cards and their provenance, and `/api/smu/safe` answers
`200 {"safe":true,"replied":true,"unacked":0}`. Not exercised, since each
needs a fault that cannot be made safely from the bench: a refused enable, a
lease expiring mid-run, and a refused shutdown.

**Continuous integration (CI) now runs on GitHub**, in
`.github/workflows/ci.yml`, on every push to `main` and every pull request:

- the repository's own checks in whole-tree mode (`acrocheck` and its
  self-test, `planargcheck`, `vendorcheck`, the probe parser tests, and
  `mkhtml --check` on the generated web assets);
- every sketch built: the host against ESP32 core 3.3.12, and the RA4M1
  firmware and the five bench sketches against the Renesas core 1.6.0. The
  two outside libraries are pinned: `Arduino_HTTP_HTML` at `v0.11.0` and
  `ESP_UNO_R4` at the commit that is version 0.3.0. The host is built with
  the all-zero `api_token.h.example`, so the image CI builds refuses every
  gated route and none is flashed.

It does not run the secrets and spelling gates, which live on the
workstation rather than in the repository, and the pre-commit hook itself
is still untracked.

## Fourth outside review, 2026-12-23

Fixed in source the same day, and both the ESP32 host and the RA4M1 flashed
and confirmed on 2026-12-23: the link came back with both cards and their
provenance, `/api/smu/safe` answered 200, and the RA4M1's memory line read a
stack peak of 1544 B, 19476 B of paint left and 20252 of 20296 B of heap
free, with no warning. The fixes:

- **`/api/smu/safe` waits 1500 ms**, not 500. The RA4M1 handles commands in
  order, and a temperature read ahead of the `X` holds it about 0.75 s, so
  the shorter wait could report NOT CONFIRMED SAFE for a safe that worked.
- **The live trace's `driving` follows the RA4M1**, not the mode's intent,
  and the trace stops with a reason when its driven output goes off, such
  as on a lease expiry. Only replies to reads sent after the latest enable
  are judged, so a read in flight during a re-enable cannot stop it.
- **A wave is refused while a shutdown retry is pending.**
- **Details.md documented a `drift_exceeded` verdict** the firmware does not
  have; the row is gone.
- **The RA4M1 warns if its stack overrun stops being harmless.** Once a
  second it checks that the heap's top is at least 128 bytes below the
  deepest point the stack has reached, and that paint remains between them.
  If either fails it sends a RAM note every 60 s, and the `?` memory line
  says `WARNING`.

Then closed the same day:

- **Behavior tests.** `tests/host` compiles the real `sweep.cpp`, `link.cpp`
  and `runstore.cpp` on a PC against stand-ins for the Arduino core, drives
  them with a fake RA4M1, and runs in CI. Its 20 tests replay the reviews'
  findings. Three of them failed on first run against the flashed code, and
  each passes now:
  - **A stale setpoint echo acknowledged a refused setpoint.** With a rest
    shorter than the echo's round trip, the 0 V rest's echo arrived after
    the next point's `S`, and the run ended clean with an output at 0 V. The
    code review found it in the source the same day; the harness reproduced
    it. The host now counts setpoints outstanding per card, and an `x`
    resets the count.
  - **A lease expiry ended partial without naming the lease**, because the
    lease state rode on the next ping, up to 2 s later. The RA4M1 now pings
    between the lease note and the `x`.
  - **A reboot ended partial as "output not enabled"**, once the boot `x 0`
    below was added. The RA4M1 now pings before that `x`, and the sequencer
    faults a run on a pending reboot before it judges its outputs.

## Code review, 2026-12-23 (adversarial, after the fourth review)

Fixed in source and flashed to both chips the same day; link up, both
cards with provenance, `/api/smu/safe` 200, and the new `en_mask` and
`safe_unacked` fields read 0:

- **Stale setpoint echo** (above).
- **A setpoint could re-enable a slot whose shutdown was being retried.**
  The RA4M1 now refuses `S` for a slot in the retry set.
- **The run's final safe was not checked.** It is waited for (1500 ms), and
  an unacknowledged or unanswered safe heads the run's reason with
  `OUTPUTS NOT CONFIRMED SAFE`. `/api/status` and `/api/sweep` carry
  `en_mask` and `safe_unacked`, and the RA4M1 repeats its unacknowledged
  warning every 60 s.
- **The live trace watched only its drive card.** It now requires every
  card the mode holds live, so a refused return enable stops it.
- **`/api/smu/safe` could take an earlier `x` for its own.** The receive
  buffer is drained before the `X`; one still on the wire cannot be ruled
  out without a token, which the protocol does not carry.
- **After a reboot, one point could pass with the outputs off.** The RA4M1
  sends a ping and `x 0` at boot, before it answers anything queued.

## Fifth outside review, 2026-12-23

Fixed in source the same day, with tests:

- **A run could lose rows and end clean**: 4 rows saved, 9 points reported,
  verdict clean. `runstoreRow()` dropped the write's byte count, and the
  sequencer dropped `runstoreRow()`'s result. Every row write now checks
  every byte, and a row the flash did not take ends the run partial with
  "row N not stored". The temperature anchor rows check theirs too; a
  failed one is said in the reason, and the run goes on, as a timed-out
  anchor already does.
- **A failed close was not reported, and destroyed the record.** Both
  callers ignored `runstoreClose()`'s result, so a status could say clean
  over a `meta.json` the close never finished. The harness's new
  write-failure switch then showed worse: opening `meta.json` to write
  truncated it, so a failed close left it empty - plan, calibration and run
  id gone. The close now writes `meta.json.tmp` and renames it over the
  record only when every byte is down, so a failure leaves `verdict: null`
  and everything else intact. The reported verdict stops claiming clean, and
  the reason leads with `RUN RECORD NOT CLOSED`. Run deletion removes a
  leftover `.tmp`, so a power cut between the write and the rename cannot
  pin a run's directory.
- **An enable during a shutdown retry could bring back the old voltage.**
  `S` was refused for a slot in the retry set, but `E 1` was not: a card
  that had been driving 12 V at 40 mA, whose disable was refused, came back
  at 12 V and 40 mA once the bus recovered, and the successful apply
  canceled the retry. `E 1` is now refused there too; `E 0` is still
  allowed, as one more attempt at the shutdown. The live trace and the
  waveform's return card never check setpoint echoes, so for them this
  refusal is the only guard.

Flashed to both chips the same day. The byte-count checks above turned out
not to work on the board, which the next review found:

## Sixth outside review, 2026-12-23

- **`write()` cannot see a full flash on this core, so the checks above
  could not fire.** In ESP32 core 3.3.12 a `File` is a `FILE*` with a
  4,096-byte buffer (`libraries/FS/src/vfs_api.cpp`): `write()` copies into
  RAM and reports every byte, `flush()` returns nothing, and `close()`
  discards `fclose()`'s result. Confirmed by reading that source. So rows
  could still be lost under a clean verdict, and worse, a close whose
  temporary file looked complete could rename an empty or partial
  `meta.json` over a good one.
  - Every write in run storage now goes through `writeAll()`: note the
    size, write, flush, and require the size - which `size()` re-reads from
    the filesystem once the file is written - to have grown by exactly the
    bytes written. That covers rows, temperature rows, the close (each
    piece, then the whole file against the three pieces added) and, for the
    first time, `runstoreOpen()`'s header, step list and first `meta.json`;
    a run that cannot write its record does not start.
  - The harness's write-failure switch now behaves as the board does: the
    write reports every byte and stores none. Returning 0, as it did, tested
    a failure the core cannot produce, which is why the earlier tests passed
    over this. With the size check planted out of `writeAll()`, three tests
    fail (rows, the record at start, the temperature row); the close test
    still passes, because its whole-file size check catches it alone.
- **Not yet seen on the board.** The check this needs is a filesystem
  filled partway through a run, and the firmware has no route that fills
  it. The flash-space gate before each run makes the case unlikely in use.

Flashed and confirmed the same day.

## Home page review, 2026-12-23

Four findings against the new Home page, three of them shared with Complex
Curve. Fixed in source the same day:

- **The chart missed a run's last points.** Points were fetched only while
  `running` was true, so anything recorded after the last running poll never
  appeared: 60 of 68 points in the reviewer's sped-up test, the last curve
  cut short. The stored run and its CSV were whole. Both pages now fetch once
  more on the poll that sees the run end.
- **The primary buttons were unreadable in light mode**: inherited dark text
  on dark blue, 1.3:1. `button.primary` now sets its own light text, 10.4:1
  in both modes.
- **A start refused by a running waveform read "run undefined".** That 409
  carries `err` and no `run_id`; both pages now show `err` when there is no
  run to name.
- **More than 8 base voltages were dropped in silence**: 10 entered, 8
  curves run. The server's list parser stopped at 8 and said nothing, the
  same silent-truncation shape the unknown-argument rule exists to refuse. It
  now counts every value, and every plan route refuses a list over 8 as a
  `curve_count` gate refusal; the Home page also refuses it before sending.

## Closed 2026-12-24

- **The RA4M1's stack ran past its 1 KB block, by about 520 bytes** (a
  1,544-byte peak on 2026-12-23), into the heap's region. The block is
  `BSP_CFG_STACK_MAIN_BYTES` in the board core, compiled into its prebuilt
  library, so a sketch cannot resize it. The sketch now runs on a 4 KB stack
  of its own in `.bss`: `setup()` moves the stack pointer there and never
  returns (`memStackRun()` in `ra4m1/ra4m1_io/iomem.h`). The chip's stack
  pointer monitor is set to its bounds and resets the chip if the stack ever
  leaves them, so an overflow reads `stack_error` as the reset cause instead
  of corrupting memory. The heap can no longer meet the stack: it ends at the
  old block, and the new stack is below it.
- **The core already ran that monitor, and nothing heard it.** Its
  `SystemInit()` sets the monitor over the 1 KB block in non-maskable
  interrupt (NMI) mode, and its `NMI_Handler` clears the flag and returns
  when no callback is registered, as here. So every overrun past 1 KB was
  detected and dropped. Read from this image's disassembly; it is also why
  the monitor has to be turned off before the stack pointer moves.
- **Confirmed on the board the same day**, after an over-the-air flash: the
  `?` memory line read `stack peak 1520 B of 4096 B, guarded`, and the
  RA4M1's identity report gave its reset cause as `pin or unknown`, the
  flash's own reset.
- **A fast wave is a staircase, and that stays.** No analog filter is
  planned, so it is no longer listed as a rough edge. Details.md, "As a
  waveform generator", says where full DAC resolution ends.

## Setup review, 2026-12-24

Findings from a review of what a new user meets, fixed the same day:

- **`writecal.py` held this bench's two boards' constants**, keyed by slot,
  so anyone following the calibration steps with `--commit` wrote them onto
  their own boards, marked as measured, in place of any factory calibration.
  The constants are now in a file per board, `cal/<unit_id>.json`, which is
  gitignored; `cal/example.json` is tracked with every field null, and
  `writecal.py` refuses to run without `--board`. It also refuses to write
  over another unit's record, or anything that is not a record of this
  firmware's, without `--replace`. This bench's files reproduce the records
  on both boards byte for byte, apart from the date and checksum.
- **First WiFi setup was not documented.** Details.md now has "Putting it on
  your network": the setup AP's name and passphrase, the address of the
  form, and where the token goes. `mkapitoken.py --print-only` now prints the
  AP's name and passphrase as well as the token.
- **Prerequisites were incomplete.** ESP_UNO_R4 was missing, and
  Arduino_HTTP_HTML had no link or version; both are now listed with the
  versions CI builds against, and the core versions with them.
- **The seed step was missing.** `mkapitoken.py --new-seed` makes
  `tools/.apiseed` and refuses to replace one, and `flashhost.py` stops
  before touching the board when there is no seed.
- **`flashhost.py` found esptool only on Windows**, and `--dry-run` failed
  without a board in download mode. It now asks arduino-cli for its data
  directory, falls back to each platform's default and then the path, and a
  dry run needs no board.
- **`runclass.py` mentioned a `fetchrun.py`** that does not exist; it now
  names the route that fetches a run.
- **There are no tags or prebuilt images.** A host image carries its board's
  token digest, so an image built for one board refuses every gated route on
  another; Details.md now says to build from source. A shared image would
  need the token set at first boot instead, which is not planned.

## Next firmware work

- **The RA4M1's die reference is this board's alone.** `LINK_MCU_VREF`,
  1.4930 V in `esp32/esp32_host/link.h`, came from one cold start, and the
  part allows 1.36 to 1.50 V, about ±14 °C. Another UNO R4 reads wrong by up
  to that until it has its own cold start; nothing stores the value on the
  board it belongs to.
- **Failed digital-to-analog converter (DAC) writes in a wave.** A failed
  point is retried at the next tick, about 130 us later, and 20 in a row
  take the outputs safe, so the output holds the old level one tick longer.
  Cause still unknown. What
  2026-12-20 established, at 1 kHz ±5 V on slot 0 unless said (all but the
  last two points with the loop-paced writer the timer replaced):
  - **Rate swings from run to run**: 0 to 53 in about 600,000 writes under
    the same conditions, and 351 in 50.9 million over one 90-minute run.
  - **Each failure is a full-length transfer**, about 99 us at BRL 16, that
    `endTransmission()` reports as aborted (code 2). The address is
    accepted; the refusal comes at or near the last byte.
  - **They lock onto one point of the wave.** Within a run nearly every
    failure is the same step, for example 28566 → 24355, drifting by one
    code as the run goes on. Mid-burst, about 16 us after the previous
    write, with nothing queued for the host.
  - **Not the gap between writes.** Holding off 0 to 6 us changed nothing;
    the loop already leaves at least 11 us.
  - **Not the size of the analog step.** Square waves stepping on every
    write, ±5 V and ±0.05 V, had 0 in about 725,000 and 740,000 writes.
  - **Not, by this measurement, the low time of the serial clock (SCL).**
    On the Inter-Integrated Circuit (I2C) bus, `Wire.setClock(400000)`
    programs a bit rate low (BRL) of 16 at a 24 MHz peripheral clock B
    (PCLKB) with the noise filter on (the RA4M1's I2C function enable
    register (ICFER) reads 77): an SCL low of about 0.85 us where fast mode
    asks for 1.3 us, so the bus ran out of spec at roughly 485 to 535 kHz.
    Sweeping BRL 16 to 31 gave 0, 14, 0, 0, 0 failures in about 1.3 to 1.6
    million writes each: no trend, and none at the core's own value.
  - **In spec did not change them either.** A wave now runs at BRL 28
    (about 1.33 us low): 11 in 361,000 writes on the 1 kHz sine. A failed
    transfer now takes about 133 us, against a tick of at least 130 us.
  - **The LTC2655 cannot be read back**, so whether a refused write landed
    is not known.
  - **The timer did not change them.** Timer-paced, one minute each: 17 in
    485,000 writes on the 1 kHz sine, 6 in 355,000 on a 1 Hz ±1 V sine, 0 in
    489,000 on a 4 kHz ±5 V square.
  - **One-code steps fail too.** On the 1 Hz sine the failing writes were
    29024 → 29025 and 29185 → 29186, and 29025 failed at least three times
    in that minute. So the size of the step does not matter at all; whether
    particular codes do is not yet shown.
  - **For a scope or logic analyzer**: D7 pulses for 2 us after each failed
    write (and 10 us at a tick that found a write still running), so a
    capture triggered on it shows SCL and the serial data (SDA) of the failing
    transfer just before the edge. Needs more capture depth than the bench
    scope has.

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
- **Put both boards on one dual in-line package (DIP) switch setting and
  boot**, to see the collision refused: `rec` 2, outputs not enabled (check
  6 of the closeout note). The slot check reports `unit_id` 1000 and 1001 on
  slots 0 and 1 today (check 1). The swap test, check 5, is dropped: the
  slot check is for collisions, not for following a board that moved.
- **Per-device power accounting beyond two cards.** The anchor and drift logic
  still assumes one swept axis.
- `CLASS_GAIN` — op-amp open-loop gain and power-supply rejection ratio
  (PSRR). Needs a buffering fixture, and buffering rather than gain is the
  binding constraint: these source-measure units (SMUs) have no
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
- Slot presence is inferred from the electrically erasable programmable
  read-only memory (EEPROM) or DAC answering, because a converter
  mid-conversion answers not acknowledged (NAK), so one absent ping is not
  proof of an absent part.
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
