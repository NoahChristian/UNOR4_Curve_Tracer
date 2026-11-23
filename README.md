# CurveTracer

A web-driven multi-channel source-measure instrument on one Arduino UNO R4 WiFi,
driving two or more EasySMU (DC2591A) boards over I2C.

Transistor curve families, op-amp open-loop DC gain and PSRR, low-frequency
noise, and DUT converter linearity — from one measurement engine, slowly, with
stated limits on what the hardware can honestly claim.

## Why a precise I/V system, rather than a curve tracer

A curve tracer answers one question: what current flows at this bias. A precise
I/V system that can also *step* a bias and *watch what follows* answers a much
larger class, because the second question is the one linear systems theory is
built around.

**Linear systems theory is the same formalism everywhere it shows up — impulse
response, step response, relaxation to baseline — which is exactly why
neuroscience, dielectrics, calorimetry and this transistor all borrow it. And
it is domain-neutral in a useful way: it does not smuggle in an assumption
about mechanism.**

That neutrality is practical, not decorative. Naming the phases of a thermal
measurement "heating" and "cooling" on this bench made two different time
constants feel unremarkable — they sounded like two different processes.
Calling them the response to a step and the relaxation afterwards makes it
plain they are one system under two drive conditions, so a discrepancy becomes
something that demands an explanation instead of something a label absorbs.
The vocabulary caught an error the arithmetic had not.

What it asks of the instrument is a known stimulus, a response sampled at known
instants, and a baseline taken before the step rather than after it. Those are
the properties this design spends its effort on, and they are what turn a curve
tracer into something that can measure a thermal impedance, a settling time, or
a relaxation spectrum with the same engine that draws a family.

### Precision and accuracy buy different things, and the difference is not pedantic

**Precision is what makes a response measurable. Accuracy is what makes it
comparable — across domains, across operators, across instruments.** A
measurement can have either without the other, and most of this project's
results currently have the first and not the second.

The split falls cleanly along the formalism. **Time constants come from the
SHAPE of a curve, so every scale error cancels**: a 10% error in the current
scale does not move where an exponential bends. They are limited by resolution
and by the time base, both of which are good here — a thermal relaxation on
this bench fits to 13 m°C over 210 points, and its slow constant agrees within
3% with the same system measured under the opposite drive condition.

**Absolute figures are a different matter**, because they depend on every scale
factor between the quantity and the number. A junction-to-ambient thermal
resistance in °C/W rests on the current scale, the voltage scale, and the
coefficient that converts current into temperature. On this bench the first two
are partly calibrated and the third is a textbook figure never measured on the
device under test — so the thermal resistance moved 101 → 106 → 126 °C/W as the
method improved, while the conversion factor underneath it never changed.

The practical rule that follows: **report shapes and ratios freely; report
absolutes with their calibration state attached.** The v2 record's provenance
bitmap exists for exactly this, naming which constants were measured on the
unit and which are carried-over typicals, so a number is never separated from
how much it can be trusted.

Its limits follow from the same frame. One conversion is 150 ms, so any
process faster than that is outside the window entirely — no averaging, no
cleverness and no fitting recovers it, because the information was never
sampled. See `docs/` for what that has cost in practice.

## State

**Phase 0.** The read-only probe sketch and its off-board interpreter exist.
Nothing writes a DAC yet. No measurement has been taken on this bench, so every
number in `ARCHITECTURE.md` is from a vendor document, from the reference
firmware, or derived arithmetic — each labeled.

## Hardware

An EasySMU channel is a ±12 V / 40 mA voltage source with independently
programmable source and sink current limits, plus two 24-bit converters reading
its output voltage and current. Up to eight boards stack on one I2C bus via an
LTC4316 address translator, whose DIP switch is **read only at power-on** — a
switch moved while powered still answers at its old slot.

Measured against what it costs: about 2.16 µV of voltage resolution and 6.54 nA
of current resolution, with a 685 µV source step. The measurement path is roughly
318× finer than the source path, and that asymmetry drives the whole design.

## Repository layout

