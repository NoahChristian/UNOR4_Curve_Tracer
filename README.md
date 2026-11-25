# CurveTracer

A web-driven multi-channel source-measure instrument using the (no longer in
production) Linear Tech (later Analog Devices) EasySMU (DC2591A) board over the
Inter-Integrated Circuit (I2C) bus. Takes 1-8 boards and runs them as an
embedded source-measure unit (SMU) "engine" to run curves on passive and active
devices. The units are slow but fairly precise.

Transistor curve families, op-amp open-loop direct current (DC) gain and
power-supply rejection ratio (PSRR), low-frequency noise, temperature effects,
and device under test (DUT) converter linearity — from one measurement engine,
slowly, with stated limits on what the hardware can honestly claim. This can
also be applied to sensors (environmental, chemical, biological, etc).

Every abbreviation is expanded the first time this file uses it. The full list,
and the checker that holds the documentation to it, are in
[`acronyms.md`](acronyms.md).

## Sample output from a measured family

A BD139 in common emitter, five V_BE steps, 21 V_CE points per curve on a
piecewise grid — dense below 0.6 V so the saturation knee is sampled, coarse
above it. Run 85 on this bench, 105 rows, verdict `clean`, 55 s, record 4.

![I_C against V_CE, five curves by V_BE](docs/curvefamily-bd139-run85.png)

**That is the instrument's own chart, not a drawing of it** — the control page
renders the stored run as inline Scalable Vector Graphics (SVG) with no
charting library, and this is a
capture of that. So the figure cannot disagree with the firmware: it *is* the
firmware's output.

Dragging a box over the first few hundred millivolts zooms the chart, and the
axis relabels itself to mV. That is the saturation knee, which is the part a
piecewise grid exists to sample:

![the saturation knee, V_CE in millivolts](docs/curvefamily-bd139-run85-knee.png)

Reduced, from the capture committed beside the figures:

```
python tools/reduce_family.py \
    docs/curvefamily-bd139-knee-record4-2026-11-23.capture.csv 4.0

curve vbe_cmd  vce       ic_mA     beta     ib_uA span (active)    clamped
0     0.6000   4.3013    0.73202   128.3        5.62 ..     5.81   0
1     0.6200   4.3012    1.65545   132.5       12.37 ..    12.58   0
2     0.6400   4.3011    3.68633   137.0       26.53 ..    27.20   0
3     0.6550   4.3010    6.79502   140.8       47.25 ..    49.17   0
4     0.6700   4.3009    12.45412  144.1       82.72 ..    89.27   0

30 of 105 row(s) below V_CE = 0.400 V excluded from the span; beta is a
single point and is not affected.
```

and reproducible end to end:

```
python tools/runclass.py . curvetracer.local fam.csv \
    mclass=0 vbe=0.60,0.62,0.64,0.655,0.67 \
    vce_min=0 vce_max=8 n_vce=21 vce_sweep=2 vce_break=0.6 vce_n_low=9 \
    ilim_c=0.020 ilim_b=0.002 p_max_w=0.300 cool_per_w_ms=600
```

Three things in it are instrument behavior rather than device behavior:

- **The curves start below zero**, and that is real. At V_CE = 0 the collector
  sits below the base, the collector junction conducts, and current runs *out*
  of the collector terminal. A tracer that clipped the axis at zero would hide
  it.
- **Beta rises monotonically with V_BE**, 128.3 → 144.1 at V_CE ≈ 4 V. The
  shape is what this instrument is good for; the absolute values carry their
  calibration state in `meta.json`'s provenance bitmap, and the `clamped`
  column being 0 across the board is what says no row is the compliance limit
  rather than the device.
- **`cool_per_w_ms=600`** is a *power-scaled rest* between points: the instrument
  waits proportionally longer after the points that dissipated more, which is
  what keeps the top curve from carrying its own heating into the next one. There are still some artifacts here - the bumps in the line are from self-heating, but they are randomized in sample order to mitigate this. If it was a linear sweep, they would have an upslope.

## This acts more like an SMU than a curve tracer

A traditional curve tracer was originally an analog system that drove waveforms into devices, whether they were vacuum tubes, transistors, etc. They are mostly phased out - kept alive in university settings and isolated production (a recent video from Texas Instruments has one spotlit in the background, for example).
An SMU can run as a curve tracer but has more programmability - and more complexity. The cost can be very high as well. Many low-cost surrogates such as a Digilent have limited resolution, they need a resistor to limit current (which also limits accuracy) and need the resistor to be chosen based on the power needed. This board solves the latter, and is a much simpler/lower cost system than a dedicated SMU. 

