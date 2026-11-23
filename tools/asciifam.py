#!/usr/bin/env python3
"""Render a curve family from a capture as text.

    python tools/asciifam.py docs/<capture>.csv [--vce 4.0] [--width 62]

WHY TEXT AND NOT AN IMAGE.  A figure in the README has to be reproducible from
a committed capture by a committed tool, or it is a drawing that agrees with
the data only on the day it was made.  An image also cannot be grepped, cannot
be diffed, and has to be reviewed by eye before every commit - this bench has
already had four real leaks that were pixels.  Text costs none of that and
loses nothing that matters at this size.

It reads either row format through rowreader.py, so a record-0 capture from
before the columns were named by card plots the same way as a current one.

CLAMPED POINTS ARE DRAWN DIFFERENTLY, deliberately, because they are the one
thing on this plot that is not a measurement of the device: the collector
channel hit its compliance limit and the output sagged, so the row says what
the instrument did rather than what the transistor would have done.  Drawing
them with the same glyph would put a plausible flat top on the chart - the
same failure as clipping an overrange sentinel to a number.
"""
import argparse
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from rowreader import bjt_rows          # noqa: E402

GLYPH = "0123456789abcdefgh"
CLAMP = "!"


def family(rows):
    """{curve: [(vce, ic, clamp), ...]} sorted by vce, plus the V_BE seen."""
    out, vbe = {}, {}
    for r in rows:
        out.setdefault(r["curve"], []).append((r["vce"], r["ic"], r["clamp"]))
        vbe.setdefault(r["curve"], r["vbe_cmd"])
    for k in out:
        out[k].sort(key=lambda p: p[0])
    return out, vbe


def beta_at(pts, ib_by_curve, curve, vce):
    """Nearest-point beta, or None when the curve has no usable point."""
    ib = ib_by_curve.get(curve)
    if not ib:
        return None
    best = min(pts, key=lambda p: abs(p[0] - vce))
    if abs(best[0] - vce) > 1.0 or best[2]:
        return None
    return best[1] / ib if ib > 1e-9 else None


def render(fam, width, height, xmax=None):
    # CLIPPED, NOT RESCALED.  --xmax drops the points outside the window
    # rather than squeezing them in, so the current axis rescales to what is
    # actually drawn - which is the entire point of asking for a window: on a
    # piecewise grid the dense region below the break is two columns wide at
    # full scale and the knee is invisible.
    if xmax is not None:
        fam = {k: [p for p in pts if p[0] <= xmax] for k, pts in fam.items()}
        fam = {k: pts for k, pts in fam.items() if pts}

    xs = [p[0] for pts in fam.values() for p in pts]
    ys = [p[1] for pts in fam.values() for p in pts]
    if not xs:
        return ["(no rows)"]

    x0, x1 = min(xs), max(xs)
    y0, y1 = min(0.0, min(ys)), max(ys)
    if x1 <= x0:
        x1 = x0 + 1.0
    if y1 <= y0:
        y1 = y0 + 1.0

    grid = [[" "] * width for _ in range(height)]
    for curve in sorted(fam):
        g = GLYPH[curve % len(GLYPH)]
        for vce, ic, clamp in fam[curve]:
            cx = int(round((vce - x0) / (x1 - x0) * (width - 1)))
            cy = int(round((ic - y0) / (y1 - y0) * (height - 1)))
            # Row 0 is the top of the plot, so the current axis is inverted
            # here rather than at every call site.
            grid[height - 1 - cy][cx] = CLAMP if clamp else g

    # mA on the axis, because a family is read in mA and the label is the one
    # place this tool is allowed to leave SI: every number it computes stays
    # in amps.
    # rstrip because this output is pasted into a committed file, and trailing
    # whitespace on a plot row is invisible noise in a diff for ever after.
    lab = "%6.2f" % (y1 * 1000.0)
    out = [("%s mA |%s" % (lab, "".join(grid[0]))).rstrip()]
    for r in range(1, height):
        out.append(("%6s   |%s" % ("", "".join(grid[r]))).rstrip())
    out.append("%6.2f    +%s" % (y0 * 1000.0, "-" * width))
    # A commanded 0 V reads back as a few hundred microvolts of offset, and
    # "%.1f" of a small negative is "-0.0" - a minus sign that means nothing
    # and invites a reader to wonder what it means.
    lo = 0.0 if abs(x0) < 0.05 else x0
    out.append("%6s     %-*s%s" % ("", width - 8, "%.1f V" % lo, "%.1f V" % x1))
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("capture")
    ap.add_argument("--vce", type=float, default=4.0,
                    help="V_CE at which beta is reported (default 4.0)")
    ap.add_argument("--width", type=int, default=62)
    ap.add_argument("--height", type=int, default=16)
    ap.add_argument("--xmax", type=float,
                    help="plot only up to this V_CE, clipping rather than "
                         "rescaling; for the knee on a piecewise grid")
    args = ap.parse_args()

    rows = bjt_rows(args.capture)
    if not rows:
        print("asciifam: no rows in %s" % args.capture, file=sys.stderr)
        return 1

    fam, vbe = family(rows)

    # I_B per curve, averaged over the rows that are not clamped and not at
    # V_CE = 0: at zero collector volts the base current includes whatever the
    # collector junction is doing, and a clamped row is not the device.
    ib = {}
    for r in rows:
        if r["clamp"] or r["vce_cmd"] <= 0.0:
            continue
        ib.setdefault(r["curve"], []).append(r["ib"])
    ib = {k: sum(v) / len(v) for k, v in ib.items() if v}

    print("%s   %d rows, %d curves" % (os.path.basename(args.capture),
                                       len(rows), len(fam)))
    print()
    for line in render(fam, args.width, args.height, args.xmax):
        print(line)
    print()
    print("curve  V_BE cmd   I_B mean    I_C at %.1f V    beta" % args.vce)
    for curve in sorted(fam):
        b = beta_at(fam[curve], ib, curve, args.vce)
        best = min(fam[curve], key=lambda p: abs(p[0] - args.vce))
        print("  %s    %7.4f V  %8.2f uA  %8.3f mA     %s"
              % (GLYPH[curve % len(GLYPH)], vbe[curve],
                 ib.get(curve, float("nan")) * 1e6, best[1] * 1e3,
                 "%.1f" % b if b else "-"))

    clamped = sum(1 for r in rows if r["clamp"])
    if clamped:
        print()
        print("%d row(s) drawn '%s': the collector channel was at its "
              "compliance limit, so those are the instrument's number and "
              "not the device's." % (clamped, CLAMP))
    return 0


if __name__ == "__main__":
    sys.exit(main())
