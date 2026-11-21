#!/usr/bin/env python3
"""Speak the inter-processor protocol to the RA4M1 slave over its USB console.

    python tools/slavetalk.py <port> "?" "B?" "C? 0" "C? 1" "R 3"

WHY THIS EXISTS.  The slave accepts the same protocol on USB that it accepts on
the link to the host, so this half can be driven and verified on its own, with
no host firmware flashed at all.  Without it the only way to see whether a
change here works is to flash both chips and infer the slave's behavior from a
web page - two unknowns and one observation.

It also decodes the calibration line, because that line carries its floats as
raw IEEE-754 bit patterns in hex (Arduino's fixed-point print cannot represent
them; see shared/smucal.h), and hex is not something to read by eye.

Each argument is one command line, sent in order.  Output is printed as it
arrives, with a reply window after each command - a group read takes about
400 ms because it is a discard pass, a conversion and a collect pass.
"""

import struct
import sys
import time

import serial

# REQUIRED, with no default.  A default would be whichever port this bench
# happened to use, which is wrong on every other machine and tells a reader
# nothing they can act on.
if len(sys.argv) < 2:
    print(__doc__.strip().splitlines()[2].strip(), file=sys.stderr)
    sys.exit(2)

PORT = sys.argv[1]
CMDS = sys.argv[2:] or ["?"]

REPLY_S = 1.2        # a group read is ~400 ms; this is comfortably over
SETTLE_S = 0.4       # after opening, let any banner arrive


def f32(hexword):
    """Eight hex digits of an IEEE-754 single, little-endian on both chips."""
    return struct.unpack("<f", struct.pack("<I", int(hexword, 16)))[0]


def explain(line):
    """Annotate the lines whose fields are not self-evident."""
    parts = line.split()
    if not parts:
        return None

    if parts[0] == "c" and len(parts) >= 10:
        try:
            return ("    cal slot %s: key=0x%04X v_src_lsb=%.9g "
                    "v_meas_offset=%s v_meas_lsb=%.9g i_meas_lsb=%.9g "
                    "i_meas_rout=%.9g i_meas_offset=%s selfcheck=%s"
                    % (parts[1], int(parts[2]), f32(parts[3]), parts[4],
                       f32(parts[5]), f32(parts[6]), f32(parts[7]),
                       parts[8], parts[9]))
        except (ValueError, struct.error):
            return "    (cal line did not decode)"

    if parts[0] == "r" and len(parts) >= 11:
        try:
            return ("    slot %s: V=%.6f V  I=%.6f uA  vcode=%s icode=%s "
                    "vok=%s iok=%s flags=0x%02X skew_window=%s..%s"
                    % (parts[1], float(parts[4]), float(parts[5]) * 1e6,
                       parts[2], parts[3], parts[6], parts[7],
                       int(parts[8]), parts[9], parts[10]))
        except ValueError:
            return "    (reading line did not decode)"

    if parts[0] == "rr" and len(parts) >= 4:
        return "    group %s complete in %s ms, %s slot(s)" % (
            parts[1], parts[2], parts[3])

    if parts[0] == "b" and len(parts) >= 3:
        return "    inventory: %s slot(s), mask 0x%02X" % (
            parts[1], int(parts[2]))

    if parts[0] == "s" and len(parts) >= 5:
        return "    setpoint echo slot %s: v=%s ilim_hi=%s ilim_lo=%s" % (
            parts[1], parts[2], parts[3], parts[4])

    return None


def drain(sp, seconds):
    end = time.time() + seconds
    while time.time() < end:
        raw = sp.readline()
        if not raw:
            continue
        line = raw.decode("ascii", "replace").rstrip()
        if not line:
            continue
        print("  < " + line)
        extra = explain(line)
        if extra:
            print(extra)


def main():
    with serial.Serial(PORT, 115200, timeout=0.2) as sp:
        drain(sp, SETTLE_S)
        for cmd in CMDS:
            print("  > " + cmd)
            sp.write((cmd + "\n").encode("ascii"))
            sp.flush()
            drain(sp, REPLY_S)
    return 0


if __name__ == "__main__":
    sys.exit(main())