**Linear systems theory is the same formalism everywhere it shows up — impulse
response, step response, relaxation to baseline — which is exactly why
neuroscience, dielectrics, calorimetry and a transistor all follow it. It is domain-neutral in a useful way: it does not smuggle in an assumption
about mechanism.**

Calling a response to a step and the relaxation afterwards makes it
plain they are one system under two drive conditions. The generic curve
tracer can measure a thermal impedance, a settling time, or
a relaxation spectrum with the same engine that draws a family.

### Precision and accuracy buy different things, and the difference is not pedantic

**Precision is what makes a response repeatable. Accuracy is what makes it
comparable — across domains, across operators, across instruments.** A
measurement can have either without the other, and most of this project's
results currently have the first and not the second. The shortfall here is a
stable reference (which is reasonably stable on the board) and a calibration
standard. Calibration as a mechanism with date and traceability are put into
each SMU board in their electrically erasable programmable read-only memory
(EEPROM).

For some measurements the shape, and not the absolutely accurate value, are important. **Time constants come from the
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

**A running instrument.** Both halves are written and flashed, both update over
the air, and of the five measurement classes **four have run on real devices**:

| Class | `mclass` | Run on hardware |
|---|---|---|
| Curve family — I_C against V_CE, one curve per V_BE | 0 | yes, BD139 and 2N2222 |
| Thermal — I_C against time through a power step | 1 | yes, BD139 |
| Noise — the instrument's own floor, or a DUT's | 2 | yes, 1024 samples |
| Self-linearity — two channels against each other | 3 | **dry run only**; needs the two outputs tied together, and a DUT is wired |
| Diode — I against V, two terminals | 4 | yes |

Both boards carry calibration in their own EEPROMs with a provenance bitmap
saying which constants were measured and which are still carried-over typicals.
Runs are stored on flash at **record version 4**. The sequencer builds a step
list from the plan and executes that, so the engine does not branch on the
measurement class at all.

