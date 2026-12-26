# Details — how to actually do things

[`README.md`](README.md) is the summary: what the instrument is and what it has
measured. [`ARCHITECTURE.md`](ARCHITECTURE.md) is why it is built the way it
is. This file is the operational half —
hooking the boards up, compiling, flashing, calibrating, deploying, running a
measurement, and getting the results off the board.

Every abbreviation is expanded the first time this file uses it; the full list
is in [`acronyms.md`](acronyms.md).

Paths are relative to the repository root, and every command is run from there
unless it says otherwise. Serial ports are written `COMx` — substitute the one
your bench enumerates.

---

## What you need

**On the bench**

- One Arduino UNO R4 WiFi. It carries both processors this firmware targets:
  an ESP32-S3 as the web host and a Renesas RA4M1 as the input/output (I/O)
  coprocessor, joined by an on-board universal asynchronous
  receiver-transmitter (UART). There is nothing to wire between them.
- One to eight EasySMU (DC2591A) boards — the source-measure unit (SMU)
  channels. Two is the useful minimum: a curve family needs one channel to
  force the base and one to sweep the collector.
- A 12 V supply on the barrel jack, **in addition to** Universal Serial Bus
  (USB) power. The analog stage needs the barrel supply; USB alone brings the
  digital side up and leaves every measurement wrong.

  > **Warning: never use a 24 V supply with an EasySMU fitted.** The UNO R4
  > WiFi accepts up to 24 V, but it passes its input straight to every
  > EasySMU, whose LTC3265 has an absolute maximum of **18 V** (16 V
  > operating). 24 V will damage the boards. See
  > [supply voltage](docs/host-compatibility-2026-12-18.md#supply-voltage).
- A device under test (DUT), and some way to hold it.

**On the workstation**

- `arduino-cli`, with the two cores at the versions continuous integration
  (CI) builds against, in `.github/workflows/ci.yml`:

  ```
  arduino-cli core install esp32:esp32@3.3.12 arduino:renesas_uno@1.6.0
  ```

  The host refuses at compile time to build on an ESP32 core older than
  3.3.12.
- Two libraries for the host, in the Arduino libraries folder
  (`$(arduino-cli config get directories.user)/libraries`):
  - **Arduino_HTTP_HTML**, which provides `<HtmlTpl.h>`, tag `v0.11.0`:
    <https://github.com/NoahChristian/Arduino_HTTP_HTML>
  - **ESP_UNO_R4**, version 0.3.0, commit `00945b62f2759ceab85b548aa9a08759c96431b4`:
    <https://github.com/vshymanskyy/ESP_UNO_R4>

  ```
  cd "$(arduino-cli config get directories.user)/libraries"
  git clone --branch v0.11.0 https://github.com/NoahChristian/Arduino_HTTP_HTML.git
  git clone https://github.com/vshymanskyy/ESP_UNO_R4.git
  git -C ESP_UNO_R4 checkout 00945b62f2759ceab85b548aa9a08759c96431b4
  ```
- Python 3 with `pyserial` (`pip install pyserial`).
- Optionally MATLAB, if you would rather drive runs from there than from
  Python. Both clients exist and are kept in step.

**There are no prebuilt images.** Each host image has its board's token digest
compiled in (see [the token](#the-application-programming-interface-token)),
so an image built for one board refuses every gated route on another. Build
from source with the versions above.

---

## Hooking up the boards

### The bus

The SMU boards share one Inter-Integrated Circuit (I2C) bus with the RA4M1 —
the `SDA` and `SCL` pins of the UNO R4 WiFi, which is the half of the board
that owns the bus, the EasySMU driver and every calibration record. The ESP32-S3
never touches I2C.

> **Not recorded in this repository:** the harness itself — which connector,
> what cable, where the pull-up resistors live on your stack. It is a bench
> fact nobody wrote down, and it should be, next time the stack is apart.

### Slots, and why a slot is not an array index

Each board carries an LTC4316 address translator that takes the exclusive or
(XOR) of every address with a mask set by a 3-way dual in-line package (DIP)
switch.
**That switch is read only at power-on.** A board whose switch moved while
powered still answers at its old slot, which is why the firmware treats a slot
as the board's identity and never as a position in an array.

Set every board to a different slot before powering up. Two boards on the same
slot alias. Two calibrated boards there read as `rec` 2 (corrupt), which the
firmware refuses; a calibrated board and a blank one go unseen, which is
listed under *Rough edges* in [`docs/open-items.md`](docs/open-items.md).

In the table below, a digital-to-analog converter (DAC) sets the output, two
analog-to-digital converters (ADCs) read voltage and current,
and the electrically erasable programmable read-only memory (EEPROM) holds that
board's calibration.

| Slot | DIP mask | DAC | V ADC | I ADC | EEPROM |
|---|---|---|---|---|---|
| 0 | `0x01` | `0x11` | `0x14` | `0x15` | `0x51` |
| 1 | `0x09` | `0x19` | `0x1C` | `0x1D` | `0x59` |
| 2 | `0x11` | `0x01` | `0x04` | `0x05` | `0x41` |
| 3 | `0x19` | `0x09` | `0x0C` | `0x0D` | `0x49` |
| 4 | `0x21` | `0x31` | `0x34` | `0x35` | `0x71` |
| 5 | `0x29` | `0x39` | `0x3C` | `0x3D` | `0x79` |
| 6 | `0x31` | `0x21` | `0x24` | `0x25` | `0x61` |
| 7 | `0x39` | `0x29` | `0x2C` | `0x2D` | `0x69` |

The full derivation is in the header of [`shared/smuio.h`](shared/smuio.h),
including the one trap: **mask bit 0 is set in every mask, so the voltage
converter lands on the even address and current on the odd one.** Reading those
the other way round produces plausible curves that are wrong.

### Check the bus before trusting it

```
arduino-cli compile --fqbn "$(cat FQBN_RA4M1)" --library shared \
    --output-dir build/probe ra4m1/ra4m1_probe
arduino-cli upload  --fqbn "$(cat FQBN_RA4M1)" -p COMx \
    --input-dir build/probe ra4m1/ra4m1_probe
python tools/capture.py COMx docs/probe-<date>.txt
python tools/probe_parse.py --port COMx --json docs/probe-<date>.json
```

`ra4m1_probe` is read-only — it never writes a DAC register, so it is safe with
a DUT connected. A healthy two-board stack scans as `0x11 0x19 0x51 0x59 0x72
0x7A`; the last two are the LTC2655 global-sync addresses for slots 0 and 1 and
confirm the slot identification independently of the triplet probe.

### Connecting the device

One channel per terminal you want to control. For a bipolar junction transistor
(BJT) in common emitter: one channel to the base, one to the collector, emitter
to the channels' common.

**Confirm the pinout of the actual part, from its own datasheet.** This bench
has already published a worked example of getting it wrong:
[`docs/device-orientation-2026-11-21.md`](docs/device-orientation-2026-11-21.md)
records a 2N2222 with its two outer legs exchanged. Nothing looked wrong — the
base-emitter junction still forward-biased at a sane 0.614 V and passed about
55 µA — until beta was computed and the base current ran *backwards*. 2N2222
parts ship in both E-B-C and C-B-E orderings depending on manufacturer, so
reading the package outline is not enough.

**A disabled output is not an open circuit.** It pulls to about +2.77 V through
about 48 kΩ, so about 58 µA into a node at 0 V, which across a junction is a
bias nobody asked for. That is why the diode class returns through a second
channel held at 0 V rather than to ground, and why the word "safe" never
appears for a merely disabled output.

---

## Building both halves

**`--library shared` is mandatory on every compile.** The sketches include
`<smucal.h>` and `<orderpolicy.h>`, and `arduino-cli` copies the sketch to a
build directory, so a relative include out of the sketch folder does not
resolve. Without the flag the build fails loudly, which is the right failure.

The two fully-qualified board names live in files so they cannot drift between
a script and a shell:

```
cat FQBN_ESP32     # esp32:esp32:esp32s3:...,PartitionScheme=default_8MB,...
cat FQBN_RA4M1     # arduino:renesas_uno:unor4wifi
```

`PartitionScheme=default_8MB` is **mandatory** on the host. The bare board name
loses the over-the-air (OTA) partitions entirely, and the failure is not
obvious — the image builds and runs, and only the update path is gone.

| Sketch | What it is |
|---|---|
| `esp32/esp32_host` | the web host, sequencer, gates and run storage |
| `ra4m1/ra4m1_io` | the I/O coprocessor: I2C, calibration, the link verbs |
| `ra4m1/ra4m1_selftest` | pure logic on the real chip; touches no hardware |
| `ra4m1/ra4m1_probe` | read-only bring-up probe; never writes a DAC |
| `ra4m1/ra4m1_bringup`, `ra4m1_i2cmap`, `ra4m1_enabletest` | one-question sketches |

```
arduino-cli compile --fqbn "$(cat FQBN_RA4M1)" --library shared \
    --output-dir build/io ra4m1/ra4m1_io

arduino-cli compile --fqbn "$(cat FQBN_ESP32)" --library shared \
    --output-dir build/host esp32/esp32_host
```

When a `-D` flag is eventually needed, put every one of them in a **single**
`compiler.cpp.extra_flags` string: a second `--build-property` with the same key
silently replaces the first.

### The web asset generator is vendored in this repository

`esp32/esp32_host/web/*` is compiled to the `page_*.h` and `asset_*.h` headers
by `tools/mkhtml.py`, a vendored copy of the generator that ships with the
HtmlTpl library. `tools/flashhost.py` runs it before every compile, because
`arduino-cli` has no pre-build hook; it uses this repository's copy first and
falls back to the library's, whose path it resolves from
`arduino-cli config get directories.user`. To run it by hand, from
`esp32/esp32_host`:

```
python ../../tools/mkhtml.py --src web --out . \
    --registry ct_vars.h --budget 49152 [--check]
```

> **2026-11-24 — the tool is now vendored, so that path resolves here.**
> `tools/mkhtml.py` and `tools/webtpl.py` are byte-identical copies of the
> library's, taken so a clone builds without a second checkout and so a
> template-specification change is taken up deliberately. `flashhost.py`
> prefers the repository's copy and falls back to the library's — that order
> is deliberate, since a vendored copy that never runs carries the cost of a
> second copy and gives none of the reproducibility. Hashes and the refresh
> procedure: [`tools/vendored.md`](tools/vendored.md). **Copy them; never edit
> them here.** The paragraph below is why.

**Each generated header's banner reads `Regenerate: python tools/mkhtml.py`,
which until 2026-11-24 was the library's path, not this repository's.** Read as
a path into this tree it was an invitation to go write the tool — which is a
76 kB program, so what gets written instead is a plausible 400-line imitation
of it. That happened here, and the imitation's output differed from the real
tool's in exactly one byte per compressed stream: Python's `zlib` stamps the
gzip operating system field `0x0a`, New Technology File System, where the real
tool writes `0xff` (unknown). The entity tag (ETag) could not catch it, because
the ETag hashes the **source**, not the compressed bytes. `--check` catches it,
which is the reason to run `--check` rather than to compare sizes and conclude.

---

## The first flash, over USB

Both halves need one cable visit. Everything after that is over the air.

### The I/O coprocessor

Ordinary Arduino upload, no jumper:

```
arduino-cli upload --fqbn "$(cat FQBN_RA4M1)" -p COMx \
    --input-dir build/io ra4m1/ra4m1_io
```

You can drive and verify this half on its own, with no host firmware flashed at
all — it speaks the same link protocol on its USB console that it speaks to the
host:

```
python tools/slavetalk.py COMx "?" "B?" "C? 0" "C? 1" "R 3"
```

A group read here takes roughly 400 ms, because it is a discard pass, a
conversion and a collect pass; `esp32/esp32_host/link.h` budgets about 470 ms
for the same three steps when it sizes the link's staleness timeout. The
153 ms in [`ARCHITECTURE.md`](ARCHITECTURE.md) and
[`docs/README.md`](docs/README.md) is a Phase 0 group read without the discard
pass.

### The web host

**Once per workstation, make the token seed:**

```
python tools/mkapitoken.py --new-seed
```

It writes 32 random bytes to `tools/.apiseed`, which is gitignored, and
refuses if the file exists. Keep it: every board flashed from this workstation
derives its token from it, and a new seed would lock out every board already
flashed. `flashhost.py` stops before touching the board if there is no seed.

**Use `tools/flashhost.py`. Do not assemble the steps by hand.**

```
python tools/flashhost.py --dry-run          # print the steps, change nothing
python tools/flashhost.py                    # find the port, do everything
python tools/flashhost.py --port COMx
```

It finds esptool in the ESP32 core on Windows, macOS and Linux, or on the
path. `--dry-run` needs no board: it says when no board is in download mode,
then prints the steps a real run would take.

The board must already be in **download mode, with the ESP32 download jumper
fitted**, and the script refuses otherwise. That check is not a formality:
download mode enumerates as Espressif `303A:1001` while the board's normal
identity is Arduino `2341:1002`, so seeing `2341:1002` means the jumper is not
contacting and an image pushed at that moment is aimed at the wrong target.

The reason this is a script and not a list of commands is that the steps have a
required order which is invisible from outside:

1. **Read the media access control (MAC) address.** A board with no firmware
   has no status endpoint to ask, and download mode is the one place it can be
   read directly.
2. **Generate `api_token.h` for that MAC.**
3. **Only then compile.** The token digest and the MAC fingerprint are compiled
   *into* the image. An image built before step 2 carries the all-zero example
   digest, every gated route refuses — and because `/api/ota/confirm` is itself
   gated, an OTA of the fixed image cannot be confirmed either, so the revert
   puts the broken one back. Getting this order wrong costs a jumper visit,
   which is the one step that needs hands on the board.
4. **Regenerate and check the web assets**, because `arduino-cli` has no
   pre-build hook and a stale page is flashed silently otherwise.
5. **Upload.**

### The application programming interface token

The token is what gates every route that can change something. It is derived,
not stored — a hash-based message authentication code (HMAC) over the board's
own address:

```
token = base64url( HMAC-SHA256(seed, mac[6]) )[0:24]
```

`tools/flashhost.py` calls `tools/mkapitoken.py` for you; call it directly only
to re-derive a token for a board you already flashed:

```
python tools/mkapitoken.py --mac AA:BB:CC:11:22:33 \
    --out esp32/esp32_host/api_token.h
```

**When the page is asking for the token and you do not have it to hand**, that
is not the command — it rewrites the header as a side effect of printing a
string already built into the running image. Use:

```
python tools/mkapitoken.py --print-only --host curvetracer.local
```

It reads the board's MAC from `/api/wifi`, derives the token, checks it against
the digest in the `api_token.h` the image was built from — so a stale seed says
so here rather than looking like the page rejecting a correctly typed token —
and **writes nothing at all**.

`tools/otapush.py` needs no token on its command line for the same reason: it
derives one the same way, and a token on a command line is in the history of
every shell that ran it. **Neither tool stores the token, and neither should
you.** The friction of re-deriving it is deliberate and is cheaper than the
plaintext copy that friction otherwise produces.

Three rules this arrangement exists to enforce:

- **The seed stays on the workstation.** It is read from `tools/.apiseed`
  (gitignored) or `CT_API_SEED` in the environment, and is never written into
  the generated header, never printed and never committed.
- **The image carries only the Secure Hash Algorithm (SHA) SHA-256 digest of
  the token**, so reading one unit's flash
  yields neither a fleet nor even that unit's own token, while the firmware can
  still hash what arrived and compare.
- **The token is printed once, to the terminal, and nowhere else.** Paste it
  into the **Token Admin** page and press Save. It is not written to a file,
  because a file holding the live token beside the repository is the thing
  the whole arrangement avoids.

**The Token Admin page keeps the token in a cookie on that browser**, for a
year, so it is entered once rather than on every page. It is a stored
plaintext copy, which the rules above otherwise avoid, so the page has
**Forget** and says to use it on a shared workstation. The cookie is
`SameSite=Strict`, and the page script reads it and puts the token in each
request's body as before: the board does not authenticate by the cookie.
**Check against the board** posts it to `POST /api/token/check`, which answers
200 or 403 and does nothing else. A token an earlier image remembered in the
browser's local storage is moved into the cookie the first time any page
loads.

### Putting it on your network

The image carries no WiFi credentials. **A freshly flashed board has no
network to join, so it brings up a setup access point (AP) of its own**, and
it stays up until the board joins a network.

1. **Take the AP's name and passphrase from `flashhost.py`'s output.** It
   prints three lines after writing the token:

   ```
     API token:        <24 characters>
     setup AP name:    curvetracer-xxxxxx
     setup AP pass:    <12 hex digits>
   ```

   The name ends in the last three octets of the board's MAC address. The
   passphrase is derived from the token, so nothing extra is stored. If that
   output is gone, print all three again, writing nothing:

   ```
   python tools/mkapitoken.py --print-only --mac <the MAC flashhost.py printed>
   ```
2. **Join `curvetracer-xxxxxx`** from a phone or computer, with that
   passphrase. It is Wi-Fi Protected Access 2 (WPA2).
3. **Open <http://192.168.4.1/>.** While the board is in its setup state, the
   home page is the WiFi form.
4. **Enter your network's name and passphrase, and the API token**, and press
   **Save and join**. The token is what authorizes the change; reaching the
   AP is not enough.
5. **Rejoin your own network.** The board is then at
   <http://curvetracer.local/>. If your network does not resolve `.local`
   names, the board's address is in your router's list of clients.

If the board cannot join, a wrong passphrase for example, the AP comes back
by itself after about 20 seconds and the form can be used again. To move the
board to another network later, use the **WiFi** page over the normal
connection.

---

## Calibration

A board fresh from the factory has a **blank** EEPROM — all 256 bytes read
`0xFF` on both boards here — so calibration is created, not read. Until a
record is written, readings use the reference firmware's *typical* constants
and carry that reference's own gain and offset error.

```
cp cal/example.json cal/<unit_id>.json      then fill in what you measured
python tools/writecal.py COMx <slot> --board cal/<unit_id>.json              dry run
python tools/writecal.py COMx <slot> --board cal/<unit_id>.json --commit
python tools/writecal.py --host curvetracer.local <slot> --board cal/<unit_id>.json --commit
```

**The constants come from a file per board, and `writecal.py` refuses to run
without one.** `cal/example.json` lists the fields, all null. Copy it to
`cal/<unit_id>.json`, pick a `unit_id` for that board, and fill in only what
you measured on it; leave the rest null and they stay typical. Board files
are gitignored, because they describe one physical board and must not travel
to another with a clone. The file is strict: an unknown field is refused as a
likely misspelling, and the pairs that come from one fit are written together
or not at all.

**The slot has to agree with the file.** `writecal.py` reads both copies of
the slot's record first. It refuses to write if one is another unit's record,
or anything that is neither blank nor a record of this firmware's, such as a
factory calibration, which the new record would replace. `--replace` writes
anyway, after the backup is saved.

**Dry run is the default and `--commit` is required**, because the cal EEPROM
is the one thing on a board that cannot be regenerated from anything else on
this bench. The prior contents are saved to `--backup-dir` before the first
write and the run aborts if they cannot be — that backup is the only copy that
will ever exist of what was there. The board keeps no history of its own, so
those `docs/eeprom-slot<N>-prior-<date-time>.capture.json` files are the
history.

**`--host` needs no cable.** It sends the same lines through the host's
`POST /api/cal/cmd` relay, with the token derived the way `tools/otapush.py`
derives it. The relay passes five commands only (`?`, `C?`, `B?`, `G`, `W`)
and is refused while a run, the supply or a waveform holds the outputs.
After a write, `writecal.py` sends `B?` so the RA4M1 reloads the new record.

Only the fields the board file gives are written; everything else stays
typical with its provenance bit clear.
**The provenance bitmap is the whole reason this is honest**: partial
calibration that cannot be told from full calibration is worse than none,
because the first person to trust it has no way to know which half to doubt.
Every run's `meta.json` carries the bitmap. What this bench's two boards
carry, as of 2026-12-19:

- **Both slots:** source offset and gain (2026-11-21), and the current
  reading's offset and voltage slope, refitted 2026-12-18 and 2026-12-19
  from a 10 kΩ, 0.01 % sweep across ±12 V.
- **Both slots:** each converter's die temperature code at 298 K, from two
  cold starts against a thermometer, and the reference's uncertainty.
- **Slot 0 only:** the calibration temperature. **Slot 1 only:** the source
  current limit, and the voltage reading's offset.
- **Neither:** the voltage reading's gain (the whole gain error sits in the
  source gain, flagged `SMU_PROV_GAIN_LUMPED`), the current reading's gain,
  and the sink limit.

Details and the measured residuals:
[`docs/calibration-2026-11-21.md`](docs/calibration-2026-11-21.md) and
[`docs/bench-2026-12-18.md`](docs/bench-2026-12-18.md).

---

## Deploying after the first flash

### The host, over the air

```
python tools/otapush.py <host> [<token>] [--bin build/host/esp32_host.ino.bin]
python tools/otapush.py <host> [<token>] --confirm-only
```

The token is optional because, left out, it is derived from the board's MAC and
the local seed, as described above. There is no default host and no default
token on purpose: both identify one board on one bench, and a committed default
is how a tool carries somebody's address into a repository.

**The push does not confirm the image, and that is the design.** A pushed image
boots unconfirmed and reverts to the previous one unless something posts
`/api/ota/confirm` inside the window. Confirming automatically at the end of a
push would make the revert unreachable — the only image that can be rolled back
is one nobody has yet declared good, and a script that always declares it good
has thrown that away while appearing to use it.

So the push reports the slot, the build id and the remaining window, and stops.
Run `--confirm-only` once the new image has been *seen to do its job*.

If you do not confirm, the board reverts by itself and the fact is counted:

```
GET  /api/ota/slots                        ungated; it is a readback
POST /api/ota/slots?token=&clear=yes       fresh baseline
```

### The I/O coprocessor, over the air

```
python tools/slaveota.py <host> <token> <image.bin>
python tools/slaveota.py <host> <token> --status
```

The host resets the RA4M1 into its read-only memory (ROM) bootloader with two
general-purpose input/output writes, erases from `0x4000` upward and writes the
image in pages. The erase is **ranged**, so Arduino's resident bootloader below
`0x4000` is never in scope, and the ROM bootloader is in silicon and cannot be
erased — which is what makes a failed update retryable over the air rather than
a bench visit. About 82 s for a 74 kB image.

**`{"ok":true}` is not proof that the image runs.** It says bytes were accepted
and written. A chip that boots the *old* image looks identical in the reply, so
to prove a specific image, give it a marker you can read back — the stock trick
here is to change the slave's boot note and read `link.note` off `/api/status`.
Full account: [`docs/slave-ota.md`](docs/slave-ota.md).

### Which firmware is on the board

```
curl -s http://curvetracer.local/api/whoami              the host
curl -s "http://curvetracer.local/api/whoami?dev=slave"  the RA4M1, relayed
```

Ungated. Each half has its own `appid`, so the two independently flashed
images can be told apart. The report conforms to whoami schema 1.0005 or any
later revision of major 1; `?major=<n>` negotiates, and a major the board
cannot emit returns the two preamble lines and stops — a successful read, not
an error. Validate a capture against the specification's own checker:

```
curl -s http://curvetracer.local/api/whoami > report.txt
python <whoami-spec>/tools/whoami_check.py report report.txt
```

Fields worth knowing:

- `image` — which OTA slot is running and whether it is confirmed.
- `reset` — why this boot happened. On the RA4M1, `pin or unknown` is the
  ordinary answer: the part has no flag for a pin reset, and both the OTA path
  and the button reset it that way.
- `previous` (host) — where the last run was when the host went down.
- `slave` (host) — RA4M1 reboots seen since power-up, and whether its outputs
  were armed at the time. The RA4M1 cannot keep that record itself; see
  [`docs/slave-history-2026-11-22.md`](docs/slave-history-2026-11-22.md).

### Which image has been misbehaving

`GET /api/ota/slots` counts, per OTA slot, `boots`, how its runs `ends`, and
`reverts`. An ending is charged to the image that was running, not the one
that booted next — so after a push, the old image carries the `software`
restart, and after a rollback the revert lands on the image that failed to
confirm.

- `ledger_off` should be 0. For the running slot, `boots - 1` should equal the
  sum of `ends`, since its current run has not ended; for the other slot they
  balance exactly. Non-zero means a write was lost, so the counts are a floor.
- `nothing counted yet` is not `0 boots`: that slot has never run under a
  firmware that counts, which is normal for the other slot of a board only
  ever flashed over USB.

`POST /api/ota/slots?token=&clear=yes` starts a fresh baseline.

---

## Running a measurement

### From the web page

Open `http://<host>/` — `curvetracer.local` if multicast Domain Name System
resolution is working on your network. Every page carries the same menu and
header, with the browser's own time and date at the top right (the board
keeps no calendar time):

| Page | Path | What it is |
|---|---|---|
| Home | `/` and `/home` | what do you want to do: trace a diode or a transistor in one click |
| Complex Curve | `/control` | the chart, stored runs, and the Measurement panel |
| Temperature | `/temperature` | latest die temperatures and the two-hour trend |
| DVM (digital voltmeter) | `/dvm` | the live trace: supply, meters, probe, thermometer (`?mode=temp` opens it on the thermometer) |
| Waveform | `/waveform` | the waveform generator |
| Token Admin | `/token` | save, check or forget the API token |
| WiFi | `/wifi` | the network setup form |

`/` is the Home page, or the WiFi form while the board is provisioning.

**Home** asks only what changes from part to part. A diode takes a maximum
forward voltage and a current limit: anode to slot 0, cathode to slot 1,
which holds 0 V as the return, 61 evenly spaced points. A transistor takes
NPN or PNP, a maximum collector voltage, a list of base voltages and a
collector current limit: collector to slot 0, base to slot 1, emitter to the
common, 17 points per curve. A PNP runs from minus the maximum up to 0 V
with the base voltages negated. Every other plan field is sent explicitly,
never left to the server, because an omitted field comes from the saved
defaults, which may hold another class's grid or a cooling rest. The declared
power ceiling is the worst case the limits allow, |V| max times the current
limit, shown beside each button. The run is stored and gated like any other.

Save the token on the Token Admin page once; on the Complex
Curve page the Measurement panel builds a plan, and **Save as defaults** at the
bottom stores the form as the plan every later plan starts from, in
non-volatile storage (NVS), surviving reboots and OTA updates.

```
GET  /api/sweep/defaults                      ungated; it is a readback
POST /api/sweep/defaults?token=               saves the posted plan
POST /api/sweep/defaults?token=&clear=yes     back to compiled
```

One `CtPlan` is stored and **saving merges into it rather than replacing it**,
so saving a diode plan after a thermal one keeps the thermal timings. What the
form can show back is a different question, because the struct has one field
where the page has several boxes — `vce_max` is the family's V_CE maximum, the
thermal class's V_CE on, the linearity top *and* the diode's forward maximum.
Only the saved class's reading of the ambiguous fields is loaded. The names
below are the stored JavaScript Object Notation (JSON) names; three differ
from the route arguments that set them (`kCtPlanArgs` in
`esp32/esp32_host/ctweb.h`): `selflin_ilim_a` is set by `selflin_ilim`,
`ilim_coll_a` by `ilim_c` and `ilim_base_a` by `ilim_b`. The rest are spelled
the same both ways.

- **Exclusive fields** — `base_s`, `step_s`, `relax_s`, `vce_low`,
  `hold_power`, `n_samples`, `noise_v`, `selflin_ilim_a` (argument
  `selflin_ilim`), and the shared grid-shape and thermal-rest boxes — have one
  box each and always load, whatever class is selected.
- **Ambiguous fields** — `vce_min`, `vce_max`, `n_vce`, `ilim_coll_a`
  (argument `ilim_c`), `ilim_base_a` (argument `ilim_b`), `p_max_w`, `vbe` —
  load only for the saved class; the other classes' boxes keep their built-in
  values.

Getting that split wrong is not cosmetic: loading only the active class's
fields once left `base_s=111` in flash while the thermal box showed the
built-in 150, and starting a thermal sweep would have sent 150 and overwritten
a stored value nobody could see.

**Saving does not run the gates**, deliberately: they need the link up and the
inventory read, neither of which is true at boot. A default that would be
refused is refused *by name* at `/api/sweep/dryrun`.

### From a script

```
python tools/runclass.py . curvetracer.local fam.csv \
    mclass=0 vbe=0.60,0.62,0.64,0.655,0.67 \
    vce_min=0 vce_max=8 n_vce=21 vce_sweep=2 vce_break=0.6 vce_n_low=9 \
    ilim_c=0.020 ilim_b=0.002 p_max_w=0.300 cool_per_w_ms=600
```

```matlab
[T, meta, runId] = runclass('.', 'curvetracer.local', 'fam.csv', ...
    'mclass', 0, 'vbe', [0.60 0.62 0.64], 'vce_min', 0, 'vce_max', 8, ...
    'n_vce', 17, 'ilim_c', 0.020, 'ilim_b', 0.002, 'p_max_w', 0.300);
```

Every `k=v` goes to the board untouched, so neither client needs changing when
a plan field is added — the host refuses an argument it does not know with a
`400` naming it, the gates decide whether the plan may run, and the accepted
plan comes back, in summary, as the `plan` object of `GET /api/sweep` and
`/api/status`. The MATLAB version takes name/value pairs and returns the rows
as a table plus the run's `meta`; it needs
`webread`/`webwrite` (R2014b+) and the Java virtual machine for the HMAC, and
no toolboxes. **The two are meant to stay in step:** same arguments, same order
of operations, same output file. Change what one sends and change the other.

Both derive the token from `tools/.apiseed` and the board's own MAC address,
send it **in the request body** rather than the query string — a query string
reaches server logs, shell history and the `Referer` header — and never print
it.

**The run belongs to the board, not the script.** `/api/sweep` returns a
`run_id` and rows land in flash as they are measured, so killing either client
at any point loses nothing: the sweep continues, and the web page or a later
fetch will find it.

A refused plan comes back with the gate's own words rather than a bare status:

```
start refused - HTTP 422: gate=dut_power  why=p_max_w not declared
```

The envelope gate walks every point of every step, so its refusal names the
point rather than the axis:

```
step 0 point 11 commands 13.7500 V, window is -12.5..12.5
```

### The diode class

`mclass=4` is two-terminal I against V — a diode, a light-emitting diode
(LED), a junction, a varistor. **The cathode returns through the second
channel held at 0 V, not to ground**, because a disabled channel pulls to
about 2.76 V. Both channels then measure their own current, so the two must
be equal and opposite; any difference is current going somewhere neither
accounts for.

Use the piecewise grid: the interesting part of the curve is a few tens of
millivolts wide. Past the knee the compliance limit is what sets the current,
so the gate refuses a return limit below the forward one, which would
otherwise make the instrument its own knee.

### The envelope the gates enforce

| Quantity | Accepted |
|---|---|
| V_CE, V_BE | ±12.5 V (measured range; the negative side binds at −12.8 V, so this keeps 300 mV of margin) |
| compliance, either channel | 0.001 .. 0.040 A (self-linearity: at most 0.005 A) |
| `n_vce` | 2 .. 128 (self-linearity: at least 3, for a line fit) |
| settle | ≥ 150 ms — below one conversion no measurement window is clean |

Test the gates without a DUT, or without touching hardware at all:

```
python tools/gateprobe.py <host> <token>
```

Every case goes to `/api/sweep/dryrun`, which runs the same `seqGate()` a real
sweep runs and then stops. Each case names the gate it expects, so a gate that
silently stops firing — because a limit moved, or because the argument got
clamped on the way in — fails this script instead of passing review. The cases
that expect a *pass* are not filler: half of them sit one step inside a boundary
whose other side is a refusal, so together they measure where the edge actually
is rather than asserting that one exists.

---

## Using the supply and the meters

The **Live trace** panel is the thing you reach for before there is a plan:
put a part on the bench, apply something or read something, and watch. Nothing
it records is a run — the ring is in random-access memory (RAM) and is
overwritten continuously — and
it yields to a sweep the instant one arms. A setpoint posted while a sweep runs
returns `409` naming the run that owns the outputs. The ring holds 1024
samples, about 390 s at the measured ~380 ms per live-trace sample; the buffer
length on the page is clamped to that.

Six modes, and the only difference between them is which cards are enabled.

| Mode | Drive card | Return card |
|---|---|---|
| supply, constant voltage | on, at the setpoint | on, at 0 V |
| supply, constant current | on, at a rail past where the device will sit | on, at 0 V |
| probe | on, at the setpoint | off, reading |
| voltmeter | off | off |
| ammeter | on, at 0 V | on, at 0 V |
| thermometer | off | off |

The probe drives one card and only reads the other: a node driven through a
device, watched from its far side, with nothing returning through the second
card. The watching card is not high impedance. Disabled, it pulls toward
2.77 V through about 48 kΩ, so it loads what it watches by about 58 µA at
0 V, and an open watch terminal reads 2.770 V.

The thermometer traces the four converters' own die temperature instead of the
device, in millikelvin from the start of the trace, each converter on its own
scale (298000 mK / R0 per code). The temperature section shows them absolute,
in °C. It enables nothing, so it
is not asked for a voltage **or** for a current limit — a mode that closes no
output has no current to limit, and refusing a request over a field that mode
ignores teaches a rule that is not true.

Either way the panel wants two slots, because both ends of the circuit have to
be defined. A device returning to board ground rather than to a card still
needs the second slot named; it will simply sit at 0 V and read nothing.

### As a power supply

Pick a drive slot, a return slot, a voltage and a current limit, and press
**Start**. Constant voltage and constant current are the same hardware with
the roles swapped, so the panel reports **which loop is in control** rather
than which mode you picked:

- `regulating voltage` — the voltage loop has it and the limit is unreached.
  This is the good case in constant-voltage mode.
- `at the current limit, so V is NOT what was asked for` — the current loop
  took over. The output is wherever the device dragged it.
- `regulating current` — the good case in constant-current mode.
- `sitting at the rail, the set current was never reached` — the device never
  drew enough. Raise the rail past where it will actually sit.

The limit is set about a hundred times more coarsely than current is measured
(0.627 µA per code against 6.5 nA per code), so in constant-current mode set
the current roughly and **believe the readback**, not the field you typed in.
Below 1 mA the limit is uncalibrated and `GATE_ILIM_MIN_A` refuses it.

**The output stays up as long as the host does.** The slave's lease is
refreshed by the host's own polling, so closing the browser does not drop the
output — press **Stop**, or `POST /api/smu/safe`, which works even while a
sweep owns the outputs.

### As a voltmeter

Neither card is enabled; both read the voltage at their own terminal. One card
measures a ground-referenced source, and the difference between the two
measures a floating one.

**It is not a high-impedance input, and the panel does not pretend it is.** A
disabled output here sits at about 2.77 V behind about 48 kΩ, so the
instrument pulls about 58 µA on whatever you connect. This is a ±12 V bench
meter and that is immaterial against what it is pointed at — a rail, a supply
output, a divider, another card. The reading labeled
`loading` is that current, *measured* at the same moment rather than assumed —
a source stiff enough for the voltage to mean anything shows a loading current
near zero, and one that does not is telling you the reading is being bent by
the measurement.

The window is the voltage converter's: roughly −14.8 V to +21.4 V. Outside it
the reading is an overrange sentinel, which is reported and never clipped to a
number.

### As an ammeter

Both cards close at 0 V and the current flows between them, through the
shunts. Both measure, so the two readings must be **equal and opposite** — the
panel shows their sum as `residual`, and anything there is current going
somewhere neither card accounts for: a leakage path, a probe, or a wiring
mistake.

**Arm it, then connect.** The burden closes only onto a node already sitting
at the card's own off state (2.770 ± 0.100 V), so an already-connected source
will be refused by name:

```
slot 0 reads 5.012 V open, not its off state 2.770 +-0.100 V - something
stiff is holding it, and an ammeter across that reads the current limit,
not the source. Arm first, then connect.
```

That is not a safety interlock — the hardware bounds the current itself, with
the limits written before the enable — it is a meaning check. A card sitting
in its own current limit reports the limit, not the source. For the same
reason, set the limit **above** the current you expect; if the reading lands
within 5% of it, or the burden is pulled more than 50 mV off 0 V, the panel
says the card is regulating rather than measuring and the number is not a
measurement.

Sequence: start the ammeter with nothing connected, watch the state line go
from *reading the open terminals before closing the burden* to *burden closed
at 0 V*, then connect the source.

### Checking all of it, including the refusal

```
python tools/metercheck.py <host> <token>              nothing connected
python tools/metercheck.py <host> <token> --stiff 0    a source on slot 0
```

Unlike [`gateprobe.py`](tools/gateprobe.py) this one **touches hardware** —
the ammeter phase is the burden actually closing — so run the first form with
nothing connected. It releases the outputs on every exit path, a refusal and a
Ctrl-C included.

The first form proves the admitting half and prints the disabled-output
voltage and the loading current while it is there, which is
[phase 0](docs/phase0-2026-11-21.md) question 4 measured in passing. It
**cannot** exercise the refusal, and it says so rather than reporting a clean
sweep of a gate it never fired: no passive reading separates an open terminal
from a stiff source at the same voltage, so something has to hold the node.
Connect anything away from 2.77 V to one card — a cell, a bench supply, the
3V3 pin — and the `--stiff` form passes only if the commit is refused and the
message names that slot.

The admission window comes from the board, as `off_state_v` and
`off_state_tol_v` on `/api/monitor`, so retuning the threshold cannot leave
the script checking an old copy of it and reporting a pass.

### As a waveform generator

One card plays a repeating waveform on its output while the other is held at
0 V as the return, as in the supply. The RA4M1 generates it
(`ra4m1/ra4m1_io/wavegen.h`); the host starts and stops it
(`esp32/esp32_host/wave.h`). **Nothing is measured while it runs**: a
converter read holds the bus for about 160 ms, which would stall the wave.

`POST /api/wave` with the token and:

| Field | Meaning |
|---|---|
| `on` | 1 starts, 0 stops |
| `slot`, `ret` | the driven card, and the card held at 0 V (default: the other) |
| `shape` | `sine`, `triangle`, `square`, `exp` or `ramp` |
| `freq` | 0.01 to 3800 Hz |
| `amp` | peak volts, at most 12.5 |
| `mode` | `uni`: 0 to `amp`; `bi`: −`amp` to +`amp` |
| `ilim` | 0.001 to 0.040 A, both cards |
| `tau` | `exp` only: the time constant in half-periods, default 0.2 |

`GET /api/wave` reports the settings and the generator's own count: writes,
writes per second over the last second, and failed writes.

- **Every shape starts at its low point.** `exp` is a resistor-capacitor
  node driven by a square wave, in its steady state, stretched to fill the
  span.
- **A hardware timer sets the pace.** Each tick computes one point and
  starts its write, a four-byte write to the digital-to-analog converter
  (DAC) that takes up to about 130 us while a wave runs (the bus at 400 kHz
  with its clock-low time in spec, then back to 100 kHz). The tick is at
  least 130 us, so at most about 7,690 points a second. Nothing the RA4M1's
  main loop does reaches the output's timing; before the timer, the loop
  held the output flat for up to about 390 us at a time between bursts of
  writes.
- **From 9 Hz up, every cycle has a whole number of points.** The tick is
  stretched, by less than a factor of two, to fit: a 1 kHz sine gets 7
  points a cycle on a 143 us tick. So every cycle is drawn from the same
  points. Below 9 Hz the tick is 130 us and there are too many points a
  period for where they fall to show. **The top frequency is 3,800 Hz**,
  two points a cycle; above that a cycle cannot hold two. A fast wave is
  still coarse: 7 points a cycle is about 2 effective bits.
- **A held level costs nothing.** A tick whose point equals the last skips
  its write. Measured 2026-12-20: a 1 kHz sine wrote 6,000 times a second,
  6 a cycle, because the two points either side of its peak are equal; an
  8 Hz ±12.5 V triangle wrote 7,692, every tick, with none skipped for a
  write still running.
- **Every point is computed at the moment it is written**, not looked up, so
  a slow wave steps one DAC code at a time and keeps the converter's
  resolution. That holds while the steepest slope moves less than one code
  (0.686 mV) per write: about 0.84 Hz for a ±1 V sine, 0.17 Hz at ±5 V,
  0.07 Hz at ±12.5 V. The page's frequency hint says which side of that
  line a setting is on.
- **Above that line a scope shows a staircase**, and that is the waveform,
  not a fault: the output stage follows each step and holds it until the
  next write, one tick later: 143 us at 1 kHz. Firmware cannot add points,
  because the bus is already at the parts' rated 400 kHz. A smooth fast wave
  needs an analog low-pass filter between the output and the load, with its
  corner between the wave and the write rate: one resistor-capacitor stage
  at about 2 kHz loses about 1 dB at 1 kHz and cuts the steps to about a
  fifth. Its series resistor also drops voltage under load, which matters
  only for a measurement taken through it.
- **Replies to the host never stop the wave.** The board core's serial write
  waits for its last character to leave, about 87 us each at 115,200 baud,
  and before the timer the loop that waited was the loop that wrote the
  points: every reply held the wave flat for about 2 ms, seen on a scope
  2026-12-19. While a
  wave runs, replies go into a ring and are handed to the UART driver, which
  sends them from its interrupt (`ra4m1/ra4m1_io/linktx.h`). **The driver
  does not refuse a new transfer while one is still sending**: the core
  builds it with parameter checking off, and its busy check is part of that.
  So the ring waits for the driver's own count of unsent bytes to reach
  zero. Before that check, a reply followed closely by another lost
  everything past the 16 bytes in the transmit buffer, newline included.
- **The status line carries the timing counters**: the longest time between
  two ticks since the last report, which is the timer's jitter (115 to
  125 us, measured on the earlier tick of at least 110 us and not
  re-measured since the tick went to 130 us); how many ticks found the
  previous write still running, so skipped their point; and the characters
  sent and lines received during the wave. `GET /api/wave` gives them as `gen.gap_max_us`, `gen.gaps`,
  `gen.tx_bytes` and `gen.rx_lines`, and the page shows the first two.
