#!/usr/bin/env python3
"""Reduce a parsed probe capture to engineering units.

    python tools/reduce_probe.py captures/probe-<date>.json

Uses the reference firmware's TYPICAL calibration constants, because the
EEPROMs on this bench are blank.  Every number this prints is therefore
uncalibrated and carries a stated gain/offset uncertainty - it is not a
calibrated measurement and must not be quoted as one.
"""

import json
import statistics
import sys

# Reference typical values.  Not this hardware's own calibration - these boards
# have none.
V_LSB = 2.158354e-06
V_OFF = -1525982
I_LSB = -6.538718e-09
I_OFF = -2420
I_ROUT = 0.008131025


def volts(vcode):
    return (vcode - V_OFF) * V_LSB


def amps(icode, vcode):
    return (icode + (vcode * I_ROUT) - I_OFF) * I_LSB


def main():
    path = sys.argv[1] if len(sys.argv) > 1 else "captures/probe.json"
    with open(path, encoding="ascii") as fh:
        d = json.load(fh)

    print("Reduced with REFERENCE TYPICAL constants - the EEPROMs are blank.")
    print("Absolute values carry the reference's gain/offset error; the spreads")
    print("do not, because a common gain error cancels in a standard deviation.")
    print()

    reps = d.get("repeats", {})
    for slot in sorted({k[:-1] for k in reps}):
        vk, ik = slot + "v", slot + "i"
        vf = [r for r in reps.get(vk, []) if r["rc"] == 0 and r["dt"] >= 50]
        if_ = [r for r in reps.get(ik, []) if r["rc"] == 0 and r["dt"] >= 50]
        if not vf or not if_:
            continue
        vcodes = [r["code"] for r in vf]
        icodes = [r["code"] for r in if_]
        vmean = statistics.fmean(vcodes)
        imean = statistics.fmean(icodes)

        print("slot %s  (output DISABLED, nothing connected)" % slot)
        print("  V out        = %+.5f V        (n=%d)" % (volts(vmean), len(vcodes)))
        print("  I out        = %+.3f uA       (n=%d)"
              % (amps(imean, vmean) * 1e6, len(icodes)))
        if len(vcodes) > 1:
            vsd = statistics.stdev(vcodes)
            print("  V noise      = %.2f uV rms   (%.2f codes)" % (vsd * V_LSB * 1e6, vsd))
            print("  V pk-pk      = %.2f uV       over %d samples"
                  % ((max(vcodes) - min(vcodes)) * V_LSB * 1e6, len(vcodes)))
        if len(icodes) > 1:
            isd = statistics.stdev(icodes)
            print("  I noise      = %.2f nA rms   (%.2f codes)"
                  % (isd * abs(I_LSB) * 1e9, isd))
            print("  I pk-pk      = %.2f nA       over %d samples"
                  % ((max(icodes) - min(icodes)) * abs(I_LSB) * 1e9, len(icodes)))
        print()

    g = d.get("group", {})
    if g:
        flush = g.get("flush", [])
        opens = [f["t_end"] for f in flush] if flush else []
        print("group read: %d converters in %d ms total (%d ms flush pass)"
              % (len(g.get("reads", [])), g.get("total_ms", 0), g.get("flush_ms", 0)))
        if opens:
            print("  conversion-window skew = %d ms" % (max(opens) - min(opens)))
        convs = [r["dt"] for k, v in d.get("repeats", {}).items()
                 for r in v if r["rc"] == 0 and r["dt"] >= 50]
        if convs:
            print("  conversion time        = %d..%d ms  (reference bound is 150)"
                  % (min(convs), max(convs)))
        print()

    print("Sample counts are 7-8, so each standard deviation is itself uncertain")
    print("by roughly +/-30%.  Treat these as order-of-magnitude confirmation,")
    print("not as a noise specification. [PENDING: a long record for the floor]")


if __name__ == "__main__":
    main()
