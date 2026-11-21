#!/usr/bin/env python3
"""Interpret the Phase 0 probe sketch's serial output.

Usage:
    python tools/probe_parse.py capture.txt [--json out.json]
    python tools/probe_parse.py --port COMx [--json out.json]

The sketch deliberately dumps the calibration EEPROM as raw bytes and does no
interpretation on-chip.  This is where the interpretation lives, for one
reason: the EEPROM was written by Linduino (ATmega328) code whose calibration
struct packs to 48 bytes at 1-byte alignment, while the same declaration on the
UNO R4's Cortex-M4 pads to 52 and shifts seven of the fourteen fields.  A
struct read on the target would return plausible garbage - floats assembled
from the wrong four bytes are still floats.  Unpacking explicitly, off-board,
against a stated layout is the only version of this that can be checked.

It also runs the four internal consistency relations.  Each is a relation
between fields that the hardware topology forces, so a record that fails one
has been scrambled - and the failure is reported by name rather than as a
curve that looks slightly wrong a week later.
"""

import argparse
import json
import re
import struct
import sys

# The AVR layout, little-endian, no padding.  Field order is the declaration
# order in the reference firmware's calibration struct.
CAL_FMT = "<hhfhfhfifffiii"
CAL_SIZE = struct.calcsize(CAL_FMT)          # 48
CAL_FIELDS = [
    "cal_key",
    "v_src_offset",
    "v_src_lsb",
    "i_src_pullup_offset",
    "i_src_pullup_lsb",
    "i_src_pulldown_offset",
    "i_src_pulldown_lsb",
    "v_meas_offset",
    "v_meas_lsb",
    "i_meas_lsb",
    "i_meas_rout",
    "i_meas_offset",
    "tdie_vadc_code",
    "tdie_iadc_code",
]

CAL_ADDR = 0x40
CAL_KEY = 0x1234

# Hardware constants, from the demo manual and the schematic parts list.
DAC_FS_V = 4.096          # LTC2655-H16 internal reference full scale
DAC_BITS = 16
STAGE_GAIN = 11.0         # LT5400-3, (100k + 10k) / 10k
ADC_REF_V = 3.3           # LTC6655-3.3
ADC_SPAN_CODES = 2 ** 23  # +/- full scale of the signed 24-bit result
DIVIDER = 11.0            # output sense divider, 10k / (100k + 10k)
SHUNT_OHM = 10.0          # R23, 0.1%
ISENSE_GAIN = 3.0         # LT1991 configured gain, V/V

TOL = 0.02                # 2% - a scrambled field misses by far more

# adcRead() return codes.  4 is the one that matters most: an all-ones frame
# would otherwise transform into code 0 and read as a legitimate zero.
RC = {
    0: "ok",
    1: "timeout - no ACK within the window",
    2: "short read",
    3: "end-of-conversion flag still set - frame invalid",
    4: "ALL-ONES frame - converter unpowered or absent, NOT a zero reading",
}