- **A failed write is retried at the next tick**, and the output holds the
  old level one tick longer. Each failure sends a note, at most one per
  50 ms, with the code tried, the code on the DAC and the transfer's length.
  The cause is open; see `docs/open-items.md`.
- **The current limit still works, unseen.** It is hardware and stays set,
  so a short is limited; but with no readback, a clipped point is invisible.
- **While a wave runs**, sweeps, the live trace and the calibration relay are
  refused, the temperature sampler stands down, and the RA4M1 refuses any
  command that would use the bus. Safe-all, the host going quiet, a dropped
  link and 20 failed writes in a row each stop it and take the outputs safe.

---

## Getting the results off the board

Runs live on LittleFS in the ESP32-S3's own flash — the `spiffs` partition,
1.5 MB — as `/runs/<id>/meta.json`, `/runs/<id>/points.csv` and
`/runs/<id>/steps.json`.

```
GET /api/runs
GET /api/run/meta?id=<n>              the run's meta.json
GET /api/run?id=<n>&fmt=csv           the run's points.csv
GET /api/run?fmt=json&id=<n>          both record shapes, one form
GET /api/run/steps?id=<n>             the step list that actually ran
GET /api/run/temp?id=<n>              the run's temperature anchors
GET /api/temp                         the idle trend ring, newest last
```

