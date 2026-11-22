#!/usr/bin/env python3
"""Find where a channel's output actually stops following its setpoint.

    python tools/vmaxprobe.py <port> <slot> --outputs-open [--to 14.5]

WHY THIS BYPASSES THE HOST.  The host's v_range gate stops at +/-11 V, so the
amplifier's real ceiling cannot be commanded through /api/sweep at all.  The
slave refuses only setpoints outside the DAC's code range, which with the
typical constants is -20.42 .. +24.49 V - far wider than the LT1970A can
deliver.  So the ceiling is found by commanding past it and watching the
reading stop moving, and that has to be asked of the slave directly.

--outputs-open IS REQUIRED AND IS NOT A FORMALITY.  This drives a channel to
its rail with the output ENABLED.  Any semiconductor still wired to it sees
that rail: 12 V across a small-signal transistor's base-emitter junction
destroys it, and a 2N2222's BV_EBO is about 6 V.  There is no way for this
script to check what is connected, so it refuses to assume.  It also reads the
slave's status first and refuses if either channel is already enabled, because
that means something else is driving the hardware right now.

IT ALWAYS LEAVES THE OUTPUTS SAFE, including on an exception or a keyboard
interrupt - the X verb is in a finally block.  A probe that walks a channel to
its rail and then dies holding it there is worse than no probe.

Overrange is recorded as the slave's FLAG, never as a number: the sentinel is
+/-2147483647 and averaging it into a plateau would invent a clean ceiling
that does not exist.
"""

import argparse
import sys
import time

import serial


def readlines_for(sp, seconds):
    out = []
    end = time.time() + seconds
    while time.time() < end:
        raw = sp.readline()
        if not raw:
            continue
        s = raw.decode("ascii", "replace").strip()
        if s:
            out.append(s)
    return out


def send(sp, cmd, wait=0.35):
    sp.write((cmd + "\n").encode("ascii"))
    sp.flush()
    return readlines_for(sp, wait)


def parse_r(lines, slot):
    """Return (vcode, icode, volts, amps, vok, iok, flags) for one slot."""
    for ln in lines:
        f = ln.split()
        if len(f) >= 9 and f[0] == "r" and f[1] == str(slot):
            return (int(f[2]), int(f[3]), float(f[4]), float(f[5]),
                    f[6] == "1", f[7] == "1", int(f[8]))
    return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("port")
    ap.add_argument("slot", type=int)
    ap.add_argument("--outputs-open", action="store_true",
                    help="confirm NOTHING is connected to either output")
    ap.add_argument("--to", type=float, default=14.5,
                    help="magnitude to ramp to (default 14.5)")
    ap.add_argument("--coarse-step", type=float, default=2.0)
    ap.add_argument("--fine-from", type=float, default=10.0)
    ap.add_argument("--fine-step", type=float, default=0.1)
    ap.add_argument("--ilim", type=float, default=0.020)
    args = ap.parse_args()

    if not args.outputs_open:
        print("vmaxprobe: refusing to run without --outputs-open.\n"
              "This drives the channel to its rail with the output enabled. "
              "Disconnect the DUT first.", file=sys.stderr)
        return 2

    # The voltage ADC's own window is -14.8 .. +21.4 V.  Past the negative end
    # the reading is not a measurement, so the ramp is held inside it: a
    # plateau there would be the converter's edge, not the amplifier's.
    if args.to > 21.0:
        print("vmaxprobe: +%.1f V is outside the voltage ADC window"
              % args.to, file=sys.stderr)
        return 2
    if args.to > 14.0:
        print("note: the negative ramp stops at -14.0 V, the ADC window floor "
              "being -14.8 V")

    sp = serial.Serial(args.port, 115200, timeout=0.15)
    time.sleep(0.4)
    sp.reset_input_buffer()

    try:
        st = send(sp, "?", 1.0)
        enabled = [ln for ln in st if ln.startswith("# slot") and "en=1" in ln]
        if enabled:
            print("vmaxprobe: a channel is already enabled - something else is "
                  "driving the hardware:", file=sys.stderr)
            for ln in enabled:
                print("  " + ln, file=sys.stderr)
            return 3
        for ln in st:
            if ln.startswith("# slot") or ln.startswith("# safe"):
                print("  " + ln)
        print()

        targets = []
        v = 0.0
        while v < args.fine_from:
            targets.append(v)
            v += args.coarse_step
        v = args.fine_from
        while v <= args.to + 1e-9:
            targets.append(round(v, 4))
            v += args.fine_step

        for sign in (+1, -1):
            cap = args.to if sign > 0 else min(args.to, 14.0)
            print("=== slot %d, %s ramp ==="
                  % (args.slot, "positive" if sign > 0 else "negative"))
            print("%9s %9s %9s %8s %6s %6s %s"
                  % ("cmd_V", "meas_V", "err_V", "code", "vok", "flags", ""))

            last = None
            plateau = 0
            for t in targets:
                if t > cap:
                    break
                want = sign * t
                rep = send(sp, "S %d %.6f %.6f %.6f"
                           % (args.slot, want, args.ilim, args.ilim), 0.3)
                if not any(ln.startswith("s ") for ln in rep):
                    print("%9.4f   REFUSED: %s"
                          % (want, "; ".join(rep) or "no echo"))
                    break
                send(sp, "E %d 1" % args.slot, 0.3)
                time.sleep(0.30)                      # settle
                r = parse_r(send(sp, "R %d" % (1 << args.slot), 1.2), args.slot)
                if r is None:
                    print("%9.4f   no reading" % want)
                    continue
                vcode, icode, volts, amps, vok, iok, flags = r
                note = ""
                if flags & 0x0001:
                    note = "V OVERRANGE"
                elif not vok:
                    note = "v not ok"
                if last is not None and abs(volts - last) < 0.010:
                    plateau += 1
                    note = (note + " plateau").strip()
                else:
                    plateau = 0
                last = volts
                print("%9.4f %9.4f %9.4f %8d %6s %6d %s"
                      % (want, volts, volts - want, vcode,
                         "1" if vok else "0", flags, note))
                # Three consecutive steps that do not move the output is the
                # ceiling.  Stopping there avoids sitting at the rail longer
                # than the measurement needs.
                if plateau >= 3:
                    print("  -> stopped following at about %.4f V" % volts)
                    break
            send(sp, "E %d 0" % args.slot, 0.3)
            print()
    finally:
        send(sp, "X", 0.5)
        print("outputs safe (X sent)")
        sp.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