def parse(text):
    out = {
        "slots": {},
        "bus": [],
        "group": {},
        "repeats": {},
        "tdie": {},
        "adc_cfg": None,
    }
    eeprom = {}

    for line in text.splitlines():
        line = line.strip()

        m = re.match(r"^#\s*adc_cfg=0x([0-9A-Fa-f]+)\s+timeout_ms=(\d+)", line)
        if m:
            out["adc_cfg"] = int(m.group(1), 16)
            out["adc_timeout_ms"] = int(m.group(2))
            continue

        m = re.match(r"^slot (\d+) dac=(\d) vadc=(\d) iadc=(\d) eeprom=(\d)", line)
        if m:
            s = int(m.group(1))
            out["slots"][s] = {
                "dac": m.group(2) == "1",
                "vadc": m.group(3) == "1",
                "iadc": m.group(4) == "1",
                "eeprom": m.group(5) == "1",
            }
            continue

        m = re.match(r"^found 0x([0-9A-Fa-f]+)", line)
        if m:
            out["bus"].append(int(m.group(1), 16))
            continue

        m = re.match(r"^eeprom (\d+) 0x([0-9A-Fa-f]+) (.+)$", line)
        if m:
            s, off = int(m.group(1)), int(m.group(2), 16)
            vals = [int(x, 16) for x in m.group(3).split()]
            buf = eeprom.setdefault(s, {})
            for i, v in enumerate(vals):
                buf[off + i] = v
            continue

        m = re.match(r"^group flush_ms=(\d+) total_ms=(\d+)", line)
        if m:
            out["group"]["flush_ms"] = int(m.group(1))
            out["group"]["total_ms"] = int(m.group(2))
            continue

        m = re.match(r"^read (\d+) ([vi]) rc=(\d+) ovr=(\d) code=(-?\d+) t=(\d+)\.\.(\d+)", line)
        if m:
            s, ch = int(m.group(1)), m.group(2)
            out["group"].setdefault("reads", []).append({
                "slot": s, "ch": ch, "rc": int(m.group(3)),
                "ovr": m.group(4) == "1", "code": int(m.group(5)),
                "t_start": int(m.group(6)), "t_end": int(m.group(7)),
            })
            continue

        m = re.match(r"^rep (\d+) ([vi]) (\d+) rc=(\d+) code=(-?\d+) dt=(\d+)", line)
        if m:
            key = "%s%s" % (m.group(1), m.group(2))
            out["repeats"].setdefault(key, []).append({
                "rc": int(m.group(4)), "code": int(m.group(5)), "dt": int(m.group(6)),
            })
            continue

        m = re.match(r"^tdie (\d+) UNAVAILABLE", line)
        if m:
            out["tdie"][m.group(1)] = {"available": False, "raw": line}
            continue

        m = re.match(r"^tdie (\d+) vrc=(\d+) vcode=(-?\d+) irc=(\d+) icode=(-?\d+)", line)
        if m:
            out["tdie"][m.group(1)] = {
                "available": True,
                "vrc": int(m.group(2)), "vcode": int(m.group(3)),
                "irc": int(m.group(4)), "icode": int(m.group(5)),
            }
            continue

        m = re.match(r"^cfgtry (\d+) cfg=0x([0-9A-Fa-f]+) rc=(\d+) code=(-?\d+) dt=(\d+)", line)
        if m:
            out.setdefault("cfgtry", []).append({
                "slot": int(m.group(1)), "cfg": int(m.group(2), 16),
                "rc": int(m.group(3)), "code": int(m.group(4)),
                "dt": int(m.group(5)),
            })
            continue

        m = re.match(r"^flush (\d+) ([vi]) rc=(\d+) t=(\d+)\.\.(\d+)", line)
        if m:
            out["group"].setdefault("flush", []).append({
                "slot": int(m.group(1)), "ch": m.group(2),
                "rc": int(m.group(3)),
                "t_start": int(m.group(4)), "t_end": int(m.group(5)),
            })
            continue

    out["eeprom"] = {}
    for s, buf in eeprom.items():
        raw = bytes(buf.get(i, 0xFF) for i in range(256))
        out["eeprom"][s] = {
            "raw_hex": raw.hex(),
            "complete": len(buf) == 256,
            "regions": decode_regions(raw),
        }
    return out


def decode_regions(raw):
    """Decode the user and factory calibration regions."""
    regions = {}
    for name, base in (("user", CAL_ADDR), ("factory", CAL_ADDR + CAL_SIZE)):
        if base + CAL_SIZE > len(raw):
            continue
        blob = raw[base:base + CAL_SIZE]
        vals = struct.unpack(CAL_FMT, blob)
        rec = dict(zip(CAL_FIELDS, vals))
        key = rec["cal_key"] & 0xFFFF
        rec["_addr"] = base
        rec["_key_present"] = key == CAL_KEY
        if rec["_key_present"]:
            rec["_checks"] = self_check(rec)
            rec["_derived"] = derived(rec)
        regions[name] = rec
    return regions


def rel(got, want):
    if want == 0:
        return None
    return abs(got - want) / abs(want)


def self_check(rec):
    """The four relations the hardware topology forces.

    A record that fails one has been scrambled; the point is to name which.
    """
    checks = []

    want = -(DAC_FS_V / (2 ** DAC_BITS)) * STAGE_GAIN
    got = rec["v_src_lsb"]
    checks.append(_chk("v_src_lsb vs DAC FS x stage gain", got, want))

    # The current chain and the voltage chain share the same ADC reference, so
    # their LSBs are related by the sense divider and the shunt chain alone.
    want = rec["v_meas_lsb"] / DIVIDER / (SHUNT_OHM * ISENSE_GAIN)
    got = abs(rec["i_meas_lsb"])
    checks.append(_chk("|i_meas_lsb| vs v_meas_lsb / 11 / 30", got, want))

    # Code zero should sit at the ADC reference, i.e. Vout = +3.3 V.
    want = -ADC_REF_V
    got = rec["v_meas_offset"] * rec["v_meas_lsb"]
    checks.append(_chk("v_meas_offset x v_meas_lsb = -Vref", got, want, tol=0.05))

    # Full-scale programmable current limit, from the compliance DAC LSB.
    want = 0.0411
    got = rec["i_src_pullup_lsb"] * (2 ** DAC_BITS)
    checks.append(_chk("i_src_pullup_lsb x 65536 = ~41 mA", got, want, tol=0.10))

    return checks


