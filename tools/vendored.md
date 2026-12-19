# note - vendored tools, and the drift they can hide

`tools/mkhtml.py` and `tools/webtpl.py` are **copies of the HtmlTpl library's
own generator**, not work written here. They were vendored on 2026-11-24 so a
clone of this repository builds its web assets without resolving a second
checkout, and so a change to the page template specification can be taken up
here deliberately rather than arriving with whatever the library happens to be
at that moment.

| File | Bytes | SHA-256 (first 16) | Upstream mtime |
|---|---|---|---|
| `mkhtml.py` | 76299 | `e40ea84a668302de` | 2026-11-16 10:02 |
| `webtpl.py` | 37839 | `9124b684582748b4` | 2026-11-08 09:23 |

Both were verified **byte-identical** to the library's copies at the moment
they were taken. `webtpl.py` imports only the standard library, so the pair is
self-contained; `mkhtml.py` imports `webtpl` and finds it beside itself.

## Refreshing them

```
cp <libraries>/<htmltpl>/tools/mkhtml.py  tools/mkhtml.py
cp <libraries>/<htmltpl>/tools/webtpl.py  tools/webtpl.py
python tools/mkhtml.py --src web --out . --registry ct_vars.h   # from the sketch
```

Then regenerate and **compile**, because a generator change can alter every
asset header, and update the table above. `tools/vendorcheck.py` reads that
table and refuses a commit where either file differs from it, so the table
and the copies are updated in the same commit. Copy them; never edit them here.
A local edit makes this repository's generator a different program from the
library's, silently, which is the whole hazard below.

## Why a second copy is a real risk and is accepted anyway

This bench has already paid for two copies of one transform. `spellcheck.py`
exists twice and the global copy once reported clean while six British
spellings sat in a tree, because the two `PAIRS` lists had drifted. The rule
that came out of it: **a fix applied to one copy of a transform is not applied
to the other.** The LTC2485 temperature sensor was lost for three days to
exactly that shape - a reader bug found and fixed in `shared/smuio.h` and
never back-fixed in the probe.

Worse, this specific file has a documented incident. `Details.md` records that
the generated headers' banner reads `Regenerate: python tools/mkhtml.py`, that
the path was the *library's* rather than this repository's, and that reading it
as a path into this tree once produced **a 400-line imitation of a 76 kB
program** whose output differed in one byte per compressed stream - Python's
`zlib` stamps the gzip operating-system field `0x0a` where the real tool writes
`0xff`. The ETag could not catch it, because the ETag hashes the source.

So the ordering in `flashhost.py` is deliberate: **the vendored copy is used
and the library's is the fallback.** A vendored copy that never runs is the
worst of both arrangements - it carries the maintenance cost of a second copy
and provides none of the reproducibility, while rotting out of sight.

One thing the vendoring genuinely fixes: the banner in every generated header
now names a path that exists in this tree, so the instruction it gives is one
that can be followed rather than an invitation to go write the tool.
