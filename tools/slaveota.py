#!/usr/bin/env python3
"""Push an ra4m1_io image to the RA4M1 over the air, through the ESP32 host.

    python tools/slaveota.py <host> <token> <image.bin>
    python tools/slaveota.py <host> <token> --status

NO DEFAULT HOST AND NO DEFAULT TOKEN, on purpose, for the same reason
tools/otapush.py has none: both identify one board on one bench, and a
committed default is how a tool carries somebody's address into a repository.

WHAT THIS DRIVES.  The host resets the RA4M1 into its ROM bootloader with two
GPIO writes, erases from 0x4000 upward and writes the image in pages.  The
erase is RANGED, so Arduino's resident bootloader below 0x4000 is never in
scope, and the ROM bootloader is in silicon and cannot be erased - which is
what makes a failed update retryable over the air rather than a bench visit.
See docs/slave-ota.md.

THE REPLY IS NOT THE PROOF.  `{"ok":true}` says bytes were accepted and
written, not that the image RUNS.  This prints what the link reports
afterwards, because a slave that comes back with the link up and its boot
note on `/api/status` is the cheapest evidence that the thing executed - and
a chip that boots the OLD image looks identical in the HTTP reply.  To prove
a specific image, give it a marker you can read back.
"""

import argparse
import json
import mimetypes
import os
import sys
import time
import urllib.error
import urllib.parse
import urllib.request

BOUNDARY = "----CurveTracerSlaveOta"


def get(host, path, timeout=8):
    with urllib.request.urlopen(
            "http://%s%s" % (host, path), timeout=timeout) as r:
        return json.loads(r.read().decode("ascii", "replace"))


def multipart(filename, blob):
    """Build the upload body by hand rather than pulling in a dependency."""
    ctype = mimetypes.guess_type(filename)[0] or "application/octet-stream"
    head = ("--%s\r\n"
            "Content-Disposition: form-data; name=\"image\"; filename=\"%s\"\r\n"
            "Content-Type: %s\r\n\r\n" % (BOUNDARY, filename, ctype))
    return head.encode("ascii") + blob + ("\r\n--%s--\r\n" % BOUNDARY).encode("ascii")


def main():
    ap = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("host", help="the board, e.g. curvetracer.local")
    ap.add_argument("token", help="API token (tools/mkapitoken.py prints it)")
    ap.add_argument("bin", nargs="?", help="ra4m1_io.ino.bin")
    ap.add_argument("--status", action="store_true",
                    help="report the last result and exit")
    ap.add_argument("--settle-s", type=int, default=60,
                    help="how long to watch for the slave to come back")
    args = ap.parse_args()

    if args.status:
        print(json.dumps(get(args.host, "/api/slave-ota")))
        return 0
    if not args.bin:
        print("slaveota: give an image, or --status", file=sys.stderr)
        return 2
    if not os.path.exists(args.bin):
        print("slaveota: no image at %s\n"
              "          Build one with:\n"
              "            arduino-cli compile --fqbn \"$(cat FQBN_RA4M1)\" "
              "--library shared \\\n"
              "                --output-dir build/slave ra4m1/ra4m1_io"
              % args.bin, file=sys.stderr)
        return 2

    with open(args.bin, "rb") as fh:
        blob = fh.read()

    # Refuse early and locally rather than erasing and then discovering it.
    # The sketch region is 0x4000..0x3FFFF.
    if len(blob) > 240 * 1024:
        print("slaveota: %d bytes exceeds the 240 KB sketch region"
              % len(blob), file=sys.stderr)
        return 2

    try:
        before = get(args.host, "/api/status")
        if before["sweep"]["running"]:
            print("slaveota: a sweep is running (run %d). The board will "
                  "refuse, and it is right to." % before["sweep"]["run_id"],
                  file=sys.stderr)
            return 1
    except Exception as e:                                    # noqa: BLE001
        print("  warning: /api/status did not answer (%s); pushing anyway" % e)

    print("pushing %s (%d bytes) to %s" % (args.bin, len(blob), args.host))
    q = urllib.parse.urlencode({"token": args.token, "confirm": "yes"})
    req = urllib.request.Request(
        "http://%s/api/slave-ota?%s" % (args.host, q),
        data=multipart(os.path.basename(args.bin), blob), method="POST")
    req.add_header("Content-Type",
                   "multipart/form-data; boundary=%s" % BOUNDARY)

    t0 = time.time()
    try:
        with urllib.request.urlopen(req, timeout=600) as r:
            code, body = r.status, r.read().decode("ascii", "replace")
    except urllib.error.HTTPError as e:
        code, body = e.code, e.read().decode("ascii", "replace")
    except urllib.error.URLError as e:
        print("  FAILED to reach the host: %s" % e, file=sys.stderr)
        return 1

    print("  %d in %.1f s: %s" % (code, time.time() - t0, body))
    if code != 200:
        return 1

    # The slave resets into its application at the end of the session.
    print("waiting for the slave to come back...")
    for i in range(max(1, args.settle_s // 5)):
        time.sleep(5)
        try:
            s = get(args.host, "/api/status")
        except Exception:                                     # noqa: BLE001
            continue
        print("  +%3ds  link up=%s slots=%s  note=%r"
              % ((i + 1) * 5, s["link"]["up"], s["link"]["slots"],
                 s["link"]["note"]))
        if s["link"]["up"] and s["link"]["note"]:
            break
    else:
        print("  the slave did not report a boot note. It may still be fine -"
              " check /api/smu - but a reflash is safe to retry.")

    print()
    print("NO SETPOINT WAS RESTORED, deliberately: the slave's DAC registers")
    print("do not survive its reset and a restored bias is one nobody asked")
    print("for. Start any sweep again by hand.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
