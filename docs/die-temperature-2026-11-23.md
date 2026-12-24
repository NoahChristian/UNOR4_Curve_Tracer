# Three die temperatures: one built, one nearly, one still blocked

Drift, not noise, limits every multi-minute measurement here, and a drift
figure is only actionable when it can be attributed — "the transistor is
heating" and "my converter is heating" call for opposite responses. That is
what a temperature beside a run is for.

**These are for data collects: a temperature logged beside the readings, to be
read as a trend against power dissipation.** Not thermometry, and not a
specified quantity any result is quoted to. Reading them that way is what
makes a coarse sensor worth having and an uncalibrated one worth logging.

There are three kinds of candidate sensor on this bench, six in all. This
records where each stands, and specifically **what each blocked one is blocked
on**, because "unavailable" without a next step is how an item stays open for
a year.

| Sensor | How many | Where it is | State |
|---|---|---|---|
| ESP32-S3 die | 1 | the web host | **Built.** `/api/status` → `temp.host_die_c` |
| RA4M1 die | 1 | the coprocessor, beside the cards | Blocked on **one constant** |
| LTC2485 die | **4** | inside each converter | Blocked on a datasheet table |

**Six sensors, and the one that is built is the least useful of the six.** Worth
saying in that order, because the shipped field is the one a reader will find
first. Each board carries two separate LTC2485s — one for voltage, one for
current — so two boards are four converter sensors, each inside the part doing
the conversion it would be attributed to. That is the measurement drift
attribution actually wants, and it is the one still blocked.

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

### It had to be proved alive, and the proof found the resolution

Measured on hardware 2026-11-23, after the image was pushed:

| Quantity | Measured |
|---|---|
| Reading at rest, WiFi serving | **39.30 °C** |
| Samples, 60 s of continuous polling | **82** |
| Distinct values returned | **2** — 39.3 and 40.3 |
| Span | **1.00 °C**, with nothing in between |

**The first eight reads were byte-identical at 39.30**, which is the signature
of a dead sensor reporting a plausible steady number. A temperature that never
changes is not evidence of a stable temperature. Only loading the chip by
polling hard for 60 s and watching the value move showed it reads anything at
all — and that test is the only reason the resolution below is known.

**So the quantization is about 1 °C, and for what these sensors are for that
is adequate.** They exist to log die temperature alongside a data collect and
show it trending with power dissipation — not to report a temperature. A
monotone rise crosses a 1 °C grid repeatedly over a run, and the crossings
carry trend information finer than the step; what the step cannot do is make
a single reading mean anything to a fraction of a degree, which is not what is
being asked of it.

**Characterizing the step itself is somebody else's bench.** Whether the
quantization is uniform across the range, and how it behaves at the ends, is
assessable on a platform set up to sweep a part's temperature. It is not a
blocker here and is deliberately not carried as a PENDING, because nothing in
this instrument waits on the answer.

## 2. The coprocessor's die — one number away

> **2026-12-18: the number is in the manual, and the reader is written.** The
> RA4M1 hardware manual (`r01uh0887ej0110-ra4m1.pdf`, linked from
> `datasheets/README.md`, section 37.3.1) defines `CAL125` as a 12-bit
> conversion taken at
> **Tj = 125 °C with AVCC0 = 3.3 V**, and table 48.54 gives the slope as
> −3.65 mV/°C typical with ±1.5 °C relative accuracy. So the missing
> constant was documented, not unknowable.
>
> It does not remove the bench reading. This board runs AVCC0 at 5 V, so the
> sensor is read against the internal reference to cancel the supply, and
> that reference is specified only to 1.36–1.50 V: about ±14 °C absolute.
> One thermometer reading still pins the offset; the trend needs none.
>
> `ra4m1/ra4m1_io/mcutemp.h` reads the sensor and the reference as codes
> inside every `Tm` group, as an `rm` line, and runs record them in
> `temp.csv` as `mcu_tcode`, `mcu_refcode`, `mcu_cal125` and `mcu_ok`. It
> compiles on both sides. It has not run on hardware; it ships with the
> firmware batch in [`closeout-2026-12-18.md`](closeout-2026-12-18.md). The
> text below is the state before this, kept as written.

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

