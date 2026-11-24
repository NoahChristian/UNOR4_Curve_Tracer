#!/usr/bin/env python3
"""Push a built image to a running host over the air, then verify it came back.

    python tools/otapush.py <host> [--bin build/host/esp32_host.ino.bin]
    python tools/otapush.py <host> --confirm-only
    python tools/otapush.py <host> <token>          token pasted explicitly

NO DEFAULT HOST, on purpose.  It identifies one board on one bench, and a
committed default is how a tool ends up carrying somebody's address into a
repository - the same reason tools/flashhost.py takes its port as an argument.

THE TOKEN IS DERIVED, NOT TYPED, which is the same arrangement
tools/runclass.py already uses: read the board's MAC from /api/wifi, read the
seed from tools/.apiseed (gitignored, never leaves this workstation), and
compute HMAC-SHA256 over the two.  The token is never printed, never written
to a file and never put in a shell history - a token on a command line is in
the history of every shell that ran it, which is the one place credentials
leak without anybody choosing to put them there.

It is still accepted as a positional argument, and that is not redundant:
deriving it needs the board to answer /api/wifi, and the image most in need
of replacing is the one that answers nothing.  Pasting the token is the way
past a host that cannot be asked.

THIS SCRIPT DOES NOT CONFIRM THE IMAGE, and that is the point of the design it
is driving.  A pushed image boots UNCONFIRMED and reverts to the previous one
unless something posts /api/ota/confirm inside the window.  Confirming
automatically at the end of a push would make the revert unreachable: the only
image that can be rolled back is one nobody has yet declared good, and a script
that always declares it good has thrown that away while appearing to use it.

So the push reports what came back - the slot, the build id, the remaining
window - and stops.  Run with --confirm-only once the new image has been seen
to do its job.
"""

import argparse
import base64
import hashlib
import hmac
import json
import mimetypes
import os
import re
import sys
import time
import urllib.error
import urllib.parse
import urllib.request

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_BIN = os.path.join("build", "host", "esp32_host.ino.bin")
DEFAULT_SEED = os.path.join("tools", ".apiseed")
TOKEN_HEADER = os.path.join("esp32", "esp32_host", "api_token.h")

MAC_RE = re.compile(r"(?:[0-9A-Fa-f]{2}:){5}[0-9A-Fa-f]{2}")

BOUNDARY = "----CurveTracerOtaPush"


def get(host, path, timeout=5):
    with urllib.request.urlopen(
            "http://%s%s" % (host, path), timeout=timeout) as r:
        return json.loads(r.read().decode("ascii", "replace"))


def post(host, path, token, timeout=20):
    url = "http://%s%s?%s" % (host, path,
                              urllib.parse.urlencode({"token": token}))
    req = urllib.request.Request(url, data=b"", method="POST")
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            return r.status, json.loads(r.read().decode("ascii", "replace"))
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read().decode("ascii", "replace"))


def derive_token(host, seed_path):
    """Derive this board's token from its MAC and the local seed.

    Same derivation as tools/mkapitoken.py and tools/runclass.py:

        token = base64url( HMAC-SHA256(seed, mac[6]) )[0:24]

    THREE PLACES NOW COMPUTE THIS, which is a duplication worth naming rather
    than hiding.  It is four lines of standard library against a documented
    one-line formula, and the alternative - a shared tools module - buys an
    import path for every script in exchange for not retyping an HMAC.  What
    makes it safe is that a wrong derivation cannot pass silently: verify()
    below checks the result against the digest in the header that is compiled
    into the image, so a copy that drifts refuses instead of pushing.
    """
    path = seed_path if os.path.isabs(seed_path) else os.path.join(REPO, seed_path)
    if not os.path.isfile(path):
        raise RuntimeError(
            "no seed at %s.  Paste the token as an argument instead, or put "
            "the seed there (it is gitignored and stays on this workstation)."
            % path)
    with open(path, "rb") as fh:
        seed = fh.read().strip()
    if not seed:
        raise RuntimeError("the seed file %s is empty" % path)

    try:
        wifi = get(host, "/api/wifi")
    except Exception as exc:
        raise RuntimeError(
            "%s did not answer /api/wifi (%s), so its MAC is unavailable and "
            "the token cannot be derived.  A board that answers nothing is "
            "exactly the one that may need this push - paste the token as an "
            "argument to get past it." % (host, type(exc).__name__))
    found = MAC_RE.findall(json.dumps(wifi))
    if not found:
        raise RuntimeError("no MAC in /api/wifi from %s" % host)

    mac = bytes(int(x, 16) for x in found[0].split(":"))
    return base64.urlsafe_b64encode(
        hmac.new(seed, mac, hashlib.sha256).digest()).decode("ascii")[:24]


