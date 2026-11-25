#!/usr/bin/env python3
"""Turns .html templates into generated C headers, and validates them.

SPDX-License-Identifier: MIT
Written by Noah Christian (C) 2026

    python tools/mkhtml.py --src web --out . --registry demo_vars.h
    python tools/mkhtml.py --check          # CI / pre-compile tripwire

What it does, and why each part is here:

  * STRIPS PREVIEW BODIES. The sample values that make a template render
    correctly when opened straight in a browser have no business occupying
    device flash. <!--#vp tempC-->21.4<!--#/--> ships as <!--#v tempC-->.
    This is the reason the build step exists at all.

  * VALIDATES against the registry. A misspelled variable name is otherwise a
    silent empty substitution - a page that looks plausible and is wrong. With
    --registry it is a build error naming the line and suggesting the
    intended name.

  * HASHES the content. Each page gets a build id derived from its normalized
    bytes plus the sorted registry names. A page with no tags at all also gets
    an ETag and a descriptor to serve it from, because a static page can still
    use the 304 fast path AND can be gzipped here; a page with tags gets
    neither, since its body does not exist until the request arrives.

  * GIVES EVERY ASSET A CONTENT-HASHED URL and rewrites the templates to
    point at it. style.css becomes /a/style.f81408.css, and href="style.css"
    in the source becomes that URL in the generated header. The source stays
    relative so the .html still previews from disk; the device gets a URL that
    changes whenever the bytes do, which is what makes a stale cached asset
    structurally impossible rather than merely revalidated.

    A consequence worth knowing before it surprises you: editing style.css
    now makes page_index.h stale too, because the href inside it changed.
    --check says so. That coupling IS the guarantee - it is what stops a page
    from ever referencing an asset URL that no longer exists.

  * LIFTS INLINE <script> AND <style> OUT, with --extract-inline, into their
    own content-hashed assets, rewriting the element to reference them. An
    inline block is otherwise invisible to everything below: not hashed, not
    compressed, re-sent with the page on every request. It refuses to lift a
    block containing a template tag, because an asset is cached immutable for
    a year and the value would be frozen at generation time.

  * GZIPS an asset, or a page with no tags in it, when that is worth doing -
    over 1 KB and at least 15%
    smaller, the thresholds svelteesp32 settled on. Only the compressed copy
    is stored, since keeping both would cost more flash than compressing
    saves.

  * RENDERS MARKDOWN at build time. A .md in --src becomes an ordinary
    template page: correct nested lists, reference links and tables, and zero
    device cost. Markdown baked into firmware never changes between builds,
    so rendering it on the device would be paying flash for a constant.
    Needs markdown-it-py, and says so rather than falling back to a
    hand-rolled parser that is wrong about nested lists.

  * ASSERTS a size budget, in the shape already used by hand elsewhere in this
    sketchbook: static_assert(sizeof(PAGE_INDEX) - 1 <= budget).

OUTPUT IS DETERMINISTIC. No timestamps, no paths that vary by machine, LF line
endings always. Identical input produces byte-identical output, so a
regenerate that changed nothing leaves `git diff` empty - and the hash in the
header is computed over LF-normalized source, so a CRLF checkout cannot change
an ETag.

There is no per-sketch pre-build hook in arduino-cli, so this is run by hand.
Make it a habit in one line:

    python tools/mkhtml.py --check && arduino-cli compile --profile s3
"""

from __future__ import annotations

import argparse
import gzip
import hashlib
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import webtpl  # noqa: E402

BANNER_MARK = "GENERATED, DO NOT EDIT"
DEFAULT_BUDGET = 32768
DEFAULT_ASSET_PREFIX = "/a/"

# The banner line that records how a file was produced. Written by every
# generated file and read back by check_gen_flags(), so the prefix is defined
# once rather than spelled in both places - the same reason INLINE_MARK below
# exists.
REGEN_MARK = "Regenerate: "
REGEN_CMD = "python tools/mkhtml.py"


def gen_flags(extract_inline: bool, no_gzip: bool, budget: int,
              asset_prefix: str) -> str:
    """The flags that CHANGE THE BYTES, canonically ordered, as they'd be typed.

    These four are the ones a reader passes to one run and forgets on the next,
    and every one of them rewrites output rather than merely relocating it:
    --extract-inline lifts a block out and rewrites the element to a hashed
    URL, --no-gzip changes what is stored, --budget is emitted as a
    static_assert, and --asset-prefix is part of every rewritten href.

    Recorded in the banner of every generated file, for two reasons.

    It makes the Regenerate: line a command that actually reproduces the file.
    It previously read `python tools/mkhtml.py` no matter what had been passed,
    so a lifted-block header told its reader to regenerate with a command that
    would put the block straight back into the page.

    And it gives --check something to compare against WITHOUT needing
    --registry. The manifest's "gen" block is written inside `if reg:`, so a
    tag-free tree - an ordinary way to use this library, and the only way an
    asset-only project uses it - had nowhere to keep this at all.
    """
    parts = []
    if extract_inline:
        parts.append("--extract-inline")
    if no_gzip:
        parts.append("--no-gzip")
    if budget != DEFAULT_BUDGET:
        parts.append(f"--budget {budget}")
    if asset_prefix != DEFAULT_ASSET_PREFIX:
        parts.append(f"--asset-prefix {asset_prefix}")
    return " ".join(parts)


def regen_line(flags: str) -> str:
    """The banner's Regenerate: line, carrying the flags that reproduce it."""
    return REGEN_MARK + REGEN_CMD + (f" {flags}" if flags else "")


# ------------------------------------------------------------------ helpers

def normalize(text: str) -> str:
    """LF only. Every hash in this tool is computed over this form."""
    return text.replace("\r\n", "\n").replace("\r", "\n")


def slash(path: str) -> str:
    """Forward slashes throughout. os.path.join on Windows yields paths that
    mix both separators, which the tasks.json problemMatcher then cannot
    resolve back to a file."""
    return path.replace(os.sep, "/")


def macro_name(stem: str) -> str:
    return "PAGE_" + re.sub(r"[^A-Za-z0-9]+", "_", stem).upper().strip("_")


def header_name(stem: str) -> str:
    return "page_" + re.sub(r"[^A-Za-z0-9]+", "_", stem).lower().strip("_") + ".h"


# Assets are served as opaque bytes: no template tags are parsed in a .css or
# .js, because a stylesheet has no variables and scanning one for <!--# would
# only create a way to break it.
ASSET_TYPES = {
    ".css": "text/css; charset=utf-8",
    ".js": "application/javascript; charset=utf-8",
    ".svg": "image/svg+xml",
    ".json": "application/json; charset=utf-8",
}


def asset_ident(fname: str) -> str:
    return re.sub(r"[^A-Za-z0-9]+", "_", fname).strip("_")


def asset_macro(fname: str) -> str:
    return "ASSET_" + asset_ident(fname).upper()


def asset_header(fname: str) -> str:
    return "asset_" + asset_ident(fname).lower() + ".h"


# <script> and <style> with a body, ended the way a browser ends them: the
# FIRST "</script" closes the element even inside a JavaScript string literal,
# which is why the body is non-greedy. Being cleverer than the browser here
# would move code the browser itself would not have moved.
_INLINE_RE = re.compile(r"<(script|style)\b([^>]*)>(.*?)</\1\s*>", re.I | re.S)

_HAS_SRC_RE = re.compile(r"\bsrc\s*=", re.I)
_TYPE_RE = re.compile(r"""\btype\s*=\s*(?:"([^"]*)"|'([^']*)'|([^\s>]+))""",
                      re.I)

# A <script> is JavaScript when its type says so or says nothing at all. A
# type this does not recognize - application/json, text/template, importmap -
# is DATA the page reads at run time, and lifting it to a .js asset would
# serve it under the wrong content type to code that never asked for it.
_JS_TYPES = {"", "module", "text/javascript", "application/javascript",
             "application/ecmascript", "text/ecmascript"}


