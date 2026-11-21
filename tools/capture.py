#!/usr/bin/env python3
"""Trigger a probe report and capture it.

    python tools/capture.py COMx docs/probe-2026-11-21.txt

Sends a newline, which the probe's loop() takes as "run the report again", so
the capture never depends on winning the race between the upload's reset and
the host attaching.  Reads until the probe's own "# done" marker rather than a
fixed timeout, so a slow bus cannot truncate the record.
"""

import sys
import time

import serial

PORT = sys.argv[1] if len(sys.argv) > 1 else "COMx"
OUT = sys.argv[2] if len(sys.argv) > 2 else None
LIMIT_S = float(sys.argv[3]) if len(sys.argv) > 3 else 180.0

lines = []
with serial.Serial(PORT, 115200, timeout=2) as sp:
    # Drain whatever the upload's reset already set running.  Without this the
    # capture catches the TAIL of the previous report and stops at its "# done"
    # - which looks like a one-line capture and is easy to misread as a dead
    # board rather than a mistimed listener.
    time.sleep(0.5)
    deadline = time.time() + 20.0
    while time.time() < deadline:
        if not sp.readline():
            break
    sp.reset_input_buffer()

    sp.write(b"\n")
    sp.flush()

    # Quiet tolerance is time since the LAST LINE, not total elapsed.  The
    # probe legitimately blocks for seconds at a time - a converter in
    # temperature mode can hold for over two - and a total-elapsed test
    # mistook that for a dead board after the first slow read.
    QUIET_S = 30.0
    t0 = time.time()
    last = t0
    seen_start = False
    while time.time() - t0 < LIMIT_S:
        raw = sp.readline()
        if not raw:
            if seen_start and time.time() - last > QUIET_S:
                lines.append("# CAPTURE: no output for %.0f s before '# done'\n"
                             % QUIET_S)
                break
            continue
        last = time.time()
        text = raw.decode("ascii", "replace")
        if not seen_start and not text.startswith("# CurveTracer"):
            continue          # still draining; this is not our report
        if text.startswith("# CurveTracer"):
            seen_start = True
        lines.append(text)
        sys.stdout.write(text)
        sys.stdout.flush()
        # Only a "# done" that follows OUR header ends the capture.
        if seen_start and (text.startswith("# done") or text.startswith("# RESULT")):
            break
    else:
        lines.append("# CAPTURE: hit the %.0f s limit\n" % LIMIT_S)

if not seen_start:
    lines.append("# CAPTURE: never saw a report header - board did not respond"
                 " to the trigger\n")

body = "".join(lines)
if OUT:
    with open(OUT, "w", encoding="ascii", errors="replace", newline="\n") as fh:
        fh.write(body)
    print("\n-- wrote %s (%d lines) --" % (OUT, len(lines)))
