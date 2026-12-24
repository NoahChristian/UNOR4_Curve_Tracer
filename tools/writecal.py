#!/usr/bin/env python3
"""Build a v2 calibration record from one board's measured constants and write it.

    python tools/writecal.py <port> <slot> --board cal/1000.json        (dry run)
    python tools/writecal.py <port> <slot> --board cal/1000.json --commit
    python tools/writecal.py --host <board> <slot> --board cal/1000.json [--commit]

THE CONSTANTS ARE IN A FILE PER BOARD, never in this script, and it refuses to
run without one.  They used to be here, keyed by slot, so anyone following the
calibration steps with --commit wrote this bench's two boards' values onto
their own, marked as measured.  cal/example.json shows the fields, all null;
copy it to cal/<unit_id>.json, fill in what you measured, and leave the rest
null.  Files under cal/ other than the example are gitignored, because they
describe one physical board.

THE FILE NAMES ITS BOARD, AND THE SLOT HAS TO AGREE.  unit_id is required and
is written into the record.  If the slot already holds a record of ours with a
different unit_id, the write is refused: that is another board's calibration.
If the slot holds anything that is neither blank nor a record of ours, such as
a factory calibration, --commit is refused too, because the new record would
take its place.  --replace overrides both, after the backup has been saved.

WITH NO USB PATH TO THE RA4M1, --host sends the same lines through the
host's /api/cal/cmd relay, token derived as tools/otapush.py derives it.

DRY RUN BY DEFAULT.  --commit is required to write anything, because the cal
EEPROM is the one thing on a board that cannot be regenerated from anything
else on this bench.

THE PRIOR CONTENTS ARE SAVED BEFORE ANYTHING IS WRITTEN, to a file under
--backup-dir, and the slave also returns them page by page in its `w-` lines.
That is the only copy that will ever exist of what was there, so it is written
to disk before the first write and the run aborts if it cannot be.

WHAT IS AND IS NOT CORRECTED.  Only the fields the board file gives are
written; the rest stay typical with their provenance bits clear.  The bitmap is
the whole reason this is honest: partial calibration that cannot be told from
full calibration is worse than none, because the first person to trust it has
no way to know which half to doubt.

The board file's fields (BOARD_FIELDS below), each optional but unit_id:

  gain_err_frac     output gain error from an open-circuit ramp, lumped into
                    v_src_lsb (SMU_PROV_GAIN_LUMPED)
  adc_offset_v      the voltage converter's own offset, from a short
  src_offset_v      the source's offset
  i_meas_rout,      the current reading's voltage slope and offset, FROM ONE
  i_meas_offset     FIT AND AS A PAIR (see build())
  ilim_scale,       the source limit's scale and offset, from the limiter into
  ilim_offset_a     a short, as a pair
  tdie_vadc_code,   each converter's code at 298.000 K
  tdie_iadc_code
  cal_temp_c        die temperature at calibration
  ref_uncert_ppm    the reference's uncertainty
  note              free text, printed with the record

Never written, whatever the file says: i_meas_lsb (derived on this bench from
an apparent resistance that also holds the voltage-measure gain error),
i_src_pulldown (the sink limit) and v_meas_lsb (the gain error is not
apportioned between source and measure).  The methods are in
docs/calibration-2026-11-21.md and docs/bench-2026-12-18.md, and this bench's
values are recorded there.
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
# The board file.  See the docstring and cal/example.json.
# ---------------------------------------------------------------------------
BOARD_FIELDS = (
    "unit_id", "gain_err_frac", "adc_offset_v", "src_offset_v",
    "i_meas_rout", "i_meas_offset", "ilim_scale", "ilim_offset_a",
    "tdie_vadc_code", "tdie_iadc_code", "cal_temp_c", "ref_uncert_ppm", "note",
)
MEASURE_FIELDS = BOARD_FIELDS[1:-3]   # those that set a provenance bit
PAIRS = (("i_meas_rout", "i_meas_offset"), ("ilim_scale", "ilim_offset_a"),
         ("tdie_vadc_code", "tdie_iadc_code"))


def load_board(path):
    """Return the board file's fields, or raise ValueError saying why not.

    Strict on purpose: an unknown key is most likely a misspelled field, which
    would otherwise be dropped in silence and leave that value typical.
    """
    with open(path, encoding="utf-8") as fh:
        raw = json.load(fh)
    if not isinstance(raw, dict):
        raise ValueError("not a JSON object")
    m = {k: v for k, v in raw.items() if not k.startswith("_")}
    unknown = sorted(set(m) - set(BOARD_FIELDS))
    if unknown:
        raise ValueError("unknown field(s) %s; the fields are those in "
                         "cal/example.json" % ", ".join(unknown))
    for k in BOARD_FIELDS:
        m.setdefault(k, None)
    uid = m["unit_id"]
    if not isinstance(uid, int) or isinstance(uid, bool) or not 1 <= uid <= 0xFFFE:
        raise ValueError("unit_id must be a whole number from 1 to 65534, "
                         "naming this board")
    for a, b in PAIRS:
        if (m[a] is None) != (m[b] is None):
            raise ValueError("%s and %s come from one fit and are written "
                             "together or not at all; only one is given" % (a, b))
    if all(m[k] is None for k in MEASURE_FIELDS):
        raise ValueError("no measured value in it; everything would stay "
                         "typical")
    m["note"] = m["note"] or ""
    return m


def record_state(prior):
    """Classify one copy's 80 bytes: 'blank', ('ours', unit_id) or 'foreign'."""
    if all(x == 0xFF for x in prior):
        return "blank"
    magic = struct.unpack_from("<H", prior, 0)[0]
    crc = struct.unpack_from("<I", prior, 76)[0]
    if magic == MAGIC and zlib.crc32(bytes(prior[:76])) & 0xFFFFFFFF == crc:
        return ("ours", struct.unpack_from("<H", prior, 62)[0])
    return "foreign"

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