```
shared/smucal.h      THE single definition of cal and every code<->SI transform
shared/orderpolicy.h ctVisitIndex(); sweep point ordering, pure arithmetic
ra4m1/ra4m1_probe/   Phase 0 probe. READ ONLY - never writes a DAC.
ra4m1/ra4m1_selftest/  Pure-logic tests. Touches NO hardware.
ra4m1/ra4m1_io/      [later] the I/O coprocessor: I2C, cal, link verbs
esp32/esp32_host/    [later] web host, sequencer, run storage
tools/capture.py     Triggers a report and captures it
tools/probe_parse.py Interprets the probe's output; unpacks the cal EEPROM
tools/reduce_probe.py  Reduces a parsed capture to engineering units
tools/test_probe_parse.py  38 cases, no hardware required
docs/                measured results, raw captures kept beside the fits
```

`shared/` is compiled into both chips. **Never copy a file out of it** — two
copies of a transform that must agree is a failure mode already paid for on this
bench.

## Build

**`--library shared` is mandatory** on every compile. The sketches include
`<smucal.h>` and `<orderpolicy.h>`, and arduino-cli copies the sketch to a build
directory, so a relative include out of the sketch folder does not resolve.
Without the flag the build fails loudly, which is the right failure.

```
arduino-cli compile --fqbn "$(cat FQBN_RA4M1)" --library shared \
    --output-dir build/probe ra4m1/ra4m1_probe
arduino-cli upload  --fqbn "$(cat FQBN_RA4M1)" -p <PORT> \
    --input-dir build/probe ra4m1/ra4m1_probe
```

When a `-D` flag is eventually needed, put every one of them in a **single**
`compiler.cpp.extra_flags` string: a second `--build-property` with the same key
silently replaces the first.

### The web asset generator does not live in this repository

`esp32/esp32_host/web/*` is compiled to the `page_*.h` and `asset_*.h` headers
by `mkhtml.py`, which ships with the **HtmlTpl library** this firmware already
depends on for `<HtmlTplPort.h>`. `tools/flashhost.py` resolves its path from
`arduino-cli config get directories.user` and runs it before every compile,
because arduino-cli has no pre-build hook. To run it by hand, from
`esp32/esp32_host`:

```
python <libraries>/<htmltpl>/tools/mkhtml.py --src web --out . \
    --registry ct_vars.h [--check]
```

**Each generated header's banner reads `Regenerate: python tools/mkhtml.py`,
and that path is the library's, not this repository's.** Read as a path into
this tree it is an invitation to go write the tool — which is a 76 kB program,
so what gets written instead is a plausible 400-line imitation of it. That
happened here, and the imitation's output differed from the real tool's in
exactly one byte per compressed stream: Python's `zlib` stamps the gzip OS
field `0x0a` (NTFS) where the real tool writes `0xff` (unknown). The ETag could
not catch it, because the ETag hashes the **source**, not the compressed bytes;
`--check` catches it, which is the reason to run `--check` rather than to
compare sizes and conclude.

## Identity — `GET /api/whoami`

The board answers *what am I holding* without being probed for it:

```
schema     1.0005
speaks     1
appid      curvetracer fw slave1
project    CurveTracer
board      arduino/esp32/esp32s3
built      Nov 22 2026 13:19:54
uptime     0d 00:00:05
attest     none
hostname   curvetracer
image      app0 (unconfirmed, reverts on its own)
reset      software
previous   last seen in http, sweep phase 0 at point 0 of run 0, up 0 s
slave      no reboots seen since this host powered up
special    2 note.operator
...
```

Conforms to **whoami schema 1.0005** or any later revision of major 1.
`?major=<n>` negotiates; a major this board cannot emit returns the two
preamble lines and stops, which is a successful read rather than an error.

### Both halves answer

This instrument is two processors with two independently flashed images that
must agree about one link protocol, so each has its own identity and its own
`appid` token. The RA4M1 answers `W?` on the link or on its USB console, and
the host relays it:

```
GET /api/whoami?dev=slave

appid      curvetracer-io fw ioreset1
board      arduino/renesas_uno/unor4wifi (RA4M1)
slots      2
slotmask   0x03
outputs    safe
lease      10000 ms
reset      pin or unknown
```

