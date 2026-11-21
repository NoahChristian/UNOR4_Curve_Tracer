#!/usr/bin/env python3
"""Capture a report from a CurveTracer sketch.

    python tools/capture.py COMx docs/run.txt [limit_s]

LISTEN FIRST, TRIGGER ONLY IF IDLE.
---------------------------------------------------------------------------
Every sketch here runs its report from setup(), so any reset - including the
one an upload causes - starts a report immediately, and a report can take
several minutes.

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
"""

import sys
import time

import serial

PORT = sys.argv[1] if len(sys.argv) > 1 else "COMx"
OUT = sys.argv[2] if len(sys.argv) > 2 else None
LIMIT_S = float(sys.argv[3]) if len(sys.argv) > 3 else 300.0

HEADER = "# CurveTracer"
ENDERS = ("# done", "# RESULT")
IDLE_S = 8.0       # silence before concluding the board is waiting in loop()
QUIET_S = 60.0     # silence mid-report before giving up on it

lines = []
seen = False
triggered = False

with serial.Serial(PORT, 115200, timeout=1) as sp:
    t0 = time.time()
    last = t0
    while time.time() - t0 < LIMIT_S:
        raw = sp.readline()

        if not raw:
            quiet = time.time() - last
            if seen and quiet > QUIET_S:
                lines.append("# CAPTURE: no output for %.0f s mid-report\n" % QUIET_S)
                break
            if not seen and not triggered and quiet > IDLE_S:
                sp.reset_input_buffer()
                sp.write(b"\n")
                sp.flush()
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
        lines.append("# CAPTURE: hit the %.0f s limit\n" % LIMIT_S)

if not seen:
    lines.append("# CAPTURE: no report header seen; the port stayed silent and"
                 " a trigger went unanswered\n")

body = "".join(lines)
if OUT:
    with open(OUT, "w", encoding="ascii", errors="replace", newline="\n") as fh:
        fh.write(body)
    print("\n-- wrote %s (%d lines) --" % (OUT, len(lines)))