## 3. The converters' own die — CLOSED 2026-11-24, it was our bug

> **All four sensors read, on both boards, with repeatability of order
> 5–30 mK.** The prediction this note ended on — codes near 1.8e6–3.0e6 within
> one conversion on all four converters — was tested and held:
> [`converter-die-temp-2026-11-24.md`](converter-die-temp-2026-11-24.md),
> raw capture beside it.
>
> The cause was `ra4m1_probe.ino` testing frame bit 31 as end-of-conversion
> when bit 31 is SIG, the sign of the input. §3.6 has the diagnosis. The
> sections before it are the reasoning that led there, in the order it
> happened, and two of them argue for a 256-byte search that turned out to be
> unnecessary. They are left because the wrong turns are the useful part of
> the record, not because they still stand.

**Four sensors, and the ones that count.** Each board carries two separate
LTC2485s, one for voltage and one for current, and each has an internal
temperature input selected by the IM bit. A temperature taken *inside the part
doing the conversion* is what separates instrument drift from DUT drift; no
reading from another chip on another board substitutes for it, which is the
whole limitation of §1.

The code already names the mode and refuses to use it. `shared/smuio.h`
defines `SMU_ADC_CFG_TEMP 0x0C` under a **DO NOT SET IM** comment carrying the
2026-11-21 measurement, so the next person to reach for it meets the evidence
rather than rediscovering the stall.

**And the calibration record already has the slot.**
`shared/smucalrec.h` carries `cal_temp_c100` at offset `SMU_CR_CAL_TEMP` with
a provenance bit, `SMU_PROV_CAL_TEMP`, that says whether the stored value is
a reading or a placeholder — "meaningless unless the bit is set", as the
struct comment puts it. So the field a calibration's temperature belongs in
exists and is honest about being empty. What is missing is a sensor to fill
it, not a place to put it.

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

### 2026-11-24 — the datasheet's sensor section, and what it leaves

The **Temperature Sensor (IM)** section arrived from the datasheet. What it
states, and nothing in it is ambiguous:

- **IM = 1 selects the sensor.** That is the whole selection; the section names
  no companion enable or arming bit.
- **Speed is forced normal in this mode "independent of the control bit
  (SPD)".**
- The reading is **proportional to absolute temperature** — which is exactly
  the criterion `configProbe()` already validates on, so that check was
  written against the right physics.

**That kills the speed half of the last surviving candidate.** §6 of phase 0
offered "the mode may require a particular rejection or speed combination".
SPD cannot be it: the part ignores SPD here by specification. The section also
says nothing about FA or FB being required to select the mode, which weakens
the rejection half without formally closing it.

**And it is not a timeout.** The probe retried at 2500 ms, roughly 15× the
longest specified conversion, so a slow conversion in this mode does not
explain a stall. That was already true; it is worth stating beside the
specification rather than leaving it inferable.

**What the section does NOT give is the bit position of IM in the data input
word** — the one thing still wanted. So the leading hypothesis is now
different from any in §6:

> **Bit 3 may simply not be IM.** The vendor header defines
> `INTERNAL_TEMP 0x08` **and never uses it**, so that constant has never been
> exercised by its own author. And this vendor's library has already been
> caught misstating bit values on this bench: `shared/smuio.h` carries the
> note that **LTC2655.h has 0x20 and 0x30 swapped in its comments**, a theory
> once built on that mistake here. An unused constant in a header is not
> evidence about hardware.

### It is testable without the table, which is the useful part

