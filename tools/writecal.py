#!/usr/bin/env python3
"""Build a v2 calibration record from measured constants and write it.

    python tools/writecal.py <port> <slot> --backup-dir docs --dry-run
    python tools/writecal.py <port> <slot> --backup-dir docs --commit
    python tools/writecal.py --host <board> <slot> --backup-dir docs [--commit]

WITH NO USB PATH TO THE RA4M1, --host sends the same lines through the
host's /api/cal/cmd relay, token derived as tools/otapush.py derives it.

DRY RUN BY DEFAULT.  --commit is required to write anything, because the cal
EEPROM is the one thing on a board that cannot be regenerated from anything
else on this bench.

THE PRIOR CONTENTS ARE SAVED BEFORE ANYTHING IS WRITTEN, to a file under
--backup-dir, and the slave also returns them page by page in its `w-` lines.
That is the only copy that will ever exist of what was there, so it is written
to disk before the first write and the run aborts if it cannot be.

WHAT IS AND IS NOT CORRECTED.  Six fields are measured well enough to write;
seven stay typical with their provenance bits clear.  The bitmap is the whole
reason this is honest: partial calibration that cannot be told from full
calibration is worse than none, because the first person to trust it has no
way to know which half to doubt.

Left typical on purpose:

  i_meas_lsb      measured about 0.41% high, but DERIVED from an apparent
                  resistance that also contains the voltage-measure gain error
                  - which is not separated yet.  Correcting it by a figure
                  whose own uncertainty is its own size buys nothing.
  i_meas_offset   never measured separately.
  i_src_pulldown  the sink limit was never swept; only the source was.
  v_meas_lsb      the gain error is not apportioned between source and
                  measure, so all of it goes into v_src_lsb and this stays
                  typical.  SMU_PROV_GAIN_LUMPED records that.
  tdie_*          (filled 2026-12-18) each converter's code at 298.000 K, from two
                  cold starts against a room thermometer; see
                  docs/bench-2026-12-18.md.
"""

import argparse
import json
import os
import struct
import sys
import time
import zlib

import serial

# ---------------------------------------------------------------------------
# Typicals, mirroring smuCalDefaults() in shared/smucal.h.
# ---------------------------------------------------------------------------
TYP = {
    "v_src_offset": 29801,
    "v_src_lsb": -6.852983e-4,
    "i_src_pullup_offset": 324,
    "i_src_pullup_lsb": 6.273333e-07,
    "i_src_pulldown_offset": -262,
    "i_src_pulldown_lsb": 6.226666e-07,
    "v_meas_offset": -1525982,
    "v_meas_lsb": 2.158354e-06,
    "i_meas_lsb": -6.538718e-09,
    "i_meas_rout": 0.00813102536,
    "i_meas_offset": -2420,
    "tdie_vadc_code": 0,
    "tdie_iadc_code": 0,
}