def _chk(name, got, want, tol=TOL):
    r = rel(got, want)
    return {
        "check": name,
        "got": got,
        "want": want,
        "rel_err": r,
        "pass": (r is not None and r <= tol),
        "tol": tol,
    }


def derived(rec):
    """Figures worth having beside the raw cal, all in SI."""
    v_lsb = rec["v_meas_lsb"]
    i_lsb = abs(rec["i_meas_lsb"])
    src = abs(rec["v_src_lsb"])
    zero_v = -rec["v_meas_offset"] * v_lsb
    return {
        "source_step_v": src,
        "source_codes_for_24v": (24.0 / src) if src else None,
        "measure_v_res_v": v_lsb,
        "measure_v_window_v": [zero_v - ADC_SPAN_CODES * v_lsb,
                               zero_v + ADC_SPAN_CODES * v_lsb],
        "measure_i_res_a": i_lsb,
        "measure_i_window_a": ADC_SPAN_CODES * i_lsb,
        "compliance_step_a": rec["i_src_pullup_lsb"],
        "vernier_step_1_256_v": src / 257.0,
        "vernier_step_1_2048_v": src / 2049.0,
    }


def summarize(d):
    lines = []
    present = sorted(s for s, v in d["slots"].items() if v.get("eeprom") or v.get("dac"))
    lines.append("boards present: %s" % (present if present else "NONE"))

    g = d.get("group", {})
    if "total_ms" in g:
        reads = g.get("reads", [])
        lines.append("group read: flush %d ms, total %d ms, %d converters"
                     % (g["flush_ms"], g["total_ms"], len(reads)))
        if reads:
            # Skew is the spread of the CONVERSION windows, which open in the
            # FLUSH pass - not the spread of when the collect reads were
            # issued.  Measuring the latter reports ~137 ms on a group whose
            # windows are actually aligned within ~10 ms, because the first
            # collect read absorbs the whole conversion wait and the rest
            # return immediately.
            flush = g.get("flush", [])
            if flush:
                opens = [f["t_end"] for f in flush]
                lines.append("  conversion-window skew: %d ms (spread of flush"
                             " completions, which is when each window opens)"
                             % (max(opens) - min(opens)))
            issue = [r["t_start"] for r in reads]
            lines.append("  collect-read issue spread: %d ms (NOT skew - the"
                         " first read absorbs the conversion wait)"
                         % (max(issue) - min(issue)))
            bad = [r for r in reads if r["rc"] != 0 or r["ovr"]]
            if bad:
                lines.append("  PROBLEM: %d read(s) failed or overranged" % len(bad))
                for r in bad:
                    why = "overrange sentinel" if r["ovr"] else RC.get(r["rc"], "rc=%d" % r["rc"])
                    lines.append("    slot %d %s: %s" % (r["slot"], r["ch"], why))
            if any(r["rc"] == 4 for r in reads):
                lines.append("  CHECK THE 12 V SUPPLY: an all-ones frame means the"
                             " converter is not powered.")

    # Noise is reported in SI using the reference typical LSBs, because the
    # EEPROMs on this bench are blank - stated every time rather than implied.
    V_LSB, I_LSB = 2.158354e-06, 6.538718e-09

    for key, reps in sorted(d.get("repeats", {}).items()):
        good = [r for r in reps if r["rc"] == 0]
        # DISCARD THE STALE FIRST SAMPLE.  A series' first read returns
        # whatever conversion was already in flight from the preceding
        # section, and it shows up as a dt near zero instead of a full
        # conversion time.  Including it inflates the spread with a sample
        # from different conditions.
        stale = [r for r in good if r["dt"] < 50]
        fresh = [r for r in good if r["dt"] >= 50]
        codes = [r["code"] for r in fresh]
        if len(codes) < 2:
            lines.append("repeat %s: insufficient fresh samples (%d stale dropped)"
                         % (key, len(stale)))
            continue
        n = len(codes)
        mean = sum(codes) / n
        sd = (sum((c - mean) ** 2 for c in codes) / (n - 1)) ** 0.5
        dts = [r["dt"] for r in fresh]
        lsb = I_LSB if key.endswith("i") else V_LSB
        unit = "nA" if key.endswith("i") else "uV"
        scale = 1e9 if key.endswith("i") else 1e6
        lines.append("repeat %s: n=%d  sd=%.2f codes = %.2f %s rms  "
                     "conv=%d..%d ms  (%d stale dropped)"
                     % (key, n, sd, sd * lsb * scale, unit,
                        min(dts), max(dts), len(stale)))
        drift = codes[-1] - codes[0]
        if abs(drift) > 3 * sd:
            lines.append("  note: first-to-last moves %.0f codes = %.1f x sd,"
                         " so this is drifting, not just noisy"
                         % (drift, abs(drift) / sd))
        if sd == 0:
            lines.append("  SUSPECT: zero spread - a value may be held, not reconverted")

    for slot, t in sorted(d.get("tdie", {}).items()):
        if not t.get("available"):
            lines.append("tdie %s: UNAVAILABLE - temperature mode does not"
                         " engage [PENDING]" % slot)

    cfg = d.get("cfgtry", [])
    if cfg:
        ok = sorted({c["cfg"] for c in cfg if c["rc"] == 0})
        bad = sorted({c["cfg"] for c in cfg if c["rc"] != 0})
        lines.append("config probe: respond %s | stall %s"
                     % (["0x%02X" % c for c in ok], ["0x%02X" % c for c in bad]))

    for s, e in sorted(d.get("eeprom", {}).items()):
        if not e["complete"]:
            lines.append("eeprom %s: INCOMPLETE dump" % s)
        for name, rec in sorted(e["regions"].items()):
            if not rec["_key_present"]:
                lines.append("eeprom %s %s @0x%02X: no cal key (0x%04X)"
                             % (s, name, rec["_addr"], rec["cal_key"] & 0xFFFF))
                continue
            failed = [c for c in rec["_checks"] if not c["pass"]]
            lines.append("eeprom %s %s @0x%02X: cal key PRESENT, %d/%d checks pass"
                         % (s, name, rec["_addr"],
                            len(rec["_checks"]) - len(failed), len(rec["_checks"])))
            for c in failed:
                lines.append("  FAIL %s: got %.6g want %.6g (%.1f%% off)"
                             % (c["check"], c["got"], c["want"], 100 * c["rel_err"]))
            dv = rec["_derived"]
            lines.append("  source step %.1f uV | measure V %.4f uV | measure I %.4f nA"
                         % (dv["source_step_v"] * 1e6,
                            dv["measure_v_res_v"] * 1e6,
                            dv["measure_i_res_a"] * 1e9))
            lines.append("  V window %.2f .. %.2f V | I window +/-%.2f mA"
                         % (dv["measure_v_window_v"][0], dv["measure_v_window_v"][1],
                            dv["measure_i_window_a"] * 1e3))
            lines.append("  vernier step: %.3f uV at 1/256, %.1f nV at 1/2048"
                         % (dv["vernier_step_1_256_v"] * 1e6,
                            dv["vernier_step_1_2048_v"] * 1e9))
    return "\n".join(lines)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("capture", nargs="?", help="probe output saved to a file")
    ap.add_argument("--port", help="read live from a serial port instead")
    ap.add_argument("--baud", type=int, default=115200)
    ap.add_argument("--seconds", type=float, default=90.0,
                    help="how long to read when using --port")
    ap.add_argument("--json", help="write the parsed result here")
    args = ap.parse_args()

    if args.port:
        try:
            import serial  # pyserial
        except ImportError:
            sys.exit("pyserial not installed: pip install pyserial")
        import time
        text = []
        with serial.Serial(args.port, args.baud, timeout=1) as sp:
            t0 = time.time()
            while time.time() - t0 < args.seconds:
                chunk = sp.readline().decode("ascii", "replace")
                if chunk:
                    text.append(chunk)
                    sys.stdout.write(chunk)
                    if chunk.startswith("# done"):
                        break
        text = "".join(text)
    elif args.capture:
        with open(args.capture, "r", encoding="ascii", errors="replace") as fh:
            text = fh.read()
    else:
        text = sys.stdin.read()

    d = parse(text)
    print()
    print(summarize(d))

    if args.json:
        with open(args.json, "w", encoding="ascii") as fh:
            json.dump(d, fh, indent=2, sort_keys=True)
        print("\nwrote %s" % args.json)


if __name__ == "__main__":
    main()
