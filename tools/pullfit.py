#!/usr/bin/env python3
"""Measure a disabled output's pull impedance, using the other card as the load.

    python tools/pullfit.py <port> [--probe <slot>] [--drive <slot>]

IT TALKS TO THE COPROCESSOR OVER USB, not to the host over the network, and
that is not a workaround to tidy away later: this needs ONE card enabled while
another stays disabled, and no host mode offers that pairing.  Every live-trace
mode is symmetric - the supply pair drive both cards, the voltmeter drives
neither, the ammeter closes both - so the asymmetric case has no route through
the web interface.  A card that drives while its neighbor only watches is what
the plan once called ROLE_PROBE, and it is still unbuilt.

WHAT HAS TO BE CONNECTED: any load between the two cards that the drive card
can vary.  It was taken with a BD139 - base on the drive card, collector on
the probe card, emitter to ground - because that was already wired, and the
method does not care what the load is (see below).

PHASE 0 QUESTION 4's SECOND HALF.  A disabled output on this hardware is not
open: it sits at an open-circuit voltage behind an impedance the demo manual
calls "~50 kOhm" and nobody here has measured.  The voltage half was settled
on 2026-11-21 (2.76518 V and 2.77173 V); this is the other half.

THE METHOD NEEDS NO KNOWN RESISTOR, because the unknown cancels.  Model the
disabled terminal as a Thevenin source - V_open behind R_pull - and the
current out of it into any load at all is

    I = (V_open - V_node) / R_pull        so        V_node = V_open - I*R_pull

Every term on the right is measured: the card reads its own terminal voltage
and its own current in the same settled moment.  So a straight line fitted to
(I, V_node) has V_open as its INTERCEPT and -R_pull as its SLOPE, and the load
never enters the arithmetic.  What the load has to do is move the node, which
is why this drives the other card: the transistor already wired between them
is a variable load, and walking its base across turn-on walks the probe card's
node from its own open-circuit voltage down to saturation.

WHY THE FIT IS THE POINT AND A SINGLE POINT IS NOT.  One (I, V) pair gives a
number by assuming the model - a straight line through an assumed intercept.
A fit over a spread of node voltages TESTS it: if the pull is a plain
resistor the points lie on a line, and the intercept lands on the
open-circuit voltage measured independently on 2026-11-21.  An intercept that
misses says the model is wrong, which a single point could never report.

SAFETY, such as it needs: the only thing energized is the drive card, into
the base of a BD139, limited to 1 mA.  The probe card is never enabled - that
is the whole measurement - so the current through the device is whatever its
own pull supplies, tens of microamps.  The script disables and then issues a
safe-all on every exit path, and every enable carries a lease so a crash here
cannot leave an output up.
"""

import re
import sys
import time

import serial

PORT = sys.argv[1] if len(sys.argv) > 1 else None
if not PORT:
    sys.exit(__doc__)


def arg(name, dflt):
    return int(sys.argv[sys.argv.index(name) + 1]) if name in sys.argv else dflt


PROBE = arg("--probe", 0)       # disabled throughout; the card being measured
DRIVE = arg("--drive", 1)       # the load's control terminal
ILIM = 0.001                    # 1 mA, the floor of the calibrated limit range
LEASE_MS = 60000
SETTLE_S = 0.6

# Walks the BD139 through turn-on.  Dense where it matters: the junction is
# exponential, so the node sweeps its whole range over about 150 mV of base
# drive, and points outside that band simply land at the two ends.
LADDER = [0.0, 0.30, 0.45, 0.50, 0.52, 0.54, 0.56, 0.58,
          0.60, 0.62, 0.64, 0.68, 0.75]

R_RE = re.compile(r"^r (\d+) (-?\d+) (-?\d+) (-?[\d.eE+-]+) (-?[\d.eE+-]+) "
                  r"(\d) (\d) (\d+)")


