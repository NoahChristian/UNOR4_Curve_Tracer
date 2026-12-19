#!/usr/bin/env python3
"""Check that the three lists of plan arguments agree.

A plan reaches the host as HTTP arguments, and three places in this
repository each hold their own copy of the names:

  1. kCtPlanArgs[] in esp32/esp32_host/ctweb.h - the names the host accepts.
     Anything else is refused with 400.
  2. ctPlanFromArgs() in the same file - the names the host actually reads
     into the plan.
  3. planParams() in esp32/esp32_host/web/app.js - the names the page sends.

They are maintained by hand, and each way they can drift fails differently:

  - read (2) but not accepted (1): the field is refused, so it is unreachable.
  - accepted (1) but not read (2): the field is taken and does nothing, so a
    limit the caller set runs at the stored value. This is the failure the
    accept list exists to stop.
  - sent (3) but not accepted (1): every plan from the page is refused.
  - accepted and read but never sent (3): the page cannot set the field.

So the rule is: the plan names in (1), (2) and (3) are the same set. The
entries of (1) after its `// Not plan fields` comment are the route arguments
that are not plan fields (`token`, `clear`); the page may send those, and the
host does not read them into the plan.

Exit 0 when they agree, 1 when they differ, 2 when a list could not be found.
A list that could not be found is a failure, never a pass: a checker that
reports clean because it read nothing is a false clean.

    python tools/planargcheck.py             check the working tree
    python tools/planargcheck.py --staged    check the copies a commit would
                                             record; what the hook runs
    python tools/planargcheck.py --selftest  plant a difference in each list
                                             and confirm each is refused

The hook is per-clone and not tracked. In a fresh clone, add these lines to
.git/hooks/pre-commit with an editor, above any `exit 0`:

    if [ ! -f "tools/planargcheck.py" ]; then
      echo "pre-commit: checker missing, refusing the commit:" >&2
      echo "  tools/planargcheck.py" >&2
      exit 1
    fi
    python tools/planargcheck.py --staged || exit 1
"""

import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CTWEB = os.path.join(ROOT, "esp32", "esp32_host", "ctweb.h")
APPJS = os.path.join(ROOT, "esp32", "esp32_host", "web", "app.js")

EXTRAS_MARK = "// Not plan fields"


class NotFound(Exception):
    pass


def accepted(ctweb):
    """(plan names, extra names) from kCtPlanArgs[]."""
    m = re.search(r"kCtPlanArgs\[\]\s*=\s*\{(.*?)\n\};", ctweb, re.S)
    if not m:
        raise NotFound("kCtPlanArgs[] in ctweb.h")
    body = m.group(1)
    if EXTRAS_MARK not in body:
        raise NotFound("the '%s' comment inside kCtPlanArgs[]" % EXTRAS_MARK)
    plan_part, extra_part = body.split(EXTRAS_MARK, 1)
    plan = re.findall(r'"([A-Za-z0-9_]+)"', plan_part)
    extra = re.findall(r'"([A-Za-z0-9_]+)"', extra_part)
    if not plan:
        raise NotFound("plan names in kCtPlanArgs[]")
    return plan, extra


def read_by_host(ctweb):
    """Names ctPlanFromArgs() reads: ctArg*("x", ...), hasArg("x"), arg("x")."""
    m = re.search(r"^static bool ctPlanFromArgs\(.*?^\}", ctweb, re.S | re.M)
    if not m:
        raise NotFound("ctPlanFromArgs() in ctweb.h")
    names = re.findall(r'\b(?:ctArg[A-Za-z]*|hasArg|arg)\("([A-Za-z0-9_]+)"',
                       m.group(0))
    if not names:
        raise NotFound("argument reads in ctPlanFromArgs()")
    return names


def sent_by_page(appjs):
    """Object keys inside planParams(), every class's branch together."""
    m = re.search(r"^function planParams\(\)\s*\{.*?^\}", appjs, re.S | re.M)
    if not m:
        raise NotFound("planParams() in web/app.js")
    names = re.findall(r"^\s*([A-Za-z_][A-Za-z0-9_]*)\s*:", m.group(0), re.M)
    if not names:
        raise NotFound("object keys in planParams()")
    return names


