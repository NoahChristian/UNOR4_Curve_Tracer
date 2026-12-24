#!/usr/bin/env python3
"""Fit i_meas_rout AND i_meas_offset together, from an open output.

    python tools/offstatefit.py <port> --outputs-open [--slots 0,1]

THE MEASUREMENT.  With nothing connected, the DUT current is zero at every
voltage, so the current channel is reading only what the feedback and sense
dividers push through the shunt - which is exactly what i_meas_rout exists to
cancel.  Setting the conversion to zero:

    amps = (icode + vcode*rout - i_meas_offset) * i_meas_lsb  ==  0
    =>  icode = i_meas_offset - vcode * rout

So a straight-line fit of icode against vcode gives BOTH constants directly:

    i_meas_offset =  intercept
    i_meas_rout   = -slope

WHY BOTH AT ONCE, WHICH IS THE WHOLE POINT.  At any single operating voltage
the two are DEGENERATE - moving either shifts the reading identically - so a
measurement that pins one while assuming the other is not measuring either.
This was learned the expensive way: i_meas_rout was once fitted from a 1 kohm
load with i_meas_offset taken on trust, written to a board, and it put the base
current at 2.5 uA where it should have been 30, with beta reading 659 on a
BD139.  The pair comes from one fit or not at all.

NOTHING HERE DEPENDS ON AN LSB SIZE.  The fit is in RAW CODES on both axes, so
it is unaffected by any error in i_meas_lsb or v_meas_lsb - which matters,
because i_meas_lsb is itself still an uncalibrated typical.  A fit that needed
it would be circular.

COMPRESSION DOES NOT MATTER EITHER, because the fit uses the MEASURED vcode
rather than the commanded voltage.  All the sweep has to do is produce a spread
of codes; whether the output reached its setpoint is irrelevant.
"""

import argparse
import sys
import time

import serial

I_MEAS_LSB_TYP = -6.53871801e-09
ROUT_TYP = 0.00813102536
IOFF_TYP = -2420.0


def readlines_for(sp, seconds):
    out, end = [], time.time() + seconds
    while time.time() < end:
        raw = sp.readline()
        if raw:
            s = raw.decode("ascii", "replace").strip()
            if s:
                out.append(s)
    return out


def send(sp, cmd, wait=0.35):
    sp.write((cmd + "\n").encode("ascii"))
    sp.flush()
    return readlines_for(sp, wait)


def parse_r(lines, slot):
    for ln in lines:
        f = ln.split()
        if len(f) >= 9 and f[0] == "r" and f[1] == str(slot):
            return (int(f[2]), int(f[3]), float(f[4]), float(f[5]), int(f[8]))
    return None


def fit(xs, ys):
    n = len(xs)
    mx, my = sum(xs) / n, sum(ys) / n
    sxx = sum((x - mx) ** 2 for x in xs)
    b = sum((x - mx) * (y - my) for x, y in zip(xs, ys)) / sxx
    a = my - b * mx
    res = [y - (a + b * x) for x, y in zip(xs, ys)]
    rms = (sum(r * r for r in res) / n) ** 0.5
    return a, b, rms, max(abs(r) for r in res), sxx


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("port")
    ap.add_argument("--outputs-open", action="store_true",
                    help="confirm NOTHING is connected to either output")
    ap.add_argument("--slots", default="0,1")
    ap.add_argument("--from-v", type=float, default=-12.0)
    ap.add_argument("--to-v", type=float, default=12.0)
    ap.add_argument("--step-v", type=float, default=1.0)
    ap.add_argument("--ilim", type=float, default=0.001,
                    help="low on purpose: with nothing connected no current "
                         "should flow, and a low limit bounds the damage if "
                         "something is connected after all")
    args = ap.parse_args()

    if not args.outputs_open:
        print("offstatefit: refusing to run without --outputs-open.\n"
              "This drives each channel across its full range with the output "
              "enabled.", file=sys.stderr)
        return 2

    slots = [int(s) for s in args.slots.split(",") if s.strip()]
    sp = serial.Serial(args.port, 115200, timeout=0.15)
    time.sleep(0.4)
    sp.reset_input_buffer()

    results = {}
    try:
        st = send(sp, "?", 1.0)
        if [l for l in st if l.startswith("# slot") and "en=1" in l]:
            print("offstatefit: a channel is already enabled", file=sys.stderr)
            return 3

        for slot in slots:
            print("=== slot %d ===" % slot)
            send(sp, "S %d 0.000000 %.6f %.6f" % (slot, args.ilim, args.ilim),
                 0.3)
            send(sp, "E %d 1" % slot, 0.3)

            print("%8s %12s %12s %12s %11s"
                  % ("cmd_V", "v_meas", "vcode", "icode", "amps_typ_uA"))
            print("-" * 60)
            rows = []
            v = args.from_v
            while v <= args.to_v + 1e-9:
                rep = send(sp, "S %d %.6f %.6f %.6f"
                           % (slot, v, args.ilim, args.ilim), 0.3)
                if not any(l.startswith("s ") for l in rep):
                    print("%8.3f  REFUSED: %s" % (v, "; ".join(rep)))
                    v += args.step_v
                    continue
                time.sleep(0.30)
                r = parse_r(send(sp, "R %d" % (1 << slot), 1.2), slot)
                if r:
                    vcode, icode, volts, amps, _fl = r
                    print("%8.3f %12.5f %12d %12d %11.3f"
                          % (v, volts, vcode, icode, amps * 1e6))
                    rows.append((vcode, icode))
                v += args.step_v
            send(sp, "E %d 0" % slot, 0.3)

            if len(rows) < 5:
                print("  too few points to fit\n")
                continue
            xs = [float(x) for x, _ in rows]
            ys = [float(y) for _, y in rows]
            a, b, rms, worst, sxx = fit(xs, ys)
            rout, ioff = -b, a
            # Standard error on the slope, converted to a rout uncertainty.
            serr = rms / (sxx ** 0.5)
            results[slot] = (rout, ioff, rms, worst, serr, len(rows))
            print()
            print("  i_meas_rout   = %.6f   (typical %.6f, %+.1f%%)"
                  % (rout, ROUT_TYP, (rout / ROUT_TYP - 1) * 100))
            print("  i_meas_offset = %+.1f codes   (typical %+.0f)"
                  % (ioff, IOFF_TYP))
            print("  fit residual  = %.1f codes rms, %.1f worst  (%d points)"
                  % (rms, worst, len(rows)))
            print("                = %.1f nA rms, %.1f nA worst"
                  % (rms * abs(I_MEAS_LSB_TYP) * 1e9,
                     worst * abs(I_MEAS_LSB_TYP) * 1e9))
            print("  slope precision: rout +/- %.6f" % serr)
            # What the typicals cost, as a current error across the sweep.
            span = max(xs) - min(xs)
            err = span * (ROUT_TYP - rout) * abs(I_MEAS_LSB_TYP)
            print("  using the typicals instead would slope the reading by "
                  "%.1f uA across this sweep" % (err * 1e6))
            print()
    finally:
        send(sp, "X", 0.5)
        print("outputs safe (X sent)")
        sp.close()

    if results:
        print()
        print("put into the board file of the board in each slot, "
              "cal/<unit_id>.json, for tools/writecal.py:")
        for slot, (rout, ioff, _r, _w, _s, _n) in sorted(results.items()):
            print('  slot %d: "i_meas_rout": %.6f, "i_meas_offset": %.0f,'
                  % (slot, rout, round(ioff)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