The last two are different records and should not be conflated. `/api/temp` is
a **free-running ring** sampled about once a minute whenever no sweep is
running, for watching a bench warm up; `/api/run/temp` is a **run's own
anchors**, on a 30 s clock while that run executed. The sampler deliberately
stands down during a sweep, because the sweep owns the link and its
temperatures belong in its record rather than in a ring that outlives it.

`tools/runclass.py` already writes the comma-separated values (CSV) file for
the run it started. To read one afterwards, use
[`tools/rowreader.py`](tools/rowreader.py) — it reads **either** record shape,
and **which shape a file is comes from its header, never from a column count**:
both were 17 columns wide for two cards with different orders. Since
2026-12-18 each card also has `c<N>_r` and `c<N>_r_sd`, resistance and its
noise spread, at the end of the row, so a two-card run is 21 wide; the
record version did not change, because the columns before them kept their
places.

**Record versions.** Every `meta.json` opens with what it is:

```json
{"schema":{"record":4,"dut":"diode","dut_ver":1}, "run_id":84, ...}
```

- **No `schema` key means record 0** — the fixed-width transistor-shaped CSV
  written before 2026-11-22.
- **From record 3**, columns are named by card (`c1_v`, `c0_i`, …) and
  `meta.json` carries a `bind` table saying each card's role.
  `/api/run?fmt=json` reshapes every version into one `ch:[{card,vcmd,v,i}]`
  form.