Those middle four are things **only that half knows** — it owns the I2C bus,
the calibration records and every code/SI conversion. The host cannot answer
them about the slave without asking.

`reset` comes from `RSTSR0`/`RSTSR1` and carries five causes the ESP32 has no
equivalent for — RAM parity, RAM ECC, bus slave and master errors, and
stack-pointer error. `pin or unknown` is the honest answer for a pin reset,
which this part has no flag for and which is the common case: both the OTA path
and the board's button reset it that way.

**The slave has no `previous` field, and the host has a `slave` field instead.**
That asymmetry is measured, not an oversight: every reset on the RA4M1 runs the
resident bootloader at `0x0000` first, and it owns the low SRAM a retained
record needs, so that half can say why it restarted but never how its last run
ended. The host survives those resets and already detects every one of them, so
it keeps the record:

```
slave      3 reboot(s) seen; last after 412 s up, outputs ARMED 0x01, host near point 1844 of run 54
```

`outputs` there is the slave's own `e` echo rather than what the host
commanded, because a reset does not reach the SMU boards — their DACs hold, so
a slave that went while outputs were live left a DUT biased with nobody
watching. Full reasoning and the three checks that established it:
[`docs/slave-history-2026-11-22.md`](docs/slave-history-2026-11-22.md).

**It matters most now that the RA4M1 can be reflashed over the air** (see
[`docs/slave-ota.md`](docs/slave-ota.md)): "which I/O firmware is actually on
there" stopped being answerable by remembering what you last uploaded.

The host **relays verbatim and does not re-render**. A relay that reformats a
report is a second emitter whose conformance nobody checks. It is cached from
discovery rather than fetched per request, because a request-time fetch means
a synchronous wait inside an HTTP handler for a reply whose format has no
terminator; discovery already runs at boot and on every detected slave
reboot, which are exactly the moments the answer can change.

`shared/whoami_core.{c,h}` is compiled into **both** images — the same rule
`smucal.h` follows, for the same reason.

**Ungated, deliberately.** Identity is a *claim* — anything that can answer on
this port can make it — so there is nothing in the report to protect, and
requiring a token to find out what a board is defeats the point of asking.
Nothing in it may ever carry a secret; `attest` is `none` and that is honest.

**The core is vendored, not depended on.** `shared/whoami_core.{c,h}` are
byte-identical copies of the reference emitter and are not edited here;
`esp32/esp32_host/whoami.cpp` and `ra4m1/ra4m1_io/iowhoami.h` supply only
their own board's values. A build that needed a
neighboring checkout would break for anyone who has only this repository, and
would silently change what this firmware compiles whenever the neighbor was
edited. The copy is kept honest by comparison rather than by intention:

```
python tools/whoami_vendor_check.py      # 0 identical, 1 drifted, 2 NOT CHECKED
```

Exit **2 is not a pass** — it means no reference checkout was found and
nothing was compared. A runner that reports that as green is the false-clean
failure this bench keeps paying for.

**Every value is assembled once, at boot.** A report is a format operation
over bytes already in RAM: no flash read, no partition walk, no hashing on the
request path. That rule is not local taste — the format was implemented three
times by hand elsewhere before a shared core existed, and all three
independently put I/O on the request path, one of them a 31 KB flash CRC on
every call to an ungated endpoint. The bug was not in any of the three; it was
in there being three.

Validate a capture against the specification's own checker, which is the only
check that is about the device rather than about the source:

```
curl -s http://curvetracer.local/api/whoami > report.txt
python <whoami-spec>/tools/whoami_check.py report report.txt
```

## Where runs are stored, and erasing them

LittleFS on the ESP32-S3's own flash — the `spiffs` partition, **1.5 MB** — as
`/runs/<id>/meta.json` and `/runs/<id>/points.csv`. Not an SD card, and not on
the RA4M1, which stores nothing but each board's cal in its 24LC025.

Every `meta.json` opens with what it is, so a reader can decide whether it can
read the rest before it starts:

```json
{"schema":{"record":1,"dut":"diode","dut_ver":1}, "run_id":70, ...}
```