def verify_token(token):
    """Check a derived token against the digest built into the image.

    Cheap and worth doing: a stale or wrong seed otherwise shows up as a 401
    AFTER a 1.2 MB upload, and the obvious reading of that is "the board
    rejected the firmware" rather than "this workstation computed the wrong
    token".  api_token.h carries SHA-256 of the token for exactly this kind of
    comparison - it is what the firmware itself checks against.

    Returns True (matched), False (mismatched) or None (nothing to check
    against).  An ABSENT header is not a failure: the header is generated and
    uncommitted, so a fresh clone legitimately has none.
    """
    path = os.path.join(REPO, TOKEN_HEADER)
    if not os.path.isfile(path):
        return None
    with open(path, "r", encoding="ascii", errors="replace") as fh:
        text = fh.read()
    m = re.search(r"API_TOKEN_SHA256\[32\]\s*=\s*\{(.*?)\}", text, re.S)
    if not m:
        return None
    want = [int(v, 16) for v in re.findall(r"0x([0-9A-Fa-f]{2})", m.group(1))]
    if len(want) != 32:
        return None
    got = hashlib.sha256(token.encode("ascii")).digest()
    return bytes(want) == got


def resolve_token(args):
    """Return the token to use, or None having already said why not."""
    if args.token:
        return args.token
    try:
        token = derive_token(args.host, args.seed)
    except RuntimeError as exc:
        print("otapush: %s" % exc, file=sys.stderr)
        return None
    ok = verify_token(token)
    if ok is False:
        print("otapush: the derived token does not match API_TOKEN_SHA256 in "
              "%s.\n"
              "         The seed, the board or the built image disagree, so "
              "the push would be\n"
              "         refused after the upload.  Nothing was sent."
              % TOKEN_HEADER, file=sys.stderr)
        return None
    print("  token derived from the board's MAC and %s%s"
          % (args.seed, "" if ok else " (unverified: no %s)" % TOKEN_HEADER))
    return token


def multipart(field, filename, blob):
    """Build the upload body by hand rather than pulling in a dependency."""
    ctype = mimetypes.guess_type(filename)[0] or "application/octet-stream"
    head = (
        "--%s\r\n"
        'Content-Disposition: form-data; name="%s"; filename="%s"\r\n'
        "Content-Type: %s\r\n\r\n" % (BOUNDARY, field,
                                      os.path.basename(filename), ctype)
    ).encode("ascii")
    tail = ("\r\n--%s--\r\n" % BOUNDARY).encode("ascii")
    return head + blob + tail


def wait_back(host, limit_s=180.0):
    """Wait for the board to answer again, polling fast with a SHORT timeout.

    A long per-request timeout silently rides through the outage via TCP SYN
    retransmission and reports a success that spans the reboot, which is how a
    reboot on this bench was first mistaken for a software fault.  Short
    timeout, fast cadence, and the gap is visible.
    """
    t0 = time.time()
    gap_start = None
    while time.time() - t0 < limit_s:
        try:
            s = get(host, "/api/status", timeout=0.8)
            if gap_start is not None:
                print("  back after %.1f s of silence" % (time.time() - gap_start))
            return s
        except Exception:
            if gap_start is None:
                gap_start = time.time()
            time.sleep(0.2)
    return None


