#!/usr/bin/env python3
"""Exercise the four live-trace modes and watch the ammeter's gate decide.

    python tools/metercheck.py <host> <token> [--stiff <slot>]

THIS ONE TOUCHES HARDWARE, unlike gateprobe.py.  The voltmeter phase enables
nothing, but the ammeter phase closes both cards at 0 V - which is the action
under test - so run it with NOTHING CONNECTED unless you are running the
--stiff phase on purpose.  It posts the monitor off and then /api/smu/safe on
every exit path, including a refusal and a Ctrl-C.

WHAT EACH PHASE IS EVIDENCE OF, because a script that only prints "ok" is not
evidence of anything:

  voltmeter   Neither card is enabled, so both terminals should read their
              own off state.  That reading is not just a check - it IS the
              disabled-output voltage, measured again, and the loading
              current beside it is the other half of phase 0 question 4.
  ammeter     The open terminals are at the off state, so the gate should
              ADMIT and the burden should close.  With nothing connected the
              two currents must then be equal and opposite within the noise.
  --stiff S   The refusal path, which cannot be reached without help: no
              passive reading distinguishes an open terminal from a stiff
              source at the same voltage, so SOMETHING has to be holding the
              node.  Connect any source away from 2.77 V to slot S - a cell,
              a bench supply, the 3V3 pin - and this phase passes only if the
              commit is refused and the message names that slot.

THE WINDOW COMES FROM THE BOARD, never from a constant in here.  It is in
/api/monitor as off_state_v and off_state_tol_v, so retuning the threshold
cannot leave this script checking the old one and reporting a pass.
"""

import json
import sys
import time
import urllib.error
import urllib.parse
import urllib.request

ARGV = sys.argv[1:]
STIFF = None
if "--stiff" in ARGV:
    k = ARGV.index("--stiff")
    try:
        STIFF = int(ARGV[k + 1])
    except (IndexError, ValueError):
        print("--stiff needs a slot number", file=sys.stderr)
        sys.exit(2)
    del ARGV[k:k + 2]

HOST = ARGV[0] if len(ARGV) > 1 else None
TOKEN = ARGV[1] if len(ARGV) > 1 else None
if not HOST or not TOKEN:
    print(__doc__.strip(), file=sys.stderr)
    sys.exit(2)

DRIVE = 0
RETURN = 1
ILIM = 0.005


def get(path):
    url = "http://%s%s" % (HOST, path)
    with urllib.request.urlopen(url, timeout=15) as r:
        return json.loads(r.read().decode("ascii", "replace"))


def post(path, **params):
    q = dict(params)
    q["token"] = TOKEN
    url = "http://%s%s?%s" % (HOST, path, urllib.parse.urlencode(q))
    req = urllib.request.Request(url, data=b"", method="POST")
    try:
        with urllib.request.urlopen(req, timeout=15) as r:
            return r.status, json.loads(r.read().decode("ascii", "replace"))
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read().decode("ascii", "replace"))


def release():
    """Let go, twice over.  The second call is not redundant: the first asks
    the monitor to stop, and the safe-all does not care whether it agreed."""
    try:
        post("/api/monitor", on="0", slot=DRIVE, ret=RETURN)
        post("/api/smu/safe")
    except Exception as e:                   # noqa: BLE001 - last-ditch
        print("  WARNING: could not release the outputs: %s" % e)


def settle(want, timeout=8.0):
    """Poll the state until `want(state)` or the timeout.  Returns the last
    state either way, so a timeout is reported with what it was stuck on."""
    end = time.time() + timeout
    st = get("/api/monitor")
    while time.time() < end:
        if want(st):
            return st
        time.sleep(0.25)
        st = get("/api/monitor")
    return st


def sample():
    """The newest sample, or None.  Its second channel may be null, which
    means that card was not read and is NOT the same as reading zero."""
    d = get("/api/monitor/data")
    rows = d.get("s") or []
    if not rows:
        return None
    t, v, i, v2, i2 = rows[-1]
    return {"t": t, "v": v, "i": i, "v2": v2, "i2": i2}


def amps(x):
    return "not read" if x is None else "%+.3f uA" % (x * 1e6)


def volts(x):
    return "not read" if x is None else "%+.5f V" % x


fails = []


