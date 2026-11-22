#!/usr/bin/env python3
"""Find out what is connected, then find a usable V_BE - both at low stress.

    python tools/dutprobe.py <port> --base-slot 1 --coll-slot 0

TWO CHECKS, IN THIS ORDER, AND THE ORDER MATTERS.

1. WHAT IS ON EACH CHANNEL.  Forces 0.5 V at 1 mA into each slot in turn and
   reads the current.  0.5 V is below any silicon junction's turn-on and 1 mA
   cannot hurt anything, so this is safe against every load - including a
   short left over from the previous measurement, which is the specific
   mistake this exists to catch.  A leftover short looks exactly like a working
   setup until the first real sweep runs into it.

2. ORIENTATION AND OPERATING POINT TOGETHER.  Sweeps V_BE at a FIXED LOW V_CE
   and reports beta.

   The low V_CE is the whole trick.  A reverse-connected BJT breaks down at
   BV_EBO - about 5 V for a BD139, 6 V for a 2N2222 - so probing below that
   cannot damage a device that is in backwards, while beta still separates the
   two cases cleanly: forward beta runs 40..300 and reverse beta 1..20.  There
   is no overlap, so one cheap sweep answers "is it in the right way round"
   AND "which V_BE should the family use".

   Finding both at once matters because the obvious alternative - run a family
   and look at it - costs 40 seconds, risks breakdown at the top of the V_CE
   sweep, and confounds the two questions it is trying to answer.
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


def classify(v_cmd, volts, amps):
    """Say what the reading looks like, without overclaiming."""
    if abs(amps) < 20e-6:
        return "open or very high impedance"
    if volts < 0.05 * v_cmd:
        return "SHORT or near-short (output could not rise)"
    r = volts / amps
    if r < 5000.0:
        return "resistive, about %.0f ohm" % r
    return "high impedance, about %.0f kohm" % (r / 1e3)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("port")
    ap.add_argument("--base-slot", type=int, default=1)
    ap.add_argument("--coll-slot", type=int, default=0)
    ap.add_argument("--vce", type=float, default=2.0,
                    help="fixed collector voltage; keep it under BV_EBO so a "
                         "reverse-connected device cannot break down")
    ap.add_argument("--vbe-from", type=float, default=0.50)
    ap.add_argument("--vbe-to", type=float, default=0.70)
    ap.add_argument("--vbe-step", type=float, default=0.02)
    ap.add_argument("--ilim-c", type=float, default=0.020)
    ap.add_argument("--ilim-b", type=float, default=0.002)
    args = ap.parse_args()

    sp = serial.Serial(args.port, 115200, timeout=0.15)
    time.sleep(0.4)
    sp.reset_input_buffer()

    both = (1 << args.base_slot) | (1 << args.coll_slot)
    try:
        st = send(sp, "?", 1.0)
        if [ln for ln in st if ln.startswith("# slot") and "en=1" in ln]:
            print("dutprobe: a channel is already enabled", file=sys.stderr)
            return 3

        print("=== 1. what is on each channel (0.5 V, 1 mA) ===")
        print("    the other channel is HELD AT 0 V, not left disabled")
        for slot in (args.coll_slot, args.base_slot):
            other = args.base_slot if slot == args.coll_slot else args.coll_slot

            # HOLD THE OTHER CHANNEL AT ZERO, ENABLED.  Leaving it disabled is
            # what the first version of this did, and it gave a wrong answer
            # the first time it ran: a disabled output is NOT open, it pulls to
            # about 2.76 V through about 50 kohm.  With a transistor's emitter
            # grounded that forward-biases the base through roughly 40 uA, so
            # the device switches on and the channel under test reads the
            # SATURATED transistor - which this script then reported as
            # "resistive, about 63 ohm", a load that does not exist.
            #
            # The plan warned about exactly this ("enough to forward-bias a
            # junction or charge a gate you believed was off") and it still
            # caught the diagnostic written to avoid it.  Driving the other
            # channel to a real 0 V is the only way to know the DUT is off.
            send(sp, "S %d 0.000000 0.001000 0.001000" % other, 0.3)
            send(sp, "E %d 1" % other, 0.3)

            send(sp, "S %d 0.500000 0.001000 0.001000" % slot, 0.3)
            send(sp, "E %d 1" % slot, 0.3)
            time.sleep(0.30)
            r = parse_r(send(sp, "R %d" % (1 << slot), 1.2), slot)
            send(sp, "E %d 0" % slot, 0.3)
            send(sp, "E %d 0" % other, 0.3)
            if not r:
                print("  slot %d: no reading" % slot)
                continue
            _vc, _ic, volts, amps, _fl = r
            print("  slot %d: v=%8.5f  i=%10.6f mA   %s"
                  % (slot, volts, amps * 1e3, classify(0.5, volts, amps)))
        print()

        print("=== 2. orientation and operating point (V_CE = %.2f V) ==="
              % args.vce)
        print("    forward beta is 40..300, reverse beta 1..20 - no overlap")
        print()
        send(sp, "S %d %.6f %.6f %.6f"
             % (args.coll_slot, args.vce, args.ilim_c, args.ilim_c), 0.3)
        send(sp, "E %d 1" % args.coll_slot, 0.3)

        print("%8s %10s %12s %12s %9s %s"
              % ("vbe_cmd", "vbe", "ic_mA", "ib_uA", "beta", "note"))
        print("-" * 72)
        rows = []
        v = args.vbe_from
        while v <= args.vbe_to + 1e-9:
            rep = send(sp, "S %d %.6f %.6f %.6f"
                       % (args.base_slot, v, args.ilim_b, args.ilim_b), 0.3)
            if not any(ln.startswith("s ") for ln in rep):
                print("%8.3f  REFUSED: %s" % (v, "; ".join(rep)))
                break
            send(sp, "E %d 1" % args.base_slot, 0.3)
            time.sleep(0.30)
            lines = send(sp, "R %d" % both, 1.4)
            rb = parse_r(lines, args.base_slot)
            rc = parse_r(lines, args.coll_slot)
            if rb and rc:
                vbe_cmd = v
                vbe, ib = rb[2], rb[3]
                vce, ic = rc[2], rc[3]
                beta = (ic / ib) if abs(ib) > 1e-9 else float("nan")
                note = ""
                if abs(vce - args.vce) > 0.050:
                    note = "COLLECTOR IN COMPLIANCE (%.2f V)" % vce
                print("%8.3f %10.5f %12.5f %12.3f %9.1f %s"
                      % (v, vbe, ic * 1e3, ib * 1e6, beta, note))
                rows.append((vbe_cmd, ic, ib, beta, vce, vbe))
            v += args.vbe_step
        send(sp, "E %d 0" % args.base_slot, 0.3)
        send(sp, "E %d 0" % args.coll_slot, 0.3)
    finally:
        send(sp, "X", 0.5)
        print("\noutputs safe (X sent)")
        sp.close()

    usable = [r for r in rows if r[1] > 2e-4 and abs(r[4] - args.vce) < 0.050]
    if not usable:
        print("no point both conducting and out of compliance - widen the "
              "V_BE range or raise the collector limit")
        return 1

    best = max(usable, key=lambda r: r[3])
    print()
    print("highest beta seen out of compliance: %.1f at vbe_cmd=%.3f "
          "(measured %.5f), ic=%.3f mA"
          % (best[3], best[0], best[5], best[1] * 1e3))
    # The gap between commanded and measured V_BE is this channel's own offset,
    # and it is worth printing because it cross-checks an independent
    # measurement: the voltage-range fit gave slot 1 a +13.188 mV offset, split
    # by the short into +11.5 mV of source and +1.7 mV of converter.
    print("commanded to measured V_BE offset: %+.2f mV  (this channel's "
          "source + ADC offset)" % ((best[5] - best[0]) * 1e3))
    if best[3] < 25.0:
        print("THAT IS REVERSE-BETA TERRITORY. Check the collector and emitter "
              "leads before running a family;\non a TO-126 the collector is "
              "the metal tab, so continuity from tab to pin identifies it.")
    else:
        print("consistent with a correctly connected device.")
    print()
    # COMMANDED values, not measured ones.  A plan's vbe field is a command,
    # so suggesting the measured figures would ask for a bias about 13 mV above
    # what was intended on this channel - which on an exponential is a current
    # about 60% high, and would push the top curve into compliance.
    print("suggested V_BE list for a family (conducting, not clamped):")
    lo = [r for r in usable if r[1] > 5e-4]
    if lo:
        pick = [lo[0]] + [lo[len(lo) * k // 4] for k in (1, 2, 3)]
        seen, out = set(), []
        for r in pick:
            key = round(r[0], 4)
            if key not in seen:
                seen.add(key)
                out.append("%.3f" % r[0])
        print("  vbe=%s" % ",".join(out))
    return 0


if __name__ == "__main__":
    sys.exit(main())
