#!/usr/bin/env python3
"""Measure the apparent resistance of a known load, to locate the ADC tap.

    python tools/shunttap.py <port> <slot> --r-load 1000.0 --outputs-open-except-load

THE QUESTION.  The demo manual puts the voltage sense divider at "the output of
the LT1970A", which reads as the amplifier side of the 10 ohm shunt.  If that
is right, v_meas includes I x 10 ohm of series error - 200 mV at 20 mA, the
same order as a saturated transistor's Vce - and every output-conductance
number the instrument produces is tilted by it.

THE CONFOUND, AND IT IS NOT SMALL.  Apparent resistance alone CANNOT separate
the tap question from an error in the cross-coupling constant i_meas_rout:

    tap before the shunt :  R_app = R + 10            (constant in v)
    i_meas_rout wrong    :  R_app = R / (1 + k R)     (also constant in v)

Both are a constant multiplicative error, so no single load resistance and no
range of voltages distinguishes them.  Worse, the two are the same size here:
this board's EEPROM is blank, so the slave is using the TYPICAL rout of
0.008131, while an off-state fit on this bench measured 0.005567.  That
difference is worth about 93 uA at 12 V, which against 12 mA is 0.78% - versus
1.0% for a 10 ohm series term on 1000 ohm.

So this script does not pretend to answer the tap question by itself.  It
reports the apparent resistance AND recomputes it over a range of assumed
rout, so the size of the confound is visible rather than buried.  The
decisive measurement is a second channel used as a voltmeter at the same node,
where the quantity compared is two VOLTAGES and rout does not enter.
"""

import argparse
import sys
import time

import serial

# From the slave's own cal line for a blank EEPROM (typicals).  Printed and
# re-checked against the slave's reported amps on every run, so a change in
# either copy shows up as a mismatch instead of a silent wrong answer.
I_MEAS_LSB = -6.53871801e-09
I_MEAS_ROUT_TYP = 0.00813102536
I_MEAS_OFFSET = -2420.0