From **record 3**, `points.csv` names one column group per bound card instead
of four fixed transistor-named ones, and `meta.json` carries the `bind` table
that says what each card was:

```
seq,curve,visit,idx,t_ms,c1_vcmd,c1_v,c1_i,c1_vcode,c1_icode,
                         c0_vcmd,c0_v,c0_i,c0_vcode,c0_icode,skew_ms,clamp

"bind":[{"card":1,"role":"return","ilim_a":0.02},
        {"card":0,"role":"drive","ilim_a":0.001}]
```

Columns are named by **card**, not position, so they join straight to `bind`.
Use [`tools/rowreader.py`](tools/rowreader.py) to read either shape — a
column *count* cannot tell them apart, since both are 17 wide for two cards
and the orders differ. `/api/run?fmt=json` reshapes both into one
`ch:[{card,vcmd,v,i}]` form, so the chart never branches on a version.

`record` is the meta/CSV format; `dut` and `dut_ver` are the device package,
and the two move independently. **A record with no `schema` key is version
0** — the fixed-width transistor-shaped CSV written before 2026-11-22 — so
absence needs no heuristic. Reasoning, and where this is going, in
[`docs/architecture-channels-and-steps.md`](docs/architecture-channels-and-steps.md).

`RUNSTORE_KEEP_RUNS` is **12**, rotated oldest-first by id when a run starts.
The control page shows how many runs are held and how much of the partition
they use, with a **Delete** button for the run on screen and **Erase all
runs** beside the storage line. Both are token-gated and need an explicit
confirm; erase-all skips a run in progress rather than refusing the whole
call, and says how many it left.

```
POST /api/run/delete?id=<n>&confirm=yes&token=
POST /api/runs/erase?confirm=yes&token=
```

## Live trace — a setpoint and a rolling buffer

`GET/POST /api/monitor`, and a chart above the measurement form. Apply a
setpoint, watch V and I against time in a RAM ring (1024 samples, about 390 s
at the measured ~380 ms per sample), with the buffer length in seconds
adjustable and clamped to what the ring holds at the current rate.

**Nothing it records is a run.** The ring is never written to flash. A trace
with no plan behind it has no gates, no declared power ceiling, no ordering
policy and no anchors, so storing it beside real runs would put a file in
`/runs` that looks like a measurement and is not.

**It yields to the sequencer, checked every pass.** A sweep owns the outputs
from ARM to DONE; starting one stands the monitor down and drops its setpoint,
and a setpoint posted while a sweep runs returns `409` naming the owning run.

**Two modes, one circuit, and the only difference is which loop is in
control.** A current source is a voltage source whose feedback servos the
output until the sensed current matches a setpoint, which is exactly what the
LT1970A's limit does — so force-I is real current forcing, not an
approximation of it. Force V parks the voltage loop in control with the limit
unreached; force I parks the voltage at a rail past where the DUT will sit so
the current loop takes control and regulates at the limit.

What needs reporting is **which loop won**, and `limited_by` says so for both
modes without inverting: `force V, limited_by current` means the voltage is
not what was asked for (the compliance case, and the bad one), while `force I,
limited_by current` means the current is (the good one). `force I, limited_by
voltage` means the DUT never drew enough, the output is still at the rail, and
the set current was never delivered.

The one place this hardware really is weaker at forcing current than voltage
is **resolution, not the loop**: the limit DAC is ~0.627 µA/code and is not
trusted below 1 mA (hence `GATE_ILIM_MIN_A`), while current is *measured* at
6.5 nA/code. Force coarse, measure fine — and believe the measurement.

## Diode class — `mclass=4`

Two-terminal I against V: a diode, an LED, a junction, a varistor. The curve
class with the family removed, so it needs no new engine — one V axis, current
as the result, and it inherits the ordering policy and the piecewise grid.
That grid matters more here than on a transistor family, because the
interesting part of the curve is a few tens of millivolts wide.

**The cathode returns through the second channel held at 0 V, not to ground.**
A disabled channel on this hardware is not open — it pulls to about 2.76 V
through roughly 50 kΩ, which across a junction is a bias nobody asked for. An
enabled channel at 0 V is a stiff, known return, and it buys a check: both
channels measure their own current, so the two must be equal and opposite.
Any difference is current going somewhere neither one accounts for.

