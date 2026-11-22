#!/usr/bin/env python3
"""Hold a transistor's collector current with a servo, so power stops moving.

    python tools/isothermal.py <port> --dut-connected --ic 5.0 --vce 4.0

WHAT IS WRONG WITH A FIXED BIAS, which is what every measurement here has used
so far.  At fixed V_BE the collector current rises about 7.7% per degree, so
P = V_CE x I_C rises as the device warms, which warms it further.  The loop
gain is V_CE x I_C x tempco.IC_PER_C x theta_JA.  Measured on this BD139 it passes 1
near 17 mA at 8 V, and a run at that bias doubled its current in 150 s without
settling.  Below the threshold it does settle, but the power still drifts - in
the 4 V run it went 16.9 to 19.4 mW - so the step response is not a response
to a step.

WHAT THE SERVO CHANGES.  Adjusting V_BE to hold I_C at a target makes BOTH
factors of P constant, so the drive really is a step and the feedback term is
gone.  There is no runaway condition at any power, which lifts the ceiling
that confined the fixed-bias runs to 19 mW and 2 degC.

AND IT HANDS BACK THE STANDARD THERMOMETER.  With I_C held, V_BE becomes the
temperature-sensitive parameter of MIL-STD-883 Method 1012: about -2 mV per
degree, falling as the junction warms.  So the servo's own control effort IS
the measurement, which is a pleasing economy - the thing it does to hold the
current steady is the thing being recorded.

WHY THE LOOP CONVERGES IN A COUPLE OF STEPS.  I_C is exponential in V_BE, so
the correction is logarithmic rather than proportional:

    dV_BE = VT * ln(target / measured)

with VT about 26 mV at room temperature.  A factor-of-two error is one 18 mV
step, not a hundred small ones.  Damped slightly because VT is itself only
known to a few percent and the measurement has noise.

--isothermal ADDS AN OUTER LOOP that trims V_CE to hold V_BE - that is, to
hold the junction temperature - and reports the power needed to sustain it.
That is the actual isothermal experiment: theta_JA falls out of the power
required to maintain a chosen rise, with no waiting for a transient to settle
and no extrapolation.  The two loops barely interact because a transistor's
output characteristic is flat: V_CE moves I_C by microamps per volt, while
V_BE moves it by a factor of ten per 60 mV.
"""

import argparse
import atexit
import math
import signal
import sys
import time

import serial

try:
    sys.stdout.reconfigure(line_buffering=True)
except Exception:
    pass

import tempco

VT = 0.0259          # thermal voltage, volts


def readlines_for(sp, seconds):
    out, end = [], time.time() + seconds
    while time.time() < end:
        raw = sp.readline()
        if raw:
            s = raw.decode("ascii", "replace").strip()
            if s:
                out.append(s)
    return out


def send(sp, cmd, wait=0.3):
    sp.write((cmd + "\n").encode("ascii"))
    sp.flush()
    return readlines_for(sp, wait)


