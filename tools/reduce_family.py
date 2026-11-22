#!/usr/bin/env python3
"""Reduce a stored curve family to one beta figure per curve.

    python tools/reduce_family.py <points.csv> [vce_at]

Reports, per curve, the measured beta at the V_CE nearest `vce_at` (default
4 V), plus the span of I_B across the curve - which is the quantity that
distinguishes a correctly connected device from a reverse-connected one.

WHY I_B SPAN AND NOT JUST BETA: a low beta has several innocent explanations
(low current, a different part, a hot device).  I_B collapsing and changing
sign as V_CE rises has only one: the junction taking the reverse bias is
breaking down, which on a reverse-connected BJT is the base-emitter junction
at BV_EBO rather than the base-collector junction at BV_CBO.  So the span is
the discriminator and the beta is the corroboration.

The first point of every curve is EXCLUDED from the span.  At V_CE commanded
to zero the device is in hard saturation with both junctions forward-biased,
so I_B there is legitimately several times its active-region value and would
dominate a span that is trying to describe the active region.
"""

import csv
import sys

PATH = sys.argv[1]
VCE_AT = float(sys.argv[2]) if len(sys.argv) > 2 else 4.0

curves = {}
with open(PATH, newline="") as fh:
    for row in csv.DictReader(fh):
        c = int(row["curve"])
        curves.setdefault(c, []).append({
            "vbe_cmd": float(row["vbe_cmd"]),
            "vce": float(row["vce"]),
            "vbe": float(row["vbe"]),
            "ib": float(row["ib"]),
            "ic": float(row["ic"]),
            "clamp": int(row["clamp"]),
        })

print("%-5s %-8s %-9s %-9s %-8s %-22s %s"
      % ("curve", "vbe_cmd", "vce", "ic_mA", "beta", "ib_uA span (active)",
         "clamped"))

for c in sorted(curves):
    pts = sorted(curves[c], key=lambda p: p["vce"])
    near = min(pts, key=lambda p: abs(p["vce"] - VCE_AT))
    beta = near["ic"] / near["ib"] if near["ib"] else float("nan")

    active = pts[1:]                      # drop the saturation corner
    ibs = [p["ib"] * 1e6 for p in active]
    span = "%8.2f .. %8.2f" % (min(ibs), max(ibs))

    print("%-5d %-8.4f %-9.4f %-9.5f %-8.1f %-22s %d"
          % (c, near["vbe_cmd"], near["vce"], near["ic"] * 1e3, beta, span,
             sum(p["clamp"] for p in pts)))
