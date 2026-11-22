#!/usr/bin/env python3
"""Plant a violation at each gate and check the named refusal comes back.

    python tools/gateprobe.py <host> <token>

TOUCHES NO HARDWARE.  Every case goes to /api/sweep/dryrun, which runs the
same seqGate() a real sweep runs and then stops.  That endpoint exists so the
gates can be tested without a DUT connected - a compliance gate you can only
exercise by wiring up a transistor is a gate nobody exercises.

WHY A TABLE AND NOT A READING OF THE CODE.  A control that has never been seen
to fire has not been tested.  Each case below states the gate it expects by
name, so a gate that silently stops firing - because a limit moved, or because
the argument that reaches it got clamped on the way in - fails this script
instead of passing review.

CASES THAT EXPECT A PASS ARE NOT FILLER.  Half of them sit one step inside a
boundary whose other side is a refusal, so together they measure where the
edge actually is rather than asserting that one exists.
"""

import json
import sys
import urllib.error
import urllib.parse
import urllib.request

HOST = sys.argv[1] if len(sys.argv) > 2 else None
TOKEN = sys.argv[2] if len(sys.argv) > 2 else None
if not HOST or not TOKEN:
    print(__doc__.strip(), file=sys.stderr)
    sys.exit(2)

EIGHT = "0.60,0.61,0.62,0.63,0.64,0.65,0.66,0.67"
NINE = EIGHT + ",0.68"