def extract_inline(text: str, stem: str,
                   prefix: str) -> "tuple[str, dict[str, bytes], list[str]]":
    # Lifts every inline <script> and <style> body out of one page.
    #
    # Returns (rewritten page, {asset filename: bytes}, notes). The caller
    # turns those bytes into Assets, so hashing, gzip and URL naming stay in
    # one place instead of being reimplemented here.
    #
    # WHY THE LINE COUNT IS PRESERVED. The replacement carries as many
    # newlines as the element it replaced, so every line below it keeps its
    # number. Without that, lifting a 900-line script would shift the reported
    # position of every problem in the rest of the page, and naming the right
    # line is the generator's one real promise.
    found: dict[str, bytes] = {}
    notes: list[str] = []
    count = 0

    def repl(m) -> str:
        nonlocal count
        kind = m.group(1).lower()
        attrs = m.group(2) or ""
        body = m.group(3)

        if not body.strip():
            return m.group(0)
        if kind == "script":
            if _HAS_SRC_RE.search(attrs):
                return m.group(0)                   # already external
            tm = _TYPE_RE.search(attrs)
            if tm:
                t = (tm.group(1) or tm.group(2) or tm.group(3) or "").strip()
                if t.lower() not in _JS_TYPES:
                    notes.append(f"left <script type=\"{t}\"> inline: not "
                                 f"JavaScript, so the page reads it as data")
                    return m.group(0)

        ext = ".js" if kind == "script" else ".css"
        fname = f"{stem}_inline{count}{ext}"
        count += 1
        blob = body.encode("utf-8")
        found[fname] = blob

        etag = hashlib.sha256(blob).hexdigest()[:6]
        url = f"{prefix}{os.path.splitext(fname)[0]}.{etag}{ext}"
        if kind == "script":
            new = f'<script{attrs} src="{url}"></script>'
        else:
            # A <style> becomes a <link>, carrying its attributes along so a
            # media query or an id is not dropped on the way out.
            new = f'<link rel="stylesheet"{attrs} href="{url}">'
        notes.append(f"lifted inline <{kind}> -> {url} ({len(blob)} B)")

        want = m.group(0).count("\n")
        return new + "\n" * max(0, want - new.count("\n"))

    return _INLINE_RE.sub(repl, text), found, notes


def inline_tag_problems(text: str, path: str) -> "list[str]":
    # Refuses to lift a block that contains a template tag.
    #
    # This is the worst thing this feature could do quietly. An asset is
    # served from a content-hashed URL with Cache-Control: immutable for a
    # year, so a live value lifted into one would be frozen at whatever it
    # held when the page was generated, and every browser would keep that copy
    # until the surrounding markup happened to change. An error, never a skip.
    out = []
    for m in _INLINE_RE.finditer(text):
        body = m.group(3)
        if "<!--#" not in body:
            continue
        at = m.start(3) + body.index("<!--#")
        line = text.count("\n", 0, at) + 1
        out.append(
            f"{slash(path)}:{line}:1: error: this inline "
            f"<{m.group(1).lower()}> contains a template tag, so it cannot be "
            f"lifted into an asset: an asset is cached immutable for a year, "
            f"so the value would be frozen at generation time. Move the tag "
            f"out of the block, or generate without --extract-inline.")
    return out


# The marker a lifted block's Source: line carries. Defined once and used by
# both the code that writes it and check_orphan_inline() that reads it back:
# the first version of that check matched on "_inline" being in the FILENAME,
# which reported any asset the author happened to call my_inline_banner.css as
# an orphaned lifted block, with a message that was wrong about what the file
# even was.
INLINE_MARK = "(inline block lifted as "


# Compress only when it pays. These are svelteesp32's thresholds and they are
# not arbitrary: a gzip stream carries an 18-byte frame, so a small file can
# come out LARGER, and a file that barely compresses has traded a decompressor
# in every client and a byte array in the generated header for nothing.
GZIP_MIN_BYTES = 1024
GZIP_MIN_SAVING = 0.15


def gzip_if_it_pays(raw: bytes, allow: bool, what: str) -> "tuple[bytes, bool]":
    """Returns (bytes to store, whether they are gzipped).

    One function rather than one copy per caller. An asset and a tag-free page
    are the same decision - fixed bytes, served as they are - and two copies
    of GZIP_MIN_BYTES would eventually disagree about which files compress,
    which is the kind of drift nothing reports.

    The round-trip check is cheap and it is the one failure that cannot be
    noticed later: the device serves whatever bytes are in the generated
    header, and a browser handed a damaged gzip stream reports a network
    error with nothing naming the generator.
    """
    if not allow:
        return raw, False
    gz = gzip_bytes(raw)
    pays = (len(raw) >= GZIP_MIN_BYTES and
            len(gz) <= len(raw) * (1.0 - GZIP_MIN_SAVING))
    if not pays:
        return raw, False
    if gzip.decompress(gz) != raw:
        raise RuntimeError(f"{what}: gzip round-trip did not match")
    return gz, True


def gzip_bytes(raw: bytes) -> bytes:
    """Deterministic gzip: mtime=0, so the same input always gives the same
    bytes and a regenerate that changed nothing leaves `git diff` empty.

    Default gzip.compress() stamps the current time into the header, which
    would make every run produce a different generated file - the kind of
    churn that trains you to ignore a diff.

    The deflate STREAM can still differ between zlib builds. That is not
    silent: --check compares the generated text, so a toolchain change shows
    up as one stale header to regenerate rather than as a wrong page.
    """
    return gzip.compress(raw, compresslevel=9, mtime=0)


class Asset:
    """One static file, with the hash that names it."""

    def __init__(self, fname: str, raw: bytes, prefix: str, allow_gzip: bool):
        stem, ext = os.path.splitext(fname)
        self.fname = fname
        self.raw = raw
        self.etag = hashlib.sha256(raw).hexdigest()[:6]
        self.type = ASSET_TYPES[ext.lower()]
        # The hash sits before the extension, not after: a server, a proxy and
        # a browser all key behavior off the extension, and /a/style.css.f814
        # is a file of unknown type as far as any of them is concerned.
        self.url = f"{prefix}{stem}.{self.etag}{ext.lower()}"

        self.body, self.gzip = gzip_if_it_pays(raw, allow_gzip, fname)

    @property
    def saving(self) -> int:
        return 100 - (100 * len(self.body)) // max(1, len(self.raw))


# href= and src= only, and only a value whose basename names a known asset.
# Deliberately not a general URL rewriter: matching any quoted string that
# looks like a filename would eventually rewrite something inside a tag or a
# code sample, and an HTML page is not a thing to parse with a regex beyond
# what the job needs. url(...) inside inline CSS is NOT rewritten - put it in
# a stylesheet, where it is an asset referencing an asset.
_REF_RE = re.compile(r"""(?P<attr>\b(?:href|src)\s*=\s*)(?P<q>["'])"""
                     r"""(?P<val>[^"'>]*)(?P=q)""")


def rewrite_asset_urls(body: str, assets: dict) -> tuple[str, list[str]]:
    """Points every local href/src at the content-hashed URL.

    Returns the new body and a list of "style.css -> /a/style.f81408.css"
    notes, which are printed so a rewrite is never invisible.
    """
    notes: list[str] = []

    def sub(m: re.Match) -> str:
        val = m.group("val")
        # Leave anything that is not a plain local path alone: an absolute URL,
        # a protocol-relative one, a fragment, a data: URI, a mailto:, or a
        # path already carrying a query.
        if ("://" in val or val.startswith("//") or val.startswith("#") or
                ":" in val.split("/")[0] or "?" in val):
            return m.group(0)
        # --src is one flat directory, so a reference with a path component
        # names something else: sub/style.css is not web/style.css, and
        # rewriting it to the hashed URL of this style.css would point the
        # page at the wrong file while looking entirely correct. Only a bare
        # name or one at the root can be ours.
        flat = val[1:] if val.startswith("/") else val
        if "/" in flat:
            return m.group(0)
        a = assets.get(flat)
        if a is None:
            return m.group(0)
        notes.append(f"{val} -> {a.url}")
        return f'{m.group("attr")}{m.group("q")}{a.url}{m.group("q")}'

    return _REF_RE.sub(sub, body), notes


# --------------------------------------------------------------- markdown

# Rendered HTML goes here. Chosen as a template comment so a layout file is
# still valid HTML and still previews: open _layout.html in a browser and you
# see the chrome with an empty middle, which is exactly what it is.
MD_BODY_MARK = "<!--#md-body-->"

MD_MISSING = """markdown needs a CommonMark parser, which is not installed.

    python -m pip install markdown-it-py

This is a BUILD-TIME dependency only - the device never sees it, and it is
needed only when a .md file is present in --src. There is deliberately no
built-in fallback: a hand-rolled markdown parser is wrong about nested lists,
reference links and tables long before anyone notices, and silently producing
plausible-but-wrong HTML is worse than refusing."""


def render_markdown(text: str) -> str:
    """Markdown to HTML, via a real CommonMark implementation.

    HTML PASSTHROUGH IS REQUIRED, not incidental: template tags are HTML
    comments, so a parser configured to escape raw HTML would turn
    <!--#v tempC--> into visible &lt;!--#v text and the page would display its
    own source. CommonMark treats a comment as an HTML block that ends at the
    first '-->', which is why a tag on its own line survives intact.
    """
    try:
        from markdown_it import MarkdownIt
    except ImportError:
        pass
    else:
        # "commonmark" is the strict preset and enables HTML passthrough.
        return MarkdownIt("commonmark").render(text)

    try:
        import commonmark
    except ImportError:
        raise RuntimeError(MD_MISSING)
    return commonmark.commonmark(text)


