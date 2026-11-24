# Three die temperatures: one built, one nearly, one still blocked

Drift, not noise, limits every multi-minute measurement here, and a drift
figure is only actionable when it can be attributed — "the transistor is
heating" and "my converter is heating" call for opposite responses. That is
what a temperature beside a run is for.

There are three candidate sensors on this bench. This records where each
stands, and specifically **what each blocked one is blocked on**, because
"unavailable" without a next step is how an item stays open for a year.

| Sensor | Where it is | State |
|---|---|---|
| ESP32-S3 die | the web host | **Built.** `/api/status` → `temp.host_die_c` |
| RA4M1 die | the coprocessor, beside the cards | Blocked on **one constant** |
| LTC2485 die | inside each converter | Blocked on a datasheet table |

## 1. The host's own die — built, and the weakest of the three

`temperatureRead()` on the ESP32-S3, published as `temp.host_die_c` and
`null` when the sensor cannot be read. Honest about what it is not: not the
converter's die, not the instrument's temperature, not ambient. This chip sits
away from the cards and is the one part here with a radio in it, so its
resting value says more about duty cycle than about the room.

**Quote it as a change, never as the temperature of anything.** The core
configures the sensor for 10–50 °C and the part is least accurate outside
that, which does not matter for the question asked of it: a reading offset by
some degrees that still tracks change faithfully answers "did anything get
warmer while that ran".

## 2. The coprocessor's die — one number away

This is the sensor worth having of the two microcontroller ones, because the
RA4M1 sits with the cards and owns the bus to them.

**The good news is that the hard parts are not missing.** The Flexible
Software Package the Arduino core already links supplies, at runtime, through
`R_ADC_InfoGet()`:

| `adc_info_t` field | What it gives |
|---|---|
| `slope_microvolts` | the sensor's slope in µV/°C, from the chip |
| `calibration_data` | the factory calibration value, `0xFFFFFFFF` if unsupported |

So no slope has to be copied out of a manual into a constant here — which is
the good outcome, since a transcribed slope is a second definition free to
drift from the vendor's.

**What is missing is the temperature at which `calibration_data` is defined.**
Without it the conversion has a known gradient and an unknown offset. The
consequence is precise rather than fatal:

- **Relative temperature is fully determined** — ΔT = Δcounts × (V_ref/4096) /
  slope — and relative temperature is exactly what drift attribution needs.
- **Absolute temperature is not**, and must be reported as PENDING rather than
  as a number with an unknown offset in it.

Two ways to close it, and the second needs no document at all:

1. The RA4M1 group hardware manual's TSN section. The obvious URL 404s;
   it needs a working link or a local copy.
2. **One reading against an external thermometer.** With the slope known from
   the chip, a single (counts, known °C) pair pins the offset completely. That
   is a five-minute bench action and it is already the plan — "we can measure
   external".

Not written yet, and the reason is not the constant: reading this sensor means
reconfiguring the ADC scan **on the chip that owns the outputs**, and that
wants its own change and its own verification pass rather than riding along
with a web-host edit.

## 3. The converters' own die — still blocked, but one theory is now dead

Unchanged in substance from [`phase0-2026-11-21.md`](phase0-2026-11-21.md) §6:
every config byte carrying the IM bit (0x08) stops the converter producing
conversions.

**What this pass did establish is a subtraction.** That section listed three
candidate explanations. Two were about the I2C transaction shape — that the
repeated start may not deliver the configuration byte the way the vendor's
library does, or that the part may need a stop between configuration and the
read. **Both are dead:** `smuAdcSetConfig()` in `shared/smuio.h` calls
`Wire.endTransmission()` with no argument, which is a STOP, and the read is a
separate `requestFrom()` with its own start. Our transaction is already shaped
exactly like the vendor's `i2c_read_block_data()`. So the remaining candidate
is the first one — that the mode needs a particular rejection or speed
combination — plus whatever the datasheet says that nobody here has read.

**And the vendor library is now ruled out as a source.** Its LTC2485 driver on
this bench is 108 lines and contains no temperature support whatever: it
defines `INTERNAL_TEMP 0x08`, never uses it, and provides no scaling. There is
nothing further to read locally.

So this one is blocked on the datasheet's data input word table —
specifically whether the upper bits are genuinely don't-care or carry enable
bits the vendor's header omits. Four fetch attempts of analog.com timed out on
2026-11-23; a local copy of the PDF would settle it in minutes.