What is *not* done is listed under [To do](#to-do) and
[Rough edges](#rough-edges).

### The scan parameters should not move the scan measurements and conclusions

[`curvefamily-bd139-record4-2026-11-23.capture.csv`](docs/curvefamily-bd139-record4-2026-11-23.capture.csv)
is run 84: the same device six minutes earlier, the same five V_BE steps, the
same compliance and rest, differing only in an evenly spaced 17-point grid
instead of the piecewise 21. Beta comes back **129.0 / 132.4 / 137.0 / 140.2 /
143.8** against run 85's **128.3 / 132.5 / 137.0 / 140.8 / 144.1** — agreement
inside 0.5% on every curve, with no drift between two runs minutes apart.

The `ib_uA span` column agrees too — run 84's curve 4 reads `84.34 .. 91.99`
µA against run 85's `82.72 .. 89.27`. **It did not, until the reduction was
fixed.** `reduce_family.py` used to drop the first point of each curve to
exclude the saturation corner, which is exactly right on an even grid where
one point is in saturation and wrong on a piecewise grid, where nine are:
run 85's curve 4 read `82.18 .. 240.48` µA, the 240 being a saturation base
current reported as though it were an active-region one.

It now excludes by voltage rather than by count, below `--vce-active`
(default 0.4 V, the firmware's own `vce_low`), and says how many rows it
dropped. Checked against all 15 committed family captures: **8 are unchanged
and 7 move**, and the 7 are exactly those with more than one point below the
knee — the piecewise runs, the warped-grid run, the dedicated knee family, and
the 7-curve run whose clamped top curves sag under 0.4 V.

## Hardware

An EasySMU channel is a ±12 V / 40 mA voltage source with independently
programmable source and sink current limits, plus two 24-bit converters reading
its output voltage and current. Up to eight boards stack on one I2C bus via an
LTC4316 address translator, whose dual in-line package (DIP) switch is **read
only at power-on** — a switch moved while powered still answers at its old slot.

Measured against what it costs: about 2.16 µV of voltage resolution and 6.54 nA
of current resolution, with a 685 µV source step. The measurement path is roughly
318× finer than the source path, and that asymmetry drives the whole design.

## Details — how to actually do it

This README is the summary. Everything operational lives in
[`Details.md`](Details.md): what you need, hooking up the boards and setting
their slots, building both halves, the first flash over Universal Serial Bus
(USB) and why its step order matters, the application programming interface
(API) token, calibration, deploying over the air afterwards,
running a measurement from the page or from a script, using the instrument as
a supply or as a meter, getting the results off the board, the checks that
need no hardware, and a troubleshooting table.

## Repository layout

```
shared/              compiled into BOTH chips; never copy a file out of it
  smucal.h           THE single definition of cal and every code<->SI transform
  smucalrec.h        the v2 EEPROM record: layout, CRC, provenance bitmap
  smuio.h            the LTC2655/LTC2485/24LC025 driver and the group read
  orderpolicy.h      ctVisitIndex(); sweep point ordering, pure arithmetic
  whoami_core.{c,h}  vendored identity emitter, byte-identical to the reference

ra4m1/ra4m1_io/      the I/O coprocessor: owns I2C, cal, and the link verbs
  ioreset.h          why this half restarted, from RSTSR0/RSTSR1
  iowhoami.h         its own identity, separate from the host's
ra4m1/ra4m1_selftest/  pure-logic tests on the real chip. Touches NO hardware.
ra4m1/ra4m1_probe/   read-only bring-up probe. Never writes a DAC.
ra4m1/ra4m1_bringup/ ra4m1_i2cmap/ ra4m1_enabletest/   one-question sketches

esp32/esp32_host/    web host, sequencer, gates, run storage
  sweep.{h,cpp}      CtPlan, CtStepList, the phase machine, the three gate tiers
  runstore.{h,cpp}   LittleFS run directories, CSV append, rotation
  link.{h,cpp}       the link protocol; group reads, SI in and codes back
  ctweb.h            the HTTP routes
  monitor.h          the live trace: supply or meter, a RAM ring, never a run
  dietemp.h          this chip's own die temperature; a weak, honest proxy
  thermlog.h         the temperature trend: a slow ring, six sensors, two units
  otaweb.{h,cpp}     push OTA for this chip, with the automatic revert
  slaveota.h         push OTA for the RA4M1, through this chip
  slotstat.{h,cpp}   per-OTA-slot reset counts, in NVS
  health.h           why the last reboot happened and what was running
  whoami.{h,cpp}     this board's values for the identity report
  web/               the pages, compiled to asset_*.h and page_*.h

tools/               the workstation side; nothing here is required to measure
  flashhost.py       USB flash of the host, with the token generated for it
  otapush.py         push an image over the air; does NOT confirm it
  slaveota.py slavetalk.py   update and talk to the RA4M1
  runclass.py runclass.m     drive a run from Python or MATLAB
  rowreader.py       reads EITHER row format; the one reader every tool uses
  reduce_*.py fit*.py        reductions and fits, one per result in docs/
  probe_parse.py test_probe_parse.py   the probe's interpreter, and its tests
  writecal.py offstatefit.py tempco.py   calibration
docs/                measured results, raw captures kept beside the fits
```

`shared/` is compiled into both chips. **Never copy a file out of it** — two
copies of a transform that must agree is a failure mode already paid for on this
bench.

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
special    2 slot.resets
app0 (running): 1 boot, 0 ended
app1: 1 boot, 1 ended (1 software)
```

Conforms to **whoami schema 1.0005** or any later revision of major 1.
`?major=<n>` negotiates; a major this board cannot emit returns the two
preamble lines and stops, which is a successful read rather than an error.

### Both halves answer

This instrument is two processors with two independently flashed images that
must agree about one link protocol, so each has its own identity and its own
`appid` token. The RA4M1 answers `W?` on the link or on its Universal Serial
Bus (USB) console, and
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
the calibration records and every conversion between raw codes and the
International System of Units (SI). The host cannot answer
them about the slave without asking.

`reset` comes from `RSTSR0`/`RSTSR1` and carries five causes the ESP32 has no
equivalent for — random-access memory (RAM) parity, RAM error-correcting code
(ECC), bus slave and master errors, and stack-pointer error. `pin or unknown`
is the honest answer for a pin reset, which this part has no flag for and which
is the common case: both the over-the-air (OTA) path
and the board's button reset it that way.

**The slave has no `previous` field, and the host has a `slave` field instead.**
That asymmetry is measured, not an oversight: every reset on the RA4M1 runs the
resident bootloader at `0x0000` first, and it owns the low static
random-access memory (SRAM) a retained
record needs, so that half can say why it restarted but never how its last run
ended. The host survives those resets and already detects every one of them, so
it keeps the record:

```
slave      3 reboot(s) seen; last after 412 s up, outputs ARMED 0x01, host near point 1844 of run 54
```

`outputs` there is the slave's own `e` echo rather than what the host
commanded, because a reset does not reach the SMU boards — their
digital-to-analog converters (DACs) hold, so
a slave that went while outputs were live left a DUT biased with nobody
watching. Full reasoning and the three checks that established it:
[`docs/slave-history-2026-11-22.md`](docs/slave-history-2026-11-22.md).

**It matters most now that the RA4M1 can be reflashed over the air** (see
[`docs/slave-ota.md`](docs/slave-ota.md)): "which I/O firmware is actually on
there" stopped being answerable by remembering what you last uploaded.

The host **relays verbatim and does not re-render**. A relay that reformats a
report is a second emitter whose conformance nobody checks. It is cached from
discovery rather than fetched per request, because a request-time fetch means
a synchronous wait inside a Hypertext Transfer Protocol (HTTP) handler for a
reply whose format has no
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
independently put I/O on the request path, one of them a 31 KB flash cyclic
redundancy check (CRC) on
every call to an ungated endpoint. The bug was not in any of the three; it was
in there being three.

Validate a capture against the specification's own checker, which is the only
check that is about the device rather than about the source:

```
curl -s http://curvetracer.local/api/whoami > report.txt
python <whoami-spec>/tools/whoami_check.py report report.txt
```

## Which image has been misbehaving — per-slot reset counts

The automatic revert above asks one question — did this image confirm itself
inside the window — and nothing could answer the question after that: **has the
image I just flashed been restarting more than the one it replaced?** `reset`
says why this boot happened and `previous` says where the last run was, but
both describe a single boot, and an image that panics every forty minutes looks
identical to a healthy one in every report taken between the panics.

So each app partition carries its own counters, in non-volatile storage (NVS):

```
GET  /api/ota/slots                        ungated; it is a readback
POST /api/ota/slots?token=&clear=yes       fresh baseline
```

```json
{"running":"app0","slots":[
  {"slot":"app0","subtype":16,"running":true,"counted":true,
   "boots":1,"reverts":0,"ledger_off":0,"ends":{}},
  {"slot":"app1","subtype":17,"running":false,"counted":true,
   "boots":1,"reverts":0,"ledger_off":0,"ends":{"software":1}}]}
```

**In NVS and not in the real-time clock (RTC) memory `health.h` uses**, because
the two answer
different questions and each storage is right for its own. The slave reboot
count is "reboots since the rail came up", and RTC memory dying with the rail
is what makes that true for free. This one is "how has this image behaved since
it was flashed", which outlives the rail by construction — an image is flashed
once and then runs for weeks across however many power cycles the bench
imposes. Kept in RTC memory it would read zero every morning: a counter wearing
a constant's clothes.

### The cause is charged to the slot that was running *before* this boot

This is the only subtle thing in it, and it is the difference between a number
that is right and one that is wrong on exactly the boot anyone reads it for.
`esp_reset_reason()` describes how the **previous** run ended. On an ordinary
reset the previous run was in this same slot and the distinction never shows.
It shows twice:

- after an OTA, the new slot boots `software` because the **old** image called
  `ESP.restart()`;
- after a revert, the old slot boots `software` because the **new** image's
  confirm window lapsed.

Charging by the running slot would therefore credit every freshly flashed image
with its predecessor's last restart, and blame the image that was reverted *to*
for the revert. So there are two counters, not one: `boots` is times this slot
started, `ends` is how its runs finished and is charged to whoever was running
at the time, and `reverts` is counted in `otaService()` itself — the only place
that knows a reboot is a rollback rather than an ordinary restart.

Seen on the bench across two pushes and one revert — the second push left
deliberately unconfirmed so the rollback would happen:

```
after the first push      app0: nothing counted yet
                          app1 (running): 1 boot, 0 ended

after the second push     app0 (running): 1 boot, 0 ended
                          app1: 1 boot, 1 ended (1 software)

after the revert, 584 s   app0: 1 boot, 1 ended (1 software), 1 revert
                          app1 (running): 2 boots, 1 ended (1 software)
```

The `software` that carried the board from app1 to app0 lands on **app1**, the
image that actually ended. Under the naive design app0 would have shown
`1 ended (1 software)` on its very first boot, having ended nothing. The
rollback then lands on **app0**, the image that failed to confirm — and it is
counted as a revert rather than as another `software`, which is the whole
reason `otaService()` counts it itself.

Both ledgers balance in the final state, and they do it under the two
different rules: app0 is not running, so its 1 boot matches its 1 ending;
app1 is running, so its 2 boots match 1 ending with one run still open.

**`boots - 1 == sum(ends)` for the slot that is running**, because its current
run has not ended yet; a slot that is not running should balance exactly.
`ledger_off` is that difference, and a non-zero value means a write did not
land or the namespace was cleared — so the counts below it are a floor rather
than a total. It is reported and never enforced: a bookkeeping field is not
allowed to refuse anything.

One NVS write per boot in the ordinary case, because the slot that ended a run
and the slot that started one are the same and the two increments merge into
one record. A board stuck in a panic loop writes one record per loop, which is
exactly the condition the counter exists to measure — so refusing to write
there would be the wrong trade.

**`nothing counted yet` is not the same as `0 boots`.** A slot with no record
has never run under a firmware that counted, which is the ordinary state of the
other slot on a board only ever flashed over USB. Reporting zero would read as
an image that was tried and would not start.

## Where runs are stored, and erasing them

LittleFS on the ESP32-S3's own flash — the `spiffs` partition, **1.5 MB** — as
`/runs/<id>/meta.json`, `/runs/<id>/points.csv` and `/runs/<id>/steps.json`.
Not an SD card, and not on the RA4M1, which stores nothing but each board's cal
in its 24LC025.

Every `meta.json` opens with what it is, so a reader can decide whether it can
read the rest before it starts:

```json
{"schema":{"record":4,"dut":"diode","dut_ver":1}, "run_id":84, ...}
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

`record` is the format of the metadata and of the comma-separated values (CSV)
rows; `dut` and `dut_ver` are the device package,
and the two move independently. **A record with no `schema` key is version
0** — the fixed-width transistor-shaped CSV written before 2026-11-22 — so
absence needs no heuristic. Reasoning, and where this is going, in
[`docs/architecture-channels-and-steps.md`](docs/architecture-channels-and-steps.md).

**Record 4 added `steps.json`: the step list that actually ran, beside the plan
it was built from.** A plan is an intent; the step list is the thing the engine
executed, and after a change to the wrapper that builds it the two differ. Only
the second explains a stored row.

```
GET /api/run/steps?id=<n>
```

One row semantic moved with that version and is the reason the bump is not
cosmetic: **`idx` on a step where nothing sweeps is now the row's position
within that step**, where it used to be an index into a voltage grid the run
never visited. A noise record's `idx` used to walk a V_CE axis it had no
relationship to.

A 404 there reads `no step list; record predates version 4`, which is a fact
about the run rather than a failure of the request.

**And a run now records its temperature anchors, in a third file.**

```
GET /api/run/temp?id=<n>          t_ms,seq,curve,host_die_c,s<k>_vcode,...
```

Taken on a 30 s clock rather than per point, because drift is a time
phenomenon and point durations are not uniform — a static step reads every
~200 ms while a cooled one takes seconds, so "every N points" would
oversample one and undersample the other. The first point and the last are
anchored regardless, so a run has both ends.

The converters are recorded **as codes**, with a plausibility flag beside each.
A degree would need one code per converter at a known temperature, and both
calibration EEPROMs are blank, so a degree here would carry another unit's
sensor variation — while a *ratio* of codes is already a temperature ratio,
which is what a drift figure needs. The host's own die is in degrees because
that sensor gives nothing else, and it is about 1 °C quantized against the
converters' 5–30 mK.

**A missing anchor does not fail a run.** A timed-out point read makes a run
partial, because that reading is the measurement; a temperature sits beside
the measurement, so a lost anchor costs one sample and the sweep carries on.

A 404 there is the ordinary case for a short run: `temp.csv` is created at the
first anchor, so an absent file means *never sampled* — a different fact from
an empty one, which would mean sampled and measured nothing.

`RUNSTORE_KEEP_RUNS` is **12**, rotated oldest-first by id when a run starts,
so every run started evicts the oldest one held. Fetching, reducing and
deleting runs: [`Details.md`](Details.md#getting-the-results-off-the-board).

## Live trace — a supply, a meter, and a rolling buffer

`GET/POST /api/monitor`, and a chart above the measurement form. Apply a
setpoint or read an external source, watch V and I against time in a RAM ring
(1024 samples, about 390 s
at the measured ~380 ms per sample), with the buffer length in seconds
adjustable and clamped to what the ring holds at the current rate.

**Nothing it records is a run.** The ring is never written to flash. A trace
with no plan behind it has no gates, no declared power ceiling, no ordering
policy and no anchors, so storing it beside real runs would put a file in
`/runs` that looks like a measurement and is not.

**It yields to the sequencer, checked every pass.** A sweep owns the outputs
from ARM to DONE; starting one stands the monitor down and drops its setpoint,
and a setpoint posted while a sweep runs returns `409` naming the owning run.

**Four modes, one circuit, and the difference is never more than which cards
are enabled.** Two of them force and two of them only listen:

| Mode | Drive card | Return card | What the reading is |
|---|---|---|---|
| supply, constant voltage | on, at the setpoint | on, at 0 V | V held, I drawn |
| supply, constant current | on, at a rail | on, at 0 V | I at the limit |
| voltmeter | **off** | **off** | the voltage at each terminal; the current is this instrument's own loading |
| ammeter | on, at 0 V | on, at 0 V | the external current; the two readings must be equal and opposite |
| thermometer | **off** | **off** | the four converters' own die temperature, as a change in millikelvin from the start of the trace |

**The thermometer is the same engine reading a different input.** It sends
`Tm` where the others send `R`, both groups end with the same terminator, and
the four sample fields keep their converters and change their units — so a
fifth mode cost a different read rather than a different engine, which is the
claim decision 23 makes and this is the test of it.

It reports a **change**, because converting a converter's code to degrees
needs one code taken at a known temperature and both calibration EEPROMs are
blank. A ratio of codes is already a temperature ratio, so a delta is exact up
to the slope's few percent while an absolute is not available at all — which
is why the trace starts at zero.

**While any other mode runs, the same numbers appear as a line under its
chart**, fed by the background ring rather than by the trace: the link has one
owner, and the mode that drives an output is the one that warms the cards.
That line says how old its sample is and that it arrives every 15 s, rather
than looking live and being a minute stale.

**The voltmeter is not high impedance, and saying so is most of what makes it
honest.** A disabled output here sits at about 2.77 V behind roughly 50 kΩ, so
every reading is of a node this instrument is pulling on — about 55 µA into a
grounded source. The current converter reads at the same moment, so that
loading is *measured and reported* rather than assumed, and a source stiff
enough for the reading to mean anything shows a loading current near zero.

**What it does not claim to be is a high-impedance instrument.** This is a
±12 V bench meter, and 55 µA is immaterial against the things measured at
that scale — a rail, a supply output, a divider, another card. Against a node
the instrument's own pull can move, the loading current sitting beside the
reading is what says so, which is the point of reporting it. The same reading
closes [phase 0](docs/phase0-2026-11-21.md) question 4's open half: a known
voltage through a known resistor into a disabled card is exactly what this
mode does.

**The ammeter's burden closes only onto a node already at the card's own off
state** (2.770 ± 0.100 V). Enabling a 0 V output is the one manual action that
commits to current before anything is known about what is connected. The
hardware bounds that current — limits are written before the enable, and the
limiter was measured holding the operating point into a dead short at every
setting from 1 to 41 mA — so the gate is about *meaning*, not survival: a card
sitting in its own limit reports the limit and not the source. Every real
source is held somewhere other than 2.77 V and is refused, so the procedure is
to arm the ammeter and **then** connect.

What that gate cannot do, stated where the gate is: no passive reading
separates a current source at its compliance from a voltage source at the same
voltage, so a stiff source within the window passes it. Both are caught after
the burden closes instead — off the 0 V command by 50 mV, or within 5% of the
limit, means the card is regulating rather than measuring, and the panel says
so for as long as it is true.

**Of the forcing pair, the only difference is which loop is in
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

## One engine, five classes — the step list

The sequencer does not know what a measurement class is. A plan is turned into
a **step list** by one function, `seqStepsBuild()`, and everything below that
executes the list:

```
GET /api/run/steps?id=<n>        the list that ran, as stored

curve    one step per V_BE       the collector sweeps     ends on a count
thermal  three steps             nothing moves            ends on a clock
noise    one step                nothing moves            ends on a count
selflin  one step                a peer moves, rest track ends on a count
diode    one step                the drive sweeps         ends on a count
```

That is run 85 above, as the board stored it — five steps, one per V_BE, the
base parked and the collector swept:

```
GET /api/run/steps?id=85

{"steplist":1,"n_bind":2,"step":[
 {"tag":0,"ends":"count","n":21,"sweep":1,"track":0,"kind":2,
  "v_min":0.0,"v_max":8.0,"v_break":0.6,"n_low":9,"order":3,
  "servo":0,"hold":[0.6000,0.0000]},
 ... four more, hold[0] stepping 0.6200 / 0.6400 / 0.6550 / 0.6700 ...
]}
```

`sweep` is an index into the binding table, not a slot number; `hold` is where
each bound card sits; `tag` is what the engine copies into the row's `curve`
column without ever interpreting it. Nothing in there names a transistor, and
nothing names a class.

A step says where every bound card sits, which one of them moves over what
grid, and what ends it. Those are two orthogonal attributes — *does anything
move*, and *what ends this* — and all five classes are combinations of them,
which is why each one previously had to have its advance rule written out. The
diode class arrived carrying a copy of the curve class's.

**A step carries a generator, not a list of points.** Eight bindings at the
4096-point ceiling would be about 512 kB of materialized points against 95 kB
of free heap, so a step holds ends, a count and a shape, and the engine decodes
one index at a time. RAM is O(steps) and independent of the point count.

**The gate runs in three tiers, and the engine tier does not trust the
wrapper.** Hardware first (cards present, link up, cal self-check, no double
bind), then device semantics, then the envelope. The last one **enumerates**:
it walks every index of every step and asks what voltage will actually be
commanded, instead of checking the declared end points and trusting the grid
between them. It is a few thousand float evaluations, once, at ARM — and it is
what makes a refusal name the point rather than the axis:

```
step 0 point 11 commands 13.7500 V, window is -12.5..12.5
```

Four refusals in that tier are **written and cannot currently be fired by any
input**, because `seqStepsBuild()` is the only producer of a step list and it is
compiled into the same image: an unknown list version, a list whose binding
count disagrees with the plan's, a step sweeping a binding the plan does not
have, and a servo clamp outside the envelope. They are recorded as unexercised
rather than counted as covered — on this bench a control that has never been
seen to fire has not been tested. Stage by stage, with what each one deleted:
[`docs/architecture-channels-and-steps.md`](docs/architecture-channels-and-steps.md).

## Diode class — `mclass=4`

Two-terminal I against V: a diode, a light-emitting diode (LED), a junction, a
varistor. The curve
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

The endpoints are in
[`Details.md`](Details.md#from-the-web-page).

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

## What Phase 0 asked, and what came back

Five questions, each of which either confirmed a load-bearing assumption or
changed the design. All five are now closed or explicitly parked, and three
came back **better** than the plan assumed.

| # | Question | Answer |
|---|---|---|
| 1 | Factory cal in either EEPROM region? | **No.** All 256 bytes of both read `0xFF`, so calibration had to be created rather than read. Both boards now carry a v2 record. |
| 2 | Does the group read work? | **Yes, and at half the cost budgeted** — 153 ms for four converters with 7 ms of window skew, against a planned ~310 ms. One flush pass starts every conversion in parallel, so a group costs one conversion plus I2C traffic. Eight boards would add only flush traffic. |
| 3 | Where does the voltage analog-to-digital converter (ADC) tap, relative to the 10 Ω shunt? | **Not before it**, settled by shorting the output: a pre-shunt tap predicts 396 mV at 39.6 mA and the reading is 5.08 mV, rejecting the hypothesis by 77×. The 200 mV-at-20 mA series error does not exist. |
| 4 | What does a disabled output actually do? | **2.775 V behind 47.47 kΩ on slot 0, so 58 µA into a grounded device.** The voltage half (+2.76518 V / +2.77173 V) confirmed the manual to three digits; the impedance half is a 13-point fit whose intercept lands on that independent reading, which is what says the pull is a resistor and not merely something with a voltage. Slot 1's impedance is still unmeasured. The word "safe" still never appears for a disabled output — 58 µA into a junction believed to be off is the reason, and measuring it did not make it smaller. |
| 5 | Noise floor, and converter die temperature? | **Floor: ~21 µV root mean square (RMS) on V and ~50 nA RMS on I** over 0.0016–3 Hz. The estimate quoted from memory was 6–10 µV, so this is the one answer that came back worse. **Die temperature is unavailable** and parked. |

The scorecard with every number and the file that closes each is in
[`docs/README.md`](docs/README.md).

**Question 5's gap is the one that still costs something.** Die temperature is
how instrument drift gets separated from DUT drift, and without it a sweep's
drift figure is unattributable. Every config byte carrying the internal
temperature sensor (IM) bit stalls
the converter, and `0x0C` is a documented valid temperature mode — so an
invalid combination does not explain it, and the PENDING stays open rather than
being estimated away.

## To do

- **Measure the two tempco coefficients.** `tools/tempco.py` carries
  placeholders, and every absolute °C and °C/W figure rests on them at ≥10%
  systematic. Time constants are unaffected, which is why they are the numbers
  worth quoting today.
- **Read the coprocessor's own die temperature** — the better of the two
  microcontroller sensors, since the RA4M1 sits with the cards. Less urgent
  than it was: the four converter sensors now read, and they are better still
  because each is inside the part doing its own conversion. The Flexible Software
  Package supplies both the slope and the factory calibration value at
  runtime, so the only missing number is the temperature that calibration
  value is defined at. **One reading against an external thermometer pins it**,
  since the slope is already known. The work itself is reconfiguring the ADC
  scan on the chip that owns the outputs, which wants its own verification
  pass. [`docs/die-temperature-2026-11-23.md`](docs/die-temperature-2026-11-23.md).
- **Give each converter an absolute temperature**, which is one bench action:
  a single code per converter at a known temperature fixes its R0, after which
  the datasheet's ratio form is exact and needs no reference value ever again.
  The four sensors read 3.7 °C apart today purely because they share one
  borrowed R0 from another unit. The same thermometer reading closes the RA4M1
  item above. Until then every temperature here is a **change**, never a
  temperature. [`docs/converter-die-temp-2026-11-24.md`](docs/converter-die-temp-2026-11-24.md).
- **A timed step can end without a final temperature anchor.** The anchor on
  the last point keys off the point count, and a `CT_STEP_TIME` step ends on
  the clock instead, so such a run's last anchor is whatever the 30 s clock
  last produced. A guaranteed end anchor wants a state on the disable path,
  and nothing should be inserted into the path whose job is to stop current
  without its own verification pass.
- **Measure slot 1's pull impedance.** Slot 0's is done — 47.47 kΩ,
  [`docs/pull-impedance-2026-11-23.md`](docs/pull-impedance-2026-11-23.md) —
  but the transistor wired for that measurement clamps slot 1's node, so the
  method has no lever on that card. A known resistor, or driving the
  collector negative to shift the base node, would settle it.
- **A mode that drives one card while another only watches**, which is what
  the plan called `ROLE_PROBE`. Every live-trace mode is symmetric — the
  supply pair drive both cards, the voltmeter neither, the ammeter both — so
  the asymmetric case has no route through the web interface at all, and
  `tools/pullfit.py` had to go at the coprocessor over USB to take a
  measurement the instrument should be able to take of itself.
- **Fire the ammeter's admission gate.** It has never been seen to refuse on
  hardware — the refusal path needs a source holding one card's terminal, so
  `tools/metercheck.py --stiff <slot>` is the way, and until it has been run
  that gate is code nobody has watched work.
- **Run the self-linearity class on hardware.** It needs the two outputs tied
  to each other and a DUT is wired, and there is no fixture declaration that
  enforces the tie — so the class is dry-run only and nothing refuses it if the
  wiring is wrong.
- **Per-device power accounting beyond two cards.** The anchor and drift logic
  still assumes one swept axis.
- `CLASS_GAIN` — op-amp open-loop gain and PSRR. Needs a buffering fixture, and
  buffering rather than gain is the binding constraint: these SMUs have no
  high-impedance sense input, so a disabled channel used as a voltmeter loads
  the node with ~50 kΩ to 2.76 V.
- **A second producer of step lists**, which is what would let the four
  unexercised engine-tier refusals be fired at all.

## Rough edges

- **`seqEstimateMs()` undercounts a long-settle plan**, because `settle_ms` is
  charged twice — once by `SQ_ENABLE` so the first point has the same thermal
  history as the rest, then again by `SQ_SET` — and the estimate counts one.
  Right for the measurement, wrong for the prediction.
- `ADC_TIMEOUT_MS` is 400 — generous against a ~131 ms conversion, chosen to
  avoid a false timeout rather than from a measurement.
- **The host's own die sensor quantizes at about 1 °C**, measured: 82 samples
  over 60 s returned exactly two values a degree apart. It is logged and
  published because a coarse attributed temperature beats none, but it cannot
  see what the converters see — during a 39 s sweep it reported one unchanged
  number while the converter dies rose 0.6–1.6 °C.
- **The accepted plan arguments are a hand-maintained list**
  (`kCtPlanArgs` in `ctweb.h`) and must stay in step with
  `ctPlanFromArgs()` beside it. A name read there and missing from the list
  makes that field unreachable; a name listed and not read is accepted and
  does nothing. Both lists were derived independently and agreed when written,
  and `web/app.js`'s `planParams()` is the third copy of the same set.
- **The idle temperature ring has gaps by design.** Its sampler stands down
  whenever the sequencer is running, because the link has one owner and a
  sweep's temperatures belong in that run's own `temp.csv`. So the trend on
  the page is the *bench between runs*, and a run's thermal history is a
  separate record — `/api/temp` and `/api/run/temp` must not be conflated.
- **Two copies of the asset generator now exist**, this repository's vendored
  `tools/mkhtml.py` and the library's. They were byte-identical when taken and
  nothing checks that they still are; the hazard and the refresh procedure are
  in [`tools/vendored.md`](tools/vendored.md).
- Slot presence is inferred from the EEPROM or DAC answering, because a
  converter mid-conversion answers not acknowledged (NAK), so one absent ping
  is not proof of an absent part.
- Nothing yet verifies that a board's DIP switch matches the slot the firmware
  believes it is addressing. Two boards set to the same slot would alias.
- **A current converter once stopped acknowledging and did not recover inside
  3000 ms** (`docs/bringup-2026-11-21.capture.txt`), unexplained at the time.
  The leading candidate is now known — a readout that starts and does not
  finish leaves the part with no conversion running, after which it NAKs
  forever and waiting cannot clear it — and `smuAdcRecover()` exists for it,
  but the original symptom has not been reproduced to confirm the match.
- Per-class run payloads are deliberately not split out: a thermal run and a
  diode run still share one `CtPlan` with fields that mean different things to
  each, and the web form carries the ambiguity rather than resolving it. The
  reasoning is in `docs/architecture-channels-and-steps.md` under stage 3.

## License

**MIT**, as the `SPDX-License-Identifier: MIT` line in each source file says.
Open from the start rather than on condition of funding: the firmware is the
deliverable either way, so there is nothing for a later decision to protect.
