#!/usr/bin/env python3
"""Flash the ESP32-S3 host: read the MAC, make the token, build, upload.

    python tools/flashhost.py                 # find the port, do everything
    python tools/flashhost.py --port COMn     # name it explicitly
    python tools/flashhost.py --dry-run       # print the steps, change nothing

THE BOARD MUST ALREADY BE IN DOWNLOAD MODE, with the ESP32 download jumper
fitted.  This script refuses to proceed otherwise, and the check is not a
formality: download mode enumerates as Espressif 303A:1001, while the board's
NORMAL identity is Arduino 2341:1002.  Seeing 2341:1002 means the jumper is not
contacting, and an ESP32 image pushed at that moment is aimed at the wrong
target.  So the identity is verified, by vendor and product id, before anything
is written.

WHY THIS IS A SCRIPT AND NOT A LIST OF COMMANDS IN A README.  The steps have a
required order that is invisible from the outside:

  1. read the MAC.  A board with no firmware has no status endpoint to ask, and
     download mode is the one place the MAC can be read directly.
  2. generate api_token.h FOR THAT MAC.
  3. ONLY THEN compile.  The token digest and the MAC fingerprint are compiled
     INTO the image, so an image built before step 2 carries the all-zero
     example digest - every gated route refuses, and because /api/ota/confirm
     is itself gated, an OTA of the fixed image cannot be confirmed either and
     the revert puts the broken one back.  Getting this order wrong costs a
     jumper visit, which is the one step that needs hands on the board.
  4. regenerate the web assets and check them, because arduino-cli has no
     pre-build hook and a stale page is flashed silently otherwise.
  5. upload.

Doing it by hand means remembering that every time.  Doing it here means the
order is a property of the file.
"""

import argparse
import os
import re
import shutil
import subprocess
import sys

from serial.tools import list_ports

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SKETCH = os.path.join("esp32", "esp32_host")
TOKEN_H = os.path.join(REPO, "esp32", "esp32_host", "api_token.h")
BUILD_DIR = os.path.join("build", "host")

ESPRESSIF_VID = 0x303A
DOWNLOAD_PID = 0x1001
ARDUINO_VID = 0x2341

MAC_RE = re.compile(r"((?:[0-9a-fA-F]{2}:){5}[0-9a-fA-F]{2})")


def run(cmd, **kw):
    print("  $ " + " ".join(str(c) for c in cmd))
    return subprocess.run(cmd, cwd=REPO, **kw)


def arduino_data_dirs():
    """Where the ESP32 core's tools may be, most authoritative first.

    arduino-cli's own answer, then each platform's default, so this works on
    Windows, macOS and Linux without a flag.
    """
    dirs = []
    try:
        d = subprocess.run(["arduino-cli", "config", "get", "directories.data"],
                           capture_output=True, text=True).stdout.strip()
        if d:
            dirs.append(d)
    except OSError:
        pass
    home = os.path.expanduser("~")
    if os.environ.get("LOCALAPPDATA"):
        dirs.append(os.path.join(os.environ["LOCALAPPDATA"], "Arduino15"))
    dirs.append(os.path.join(home, "Library", "Arduino15"))    # macOS
    dirs.append(os.path.join(home, ".arduino15"))              # Linux
    return dirs


def find_esptool():
    """A command list that runs esptool, or None.

    The core ships it as esptool.exe on Windows, and as an esptool binary or
    esptool.py elsewhere depending on the core version; an esptool on PATH is
    the last resort.
    """
    def version_key(v):
        return [int(x) if x.isdigit() else -1 for x in re.split(r"[.\-]", v)]

    for data in arduino_data_dirs():
        base = os.path.join(data, "packages", "esp32", "tools", "esptool_py")
        if not os.path.isdir(base):
            continue
        for ver in sorted(os.listdir(base), key=version_key, reverse=True):
            for name in ("esptool.exe", "esptool"):
                exe = os.path.join(base, ver, name)
                if os.path.isfile(exe) and os.access(exe, os.X_OK):
                    return [exe]
            py = os.path.join(base, ver, "esptool.py")
            if os.path.isfile(py):
                return [sys.executable, py]
    for name in ("esptool", "esptool.py"):
        exe = shutil.which(name)
        if exe:
            return [exe]
    return None