def md_tag_warnings(path: str, text: str) -> list[str]:
    """Warns about a template tag that starts a line inside a paragraph.

    THE TRAP. CommonMark reads '<!--' at the beginning of a line as an HTML
    BLOCK, and an HTML block interrupts a paragraph. So this markdown:

        The current temperature is
        <!--#v tempC--> degrees.

    renders as "<p>The current temperature is</p>" followed by the tag and
    "degrees." sitting outside any paragraph - the sentence is split in two
    and the second half loses its styling. The tag still substitutes
    correctly, which is what makes it hard to spot: the page is not broken,
    just wrong.

    The fix is to move the tag off the start of the line.

    ONLY VALUE TAGS ARE REPORTED. #if, #else, #each, #/ and #! are meant to
    be blocks: ending the paragraph before them is exactly right, and an #if
    that wraps several markdown paragraphs depends on it. A value tag is the
    only one whose whole purpose is to sit inside a sentence, so it is the
    only one for which starting a line is a mistake. An earlier version of
    this check warned on any tag and fired on the perfectly correct #else in
    the example's own markdown - a warning that cries wolf gets switched off,
    and then it is not there for the case that matters.
    """
    out = []
    lines = text.split("\n")
    in_fence = False
    for i, line in enumerate(lines):
        stripped = line.strip()
        if stripped.startswith("```") or stripped.startswith("~~~"):
            in_fence = not in_fence
            continue
        if in_fence:
            continue
        if not re.match(r"<!--#v(?:raw|p)?[\s-]", stripped):
            continue
        prev = lines[i - 1].strip() if i else ""
        if not prev or prev.startswith("```") or prev.startswith("~~~"):
            continue  # a block on purpose
        out.append(
            f"{slash(path)}:{i + 1}:1: warning: this template tag starts a "
            f"line inside a paragraph, so CommonMark ends the paragraph here "
            f"and the tag renders outside it. Move the tag onto the previous "
            f"line, or leave a blank line before it if a block is intended")
    return out


def md_layout_for(src_dir: str, override: str | None) -> str:
    """The HTML the rendered markdown is dropped into."""
    path = override or os.path.join(src_dir, "_layout.html")
    if os.path.isfile(path):
        text = normalize(open(path, "r", encoding="utf-8",
                              errors="replace").read())
        if MD_BODY_MARK not in text:
            raise RuntimeError(
                f"{slash(path)}:1:1: error: layout has no {MD_BODY_MARK} "
                f"marker, so there is nowhere to put the rendered markdown")
        return text
    if override:
        raise RuntimeError(f"mkhtml: error: no such layout: {override}")

    # No layout: a minimal valid document rather than a bare fragment, so the
    # generated page is something a browser will render on its own.
    return ("<!doctype html>\n<html lang=\"en\"><head><meta charset=\"utf-8\">"
            "<meta name=\"viewport\" content=\"width=device-width,"
            "initial-scale=1\"></head>\n<body>\n" + MD_BODY_MARK +
            "\n</body></html>\n")


def hex_rows(data: bytes, per_row: int = 16) -> list[str]:
    out = []
    for i in range(0, len(data), per_row):
        row = ", ".join(f"0x{b:02x}" for b in data[i:i + per_row])
        out.append("    " + row + ",")
    return out


def pick_delimiter(body: str) -> str:
    """A raw-string delimiter that does not occur in the body.

    If the page happens to contain )HTMLTPL" this would otherwise terminate
    the literal early and produce a compile error at best, or a mangled page
    at worst.
    """
    for cand in ["HTMLTPL"] + [f"HTMLTPL{i}" for i in range(1, 100)]:
        if f'){cand}"' not in body:
            return cand
    raise RuntimeError("could not find an unused raw-string delimiter")


def build_id(body: str, reg: webtpl.Registry | None) -> str:
    h = hashlib.sha256()
    h.update(normalize(body).encode("utf-8"))
    if reg:
        # Registry names are part of the identity: renaming a variable changes
        # what the page means even though its bytes are unchanged.
        h.update(b"\x00")
        h.update(",".join(sorted(reg.vars)).encode("utf-8"))
    return h.hexdigest()[:8]


def etag_of(body: str) -> str:
    return hashlib.sha256(normalize(body).encode("utf-8")).hexdigest()[:6]


def report(path: str, problems: list[webtpl.Problem]) -> int:
    """Prints problems in the file:line:col: severity: message form that the
    .vscode/tasks.json problemMatcher parses into clickable squiggles.

    Separators are normalized to '/' so one path never mixes both styles,
    which is what os.path.join produces on Windows and what the matcher then
    fails to resolve."""
    errors = 0
    shown = slash(path)
    for p in sorted(problems, key=lambda x: (x.line, x.col)):
        print(f"{shown}:{p.line}:{p.col}: {p.severity}: {p.msg}")
        if p.severity == "error":
            errors += 1
    return errors


# ------------------------------------------------------------------ emitting

def report_md(path: str, problems: list[webtpl.Problem]) -> int:
    """As report(), but for a page generated from markdown.

    The tokenizer saw HTML this tool produced, not the .md the author wrote,
    and those line numbers do not correspond. Rather than print a number that
    sends an editor to the wrong line with full confidence, every problem is
    anchored at line 1 of the .md and the generated-HTML location travels in
    the message where it reads as what it is."""
    errors = 0
    shown = slash(path)
    for p in sorted(problems, key=lambda x: (x.line, x.col)):
        print(f"{shown}:1:1: {p.severity}: {p.msg}  "
              f"[at line {p.line}, col {p.col} of the HTML generated from "
              f"this file]")
        if p.severity == "error":
            errors += 1
    return errors