def check(label, ok, detail=""):
    print("  %-46s %s%s" % (label, "ok" if ok else "FAIL",
                            "   " + detail if detail else ""))
    if not ok:
        fails.append(label)


print("host %s, drive slot %d, return slot %d, limit %.3f mA"
      % (HOST, DRIVE, RETURN, ILIM * 1e3))

try:
    st = get("/api/monitor")
    if st.get("blocked"):
        print("a sweep owns the outputs; nothing here can run. Stop it first.")
        sys.exit(2)

    OFF = st.get("off_state_v")
    TOL = st.get("off_state_tol_v")
    if OFF is None or TOL is None:
        print("this board does not publish off_state_v; it predates the "
              "meter modes, so there is nothing here to check.")
        sys.exit(2)
    print("the board's admission window: %.3f +-%.3f V\n" % (OFF, TOL))

    # ---- voltmeter --------------------------------------------------------
    print("voltmeter - neither card enabled")
    code, _ = post("/api/monitor", on="1", mode="meter_v",
                   slot=DRIVE, ret=RETURN, ilim="%.6f" % ILIM, window_s=60)
    check("accepted", code == 200, "HTTP %d" % code)

    st = settle(lambda s: s.get("period_ms"))
    check("running", bool(st.get("on")))
    check("reports driving nothing", st.get("driving") is False)
    check("reports no loop in control", st.get("limited_by") == "none")

    s = sample()
    if s is None:
        check("a sample arrived", False)
    else:
        for name, v in (("slot %d" % DRIVE, s["v"]), ("slot %d" % RETURN, s["v2"])):
            check("%s terminal is at its off state" % name,
                  v is not None and abs(v - OFF) <= TOL, volts(v))
        print("    loading: %s / %s   <- phase 0 question 4's other half"
              % (amps(s["i"]), amps(s["i2"])))

    # ---- ammeter, nothing connected --------------------------------------
    if STIFF is None:
        print("\nammeter - open terminals, so the gate should admit")
        code, _ = post("/api/monitor", on="1", mode="meter_i",
                       slot=DRIVE, ret=RETURN, ilim="%.6f" % ILIM,
                       window_s=60)
        check("accepted", code == 200, "HTTP %d" % code)

        st = settle(lambda s: s.get("driving") or not s.get("on"))
        check("admitted and closed the burden", bool(st.get("driving")),
              st.get("why", "") or "")
        check("not reporting itself at the limit",
              st.get("limited_by") != "current")

        s = sample()
        if s is None or s["i2"] is None:
            check("both cards read", False)
        else:
            resid = s["i"] + s["i2"]
            # Equal and opposite is the free check this mode gets from using
            # both cards.  The tolerance is the limit, not a noise figure:
            # with nothing connected both should read their own leakage, and
            # anything near the LIMIT means a card is regulating.
            check("the two currents are equal and opposite",
                  abs(resid) < ILIM * 0.1,
                  "%s and %s, residual %s"
                  % (amps(s["i"]), amps(s["i2"]), amps(resid)))

    # ---- ammeter against something stiff ---------------------------------
    else:
        print("\nammeter - slot %d is held by something; expect a refusal"
              % STIFF)
        code, _ = post("/api/monitor", on="1", mode="meter_i",
                       slot=DRIVE, ret=RETURN, ilim="%.6f" % ILIM,
                       window_s=60)
        check("accepted the request", code == 200, "HTTP %d" % code)

        st = settle(lambda s: not s.get("on") or s.get("driving"))
        why = st.get("why", "")
        check("refused to close the burden", not st.get("on"),
              "it CLOSED - the gate did not fire" if st.get("driving") else "")
        check("the refusal names slot %d" % STIFF,
              ("slot %d" % STIFF) in why)
        check("nothing is driving after the refusal",
              st.get("driving") is False)
        if why:
            print("    %s" % why)

finally:
    release()
    print("\noutputs released.")

print("%d check(s) failed%s"
      % (len(fails), ": " + ", ".join(fails) if fails else ""))
if STIFF is None:
    print("THE REFUSAL PATH WAS NOT EXERCISED. Connect a source to one card "
          "and re-run with --stiff <slot>; a gate that has never been seen "
          "to fire has not been tested.")
sys.exit(1 if fails else 0)