def main(sp):
    def send(line):
        sp.write((line + "\n").encode("ascii"))
        sp.flush()

    def read_group(mask):
        """One group read; returns {slot: (volts, amps, vok, iok)}."""
        send("R %d" % mask)
        out, end = {}, time.time() + 3.0
        while time.time() < end:
            raw = sp.readline().decode("ascii", "replace").strip()
            if not raw:
                continue
            m = R_RE.match(raw)
            if m:
                out[int(m.group(1))] = (float(m.group(4)), float(m.group(5)),
                                        m.group(6) == "1", m.group(7) == "1")
            elif raw.startswith("rr "):
                return out
        return out

    mask = (1 << PROBE) | (1 << DRIVE)
    rows = []

    print("probe slot %d (never enabled), drive slot %d, limit %.0f uA\n"
          % (PROBE, DRIVE, ILIM * 1e6))
    print("  %-9s %-12s %-12s %-12s" % ("V_drive", "V_probe", "I_probe",
                                        "I_drive"))
    print("  " + "-" * 48)

    for vb in LADDER:
        send("S %d %.6f %.6f %.6f" % (DRIVE, vb, ILIM, ILIM))
        send("E %d 1 %d" % (DRIVE, LEASE_MS))
        time.sleep(SETTLE_S)

        read_group(mask)                 # flush; the next one is the keeper
        g = read_group(mask)
        if PROBE not in g or DRIVE not in g:
            print("  %-9.3f  no reply" % vb)
            continue

        vp, ip, vok, iok = g[PROBE]
        vd, idr, _, _ = g[DRIVE]
        print("  %-9.3f %-12.6f %-12.4f %-12.4f"
              % (vb, vp, ip * 1e6, idr * 1e6))
        if vok and iok:
            rows.append((ip, vp))

    return rows


def fit(rows):
    """Least squares of V against I.  Returns intercept, slope, residual."""
    n = len(rows)
    sx = sum(r[0] for r in rows)
    sy = sum(r[1] for r in rows)
    sxx = sum(r[0] * r[0] for r in rows)
    sxy = sum(r[0] * r[1] for r in rows)
    den = n * sxx - sx * sx
    if abs(den) < 1e-30:
        return None
    slope = (n * sxy - sx * sy) / den
    inter = (sy - slope * sx) / n
    resid = [v - (inter + slope * i) for i, v in rows]
    rms = (sum(r * r for r in resid) / n) ** 0.5
    return inter, slope, rms, max(abs(r) for r in resid)


with serial.Serial(PORT, 115200, timeout=0.3) as sp:
    time.sleep(0.3)
    sp.reset_input_buffer()
    try:
        data = main(sp)
    finally:
        sp.write(("E %d 0\n" % DRIVE).encode("ascii"))
        sp.write(b"X\n")
        sp.flush()
        time.sleep(0.3)
        print("\ndrive card disabled, safe-all sent.")

if len(data) < 3:
    sys.exit("\nonly %d usable point(s); nothing to fit." % len(data))

# THE SPREAD IS REPORTED BEFORE THE FIT, because a fit over points that barely
# moved is a slope divided by nothing and will happily print a number.
ispan = max(r[0] for r in data) - min(r[0] for r in data)
vspan = max(r[1] for r in data) - min(r[1] for r in data)
print("\n%d points spanning %.1f uA and %.3f V"
      % (len(data), ispan * 1e6, vspan))

f = fit(data)
if not f:
    sys.exit("degenerate fit")
inter, slope, rms, worst = f
print("\n  V_open  (intercept) = %.5f V" % inter)
print("  R_pull  (-slope)    = %.2f kOhm" % (-slope / 1000.0))
print("  residual            = %.3f mV rms, %.3f mV worst"
      % (rms * 1e3, worst * 1e3))
print("\n  phase 0 measured the open-circuit voltage directly:")
print("    slot 0  2.76518 V      slot 1  2.77173 V")
print("  the intercept landing on it is what says the model is a resistor.")
