# Datasheets, schematics and pinouts

The documents this instrument's design rests on. Each keeps the name its
vendor published it under, so a newer revision can be told apart at a glance.
Fetched 2026-12-18.

## Why most of these are links, not files

**Only documents whose license allows redistribution are in this
repository.** That is the three Arduino board documents for the UNO R4 WiFi,
in `uno-r4-wifi/`: Arduino publishes them under the Creative Commons
Attribution-ShareAlike 4.0 International license (CC BY-SA 4.0). The
schematic and the pinout state it on the page; the datasheet is generated
from the `arduino/docs-content` repository, which carries the same license.
They are unmodified, and the attribution and license travel with them:
© Arduino, CC BY-SA 4.0,
<https://creativecommons.org/licenses/by-sa/4.0/>.

**Every other document is a link.** The Analog Devices, Microchip, Renesas,
Espressif and STMicroelectronics documents are their publishers' copyright,
all rights reserved. Each vendor gives them away on its own site, but giving a
document away is not a license to republish it, and a public repository is a
republication. So this repository carries the source link, the file name and
what the document is for, and not the document. They were in the
repository's history while it was private, and were removed from every
commit before it was made public.

A link has two advantages a copy does not: it is where the vendor publishes a
corrected revision, and it cannot drift out of date silently.

**To keep a local set,** fetch each link into the folder named under the file
name given. `.gitignore` names every vendor file, so a fetched copy is never
committed by accident.

## EasySMU (DC2591A), links only, fetched into `easysmu-dc2591a/`

The source-measure unit (SMU) board. Linear Technology designed it, and it is
now an Analog Devices part. The demo board page is
<https://www.analog.com/en/resources/evaluation-hardware-and-software/evaluation-boards-kits/dc2591a.html>.
**None of these files is in the repository**: every one is Analog Devices'
or Microchip's copyright (see above). The name beside each link is the file
name to fetch it under.