- **Record 4** added `steps.json`, the step list that actually ran. On a step
  where nothing sweeps, `idx` is the row's position within that step. A 404
  from `/api/run/steps` on an older run reads `record predates version 4`.
- **`temp.csv`** holds the run's temperature anchors on a 30 s clock, plus the
  first point, and a final one taken after the last point, timed steps
  included. Converter temperatures are stored **as codes**; a ratio of codes
  is already a temperature ratio, and each converter's code at 298 K makes
  one absolute: T = 298 K × code / R0. `meta.json` carries each card's R0
  pair as `tdie_v` and `tdie_i` (runs recorded after 2026-12-20; for older
  runs, `GET /api/temp` gives the current ones as `r0`). The RA4M1's die and
  reference codes end every row (`mcu_tcode`, `mcu_refcode`, `mcu_cal125`,
  `mcu_ok`), and convert as T = 125 + (1.4930 × `mcu_tcode` /
  `mcu_refcode` − 3.3 × `mcu_cal125` / 4096) / −0.00365, the reference
  being this board's, from its cold start. A 404 means never sampled, which
  is normal for a short run. A missing anchor never fails a run.
- **`meta.json`** carries, per card, the calibration constants in use, the
  record's state (`rec`: 0 blank, 1 real, 2 corrupt, 3 unread) and its
  `unit_id`.