def compare(ctweb, appjs):
    """A list of problems, empty when the three lists agree."""
    plan, extra = accepted(ctweb)
    host = set(read_by_host(ctweb))
    page = set(sent_by_page(appjs))
    acc = set(plan)
    page_plan = page - set(extra)

    out = []
    dup = sorted({n for n in plan if plan.count(n) > 1})
    if dup:
        out.append("listed twice in kCtPlanArgs[]: " + ", ".join(dup))
    for n in sorted(host - acc):
        out.append("%s: read by ctPlanFromArgs() but not in kCtPlanArgs[], "
                   "so the host refuses it" % n)
    for n in sorted(acc - host):
        out.append("%s: in kCtPlanArgs[] but not read by ctPlanFromArgs(), "
                   "so it is accepted and does nothing" % n)
    for n in sorted(page_plan - acc):
        out.append("%s: sent by planParams() but not in kCtPlanArgs[], "
                   "so the host refuses every plan from the page" % n)
    for n in sorted(acc - page_plan):
        out.append("%s: accepted and read by the host but never sent by "
                   "planParams(), so the page cannot set it" % n)
    return out, len(acc)


def load(staged=False):
    """Both files, from the working tree or, with staged, from git's index -
    the copy a commit would record, which is what a commit gate must check."""
    if staged:
        import subprocess
        out = []
        for path in (CTWEB, APPJS):
            rel = os.path.relpath(path, ROOT).replace(os.sep, "/")
            r = subprocess.run(["git", "show", ":" + rel], cwd=ROOT,
                               capture_output=True)
            if r.returncode != 0:
                raise NotFound("%s in the index" % rel)
            out.append(r.stdout.decode("utf-8"))
        return out[0], out[1]
    with open(CTWEB, encoding="utf-8") as f:
        ctweb = f.read()
    with open(APPJS, encoding="utf-8") as f:
        appjs = f.read()
    return ctweb, appjs


def selftest():
    ctweb, appjs = load()
    base, _ = compare(ctweb, appjs)
    if base:
        print("selftest: the real tree must agree first; it does not")
        return 1

    # Each plant breaks exactly one list, in each direction it can break.
    # Every plant MUST produce a problem; one that passes means the checker
    # cannot see that kind of drift.
    plants = [
        ("accept list gains a name nobody reads",
         ctweb.replace('"base_s",', '"base_s", "wibble",', 1), appjs),
        ("accept list loses a name the host reads",
         ctweb.replace('"base_s", ', '', 1), appjs),
        ("host reads a name nobody accepts",
         ctweb.replace('ctArgI("mclass"', 'ctArgI("wibble"', 1), appjs),
        ("host stops reading an accepted name",
         ctweb.replace('ctArgF("noise_v"', 'ctArgF(NOISE_ARG', 1), appjs),
        ("page sends a name nobody accepts",
         ctweb, appjs.replace("mclass: mc,", "mclass: mc,\n    wibble: '1',", 1)),
        ("page stops sending a plan name",
         ctweb, appjs.replace("      relax_s: $('f-th-relax').value.trim(),\n", "", 1)),
    ]
    failed = 0
    for label, c, a in plants:
        if c == ctweb and a == appjs:
            print("UNPLANTED  %s (the replacement matched nothing)" % label)
            failed += 1
            continue
        probs, _ = compare(c, a)
        if probs:
            print("refused    %s: %s" % (label, probs[0]))
        else:
            print("MISSED     %s" % label)
            failed += 1
    print("selftest: %d of %d plants refused" % (len(plants) - failed, len(plants)))
    return 1 if failed else 0


def main():
    if "--selftest" in sys.argv[1:]:
        return selftest()
    try:
        ctweb, appjs = load(staged="--staged" in sys.argv[1:])
        probs, n = compare(ctweb, appjs)
    except (OSError, NotFound) as e:
        print("planargcheck: could not read %s - nothing was checked" % e)
        return 2
    if probs:
        print("planargcheck: the plan argument lists disagree:")
        for p in probs:
            print("  " + p)
        return 1
    print("planargcheck: %d plan arguments, the same in all three lists" % n)
    return 0


if __name__ == "__main__":
    sys.exit(main())