The magnitude criterion is unambiguous — a temperature code lands near
1.8e6–3.0e6 against a normal reading near −244800, four orders of magnitude
and the sign apart. So the bit position does not have to be read; it can be
searched. `configProbe()` in `ra4m1/ra4m1_probe/ra4m1_probe.ino` already does
exactly this for six hand-picked bytes.

Sweeping the whole 256-byte space costs little **if the timeout is made small
rather than large**, which inverts the probe's current setting: a responding
byte returns in ~140 ms, and a byte that stalls is uninteresting, so there is
no reason to wait 2500 ms for it. At a 400 ms timeout the whole space is two
reads × 256 bytes ≈ 3.5 minutes per converter.

**The one thing the sweep cannot rule out** is an input word longer than one
byte. If the LTC2485 expects more than the single configuration byte written
here, no single-byte candidate selects the mode and the search comes back
empty — which is itself a result worth having, and the table is then the only
way forward.

Running it needs the RA4M1 reflashed with `ra4m1_probe`, which **writes no DAC
register** and so cannot move an output — the same sketch and the same safety
property as the 2026-11-21 probe session.

### 2026-11-24 — Table 1 arrived, and it disfavors the hypothesis above

The mode table. Reconstructed from the extraction, whose columns interleave:

| IM | FA | FB | SPD | Mode |
|---|---|---|---|---|
| 0 | 0 | 0 | 0 | External, 50 and 60 Hz rejection, auto-calibration |
| 0 | 0 | 1 | 0 | External, 50 Hz rejection, auto-calibration |
| 0 | 1 | 0 | 0 | External, 60 Hz rejection, auto-calibration |
| 0 | 0 | 0 | 1 | External, 50 and 60 Hz, 2x speed |
| 0 | 0 | 1 | 1 | External, 50 Hz, 2x speed |
| 0 | 1 | 0 | 1 | External, 60 Hz, 2x speed |
| **1** | **0** | **0** | X | **Temperature, 50 and 60 Hz rejection, auto-calibration** |
| **1** | **0** | **1** | X | **Temperature, 50 Hz rejection, auto-calibration** |
| **1** | **1** | **0** | X | **Temperature, 60 Hz rejection, auto-calibration** |
| — | 1 | 1 | X | Reserved, do not use |

It confirms three things already written in `shared/smuio.h`: the four control
bits are IM, FA, FB, SPD in that order; FA and FB together are reserved; and
SPD is don't-care once IM is set. **There are exactly three temperature
combinations**, and `0x0C` under our assumed packing is the third of them.

**What it does not give is where those four bits sit inside the input word** —
it names them and never positions them. So it does not by itself say our byte
is right.

#### But a timing measurement already in this repository does

`SMU_ADC_CFG 0x04` assumes FA at bit 2. The part powers up in simultaneous
50/60 Hz rejection, specified at 157.2/160.3/163.5 ms, and phase 0 measured
**131–132 ms** under `0x04` — the 60 Hz-only figure, not the default's. So
that byte changed the mode, and **FA really is bit 2.** With the table's bit
order that puts IM at bit 3, exactly where the library says.

**Which weakens what this note argued a moment ago.** "Bit 3 may simply not be
IM" is now the less likely reading: the byte appears to be correct, and the
converter stalls on a documented valid mode anyway. The stall's cause is
probably not a mapping error.

The loophole that remains, and the reason the search is still worth running:
**bits 4, 5 and 6 have never been tried.** The six candidates of 2026-11-21
were `0x04 0x08 0x0C 0x80 0x88 0x8C` — nothing with `0x10`, `0x20` or `0x40`.
If the control nibble is offset by one, or an enable bit lives up there, no
test so far would have found it. `0x14` and `0x24` are the first two bytes to
try after the full sweep starts.

### 2026-11-24 — and the conversion math, which is now completely specified

The applications section arrived too. **Everything downstream of selecting the
mode is now settled**, so the single remaining blocker is the bit map above.