def build(m):
    """Return (80 bytes, field dict, provenance, list of notes) for one board."""
    c = dict(TYP)
    prov = 0
    notes = []

    # --- gain, lumped into the source -------------------------------------
    # Output = v x (k / lsb_assumed), measured as v x (1 + e).  So the true
    # volts-per-code is lsb_assumed x (1 + e), and setting lsb to that makes
    # the commanded value come out.
    if m["gain_err_frac"] is not None:
        g = 1.0 + m["gain_err_frac"]
        c["v_src_lsb"] = TYP["v_src_lsb"] * g
        prov |= P_V_SRC_LSB | P_GAIN_LUMPED
        notes.append("gain %+.4f%% lumped into v_src_lsb; v_meas_lsb left "
                     "typical" % (m["gain_err_frac"] * 100.0))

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
    if m["src_offset_v"] is not None:
        d = int(round(m["src_offset_v"] / abs(TYP["v_src_lsb"])))
        c["v_src_offset"] = TYP["v_src_offset"] - d
        prov |= P_V_SRC_OFF
        notes.append("v_src_offset %+d codes (%.3f mV of source offset)"
                     % (-d, m["src_offset_v"] * 1e3))

    # --- cross-coupling, as a pair -----------------------------------------
    # WRITTEN TOGETHER OR NOT AT ALL, and load_board() refuses a file that
    # gives one.  amps = (icode + vcode*rout - i_meas_offset) * i_meas_lsb, so
    # at any single operating voltage the two are degenerate: moving either
    # shifts the reading the same way.  On this bench rout was once fitted
    # from a 1 kohm load with i_meas_offset left typical, and the current
    # reading broke: a BD139's beta came out 659.  Fit both from one voltage
    # sweep, either into an open output (true current zero; tools/
    # offstatefit.py) or into a precision resistor (true current v / R).
    if m["i_meas_rout"] is not None:
        c["i_meas_rout"] = m["i_meas_rout"]
        c["i_meas_offset"] = m["i_meas_offset"]
        prov |= P_I_MEAS_ROUT | P_I_MEAS_OFF
        notes.append("i_meas_rout %.6f (was %.6f) and i_meas_offset %+d "
                     "(was %+d), from one fit"
                     % (m["i_meas_rout"], TYP["i_meas_rout"],
                        m["i_meas_offset"], TYP["i_meas_offset"]))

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
    if m["tdie_vadc_code"] is not None:
        c["tdie_vadc_code"] = m["tdie_vadc_code"]
        c["tdie_iadc_code"] = m["tdie_iadc_code"]
        prov |= P_TDIE_V | P_TDIE_I
        notes.append("die temperature codes at 298 K: V %d, I %d"
                     % (m["tdie_vadc_code"], m["tdie_iadc_code"]))
    cal_temp_c100 = 0
    if m["cal_temp_c"] is not None:
        cal_temp_c100 = int(round(m["cal_temp_c"] * 100))
        prov |= P_CAL_TEMP
        notes.append("calibrated at %.2f C die temperature" % m["cal_temp_c"])
    ref_ppm = int(m["ref_uncert_ppm"] or 0)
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
    struct.pack_into("<H", b, 62, m["unit_id"])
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
    ap.add_argument("--board", help="this board's constants, cal/<unit_id>.json "
                                    "(required; see cal/example.json)")
    ap.add_argument("--backup-dir", default="docs")
    ap.add_argument("--commit", action="store_true")
    ap.add_argument("--replace", action="store_true",
                    help="write over another unit's record or a foreign one")
    args = ap.parse_args()

    if not args.board:
        print("writecal: --board is required.  Copy cal/example.json to "
              "cal/<unit_id>.json and fill in what you measured on that board.",
              file=sys.stderr)
        return 2
    try:
        board = load_board(args.board)
    except (OSError, ValueError) as e:
        print("writecal: %s: %s" % (args.board, e), file=sys.stderr)
        return 2

    rec, fields, prov, notes = build(board)
    print("record for unit %d in slot %d, %d bytes, provenance 0x%04X"
          % (board["unit_id"], args.slot, len(rec), prov))
    for n in notes:
        print("  - " + n)
    print()
    if board["note"]:
        print("  " + board["note"])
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

        # WHOSE IS IT?  Each copy on its own, because a write interrupted
        # once can leave the two different.
        refuse = []
        for base in ADDRS:
            copy = b"".join(prior[base + p] for p in range(0, REC_SIZE, PAGE))
            st = record_state(copy)
            if st == "blank":
                print("  copy at 0x%02X: blank" % base)
            elif st == "foreign":
                print("  copy at 0x%02X: NOT a calibration record of this "
                      "firmware's (a factory calibration, or another tool's)"
                      % base)
                refuse.append("0x%02X holds data that is not ours" % base)
            elif st[1] != board["unit_id"]:
                print("  copy at 0x%02X: unit %d's record" % (base, st[1]))
                refuse.append("0x%02X is unit %d's record, and %s is unit %d"
                              % (base, st[1], args.board, board["unit_id"]))
            else:
                print("  copy at 0x%02X: unit %d's record, replaced by this one"
                      % (base, st[1]))
        print()

        if refuse and not args.replace:
            print("writecal: refusing to write: %s.  The backup above is "
                  "saved; --replace writes anyway." % "; ".join(refuse),
                  file=sys.stderr)
            return 6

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