def render_header(stem: str, src_rel: str, body: str, parsed: webtpl.Parsed,
                  reg: webtpl.Registry | None, budget: int,
                  allow_gzip: bool = True,
                  flags: str = "") -> "tuple[str, int]":
    # Returns (header text, bytes that will sit in flash). The second value is
    # what --budget is measured against, matching the asset path, which has
    # always compared the STORED size. Returning it is what stops a page that
    # compresses to well under budget being rejected for its uncompressed
    # length.
    macro = macro_name(stem)
    nbytes = len(body.encode("utf-8"))
    bid = build_id(body, reg)
    dynamic = parsed.is_dynamic

    # A page with tags is re-rendered per request, so there is nothing fixed
    # to compress: gzip is for the static case only.
    raw = body.encode("utf-8")
    wire, gzipped = gzip_if_it_pays(raw, allow_gzip and not dynamic, src_rel)

    lines = []
    a = lines.append
    a("/" + "*" * 74)
    a(f"{header_name(stem)} - {BANNER_MARK}")
    a("SPDX-License-Identifier: MIT")
    a("")
    a(f"Source:     {src_rel}")
    a(regen_line(flags))
    a("")
    if dynamic:
        a("This page contains template tags, so its body differs per request")
        a("and it carries NO ETag. Serve it with Cache-Control: no-store.")
    else:
        a("This page contains no template tags, so it is byte-identical on")
        a("every request and can take the send_P + 304 fast path. The ETag")
        a("below is a content hash: it changes when the page changes, which is")
        a("the whole point of generating it rather than bumping it by hand.")
        a("")
        a(f"Serve it with htmlTplServeStatic(server, {macro}_DESC).")
        if gzipped:
            a("")
            a(f"STORED GZIPPED: {len(raw)} B -> {len(wire)} B, "
              f"{100 - (100 * len(wire)) // max(1, len(raw))}% smaller. Only")
            a("the compressed copy is here, because keeping both would cost")
            a("more flash than compressing saves - so a client that does not")
            a("send Accept-Encoding: gzip is answered 406 rather than handed a")
            a("body it cannot read. Every browser sends that header, so see")
            a("htmlTplGzipChoice() for what an ABSENT one means instead.")
    a("")
    a("Design-time preview bodies have been stripped; the .html source is the")
    a("thing to edit, and its text previews in a browser as it stands.")
    a(" " + "*" * 74 + "/")
    a("#pragma once")
    a("")
    # NOT <Arduino.h>: the generated header needs PROGMEM and nothing
    # else, and HtmlTplPort.h is the one place that knows what that
    # means on this platform. Emitting <Arduino.h> here made every
    # generated page unbuildable on Zephyr, where there is no such
    # header - and it did so for a macro that is the identity there.
    a("#include <HtmlTplPort.h>")
    if not dynamic:
        a("#include <HtmlTplAsset.h>")
    a("")
    a(f'#define {macro}_BUILD "{bid}"')
    # _BYTES is what goes on the wire, so a gzipped page reports the
    # compressed length and _RAW_BYTES the original. That follows the asset
    # headers rather than inventing a second convention for the same idea.
    a(f"#define {macro}_BYTES {len(wire)}")
    if dynamic:
        a(f"#define {macro}_DYNAMIC 1")
    else:
        a(f"#define {macro}_RAW_BYTES {nbytes}")
        a(f'#define {macro}_ETAG "{etag_of(body)}"')
        a(f'#define {macro}_TYPE "text/html; charset=utf-8"')
        a(f"#define {macro}_GZIP {1 if gzipped else 0}")
    a("")

    if gzipped:
        # A gzip stream contains NUL bytes, so it cannot be a string literal:
        # sizeof would be right and every length derived from strlen wrong.
        a(f"static const uint8_t {macro}[] PROGMEM = {{")
        lines.extend(hex_rows(wire))
        a("};")
        a("")
        a(f"static_assert(sizeof({macro}) == {macro}_BYTES,")
        a(f'              "{macro} length disagrees with its generated size; '
          'regenerate");')
        a(f"static_assert(sizeof({macro}) <= {budget},")
        a(f'              "{macro} outgrew its budget of {budget} bytes");')
    else:
        delim = pick_delimiter(body)
        a(f'static const char {macro}[] PROGMEM = R"{delim}({body}){delim}";')
        a("")
        a(f"static_assert(sizeof({macro}) - 1 == {macro}_BYTES,")
        a(f'              "{macro} length disagrees with its generated size; '
          'regenerate");')
        a(f"static_assert(sizeof({macro}) - 1 <= {budget},")
        a(f'              "{macro} outgrew its budget of {budget} bytes");')
    a("")

    if not dynamic:
        # The same struct as an asset, for the same stated reason: six
        # positional arguments of which four are const char* is a call that
        # still compiles when two of them are swapped. `url` here is the
        # SOURCE name and not a route - a page's path is the sketch's choice
        # and the generator cannot know it - so it is for logging only.
        a(f"static const HtmlTplAsset {macro}_DESC = {{")
        a(f'    "{src_rel}",')
        a(f"    (const char*){macro},")
        a(f"    {macro}_ETAG,")
        a(f"    {macro}_TYPE,")
        a(f"    {macro}_BYTES,")
        a(f"    {macro}_RAW_BYTES,")
        a(f"    {'true' if gzipped else 'false'},")
        a("};")
        a("")
    return "\n".join(lines), len(wire)


def render_asset_header(asset: Asset, src_rel: str, budget: int,
                        flags: str = "") -> str:
    """An asset is static by definition, so it always carries an ETag - and,
    since Phase 5, a URL that contains its own content hash."""
    macro = asset_macro(asset.fname)

    lines = []
    a = lines.append
    a("/" + "*" * 74)
    a(f"{asset_header(asset.fname)} - {BANNER_MARK}")
    a("SPDX-License-Identifier: MIT")
    a("")
    a(f"Source:     {src_rel}")
    a(regen_line(flags))
    a("")
    a("Serve this with htmlTplServeAsset(server, " + macro + "_DESC) and")
    a("register the route as " + macro + "_DESC.url, so the path, the ETag")
    a("and the href the page carries all come from the one hash below. The")
    a("URL changes when the bytes change, so a browser holding an old copy")
    a("never asks about it again - it is looking at a URL nothing references.")
    a("That is what retires bumping a cache tag by hand.")
    if asset.gzip:
        a("")
        a(f"STORED GZIPPED: {len(asset.raw)} B -> {len(asset.body)} B, "
          f"{asset.saving}% smaller. Only")
        a("the compressed copy is here, because keeping both would cost more")
        a("flash than compressing saves. The adapter answers 406 to a client")
        a("that does not send Accept-Encoding: gzip rather than mislabel it.")
    a(" " + "*" * 74 + "/")
    a("#pragma once")
    a("")
    a("#include <HtmlTplAsset.h>")
    a("")
    a(f'#define {macro}_URL       "{asset.url}"')
    a(f'#define {macro}_ETAG      "{asset.etag}"')
    a(f"#define {macro}_BYTES     {len(asset.body)}")
    a(f"#define {macro}_RAW_BYTES {len(asset.raw)}")
    a(f'#define {macro}_TYPE      "{asset.type}"')
    a(f"#define {macro}_GZIP      {1 if asset.gzip else 0}")
    a("")

    if asset.gzip:
        # A gzip stream contains NUL bytes, so it cannot be a string literal:
        # sizeof would be right and every length derived from strlen wrong.
        a(f"static const uint8_t {macro}[] PROGMEM = {{")
        lines.extend(hex_rows(asset.body))
        a("};")
        a("")
        a(f"static_assert(sizeof({macro}) == {macro}_BYTES,")
        a(f'              "{macro} length disagrees with its generated size; '
          'regenerate");')
        a(f"static_assert(sizeof({macro}) <= {budget},")
        a(f'              "{macro} outgrew its budget of {budget} bytes");')
    else:
        text = asset.raw.decode("utf-8", errors="replace")
        delim = pick_delimiter(text)
        a(f'static const char {macro}[] PROGMEM = R"{delim}({text}){delim}";')
        a("")
        a(f"static_assert(sizeof({macro}) - 1 == {macro}_BYTES,")
        a(f'              "{macro} length disagrees with its generated size; '
          'regenerate");')
        a(f"static_assert(sizeof({macro}) - 1 <= {budget},")
        a(f'              "{macro} outgrew its budget of {budget} bytes");')
    a("")

    # Filled in here rather than in the sketch: six fields of which four are
    # const char* is a call you can get wrong silently - swap the type and the
    # ETag and it still compiles.
    a(f"static const HtmlTplAsset {macro}_DESC = {{")
    a(f"    {macro}_URL,")
    a(f"    (const char*){macro},")
    a(f"    {macro}_ETAG,")
    a(f"    {macro}_TYPE,")
    a(f"    {macro}_BYTES,")
    a(f"    {macro}_RAW_BYTES,")
    a(f"    {'true' if asset.gzip else 'false'},")
    a("};")
    a("")
    return "\n".join(lines)


def write_if_changed(path: str, text: str, dry: bool) -> bool:
    """Returns True if the file would change. Never rewrites identical bytes,
    so a no-op regenerate does not churn mtimes."""
    data = text.encode("utf-8")
    if os.path.isfile(path):
        with open(path, "rb") as f:
            if f.read() == data:
                return False
    if not dry:
        # newline="" so the LF already in `text` is written untranslated.
        with open(path, "w", encoding="utf-8", newline="") as f:
            f.write(text)
    return True


def existing_build_id(path: str, macro: str) -> str | None:
    if not os.path.isfile(path):
        return None
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        m = re.search(re.escape(macro) + r'_BUILD\s+"([0-9a-f]+)"', f.read())
    return m.group(1) if m else None


def check_gen_flags(out_dir: str, flags: str) -> "str | None":
    """Returns one error message if the tree was generated with other flags.

    WHY THIS IS NOT JUST ANOTHER STALE REPORT. --check compares the whole
    generated text, so passing --extract-inline to the generate and forgetting
    it on the check reports every lifted header as stale - correctly, and
    uselessly. The tree is current; the command is wrong. Nothing in the output
    told the two apart, and the documented remedy was for the reader to
    remember to pass the same flags, in three separate places.

    The banner of every generated file carries the flags that produced it, so
    this reads one back and compares. It answers a different question from
    report_orphans(): not "is this file's source still there" but "was this
    whole tree made by the command I am now checking it with".

    It returns rather than prints, and names ONE file rather than all of them,
    because the finding is about the invocation and not about any file.
    """
    try:
        names = sorted(os.listdir(out_dir))
    except OSError:
        return None
    for name in names:
        if not (name.startswith(("page_", "asset_")) and name.endswith(".h")):
            continue
        try:
            with open(os.path.join(out_dir, name), "r", encoding="utf-8",
                      errors="replace") as f:
                head = f.read(2048)
        except OSError:
            continue
        if BANNER_MARK not in head:
            continue            # hand-written header that happens to match
        m = re.search(r"^" + re.escape(REGEN_MARK) + r"(.*)$", head, re.M)
        if not m:
            # Generated before the banner recorded this. Nothing to compare
            # against, and refusing would make an upgrade look like a fault.
            continue
        was = m.group(1).strip()
        if was.startswith(REGEN_CMD):
            was = was[len(REGEN_CMD):].strip()
        if was == flags:
            return None
        now = flags or "(none)"
        return (f"{name}:1:1: error: this tree was generated with "
                f"{was or '(no output-affecting flags)'}, and is being checked "
                f"with {now}. Every file would be reported stale, and none of "
                f"them is: the flags differ, not the sources. Check with the "
                f"same flags you generate with - or regenerate with the ones "
                f"you meant.")
    return None


