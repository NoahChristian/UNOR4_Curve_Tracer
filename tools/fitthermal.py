#!/usr/bin/env python3
"""Fit a thermal soak and extrapolate back to the instant the bias was applied.

    python tools/fitthermal.py <thermalstep capture> [--delay 2.0]

WHY EXTRAPOLATE.  The first sample cannot be taken at the moment the bias
starts: the converter needs one 150 ms conversion, and the tool spends a
further settle and compliance check before it starts recording.  So the point
recorded as "t = 0, dT = 0" is already some way up the curve, and every
temperature after it is measured from a baseline that is not ambient.  That
makes theta_JA come out LOW.

A fit fixes the part of this that is fixable.  Given dT(t) = C - B*exp(-t/tau)
over the recorded window, the same curve continued backwards gives the rise
that happened before recording began - provided the process being extrapolated
is the one the data actually constrains.

WHAT IT CANNOT FIX, AND THIS IS THE HONEST HALF.  A package has at least two
thermal paths: junction to case, with a time constant in the milliseconds to
tens of milliseconds, and case to ambient, in the tens of seconds.  By the
time the first sample exists the FAST path has already finished - it is a
constant, indistinguishable from the zero reference, and no amount of fitting
recovers a term that is flat across every sample.  Extrapolation reaches the
slow path's missing head, not the fast path at all.

Resolving the fast path needs samples inside its own time constant, which is
why JESD51 thermal testers sample microseconds after the step.  At 150 ms per
conversion this instrument cannot, and that is a limit of the hardware rather
than of the arithmetic.
"""

import argparse
import math
import sys


def read_capture(path):
    rows = []
    for ln in open(path):
        f = ln.split()
        if len(f) == 4:
            try:
                rows.append(tuple(float(x) for x in f))
            except ValueError:
                pass
    # the heating phase only; the recovery table has a different shape
    out, last = [], -1.0
    for r in rows:
        if r[0] < last:
            break
        last = r[0]
        out.append(r)
    return out


def fit_exp(ts, ys):
    """Least squares for y = C - B*exp(-t/tau), scanning tau.

    Linear in C and B once tau is fixed, so a one-dimensional scan is exact
    rather than an optimizer's opinion.
    """
    best = None
    tau = 0.5
    while tau < 400.0:
        xs = [math.exp(-t / tau) for t in ts]
        n = len(xs)
        mx, my = sum(xs) / n, sum(ys) / n
        sxx = sum((x - mx) ** 2 for x in xs)
        if sxx > 0:
            b = sum((x - mx) * (y - my) for x, y in zip(xs, ys)) / sxx
            c = my - b * mx
            ss = sum((y - (c + b * x)) ** 2 for x, y in zip(xs, ys))
            if best is None or ss < best[0]:
                best = (ss, tau, c, -b)
        tau *= 1.01
    ss, tau, C, B = best
    return tau, C, B, math.sqrt(ss / len(ts))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("capture")
    ap.add_argument("--delay", type=float, default=2.0,
                    help="seconds between applying the bias and the first "
                         "recorded sample")
    ap.add_argument("--fast-fraction", type=float, default=0.107,
                    help="share of the total rise carried by the fast path, "
                         "from the recovery probe; an UPPER bound")
    args = ap.parse_args()

    rows = read_capture(args.capture)
    if len(rows) < 10:
        print("not enough heating samples", file=sys.stderr)
        return 1

    ts = [r[0] for r in rows]
    dT = [r[3] for r in rows]
    P = rows[-1][1] / 1000.0 * rows[-1][2]

    tau, C, B, rms = fit_exp(ts, dT)
    print("fit of dT(t) = C - B*exp(-t/tau) over %d samples, %.0f s:"
          % (len(rows), ts[-1]))
    print("   tau = %6.2f s     C = %6.3f degC     B = %6.3f degC"
          % (tau, C, B))
    print("   residual %.4f degC rms" % rms)
    print()

    # Rise already present at the first sample, from the same curve run back.
    missed = B * (math.exp(args.delay / tau) - 1.0)
    print("extrapolating back %.1f s to when the bias was applied:" % args.delay)
    print("   slow-path rise missed before recording   %.3f degC" % missed)
    print("   recorded asymptote                       %.3f degC" % C)
    print("   slow-path total                          %.3f degC" % (C + missed))
    print()

    slow_total = C + missed
    print("%-34s %9s %9s" % ("", "dT_degC", "theta_JA"))
    print("-" * 56)
    print("%-34s %9.3f %7.1f" % ("as recorded, no correction", C, C / P))
    print("%-34s %9.3f %7.1f"
          % ("slow path extrapolated to t=0", slow_total, slow_total / P))
    if 0.0 < args.fast_fraction < 1.0:
        full = slow_total / (1.0 - args.fast_fraction)
        print("%-34s %9.3f %7.1f"
              % ("plus fast path at %.1f%% (bound)" % (args.fast_fraction * 100),
                 full, full / P))
    print()
    print("P = %.4f W, taken at the last sample, which is the one the final"
          % P)
    print("temperature belongs to.")
    print()
    print("The last row is a BOUND, not a measurement: the fast fraction comes")
    print("from a recovery probe no earlier than 0.5 s, which is itself past")
    print("the fast time constant, so it over-states what that path still held.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