- `710-DC2591A_REV04B_PCA_SCHEMATIC.PDF` — **the schematic**, revision 4,
  one sheet. [Source](https://www.analog.com/media/en/technical-documentation/eval-board-schematic/710-DC2591A_REV04B_PCA_SCHEMATIC.PDF)
- `855-DC2591A_REV01_DEMO_MANUAL.PDF` — the demo manual, revision 1: the
  circuit description, the calibration scheme and the reference firmware's
  serial commands. It carries **no** schematic and no parts list.
  [Source](https://www.analog.com/media/en/technical-documentation/user-guides/855-DC2591A_REV01_DEMO_MANUAL.PDF)

Every part on the schematic, by reference designator:

- U5, LT1970A — the output stage: a power op amp with separately programmable
  source and sink current limits. Enable is driven from digital-to-analog
  converter (DAC) channel D. `1970afc.pdf`,
  [source](https://www.analog.com/media/en/technical-documentation/data-sheets/1970afc.pdf)
- U2, LTC2655-H16 — the quad 16-bit DAC. A is the output voltage, B and C the
  source and sink limits, D the enable. `2655f.pdf`,
  [source](https://www.analog.com/media/en/technical-documentation/data-sheets/2655f.pdf)
- U10 and U11, LTC2485 — the two 24-bit analog-to-digital converters (ADCs):
  U10 reads current, U11 reads voltage. Each also holds the die temperature
  sensor used by the converter temperature work. `2485fd.pdf`,
  [source](https://www.analog.com/media/en/technical-documentation/data-sheets/2485fd.pdf)
- RN1, LT5400-3 — the matched 100k/10k quad network that sets both the
  output gain and the voltage sense divider. `5400fc.pdf`,
  [source](https://www.analog.com/media/en/technical-documentation/data-sheets/5400fc.pdf)
- U8, LT1991 — the current sense amplifier across the 10 Ω shunt R23, at a
  gain of 3 and referred to 3.3 V. `1991fh.pdf`,
  [source](https://www.analog.com/media/en/technical-documentation/data-sheets/1991fh.pdf)
- U9, LTC6655-3.3 — the 3.3 V reference for both converters and for the
  sense paths. `ltc6655-6655ln.pdf`,
  [source](https://www.analog.com/media/en/technical-documentation/data-sheets/ltc6655-6655ln.pdf)
- U3, LTC2051 — a dual zero-drift op amp. U3A buffers the DAC's 2.048 V
  reference into the gain network; U3B buffers the voltage sense divider into
  U11. `20512fd.pdf`,
  [source](https://www.analog.com/media/en/technical-documentation/data-sheets/20512fd.pdf)
- U4, LTC4316 — the bus address translator. Its translation is set by the
  three-way switch SW1 through R2–R7, read at power-on only. `4316fa.pdf`,
  [source](https://www.analog.com/media/en/technical-documentation/data-sheets/4316fa.pdf)
- U1, LTC3265 — makes the ±15 V rails from the 12 V input. `3265fa.pdf`,
  [source](https://www.analog.com/media/en/technical-documentation/data-sheets/3265fa.pdf)
- U7, LT3010 — the regulator for the board's 5 V logic supply. `lt3010-3010-5.pdf`,
  [source](https://www.analog.com/media/en/technical-documentation/data-sheets/lt3010-3010-5.pdf)
- U6, 24LC025 — the 256-byte calibration EEPROM (electrically erasable
  programmable read-only memory), from Microchip. `21210N.pdf`,
  [source](https://ww1.microchip.com/downloads/en/DeviceDoc/21210N.pdf)

### What the schematic confirms, and one thing it adds

Read against the schematic and the part datasheets on 2026-12-18:

- **Shunt:** R23 is 10 Ω, 0.10 %, 0805, between U5's output and the output
  terminal. Matches `ARCHITECTURE.md`.
- **Gain of 11:** RN1A (100k) from the output to U5's inverting input, and
  RN1B (10k) from there to U3A's 2.048 V.
- **Voltage sense ÷11, zero at +3.3 V:** RN1D (100k) from the output and RN1C
  (10k) to the 3.3 V reference, buffered by U3B into U11.
- **DAC address:** U2's CA0, CA1 and CA2 are all tied to ground, which is the
  LTC2655's 0x10. This matches `docs/i2cmap-2026-11-21.capture.txt`.
- **One mismatch in labeling:** the schematic symbol for U5 reads
  `LT1970-FE`, while the demo manual names the LT1970A. The marking on the
  boards in hand has not been read, so which grade is fitted is unconfirmed.
  Nothing in this repository depends on the difference.
- **The disabled-output pull is explained by the schematic.** With U5
  disabled its output is high impedance (LT1970A datasheet, page 1), which
  leaves three paths from the output node: 110 kΩ to 2.048 V through RN1A and
  RN1B; 110 kΩ to 3.3 V through RN1D and RN1C; and the two LT1991 gain-3
  inputs, 600 kΩ each (LT1991 datasheet, typical) to the 3.3 V reference
  through the 10 Ω shunt, which is 300 kΩ together. Their Thevenin
  equivalent is **46.5 kΩ to 2.771 V**, sinking 59.6 µA into ground. Measured:
  **47.47 kΩ, +2.76518 V and 58 µA** on slot 0
  ([`docs/pull-impedance-2026-11-23.md`](../docs/pull-impedance-2026-11-23.md)),
  and +2.77173 V on slot 1. The gap of 2 % in resistance is inside the LT1991's
  input tolerance alone (420–780 kΩ), so the prediction cannot narrow a
  measurement; it says what one should find, to within that tolerance. Slot 1
  was measured on 2026-12-18 at **48.02 kΩ to 2.7695 V**
  ([`docs/bench-2026-12-18.md`](../docs/bench-2026-12-18.md)), inside it.

## UNO R4 WiFi (ABX00087), in `uno-r4-wifi/`

The host board. Its RA4M1 is the coprocessor that owns the bus and the SMU
driver, and its ESP32-S3 module is the web host. Board documents are at
<https://docs.arduino.cc/hardware/uno-r4-wifi/>.

**In the repository**, © Arduino under CC BY-SA 4.0:

- `ABX00087-datasheet.pdf` — the board datasheet.
  [Source](https://docs.arduino.cc/resources/datasheets/ABX00087-datasheet.pdf)
- `ABX00087-schematics.pdf` — the board schematic.
  [Source](https://docs.arduino.cc/resources/schematics/ABX00087-schematics.pdf)
- `ABX00087-full-pinout.pdf` — the full pinout.
  [Source](https://docs.arduino.cc/resources/pinouts/ABX00087-full-pinout.pdf)

**Links only**, Renesas' and Espressif's copyright (see above):

- `r01ds0355ej0110-ra4m1.pdf` — Renesas RA4M1 group datasheet, revision 1.10.
  [Source](https://www.renesas.com/en/document/dst/ra4m1-group-datasheet)
- `r01uh0887ej0110-ra4m1.pdf` — Renesas RA4M1 hardware user's manual,
  revision 1.10. It holds the ADC scan and die temperature sensor chapters
  that the coprocessor temperature reading is built on: the RA4M1 reports
  its sensor as codes (`ra4m1/ra4m1_io/mcutemp.h`) and the host converts
  them to °C (`linkMcuTempC()` in `esp32/esp32_host/link.cpp`).
  [Source](https://www.renesas.com/en/document/mah/renesas-ra4m1-group-users-manual-hardware)
- `esp32-s3-mini-1_mini-1u_datasheet_en.pdf` — Espressif ESP32-S3-MINI-1
  module datasheet, version 1.7.
  [Source](https://www.espressif.com/sites/default/files/documentation/esp32-s3-mini-1_mini-1u_datasheet_en.pdf)
- `esp32-s3_datasheet_en.pdf` — Espressif ESP32-S3 chip datasheet,
  version 2.2.
  [Source](https://www.espressif.com/sites/default/files/documentation/esp32-s3_datasheet_en.pdf)

## Other host boards, local copies only

Boards that could take the UNO R4 WiFi's place as host. The question they
answer, whether each one's header bus tolerates the EasySMU's 5 V, is worked
in [`docs/host-compatibility-2026-12-18.md`](../docs/host-compatibility-2026-12-18.md).

**These PDFs are not in the repository**, for two different reasons. The
Arduino board documents could be published under the same CC BY-SA 4.0 license
as the UNO R4 WiFi's, but are kept out because of their size alone: about
140 MB together, one file 57 MB. The STMicroelectronics and Microchip chip
datasheets are their publishers' copyright and would stay out at any size.
The links below are what is tracked: fetch each into the folder named, under
the file name given, to reproduce the local set.

`uno-q/`, UNO Q (ABX00162, ABX00173):

- `ABX00162-ABX00173-datasheet.pdf` — [source](https://docs.arduino.cc/resources/datasheets/ABX00162-ABX00173-datasheet.pdf)
- `ABX00162-schematics.pdf` — [source](https://docs.arduino.cc/resources/schematics/ABX00162-schematics.pdf)
- `ABX00162-full-pinout.pdf` — [source](https://docs.arduino.cc/resources/pinouts/ABX00162-full-pinout.pdf)
- `stm32u585ai.pdf` — STM32U585 datasheet, DS13086 revision 10.
  [Source](https://www.st.com/resource/en/datasheet/stm32u585ai.pdf)

`ventuno-q/`, Ventuno Q (ABX00181):

- `ABX00181-datasheet.pdf` — [source](https://docs.arduino.cc/resources/datasheets/ABX00181-datasheet.pdf)
- `ABX00181-schematics.pdf` — the board schematic. PDF page 50 shows how the
  USB and 7–24 V inputs are switched and joined, and page 26 shows header
  `VIN`; both are used in the
  [supply voltage](../docs/host-compatibility-2026-12-18.md#supply-voltage)
  warning.
  [Source](https://docs.arduino.cc/resources/schematics/ABX00181-schematics.pdf)
- `ABX00181-full-pinout.pdf` — [source](https://docs.arduino.cc/resources/pinouts/ABX00181-full-pinout.pdf)
- `stm32h5f5lj.pdf` — STM32H5F5 datasheet, DS14972 revision 1. The board
  carries the STM32H5F5LJH7Q.
  [Source](https://www.st.com/resource/en/datasheet/stm32h5f5lj.pdf)

`giga-r1-wifi/`, Giga R1 WiFi (ABX00063):

- `ABX00063-datasheet.pdf` — [source](https://docs.arduino.cc/resources/datasheets/ABX00063-datasheet.pdf)
- `ABX00063-schematics.pdf` — [source](https://docs.arduino.cc/resources/schematics/ABX00063-schematics.pdf)
- `ABX00063-full-pinout.pdf` — [source](https://docs.arduino.cc/resources/pinouts/ABX00063-full-pinout.pdf)
- `stm32h747xi.pdf` — STM32H747 datasheet, DS12930 revision 3.
  [Source](https://www.st.com/resource/en/datasheet/stm32h747xi.pdf)

`mega-2560/`, Mega 2560 (A000067):

- `A000067-datasheet.pdf` — [source](https://docs.arduino.cc/resources/datasheets/A000067-datasheet.pdf)
- `A000067-schematics.pdf` — [source](https://docs.arduino.cc/resources/schematics/A000067-schematics.pdf)
- `A000067-full-pinout.pdf` — [source](https://docs.arduino.cc/resources/pinouts/A000067-full-pinout.pdf)
- `ATmega640-1280-1281-2560-2561-Datasheet-DS40002211A.pdf` — Microchip
  ATmega2560 datasheet, DS40002211A.
  [Source](https://ww1.microchip.com/downloads/en/DeviceDoc/ATmega640-1280-1281-2560-2561-Datasheet-DS40002211A.pdf)

## Refreshing a document

Fetch it from the source link and keep the vendor's file name. A new revision
usually changes the suffix (`2655f` to `2655g`). For a vendor document, update
the file name here and its line in `.gitignore` together, so the new copy is
ignored like the old one; for one of the three tracked Arduino documents,
replace the file in the same commit rather than keeping both, and check its
license still allows it. analog.com refuses scripted downloads, so its files
have to come through a browser.
