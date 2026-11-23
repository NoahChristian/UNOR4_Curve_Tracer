#!/usr/bin/env python3
"""Reduce a stored curve family to one beta figure per curve.

    python tools/reduce_family.py <points.csv> [vce_at] [--vce-active V]

Reports, per curve, the measured beta at the V_CE nearest `vce_at` (default
4 V), plus the span of I_B across the curve - which is the quantity that
distinguishes a correctly connected device from a reverse-connected one.

WHY I_B SPAN AND NOT JUST BETA: a low beta has several innocent explanations
(low current, a different part, a hot device).  I_B collapsing and changing
sign as V_CE rises has only one: the junction taking the reverse bias is
breaking down, which on a reverse-connected BJT is the base-emitter junction
at BV_EBO rather than the base-collector junction at BV_CBO.  So the span is
the discriminator and the beta is the corroboration.

SATURATION POINTS ARE EXCLUDED FROM THE SPAN, BY VOLTAGE AND NOT BY COUNT.
Below V_CE(sat) both junctions are forward-biased and I_B is legitimately
several times its active-region value, so a saturation point dominates a span
that is trying to describe the active region.

This used to drop `pts[1:]` - the first point and only the first point.  That
is correct on an evenly spaced grid, where V_CE = 0 is the one point in
saturation, and WRONG on a piecewise grid, which exists precisely to put many
points below the knee.  Measured on this bench: run 84 (17 even points) and
run 85 (21 piecewise points) are the same device minutes apart and agree on
beta to within 0.5%, while the old span read `84.34 .. 91.99` uA for run 84
and `82.18 .. 240.48` uA for run 85.  The 240 uA is a saturation current
reported as though it were an active-region one; nothing about the device
changed.

The threshold defaults to 0.4 V, which is the firmware's own `vce_low` - the
value a plan uses for "clear of V_CE(sat)" - so the reduction and the
instrument agree on where the active region starts rather than each carrying
a number of its own.  Override it for a part that saturates higher.

A FILTER THAT REMOVES EVERYTHING REPORTS SO, AND NEVER A NUMBER.  A sweep that
never leaves saturation has no active-region span, and printing the range of
whatever survived would be a figure with no meaning behind it.

The threshold is applied to MEASURED V_CE, not commanded.  A current-limited
point sags below what was asked for, and where it sags under the threshold the
device really is in saturation whatever the plan intended.
"""

import argparse
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from rowreader import bjt_rows        # noqa: E402

# sweep.h's CtPlan.vce_low default.  Named here rather than inlined so the
# next person reads it as a shared constant and not as a tuning knob somebody
# liked the look of.
VCE_ACTIVE_DEFAULT = 0.4

ap = argparse.ArgumentParser(
    description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument("capture")
ap.add_argument("vce_at", nargs="?", type=float, default=4.0,
                help="report beta at the V_CE nearest this (default 4.0)")
ap.add_argument("--vce-active", type=float, default=VCE_ACTIVE_DEFAULT,
                help="exclude points below this V_CE from the I_B span "
                     "(default %.1f, the firmware's vce_low)"
                     % VCE_ACTIVE_DEFAULT)
args = ap.parse_args()

# Through rowreader, which reads both row formats; see tools/rowreader.py on
# why the shape changed and why a column count cannot tell them apart.
curves = {}
for row in bjt_rows(args.capture):
    curves.setdefault(row["curve"], []).append(row)

print("%-5s %-8s %-9s %-9s %-8s %-22s %s"
      % ("curve", "vbe_cmd", "vce", "ic_mA", "beta", "ib_uA span (active)",
         "clamped"))

dropped = 0
for c in sorted(curves):
    pts = sorted(curves[c], key=lambda p: p["vce"])
    near = min(pts, key=lambda p: abs(p["vce"] - args.vce_at))
    beta = near["ic"] / near["ib"] if near["ib"] else float("nan")

    active = [p for p in pts if p["vce"] >= args.vce_active]
    dropped += len(pts) - len(active)
    if active:
        ibs = [p["ib"] * 1e6 for p in active]
        span = "%8.2f .. %8.2f" % (min(ibs), max(ibs))
    else:
        span = "   (none above %.3f V)" % args.vce_active

    print("%-5d %-8.4f %-9.4f %-9.5f %-8.1f %-22s %d"
          % (c, near["vbe_cmd"], near["vce"], near["ic"] * 1e3, beta, span,
             sum(p["clamp"] for p in pts)))

# Said out loud, because a span quietly computed over a different number of
# points than the reader assumes is the whole defect this threshold fixed.
print("\n%d of %d row(s) below V_CE = %.3f V excluded from the span; "
      "beta is a single point and is not affected."
      % (dropped, sum(len(p) for p in curves.values()), args.vce_active))
