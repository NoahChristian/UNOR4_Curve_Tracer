#!/usr/bin/env python3
"""Read a points.csv of either record format.

    from rowreader import read_rows, bjt_rows

THE ROW FORMAT CHANGED AT RECORD 3 and both shapes exist on the bench:

    record <= 2   seq,curve,visit,idx,t_ms,vbe_cmd,vce_cmd,vbe,ib,vce,ic,
                  vbe_code,ib_code,vce_code,ic_code,skew_ms,clamp
    record 3      seq,curve,visit,idx,t_ms,
                  c<N>_vcmd,c<N>_v,c<N>_i,c<N>_vcode,c<N>_icode, ... ,
                  skew_ms,clamp

The older one named four fixed columns after a transistor's terminals, which
was a ceiling at two cards and a lie for every device that is not a
transistor - a diode run filled `vbe` and `ib` with its RETURN channel. The
newer one carries one group per bound card, named by the CARD so a column
joins to the `bind` table in meta.json.

WHICH SHAPE A FILE IS COMES FROM ITS HEADER, never from a column count: both
are 17 columns wide for two cards, and the legacy layout puts its two
commanded voltages together where the new one interleaves them. A reader that
counted would parse a legacy row into (vbe_cmd, vce_cmd, vbe, ib, vce) for
channel 0 and produce numbers that plot.

ONE READER FOR EVERY TOOL. Two copies of this would drift the first time a
format moved, and the drift would be silent in exactly the way the format
change was designed to stop.
"""
import csv


def read_rows(path):
    """Rows as {'seq','curve','visit','idx','t_ms','skew_ms','clamp','ch'}.

    `ch` is a list in binding order of
    {'card','vcmd','v','i','vcode','icode'}; `card` is None for a record
    written before the header named them.
    """
    out = []
    with open(path, newline="") as fh:
        rd = csv.reader(fh)
        hdr = next(rd, None)
        if not hdr:
            return out

        legacy = "vbe_cmd" in hdr
        cards = []
        if not legacy:
            for name in hdr:
                if name.endswith("_vcmd") and name.startswith("c"):
                    cards.append(int(name[1:-5]))

        for r in rd:
            if len(r) != len(hdr):
                continue            # a row still being written
            try:
                row = {
                    "seq":     int(r[0]),
                    "curve":   int(r[1]),
                    "visit":   int(r[2]),
                    "idx":     int(r[3]),
                    "t_ms":    int(r[4]),
                    "skew_ms": int(r[-2]),
                    "clamp":   int(r[-1]),
                    "ch":      [],
                }
                if legacy:
                    row["ch"] = [
                        {"card": None, "vcmd": float(r[5]), "v": float(r[7]),
                         "i": float(r[8]), "vcode": int(r[11]),
                         "icode": int(r[12])},
                        {"card": None, "vcmd": float(r[6]), "v": float(r[9]),
                         "i": float(r[10]), "vcode": int(r[13]),
                         "icode": int(r[14])},
                    ]
                else:
                    for k, card in enumerate(cards):
                        g = 5 + 5 * k
                        row["ch"].append({
                            "card":  card,
                            "vcmd":  float(r[g]),
                            "v":     float(r[g + 1]),
                            "i":     float(r[g + 2]),
                            "vcode": int(r[g + 3]),
                            "icode": int(r[g + 4]),
                        })
            except (ValueError, IndexError):
                continue
            out.append(row)
    return out


def bjt_rows(path):
    """The same rows under a transistor's names, for the BJT-only tools.

    CHANNEL 0 IS THE BASE AND CHANNEL 1 THE COLLECTOR, which is not an
    assumption about this file so much as a property of the curve and thermal
    classes: both bind slot_base first, in every record version. A tool for a
    class that does NOT - a diode's channel 0 is its return - must read the
    `bind` table in meta.json instead of calling this.
    """
    rows = []
    for r in read_rows(path):
        if len(r["ch"]) < 2:
            continue
        b, c = r["ch"][0], r["ch"][1]
        rows.append({
            "seq": r["seq"], "curve": r["curve"], "visit": r["visit"],
            "idx": r["idx"], "t_ms": r["t_ms"],
            "skew_ms": r["skew_ms"], "clamp": r["clamp"],
            "vbe_cmd": b["vcmd"], "vce_cmd": c["vcmd"],
            "vbe": b["v"], "ib": b["i"],
            "vce": c["v"], "ic": c["i"],
            "vbe_code": b["vcode"], "ib_code": b["icode"],
            "vce_code": c["vcode"], "ic_code": c["icode"],
        })
    return rows
