#!/usr/bin/env python3
"""Calibrate the source current limit against a known load.

    python tools/ilimprobe.py <port> <slot> --r-load 1000 --outputs-open-except-load

HOW IT WORKS.  Force a voltage the load cannot draw within the limit - 12 V
into 1 kohm wants 12 mA - and the limiter becomes the operating point: it holds
the current at its setting and the OUTPUT VOLTAGE SAGS to whatever that
implies.  So the measured current is the limit itself, and sweeping the setting
calibrates i_src_pullup_lsb directly.

WHAT THIS CANNOT DO, AND WHY IT IS STATED RATHER THAN INFERRED.  A setting the
load can satisfy is never reached, so those points measure the RESISTOR, not
the limiter.  With R ohm and a ceiling of about 13.7 V the highest testable
limit is 13.7/R amps - 13.7 mA at 1 kohm.  The project's compliance window
runs to 20 mA, so the top third of it stays untested here and is reported as
untested rather than extrapolated.  Reaching 20 mA needs R <= 685 ohm.

A setting is only believed when the channel is CONFIRMED to be in compliance,
which means the output voltage sagged well below what was commanded.  Reading
back a current equal to the setting proves nothing on its own: an unlimited
channel driving a load that happens to draw that much looks identical.
"""

import argparse
import sys
import time

import serial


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
    ap.add_argument("--r-load", type=float, default=None,
                    help="load resistance in ohm; omit with --short")
    ap.add_argument("--short", action="store_true",
                    help="the output terminals are shorted together")
    ap.add_argument("--outputs-open-except-load", action="store_true")
    ap.add_argument("--force-v", type=float, default=12.0)
    ap.add_argument("--from-ma", type=float, default=1.0)
    ap.add_argument("--step-ma", type=float, default=1.0)
    ap.add_argument("--to-ma", type=float, default=41.0,
                    help="highest limit to command; the DAC code range ends "
                         "near 41.3 mA")
    args = ap.parse_args()
    if (args.r_load is None) == (not args.short):
        print("ilimprobe: give exactly one of --r-load or --short",
              file=sys.stderr)
        return 2

    if not args.outputs_open_except_load:
        print("ilimprobe: refusing to run without --outputs-open-except-load.",
              file=sys.stderr)
        return 2

    if args.short:
        # A SHORT LIFTS THE OHM'S-LAW CEILING.  With a resistor the highest
        # testable limit is v_ceiling/R, because past that the load cannot draw
        # the current and the limiter never engages.  Shorted, the limiter is
        # the operating point at EVERY setting, so the whole range to the DAC's
        # own end is reachable.
        #
        # It is also the cleanest place to measure current: the output sits at
        # I x 10 ohm, a few hundred millivolts, so the cross-coupling term
        # vcode x rout is near its zero-volt value and contributes least
        # uncertainty.  Against a resistor that term sits in the middle of the
        # measurement.
        #
        # THE COST IS DISSIPATION, AND IT MOVES INTO THE AMPLIFIER.  Shorted,
        # the LT1970A drops nearly the full rail at the full current - about
        # 0.6 W at 40 mA.  That is its design duty and 40 mA is a twelfth of
        # its rating, but it is roughly seven times the resistor method's
        # amplifier dissipation, so this sequences low to high and never
        # dwells.  There is no Tm verb in this slave, so there is no die
        # temperature to watch; stepping quickly is the whole mitigation.
        top = args.to_ma
        print("output SHORTED, forced at %.1f V -> the limiter is the "
              "operating point at every setting" % args.force_v)
        print("stepping %.1f to %.1f mA; about %.2f W in the LT1970A at the top"
              % (args.from_ma, top, 15.0 * top / 1e3))
    else:
        # Stop one step short of what the load can satisfy at the forced
        # voltage: beyond that the limiter never engages and the point is
        # meaningless.
        top = min(args.to_ma, args.force_v / args.r_load * 1e3)
        print("load %.1f ohm forced at %.1f V -> the load wants %.2f mA"
              % (args.r_load, args.force_v, args.force_v / args.r_load * 1e3))
        print("limits above about %.2f mA cannot be tested with this load"
              % top)
    print()

    sp = serial.Serial(args.port, 115200, timeout=0.15)
    time.sleep(0.4)
    sp.reset_input_buffer()

    rows = []
    try:
        if [ln for ln in send(sp, "?", 1.0)
                if ln.startswith("# slot") and "en=1" in ln]:
            print("ilimprobe: a channel is already enabled", file=sys.stderr)
            return 3

        print("%9s %10s %11s %11s %9s %s"
              % ("set_mA", "meas_mA", "err_uA", "v_meas", "sag_V", "in compliance"))
        print("-" * 70)
        # Shorted, every setting up to the top is reachable.  Against a
        # resistor, stop half a step short of what the load can satisfy.
        limit = top + 1e-9 if args.short else top - 0.5
        want = args.from_ma
        while want <= limit:
            a = want / 1e3
            rep = send(sp, "S %d %.6f %.6f %.6f"
                       % (args.slot, args.force_v, a, a), 0.3)
            if not any(ln.startswith("s ") for ln in rep):
                print("%9.3f  REFUSED: %s" % (want, "; ".join(rep)))
                break
            send(sp, "E %d 1" % args.slot, 0.3)
            time.sleep(0.40)
            r = parse_r(send(sp, "R %d" % (1 << args.slot), 1.2), args.slot)
            if r:
                _vc, _ic, volts, amps, _fl = r
                sag = args.force_v - volts
                # In compliance means the output could NOT reach its setpoint.
                # 50 mV is the same threshold the sweep engine uses for its
                # clamp flag.
                incomp = sag > 0.050
                print("%9.3f %10.4f %11.1f %11.5f %9.3f %s"
                      % (want, amps * 1e3, (amps - a) * 1e6, volts, sag,
                         "yes" if incomp else "NO - load-limited, ignored"))
                if incomp:
                    rows.append((a, amps))
            want += args.step_ma
        send(sp, "E %d 0" % args.slot, 0.3)
    finally:
        send(sp, "X", 0.5)
        print("\noutputs safe (X sent)")
        sp.close()

    if len(rows) < 3:
        print("too few points in compliance to fit")
        return 1

    a0, b, rms = fit([x for x, _ in rows], [y for _, y in rows])
    print()
    print("Fit of measured against commanded limit, %d point(s) in compliance:"
          % len(rows))
    print("  scale error : %+.3f %%" % ((b - 1.0) * 100.0))
    print("  offset      : %+.2f uA" % (a0 * 1e6))
    print("  residual    : %.2f uA rms" % (rms * 1e6))
    print()
    print("  tested range: %.2f .. %.2f mA"
          % (rows[0][0] * 1e3, rows[-1][0] * 1e3))
    if rows[-1][0] * 1e3 < 20.0:
        print("  UNTESTED    : above %.2f mA, to the 20 mA project ceiling"
              % (rows[-1][0] * 1e3))
    else:
        print("  the 20 mA project ceiling is covered; the DAC's own range "
              "ends near 41.3 mA")
    print()
    print("NOTE: the limit is calibrated against i_meas, not against an "
          "absolute.\n      i_meas itself was tied to a 0.01% reference "
          "separately; see\n      docs/envelope-2026-11-21.md section 4.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