def amps_from(icode, vcode, rout):
    return (icode + vcode * rout - I_MEAS_OFFSET) * I_MEAS_LSB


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
    rms = (sum((y - (a + b * x)) ** 2 for x, y in zip(xs, ys)) / n) ** 0.5
    return a, b, rms


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("port")
    ap.add_argument("slot", type=int)
    ap.add_argument("--r-load", type=float, required=True)
    ap.add_argument("--outputs-open-except-load", action="store_true")
    ap.add_argument("--vmax", type=float, default=12.0,
                    help="highest voltage to force (default 12, inside the "
                         "linear region; compression starts near 13.4)")
    ap.add_argument("--ilim", type=float, default=0.020)
    ap.add_argument("--v-offset", type=float, default=None,
                    help="this channel's open-circuit voltage offset in mV, "
                         "from tools/reduce_vrange.py; breaks the confound")
    args = ap.parse_args()

    if not args.outputs_open_except_load:
        print("shunttap: refusing to run without --outputs-open-except-load.\n"
              "This drives the channel into the load with the output enabled; "
              "nothing else may be connected.", file=sys.stderr)
        return 2

    pmax = args.vmax * args.vmax / args.r_load
    print("load %.1f ohm, up to %.1f V -> %.2f mA, %.3f W in the resistor"
          % (args.r_load, args.vmax, args.vmax / args.r_load * 1e3, pmax))
    print()

    sp = serial.Serial(args.port, 115200, timeout=0.15)
    time.sleep(0.4)
    sp.reset_input_buffer()

    rows = []
    try:
        st = send(sp, "?", 1.0)
        if [ln for ln in st if ln.startswith("# slot") and "en=1" in ln]:
            print("shunttap: a channel is already enabled", file=sys.stderr)
            return 3

        print("%8s %10s %11s %11s %11s %7s"
              % ("cmd_V", "v_meas", "i_meas_mA", "R_app", "slave_err", "flags"))
        print("-" * 64)
        v = 1.0
        while v <= args.vmax + 1e-9:
            rep = send(sp, "S %d %.6f %.6f %.6f"
                       % (args.slot, v, args.ilim, args.ilim), 0.3)
            if not any(ln.startswith("s ") for ln in rep):
                print("%8.3f  REFUSED: %s" % (v, "; ".join(rep)))
                break
            send(sp, "E %d 1" % args.slot, 0.3)
            time.sleep(0.30)
            r = parse_r(send(sp, "R %d" % (1 << args.slot), 1.2), args.slot)
            if r:
                vcode, icode, volts, amps, flags = r
                # Self-check: our formula against the slave's own answer.  A
                # mismatch means the two copies of the transform disagree, which
                # is the one failure the SI-over-the-link split introduces.
                mine = amps_from(icode, vcode, I_MEAS_ROUT_TYP)
                rapp = volts / amps if amps else float("nan")
                print("%8.3f %10.5f %11.6f %11.3f %11.2e %7d"
                      % (v, volts, amps * 1e3, rapp, mine - amps, flags))
                rows.append((vcode, icode, volts, amps))
            v += 1.0
        send(sp, "E %d 0" % args.slot, 0.3)
    finally:
        send(sp, "X", 0.5)
        print("\noutputs safe (X sent)")
        sp.close()

    if len(rows) < 3:
        return 1

    print()
    print("Fit of v_meas against i_meas - the SLOPE is the apparent resistance,")
    print("and the intercept absorbs any static current offset.")
    print()
    print("%14s %13s %13s %12s %12s"
          % ("assumed rout", "R_app ohm", "R_app - R", "intercept_mV", "rms_uV"))
    print("-" * 70)
    for rout in (0.0, 0.005567, I_MEAS_ROUT_TYP, 0.010, 0.015):
        xs = [amps_from(ic, vc, rout) for (vc, ic, _v, _a) in rows]
        ys = [v for (_vc, _ic, v, _a) in rows]
        a, b, rms = fit(xs, ys)
        tag = ""
        if abs(rout - I_MEAS_ROUT_TYP) < 1e-9:
            tag = "  <- typical, in use"
        elif abs(rout - 0.005567) < 1e-9:
            tag = "  <- off-state fit"
        print("%14.6f %13.3f %13.3f %12.4f %12.1f%s"
              % (rout, b, b - args.r_load, a * 1e3, rms * 1e6, tag))
    print()
    print("A tap on the amplifier side of the shunt would add about +10 ohm.")
    print("Read the column R_app - R, but read it with the confound in mind:")
    print("the spread DOWN this table is the uncertainty rout alone injects.")

    if args.v_offset is None:
        print()
        print("Pass --v-offset <mV> (this channel's open-circuit voltage "
              "offset, from tools/reduce_vrange.py) to break the confound.")
        return 0

    # BREAKING THE CONFOUND.
    #
    # At zero current the fit's intercept must equal the channel's own
    # open-circuit voltage offset, which reduce_vrange.py measures separately
    # with nothing connected.  Changing rout shifts every i_meas and therefore
    # moves that intercept, so there is exactly one rout for which the two
    # agree - and it is found WITHOUT assuming anything about the shunt.
    #
    # Only then does the slope mean anything, because rout and a series
    # resistance are otherwise the same one-parameter family.
    want = args.v_offset / 1e3

    def intercept_at(rout):
        xs = [amps_from(ic, vc, rout) for (vc, ic, _v, _a) in rows]
        ys = [v for (_vc, _ic, v, _a) in rows]
        return fit(xs, ys)

    lo, hi = -0.02, 0.05
    for _ in range(80):                       # bisection, monotone in rout
        mid = 0.5 * (lo + hi)
        if intercept_at(mid)[0] > want:
            lo = mid
        else:
            hi = mid
    rout = 0.5 * (lo + hi)
    a, b, rms = intercept_at(rout)

    # Statistical precision of the slope, so the systematic terms below can be
    # compared against it rather than guessed at.
    xs = [amps_from(ic, vc, rout) for (vc, ic, _v, _a) in rows]
    mx = sum(xs) / len(xs)
    sxx = sum((x - mx) ** 2 for x in xs)
    sigma_b = rms / (sxx ** 0.5)

    print()
    print("=== confound broken by the independently measured v offset ===")
    print("  channel v offset, open circuit : %+.3f mV" % args.v_offset)
    print("  rout that reproduces it        : %.6f" % rout)
    print("  resulting apparent resistance  : %.3f ohm" % b)
    print("  r_series implied               : %+.3f ohm" % (b - args.r_load))
    print("  fit residual / slope precision : %.1f uV / %.4f ohm"
          % (rms * 1e6, sigma_b))
    print()
    print("  a pre-shunt tap predicts       : %+.1f ohm" % 10.0)
    print("  systematic terms of this size:")
    print("    this channel's v gain error  : %+.2f ohm per 0.1%% of gain"
          % (args.r_load * 0.001))
    print("    an unknown i scale error     : %+.2f ohm per 0.1%%"
          % (-args.r_load * 0.001))
    return 0


if __name__ == "__main__":
    sys.exit(main())
