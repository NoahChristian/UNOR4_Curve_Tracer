# Updating the RA4M1 over the air

## STATUS: WORKING, 2026-11-22

Flashed twice on the production unit with no cable and no jumper:

```
POST /api/slave-ota   73,984 bytes  -> HTTP 200 in 82.1 s  {"ok":true,"pages":19}
POST /api/slave-ota   73,976 bytes  -> HTTP 200 in 81.9 s  {"ok":true,"pages":19}
```

**Proved it was EXECUTING, not merely written.** The first image carried a
one-string marker - `note("ra4m1 slave up")` became
`note("ra4m1 slave up OTA-MARK")` - and the host read
`link.note = "ra4m1 slave up OTA-MARK"` back off `/api/status` five seconds
later. Then the stock image went back the same way and the note returned to
`ra4m1 slave up`. A chip that boots is not a chip that was programmed; the
marker is what separates the two.

Afterwards: link up, both slots rediscovered, `cal_ok` true with selfcheck
`0x0000` on both, and a 64-sample noise run completed `clean` with `ic` SD
44 nA - in line with the floor measured before any of this.

The marked source was never committed. It was built, the edit reverted in the
same command, and `git status` on `ra4m1/` confirmed clean before anything was
flashed.

## Why this was worth building

The ESP32 half of this board has had OTA since early on, so the RA4M1 half was
the only part of the instrument that still needed somebody at the bench with a
cable. That asymmetry is worse than the inconvenience: the two images have to
agree about the link protocol, and an update path that is easy on one side and
awkward on the other is exactly how two halves of a contract drift apart.

## It takes the ROM door, not the resident bootloader

A BOOT-high double tap is supposed to land in Arduino's resident bootloader and
talk SAM-BA. On this part it boots the application instead - measured
repeatedly on a sibling project's bench over about three weeks before anyone
believed it. The ROM boot firmware in silicon does answer.

The handshake is what made the earlier attempt look like a dead end: the sync
runs at **9600 with ODD PARITY** and only switches to 8N1 once synced. A probe
that sent `0x00` at 8N1 got `0x00` back and recorded it as a half-open door -
it was in fact step 3 of 5.

```
1. host 9600 8O1
2. send 0x00      no reply; this edge starts SCI init
3. send 0x00      device replies 0x00
4. send 0x55      device replies 0xC3
5. host switches to 8N1, framed packets from here on
```

## Why it is safe to do remotely, two layers deep

1. **The erase is RANGED and starts at 0x4000**, so Arduino's resident
   bootloader at `0x0000-0x3FFF` is never in scope. Programming through this
   path cannot destroy the thing that makes programming possible.
   `romErase()` **refuses** a start address below `ROM_APP_START` rather than
   clamping, because a clamp turns a caller's arithmetic bug into a silent
   partial erase while a refusal names the address.
2. **The ROM bootloader is in silicon and cannot be erased at all.** A failed
   update is therefore retryable over the air rather than a bench visit.

A failure before the erase costs nothing: the sequence aborts and the slave is
reset back into whatever it was already running.

## The geometry is queried, not assumed

`Area Information` reports **write unit 8**, not the 4 a reasonable default
would have used. Every final chunk would have been mis-padded by exactly
enough to look like a working update that occasionally was not. The part
reports it, so there is no reason to guess - and the code uses what it
reports.

## There are two UARTs and the bootloader is not on the link

```
SERIAL_AT  = Serial1, GPIO 6/5     the control link, this project's verbs
Serial     = Serial0, GPIO 44/43   the bridge, and the BOOTLOADER
```

Two consequences, both handled:

- The **CDC bridge task** forwards `Serial` to USB in a tight loop and would
  eat every reply. It is suspended by name for the duration.
- **This sketch's own console output goes down that same wire.** Nothing may
  print between opening and closing the session, which is why the log is
  deferred into a string and printed afterwards.

`linkQuiesce()` is still wanted, but **not for the UART** - the link's wire is
not the contended one. It is because the application that answers the link
verbs is about to stop running, and a `P?` fired into a chip that is mid-erase
gets no reply, which the staleness logic would report as a dead slave rather
than as the scheduled absence it is.

## What it refuses, and why each one

| Refusal | Reason |
|---|---|
| no/!bad token | the only thing between the network and a firmware write |
| `confirm=yes` missing | spelled out rather than implied: this erases the I/O firmware of the chip that drives the outputs |
| a sweep is running | this removes the chip holding the DUT's bias, mid-point, with a run half written |
| an update is already running | two concurrent erases of the same flash |

Outputs are taken down with `linkSafeAll()` **before** the slave stops being
able to hear about it. After the reset nothing can command a channel, so
anything still biased would stay biased for the whole erase-and-write with no
sequencer watching it.

**No setpoint is restored afterwards, deliberately.** The slave's DAC
registers do not survive its reset and this does not put them back - the same
rule the rest of this firmware follows, because on reset the slave can be in
any state and a restored bias is a bias nobody asked for. A sweep must be
started again by hand, which is correct after the I/O firmware has changed.

## Not signed, and saying so

This project's ESP32 OTA is unsigned too, so this introduces no new exposure
and matches what is already true of the board. But the token is the only thing
between the network and a firmware write, and an image accepted here is
executed by the chip that drives the SMU outputs. **If signing is ever added
it belongs on both paths at once**, or the weaker one is the real policy.

## Use

```
arduino-cli compile --fqbn "$(cat FQBN_RA4M1)" --library shared \
    --output-dir build/slave ra4m1/ra4m1_io
python tools/slaveota.py <host> <token> build/slave/ra4m1_io.ino.bin
```

About 82 s for a 74 KB image in 19 pages. The slave is back with the link up
within ~5 s of the final reset.