def seed_present():
    return bool(os.environ.get("CT_API_SEED")) or \
        os.path.isfile(os.path.join(REPO, "tools", ".apiseed"))


def find_download_port():
    """The Espressif download-mode port, or None - never a guess.

    Returns None rather than falling back to 'the only serial port' or to the
    Arduino-identity port.  A wrong port here writes an ESP32 image at
    whatever is listening, and the recovery is another jumper visit.
    """
    for p in list_ports.comports():
        if p.vid == ESPRESSIF_VID and p.pid == DOWNLOAD_PID:
            return p.device
    return None


def describe_ports():
    rows = []
    for p in list_ports.comports():
        if p.vid in (ESPRESSIF_VID, ARDUINO_VID):
            rows.append("    %s  %04X:%04X" % (p.device, p.vid, p.pid))
    return "\n".join(rows) if rows else "    (no Arduino or Espressif port)"


def main():
    ap = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", help="download-mode port; found automatically "
                                   "when omitted")
    ap.add_argument("--mac", help="skip read_mac and use this MAC")
    ap.add_argument("--build-id", default="dev",
                    help="string compiled in as CT_BUILD_ID")
    ap.add_argument("--dry-run", action="store_true")
    ap.add_argument("--keep-token", action="store_true",
                    help="do not regenerate api_token.h if it already exists")
    args = ap.parse_args()

    fqbn_path = os.path.join(REPO, "FQBN_ESP32")
    with open(fqbn_path, encoding="ascii") as fh:
        fqbn = fh.read().strip()

    # THE SEED FIRST, before anything needs the board: without it step 2
    # fails, after the jumper has already been fitted for nothing.
    if not seed_present() and not (args.keep_token and os.path.exists(TOKEN_H)):
        print("flashhost: no API token seed (tools/.apiseed or CT_API_SEED).\n"
              "           Make one, once per workstation, with:\n"
              "           python tools/mkapitoken.py --new-seed",
              file=sys.stderr)
        return 2

    # A DRY RUN NEEDS NO BOARD.  It prints the steps against whatever port is
    # found, or a placeholder; the identity check below is what a real run
    # relies on, and a dry run writes nothing for it to protect.
    port = args.port or find_download_port()
    ident = {p.device: (p.vid, p.pid) for p in list_ports.comports()}
    if args.dry_run and (not port or
                         ident.get(port) != (ESPRESSIF_VID, DOWNLOAD_PID)):
        print("(dry run) no board in download mode; a real run would refuse "
              "here.\n           Ports now:\n%s" % describe_ports())
        port = port or "<download-mode port>"
    elif not port:
        print("flashhost: no Espressif %04X:%04X port.\n"
              "           Fit the ESP32 download jumper and reset the board.\n"
              "           Ports now:\n%s"
              % (ESPRESSIF_VID, DOWNLOAD_PID, describe_ports()),
              file=sys.stderr)
        return 2
    # Verify by identity even when --port was given by hand, because a typed
    # port is exactly as capable of being the wrong one.
    elif ident.get(port) != (ESPRESSIF_VID, DOWNLOAD_PID):
        print("flashhost: %s is %s, not Espressif %04X:%04X - refusing.\n"
              "           The normal identity means the jumper is not "
              "contacting." %
              (port,
               "%04X:%04X" % ident[port] if port in ident else "absent",
               ESPRESSIF_VID, DOWNLOAD_PID), file=sys.stderr)
        return 2
    else:
        print("download mode confirmed on %s" % port)

    # ---- 1. the MAC -------------------------------------------------------
    mac = args.mac
    if not mac:
        esptool = find_esptool()
        if args.dry_run:
            print("  (dry run) would read the MAC with %s read_mac"
                  % (" ".join(esptool) if esptool else
                     "esptool, WHICH WAS NOT FOUND (pass --mac)"))
            mac = "AA:BB:CC:11:22:33"
        elif not esptool:
            print("flashhost: esptool not found in the ESP32 core or on PATH; "
                  "install the esp32:esp32 core, or pass --mac", file=sys.stderr)
            return 2
        else:
            p = run(esptool + ["--port", port, "read_mac"],
                    capture_output=True, text=True)
            m = MAC_RE.search(p.stdout or "")
            if not m:
                print("flashhost: could not read the MAC:\n%s\n%s"
                      % (p.stdout, p.stderr), file=sys.stderr)
                return 1
            mac = m.group(1)
        # Printed, because the operator needs it to generate the token again
        # later and it is not a secret - it is broadcast in every frame.  It
        # must not reach a committed file, which is why api_token.h is
        # gitignored and holds only a salted digest of it.
        print("  MAC %s" % mac.upper())

    # ---- 2. the token, BEFORE the compile ---------------------------------
    if args.keep_token and os.path.exists(TOKEN_H):
        print("keeping the existing api_token.h")
    else:
        cmd = [sys.executable, os.path.join("tools", "mkapitoken.py"),
               "--mac", mac, "--out", os.path.join("esp32", "esp32_host",
                                                   "api_token.h")]
        if args.dry_run:
            print("  (dry run) " + " ".join(cmd))
        else:
            if run(cmd).returncode != 0:
                return 1

    # ---- 3. the web assets ------------------------------------------------
    #
    # THE REPOSITORY'S OWN COPY IS AUTHORITATIVE, and the library's is only a
    # fallback.  Vendored on 2026-11-24 so that a clone of this repository
    # builds without resolving a second checkout - see tools/vendored.md for
    # the upstream hashes and how to refresh them.
    #
    # The order matters and is the point: if the library were preferred, the
    # vendored copy would never run and would rot unnoticed, which is the
    # worse half of keeping two copies of anything.
    mkhtml = os.path.join(REPO, "tools", "mkhtml.py")
    if not os.path.isfile(mkhtml):
        mkhtml = os.path.join(
            subprocess.run(["arduino-cli", "config", "get", "directories.user"],
                           capture_output=True, text=True).stdout.strip(),
            "libraries", "Arduino_HTTP_HTML", "tools", "mkhtml.py")
    # --budget 49152: app.js, gzipped, reached the 32768 default with every
    # page's script in it.  Nothing here depends on that number; flash is
    # about a third used.  The generated headers record the flag, so
    # mkhtml.py --check reproduces it without being told.
    cmd = [sys.executable, mkhtml, "--src", "web", "--out", ".",
           "--registry", "ct_vars.h", "--budget", "49152"]
    if args.dry_run:
        print("  (dry run) " + " ".join(cmd) + "   (in %s)" % SKETCH)
    else:
        if subprocess.run(cmd, cwd=os.path.join(REPO, SKETCH)).returncode != 0:
            return 1

    # ---- 4. compile -------------------------------------------------------
    cmd = ["arduino-cli", "compile", "--fqbn", fqbn, "--library", "shared",
           "--build-property",
           # -Wformat=2 is not decoration.  A sed once added an argument to an
           # snprintf without adding its conversion, so %%s consumed an
           # unsigned long and dereferenced it as a pointer; it compiled in
           # silence and killed one HTTP endpoint on the board.  Verified to
           # catch that exact case before being added here.
           'compiler.cpp.extra_flags=-DCT_BUILD_ID="%s" -Wformat=2 '
           '-Wno-format-nonliteral' % args.build_id,
           "--output-dir", BUILD_DIR, SKETCH]
    if args.dry_run:
        print("  (dry run) " + " ".join(cmd))
    else:
        if run(cmd).returncode != 0:
            return 1

    # ---- 5. upload --------------------------------------------------------
    cmd = ["arduino-cli", "upload", "--fqbn", fqbn, "-p", port,
           "--input-dir", BUILD_DIR, SKETCH]
    if args.dry_run:
        print("  (dry run) " + " ".join(cmd))
        return 0
    if run(cmd).returncode != 0:
        return 1

    print()
    print("Flashed.  NOW REMOVE THE DOWNLOAD JUMPER and reset the board -")
    print("with it fitted the board comes back up in download mode and runs")
    print("nothing.  Then the host should answer on the network and the link")
    print("to the RA4M1 should come up within a couple of seconds.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