def report(s):
    ota = s["ota"]
    print("  running slot    : %s" % ota["running"])
    print("  pending confirm : %s  (%.0f s left)"
          % (ota["pending_confirm"], ota["confirm_remaining_ms"] / 1000.0))
    print("  link up         : %s  slots=%d" % (s["link"]["up"], s["link"]["slots"]))
    print("  image for board : %s" % s["image_matches_board"])
    h = s.get("health")
    if h:
        print("  reset reason    : %s" % h.get("reset"))
        print("  heap free/min   : %s / %s B"
              % (h.get("heap_free"), h.get("heap_min")))
        print("  longest loop    : %s us" % h.get("loop_max_us"))
        # Only shout when the reset was NOT an orderly one.  An OTA ends in
        # ESP.restart(), so "software" is the expected reason on every push,
        # and printing PREVIOUS IMAGE DIED after each one trains the reader to
        # ignore the line that matters.  A report that cries wolf gets skipped
        # exactly like a gate that does.
        prev = h.get("prev")
        orderly = h.get("reset") in ("software", "poweron")
        if prev and not orderly:
            print("  PREVIOUS IMAGE DIED in %s: sweep phase %s, point %s of "
                  "run %s, heap %s B, up %.1f s"
                  % (prev.get("stage", "?"), prev["phase"], prev["point"],
                     prev["run_id"], prev["heap_free"],
                     prev["up_ms"] / 1000.0))
        elif prev and prev.get("up_ms"):
            print("  previous image: %s, phase %s, point %s of run %s, up %.1f s"
                  % (prev.get("stage", "?"), prev["phase"], prev["point"],
                     prev["run_id"], prev["up_ms"] / 1000.0))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("host", help="address or name of the running instrument")
    ap.add_argument("token", nargs="?",
                    help="API token; omit it and the token is derived from "
                         "the board's MAC and the local seed")
    ap.add_argument("--bin", default=DEFAULT_BIN, help="image to push")
    ap.add_argument("--seed", default=DEFAULT_SEED,
                    help="file holding the seed (default %s)" % DEFAULT_SEED)
    ap.add_argument("--confirm-only", action="store_true",
                    help="confirm the running image, push nothing")
    args = ap.parse_args()

    token = resolve_token(args)
    if token is None:
        return 6

    if args.confirm_only:
        code, d = post(args.host, "/api/ota/confirm", token)
        print("confirm %d: %s" % (code, json.dumps(d)))
        if code == 200:
            report(get(args.host, "/api/status"))
        return 0 if code == 200 else 1

    path = args.bin if os.path.isabs(args.bin) else os.path.join(REPO, args.bin)
    if not os.path.isfile(path):
        print("otapush: no image at %s\n"
              "Build one first with tools/flashhost.py or arduino-cli compile."
              % path, file=sys.stderr)
        return 2
    blob = open(path, "rb").read()

    # THE PRECHECK MUST NOT BLOCK THE PUSH WHEN IT FAILS.
    #
    # The one time firmware most needs replacing is when the running image is
    # misbehaving - and a broken image is exactly the kind that cannot answer
    # /api/status.  This tool once refused to push for that reason, on a board
    # whose only fault was that one endpoint, which is the tool taking the
    # patient's word for whether it needs treatment.
    #
    # So an unreadable status is a WARNING and the push proceeds; only a status
    # that answers AND reports a running sweep is a refusal, because then the
    # board itself will refuse and it is right to.
    before = None
    try:
        before = get(args.host, "/api/status")
    except Exception as exc:
        print("  warning: /api/status did not answer (%s); pushing anyway, "
              "since a board that cannot answer is one that may need this"
              % type(exc).__name__)

    if before and before["sweep"]["running"]:
        print("otapush: a sweep is running (run %d). The board will refuse, "
              "and it is right to. Abort it first."
              % before["sweep"]["run_id"], file=sys.stderr)
        return 3
    print("pushing %s (%d bytes) to %s" % (args.bin, len(blob), args.host))
    if before:
        print("  currently on slot %s" % before["ota"]["running"])

    body = multipart("firmware", path, blob)
    url = "http://%s/api/ota?%s" % (args.host,
                                    urllib.parse.urlencode({"token": token}))
    req = urllib.request.Request(url, data=body, method="POST")
    req.add_header("Content-Type",
                   "multipart/form-data; boundary=%s" % BOUNDARY)
    try:
        with urllib.request.urlopen(req, timeout=180) as r:
            print("  %d: %s" % (r.status, r.read().decode("ascii", "replace")))
    except urllib.error.HTTPError as e:
        print("  REFUSED %d: %s"
              % (e.code, e.read().decode("ascii", "replace")), file=sys.stderr)
        return 4

    print("waiting for it to come back...")
    s = wait_back(args.host)
    if s is None:
        print("otapush: it did not come back. The revert window is running; "
              "it should restore the previous image by itself.", file=sys.stderr)
        return 5
    report(s)
    print()
    print("NOT CONFIRMED. Check it does what you wanted, then:")
    print("  python tools/otapush.py %s --confirm-only" % args.host)
    return 0


if __name__ == "__main__":
    sys.exit(main())