# (label, params, expected gate or None for a pass)
CASES = [
    ("defaults",                   {},                                    None),

    ("slot index past the end",    {"slot_base": 9},                      "bound_exists"),
    ("both roles on one slot",     {"slot_base": 0, "slot_coll": 0},      "no_double_bind"),
    ("slot not in the inventory",  {"slot_base": 5},                      "slot_absent"),

    ("n_vce below the floor",      {"n_vce": 1},                          "point_count"),
    ("n_vce at the floor",         {"n_vce": 2},                          None),
    ("n_vce at the ceiling",       {"n_vce": 128},                        None),
    ("n_vce past the ceiling",     {"n_vce": 129},                        "point_count"),

    # +/-12.5 V, the MEASURED linear range less margin; see sweep.cpp.  It was
    # +/-11 V, a guess made before the output was characterized.
    ("vce_max at the limit",       {"vce_max": 12.5, "ilim_c": 0.02,
                                    "p_max_w": 0.25},                     None),
    ("vce_max past the limit",     {"vce_max": 12.501},                   "v_range"),
    ("vce_min at the limit",       {"vce_min": -12.5, "vce_max": -1.0,
                                    "ilim_c": 0.02, "p_max_w": 0.25},     None),
    ("vce_min past the limit",     {"vce_min": -12.501},                  "v_range"),
    ("vce range not rising",       {"vce_min": 2.0, "vce_max": 1.0},      "v_range"),
    ("vbe past the limit",         {"vbe": "12.6"},                       "v_range"),

    # 40 mA, the measured sink-path ceiling less margin.  Was 20 mA, a project
    # decision rather than a hardware one.
    ("ilim below the floor",       {"ilim_c": 0.0009},                    "compliance_range"),
    ("ilim at the floor",          {"ilim_c": 0.001},                     None),
    ("ilim at the ceiling",        {"ilim_c": 0.040, "vce_max": 8.0,
                                    "p_max_w": 0.35},                     None),
    ("ilim past the ceiling",      {"ilim_c": 0.0401},                    "compliance_range"),
    ("base ilim past ceiling",     {"ilim_b": 0.0401},                    "compliance_range"),
    # The power gate must still bite at the new ceiling, or raising compliance
    # would have quietly removed the only DUT protection there is.
    ("power gate still bites",     {"ilim_c": 0.040, "vce_max": 12.5},    "dut_power"),

    ("power budget exceeded",      {"vce_max": 8.0, "ilim_c": 0.02,
                                    "p_max_w": 0.1},                      "dut_power"),
    ("power not declared",         {"p_max_w": 0.0},                      "dut_power"),

    ("settle under a conversion",  {"settle_ms": 149},                    "settle_floor"),
    ("settle at one conversion",   {"settle_ms": 150},                    None),

    # Sweep kinds.  0 lin, 1 log, 2..5 piecewise lin/log pairs.
    ("sweep linear",               {"vce_sweep": 0},                      None),
    ("sweep log from zero",        {"vce_sweep": 1},                      "v_range"),
    ("sweep log from 0.1",         {"vce_sweep": 1, "vce_min": 0.1},      None),
    ("piecewise lin/lin",          {"vce_sweep": 2, "vce_break": 0.5},    None),
    ("piecewise lin/log",          {"vce_sweep": 3, "vce_break": 0.5},    None),
    ("piecewise log/lin from 0",   {"vce_sweep": 4, "vce_break": 0.5},    "v_range"),
    ("piecewise break at vce_min", {"vce_sweep": 2, "vce_break": 0.0},    "v_range"),
    ("piecewise break past max",   {"vce_sweep": 2, "vce_break": 9.0,
                                    "vce_max": 8.0},                      "v_range"),
    ("piecewise n_low too small",  {"vce_sweep": 2, "vce_break": 0.5,
                                    "vce_n_low": 1},                      "v_range"),
    ("piecewise n_low too large",  {"vce_sweep": 2, "vce_break": 0.5,
                                    "vce_n_low": 17, "n_vce": 17},        "v_range"),
    ("sweep kind out of range",    {"vce_sweep": 6},                      "v_range"),

    ("cooldown off",               {"cool_ms": 0},                        None),
    ("cooldown at the ceiling",    {"cool_ms": 10000},                    None),
    ("cooldown past the ceiling",  {"cool_ms": 10001},                    "settle_floor"),
    ("cool per watt off",          {"cool_per_w_ms": 0},                  None),
    ("cool per watt in range",     {"cool_per_w_ms": 20000},              None),
    ("cool per watt at ceiling",   {"cool_per_w_ms": 60000},              None),
    ("cool per watt past ceiling", {"cool_per_w_ms": 60001},              "settle_floor"),

    # Documents behavior rather than asserting a refusal: the list is capped by
    # truncation on the way in, so this PASSES with eight curves.  If that ever
    # becomes a refusal this case fails and the change gets noticed.
    ("nine curves requested",      {"vbe": NINE},                         None),
    ("eight curves requested",     {"vbe": EIGHT},                        None),
    ("largest plan expressible",   {"vbe": EIGHT, "n_vce": 128,
                                    "ilim_c": 0.02, "p_max_w": 0.25},     None),
]


def dryrun(params):
    q = dict(params)
    q["token"] = TOKEN
    url = "http://%s/api/sweep/dryrun?%s" % (HOST, urllib.parse.urlencode(q))
    req = urllib.request.Request(url, data=b"", method="POST")
    try:
        with urllib.request.urlopen(req, timeout=15) as r:
            return r.status, json.loads(r.read().decode("ascii", "replace"))
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read().decode("ascii", "replace"))


print("%-28s %-6s %-18s %s" % ("case", "code", "gate", "points / why"))
print("-" * 92)

bad = 0
seen = set()
for label, params, want in CASES:
    code, d = dryrun(params)
    got = d.get("gate")
    passed = d.get("pass")
    if got and got != "ok":
        seen.add(got)

    ok = (passed and want is None) or (not passed and got == want)
    if not ok:
        bad += 1
    detail = ("%d pts, est %ss" % (d.get("points", 0), d.get("est_s", 0))
              if passed else d.get("why", ""))
    print("%-28s %-6d %-18s %s%s"
          % (label, code, got, detail[:46],
             "" if ok else "   <-- EXPECTED %s" % (want or "pass")))

print()
print("gates seen to fire: %s" % ", ".join(sorted(seen)))
print("%d case(s), %d unmet expectation(s)" % (len(CASES), bad))
sys.exit(1 if bad else 0)