# ------------------------------------------------------------------ manifest

def report_orphans(out_dir: str) -> int:
    """Reports generated headers whose source is gone. Returns a count.

    THE FAILURE THIS CATCHES, which was silent until it was looked for.
    Rename web/demo.html to web/dashboard.html and you get page_dashboard.h -
    but page_demo.h STAYS ON DISK. A sketch still including it compiles
    perfectly and serves the old page for ever, and --check reported
    "up to date" because every source it could see had a current header. The
    one it could not see was the one that mattered.

    Detection is exact rather than heuristic: every generated header records
    `Source:     web/demo.html` in its banner, so this reads that line and
    asks whether the file is still there. No guessing from file names, and no
    false positive when two source directories write into one output
    directory.

    It REPORTS and does not delete. A validation tool that removes a file
    someone might have hand-edited, or that was generated by a different run,
    does more damage than the stale header it was cleaning up.
    """
    errs = 0
    try:
        names = sorted(os.listdir(out_dir))
    except OSError:
        return 0
    for name in names:
        if not (name.startswith(("page_", "asset_")) and name.endswith(".h")):
            continue
        path = os.path.join(out_dir, name)
        try:
            with open(path, "r", encoding="utf-8", errors="replace") as f:
                head = f.read(2048)
        except OSError:
            continue
        if BANNER_MARK not in head:
            continue            # hand-written header that happens to match
        m = re.search(r"^Source:\s+(\S+)", head, re.M)
        if not m:
            continue
        src = m.group(1)
        if os.path.exists(os.path.join(out_dir, src)):
            continue
        print(f"{name}:1:1: error: its source {src} no longer exists, so this "
              f"header is stale. A sketch that still includes it will compile "
              f"and serve the old page. Delete {name}, or restore {src}.")
        errs += 1
    return errs


def check_orphan_inline(out_dir: str, expected: "set[str]") -> int:
    """Reports a lifted-block header this run did not produce.

    report_orphans() cannot see these. A lifted block's Source: line
    names the page it came from, and that page still exists, so a header left
    behind after its <script> was deleted - or after --extract-inline was
    turned off - looks perfectly current. A sketch still including it would
    compile and keep serving a script the page no longer references.

    Reported rather than deleted, for the same reason as every other stale
    header here: removing a file the author may have edited does more damage
    than the stale header it was cleaning up.
    """
    errs = 0
    try:
        names = sorted(os.listdir(out_dir))
    except OSError:
        return 0
    for name in names:
        if not (name.startswith("asset_") and name.endswith(".h")):
            continue
        if name in expected:
            continue
        path = os.path.join(out_dir, name)
        try:
            with open(path, "r", encoding="utf-8", errors="replace") as f:
                head = f.read(2048)
        except OSError:
            continue
        # Identified by what the generator WROTE INTO the header, never by its
        # filename. An asset called my_inline_banner.css is not a lifted block,
        # and a filename test said it was.
        if BANNER_MARK not in head or INLINE_MARK not in head:
            continue
        print(f"{name}:1:1: error: this header holds a block that was lifted "
              f"out of a page, and this run did not produce it - the inline "
              f"block is gone, or --extract-inline was not passed. A sketch "
              f"still including it will compile and serve a script the page "
              f"no longer references. Delete {name}, or generate with "
              f"--extract-inline.")
        errs += 1
    return errs


def write_manifest(out_dir: str, reg: webtpl.Registry, lim: webtpl.Limits,
                   dry: bool, gen: dict | None = None) -> bool:
    import json
    rows = []
    for name in sorted(reg.vars):
        v = reg.vars[name]
        rows.append({
            "name": v.name,
            "kind": v.kind,
            "macro": v.macro,
            "ctype": v.ctype,
            "cvar": v.cvar,
            "dp": v.dp,
            "lo": v.lo,
            "hi": v.hi,
            "row": v.is_row,
            "writable": v.writable,
            "decl": {"file": os.path.basename(v.path), "line": v.line},
        })
    doc = {
        "note": BANNER_MARK + " - produced by tools/mkhtml.py",
        "limits": {
            "name_max": lim.name_max,
            "lit_max": lim.lit_max,
            "attr_max": lim.attr_max,
            "tag_max": lim.tag_max,
            "max_depth": lim.max_depth,
        },
        # How this manifest was produced, so a tool that wants to re-run the
        # check does not have to guess the arguments. The editor extension
        # reads exactly this: without it, it would have to infer --src, --out
        # and --registry from the directory layout, and would be wrong for
        # any project not laid out like the examples.
        "gen": gen or {},
        "vars": rows,
    }
    text = json.dumps(doc, indent=2) + "\n"
    return write_if_changed(os.path.join(out_dir, "template-vars.json"),
                            text, dry)


