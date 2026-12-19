#!/usr/bin/env python3
"""Check the vendored generator against the sizes and hashes recorded for it.

tools/mkhtml.py and tools/webtpl.py are copies of a library's generator
(see tools/vendored.md). They are refreshed by copying, never edited here: a
local edit makes this repository's generator a different program from the
library's, and nothing else would notice. This compares each file with the
byte count and SHA-256 prefix in the table in tools/vendored.md.

What it cannot see: the library moving on upstream. The library is not part
of this repository, so that stays a step taken when refreshing.

Exit 0 when every file matches, 1 when one differs, 2 when the table or a
file could not be read. Nothing checked is never a pass.

    python tools/vendorcheck.py             check the working tree
    python tools/vendorcheck.py --staged    check the copies a commit would
                                            record; what the hook runs
    python tools/vendorcheck.py --selftest  plant a one-byte edit in each file
                                            and confirm each is refused

The hook is per-clone and not tracked. In a fresh clone, add these lines to
.git/hooks/pre-commit with an editor, above any `exit 0`:

    if [ ! -f "tools/vendorcheck.py" ]; then
      echo "pre-commit: checker missing, refusing the commit:" >&2
      echo "  tools/vendorcheck.py" >&2
      exit 1
    fi
    python tools/vendorcheck.py --staged || exit 1
"""

import hashlib
import os
import re
import subprocess
import sys

TOOLS = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(TOOLS)
TABLE = os.path.join(TOOLS, "vendored.md")

# | `mkhtml.py` | 76299 | `e40ea84a668302de` | 2026-11-16 10:02 |
ROW = re.compile(r"^\|\s*`([A-Za-z0-9_.]+)`\s*\|\s*(\d+)\s*\|\s*`([0-9a-f]{8,64})`\s*\|",
                 re.M)


class NotFound(Exception):
    pass


def read(rel, staged):
    """Bytes of a repository file, from the index or the working tree."""
    if staged:
        r = subprocess.run(["git", "show", ":" + rel], cwd=ROOT,
                           capture_output=True)
        if r.returncode != 0:
            raise NotFound("%s in the index" % rel)
        return r.stdout
    try:
        with open(os.path.join(ROOT, rel), "rb") as f:
            return f.read()
    except OSError:
        raise NotFound(rel)


def recorded(staged):
    rows = ROW.findall(read("tools/vendored.md", staged).decode("utf-8"))
    if not rows:
        raise NotFound("the size and hash table in tools/vendored.md")
    return [(name, int(size), digest) for name, size, digest in rows]


def check(name, size, digest, data):
    """A problem string, or None when the bytes match the record."""
    got = hashlib.sha256(data).hexdigest()
    if len(data) != size or not got.startswith(digest):
        return ("%s: %d bytes, SHA-256 %s; recorded %d bytes, %s. Copy it "
                "again from the library, or update the table in vendored.md "
                "if this is a deliberate refresh"
                % (name, len(data), got[:len(digest)], size, digest))
    return None


def selftest():
    rows = recorded(False)
    failed = 0
    for name, size, digest in rows:
        data = read("tools/" + name, False)
        if check(name, size, digest, data):
            print("selftest: %s must match first; it does not" % name)
            return 1
        # One byte changed, same length: the edit a size check alone misses.
        mid = len(data) // 2
        planted = data[:mid] + bytes([data[mid] ^ 0x01]) + data[mid + 1:]
        # One byte added: the edit a hash of a fixed prefix could miss.
        grown = data + b"\n"
        for label, d in (("one byte flipped", planted),
                         ("one byte appended", grown)):
            if check(name, size, digest, d):
                print("refused    %s, %s" % (name, label))
            else:
                print("MISSED     %s, %s" % (name, label))
                failed += 1
    n = 2 * len(rows)
    print("selftest: %d of %d plants refused" % (n - failed, n))
    return 1 if failed else 0


def main():
    if "--selftest" in sys.argv[1:]:
        return selftest()
    staged = "--staged" in sys.argv[1:]
    try:
        rows = recorded(staged)
        probs = [check(n, s, d, read("tools/" + n, staged)) for n, s, d in rows]
    except NotFound as e:
        print("vendorcheck: could not read %s - nothing was checked" % e)
        return 2
    probs = [p for p in probs if p]
    if probs:
        print("vendorcheck: a vendored file differs from its record:")
        for p in probs:
            print("  " + p)
        return 1
    print("vendorcheck: %d vendored files match their recorded size and hash"
          % len(rows))
    return 0


if __name__ == "__main__":
    sys.exit(main())