# ---------------------------------------------------------------------------
# What this bench measured, per slot.  See docs/envelope-2026-11-21.md.
# ---------------------------------------------------------------------------
MEASURED = {
    1: {
        # Section 3: open-circuit fit, positive ramp.
        "gain_err_frac": 0.001339,
        # Section 4b: the short is a 0 V reference, so these are separated.
        "adc_offset_v": 1.685e-3,
        "src_offset_v": 11.503e-3,
        # 2026-12-18: FROM A REAL CURRENT, as a pair.  10 kohm 0.01 % on
        # slot 1, 201 points over -12..+12 V, true current v / R.  The
        # 11-21 pair (0.006104, -2002, open output) left +305 nA and
        # -47.8 nA/V across that sweep; this pair fits it flat, 65 nA rms.
        # See docs/bench-2026-12-18.md.
        "i_meas_rout": 0.006088,
        "i_meas_offset": -2025,
        # 11-21: FROM THE OFF-STATE FIT - see tools/offstatefit.py and
        # docs/offstatefit-2026-11-21.capture.txt.  25 points, residual 40 nA
        # rms, which is the instrument's own noise floor.
        #
        # The history is worth keeping, because the failure is instructive.
        # i_meas_rout was first written as 0.005236, derived from a 1 kohm load
        # with i_meas_offset taken on trust at its typical -2420.  That broke
        # this channel's current reading: base current fell to 2.5 uA where it
        # should have been about 30 uA, and beta came out 659 on a BD139.
        #
        # WHY.  amps = (icode + vcode*rout - i_meas_offset) * i_meas_lsb.  At
        # a single operating voltage rout and i_meas_offset are DEGENERATE -
        # moving either shifts the reading the same way - so a fit that pins
        # one while assuming the other is correct is not measuring either.  The
        # 1 kohm derivation fitted the SLOPE and took i_meas_offset on trust,
        # and i_meas_offset is demonstrably wrong: an off-state run read
        # +17.5 uA on this channel with the device off, where the true current
        # was zero.  Changing rout alone then moved the reading by -23 uA.
        #
        # THE FIX IS THE MEASUREMENT THE PLAN ALREADY SPECIFIES and whose
        # output was half ignored: with the output open, true current is zero
        # at every voltage, so fitting ic_code = a + b*vc_code over a voltage
        # sweep gives i_meas_rout = -b AND i_meas_offset = a, both exactly and
        # with no LSB sizes involved.  They come as a PAIR or not at all.
        # Section 5: the limiter into a short, where V_out is near zero.
        "ilim_scale": 0.99351,
        "ilim_offset_a": -149.28e-6,
        # 2026-12-18 bench: code at 298.000 K from two cold starts at
        # 293.71 K room air; no logged temperature for the 12-18 current
        # sweep, so cal_temp_c is left unset rather than guessed.
        "tdie_vadc_code": 2150802,
        "tdie_iadc_code": 2148745,
        "cal_temp_c": None,
        "ref_uncert_ppm": 100,       # the 10 kohm, 0.01 %
        "note": "slot 1: offsets separated by a short; limiter swept 1..40 mA",
    },
    0: {
        # Only the open-circuit fit exists for this board - no short was
        # applied to it, so the offset is NOT separated and the whole of it
        # goes into the source term.
        "gain_err_frac": 0.001115,
        "adc_offset_v": None,
        "src_offset_v": 3.764e-3,
        # Off-state fit, as a pair.  25 points, residual 49 nA rms.  This
        # reproduces an earlier off-state fit on this board to four figures
        # (0.005569 against 0.005567), which is the only cross-check either
        # measurement has.
        # 2026-12-18: FROM A REAL CURRENT, as a pair.  10 kohm 0.01 % on
        # slot 0, 201 points over -12..+12 V, true current v / R.  The
        # 11-21 pair (0.005569, -1483) left -105 nA and -7.7 nA/V; this
        # pair fits that sweep flat, 59 nA rms.  About -16 nA/V of the
        # slope is current gain error, folded in here.  Written on request
        # although near the run-to-run wander; see docs/bench-2026-12-18.md.
        "i_meas_rout": 0.005566,
        "i_meas_offset": -1463,
        "ilim_scale": None,
        "ilim_offset_a": None,
        # 2026-12-18 bench: as slot 1.  cal_temp_c is the mean of both
        # converters over the 10 kohm sweep, 21.5..27.4 C.
        "tdie_vadc_code": 2157500,
        "tdie_iadc_code": 2130249,
        "cal_temp_c": 25.32,
        "ref_uncert_ppm": 100,       # the 10 kohm, 0.01 %
        "note": "slot 0: cross-coupling pair measured; offset NOT separated "
                "(no short applied); limiter not swept",
    },
}

# Provenance bits, mirroring smucalrec.h.
P_V_SRC_OFF, P_V_SRC_LSB = 1 << 0, 1 << 1
P_I_PU_OFF, P_I_PU_LSB = 1 << 2, 1 << 3
P_V_MEAS_OFF, P_V_MEAS_LSB = 1 << 6, 1 << 7
P_I_MEAS_ROUT, P_I_MEAS_OFF = 1 << 9, 1 << 10
P_TDIE_V, P_TDIE_I, P_CAL_TEMP = 1 << 11, 1 << 12, 1 << 13
P_GAIN_LUMPED = 1 << 14

MAGIC, VERSION, METHOD_VER = 0x5343, 2, 1
REC_SIZE, PAGE = 80, 16
ADDRS = (0x00, 0xB0)