Past the knee the compliance limit is the only thing setting the current — at
60 mV per decade, 120 mV too far asks for a hundred times as much — so the
gate refuses a return limit below the forward one, which would otherwise make
the instrument its own knee.

## Saving the sweep settings

**Save as defaults** at the bottom of the Measurement panel stores the form as
the plan every later plan starts from, in NVS, surviving reboots and OTA
updates. **Restore built-in defaults** puts the compiled values back.

```
GET  /api/sweep/defaults                      ungated; it is a readback
POST /api/sweep/defaults?token=               saves the posted plan
POST /api/sweep/defaults?token=&clear=yes     back to compiled
```

It works by making `seqPlanDefaults()` return the saved plan, so everything
that builds one inherits it — the web form, a dry run, `tools/runclass.py` —
without any of them knowing this exists.

**One `CtPlan` is stored, and saving MERGES into it rather than replacing
it.** `ctPlanFromArgs()` starts from the current defaults and overlays only
the fields that were posted, so saving a diode plan after a thermal one keeps
the thermal timings — measured: `base_s` stayed at 111 across a diode save.

What the form can show back is a different question, because the struct has
one field where the page has several boxes:

- **Exclusive fields** — `base_s`, `step_s`, `relax_s`, `vce_low`,
  `hold_power`, `n_samples`, `noise_v`, `selflin_ilim_a`, and the shared
  grid-shape and thermal-rest boxes — have exactly one box each, so they are
  always loaded whatever class is selected.
- **Ambiguous fields** — `vce_min`, `vce_max`, `n_vce`, `ilim_coll_a`,
  `ilim_base_a`, `p_max_w`, `vbe` — do not. `vce_max` is the family's V_CE
  max, the thermal class's V_CE on, the linearity top *and* the diode's
  forward max: four boxes, one struct field. Only the saved class's reading
  of them is loaded; the rest keep their built-in values.

Getting that split wrong is not cosmetic. Loading only the active class's
fields left `base_s=111` in flash while the thermal box showed the built-in
150 — and starting a thermal sweep would then have sent 150 and overwritten a
stored value nobody could see.

**Saving does not run the gates, deliberately.** They need the link up and the
inventory read, neither of which is true at boot. A default that would be
refused is refused *by name* at `/api/sweep/dryrun`, where the reply can say
which gate and why — better than being quietly rejected here with neither.

The record is guarded by a magic, a CRC32 and `sizeof(CtPlan)`. **The size is
the version:** add a field and the stored record stops matching, so the
compiled defaults come back rather than the new field reading as whatever
those bytes happened to be.

## Driving a run from a script

Two tools, deliberately mirroring each other — same arguments, same order of
operations, same output file. Change what one sends and change the other.

```
python tools/runclass.py . curvetracer.local fam.csv \
    mclass=0 vbe=0.60,0.62,0.64 vce_min=0 vce_max=8 n_vce=17 \
    ilim_c=0.020 ilim_b=0.002 p_max_w=0.300
```

```matlab
[T, meta, runId] = runclass('.', 'curvetracer.local', 'fam.csv', ...
    'mclass', 0, 'vbe', [0.60 0.62 0.64], 'vce_min', 0, 'vce_max', 8, ...
    'n_vce', 17, 'ilim_c', 0.020, 'ilim_b', 0.002, 'p_max_w', 0.300);
```

The MATLAB version takes name/value pairs rather than `k=v` strings and
returns the rows as a **table** plus the run's `meta` — a numeric vector for a
list field such as `vbe` becomes the comma text the board parses. It needs
`webread`/`webwrite` (R2014b+) and the JVM for the HMAC; no toolboxes.

Both derive the API token from `tools/.apiseed` and the board's own MAC, send
it **in the request body** rather than the query string (a query string
reaches server logs, shell history and the `Referer` header), and never print
it.

**The run belongs to the board, not the script.** `/api/sweep` returns a
`run_id` and rows land in flash as they are measured, so killing either tool
at any point loses nothing — the sweep continues and the web page or a later
fetch will find it.