| Quantity | Value |
|---|---|
| Signal | on-chip PTAT (proportional to absolute temperature) |
| Typical V_PTAT at 27 °C | **420 mV** |
| Nominal SLOPE | **1.40 mV/°C**, = 420/(27 + 273) |
| Input mode | single-ended, referenced to device ground **internally** |
| Speed | 1x with automatic offset calibration, selected automatically |

With the code normalized to R_SDA = V_PTAT/V_REF:

    T_K = R_SDA × V_REF / SLOPE          T_C = T_K − 273

**The V_REF term cancels, which is the valuable part.** The datasheet gives
the ratio form directly: with R0_SDA measured once at a known T0,

    T_C = (R_SDA / R0_SDA) × (T0 + 273) − 273

so **the reference's actual value is never needed** as long as the same V_REF
serves calibration and measurement — which it does, the LTC6655-3.3 being
soldered beside the converter. One code ratio and one known temperature.

**And the cal record already has the field for R0_SDA.**
`tdie_vadc_code` and `tdie_iadc_code` are in the reference cal layout
(`ra4m1_selftest.ino` reads them at offsets 40 and 44), and the reference
firmware's stored 25 °C code is 2272596 — which is exactly R0_SDA at
T0 = 25 °C in the datasheet's notation. The structure anticipated this
measurement.

#### That stored code is a real reading, which says the mode works

A check worth doing, because it changes how much the search above is worth.
Nominal PTAT at 25 °C is 1.40 mV/°C × 298 K = **417.2 mV**, so R_SDA = 0.1264
against a 3.3 V reference. Converting that to a code needs the full-scale
convention, which is in the same output word table nobody here has — so this
is **derived under a stated assumption, not verified**:

| Assumed full scale | Predicted code | stored / predicted |
|---|---|---|
| V_REF/2 over 2^23 | 2121047 | **1.071** |
| V_REF over 2^24 | 2121047 | **1.071** |
| V_REF/2 over 2^24 | 4242094 | 0.536 |
| V_REF over 2^23 | 1060523 | 2.143 |

**Two independent conventions put the stored 2272596 within 7% of the physics,
and 7% is the PTAT initial-value variation the datasheet names as the reason
the one-time calibration exists.** A placeholder does not land within 7% of a
number derived from a slope and a reference voltage by accident.

So **somebody read this sensor on this hardware**, and the mode is reachable.
That moves the stall from "may be unsupported" to "our configuration byte is
wrong", and it is the strongest argument for running the 256-byte search
rather than waiting on a document.

**But our EEPROMs are blank**, all 256 bytes `0xFF` on both boards
([`phase0`](phase0-2026-11-21.md) §2), so there is no per-board R0_SDA. The
2272596 is the reference firmware's typical, carrying *another unit's* PTAT
initial variation — and that variation is precisely what the datasheet says
the one-time calibration exists to remove. Borrowing it reintroduces the error
it was invented to cancel.

So the split is clean, and it matches §2's exactly:

- **Trends need no calibration at all.** T_K is proportional to R_SDA, so a
  code ratio gives ΔT to within the slope error — a scale error of a few
  percent on a trend, which is nothing for watching dissipation. This is the
  stated purpose of all six sensors, and it is unblocked the moment the mode
  can be selected.
- **Absolute needs one known-temperature reading per board**, after which it
  is exact and permanent, stored in that board's own EEPROM where calibration
  travels with the board.

That is the same five-minute bench action already planned for §2's RA4M1
offset. **One external thermometer reading closes the absolute half of both.**

### 2026-11-24 — FOUND IT: the probe's reader rejects every positive code

**The converter was never the problem. `ra4m1_probe.ino`'s `adcRead()` cannot
return a positive reading, and a PTAT code is positive by definition.**

Datasheet Table 2 settles it: **bit 31 is SIG, the sign of the input, and
bit 30 is MSB.** There is no end-of-conversion bit anywhere in the 32-bit
frame — completion is signaled by the *address NAK*, not by a data bit:
"when the device is in the conversion state, it does not accept the request
and issues a Not-Acknowledge... if the conversion is complete, it issues an
acknowledge". So four bytes received already means the data is fresh.