def build(slot):
    """Return (80 bytes, field dict, provenance, list of notes)."""
    c = dict(TYP)
    m = MEASURED[slot]
    prov = 0
    notes = []

    # --- gain, lumped into the source -------------------------------------
    # Output = v x (k / lsb_assumed), measured as v x (1 + e).  So the true
    # volts-per-code is lsb_assumed x (1 + e), and setting lsb to that makes
    # the commanded value come out.
    g = 1.0 + m["gain_err_frac"]
    c["v_src_lsb"] = TYP["v_src_lsb"] * g
    prov |= P_V_SRC_LSB | P_GAIN_LUMPED
    notes.append("gain %+.4f%% lumped into v_src_lsb; v_meas_lsb left typical"
                 % (m["gain_err_frac"] * 100.0))

    # --- the converter's own offset, where it is known --------------------
    if m["adc_offset_v"] is not None:
        d = int(round(m["adc_offset_v"] / TYP["v_meas_lsb"]))
        c["v_meas_offset"] = TYP["v_meas_offset"] + d
        prov |= P_V_MEAS_OFF
        notes.append("v_meas_offset %+d codes (%.3f mV of converter offset)"
                     % (d, m["adc_offset_v"] * 1e3))

    # --- the source's offset ----------------------------------------------
    # code = v_src_offset + round(v / |v_src_lsb|) and output rises with code,
    # so to lower the output the offset goes down.
    d = int(round(m["src_offset_v"] / abs(TYP["v_src_lsb"])))
    c["v_src_offset"] = TYP["v_src_offset"] - d
    prov |= P_V_SRC_OFF
    notes.append("v_src_offset %+d codes (%.3f mV of source offset)"
                 % (-d, m["src_offset_v"] * 1e3))

    # --- cross-coupling, as a pair -----------------------------------------
    # WRITTEN TOGETHER OR NOT AT ALL.  The two are degenerate at any single
    # operating voltage, so writing one while leaving the other typical is how
    # slot 1's current reading was broken once already.  Requiring both to be
    # present makes that unrepeatable rather than merely discouraged.
    if m.get("i_meas_rout") is not None and m.get("i_meas_offset") is not None:
        c["i_meas_rout"] = m["i_meas_rout"]
        c["i_meas_offset"] = m["i_meas_offset"]
        prov |= P_I_MEAS_ROUT | P_I_MEAS_OFF
        notes.append("i_meas_rout %.6f (was %.6f) and i_meas_offset %+d "
                     "(was %+d), from one fit"
                     % (m["i_meas_rout"], TYP["i_meas_rout"],
                        m["i_meas_offset"], TYP["i_meas_offset"]))
    elif m.get("i_meas_rout") is not None or m.get("i_meas_offset") is not None:
        notes.append("REFUSED to write the cross-coupling: rout and "
                     "i_meas_offset must come from one fit, and only one of "
                     "them was supplied")

    # --- the source current limit -----------------------------------------
    # Delivered = G*a + B.  Solving for the pair that makes delivered == a:
    #   lsb' = G * lsb        off' = off + B / (G * lsb)
    if m["ilim_scale"] is not None:
        G, B = m["ilim_scale"], m["ilim_offset_a"]
        lsb2 = TYP["i_src_pullup_lsb"] * G
        off2 = TYP["i_src_pullup_offset"] + int(round(B / lsb2))
        c["i_src_pullup_lsb"] = lsb2
        c["i_src_pullup_offset"] = off2
        prov |= P_I_PU_LSB | P_I_PU_OFF
        notes.append("limiter scale %+.3f%% and %+.1f uA offset -> lsb %.6e, "
                     "offset %d (valid near V_out = 0)"
                     % ((G - 1) * 100.0, B * 1e6, lsb2, off2))

    # --- die temperature and traceability ----------------------------------
    # Each converter's code at 298.000 K, the convention the firmware's
    # fixed 298000 mK / 2272596 already uses, so a reading can be scaled
    # by the record's value in place of the borrowed one.
    if m.get("tdie_vadc_code") and m.get("tdie_iadc_code"):
        c["tdie_vadc_code"] = m["tdie_vadc_code"]
        c["tdie_iadc_code"] = m["tdie_iadc_code"]
        prov |= P_TDIE_V | P_TDIE_I
        notes.append("die temperature codes at 298 K: V %d, I %d"
                     % (m["tdie_vadc_code"], m["tdie_iadc_code"]))
    cal_temp_c100 = 0
    if m.get("cal_temp_c") is not None:
        cal_temp_c100 = int(round(m["cal_temp_c"] * 100))
        prov |= P_CAL_TEMP
        notes.append("calibrated at %.2f C die temperature" % m["cal_temp_c"])
    ref_ppm = int(m.get("ref_uncert_ppm") or 0)
    if ref_ppm:
        notes.append("reference uncertainty %d ppm" % ref_ppm)

    b = bytearray(REC_SIZE)
    struct.pack_into("<H", b, 0, MAGIC)
    b[2] = VERSION
    b[3] = METHOD_VER
    struct.pack_into("<I", b, 4, prov)
    struct.pack_into("<h", b, 8, c["v_src_offset"])
    struct.pack_into("<f", b, 10, c["v_src_lsb"])
    struct.pack_into("<h", b, 14, c["i_src_pullup_offset"])
    struct.pack_into("<f", b, 16, c["i_src_pullup_lsb"])
    struct.pack_into("<h", b, 20, c["i_src_pulldown_offset"])
    struct.pack_into("<f", b, 22, c["i_src_pulldown_lsb"])
    struct.pack_into("<i", b, 26, c["v_meas_offset"])
    struct.pack_into("<f", b, 30, c["v_meas_lsb"])
    struct.pack_into("<f", b, 34, c["i_meas_lsb"])
    struct.pack_into("<f", b, 38, c["i_meas_rout"])
    struct.pack_into("<i", b, 42, c["i_meas_offset"])
    struct.pack_into("<i", b, 46, c["tdie_vadc_code"])
    struct.pack_into("<i", b, 50, c["tdie_iadc_code"])
    struct.pack_into("<I", b, 54, int(time.time()))
    struct.pack_into("<h", b, 58, cal_temp_c100)   # 0 unless P_CAL_TEMP
    struct.pack_into("<H", b, 60, ref_ppm)         # 0 = not recorded
    struct.pack_into("<H", b, 62, 1000 + slot)  # unit_id, provisional
    struct.pack_into("<I", b, 76, zlib.crc32(bytes(b[:76])) & 0xFFFFFFFF)
    return bytes(b), c, prov, notes


