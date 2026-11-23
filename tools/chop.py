#!/usr/bin/env python3
"""Measure point-to-point chop in a curve family, separately from its trend.

    python tools/chop.py <points.csv> [<points.csv> ...]

WHY A SECOND DIFFERENCE.  The quantity of interest is not how much I_C varies
across a curve - that is the output characteristic, and it is supposed to vary.
It is how much each point disagrees with its own neighbors, which is what makes
a trace look ragged and what thermal recovery is meant to fix.

So this reports the mean of |ic[i] - (ic[i-1] + ic[i+1]) / 2| in V_CE order: a
perfectly smooth curve of any shape, straight or sharply bent, scores near
zero, while alternating points score large even if the overall trend is
flawless.  Reported as a fraction of the curve's own mean I_C, because a 20 uA
wobble means something different at 0.5 mA than at 6 mA.

The first point of each curve is dropped: V_CE commanded to zero puts the
device in hard saturation, which is a genuine corner rather than chop, and it
would dominate a second difference.
"""

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from rowreader import bjt_rows        # noqa: E402


def chop(path):
    # Through rowreader, so this reads a record-3 file as happily as the
    # fixed-column ones it was written against. It used to take `vce` and
    # `ic` straight out of a DictReader, and those columns stopped existing.
    curves = {}
    for row in bjt_rows(path):
        c = row["curve"]
        curves.setdefault(c, []).append(
            (row["vce"], row["ic"], row["vbe_cmd"]))
    out = []
    for c in sorted(curves):
        pts = sorted(curves[c], key=lambda p: p[0])[1:]   # drop saturation
        if len(pts) < 3:
            continue
        v = [p[0] for p in pts]
        ic = [p[1] for p in pts]

        # INTERPOLATED AT THE ACTUAL SPACING, not a midpoint average.  The
        # midpoint form assumes the three points are evenly spaced, which was
        # true while the V_CE axis was always linear and stopped being true
        # when vce_warp arrived: with points crowded toward zero, a plain
        # second difference reads the SPACING as chop and reports a smooth
        # curve as ragged.  This form reduces to the midpoint when the spacing
        # is even, so earlier numbers remain comparable.
        dev = []
        for i in range(1, len(ic) - 1):
            span = v[i + 1] - v[i - 1]
            if span <= 0:
                continue
            f = (v[i] - v[i - 1]) / span
            dev.append(abs(ic[i] - (ic[i - 1] + (ic[i + 1] - ic[i - 1]) * f)))
        if not dev:
            continue
        mean_ic = sum(ic) / len(ic)
        out.append((c, pts[0][2], mean_ic, sum(dev) / len(dev)))
    return out


print("%-44s %6s %9s %12s %10s"
      % ("file", "curve", "vbe_cmd", "mean_ic_mA", "chop_ppm"))
print("-" * 86)
for path in sys.argv[1:]:
    short = path.split("/")[-1].split("\\")[-1]
    for c, vbe, mean_ic, d in chop(path):
        print("%-44s %6d %9.3f %12.4f %10.0f"
              % (short, c, vbe, mean_ic * 1e3, d / mean_ic * 1e6))
    print()
