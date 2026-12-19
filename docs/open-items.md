# Open items

What is not done, and what is known to be rough. The top-level README carries
a one-line summary of the main ones; this is the full list. Paths are relative
to the repository root.

How each one gets closed, in what order, and what "done" means for it, is in
[`closeout-2026-12-18.md`](closeout-2026-12-18.md).

## To do

- **Measure the two tempco coefficients.** `tools/tempco.py` carries
  placeholders, and every absolute °C and °C/W figure rests on them at ≥10%
  systematic. Time constants are unaffected, which is why they are the numbers
  worth quoting today. Blocked: the method steps the ambient temperature, and
  there is no temperature chamber on this bench.
- **Read the coprocessor's own die temperature** — the better of the two
  microcontroller sensors, since the RA4M1 sits with the cards. Less urgent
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
- **Run the self-linearity class on hardware.** It needs the two outputs tied
  to each other and a DUT is wired, and there is no fixture declaration that
  enforces the tie — so the class is dry-run only and nothing refuses it if the
  wiring is wrong.
- **Per-device power accounting beyond two cards.** The anchor and drift logic
  still assumes one swept axis.
- `CLASS_GAIN` — op-amp open-loop gain and PSRR. Needs a buffering fixture, and
  buffering rather than gain is the binding constraint: these SMUs have no
  high-impedance sense input, so a disabled channel used as a voltmeter loads
  the node with ~50 kΩ to 2.76 V.
- **A second producer of step lists**, which is what would let the four
  unexercised engine-tier refusals be fired at all.

## Rough edges

- **A per-watt rest with no fixed rest is accepted and never taken.** Every
  call to `seqEnterCool()` is behind `if (gPlan.cool_ms)`, so a plan with
  `cool_per_w_ms` set and `cool_ms` 0 runs with no rest at all, and nothing
  says so. Either the gate refuses that combination, or the engine rests on
  either term. `seqEstimateMs()` follows the engine as it is.
- **The host's own die sensor quantizes at about 1 °C**, measured: 82 samples
  over 60 s returned exactly two values a degree apart. It is logged and
  published because a coarse attributed temperature beats none, but it cannot
  see what the converters see — during a 39 s sweep it reported one unchanged
  number while the converter dies rose 0.6–1.6 °C.
- **The accepted plan arguments are a hand-maintained list**
  (`kCtPlanArgs` in `ctweb.h`) and must stay in step with
  `ctPlanFromArgs()` beside it. A name read there and missing from the list
  makes that field unreachable; a name listed and not read is accepted and
  does nothing. Both lists were derived independently and agreed when written,
  and `web/app.js`'s `planParams()` is the third copy of the same set.
- **The idle temperature ring has gaps by design.** Its sampler stands down
  whenever the sequencer is running, because the link has one owner and a
  sweep's temperatures belong in that run's own `temp.csv`. So the trend on
  the page is the *bench between runs*, and a run's thermal history is a
  separate record — `/api/temp` and `/api/run/temp` must not be conflated.
- **Two copies of the asset generator now exist**, this repository's vendored
  `tools/mkhtml.py` and the library's. They were byte-identical when taken and
  nothing checks that they still are; the hazard and the refresh procedure are
  in [`tools/vendored.md`](../tools/vendored.md).
- Slot presence is inferred from the EEPROM or DAC answering, because a
  converter mid-conversion answers not acknowledged (NAK), so one absent ping
  is not proof of an absent part.
- Nothing yet verifies that a board's DIP switch matches the slot the firmware
  believes it is addressing. Two boards set to the same slot would alias.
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