# --------------------------------------------------------------- transport ---

def readlines_for(sp, seconds):
    out, end = [], time.time() + seconds
    while time.time() < end:
        raw = sp.readline()
        if raw:
            s = raw.decode("ascii", "replace").strip()
            if s:
                out.append(s)
    return out


class NetLink:
    """The same lines, through the host's /api/cal/cmd relay.

    For when there is no USB path to the RA4M1, only the network.  The host
    forwards one line and returns the lines that came back within wait_ms;
    the token is derived the way tools/otapush.py derives it, never typed.
    """

    def __init__(self, host):
        sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
        import otapush
        self.host = host
        self.token = otapush.derive_token(host, otapush.DEFAULT_SEED)
        if otapush.verify_token(self.token) is False:
            raise RuntimeError("derived token does not match api_token.h")

    def send(self, cmd, wait):
        import urllib.parse
        import urllib.request
        # X, safe-all, is not a calibration verb and the relay refuses it;
        # the host's own safe route does the same thing and says so.
        path = "/api/smu/safe" if cmd == "X" else "/api/cal/cmd"
        body = urllib.parse.urlencode({
            "token": self.token, "cmd": cmd,
            "wait_ms": str(int(wait * 1000))}).encode("ascii")
        req = urllib.request.Request("http://%s%s" % (self.host, path),
                                     data=body, method="POST")
        if cmd == "X":
            with urllib.request.urlopen(req, timeout=10) as r:
                return [r.read().decode("ascii", "replace")]
        with urllib.request.urlopen(req, timeout=wait + 10) as r:
            return json.loads(r.read().decode("ascii", "replace"))["lines"]

    def close(self):
        pass


def send(sp, cmd, wait=0.5):
    if isinstance(sp, NetLink):
        return sp.send(cmd, wait)
    sp.write((cmd + "\n").encode("ascii"))
    sp.flush()
    return readlines_for(sp, wait)


