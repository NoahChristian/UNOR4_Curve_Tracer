#!/usr/bin/env python3
"""Measure a DUT's thermal step response and its recovery, at one bias point.

    python tools/thermalstep.py <port> --dut-connected --vbe 0.69 --vce 8.0

WHY A FIXED POINT RATHER THAN A SWEEP.  A curve family confounds thermal drift
with everything else: the bias moves, the visit order scatters, and what comes
out is scatter you have to argue about.  Holding V_BE and V_CE still and
watching I_C against TIME leaves temperature as the only thing changing, so
the trace is the thermal response directly.

I_C IS THE THERMOMETER.  At fixed V_BE a bipolar's collector current rises
about 7.7% per degree - V_BE's -2 mV/degC against a 25.9 mV thermal voltage -
so a 1% change in I_C is 0.13 degC of junction temperature.  That is far more
sensitive than any contact sensor and it reads the junction itself rather than
the case.

TWO PHASES, ANSWERING TWO DIFFERENT QUESTIONS:

  HEATING  Apply the bias and sample until it flattens.  A single thermal path
           would give one exponential; two paths give two, and the whole point
           of this bench's open question is whether the fast junction-to-case
           rise and the slow case-to-ambient tail are separable in the data.
           They have very different consequences: the fast one settles inside
           a point, the slow one drifts across a whole run.

  RECOVERY Soak to steady state, then rest at 0 V for a measured interval and
           take ONE reading immediately on re-applying the bias.  Repeat for
           several intervals.  That maps how much a rest actually buys, which
           is exactly the question `cool_ms` poses and which no sweep can
           answer about itself.

The recovery probe perturbs what it measures - reading requires bias, and bias
reheats - so each probe is a SINGLE conversion and the rest that follows is
restarted from the full soak rather than continued.  A probe is about 150 ms
against rests of seconds, so the disturbance is small and, more importantly,
identical for every point.
"""

import argparse
import atexit
import signal
import sys
import time

import serial

import tempco

# EVERY LINE REACHES DISK BEFORE THE NEXT MEASUREMENT.
#
# A previous run of this tool was killed mid-sweep and lost ALL of it: the
# output was block-buffered into a redirect, so a 0-byte file was all that
# survived several minutes of bench time.  A thermal transient cannot be
# resumed - the device has to cool all the way down first - so losing it
# costs the whole measurement, not the tail of it.
try:
    sys.stdout.reconfigure(line_buffering=True)