A refused plan comes back with the gate's own words rather than a bare status:

```
start refused - HTTP 422: gate=dut_power  why=p_max_w not declared
```

**Every run you start rotates the oldest one out** once `RUNSTORE_KEEP_RUNS`
is reached. Scripted runs are runs; a test loop will quietly evict real data.

## Self-test, no hardware

`ra4m1/ra4m1_selftest` exercises the pure logic of `shared/` on the real chip
and touches no I2C — the SMU boards can be unplugged. It runs on reset and
re-runs when sent any byte. There is **no host C compiler on this machine**, so
this is how the shipping C gets tested; a Python reimplementation would test the
reimplementation.

```
arduino-cli compile --fqbn "$(cat FQBN_RA4M1)" --library shared \
    --output-dir build/selftest ra4m1/ra4m1_selftest
arduino-cli upload  --fqbn "$(cat FQBN_RA4M1)" -p <PORT> \
    --input-dir build/selftest ra4m1/ra4m1_selftest
python tools/capture.py <PORT>
```

Pass criterion: the last line reads `# RESULT pass`. Currently **79 cases, 0
failures**, of which 6 are negative cases that exist only to show the
calibration self-check still rejects a scrambled record.

The probe prints to USB serial at 115200 and stops. To interpret it:

```
python tools/probe_parse.py --port <PORT> --json docs/probe-<date>.json
python tools/probe_parse.py capture.txt
```

Run the interpreter's own tests from inside `tools/` (it imports its sibling
module, so the directory matters):

```
cd tools && python test_probe_parse.py
```

## What Phase 0 is for

Five questions, each of which either confirms a load-bearing assumption or
changes the design. None is skippable.

1. **Does either calibration region in the boards' EEPROMs carry the key?** If
   the factory region is populated, most calibration work disappears — the boards
   already know their own constants. The probe dumps all 256 bytes raw and
   `probe_parse.py` unpacks and checks them.
2. **Does the group read work?** One flush pass across every converter then one
   collect pass should cost ~310 ms regardless of channel count. If it does not,
   the fallback is per-channel pairs at ~2.3× the time with ~400 ms of
   inter-channel skew, and the cross-coupling compensation across channels stops
   being sound. This is the load-bearing assumption of the sequencer design.
3. **Where does the voltage ADC tap, relative to the 10 Ω shunt?** The demo
   manual puts the sense divider at "the output of the LT1970A", which reads as
   the amplifier side — before the shunt. If so there is `I × 10 Ω` of series
   error between measured and DUT voltage: **200 mV at 20 mA**, the same order as
   a saturated transistor's V<sub>CE</sub>. There is no remote sense on this
   board. Resolve by measurement, not by reading.
4. **What does a disabled output actually do?** It is not open — roughly 2.76 V
   through 50 kΩ. The real numbers decide whether a channel can be used as a
   voltmeter at all, and whether a relay DUT disconnect is needed before
   attaching anything worth protecting.
5. **What is the noise floor, and the converter die temperature?** Four later
   gates compute against the floor; until it is measured each reports PENDING
   rather than a plausible number.

## To do

- Everything after Phase 0. The probe is the only working artifact.
- Resolve question 3 above before trusting any curve.
- Measure the disabled-output pull before attaching a DUT worth protecting.

## Rough edges

- The probe's `Wire.endTransmission(false)` repeated-start path mirrors the
  reference driver's single-transaction read, but has not yet been confirmed on
  this core. If reads time out, that is the first thing to check.
- `ADC_TIMEOUT_MS` is 400 — generous against a ~150 ms conversion, chosen to
  avoid a false timeout rather than from a measurement.
- Slot presence is inferred from the EEPROM or DAC answering, because a
  converter mid-conversion NAKs and so one absent ping is not proof of an absent
  part.
- Nothing yet verifies that a board's DIP switch matches the slot the firmware
  believes it is addressing. Two boards set to the same slot would alias.

## License

Not yet chosen. The plan is for this to be open from the start rather than on
condition of funding, so this needs deciding before the first push to a remote.