Format reasoning:
[`docs/architecture-channels-and-steps.md`](docs/architecture-channels-and-steps.md).

Reduce a curve family:

```
python tools/reduce_family.py docs/<capture>.csv 4.0
```

The positional argument is the V_CE at which beta is taken. `--vce-active`
(default 0.4 V, the firmware's own `vce_low`) sets the floor below which rows
are excluded from the base-current span, and the tool says how many rows that
dropped.

### Deleting runs

`RUNSTORE_KEEP_RUNS` is **12**, rotated oldest-first by id when a run starts —
so **every run you start rotates the oldest one out**, and a scripted test loop
will quietly evict real data. The control page shows how many runs are held and
how much of the partition they use, with a **Delete** button for the run on
screen and **Erase all runs** beside the storage line.

```
POST /api/run/delete?id=<n>&confirm=yes&token=
POST /api/runs/erase?confirm=yes&token=
```

Both are token-gated and need an explicit confirm. Erase-all skips a run in
progress rather than refusing the whole call, and says how many it left.

---

## Verifying without hardware

```
arduino-cli compile --fqbn "$(cat FQBN_RA4M1)" --library shared \
    --output-dir build/selftest ra4m1/ra4m1_selftest
arduino-cli upload  --fqbn "$(cat FQBN_RA4M1)" -p COMx \
    --input-dir build/selftest ra4m1/ra4m1_selftest
python tools/capture.py COMx docs/selftest-<date>.capture.txt
```

`ra4m1_selftest` exercises the pure logic of `shared/` on the real chip and
touches no I2C, so the SMU boards can be unplugged. It runs on reset and
re-runs when sent any byte. It is how the shipping C in `shared/` gets tested
on the chip it ships on; a Python reimplementation would test the
reimplementation.

The host's sequencer, link and run storage are tested on a personal computer
(PC) instead: `tests/host/build.sh` compiles the real `sweep.cpp`, `link.cpp`
and `runstore.cpp` with g++ against small stand-ins for the Arduino core,
drives them with a fake RA4M1, and checks each run's verdict and its stored
files. It needs g++ with C++17 - on this workstation, the Windows Subsystem for
Linux (WSL) - and continuous integration runs it on every push.

```
bash tests/host/build.sh              # every test; ends "N test(s), 0 failed"
bash tests/host/build.sh -k lease     # only tests whose name contains "lease"
```

**Pass criterion is the last line reading `# RESULT pass`, not a case count.**
The committed capture ends `# 79 case(s), 0 failure(s)`, but that capture was
taken two commits before the version 2 calibration record added cases to it, so
79 is historical. The run prints its own total; read it from the run.

Other checks that need nothing but the workstation:

```
cd tools && python test_probe_parse.py      # the probe interpreter's own tests
python tools/whoami_vendor_check.py         # 0 identical, 1 drifted, 2 NOT CHECKED
python tools/acrocheck.py                   # abbreviations defined in acronyms.md
python tools/acrocheck.py --selftest        # both directions; prints its own total
python tools/planargcheck.py                # the three plan-argument lists agree
python tools/planargcheck.py --selftest     # 6 planted differences, all refused
python tools/vendorcheck.py                 # vendored generator matches vendored.md
```

`acrocheck.py`, `planargcheck.py` and `vendorcheck.py` run from this clone's
pre-commit hook with `--staged`. The hook is not tracked, so a fresh clone
has the checkers and no gate; each script's opening comment carries the lines
to add. Continuous integration (CI), in `.github/workflows/ci.yml`, runs the
repository checks above, `mkhtml.py --check` and a build of every sketch on
every push to `main`; it does not run the secrets or spelling gates, which
live on the workstation.

**`whoami_vendor_check.py` exit 2 is not a pass** — it means no reference
checkout was found and nothing was compared. A runner that reports that as
green is the false-clean failure this bench keeps paying for.

---

## When something is wrong

| Symptom | Where to look |
|---|---|
| Upload aimed at the wrong chip | The board enumerates `2341:1002` normally and `303A:1001` in download mode. `flashhost.py` refuses on the wrong one; check the ESP32 download jumper is contacting. |
| Every gated route refuses after a flash | The image was compiled before `api_token.h` was generated, so it carries the all-zero digest. Re-run `flashhost.py` in full — and note `/api/ota/confirm` is gated too, so this cannot be fixed over the air. |
| A board is missing from `/api/smu`, or a slot shows `rec` 2 | Two boards on the same DIP slot alias; two calibrated boards read as a record that fails its cyclic redundancy check (CRC, `rec` 2), and that slot will not enable. Check `unit_id` against the board. The switch is read only at power-on, so change it and power-cycle; a moved switch on a live board changes nothing. |
| `r` is null, or `c<N>_r` is empty | The current is under 0.5 µA, too small to divide by, so no resistance is reported. `r_sd` is noise only; a calibration gain error moves `r` without widening it. See `esp32/esp32_host/ctres.h`. |
| Curves look plausible but beta is wrong, or the base current runs backwards | Check the DUT pinout against its datasheet, not its outline. See `docs/device-orientation-2026-11-21.md`. |
| A converter stops acknowledging and does not recover | A readout that starts and does not finish leaves the part with no conversion running, after which it answers not acknowledged (NAK) forever and waiting cannot clear it. `smuAdcRecover()` exists for this; the original symptom has not been reproduced to confirm the match. |
| Rows carry `clamp=1` | The channel hit its compliance limit and the output sagged below what was commanded. The limit is setting the current, not the device. |
| A self-linearity run (`mclass=3`) is `invalid` | An output sat in its current limit, so the two outputs are not tied to each other alone. Jumper slot 0's red jack to slot 1's red jack, nothing to either black; the cards already share ground. `why` gives the count of limited rows. |
| An absolute °C or °C/W figure looks suspect | It probably is. The two temperature coefficients are placeholders in `tools/tempco.py` and carry at least 10% systematic error. Time constants come from the shape of a curve and are unaffected. |
| A stale web page after an edit under `web/` | `arduino-cli` has no pre-build hook. Run `mkhtml.py --check`, or let `flashhost.py` do it. |
