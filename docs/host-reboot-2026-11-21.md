# result - the host rebooted mid-sweep: loop task stack exhaustion, 2026-11-21

Symptom: the ESP32 host restarted during curve families, losing the run. Four
of eight runs died at points 13, 21, 48 and 61 of 68; others completed. No
message, no pattern in the point index, nothing in the console.

Fixed by taking two oversized buffers off the loop task's stack and raising
that stack from 8 KB to 16 KB. Measured headroom before the fix: **104 bytes**.
After: **11,928 bytes**.

## Why the console could not answer

The USB CDC on this board belongs to the ESP32, so a reset takes the port down
with it. Re-enumeration measured about 15 s; the panic handler prints its
backtrace in the first milliseconds. **The evidence is gone before anything can
be listening, and attaching a listener sooner does not help** - it is not a
question of when you attach. A listener running across three reboots captured
only the port dropping and the board's ordinary boot lines afterward.

So the reset has to explain itself from the far side, which is what `health.h`
is for.

## Two wrong turns, both from the same mistake

**"No failed poll, so it did not reboot."** The watcher polled every 2 s with a
10 s timeout and never recorded a failure, which looked like proof the web
server had stayed up. It is not: a single `urlopen` rides straight through a
short outage on TCP SYN retransmission and returns a normal answer. Re-measured
at 150 ms cadence with a 0.8 s timeout, the gap is **7.70 s of total silence** -
a full reboot, plainly.

**"The all-zero plan means a memset."** `/api/status` showed `slot_base: 0`
while `seqPlanDefaults()` sets it to 1, which read as something zeroing the
struct at runtime. It is ordinary C static zero-init: `seqPlanDefaults()` is
only ever called per request, never at boot, so an untouched `gPlan` after a
restart is all zeros. That is what a boot looks like.

Both errors share a shape worth naming: **a measurement taken with the wrong
instrument settings is not evidence about the thing, it is evidence about the
settings.** A 10 s timeout cannot see a 7 s outage.

## What the firmware was made to report

`esp32/esp32_host/health.h`, on `/api/status` under `health`:

| field | what it settles |
|---|---|
| `reset` | `esp_reset_reason()` - separates brownout, panic, task watchdog and interrupt watchdog, which are indistinguishable from outside |
| `stack_min` | loop task stack low water mark, in bytes - the number that decides the overflow hypothesis |
| `heap_free` / `heap_min` / `heap_block` | rules heap exhaustion in or out |
| `loop_max_us` | longest single `loop()` pass, for the starvation hypothesis |
| `prev` | phase, point, run id, heap and uptime of the image that died, carried across the reset in `RTC_NOINIT_ATTR` memory |

Two decisions inside it earned their place:

- **A magic value guards the readback.** `RTC_NOINIT` holds whatever the last
  power-up left there, so without a guard the first boot after power-on reports
  a confident phase and point that were never executed. A plausible wrong
  diagnostic is worse than none.
- **`stage` was added after `phase` proved ambiguous, and the first reading was
  nearly misread.** `healthMark()` runs after `seqPump()` returns, so a
  recorded phase names the state the sequencer was *left in*, not the code that
  was running - and `seqPump()` is one of six calls in the pass. The first
  capture said phase 7, `SQ_READ_REQ`, which reads as a sequencer fault. It was
  not: `SQ_READ_REQ` transitions within the same pass, so a recorded 7 means
  the pass that was *about to* run it, and the panic could have been in any of
  the five earlier calls. One marker store before each call removed the
  ambiguity for about two instructions.

## The measurement

| capture | `reset` | `stack_min` | `prev.stage` |
|---|---|---|---|
| after a sweep completed | panic | 648 B | http |
| one `/api/status` later | panic | **104 B** | http |
| after the fix, full sweep | software | **11,928 B** | - |

104 bytes of an 8 KB stack is not a margin, it is the absence of one, and the
canary tripping is reported as `ESP_RST_PANIC`. `prev.stage` naming `http`
placed it in request handling rather than in the sequencer.

## The cause

Two frames, reachable together:

- `ctweb.h`, `ctStreamRun()`: `char out[4096]` plus `char line[192]`.
- `runstore.cpp`, `runstoreClose()`: `tail[1024]`, `head[1024]`, `out[1200]`.

About 7.5 KB of automatic storage against an 8 KB stack, before counting
LittleFS and the flash driver underneath. `buf[1024]` in the same function was
*already* static, which is part of why the rest did not stand out.

**It presented as intermittent because it is a coincidence fault.** The sweep
does not overflow the stack; an HTTP request arriving while a deep path is
executing does. So it fired at no fixed point index, skipped a whole 68-point
run, and got markedly worse with a browser polling every 2 s - which is how it
was first reported, as "it seems to reboot fairly frequently".

## The fix, both halves

- **Static buffers** in those two frames. Safe *specifically* because
  `WebServer` is synchronous and every handler runs on the loop task: no second
  caller, nothing to race. That is a property of this server, not a general
  license - an async server would make the same edit a shared-buffer bug.
- **`SET_LOOP_TASK_STACK_SIZE(16 * 1024)`**, kept even though the buffers moved.
  Removing those fixes the case that was measured; it does not make 8 KB
  correct. The headroom left after an ordinary `/api/status` was 648 bytes, and
  a second deep path added later would reopen this fault and again present as
  an unexplained reboot rather than as anything pointing at stack.

Cost: 7.5 kB more static RAM, 26% to 29% of dynamic memory. Measured headroom
afterward is 11,928 bytes.

## Verification

Five consecutive 68-point families, no reboots - see
`soak-2026-11-21.capture.txt`. The fault's own intermittency is why a single
clean run would not have been evidence: run 8 completed all 68 points *before*
the fix.

## Pending

- **`loop_max_us` reaches 545 ms**, during LittleFS work. Nothing trips at that
  figure and no watchdog fired, but it is three orders of magnitude above what
  the sequencer needs and the USB bridge task shares this core. Worth knowing
  before anything is added to the loop.
- ~~**`tools/reduce_family.py` drops only the first point** when reporting the
  I_B span. That suits a 0 to 8 V family, where one point sits in saturation.
  It is not enough for a 0 to 1 V knee family, where several do, and the span
  it prints there is correspondingly wide - 16.65 to 20.14 uA on run 10's curve
  0 against 16.76 to 16.97 uA on run 2's. Not wrong, but it is measuring
  something different from what the column heading claims.~~

  **CLOSED 2026-11-23.** It now excludes by voltage rather than by count,
  below `--vce-active` (default 0.4 V, the firmware's `vce_low`), and prints
  how many rows that dropped. Run 10's curve 0 reads **16.65 to 16.82 uA**,
  against run 2's 16.76 to 16.97 - the comparison this entry said was not
  being made. Checked against all 15 committed family captures: 8 unchanged,
  7 moved, and the 7 are exactly those with more than one point below the
  knee, so the old rule's correct cases are a no-op. The diagnosis in this
  entry was right in every particular and is left above rather than deleted,
  because the example it names is what verified the fix.