def write_snippets(out_dir: str, reg: webtpl.Registry, dry: bool) -> bool:
    """Emits htmltpl.code-snippets: one completion per registered variable.

    WHY SNIPPETS AND NOT A LANGUAGE SERVER. Completion of registered names
    inside a tag is the single most useful editor feature for this syntax -
    it is what stops the misspelling that the build then has to catch - and a
    generated snippets file delivers it with no npm, no node, no tsc and no
    extension to install. The manifest is already being written; this is the
    same data in the shape VS Code reads.

    What it does NOT give is hover, go-to-definition, or diagnostics without
    a build. Those need a real language server, which is a sub-project with a
    toolchain this project does not otherwise have.

    ONE SETTING IS REQUIRED, and it is the catch: VS Code suppresses
    suggestions inside comments by default, and every tag here IS a comment.
    editor/settings.json.example carries the setting.
    """
    import json

    def describe(v: webtpl.RegVar) -> str:
        bits = []
        if v.ctype != "?":
            bits.append(v.ctype)
        if v.kind == "num" and v.dp:
            bits.append(f"{v.dp} dp")
        if v.lo and v.hi and v.lo != v.hi:
            # The C float suffix is noise in a tooltip: "5.0f..40.0f" is the
            # literal from the source, "5.0..40.0" is the range.
            lo = v.lo.rstrip("fFlLuU")
            hi = v.hi.rstrip("fFlLuU")
            bits.append(f"range {lo}..{hi}")
        if v.is_row:
            bits.append("row variable: only inside its #each")
        if not v.writable:
            bits.append("read-only: a form may not write it")
        bits.append(f"{os.path.basename(v.path)}:{v.line}")
        return " - ".join(bits)

    snips: dict = {}
    for name in sorted(reg.vars):
        v = reg.vars[name]
        if v.kind == "each":
            snips[f"htmltpl each {name}"] = {
                "scope": "html,markdown",
                "prefix": f"#each {name}",
                "body": [f"<!--#each {name}-->", "\t$0", "<!--#/each-->"],
                "description": describe(v),
            }
            continue
        snips[f"htmltpl v {name}"] = {
            "scope": "html,markdown",
            "prefix": f"#v {name}",
            "body": [f"<!--#v {name}-->"],
            "description": describe(v),
        }
        # The preview form, which is the one worth encouraging: it is what
        # keeps the .html previewable in a browser.
        snips[f"htmltpl vp {name}"] = {
            "scope": "html,markdown",
            "prefix": f"#vp {name}",
            "body": [f"<!--#vp {name}-->${{1:sample}}<!--#/-->"],
            "description": "preview form - " + describe(v),
        }
        if v.kind in ("num", "str"):
            snips[f"htmltpl if {name}"] = {
                "scope": "html,markdown",
                "prefix": f"#if {name}",
                "body": [f"<!--#if {name}-->$0<!--#/-->"],
                "description": describe(v),
            }
        # The attribute forms. Offered for every variable, because anything
        # that can be shown as text can also be shown in an attribute - and an
        # attribute is the case the author cannot spell with a comment, so it
        # is the one most worth completing. ${1} is mirrored, so typing the
        # attribute name once fills both the directive and the sample.
        snips[f"htmltpl attr {name}"] = {
            "scope": "html,markdown",
            "prefix": f"data-tpl-attr {name}",
            "body": [f'data-tpl-attr="${{1:value}} {name}" '
                     f'${{1:value}}="${{2:sample}}"'],
            "description": "into an attribute, before its sample - "
                           + describe(v),
        }
        if v.kind in ("num", "str"):
            snips[f"htmltpl flag {name}"] = {
                "scope": "html,markdown",
                "prefix": f"data-tpl-flag {name}",
                "body": [f'data-tpl-flag="${{1:checked}} {name}"'],
                "description": "a boolean attribute, when true - "
                               + describe(v),
            }
        if v.writable:
            # TWO SNIPPETS, because .bad has two jobs and only one of them
            # lives inside a tag. The message is text content and a comment
            # serves it; marking the input itself is an attribute and a
            # comment there is not a comment. This used to offer
            # class="bad" inside the tag for both, which is the spelling the
            # attribute forms exist to replace.
            snips[f"htmltpl bad {name}"] = {
                "scope": "html,markdown",
                "prefix": f"#if .bad {name}",
                "body": [f"<!--#if .bad {name}-->$0<!--#/-->"],
                "description": "failure MESSAGE, in text content - "
                               + describe(v),
            }
            snips[f"htmltpl badmark {name}"] = {
                "scope": "html,markdown",
                "prefix": f"data-tpl-flag .bad {name}",
                "body": [f'data-tpl-flag="data-bad .bad {name}"'],
                "description": "failure MARK on the input; style "
                               "input[data-bad] - " + describe(v),
            }

    # The field-state conditions, which have no registry row of their own.
    for cond, what in ((".anybad", "true if any field failed validation"),
                       (".unknown", "true if a field name was not recognized"),
                       (".readonly",
                        "true if a form tried to write a read-only variable")):
        snips[f"htmltpl {cond}"] = {
            "scope": "html,markdown",
            "prefix": f"#if {cond}",
            "body": [f"<!--#if {cond}-->$0<!--#/-->"],
            "description": what,
        }

    # The tag words that are not per-variable. Without these, completion
    # covered "insert a name I have registered" but not "insert a tag I
    # half-remember" - and #else, #vraw and #! had no completion at all, so
    # the only way to recall their spelling was to read the README.
    for key, prefix, body, what in (
        ("else", "#else", ["<!--#else-->"],
         "the other branch of the enclosing #if"),
        ("close", "#/", ["<!--#/-->"],
         "closes #if, #each or #vp. The word after the slash is optional "
         "and checked at build time"),
        ("vraw", "#vraw", ["<!--#vraw ${1:name}-->"],
         "emit WITHOUT escaping. For JSON and pre-formed markup only - at "
         "any site that echoes submitted text this is an XSS vector"),
        ("comment", "#!", ["<!--#! ${1:note} -->"],
         "stripped at build time; never reaches the browser"),
        ("index", "#v .i", ["<!--#v .i-->"],
         "0-based row index. Valid only inside an #each block"),
        ("csrf", "#v .csrf", ["<!--#v .csrf-->"],
         "the per-boot CSRF token"),
        ("csrf-field", "#csrf-field",
         ['<input type="hidden" name="_csrf" value="<!--#v .csrf-->">'],
         "the hidden field every POST form needs. feed() recognizes _csrf, "
         "so an ordinary <form> needs no extra call"),
        ("each", "#each", ["<!--#each ${1:list}-->", "\t$0", "<!--#/each-->"],
         "repeat the body once per row"),
        ("if-cmp", "#if ==",
         ["<!--#if ${1:name} ${2|==,!=,<,>,<=,>=|} ${3:literal}-->$0<!--#/-->"],
         "compare against a literal. Typed by the registered variable, not "
         "by the literal; there is no arithmetic and no && or ||"),
    ):
        snips[f"htmltpl {key}"] = {
            "scope": "html,markdown",
            "prefix": prefix,
            "body": body,
            "description": what,
        }

    text = json.dumps(snips, indent=2) + "\n"
    return write_if_changed(os.path.join(out_dir, "htmltpl.code-snippets"),
                            text, dry)


def write_dts(out_dir: str, reg: webtpl.Registry, dry: bool) -> bool:
    """Types the /api/* JSON for the page's own JavaScript.

    This is the one place TypeScript genuinely helps here: it does nothing for
    the template tags - VS Code will not apply a .d.ts inside an HTML comment -
    but the browser-side code that fetches /api/state is plain untyped
    JavaScript, and this gives it completion and checking with no build step.
    Add // @ts-check at the top of the .js to turn it on.
    """
    def ts_type(v: webtpl.RegVar) -> str:
        if v.kind == "str":
            return "string"
        if v.kind == "num":
            return "boolean" if v.ctype == "bool" else "number"
        return "string"

    rows = [reg.vars[n] for n in sorted(reg.vars)]
    loops = [v for v in rows if v.kind == "each"]
    rowvars = [v for v in rows if v.is_row]
    scalars = [v for v in rows if v.kind in ("str", "num", "fn")
               and not v.is_row]

    lines = []
    a = lines.append
    a(f"// {BANNER_MARK} - produced by tools/mkhtml.py")
    a("//")
    a("// Types for the JSON your /api/* handlers return, derived from the")
    a("// HtmlTpl registry. Ambient, so no import is needed: put")
    a("//   // @ts-check")
    a("// at the top of your .js and annotate a fetch result with")
    a("//   /** @type {ApiState} */")
    a("")
    if rowvars:
        a("/* One row of a loop. The registry records which variables are row")
        a("   variables but NOT which loop owns them, so every loop below is")
        a("   typed with this same shape. With more than one loop that is")
        a("   broader than reality - split it by hand if that matters. */")
        a("interface ApiRow {")
        for v in rowvars:
            a(f"  {v.name}: {ts_type(v)};")
        a("}")
        a("")
    a("interface ApiState {")
    for v in scalars:
        note = "" if v.ctype == "?" else f"  // {v.ctype}"
        a(f"  {v.name}: {ts_type(v)};{note}")
    for v in loops:
        a(f"  {v.name}: ApiRow[];")
    a("}")
    a("")
    return write_if_changed(os.path.join(out_dir, "api.d.ts"),
                            "\n".join(lines), dry)


# ---------------------------------------------------------------------- main

