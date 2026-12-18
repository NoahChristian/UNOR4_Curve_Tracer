# Host compatibility: can another Arduino drive the EasySMU stack?

The question: the EasySMU takes its bus on the shield header's `SDA` and `SCL`
pins (header P6, pins 9 and 10, beside `AREF`). Would the UNO Q, the Ventuno Q,
the Giga R1 WiFi or the Mega 2560 work as the host in place of the UNO R4 WiFi,
given that the EasySMU's bus is 5 V?

This is a reading of schematics and datasheets, not a measurement. No other
host has been connected. Every document cited is listed with its source link
in [`datasheets/README.md`](../datasheets/README.md). The other hosts'
documents are kept as local copies only, ignored for their size.

## What the EasySMU puts on the host's lines

From `datasheets/easysmu-dc2591a/710-DC2591A_REV04B_PCA_SCHEMATIC.PDF`:

- The LTC4316 address translator (U4) runs from the board's own 5 V rail,
  which the LT3010 (U7) makes from `+12V`.
- R9 and R11, 10 kΩ, pull the host-side lines (`SCLIN`, `SDAIN`) up to that
  5 V. R17 and R18, 10 kΩ, pull the board-side lines up to the same rail.
- So **each board adds at least 10 kΩ to 5 V on each host line**, whichever
  host it sits on, and up to 5 kΩ when the board-side pair joins it (below).
- The LTC4316 reads a high above a fixed 1.5–2.0 V (`4316fa.pdf`, the
  `SDA`/`SCL` threshold), not a fraction of its supply, so a 3.3 V host's low
  and high are both read correctly.
- **The board has no power input of its own.** `+12V` comes from header
  pin `VIN` through R31 (0.2 Ω) and D1. The host must therefore carry about
  12 V on `VIN`, from its own barrel jack or terminal. With `VIN` near 5 V the
  LTC3265 cannot make the ±15 V rails and the output range shrinks.

## Each host

**UNO R4 WiFi (the current host).** The RA4M1 runs at 5 V, so the bus is
native. This is why the instrument works today.

**Mega 2560.** The ATmega2560 runs at 5 V; the header `SDA`/`SCL` are `PD1`
and `PD0` (`A000067-schematics.pdf`). Native, like the R4. The `VIN` pin is fed
from the barrel jack, so a 12 V supply there powers the stack.

**UNO Q.** The header `SDA`/`SCL` (D20, D21) are `PB11` and `PB10` on the
STM32U585, its `I2C2` (`ABX00162-ABX00173-datasheet.pdf`, JDIGITAL table).
The pin table in `stm32u585ai.pdf` gives `PB10` as `FT_fhv` and `PB11` as
`FT_fh`: 5 V tolerant. The board pulls both up with 2.2 kΩ to its 3.3 V rail
(R2642, R2643 on the I/O sheet of `ABX00162-schematics.pdf`). `VIN` takes
7–24 V.

**Ventuno Q.** The header `SDA`/`SCL` are `PH12` and `PH11` on the
STM32H5F5, its `I2C4` (`ABX00181-datasheet.pdf`, JDIGITAL table). The pin table
in `stm32h5f5lj.pdf` gives both as `FT_fh`: 5 V tolerant. The board pulls both
up with 4.7 kΩ to 3.3 V (R371, R372). A4 and A5 carry no hardware bus on this
board, which does not matter here because the EasySMU uses the pins beside
`AREF`. `VIN` takes 7–24 V from the barrel jack or the screw terminal.

**Giga R1 WiFi.** The pins beside `AREF` are `SDA1`/`SCL1`, which are `PH12`
and `PB6` on the STM32H747, its `I2C4`, so a sketch reaches them as `Wire1`
rather than `Wire` (`ABX00063-full-pinout.pdf`). The pin table in
`stm32h747xi.pdf` gives both as `FT_f`: 5 V tolerant. The board pulls both up
with 5.1 kΩ to 3.3 V (R26, R27 on the STM32H747 sheet). D20/D21 (`PB11`,
`PH4`, `I2C2`) are also `FT_f`, with `PH4` carrying the analog-switch option
(`FT_fa`). `VIN` takes 6–24 V.

## Where the line actually sits

On a 3.3 V host the high level is set by the divider between the host's
pull-up to 3.3 V and the boards' pull-ups to 5 V. The LTC4316's pass switch is
gated from its 5 V supply, so with the line well below 5 V it can conduct and
join each board's board-side pair (R17, R18) to the host side as well. Counting
both pairs, 5 kΩ to 5 V per board, gives the higher level and so the one to
check:

- UNO Q, 2.2 kΩ: 3.82 V with one board, 4.62 V with eight.
- Ventuno Q, 4.7 kΩ: 4.12 V with one board, 4.80 V with eight.
- Giga, 5.1 kΩ: 4.16 V with one board, 4.81 V with eight.

Counting the host-side pair alone gives 3.61, 3.84 and 3.87 V for one board,
so the real level lies between the two.

All three are inside the limit STMicroelectronics gives for `FT` pins while the chip is
powered: the input must stay below the lesser of the supply plus 3.6 V and
5.5 V, which is 5.5 V on a 3.3 V supply (`stm32u585ai.pdf`, `stm32h747xi.pdf`,
`stm32h5f5lj.pdf`, general operating conditions). The difference flows into
the host's 3.3 V rail through its pull-ups, at most about 0.6 mA per line with
eight boards. That is current the rail's own load absorbs.

## The conditions

1. **The tolerance holds only while the host's chip is powered.** With the
   supply at 0 V the same limit falls to 3.6 V. The stack takes its power
   from the host's `VIN`, so in the stacked arrangement the EasySMU and the
   host come up and go down together. What breaks this is powering the
   EasySMU from anywhere other than the host's `VIN`.
2. **Digital mode only.** The 5 V tolerance applies to a pin configured as
   digital, which is how the bus peripheral sets it.
3. **Sink current grows with the stack.** Pulling a line low, the host sinks
   its own pull-up and, through each LTC4316's pass switch, both 10 kΩ
   pull-ups of every board: about 1 mA per board at 5 V. Eight boards on the
   UNO Q come to about 9.5 mA. The `_f` pins are rated for Fast-mode Plus,
   but this is above the 3 mA that standard and fast mode assume, so the low
   level rises. This applies to the current R4 host too, and none of these
   hosts has yet been tried with more than the two boards on the bench.

## Answer

Electrically, all five hosts can drive the stack on the header pins beside
`AREF`: two because they are 5 V parts, three because those particular pins
are 5 V tolerant and the stack is powered from the host's own `VIN`. None of
this makes the firmware portable. The coprocessor code here is written for the
RA4M1, and on the Giga the bus is `Wire1`.
