# Terms used in this repository

**Abbreviations are expanded on first use in each file and then used in short
form.** The file is the unit, not the repository, because a reader opens one
file. This list is the place a term can be looked up when that fails, and it is
also what `tools/acrocheck.py` reads:

```
python tools/acrocheck.py                       every tracked .md
python tools/acrocheck.py --list                undefined terms, with counts
python tools/acrocheck.py --first-use README.md ARCHITECTURE.md
python tools/acrocheck.py --selftest            both directions; prints its own total
```

The default check asks only *is this term defined anywhere a reader can reach*,
which is a fact about this file rather than a judgment about prose. Whether a
document expands a term at its own first use is the stricter `--first-use`
question, and it is asked of `README.md`, `ARCHITECTURE.md` and `Details.md`
only — not of every dated capture under `docs/`, where the convention is to
leave a measured result as it was written.

## The gate, and installing it in a fresh clone

`--staged` runs from this repository's `.git/hooks/pre-commit`, after the
secrets and spelling gates. **A hook is per-clone and is not tracked**, so a
fresh clone has the checker and no gate — which is the state that let this rule
sit unenforced in the first place. The global `installhooks.py` wires only the
secrets and one-line-message gates, so this one is added by hand:

Add these lines to `.git/hooks/pre-commit` with an editor — not by piping them
through a shell, which mangles backslashed paths on this bench:

```sh
if [ ! -f "tools/acrocheck.py" ]; then
  echo "pre-commit: checker missing, refusing the commit:" >&2
  echo "  tools/acrocheck.py" >&2
  exit 1
fi
python tools/acrocheck.py --staged || exit 1
```

They go **above every `exit 0`** in that file, or they land below one and never
run. A missing `tools/acrocheck.py` refuses the commit rather than skipping;
so does a missing `acronyms.md`, which makes the checker exit 2 — *nothing was
checked* is not a pass. Then prove it fires rather than reading it: plant an undefined term
in a staged document, watch the commit be refused by name, remove it. A control
that has never been seen to fire has not been tested.

Identifiers as they appear in code are not in scope and never will be:
`ADC_TIMEOUT_MS` is a name, not a word. Neither are part and register numbers —
`LTC2485`, `RSTSR0`, `BD139` — which the checker exempts by pattern.

## Measurement and electronics

| Term | Expansion |
|---|---|
| `ADC` | analog-to-digital converter |
| `BJT` | bipolar junction transistor |
| `CMRR` | common-mode rejection ratio |
| `DAC` | digital-to-analog converter |
| `DC` | direct current; here, a steady bias rather than a waveform |
| `DNL` | differential nonlinearity, the step-to-step error of a converter |
| `EOC` | end of conversion |
| `DUT` | device under test |
| `DVM` | digital voltmeter; here, the web page for the live trace, which also sources and reads current |
| `INL` | integral nonlinearity, the end-to-end error of a converter |
| `LED` | light-emitting diode |
| `LSB` | least significant bit; as a unit, one code of a converter |
| `MSB` | most significant bit |
| `NPN` | a BJT whose collector and base are driven positive from the emitter |
| `PNP` | a BJT whose collector and base are driven negative from the emitter |
| `SIG` | the LTC2485's sign bit, as its Table 2 names it |
| `PSRR` | power-supply rejection ratio |
| `PTAT` | proportional to absolute temperature, as a sensor signal is |
| `RC` | resistor-capacitor, as in an RC time constant |
| `RMS` | root mean square (every noise figure here says which kind it is) |
| `SI` | International System of Units (volts, amps, seconds, ohms) |
| `SMU` | source-measure unit: a supply that measures what it delivers |

## Parts, buses and boards

