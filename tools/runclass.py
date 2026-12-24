#!/usr/bin/env python3
"""Start one measurement-class run on the board, wait for it, fetch the rows.

    python tools/runclass.py <repo> <host> <out.csv> k=v [k=v ...]

    python tools/runclass.py . curvetracer.local fam.csv \\
        mclass=0 vbe=0.60,0.62,0.64 vce_min=0 vce_max=8 n_vce=17 \\
        ilim_c=0.020 ilim_b=0.002 p_max_w=0.300

Every k=v goes to the board untouched, so this needs no change when a plan
field is added - the host refuses an argument it does not know with a 400
naming it, the gates decide whether the plan may run, and the accepted plan
comes back, in summary, as the `plan` object of GET /api/sweep and
/api/status.

THE RUN IS THE BOARD'S, NOT THIS SCRIPT'S.  /api/sweep returns a run_id and
the rows land in flash as they are measured, so killing this at any point
loses nothing: the sweep keeps going, and the web page or
`GET /api/run?id=<n>&fmt=csv` (Details.md, "Getting the results off the
board") will find it afterward.  That is the same property the browser relies
on, and it is why this polls rather than streams.

THE TOKEN GOES IN THE BODY, NOT THE QUERY STRING.  A query string reaches
server logs, shell history and the Referer header of anything loaded
afterwards; a form body does not.  `web/app.js` has said so since it was
written and this script did not match it - the token was in the URL of every
call until 2026-11-22.  The board reads either, so the difference was never
going to announce itself.

There is a MATLAB mirror of this at tools/runclass.m.  THE TWO ARE MEANT TO
STAY IN STEP: same arguments, same order of operations, same output file.  If
you change what one of them sends, change the other.
"""
import base64
import hashlib
import hmac
import json
import os
import re
import sys
import time
import urllib.error
import urllib.parse
import urllib.request

POLL_S     = 3.0        # floor; the board's own poll_ms raises it if larger
TIMEOUT_S  = 1800.0     # a 4096-point plan at ~1 s/point and then some


def usage():
    sys.exit(__doc__.strip().splitlines()[2].strip())


if len(sys.argv) < 5:
    usage()

repo, host, out = sys.argv[1], sys.argv[2], sys.argv[3]
try:
    plan = dict(kv.split("=", 1) for kv in sys.argv[4:])
except ValueError:
    usage()


def get(path, timeout=20, raw=False):
    with urllib.request.urlopen("http://%s%s" % (host, path), timeout=timeout) as r:
        b = r.read()
    return b if raw else json.loads(b.decode("ascii", "replace"))


def post(path, params, timeout=30):
    body = urllib.parse.urlencode(params).encode("ascii")
    req = urllib.request.Request(
        "http://%s%s" % (host, path), data=body, method="POST",
        headers={"Content-Type": "application/x-www-form-urlencoded"})
    with urllib.request.urlopen(req, timeout=timeout) as r:
        return r.status, json.loads(r.read().decode("ascii", "replace"))


def api_token():
    """Derive this board's token.  Never printed, never written to a file."""
    w = get("/api/wifi")
    m = re.findall(r"(?:[0-9A-Fa-f]{2}:){5}[0-9A-Fa-f]{2}", json.dumps(w))
    if not m:
        sys.exit("no MAC in /api/wifi; cannot derive the token")
    mac = bytes(int(x, 16) for x in m[0].split(":"))
    with open(os.path.join(repo, "tools", ".apiseed"), "rb") as fh:
        seed = fh.read().strip()
    return base64.urlsafe_b64encode(
        hmac.new(seed, mac, hashlib.sha256).digest()).decode()[:24]


tok = api_token()

try:
    code, d = post("/api/sweep", dict(plan, token=tok))
except urllib.error.HTTPError as e:
    sys.exit("start refused %d: %s" % (e.code, e.read().decode("ascii", "replace")))

print("start %d: %s" % (code, json.dumps(d)))
rid = d.get("run_id")
if rid is None:
    sys.exit("no run_id")

# Take the cadence from the server rather than choosing one.  It knows how
# long a point costs on this plan; a client that polled faster would only add
# HTTP work to the loop that is doing the measuring.
poll = max(POLL_S, float(d.get("poll_ms", 0)) / 1000.0)

t0 = time.time()
last = None
while True:
    time.sleep(poll)
    s = get("/api/status")["sweep"]
    cur = (s["done"], s["total"], s["phase"])
    if cur != last:
        print("  %5.0fs  run %s  %s/%s  phase %s  %s"
              % (time.time() - t0, s["run_id"], s["done"], s["total"],
                 s["phase"], s["verdict"] or ""))
        last = cur
    if not s["running"]:
        break
    if time.time() - t0 > TIMEOUT_S:
        sys.exit("timed out waiting; the run is still on the board as %d" % rid)

meta = get("/api/run/meta?id=%d" % rid)
print()
print("meta: %s" % json.dumps(meta)[:700])

# `fmt=csv` IS NOT OPTIONAL. /api/run defaults to JSON, so without it this
# wrote a single line of JSON into a file named .csv - valid, parseable by
# nothing that was going to open it, and silent. Found by writing the MATLAB
# mirror, which asked for CSV explicitly and so disagreed with this one.
csv = get("/api/run?id=%d&fmt=csv" % rid, timeout=60, raw=True)
with open(out, "wb") as fh:
    fh.write(csv)
rows = csv.decode("ascii", "replace").strip().splitlines()
print()
print("wrote %s, %d line(s)" % (out, len(rows)))
for ln in rows[:3]:
    print("  %s" % ln[:150])
if len(rows) > 5:
    print("  ...")
    for ln in rows[-2:]:
        print("  %s" % ln[:150])
