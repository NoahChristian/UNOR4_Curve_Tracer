# Why the RA4M1 reports `reset` but not `previous`

2026-11-22. The host's identity report carries two history fields. The slave
now carries one, and the missing one is a measurement rather than an omission.

```
reset      why THIS boot happened
previous   how the LAST run ended
```

The second cannot be derived from the first: restarting a board to fix it
destroys the evidence of what broke it. So they need different mechanisms —
`reset` needs a flag that survives a reset, `previous` needs *memory* that
does.

## What the RA4M1 has

`reset` was straightforward and works. `RSTSR0` and `RSTSR1` are in silicon,
survive anything short of losing the rail, and carry five causes the ESP32 has
no equivalent for: `RPERF`, `REERF`, `BUSSRF`, `BUSMRF`, `SPERF` — RAM parity,
RAM ECC, bus slave and master errors, stack-pointer error. On the half that
owns the I2C bus, drives the DACs and holds the output lease, those are
plausible ways to die and they previously left no trace.

Two traps, both handled in `ra4m1/ra4m1_io/ioreset.h`:

- **The flags are sticky.** Every one is documented "writable only to clear".
  Read without clearing and a boot reports the union of every cause since the
  rail came up — one watchdog reset makes every later boot claim a watchdog
  reset for ever.
- **No flag is the answer for a pin reset.** This part has no reset-pin flag,
  so a pin reset is exactly the case where every register reads clear. That is
  the *common* case here, because both the OTA path and the button on the board
  reset the chip that way. It reports `pin or unknown`, which beats `unknown`
  and beats a guess.

## What it does not have, and how that was established

A `previous` record was built the way the host's works: a struct in `.noinit`,
which the variant's linker script declares `NOLOAD` and places ahead of
`.bss`, so startup neither loads nor zeroes it.

Three checks, in order, because each would have been a sufficient explanation
on its own:

1. **The record linked where intended.** `arm-none-eabi-nm` put `gIoBoot` at
   `0x2000023c`, equal to `__noinit_start`, with `__bss_start__` at
   `0x20000268` above it — outside the zeroed region. Confirmed stable across
   three builds, so a moving section was not the cause either. Worth checking
   rather than assuming: had it landed in `.bss` it would have been zeroed
   every boot and `previous` would have read "no record" for ever, plausibly.
2. **The warm-start flag survived.** `RSTSR2.CWSF` is set by software and
   cleared only by a power-on reset. After a reset it read back **set**, so the
   reset was warm and the flag mechanism worked.
3. **The RAM did not.** Same reset, same address, magic absent. With (1) and
   (2) holding, the loss is in the memory and nowhere else.

The cause is structural. The sketch lives at `0x4000` because `0x0000-0x3FFF`
holds Arduino's resident USB bootloader, and **every** reset runs it before the
sketch. It owns the low SRAM a retained record would sit in. No other region
is available either — the top is its stack and the sketch's, the middle is
`.bss` and the heap — and the linker script that would settle it belongs to
the Arduino core, not to this repository.

The first reading of this was wrong and worth recording: the loss was blamed
on the ROM bootloader used by the OTA path, because the first two observations
were both after an update. A plain reset button press showed the same result,
which ruled that out. **It is every boot, not the update path.**

## A boot counter would have failed identically

It is absent for the same reason, and that is the more dangerous case: a count
kept in that record would have read `1` for ever. A constant wearing a
counter's clothes is worse than a missing field, because nothing marks it as
unreliable.

## Where the question went

To the chip that can answer it. The host survives the slave's resets, already
detects every one of them from a `millis()` that went backwards
(`link.cpp`, `onPing()`), and has `RTC_NOINIT` memory that outlives its own
resets. It now reports:

```
slave      3 reboot(s) seen; last after 412 s up, outputs ARMED 0x01, host near point 1844 of run 54
```

Two things that field is careful about:

- **`outputs` comes from the slave's own `e` echo**, not from what the host
  commanded. The echo was previously discarded. It matters because *a reset
  does not reach the SMU boards*: their DACs hold whatever they were last
  given, so a slave that went while outputs were live left a DUT biased with
  nobody watching until its own `setup()` safed everything. Nothing else on
  this instrument recorded that.
- **"near point N"**, not "at point N". A reboot is detected at the next ping,
  up to `LINK_PING_MS` later, so the sweep position is where the host had got
  to when it noticed. A field implying more precision than it has is worse
  than a coarser one that admits it.

It is **not** injected into the relayed slave report. That relay is verbatim;
a relay that adds a field is a second emitter whose conformance nobody checks.

## One hazard found in the fix itself

`HEALTH_MAGIC` guards the `RTC_NOINIT` readback against a power cycle. It
answers "is this memory ours" and cannot answer "does it still mean what it
meant" — and those come apart on exactly one boot: the first after an OTA that
*added* a variable. The old image leaves the magic matching, so the new image
takes the record-is-ours branch and reads words it never wrote.

That is the guard's own failure mode arriving through the guard. Left alone,
the first report after this update would have claimed an arbitrary number of
slave reboots with nothing marking it as unreliable. So the magic is a **layout
version** and is bumped whenever the set changes: `0xC0FFEE11` -> `0xC0FFEE12`.
The cost is one boot reporting `previous` as "none recorded", which is true.

## Also fixed on the way: the USB console could not carry the report

Making the slave's report longer pushed it past the core's CDC transmit FIFO,
which is 256 bytes (`CFG_TUD_CDC_TX_BUFSIZE`, the variant's `tusb_config.h`).
At twelve fields it was ~290 bytes and got through only because the PC was
draining it as it went.

`_SerialUSB::write()` breaks out of its own loop and returns the count so far
when `tud_cdc_write()` cannot take more, and `println` discards the return — so
the tail of a line is dropped with nothing anywhere returning false. It arrives
as fields missing and lines spliced into each other, never as an error.

`iowhoami.h` now honors the return value, retries the remainder under a bounded
20 ms per line, and flushes per line so at most one line is ever in flight.

**Still broken under load, and not by this repository.** With a sweep
saturating the loop, the report arrives incomplete *and out of order*, which is
a FIFO wrap below the emitter. The link and the host's HTTP relay were correct
throughout — so every production path said the console was fine, and only
`tools/slavetalk.py`, which exists to verify this half with no host firmware at
all, could see it. Use it on an idle board.