def parse_r(lines, slot):
    for ln in lines:
        f = ln.split()
        if len(f) >= 9 and f[0] == "r" and f[1] == str(slot):
            return (int(f[2]), int(f[3]), float(f[4]), float(f[5]), int(f[8]))
    return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("port")
    ap.add_argument("--dut-connected", action="store_true")
    ap.add_argument("--base-slot", type=int, default=1)
    ap.add_argument("--coll-slot", type=int, default=0)
    ap.add_argument("--ic", type=float, default=5.0, help="target I_C in mA")
    ap.add_argument("--vce", type=float, default=4.0)
    ap.add_argument("--vbe-start", type=float, default=0.62)
    ap.add_argument("--ilim-c", type=float, default=0.035)
    ap.add_argument("--ilim-b", type=float, default=0.005)
    ap.add_argument("--run-s", type=float, default=240.0)
    ap.add_argument("--vce-low", type=float, default=0.4,
                    help="the approximated zero; must stay clear of V_CE(sat) "
                         "or I_C stops being a thermometer")
    ap.add_argument("--base-s", type=float, default=120.0)
    ap.add_argument("--relax-s", type=float, default=240.0)
    # 0.35, NOT 0.7.  At 0.7 the loop alternated between two states 0.7 mV
    # apart in V_BE - 0.36 degC of pure servo ripple on a 2 degC signal, which
    # would have been read as temperature.
    #
    # The cause is delay, not gain alone: each correction is applied about
    # 1.6 s before its effect can be seen, because a group read is a discard
    # pass, a 160 ms conversion and a collect pass.  A loop that corrects the
    # full error every cycle while seeing it one cycle late oscillates.  Half
    # the correction per cycle still converges in a handful of steps - the
    # acquisition above took five - because the correction is logarithmic.
    ap.add_argument("--gain", type=float, default=0.35,
                    help="damping on the log correction; above ~0.5 the loop "
                         "hunts, because its measurement lags by one cycle")
    # HOLD THE POWER BY MOVING V_CE, AND LEAVE V_BE ALONE.
    #
    # Servoing V_BE to hold I_C works, and it destroys the measurement.  The
    # thermometer in that arrangement is V_BE itself, which is set by a DAC
    # whose step is 685 uV - 0.34 degC at 2 mV per degree.  Measured: the
    # temperature column came out quantized in 0.36 degC steps on a 2 degC
    # signal.  The thermometer had become the DAC.
    #
    # Holding the power with V_CE instead leaves V_BE fixed, so I_C stays free
    # to move with temperature and is read by the converter at 6.5 nA - about
    # 2e-5 degC on 5 mA.  Four orders of magnitude better, for the same
    # constant-power property, because V_CE's own 685 uV step is 0.017% of 4 V
    # and power does not care.
    #
    # The general shape: servo the variable you are NOT using as the
    # instrument.
    ap.add_argument("--hold-power", action="store_true",
                    help="trim V_CE to hold V_CE x I_C constant, with V_BE "
                         "fixed; keeps I_C as a fine thermometer")
    ap.add_argument("--isothermal", action="store_true",
                    help="add the outer loop that trims V_CE to hold V_BE")
    ap.add_argument("--rise-c", type=float, default=3.0,
                    help="junction rise to hold, in degC, with --isothermal")
    args = ap.parse_args()

    if not args.dut_connected:
        print("isothermal: refusing to run without --dut-connected",
              file=sys.stderr)
        return 2

    b, c = args.base_slot, args.coll_slot
    both = (1 << b) | (1 << c)
    target = args.ic / 1e3

    sp = serial.Serial(args.port, 115200, timeout=0.15)
    time.sleep(0.4)
    sp.reset_input_buffer()

    def panic_safe(*_):
        try:
            sp.write(b"X\n")
            sp.flush()
        except Exception:
            pass

    atexit.register(panic_safe)
    for s in (signal.SIGINT, signal.SIGTERM):
        try:
            signal.signal(s, lambda *_: (panic_safe(), sys.exit(1)))
        except Exception:
            pass

    def read():
        lines = send(sp, "R %d" % both, 1.2)
        return parse_r(lines, c), parse_r(lines, b)

    vbe = args.vbe_start
    vce = args.vce
    try:
        if [l for l in send(sp, "?", 1.0)
                if l.startswith("# slot") and "en=1" in l]:
            print("isothermal: a channel is already enabled", file=sys.stderr)
            return 3

        hold_ms = int(min(args.base_s + args.run_s + args.relax_s + 300.0,
                          3600.0) * 1000)
        send(sp, "S %d %.6f %.6f %.6f" % (c, vce, args.ilim_c, args.ilim_c))
        send(sp, "S %d %.6f %.6f %.6f" % (b, vbe, args.ilim_b, args.ilim_b))
        send(sp, "E %d 1 %d" % (c, hold_ms))
        send(sp, "E %d 1 %d" % (b, hold_ms))

        # --- acquire the target before the device has warmed ----------------
        # Done first and fast, because the V_BE recorded here is the COLD
        # reference the whole temperature scale is measured against.  Every
        # degree reported later is (vbe_cold - vbe) / 2 mV.
        # Printed with every run, not buried in a module nobody opens: every
        # degC below passes through a coefficient that has not been measured,
        # and a number is only as trustworthy as the caveat traveling with it.
        print("   tempco: " + tempco.note())
        print("acquiring %.3f mA ..." % args.ic)
        vbe_cold = None
        # Lower gain needs more steps to acquire - 0.35 converges in about
        # 15 where 0.7 took 5 - so the budget is generous.  Running out here
        # is not a failure of the servo, only of the allowance.
        for i in range(40):
            r, rb = read()
            if not r or not rb:
                continue
            ic = r[3]
            if ic <= 0:
                vbe += 0.010
            else:
                vbe += args.gain * VT * math.log(target / ic)
            vbe = max(0.40, min(0.80, vbe))
            send(sp, "S %d %.6f %.6f %.6f" % (b, vbe, args.ilim_b, args.ilim_b))
            err = (ic / target - 1.0) * 100.0
            print("   step %2d  vbe=%.5f  ic=%8.5f mA  err=%+6.2f%%"
                  % (i + 1, vbe, ic * 1e3, err))
            if abs(err) < 0.5:
                vbe_cold = rb[2]
                break
        if vbe_cold is None:
            print("did not converge; widen --vbe-start or lower --ic")
            return 4
        print("   locked. cold V_BE = %.5f V" % vbe_cold)

        if args.hold_power:
            # ---------------------------------------------------------------
            # A STEP STIMULUS NEEDS A BASELINE TAKEN BEFORE IT, which the
            # previous version did not have: it captured its reference AFTER
            # the acquisition loop had already run the device at full power
            # for up to a minute, so the response was measured against a
            # point already partway up itself.  It read 0.97 degC where the
            # fixed-bias run saw 2.05 degC at the same power.
            #
            # ZERO IS APPROXIMATED, NOT REACHED, and it does not need to be
            # reached.  Measuring at all requires some bias - the thermometer
            # IS a current - so the off state is a low power rather than no
            # power.  That costs nothing, because theta comes from a
            # DIFFERENCE:
            #
            #     theta = (T_on - T_off) / (P_on - P_off)
            #
            # whatever residual rise the measurement bias causes is present in
            # both states and cancels.  The off state has to be known and
            # steady, not small.
            #
            # THE FLOOR IS NOT NOISE, IT IS SATURATION.  V_CE cannot go much
            # below 0.2 V because the collector enters saturation there -
            # measured on this part at 0.13 V at 0.7 mA and 0.17 V at 7 mA -
            # and inside saturation I_C stops being independent of V_CE and
            # becomes a function of the stimulus instead of of temperature.
            # The thermometer would be reading the thing being stepped.
            # 0.4 V keeps clear of it.
            # ---------------------------------------------------------------
            print("\n=== phase 1: baseline at V_CE = %.2f V, %.0f s ==="
                  % (args.vce_low, args.base_s))
            send(sp, "S %d %.6f %.6f %.6f"
                 % (c, args.vce_low, args.ilim_c, args.ilim_c))
            tb = time.time()
            base = []
            while time.time() - tb < args.base_s:
                r, _ = read()
                if r:
                    base.append((r[3], r[2] * r[3]))
            if len(base) < 3:
                print("no baseline"); return 5
            # The last third, by which time the low-power state has settled.
            tail = base[len(base) * 2 // 3:]
            ic_cold = sum(x for x, _ in tail) / len(tail)
            p_off = sum(p for _, p in tail) / len(tail)
            print("   settled I_C = %.5f mA at P_off = %.3f mW"
                  % (ic_cold * 1e3, p_off * 1e3))

            print("\n=== phase 2: stimulus on, power held, %.0f s ==="
                  % args.run_s)
            send(sp, "S %d %.6f %.6f %.6f"
                 % (c, args.vce, args.ilim_c, args.ilim_c))
            r0, _ = read()
            p_target = r0[2] * r0[3] if r0 else None
            print("   P_on = %.3f mW, step = %.3f mW"
                  % (p_target * 1e3, (p_target - p_off) * 1e3))
            print("%9s %10s %10s %10s %10s %9s %9s"
                  % ("t_s", "vce_set", "vbe_meas", "ic_mA", "vce_V",
                     "P_mW", "dT_C"))
            print("-" * 76)
        else:
            p_off = 0.0
            r0, _ = read()
            ic_cold = r0[3] if r0 else None
            p_target = None
            print()

        print("%9s %10s %10s %10s %10s %9s %9s"
              % ("t_s", "vbe_set", "vbe_meas", "ic_mA", "vce_V", "P_mW", "dT_C"))
        print("-" * 76)
        t0 = time.time()
        while time.time() - t0 < args.run_s:
            r, rb = read()
            if not r or not rb:
                continue
            ic, vce_m = r[3], r[2]
            vbe_m = rb[2]

            if args.hold_power:
                # Hold V_CE x I_C at the target power by moving V_CE only.
                # I_C is left free, so it remains the thermometer and keeps
                # its 6.5 nA resolution.
                p_now = vce_m * ic
                if p_now > 0 and p_target:
                    vce = max(0.5, min(12.0,
                                       vce + args.gain * (p_target - p_now) / ic))
                    send(sp, "S %d %.6f %.6f %.6f"
                         % (c, vce, args.ilim_c, args.ilim_c))
                dT = (ic / ic_cold - 1.0) / tempco.IC_PER_C if ic_cold else 0.0
                print("%9.2f %10.5f %10.5f %10.5f %10.4f %9.3f %9.3f"
                      % (time.time() - t0, vce, vbe_m, ic * 1e3, vce_m,
                         p_now * 1e3, dT))
                continue

            # inner loop: hold I_C, which holds P
            if ic > 0:
                vbe += args.gain * VT * math.log(target / ic)
                vbe = max(0.40, min(0.80, vbe))
                send(sp, "S %d %.6f %.6f %.6f"
                     % (b, vbe, args.ilim_b, args.ilim_b))
            dT = (vbe_cold - vbe_m) / abs(tempco.VBE_PER_C)
            # outer loop: trim the power to hold that rise
            if args.isothermal:
                err_c = dT - args.rise_c
                vce = max(0.5, min(12.0, vce - 0.25 * err_c))
                send(sp, "S %d %.6f %.6f %.6f"
                     % (c, vce, args.ilim_c, args.ilim_c))
            print("%9.2f %10.5f %10.5f %10.5f %10.4f %9.3f %9.2f"
                  % (time.time() - t0, vbe, vbe_m, ic * 1e3, vce_m,
                     vce_m * ic * 1e3, dT))

        if args.hold_power:
            # -------------------------------------------------------------
            # PHASE 3: stimulus off, and the relaxation watched CONTINUOUSLY
            # rather than sampled by probes.
            #
            # This is what the low off state buys.  Going to a true zero
            # would end the measurement, because the thermometer is a
            # current; going to a small one keeps the instrument alive while
            # the stimulus is effectively removed, so the whole relaxation is
            # one record instead of five points each costing a resoak.
            #
            # It is also the curve worth trusting.  With the stimulus off
            # there is no term by which temperature feeds back into power, so
            # the time constants here are the system's own - unlike the
            # response to the step, where holding power constant is exactly
            # what the servo had to work to achieve.
            # -------------------------------------------------------------
            print("\n=== phase 3: stimulus off, relaxation, %.0f s ==="
                  % args.relax_s)
            send(sp, "S %d %.6f %.6f %.6f"
                 % (c, args.vce_low, args.ilim_c, args.ilim_c))
            tr = time.time()
            while time.time() - tr < args.relax_s:
                r, rb = read()
                if not r:
                    continue
                ic = r[3]
                dT = (ic / ic_cold - 1.0) / tempco.IC_PER_C if ic_cold else 0.0
                print("%9.2f %10s %10.5f %10.5f %10.4f %9.3f %9.3f"
                      % (time.time() - tr, "off", rb[2] if rb else 0.0,
                         ic * 1e3, r[2], r[2] * ic * 1e3, dT))
    finally:
        send(sp, "E %d 0" % b, 0.3)
        send(sp, "E %d 0" % c, 0.3)
        send(sp, "X", 0.5)
        print("\noutputs safe (X sent)")
        sp.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