| Term | Expansion |
|---|---|
| `CDC` | communications device class, the USB class a serial port uses |
| `DIP` | dual in-line package; here, the slot-address switch |
| `EEPROM` | electrically erasable programmable read-only memory |
| `FIFO` | first in, first out |
| `I2C` | Inter-Integrated Circuit, the two-wire bus the boards share |
| `MCU` | microcontroller unit |
| `NAK` | not acknowledged, an I2C slave declining a byte |
| `NACK` | the same thing, spelled as the datasheets spell it |
| `NMI` | non-maskable interrupt |
| `PCB` | printed circuit board |
| `PCLKB` | peripheral clock B, the RA4M1 clock its I2C unit counts in |
| `BRL` | bit rate low, the RA4M1 I2C field that sets the SCL low time |
| `ICFER` | the RA4M1's I2C function enable register |
| `SCL` | serial clock, the I2C clock line |
| `SDA` | serial data, the I2C data line |
| `RAM` | random-access memory |
| `ROM` | read-only memory |
| `RTC` | real-time clock |
| `SRAM` | static random-access memory |
| `TSN` | temperature sensor, as the RA4M1 manual names that peripheral |
| `UART` | universal asynchronous receiver-transmitter |
| `USB` | Universal Serial Bus |

## Converter configuration bits

Named as the LTC2485 datasheet names them, and tabulated in
[`docs/converter-command-sets.md`](docs/converter-command-sets.md).

| Term | Expansion |
|---|---|
| `FA` | the 60 Hz rejection bit |
| `FB` | the 50 Hz rejection bit |
| `IM` | internal temperature sensor (as the conversion input) |
| `SPD` | speed: double rate, by disabling offset auto-calibration |

## Firmware, storage and the link

| Term | Expansion |
|---|---|
| `CI` | continuous integration, the checks and builds GitHub runs on every push |
| `CRC` | cyclic redundancy check |
| `ECC` | error-correcting code |
| `NVS` | non-volatile storage, the ESP32's key-value area in flash |
| `OTA` | over-the-air, an update pushed over WiFi rather than over USB |
| `XOR` | exclusive or |

## Workstation side and the web interface

| Term | Expansion |
|---|---|
| `API` | application programming interface |
| `CSV` | comma-separated values |
| `ETag` | entity tag, the HTTP header a client uses to ask whether a cached copy is still current |
| `HMAC` | hash-based message authentication code |
| `HTTP` | Hypertext Transfer Protocol |
| `JSON` | JavaScript Object Notation, what every endpoint here returns |
| `JVM` | Java virtual machine |
| `MAC` | media access control; a MAC address identifies a network interface |
| `AP` | access point, the WiFi network the board raises for its own setup |
| `WPA2` | Wi-Fi Protected Access 2, the setup AP's encryption |
| `NTFS` | New Technology File System, the Windows file system |
| `OS` | operating system |
| `PDF` | Portable Document Format, as datasheets arrive in |
| `POST` | the HTTP method that sends a body, used here for every request that changes something |
| `SHA` | Secure Hash Algorithm; SHA-256 is its 256-bit member |
| `SVG` | Scalable Vector Graphics |
| `SYN` | the TCP connection-opening packet |
| `TCP` | Transmission Control Protocol |
| `URL` | uniform resource locator |
| `WSL` | Windows Subsystem for Linux, which supplies g++ for `tests/host` on this workstation |

## Names and units — defined here, not expanded in prose

A product name is not an abbreviation, and expanding one reads as a mistake:
nobody writes "the Matrix Laboratory (MATLAB) script". A unit is the same, and
the useful thing about these two is the factor, not the word. So they are
defined here and `--first-use` does not ask the documents to expand them.

This section is the exemption. Anything moved into it stops being checked, so
move a term here because it is a name or a unit — not because expanding it is
inconvenient.

| Term | Expansion |
|---|---|
| `AVR` | the 8-bit Atmel microcontroller family |
| `BY-SA` | Attribution-ShareAlike: credit the author, and share changes under the same license |
| `CC` | Creative Commons, the nonprofit that publishes the license family; `CC BY-SA 4.0` is the one Arduino uses |
| `KB` | kilobyte, 1024 bytes |
| `MB` | megabyte, 1024 kilobytes |
| `MATLAB` | the numerical computing environment |
| `MIT` | Massachusetts Institute of Technology; the MIT License is named for it, where it was written |
| `PC` | personal computer; here, the workstation driving the instrument |
| `ppm` | parts per million, 10⁻⁶ of the stated quantity |
| `SAM-BA` | SAM Boot Assistant, Atmel's bootloader protocol |
| `SD` | Secure Digital, the removable card standard |
| `UNO` | the Arduino UNO R4 WiFi board |