except Exception:
    pass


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
    ap.add_argument("--dut-connected", action="store_true",
                    help="confirm a transistor is wired base/collector/emitter")
    ap.add_argument("--base-slot", type=int, default=1)
    ap.add_argument("--coll-slot", type=int, default=0)
    ap.add_argument("--ib", type=float, default=None,
                    help="hold this BASE CURRENT instead of a base voltage; "
                         "the stable way to run this measurement")
    ap.add_argument("--vbe", type=float, default=0.69)
    ap.add_argument("--vce", type=float, default=8.0)
    ap.add_argument("--ilim-c", type=float, default=0.035)
    ap.add_argument("--ilim-b", type=float, default=0.005)
    ap.add_argument("--heat-s", type=float, default=180.0,
                    help="how long to watch the rise; needs to be several "
                         "times the slow constant or the tail is a guess")
    ap.add_argument("--soak-s", type=float, default=200.0,
                    help="must be at least 4 thermal time constants or the "
                         "device never resettles between probes; tau measured "
                         "at about 47 s, so 200 s")
    ap.add_argument("--rests", default="0.25,0.5,1,2,4,8,16")
    args = ap.parse_args()

    if not args.dut_connected:
        print("thermalstep: refusing to run without --dut-connected.\n"
              "This holds a real bias on the DUT for minutes at a time.",
              file=sys.stderr)
        return 2

    b, c = args.base_slot, args.coll_slot
    both = (1 << b) | (1 << c)
    rests = [float(x) for x in args.rests.split(",") if x.strip()]

    sp = serial.Serial(args.port, 115200, timeout=0.15)
    time.sleep(0.4)
    sp.reset_input_buffer()

    # SAFE THE OUTPUTS ON ANY EXIT, not only on the ones `finally` catches.
    #
    # This tool was once killed by its caller between measurements and left a
    # transistor biased at 0.26 W indefinitely - `finally` never ran, and the
    # slave's watchdog did not help because it was watching the HOST, which
    # was still heartbeating.  The watchdog has since been fixed to watch the
    # stream that enabled the output, which is the real backstop; this is the
    # belt to its braces, and costs one write.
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

    def dwell(seconds):
        """Wait. Nothing more.

        NO PETTING. An earlier version pinged every two seconds through long
        soaks to stop the slave disabling the output, which was wrong twice
        over: it made silence - the normal state of a long measurement - look
        like a fault, and a ping proves only that a process exists, not that
        anybody is watching. A tool stuck in a loop pets perfectly.

        The slave now takes a DECLARED duration on enable, so this run states
        up front how long it means to hold the bias and then says nothing. If
        it dies, the output goes down at the deadline it chose.
        """
        time.sleep(seconds)

    # FIXED BASE CURRENT, NOT FIXED BASE VOLTAGE, when --ib is given.
    #
    # At fixed V_BE the measurement destroys itself: I_C rises about 7.7% per
    # degree, P = V_CE x I_C rises with it, and the loop gain
    # V_CE x I_C x tempco.IC_PER_C x theta_JA passes 1 somewhere around 17 mA at 8 V on
    # this part.  Measured: I_C doubled in 150 s and was still accelerating,
    # so there was never a steady state to take a time constant from.
    #
    # Holding I_B instead breaks the loop.  I_C is then beta x I_B, and beta's
    # temperature coefficient is roughly a hundredth of the fixed-V_BE one, so
    # the power barely moves and the device settles.
    #
    # The instrument has no current-forcing mode, but it does not need one: a
    # channel driven well past the load's needs sits in COMPLIANCE, which is a
    # current source.  Park the base at a voltage the junction cannot reach
    # and let its own limit set I_B.
    #
    # The thermometer then becomes V_BE at that fixed current - about
    # -2 mV/degC - which is the temperature-sensitive parameter MIL-STD-883
    # Method 1012 specifies, rather than something invented here.
    def bias(on):
        if on:
            send(sp, "S %d %.6f %.6f %.6f" % (c, args.vce, args.ilim_c, args.ilim_c))
            if args.ib is not None:
                send(sp, "S %d %.6f %.6f %.6f" % (b, 3.0, args.ib, args.ib))
            else:
                send(sp, "S %d %.6f %.6f %.6f" % (b, args.vbe, args.ilim_b, args.ilim_b))
        else:
            # ZERO VOLTS, NOT DISABLED.  A disabled output pulls to about
            # 2.76 V through about 50 kohm, which forward-biases the base and
            # leaves the device conducting - so "disable to cool" would keep
            # it warm and this measurement would read its own mistake.
            send(sp, "S %d 0.000000 %.6f %.6f" % (b, args.ilim_b, args.ilim_b))
            send(sp, "S %d 0.000000 %.6f %.6f" % (c, args.ilim_c, args.ilim_c))

    def read():
        # ONE group read, both slots parsed from the SAME reply.  Asking twice
        # would double the cadence cost and, worse, the two readings would come
        # from different conversion windows - which is the entire reason the
        # group read exists.
        lines = send(sp, "R %d" % both, 1.2)
        return parse_r(lines, c), parse_r(lines, b)

    try:
        st = send(sp, "?", 1.0)
        if [l for l in st if l.startswith("# slot") and "en=1" in l]:
            print("thermalstep: a channel is already enabled", file=sys.stderr)
            return 3

        bias(False)
        # DECLARE THE WHOLE RUN'S DURATION UP FRONT, with margin.
        #
        # This is the promise the slave enforces: if this process dies at any
        # point, both outputs come down when the lease runs out rather than
        # staying biased until somebody notices. The margin covers the serial
        # round trips the estimate does not model; it is a bound, not a
        # schedule.
        hold_s = args.heat_s + len(rests) * (args.soak_s + 40.0) + 120.0
        hold_ms = int(min(hold_s, 3600.0) * 1000)
        print("declaring a %.0f s hold on both outputs; if this process dies "
              "they go safe at that deadline" % (hold_ms / 1000.0))
        send(sp, "E %d 1 %d" % (c, hold_ms))
        send(sp, "E %d 1 %d" % (b, hold_ms))
        dwell(1.0)

        # Printed with every run: every degC below passes through a
        # coefficient that has not been measured, and a number is only as
        # trustworthy as the caveat traveling with it.
        print("   tempco: " + tempco.note())

        if args.ib is not None:
            print("=== heating: I_B %.4f mA (forced by compliance), "
                  "V_CE %.2f V ===" % (args.ib * 1e3, args.vce))
            print("   thermometer is V_BE at -2.0 mV/degC, the MIL-STD-883 "
                  "Method 1012 temperature-sensitive parameter")
            print("%9s %12s %12s %12s %10s"
                  % ("t_s", "vbe_V", "ic_mA", "vce_V", "dT_degC"))
            print("-" * 60)
        else:
            print("=== heating: V_BE %.3f V, V_CE %.2f V ==="
                  % (args.vbe, args.vce))
            print("   thermometer is I_C at +7.7%/degC - UNSTABLE at power, "
                  "see --ib")
            print("%9s %12s %12s %10s" % ("t_s", "ic_mA", "vce_V", "dT_degC"))
            print("-" * 48)
        # COMPLIANCE INVALIDATES THE WHOLE MEASUREMENT, so it is checked before
        # any of it is believed.
        #
        # I_C is the thermometer only while it is set by the device.  In
        # compliance it is set by the LIMITER instead - pinned flat while V_CE
        # sags - and the trace then shows the limiter settling, which looks
        # enough like a thermal transient to be mistaken for one.  That is not
        # hypothetical: the first run of this tool was read as a 30% thermal
        # rise before anyone noticed V_CE had collapsed from 8 V to 1.6 V.
        #
        # 50 mV is the same threshold the sweep engine uses for its clamp flag.
        # THE INSTANT THE BIAS IS APPLIED, recorded rather than assumed.
        #
        # Every sample is timed from here, so the gap before the first reading
        # is a measured number instead of a guess - and that gap is exactly
        # what an extrapolation back to t=0 has to know.  Previously it was
        # inferred as "about 2 s", which made the correction an estimate
        # resting on an estimate.
        t_bias = time.time()
        bias(True)
        chk, chk_b = read()
        t_first = time.time() - t_bias
        if chk and abs(chk[2] - args.vce) > 0.050:
            print("REFUSED: the collector is in compliance - V_CE commanded "
                  "%.3f V, measured %.3f V, I_C %.3f mA against a %.1f mA "
                  "limit.\nI_C is pinned by the limiter here, so it is not a "
                  "thermometer. Lower the drive or raise --ilim-c."
                  % (args.vce, chk[2], chk[3] * 1e3, args.ilim_c * 1e3))
            return 4

        print("   first sample %.3f s after the bias was applied" % t_first)
        t0 = t_bias
        first = None
        lastP = 0.0
        heat = []
        # The compliance check is also the first data point - it cost a whole
        # conversion and it is the EARLIEST sample obtainable, which makes it
        # the most valuable one for extrapolating backwards.
        if chk:
            ic0 = chk[3]
            first = chk_b[2] if (args.ib is not None and chk_b) else ic0
            heat.append((t_first, first))
            lastP = abs(chk[2] * ic0)
            print("%9.2f %12.5f %12.5f %10.2f" % (t_first, ic0 * 1e3, chk[2], 0.0))
        while time.time() - t0 < args.heat_s:
            r, rb = read()
            if not r:
                continue
            t = time.time() - t0
            ic = r[3]
            if args.ib is not None:
                # V_BE at a fixed current, falling about 2.0 mV per degree.
                # The sign is why this reads as a rise: V_BE goes DOWN as the
                # junction warms, so dT is the drop divided by the coefficient.
                vbe = rb[2] if rb else float("nan")
                if first is None:
                    first = vbe
                dT = (first - vbe) / abs(tempco.VBE_PER_C) if first == first else 0.0
                heat.append((t, vbe))
                lastP = abs(r[2] * ic)      # V_CE x I_C, the heating power
                print("%9.2f %12.5f %12.5f %12.5f %10.2f"
                      % (t, vbe, ic * 1e3, r[2], dT))
            else:
                if first is None:
                    first = ic
                # 7.7%/degC at fixed V_BE; relative to the first reading.
                dT = (ic / first - 1.0) / tempco.IC_PER_C if first else 0.0
                heat.append((t, ic))
                print("%9.2f %12.5f %12.5f %10.2f" % (t, ic * 1e3, r[2], dT))

        if heat and args.ib is not None:
            dT_tot = (heat[0][1] - heat[-1][1]) / abs(tempco.VBE_PER_C)
            print()
            print("  V_BE %.5f -> %.5f V, a fall of %.2f mV = %.2f degC"
                  % (heat[0][1], heat[-1][1],
                     (heat[0][1] - heat[-1][1]) * 1e3, dT_tot))
            # IS IT SETTLING OR RUNNING AWAY?  The question the fixed-V_BE run
            # could not answer.  Successive equal-length windows shrink for a
            # settling exponential and grow for a runaway, so print them and
            # let the shape speak.
            n = len(heat)
            print("  dT in four successive windows (shrinking = settling):")
            for k in range(4):
                a = heat[n * k // 4]
                z = heat[min(n - 1, n * (k + 1) // 4)]
                print("    %6.1f-%6.1f s: %+6.2f degC"
                      % (a[0], z[0], (a[1] - z[1]) / abs(tempco.VBE_PER_C)))
            # Steady-state theta_JA, if it did settle.  P is from the last
            # reading, which is the one the final temperature belongs to.
            if lastP:
                print("  at %.4f W that is theta_JA = %.1f degC/W, IF settled"
                      % (lastP, dT_tot / lastP))
        elif heat:
            print()
            print("  first %.5f mA -> last %.5f mA, a rise of %.2f%% = %.2f degC"
                  % (heat[0][1] * 1e3, heat[-1][1] * 1e3,
                     (heat[-1][1] / heat[0][1] - 1) * 100,
                     (heat[-1][1] / heat[0][1] - 1) / tempco.IC_PER_C))

        print()
        print("=== recovery: soak %.0f s, then rest and probe ===" % args.soak_s)
        print("%9s %12s %12s %10s %10s"
              % ("rest_s", "hot_mA", "after_mA", "dT_hot", "recovered"))
        print("-" * 60)
        cold = heat[0][1] if heat else None
        for rest in rests:
            bias(True)
            dwell(args.soak_s)

            # THE HOT REFERENCE IS MEASURED PER PROBE, immediately before the
            # rest, instead of being taken once from the end of the heating
            # phase.
            #
            # That single change removes the error that wrecked the first
            # attempt.  Normalizing against a fully settled reference while
            # each probe actually started from a partly settled device made
            # every recovery look larger than it was, and the time constant
            # derived from it came out 19 s against the heating curve's 47 s.
            # A reference taken from the same device, seconds before the rest,
            # cannot disagree with itself that way - and it stays honest even
            # if the soak is too short, because then BOTH ends are too cool.
            hotr, _ = read()
            hot = hotr[3] if hotr else None

            bias(False)
            dwell(rest) if rest > 5.0 else time.sleep(rest)
            bias(True)
            r, rb = read()
            if not r or not hot:
                print("%9.2f   no reading" % rest)
                continue
            ic = r[3]
            dT_hot = (hot / cold - 1.0) / tempco.IC_PER_C if cold else 0.0
            frac = ((hot - ic) / (hot - cold) * 100.0) \
                if cold and hot != cold else float("nan")
            print("%9.2f %12.5f %12.5f %10.2f %9.1f%%"
                  % (rest, hot * 1e3, ic * 1e3, dT_hot, frac))
    finally:
        send(sp, "E %d 0" % b, 0.3)
        send(sp, "E %d 0" % c, 0.3)
        send(sp, "X", 0.5)
        print("\noutputs safe (X sent)")
        sp.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