def main() -> int:
    ap = argparse.ArgumentParser(
        description="Generate C headers from .html templates.")
    ap.add_argument("--src", default="web",
                    help="directory of .html templates (default: web)")
    ap.add_argument("--out", default=None,
                    help="where to write generated headers (default: --src)")
    ap.add_argument("--registry", action="append", default=[],
                    help="header declaring TPL_* vars; repeatable. Enables "
                         "name and type checking, the manifest and api.d.ts")
    ap.add_argument("--budget", type=int, default=DEFAULT_BUDGET,
                    help=f"per-page size budget (default: {DEFAULT_BUDGET})")
    ap.add_argument("--page-registry", action="append", default=[],
                    metavar="PAGE=SYMBOL",
                    help="validate PAGE against one registry only, e.g. "
                         "--page-registry index=gWebVars. Repeatable. "
                         "Without it, and with more than one registry "
                         "loaded, every page is checked against the union "
                         "of them all - which the device does not do")
    ap.add_argument("--check", action="store_true",
                    help="validate and compare hashes; write nothing. Refuses "
                         "up front if the tree was generated with different "
                         "output-affecting flags, since every file would then "
                         "report stale and none of them is")
    ap.add_argument("--lib", default=None,
                    help="library root, for reading src/HtmlTplConfig.h")
    ap.add_argument("--asset-prefix", default=DEFAULT_ASSET_PREFIX,
                    help="URL prefix for content-hashed assets "
                         "(default: /a/)")
    ap.add_argument("--md-layout", default=None,
                    help="HTML file holding " + MD_BODY_MARK + ", which "
                         "rendered markdown is dropped into "
                         "(default: _layout.html in --src, if present)")
    ap.add_argument("--extract-inline", action="store_true",
                    help="lift every inline <script> and <style> body out of "
                         "each page into its own content-hashed, gzipped "
                         "asset and rewrite the element to reference it. "
                         "Refuses to lift a block containing template tags")
    ap.add_argument("--no-editor-files", dest="editor_files",
                    action="store_false",
                    help="do not write template-vars.json, api.d.ts or "
                         "htmltpl.code-snippets. For an --out that is not a "
                         "sketch directory: a Zephyr application's src/ is C "
                         "and a TypeScript declaration file dropped in it is "
                         "clutter that --check then demands forever")
    ap.add_argument("--no-gzip", action="store_true",
                    help="store assets uncompressed. Use it if a client on "
                         "the network cannot send Accept-Encoding: gzip, "
                         "since only the compressed copy is stored")
    args = ap.parse_args()

    here = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    lib_root = args.lib or here
    lim = webtpl.read_limits(os.path.join(lib_root, "src"))

    src_dir = args.src
    out_dir = args.out or src_dir
    if not os.path.isdir(src_dir):
        print(f"mkhtml: error: no such directory: {src_dir}", file=sys.stderr)
        return 2

    reg: webtpl.Registry | None = None
    if args.registry:
        reg = webtpl.Registry()
        for r in args.registry:
            if not os.path.isfile(r):
                print(f"mkhtml: error: no such registry header: {r}",
                      file=sys.stderr)
                return 2
            reg.load(r)
        if not reg.vars:
            # A registry that parsed to nothing would silently disable every
            # name check while still looking like it was validating.
            print(f"mkhtml: error: found no TPL_* entries in "
                  f"{', '.join(args.registry)}", file=sys.stderr)
            return 2
        if reg.unknown_macros:
            # A TPL_* macro this tool does not know means its variables are
            # absent from the registry, so every reference to one reports
            # "unknown variable" and, worse, an unchecked name looks checked.
            for macro, path, line in reg.unknown_macros:
                print(f"{slash(path)}:{line}:1: error: {macro} is not a macro "
                      f"tools/webtpl.py knows; add it to _KNOWN_MACROS and "
                      f"_MACRO_RE")
            return 1

    # --------------------------------------------- page-to-registry mapping
    #
    # WHY THIS EXISTS. Every --registry is loaded into one pool, but at run
    # time an HtmlTpl binds ONE registry. A page naming a variable from a
    # different registry therefore passed this check and then faulted on the
    # device, rendering the blank the check exists to prevent.
    page_registry: dict[str, str] = {}
    for spec in args.page_registry:
        if "=" not in spec:
            print(f"mkhtml: error: --page-registry wants PAGE=SYMBOL, got "
                  f"{spec!r}", file=sys.stderr)
            return 2
        page, symbol = spec.split("=", 1)
        page_registry[os.path.splitext(page.strip())[0]] = symbol.strip()

    if reg:
        unknown = sorted(set(page_registry.values()) - set(reg.symbols))
        if unknown:
            # A typo here would restrict a page to a registry that does not
            # exist, and every name in it would then be reported as belonging
            # somewhere else - a confusing way to find out.
            print(f"mkhtml: error: --page-registry names "
                  f"{', '.join(repr(u) for u in unknown)}, which is not a "
                  f"TPL_REGISTRY_BEGIN symbol in "
                  f"{', '.join(args.registry)}. Known: "
                  f"{', '.join(reg.symbols) or '(none)'}", file=sys.stderr)
            return 2

        if len(reg.symbols) > 1 and not page_registry:
            print(f"mkhtml: warning: {len(reg.symbols)} registries loaded "
                  f"({', '.join(reg.symbols)}) and no --page-registry given, "
                  f"so every page is checked against the union of them all. "
                  f"The device binds one registry per HtmlTpl, so a name "
                  f"from the wrong one will pass here and fault at run time.")

    entries = sorted(os.listdir(src_dir))
    # A leading underscore means "not a page": _layout.html is the markdown
    # wrapper, not something to generate a header for.
    sources = [f for f in entries
               if f.endswith(".html") and not f.startswith("_")]
    md_sources = [f for f in entries if f.endswith(".md")]
    asset_files = [f for f in entries
                   if os.path.splitext(f)[1].lower() in ASSET_TYPES]
    if not sources and not md_sources and not asset_files:
        print(f"mkhtml: error: no .html, .md or asset files in {src_dir}",
              file=sys.stderr)
        return 2

    # Markdown is rendered to HTML here and then goes through exactly the same
    # tokenize / validate / strip / rewrite path as a .html page. That reuse
    # is the point: a template tag inside a .md is checked against the
    # registry by the same code, so markdown is not a second grammar with its
    # own second set of bugs.
    md_pages: dict[str, str] = {}
    if md_sources:
        try:
            layout = md_layout_for(src_dir, args.md_layout)
            for fname in md_sources:
                path = os.path.join(src_dir, fname)
                with open(path, "r", encoding="utf-8", errors="replace") as f:
                    raw_md = normalize(f.read())
                # Warnings, not errors: the page still substitutes correctly,
                # it just renders outside the paragraph it belonged to.
                for w in md_tag_warnings(path, raw_md):
                    print(w)
                md_pages[fname] = layout.replace(
                    MD_BODY_MARK, render_markdown(raw_md))
        except RuntimeError as e:
            print(str(e), file=sys.stderr)
            return 2

    if not args.asset_prefix.startswith("/") or \
            not args.asset_prefix.endswith("/"):
        print("mkhtml: error: --asset-prefix must start and end with '/'",
              file=sys.stderr)
        return 2

    flags = gen_flags(args.extract_inline, args.no_gzip, args.budget,
                      args.asset_prefix)

    # THE FLAG COMPARISON COMES FIRST, before a single file is examined.
    #
    # --check compares the whole generated text, so a check run whose flags
    # differ from the generate run that wrote the tree reports EVERY file as
    # stale. That is true but useless: the tree is fine and the command is
    # wrong, and the output says nothing to distinguish the two. It was called
    # out in three separate places in this repo as something the reader had to
    # remember, which is the signal that the tool should be doing it.
    if args.check:
        err = check_gen_flags(out_dir, flags)
        if err:
            print(err, file=sys.stderr)
            return 1

    # ------------------------------------------------- inline extraction
    #
    # A PRE-PASS, and it has to be: an inline block becomes an asset, and the
    # asset headers are written before any page is processed. Discovering one
    # during the page loop would be too late for it to get a header.
    extracted: dict[str, str] = {}
    synthetic: dict[str, bytes] = {}
    synthetic_origin: dict[str, str] = {}
    inline_notes: dict[str, list[str]] = {}
    if args.extract_inline:
        refusals = []
        for fname in sources + sorted(md_pages):
            path = os.path.join(src_dir, fname)
            if fname in md_pages:
                raw_page = md_pages[fname]
            else:
                with open(path, "r", encoding="utf-8",
                          errors="replace") as f:
                    raw_page = normalize(f.read())

            refusals.extend(inline_tag_problems(raw_page, path))
            new_text, found, notes = extract_inline(
                raw_page, os.path.splitext(fname)[0], args.asset_prefix)
            if notes:
                inline_notes[fname] = notes
            if not found:
                continue
            for aname, blob in found.items():
                if aname in synthetic or aname in asset_files:
                    print(f"mkhtml: error: inline extraction wants to write "
                          f"{aname}, which already exists", file=sys.stderr)
                    return 2
                synthetic[aname] = blob
                synthetic_origin[aname] = fname
            extracted[fname] = new_text

        # Reported together, so one run names every block that has to move
        # rather than stopping at the first.
        if refusals:
            for r in refusals:
                print(r)
            print(f"mkhtml: {len(refusals)} error(s)", file=sys.stderr)
            return 1

    total_errors = 0
    changed: list[str] = []
    drift: list[str] = []

    if reg:
        # Reported here rather than at load, because `self.vars` is keyed by
        # name: the second declaration silently replaced the first, so the
        # manifest and every type check described whichever header was loaded
        # last. Which one a page should see depends on the registry it renders
        # through, and only --page-registry can say.
        for name, first, second in reg.collisions:
            if first.registry == second.registry:
                where = (f"twice in registry {first.registry!r}"
                         if first.registry else "twice")
                why = ("The device resolves the FIRST of them and this tool "
                       "describes the LAST, so a range or type check can be "
                       "made against a different variable than the one "
                       "served.")
            else:
                where = (f"in both registry {first.registry!r} and "
                         f"{second.registry!r}")
                why = ("Only one of them can be described here, so a page "
                       "referencing it may be checked against the wrong type "
                       "or range.")
            print(f"{slash(first.path)}:{first.line}:1: error: {name!r} is "
                  f"declared {where} - also at line {second.line}. {why}")
            total_errors += 1
    os.makedirs(out_dir, exist_ok=True)

    # ASSETS ARE HASHED FIRST, before any page is rendered, because a page's
    # href is rewritten to an asset's hashed URL and therefore depends on it.
    # This happens in --check mode too: checking a page body built without the
    # rewrite would compare the wrong thing and report drift on every run.
    assets: dict[str, Asset] = {}
    for fname in asset_files:
        path = os.path.join(src_dir, fname)
        with open(path, "r", encoding="utf-8", errors="replace") as f:
            raw = normalize(f.read()).encode("utf-8")
        assets[fname] = Asset(fname, raw, args.asset_prefix,
                              allow_gzip=not args.no_gzip)
    # The lifted blocks, which are assets in every respect except that their
    # bytes came out of a page rather than off the disk.
    for fname in sorted(synthetic):
        assets[fname] = Asset(fname, synthetic[fname], args.asset_prefix,
                              allow_gzip=not args.no_gzip)

    for fname, asset in assets.items():
        path = os.path.join(src_dir, fname)
        hdr_path = os.path.join(out_dir, asset_header(fname))
        if fname in synthetic_origin:
            # There is no file to point at: these bytes were lifted out of a
            # page. Naming the page keeps the line honest AND keeps it
            # resolvable, which is what report_orphans() reads - it takes
            # the first token, so the parenthetical is free.
            owner = os.path.join(src_dir, synthetic_origin[fname])
            src_rel = (os.path.relpath(owner, out_dir).replace(os.sep, "/") +
                       f" {INLINE_MARK}{fname})")
        else:
            src_rel = os.path.relpath(path, out_dir).replace(os.sep, "/")
        text = render_asset_header(asset, src_rel, args.budget, flags)

        if len(asset.body) > args.budget:
            print(f"{slash(path)}:1:1: error: asset is {len(asset.body)} "
                  f"bytes, over the {args.budget}-byte budget")
            total_errors += 1
            continue

        if args.check:
            if write_if_changed(hdr_path, text, dry=True):
                print(f"{slash(path)}:1:1: error: {asset_header(fname)} is "
                      f"stale or missing; run mkhtml.py")
                total_errors += 1
        else:
            if write_if_changed(hdr_path, text, dry=False):
                changed.append(asset_header(fname))
            pct = (100 * len(asset.body)) // args.budget
            note = (f"gzip {asset.saving}% off" if asset.gzip
                    else "stored as-is")
            print(f"  {fname:<24} {len(asset.body):>6} B  {pct:>3}% of "
                  f"budget  asset, {note}")
            print(f"  {'':<24} {asset.url}")

    # Three values, not two. "text is None" used to mean both "read it off
    # the disk" and "this is HTML, so line numbers are real" - which stopped
    # being the same question once an .html page could arrive pre-rewritten by
    # inline extraction.
    pages = [(f, extracted.get(f), False) for f in sources] + \
            [(f, extracted.get(f, md_pages[f]), True)
             for f in sorted(md_pages)]

    for fname, page_text, is_md in pages:
        path = os.path.join(src_dir, fname)
        stem = os.path.splitext(fname)[0]
        if page_text is None:
            with open(path, "r", encoding="utf-8", errors="replace") as f:
                raw = normalize(f.read())
        else:
            raw = page_text

        parsed = webtpl.tokenize(raw, lim)
        if reg:
            # None when this page was not mapped, which keeps the
            # single-registry case behaving exactly as it always has.
            reg.restrict_to(page_registry.get(stem))
        webtpl.validate(parsed, lim, reg)
        if not is_md:
            total_errors += report(path, parsed.problems)
        else:
            # LINE NUMBERS WOULD LIE for markdown. The tokenizer saw the
            # GENERATED html, whose lines do not correspond to the .md's, so
            # every problem is anchored at line 1 of the .md and carries its
            # real location in the message. A problemMatcher then opens the
            # right file at the top instead of the wrong line with
            # confidence.
            total_errors += report_md(path, parsed.problems)
        if not parsed.ok:
            continue

        body, rewrites = rewrite_asset_urls(
            webtpl.strip_for_device(parsed), assets)
        hdr_path = os.path.join(out_dir, header_name(stem))
        text, wire = render_header(
            stem, os.path.relpath(path, out_dir).replace(os.sep, "/"),
            body, parsed, reg, args.budget, allow_gzip=not args.no_gzip,
            flags=flags)

        # Measured on what lands in flash, which for a gzipped static page is
        # the compressed length - the same rule the asset path above uses.
        if wire > args.budget:
            print(f"{slash(path)}:1:1: error: page is {wire} bytes, over "
                  f"the {args.budget}-byte budget")
            total_errors += 1
            continue

        if args.check:
            # The whole generated text is compared, not just the build id. A
            # build id covers the page body; it does not cover the budget the
            # header asserts, or an asset URL that moved, or a change to this
            # generator. Comparing the bytes that would be written catches
            # every one of those, and the build ids are still reported when
            # they are what differs, because that is the useful message.
            if write_if_changed(hdr_path, text, dry=True):
                want = build_id(body, reg)
                have = existing_build_id(hdr_path, macro_name(stem))
                if have is None:
                    print(f"{slash(path)}:1:1: error: {header_name(stem)} is "
                          f"missing or has no build id; run mkhtml.py")
                elif have != want:
                    print(f"{slash(path)}:1:1: error: {header_name(stem)} is "
                          f"stale (header {have}, source {want}); run "
                          f"mkhtml.py")
                else:
                    print(f"{slash(path)}:1:1: error: {header_name(stem)} "
                          f"differs from what mkhtml.py would write although "
                          f"the build id matches; run mkhtml.py")
                drift.append(fname)
                total_errors += 1
        else:
            if write_if_changed(hdr_path, text, dry=False):
                changed.append(header_name(stem))
            # Reported on the bytes that land in flash, which is what the
            # budget measures and what a gzipped static page actually costs.
            # The uncompressed size is still named, because it is the number
            # that corresponds to the file on disk.
            raw_bytes = len(body.encode("utf-8"))
            pct = (100 * wire) // args.budget
            flag = "dynamic" if parsed.is_dynamic else "static"
            if is_md:
                flag += ", from markdown"
            if wire != raw_bytes:
                flag += (f", gzip {raw_bytes} B -> "
                         f"{100 - (100 * wire) // max(1, raw_bytes)}% smaller")
            print(f"  {fname:<24} {wire:>6} B  {pct:>3}% of budget  {flag}")
            for note in rewrites:
                print(f"  {'':<24} {note}")
            for note in inline_notes.get(fname, []):
                print(f"  {'':<24} {note}")

    if reg and args.editor_files:
        # Both return "this would change", so the report says what actually
        # changed rather than naming these two on every single run.
        gen = {
            "src": os.path.relpath(args.src, out_dir).replace(os.sep, "/"),
            "out": ".",
            "pageRegistry": page_registry,
            "registry": [os.path.relpath(r, out_dir).replace(os.sep, "/")
                         for r in args.registry],
            "asset_prefix": args.asset_prefix,
            # The output-affecting flags, the same string the banners carry.
            # Here as well as there because the editor extension reads this
            # file to re-run the check, and a re-run with different flags is
            # exactly the false report check_gen_flags() exists to prevent.
            "flags": flags,
            "extract_inline": args.extract_inline,
            "no_gzip": args.no_gzip,
            "budget": args.budget,
        }
        try:
            # RELATIVE, NEVER ABSOLUTE. This file gets committed, and an
            # absolute path would put someone's home directory in the
            # repository - and would be wrong on every other machine anyway.
            # os.path.relpath RAISES on Windows when the two paths are on
            # different drives, which is an ordinary setup: library on C:,
            # sketch on D:. The key is then omitted and the extension says
            # it cannot find the tool, which is recoverable; a crash in the
            # generator is not.
            gen["tool"] = os.path.relpath(
                os.path.abspath(__file__),
                os.path.abspath(out_dir)).replace(os.sep, "/")
        except ValueError:
            pass
        if write_manifest(out_dir, reg, lim, dry=args.check, gen=gen):
            if args.check:
                print("template-vars.json:1:1: error: manifest is stale; "
                      "run mkhtml.py")
                total_errors += 1
            else:
                changed.append("template-vars.json")
        if write_dts(out_dir, reg, dry=args.check):
            if args.check:
                print("api.d.ts:1:1: error: api.d.ts is stale; run mkhtml.py")
                total_errors += 1
            else:
                changed.append("api.d.ts")
        if write_snippets(out_dir, reg, dry=args.check):
            if args.check:
                print("htmltpl.code-snippets:1:1: error: snippets are stale; "
                      "run mkhtml.py")
                total_errors += 1
            else:
                changed.append("htmltpl.code-snippets")

    total_errors += report_orphans(out_dir)
    total_errors += check_orphan_inline(
        out_dir, {asset_header(a) for a in synthetic})

    if total_errors:
        print(f"\nmkhtml: {total_errors} error(s)", file=sys.stderr)
        return 1
    if args.check:
        print(f"mkhtml: {len(sources)} page(s), {len(md_pages)} markdown "
              f"page(s) and {len(assets)} asset(s) up to date")
    elif changed:
        print(f"\nmkhtml: wrote {', '.join(sorted(set(changed)))}")
    else:
        print("\nmkhtml: already up to date, nothing written")
    return 0


if __name__ == "__main__":
    sys.exit(main())
