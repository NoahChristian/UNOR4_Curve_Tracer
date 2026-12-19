# Host compatibility: can another Arduino drive the EasySMU stack?

**Answer: electrically, yes, on all five boards; the firmware runs only on the
UNO R4 WiFi.** The EasySMU's bus is 5 V, on header P6 pins 9 and 10 (`SDA`,
`SCL`, beside `AREF`). From schematics and datasheets only; no other host has
been connected. Documents and source links are in
[`datasheets/README.md`](../datasheets/README.md).

| | UNO R4 WiFi | Mega 2560 | UNO Q | Giga R1 WiFi | Ventuno Q |
|---|---|---|---|---|---|
| Chip on the bus pins | RA4M1, 5 V | ATmega2560, 5 V | STM32U585 | STM32H747 | STM32H5F5 |
| `SDA`/`SCL` | native | `PD1`/`PD0` | `PB11`/`PB10`, `I2C2` | `PH12`/`PB6`, `I2C4` (`Wire1`) | `PH12`/`PH11`, `I2C4` |
| 5 V on the pins | native | native | tolerant, `FT_fh`/`FT_fhv` | tolerant, `FT_f` | tolerant, `FT_fh` |
| Host pull-ups to 3.3 V | — | — | 2.2 kΩ (R2642, R2643) | 5.1 kΩ (R26, R27) | 4.7 kΩ (R371, R372) |
| Line high, 1 / 8 boards | 5 V | 5 V | 3.82 / 4.62 V | 4.16 / 4.81 V | 4.12 / 4.80 V |
| `VIN` range | 12 V in use | barrel jack | 7–24 V | 6–24 V | 7–24 V |
| Firmware | runs | port | port | port | port |

## What the EasySMU puts on the bus

From `710-DC2591A_REV04B_PCA_SCHEMATIC.PDF`:

- **Pull-ups to its own 5 V** (from the LT3010, U7): R9 and R11, 10 kΩ, on
  the host side, and R17 and R18, 10 kΩ, on the board side. With the line
  below 5 V, the LTC4316's pass switch joins the two, so each board adds
  5–10 kΩ to 5 V per line. The high levels in the table count both pairs,
  which gives the higher level.
- **A fixed 1.5–2.0 V input threshold** on the LTC4316 (`4316fa.pdf`), so a
  3.3 V host's levels read correctly.
- **No power input of its own.** `+12V` comes from header `VIN` through R31
  and D1, so the host must carry about 12 V on `VIN`. Near 5 V, the LTC3265
  cannot make ±15 V and the output range shrinks.

## Conditions on the 3.3 V hosts

The `FT` limit is the lesser of the supply plus 3.6 V and 5.5 V: 5.5 V on a
powered 3.3 V chip, so every level in the table is inside it (each STM32
datasheet, general operating conditions). Excess current into the host's
3.3 V rail is at most about 0.6 mA per line with eight boards.

1. **Powered only.** Unpowered, the limit falls to 3.6 V. Powering the stack
   from the host's `VIN` keeps both on together; powering it any other way
   breaks this.
2. **Digital mode only**, which is how the bus peripheral sets the pins.
3. **Sink current grows with the stack**: about 1 mA per board at 5 V, so
   about 9.5 mA with eight boards on the UNO Q. That is within the `_f` pins'
   Fast-mode Plus rating but above the 3 mA that standard and fast mode
   assume, so the low level rises. This applies to the R4 too; no host has
   run more than the two boards on the bench.
