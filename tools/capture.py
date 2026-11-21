#!/usr/bin/env python3
"""Capture a report from a CurveTracer sketch.

    python tools/capture.py <port> docs/run.txt [limit_s]

LISTEN FIRST, TRIGGER ONLY IF IDLE.
---------------------------------------------------------------------------
Some sketches here run their report from setup(), so any reset - including the
one an upload causes, and including a power cycle - starts a report
immediately, and a report can take several minutes.

An earlier version of this drained the port for 20 s and then sent a trigger
byte.  That was wrong in both directions: it DISCARDED the report already
streaming, and the board could not act on the trigger anyway because it does
not read serial until setup() returns.  The result was a capture that sat out
its entire 900 s limit having seen nothing, while the board had long since
printed everything and gone quiet - and that silence was then misread as the
board still working.

So: listen.  If a header appears, capture from it.  Send a trigger only after
the port has been silent for IDLE_S, because only then is the board plausibly
sitting in loop() able to receive one.

SURVIVE THE PORT GOING AWAY.
---------------------------------------------------------------------------
This is a NATIVE-USB board: a reset or a power cycle makes the USB device
disappear and re-enumerate, which invalidates the open handle.  A capture that
opens the port once dies at that moment with a SerialException - precisely when
it is needed most, because a sketch that reports from setup() prints its whole
report in the seconds right after the power comes back.

So the port is opened in a retry loop and reopened whenever it drops.  Every
connect, disconnect and reconnect is written into the capture as a comment with
a timestamp, because a gap in a report and a gap in the USB connection are
different failures and the file has to be able to tell them apart.
"""

import sys
import time

import serial

# REQUIRED, with no default.  A default port is whichever one this bench
# happened to use: wrong everywhere else, and it names a device no reader can
# open.
if len(sys.argv) < 2:
    print("usage: capture.py <port> [outfile] [limit_s]", file=sys.stderr)
    sys.exit(2)

PORT = sys.argv[1]
OUT = sys.argv[2] if len(sys.argv) > 2 else None
LIMIT_S = float(sys.argv[3]) if len(sys.argv) > 3 else 300.0

HEADER = "# CurveTracer"
ENDERS = ("# done", "# RESULT")
IDLE_S = 8.0       # silence before concluding the board is waiting in loop()
QUIET_S = 60.0     # silence mid-report before giving up on it
REOPEN_S = 0.25    # how often to retry a port that is not there

lines = []
seen = False
triggered = False
connected = False
sp = None

t0 = time.time()
last = t0


def note(msg):
    """Record a capture-level event, in band, stamped."""
    lines.append("# CAPTURE %7.1fs: %s\n" % (time.time() - t0, msg))
    sys.stdout.write(lines[-1])
    sys.stdout.flush()


def shut():
    global sp, connected
    if sp is not None:
        try:
            sp.close()
        except Exception:
            pass
    sp = None
    connected = False


while time.time() - t0 < LIMIT_S:
    # (Re)connect.  A native-USB board is absent for a second or two across a
    # reset and for as long as the supply is off across a power cycle, so a
    # failure to open here is expected and is not an error.
    if sp is None:
        try:
            sp = serial.Serial(PORT, 115200, timeout=1)
        except Exception:
            time.sleep(REOPEN_S)
            continue
        note("opened %s" % PORT)
        connected = True
        last = time.time()

    try:
        raw = sp.readline()
    except Exception as exc:
        note("%s went away (%s) - waiting for it to come back"
             % (PORT, type(exc).__name__))
        shut()
        triggered = False      # a reboot means the trigger state is stale
        continue

    if not raw:
        quiet = time.time() - last
        if seen and quiet > QUIET_S:
            note("no output for %.0f s mid-report" % QUIET_S)
            break
        if not seen and not triggered and quiet > IDLE_S:
            try:
                sp.reset_input_buffer()
                sp.write(b"\n")
                sp.flush()
            except Exception as exc:
                note("trigger write failed (%s)" % type(exc).__name__)
                shut()
                continue
            note("port idle %.0f s - sent a trigger byte" % IDLE_S)
            triggered = True
            last = time.time()
        continue

    last = time.time()
    text = raw.decode("ascii", "replace")

    if not seen:
        if HEADER not in text:
            continue           # stale tail or mid-line; wait for a header
        text = text[text.index(HEADER):]
        seen = True

    lines.append(text)
    sys.stdout.write(text)
    sys.stdout.flush()

    if any(text.startswith(e) for e in ENDERS):
        break
else:
    note("hit the %.0f s limit" % LIMIT_S)

shut()

if not seen:
    note("no report header seen")

body = "".join(lines)
if OUT:
    with open(OUT, "w", encoding="ascii", errors="replace", newline="\n") as fh:
        fh.write(body)
    print("\n-- wrote %s (%d lines) --" % (OUT, len(lines)))
