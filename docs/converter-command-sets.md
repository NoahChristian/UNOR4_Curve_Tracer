# note - the real LTC2655 and LTC2485 command sets, 2026-11-21

Datasheets: `2655f.pdf` and `2485fd.pdf`, both in the bench's download folder.
Text extracted with `pdftotext -layout`. **These supersede the comment tables in
the vendor's Arduino library headers, one of which is wrong.**

## LTC2655 DAC - Table 1

```
C3 C2 C1 C0
0  0  0  0    0x00   Write to Input Register n            (no update)
0  0  0  1    0x10   Update (Power-Up) DAC Register n
0  0  1  0    0x20   Write to Input Register n, Update (Power-Up) ALL
0  0  1  1    0x30   Write to and Update (Power-Up) n
```

**`LTC2655.h` has 0x20 and 0x30 swapped in its comments.** It labels `0x30` as
"Write to input register n, update (power up) all", which is what `0x20`
actually does; `0x30` updates channel n only.

That mislabeling cost real time in this project. A theory was built on it - that
`0x30`'s "update all" was re-asserting a stale enable register and switching the
output off - and it was used to explain a measurement before being tested. It was
wrong twice over: wrong about which command updates all, and wrong as an
explanation. **Read the datasheet table, not the library comment.**

What the three codebases on this bench use, now that the table is known:

| Code | Byte | What it really does |
|---|---|---|
| An older sketch here | `0x00` | loads the input register only - no update |
| The shipping controller here | `0x20` | write n, update **all** channels |
| The vendor's library | `0x30` | write and update channel n |

All three are legitimate. The older sketch's `0x00` is the odd one: it should
not move an output at all on its own.

**This project uses `smuApply()`**: load the other three channels with `0x00`,
then one `0x20` write carrying the voltage, which updates every channel
simultaneously. That is the pattern the command set exists for. It removes two
failure modes at once - no window where a new voltage is live against an old
compliance limit, and no way to half-apply a setpoint.

## LTC2485 ADC - control byte and Table 1

The byte is `0 0 0 0 IM FA FB SPD`; the top four bits are reserved and must be
low.

| Bit | Mask | Meaning |
|---|---|---|
| IM | `0x08` | internal temperature sensor as the conversion input |
| FA | `0x04` | 60 Hz rejection |
| FB | `0x02` | 50 Hz rejection |
| SPD | `0x01` | 2x rate, by disabling offset auto-calibration |

Valid combinations, verbatim from Table 1:

```
0 0 0 0   External Input, 50Hz and 60Hz Rejection, Auto-Calibration
0 0 1 0   External Input, 50Hz Rejection, Auto-Calibration
0 1 0 0   External Input, 60Hz Rejection, Auto-Calibration
0 0 0 1   External Input, 50Hz and 60Hz Rejection, 2x Speed
0 0 1 1   External Input, 50Hz Rejection, 2x Speed
0 1 0 1   External Input, 60Hz Rejection, 2x Speed
1 0 0 0   Temperature Input, 50Hz and 60Hz Rejection, Auto-Calibration
1 0 1 X   Temperature Input, 50Hz Rejection, Auto-Calibration
1 1 0 X   Temperature Input, 60Hz Rejection, Auto-Calibration
X 1 1 X   Reserved, Do Not Use
```

Here `LTC2485.h`'s masks ARE correct. Two things follow:

- **`FA` and `FB` together are RESERVED.** So `0x06` must never be sent, and
  the library's `R50_R60` being `0x00` rather than `0x06` is deliberate, not a
  typo: simultaneous rejection is the default, selected by sending neither bit.
- **`0x0C` is a documented, valid temperature mode** (`1 1 0 0` = temperature,
  60 Hz rejection). So the measured stall on every IM-bearing config byte is
  **not** explained by an invalid combination. That PENDING stays open.

> **2026-11-24 — the PENDING above is CLOSED, and this page was right the whole
> time.** The stall was in `ra4m1_probe.ino`'s reader, which tested frame bit
> 31 as end-of-conversion. **Bit 31 is SIG, the sign of the input** (Table 2);
> there is no end-of-conversion bit in the frame, and the on-chip signal `IM`
> selects is a PTAT at +420 mV — so every temperature frame read as
> "not ready" and was polled until the window expired. This page's conclusion
> that an invalid combination did not explain it was correct; what nobody
> checked was the reader. Fixed, along with a second livelock from a
> `delay(1)` retry, and the `Tm` verb now reads the sensor through the shipped
> driver. [`die-temperature-2026-11-23.md`](die-temperature-2026-11-23.md) §3.6.

### Conversion time, specified

`tCONV_1` for 1x speed, 50 Hz mode: **157.2 / 160.3 / 163.5 ms** (min/typ/max).
`tCONV_2` for 2x: 78.7 / 80.3 / 81.9 ms. The 131-132 ms measured on this bench
and the reference firmware's 150 ms bound are both in family.

### Two protocol facts that changed the code

**"When the conversion cycle is in progress and a valid address selects the
device, the LTC2485 generates a NAK signal indicating the conversion cycle is in
progress."**

So a NACK is the end-of-conversion indication and means *busy*, not *absent*.
Every read must retry on NACK. The split-transaction read form in `smuio.h`
originally returned immediately on that NACK with no retry, which made it fail
in **every cell** of a test matrix and look like a hardware incompatibility with
this MCU's I2C peripheral. It was that bug, not the hardware.

**"The following conversion begins after all 32 bits are read out of the device
or after the STOP command, and uses the newly programmed configuration data."**

So a readout that starts and does not finish leaves the part with **no
conversion running** - and because it NACKs whenever addressed without a result
ready, it then NACKs indefinitely. Waiting cannot clear it. `smuAdcRecover()`
exists for exactly this: a bare four-byte read with no config write in front of
it, which is the datasheet's "continuous read", completing any partial transfer
and starting a fresh conversion.

This is the leading candidate for the still-unexplained symptom in
`docs/bringup-2026-11-21.capture.txt`, where a current converter that had been
reading normally stopped acknowledging and did not recover within 3000 ms.
`[PENDING: confirm that smuAdcRecover() clears it.]`

## What is still open

- Why an IM-bearing config byte stalls a converter, when `0x0C` is a documented
  valid mode. Not an invalid-combination problem.
- Whether `smuAdcRecover()` clears the stuck current converter.
- Why outputs did not follow their setpoints in the enable-test matrix. The
  command-byte theory for this is now known to be wrong.