def ee_read(sp, slot, off, n):
    for ln in send(sp, "G %d %d %d" % (slot, off, n), 0.6):
        f = ln.split()
        if len(f) == 5 and f[0] == "g":
            return bytes.fromhex(f[4])
    return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("port", nargs="?", help="serial port to the RA4M1")
    ap.add_argument("--host", help="instead of a port: the board, through the host relay")
    ap.add_argument("slot", type=int)
    ap.add_argument("--backup-dir", default="docs")
    ap.add_argument("--commit", action="store_true")
    args = ap.parse_args()

    if args.slot not in MEASURED:
        print("writecal: nothing measured for slot %d" % args.slot,
              file=sys.stderr)
        return 2

    rec, fields, prov, notes = build(args.slot)
    print("record for slot %d, %d bytes, provenance 0x%04X"
          % (args.slot, len(rec), prov))
    for n in notes:
        print("  - " + n)
    print()
    print("  " + MEASURED[args.slot]["note"])
    print()

    if bool(args.port) == bool(args.host):
        print("writecal: give a serial port or --host, not both",
              file=sys.stderr)
        return 2
    if args.host:
        sp = NetLink(args.host)
    else:
        sp = serial.Serial(args.port, 115200, timeout=0.15)
        time.sleep(0.4)
        sp.reset_input_buffer()
    try:
        st = send(sp, "?", 1.0)
        if [l for l in st if l.startswith("# slot") and "en=1" in l]:
            print("writecal: an output is enabled; the slave will refuse",
                  file=sys.stderr)
            return 3

        # READ EVERYTHING FIRST, and get it onto disk, before any write.
        prior = {}
        for base in ADDRS:
            for p in range(0, REC_SIZE, PAGE):
                got = ee_read(sp, args.slot, base + p, PAGE)
                if got is None:
                    print("writecal: could not read 0x%02X; aborting before "
                          "any write" % (base + p), file=sys.stderr)
                    return 4
                prior[base + p] = got

        stamp = time.strftime("%Y%m%d-%H%M%S")
        path = os.path.join(args.backup_dir,
                            "eeprom-slot%d-prior-%s.capture.json"
                            % (args.slot, stamp))
        with open(path, "w") as fh:
            json.dump({"slot": args.slot, "when": stamp,
                       "prior": {("0x%02X" % k): v.hex().upper()
                                 for k, v in sorted(prior.items())}},
                      fh, indent=2)
        print("prior contents saved to %s" % path)
        allff = all(all(x == 0xFF for x in v) for v in prior.values())
        allzero = all(all(x == 0x00 for x in v) for v in prior.values())
        print("  that region was %s"
              % ("blank (all 0xFF)" if allff else
                 "all zeros" if allzero else "NOT BLANK - read the file"))
        print()

        if not args.commit:
            print("DRY RUN. Nothing written. Re-run with --commit to write.")
            return 0

        okall = True
        for base in ADDRS:
            for p in range(0, REC_SIZE, PAGE):
                page = rec[p:p + PAGE]
                rep = send(sp, "W %d %d %s"
                           % (args.slot, base + p, page.hex().upper()), 0.8)
                done = [l for l in rep if l.startswith("w ")]
                if not done or done[0].split()[-1] != "1":
                    okall = False
                    print("  0x%02X FAILED: %s" % (base + p, "; ".join(rep)))
                else:
                    print("  0x%02X written and verified" % (base + p))
        print()
        if not okall:
            print("writecal: at least one page failed; the prior contents are "
                  "in %s" % path, file=sys.stderr)
            return 5

        # Does the SLAVE now use it?  That is the only question that matters:
        # a record that reads back correctly and is not in use is the worst
        # outcome available.
        #
        # B? FIRST.  The slave reads each record once, at discovery, and
        # keeps it in RAM; without this, C? reports the record from BEFORE
        # the write (found 2026-12-18, when it still said -2002).
        send(sp, "B?", 2.0)
        for ln in send(sp, "C? %d" % args.slot, 1.0):
            if ln.startswith("c ") or ln.strip().startswith("cal slot"):
                print("  " + ln)
    finally:
        send(sp, "X", 0.4)
        sp.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