The probe tests `b0 & 0x80` and treats a set bit as "EOC still set, keep
polling":

```c
if (b0 & 0x80) {
  ...
  delay(1);
  continue;      // spins here until g_adcTimeout expires
}
```

Per Table 2, SIG is high whenever `VIN` ≥ 0. **The PTAT signal is +420 mV at
27 °C**, single-ended against device ground — so every temperature frame has
SIG set, the probe calls it not-ready, and it polls until the window expires
and reports a stall. At 400 ms and at 2500 ms alike, because no amount of
waiting changes the sign of a temperature.

**And it explains the clean IM=1 / IM=0 split exactly.** Every byte with IM
clear returned; every byte with IM set stalled. Not because IM does anything
to the converter, but because IM selects the one input on this board whose
code is positive:

| Reading | Differential input | SIG | Probe verdict |
|---|---|---|---|
| Vout disabled, +2.77 V | 2.77 − 3.3 = **−0.53 V** | 0 | accepted |
| Current, outputs off | ≈ 0, slightly negative | 0 | accepted |
| **PTAT at 27 °C** | **+0.42 V** | **1** | **"not ready" forever** |

The voltage converters measure Vout against the 3.3 V reference, so they read
a *negative* differential at every output voltage below +3.3 V — which is
where every measurement so far has been taken. The bug was invisible because
nothing positive had ever been read.

#### This was already found once, and fixed in the other driver

`shared/smuio.h` — the shipped path, not the probe — carries the fix and names
the failure in its own words: an earlier version "tested `b0 & 0x80` and called
a set bit 31 'EOC still set', which **REJECTED EVERY POSITIVE READING AS A
FAILURE**", invisible "because both voltage converters measure Vout against the
3.3 V reference and so always read a negative differential". `SMU_RC_EOC` is
defined there and marked *unused: there is no EOC bit in the frame*.

**So the bug was diagnosed, fixed in the production driver, and never
back-fixed in the probe — and the probe is what produced phase 0 §6.** The
finding outlived the bug that caused it, and three sessions of reasoning were
built on top of it, including two commits earlier today.

#### A second probe bug, same symptom, also already fixed in the shared driver

The probe's retry is `delay(1); continue;`. `shared/smuio.h` spaces its retries
a full conversion apart and says why: "a failed attempt ends in a STOP, which
restarts the conversion - so a tight retry loop restarts it faster than it can
finish and livelocks forever. **That is what produced reads that timed out at
400 ms and again at 3000 ms and never recovered**, on converters that were
perfectly healthy."

That is this symptom, in that file, in those words. Either bug alone produces
it; the probe has both.

#### What this retracts

- **The 256-byte config search is probably unnecessary.** Nothing suggests the
  bit map is wrong; `0x0C` is a documented valid mode and our packing is
  confirmed below by the datasheet's own prose.
- **"Blocked on a datasheet table" was wrong for about three days.** The table
  did settle the bit map — and then settled the actual cause two paragraphs
  later, in Table 2, which nobody had asked for.
- **Phase 0 §6's measurement stands as a record of what the probe reported.**
  Its *conclusion* — that the IM bit stops the converter — does not.

#### What closes it

Read the sensor through the **shipped** driver, which has neither bug:
`smuAdcSetConfig(addr, 0x0C)` then `smuAdcReadNow(addr)`. That is the `Tm`
verb the architecture already specifies, and `ra4m1_io` is the right home for
it. **Not yet run on hardware** — this is a code-reading result, and the
prediction it makes is specific enough to be falsified: a code near
1.8e6–3.0e6 within one conversion, on all four converters.

The probe should also be fixed, for the same reason the bug mattered the first
time: it is the bring-up tool reached for when something is wrong, and it
currently cannot read a positive voltage on any channel.
