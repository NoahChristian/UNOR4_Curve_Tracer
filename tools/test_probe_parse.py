#!/usr/bin/env python3
"""Self-test for probe_parse.py.  No hardware, no serial port.

Builds a synthetic EEPROM image from the reference firmware's documented
typical calibration values, renders it as the probe sketch would print it, and
asserts that the parser recovers every field and that all four consistency
relations pass.

Then it corrupts fields one at a time and asserts the relevant check FAILS.
Those negative cases are the point: a set of relations that has never been seen
to reject anything has not been tested, and would report clean on a scrambled
record.

Run:  python tools/test_probe_parse.py
"""

import struct
import sys

import probe_parse as pp

# The reference firmware's typical (non-factory) calibration values.
REF = {
    "cal_key": 0x1234,
    "v_src_offset": 29801,
    "v_src_lsb": -0.0006852983,
    "i_src_pullup_offset": 324,
    "i_src_pullup_lsb": 6.273333e-07,
    "i_src_pulldown_offset": -262,
    "i_src_pulldown_lsb": 6.226666e-07,
    "v_meas_offset": -1525982,
    "v_meas_lsb": 2.158354e-06,
    "i_meas_lsb": -6.538718e-09,
    "i_meas_rout": 0.008131025,
    "i_meas_offset": -2420,
    "tdie_vadc_code": 2272596,
    "tdie_iadc_code": 2272596,
}

FAILS = 0
CASES = 0


def check(cond, label):
    global FAILS, CASES
    CASES += 1
    if cond:
        print("  ok    %s" % label)
    else:
        FAILS += 1
        print("  FAIL  %s" % label)


def pack_cal(rec):
    return struct.pack(pp.CAL_FMT, *[rec[f] for f in pp.CAL_FIELDS])


def build_image(user=None, factory=None):
    raw = bytearray(b"\xff" * 256)
    if user is not None:
        raw[pp.CAL_ADDR:pp.CAL_ADDR + pp.CAL_SIZE] = pack_cal(user)
    if factory is not None:
        b = pp.CAL_ADDR + pp.CAL_SIZE
        raw[b:b + pp.CAL_SIZE] = pack_cal(factory)
    return bytes(raw)


def render(raw, slot=0):
    """Render an image exactly as the sketch prints it."""
    lines = ["# CurveTracer probe - READ ONLY, no DAC writes",
             "# adc_cfg=0x04 timeout_ms=400",
             "# discovery",
             "slot %d dac=1 vadc=1 iadc=1 eeprom=1  "
             "addr=0x11/0x14/0x15/0x51" % slot,
             "# eeprom"]
    for off in range(0, 256, 16):
        row = " ".join("%02X" % b for b in raw[off:off + 16])
        lines.append("eeprom %d 0x%02X %s " % (slot, off, row))
    return "\n".join(lines) + "\n"


def region(text, slot=0, name="user"):
    return pp.parse(text)["eeprom"][slot]["regions"][name]


print("layout")
check(pp.CAL_SIZE == 48,
      "cal record packs to 48 bytes on the AVR layout (got %d)" % pp.CAL_SIZE)
check(len(pp.CAL_FIELDS) == 14, "14 fields declared")
check(struct.calcsize("<" + pp.CAL_FMT[1:]) == 48, "format string is unpadded")

print("\nround trip")
rec = region(render(build_image(user=REF)))
check(rec["_key_present"], "cal key recognized at 0x40")
for f in pp.CAL_FIELDS:
    got, want = rec[f], REF[f]
    if isinstance(want, float):
        okf = abs(got - want) <= abs(want) * 1e-6
    else:
        okf = got == want
    check(okf, "field %s recovered (%r)" % (f, got))

print("\nfactory region placement")
alt = dict(REF, v_src_offset=12345)
d = pp.parse(render(build_image(user=REF, factory=alt)))
regs = d["eeprom"][0]["regions"]
check(regs["factory"]["_addr"] == 0x70,
      "factory region sits at 0x70 = 0x40 + 48 (got 0x%02X)" % regs["factory"]["_addr"])
check(regs["factory"]["v_src_offset"] == 12345, "factory region decoded independently")
check(regs["user"]["v_src_offset"] == 29801, "user region unaffected")

print("\nconsistency relations pass on the reference record")
for c in rec["_checks"]:
    check(c["pass"], "%s (%.3f%% off, tol %.0f%%)"
          % (c["check"], 100 * c["rel_err"], 100 * c["tol"]))

print("\nderived figures")
dv = rec["_derived"]
check(abs(dv["source_step_v"] - 685.3e-6) < 1e-6,
      "source step ~685 uV (got %.1f uV)" % (dv["source_step_v"] * 1e6))
check(abs(dv["measure_v_res_v"] - 2.158e-6) < 1e-9,
      "measure V resolution ~2.158 uV")
check(abs(dv["measure_i_window_a"] - 0.0549) < 0.001,
      "measure I window ~+/-54.9 mA (got %.1f mA)" % (dv["measure_i_window_a"] * 1e3))
check(abs(dv["vernier_step_1_256_v"] - 2.665e-6) < 5e-9,
      "1/256 vernier step ~2.665 uV (got %.3f uV)" % (dv["vernier_step_1_256_v"] * 1e6))
check(abs(dv["vernier_step_1_2048_v"] - 334e-9) < 2e-9,
      "1/2048 vernier step ~334 nV (got %.1f nV)" % (dv["vernier_step_1_2048_v"] * 1e9))
check(dv["vernier_step_1_2048_v"] < dv["measure_v_res_v"] / 4,
      "1/2048 step subdivides an ADC LSB at least 4x")

print("\nNEGATIVE CASES - these must FAIL a named check")


def expect_fail(mutation, substr, label):
    bad = dict(REF)
    bad.update(mutation)
    r = region(render(build_image(user=bad)))
    if not r["_key_present"]:
        check(False, "%s (key lost, test is wrong)" % label)
        return
    hits = [c for c in r["_checks"] if substr in c["check"] and not c["pass"]]
    check(bool(hits), label)


expect_fail({"v_src_lsb": -0.0006852983 * 1.5}, "v_src_lsb",
            "a 50% wrong source LSB is rejected")
expect_fail({"i_meas_lsb": -6.538718e-09 * 10}, "i_meas_lsb",
            "a 10x wrong current LSB is rejected")
expect_fail({"v_meas_offset": -100000}, "v_meas_offset",
            "a zero-point 15x off is rejected")
expect_fail({"i_src_pullup_lsb": 6.273333e-05}, "i_src_pullup",
            "a 100x wrong compliance LSB is rejected")

# Field-shift corruption: what reading the record with ARM padding would do.
# Shifting the tail by four bytes must break at least one relation.
shifted = bytearray(build_image(user=REF))
blob = bytes(shifted[pp.CAL_ADDR:pp.CAL_ADDR + pp.CAL_SIZE])
shifted[pp.CAL_ADDR + 2:pp.CAL_ADDR + pp.CAL_SIZE] = blob[0:pp.CAL_SIZE - 2]
r = region(render(bytes(shifted)))
bad_checks = [c for c in r.get("_checks", []) if not c["pass"]] if r["_key_present"] else []
check((not r["_key_present"]) or bool(bad_checks),
      "a 2-byte field shift is caught (key lost or a relation fails)")

print("\nno-key case")
r = region(render(build_image(user=None, factory=None)))
check(not r["_key_present"], "a blank EEPROM reports no cal key, not a cal record")
check("_checks" not in r, "no checks are claimed for a record that has no key")

print("\n%d case(s), %d failure(s)" % (CASES, FAILS))
sys.exit(1 if FAILS else 0)
