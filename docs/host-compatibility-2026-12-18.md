# Host compatibility: can another Arduino drive the EasySMU stack?

**Answer: electrically, yes, on all five boards; the firmware runs only on the
UNO R4 WiFi.** The EasySMU's bus is 5 V, on header P6 pins 9 and 10 (`SDA`,
`SCL`, beside `AREF`). From schematics and datasheets only; no other host has
been connected. Documents and source links are in
[`datasheets/README.md`](../datasheets/README.md).

> **Warning: never put 24 V on a host with an EasySMU fitted. Use 12 V.**
> The host passes its `VIN` straight to every board in the stack, where it
> feeds the LTC3265 (U1). That chip's absolute maximum input is **18 V**, and
> its operating maximum is 16 V. Most of these hosts accept 24 V themselves;
> the EasySMU does not, and 24 V will damage it. **Do not power a Ventuno Q
> over USB with an EasySMU fitted**: it requests 20 V, and that does not power
> the stack. See [Supply voltage](#supply-voltage).

| | UNO R4 WiFi | Mega 2560 | UNO Q | Giga R1 WiFi | Ventuno Q |
|---|---|---|---|---|---|
| Chip on the bus pins | RA4M1, 5 V | ATmega2560, 5 V | STM32U585 | STM32H747 | STM32H5F5 |
| `SDA`/`SCL` | native | `PD1`/`PD0` | `PB11`/`PB10`, `I2C2` | `PH12`/`PB6`, `I2C4` (`Wire1`) | `PH12`/`PH11`, `I2C4` |
| 5 V on the pins | native | native | tolerant, `FT_fh`/`FT_fhv` | tolerant, `FT_f` | tolerant, `FT_fh` |
| Host pull-ups to 3.3 V | — | — | 2.2 kΩ (R2642, R2643) | 5.1 kΩ (R26, R27) | 4.7 kΩ (R371, R372) |
| Line high, 1 / 8 boards | 5 V | 5 V | 3.82 / 4.62 V | 4.16 / 4.81 V | 4.12 / 4.80 V |
| `VIN` the host alone accepts | 6–24 V | 7–12 V | 7–24 V | 6–24 V | 7–24 V |
| **`VIN` with an EasySMU fitted** | **12 V** | **12 V** | **12 V** | **12 V** | **12 V** |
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
  cannot make ±15 V and the output range shrinks. Above 16 V it is outside
  its ratings; see the next section.

## Supply voltage

**Use a 12 V supply.** It is what the demo manual specifies and the only
voltage this bench has used.

| `VIN_P`, LTC3265 pin 4 (`3265fa.pdf`) | |
|---|---|
| Operating range | 4.5–16 V |
| Absolute maximum | 18 V |

- **Nothing on the board limits the voltage.** Between header `VIN` and the
  chip are only R31 (0.2 Ω) and D1, a B2100 Schottky diode in series. D1
  blocks a reversed supply but drops only a fraction of a volt, so 24 V on
  the host puts more than 23 V on a pin rated for 18 V.
- **Every board in the stack is exposed at once**, because they share `VIN`.
- **On the UNO Q, USB is 5 V only.** Its datasheet says it requests a 5 V, 3 A
  contract and no higher voltage, and that USB joins the board's 5 V bus after
  the `VIN` converter. So USB is no overvoltage risk, but it does not power
  the stack either: feed 12 V to the 7–24 V DC input, `VIN`.
- **On the Ventuno Q, do not use USB Power Delivery with an EasySMU fitted.**
  With no DC supply connected it requests 20 V, which is above the limit.
  [`ABX00181-schematics.pdf`](https://docs.arduino.cc/resources/schematics/ABX00181-schematics.pdf)
  (PDF pages 26 and 50) shows the path:
  - The USB and DC inputs each pass through a switch, a pair of back-to-back
    transistors (Q5 and Q6 for USB, Q1 and Q2 for DC). The two switch outputs
    are wired together to feed the converters.
  - Header `VIN` connects through fuse F2 to the DC input, **ahead of** Q1 and
    Q2. With those off, as designed when only USB is connected, the 20 V is
    blocked and the stack gets no power.
  - Q1 and Q2 are therefore all that separates 20 V from the stack. If they
    fail short or are turned on, it reaches every board.

  Power it only with 12 V at the barrel jack or screw terminal.

### Supply size for the Ventuno Q

**Use 12 V at 5 A (60 W)**, which is Arduino's recommendation for heavy
workloads. The reasoning, from its datasheet unless noted:

| | Power at 12 V |
|---|---|
| Highest measured, the Smart Mirror example | 33.0 W |
| Eight EasySMU boards, from the demo manual's 1 A supply | 12 W |
| Total | 45 W |

So 45 W covers that case with nothing to spare. Header `VIN` also has a 1.1 A
resettable fuse, and eight boards may draw close to that through it.

## Conditions on the 3.3 V hosts

The `FT` limit is the lesser of the supply plus 3.6 V and 5.5 V: 5.5 V on a
powered 3.3 V chip, so every level in the table is inside it (each STM32
datasheet, general operating conditions). Excess current into the host's
3.3 V rail is at most about 0.6 mA per line with eight boards.

1. **Powered only.** Unpowered, the limit falls to 3.6 V. Powering the stack
   from the host's `VIN` keeps both on together; powering it any other way
   breaks this.
2. **Digital mode only**, which is how the bus peripheral sets the pins.
3. **Sink current grows with the stack**, on every host; see the next section.

## Running eight boards

Eight is the most the address switches allow, and the demo manual supports it
on its own 5 V host, from one 12 V, 1 A supply. **This bench has run two.**
What changes with eight:

- **Pulling a bus line low takes more current.** Each board's pull-ups add
  about 1 mA, and whichever chip is pulling the line low must sink all of it:

  | Boards | 5 V host | UNO Q, the highest of the five |
  |---|---|---|
  | 1 | 1 mA | 2.5 mA |
  | 2 | 2 mA | 3.5 mA |
  | 3 | 3 mA | 4.5 mA |
  | 8 | 8 mA | 9.5 mA |

- **That passes the 3 mA the EasySMU's own chips are specified at.** The
  LTC2485, LTC2655 and 24LC025 guarantee a low of 0.4 V or less at 3 mA, and
  they drive `SDA` when they acknowledge or send data. The UNO Q's `_f` pins
  are rated for 9.5 mA (Fast-mode Plus), but that covers only the host's half
  of the traffic.
- **What could go wrong:** beyond 3 mA the low level rises by an amount the
  datasheets do not give. If it rose above the receiver's low threshold
  (1.5 V at the LTC4316, at minimum), a low would be read as a high: a missed
  acknowledge or a wrong bit. This has not been seen here, and the demo
  manual's support for eight suggests there is margin on a 5 V host.
- **Before relying on more than two**, add boards one at a time and check on
  an oscilloscope that the lows on `SDA` stay well under 1 V at the host,
  including while a board is replying.
