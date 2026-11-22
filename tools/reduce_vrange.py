#!/usr/bin/env python3
"""Reduce a vmaxprobe capture to gain error, offset error and the ceiling.

    python tools/reduce_vrange.py <capture.txt> [linear_limit_V]

Fits measured against commanded over the LINEAR REGION ONLY - points past the
onset of compression would drag the fit and understate the gain error, which
is the number a two-point calibration would remove.  The limit defaults to
12.0 V because compression was observed above about 13 V on both channels;
pass a smaller one to check the fit is not sensitive to where the line is
drawn.

Reports the residual about the fit separately from the gain and offset, since
only the residual is irreducible: gain and offset are what calibration fixes,
and the residual is what is left afterward.
"""

import re
import sys

PATH = sys.argv[1]
LIMIT = float(sys.argv[2]) if len(sys.argv) > 2 else 12.0

ROW = re.compile(r"^\s*(-?\d+\.\d+)\s+(-?\d+\.\d+)\s+(-?\d+\.\d+)\s+"
                 r"(-?\d+)\s+(\d)\s+(\d+)")

sections = {}
name = None
for ln in open(PATH):
    if "ramp ===" in ln:
        name = ln.strip().strip("= ").strip()
        sections[name] = []
        continue
    m = ROW.match(ln)
    if m and name:
        sections[name].append((float(m.group(1)), float(m.group(2)),
                               int(m.group(4)), int(m.group(5)),
                               int(m.group(6))))


def fit(xs, ys):
    n = len(xs)
    mx = sum(xs) / n
    my = sum(ys) / n
    sxx = sum((x - mx) ** 2 for x in xs)
    sxy = sum((x - mx) * (y - my) for x, y in zip(xs, ys))
    b = sxy / sxx
    a = my - b * mx
    resid = [y - (a + b * x) for x, y in zip(xs, ys)]
    rms = (sum(r * r for r in resid) / n) ** 0.5
    return a, b, rms, max(abs(r) for r in resid)


print("%-26s %10s %12s %11s %11s %10s" % (
    "ramp", "ceiling_V", "gain_err_%", "offset_mV", "resid_rms_uV", "n_fit"))
print("-" * 86)

for name, rows in sections.items():
    if not rows:
        continue
    lin = [(c, m) for (c, m, _code, _vok, _fl) in rows if abs(c) <= LIMIT]
    ceiling = max(rows, key=lambda r: abs(r[1]))[1]
    anyovr = any(fl & 0x0001 for (_c, _m, _k, _v, fl) in rows)
    notok = any(v == 0 for (_c, _m, _k, v, _f) in rows)
    if len(lin) < 3:
        print("%-26s %10.4f   (too few linear points)" % (name, ceiling))
        continue
    a, b, rms, worst = fit([x for x, _ in lin], [y for _, y in lin])
    print("%-26s %10.4f %12.4f %11.3f %11.1f %10d"
          % (name, ceiling, (b - 1.0) * 100.0, a * 1e3, rms * 1e6, len(lin)))
    if anyovr:
        print("    NOTE: voltage overrange flag set on at least one point")
    if notok:
        print("    NOTE: vok was clear on at least one point")
    print("    worst residual in the fitted region: %.1f uV" % (worst * 1e6))
