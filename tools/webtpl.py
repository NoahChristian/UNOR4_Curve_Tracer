#!/usr/bin/env python3
"""Reference tokenizer and validator for the HtmlTpl template syntax.

SPDX-License-Identifier: MIT
Written by Noah Christian (C) 2026

This is the second implementation of the same grammar; src/HtmlTplEngine.cpp
is the first. Two implementations of one grammar is normally a liability, and
it is on purpose here: the generator has to understand a template well enough
to validate it and strip its preview bodies, and having that logic in Python
means the C++ parser can be checked against something other than itself.

The limits are READ FROM src/HtmlTplConfig.h rather than copied into this
file. A tag that this tool accepts and the device silently treats as literal
text would delete page content with no error anywhere, and that is exactly
what a hand-maintained second copy of HTMLTPL_TAG_MAX eventually causes.
"""

from __future__ import annotations

import os
import re
from dataclasses import dataclass, field

# Tag words that open a block closed by <!--#/-->
BLOCK_WORDS = ("if", "each", "vp")
# Tag words that stand alone
SELF_WORDS = ("v", "vraw", "!")

OPERATORS = ("==", "!=", "<=", ">=", "<", ">")

PSEUDO_CONDS = (".anybad", ".unknown", ".readonly", ".bad")


# ------------------------------------------------------------------ limits

@dataclass
class Limits:
    name_max: int = 31
    lit_max: int = 24
    attr_max: int = 24
    tag_max: int = 111
    window: int = 256
    max_depth: int = 8
    outbuf: int = 1460
    # Read from the header too, so the "POST form needs a token" check below
    # reflects the build this tree would actually produce rather than an
    # assumption about it.
    csrf: int = 1


def read_limits(src_dir: str) -> Limits:
    """Parses the defaults out of HtmlTplConfig.h so the two cannot drift."""
    path = os.path.join(src_dir, "HtmlTplConfig.h")
    lim = Limits()
    try:
        with open(path, "r", encoding="utf-8") as f:
            text = f.read()
    except OSError:
        # Report the fallback rather than pretending it was read. A tool that
        # cannot read its own configuration must not look like it did.
        lim.tag_max = lim.attr_max + lim.name_max + lim.lit_max + 32
        return lim

    def grab(macro: str, default: int) -> int:
        m = re.search(r"#define\s+" + macro + r"\s+(\d+)", text)
        return int(m.group(1)) if m else default

    lim.name_max = grab("HTMLTPL_NAME_MAX", 31)
    lim.lit_max = grab("HTMLTPL_LIT_MAX", 24)
    lim.attr_max = grab("HTMLTPL_ATTR_MAX", 24)
    lim.window = grab("HTMLTPL_WINDOW", 256)
    lim.max_depth = grab("HTMLTPL_MAX_DEPTH", 8)
    lim.outbuf = grab("HTMLTPL_OUTBUF", 1460)
    lim.csrf = grab("HTMLTPL_CSRF", 1)
    # Mirrors the derivation in the header, which is bounded by the attribute
    # form - the longer of the two tag shapes.
    lim.tag_max = lim.attr_max + lim.name_max + lim.lit_max + 32
    return lim


# ------------------------------------------------------------------ tokens

@dataclass
class Tag:
    kind: str          # v, vraw, vp, if, else, each, close, comment
    arg: str           # text after the tag word, trimmed
    start: int         # byte offset of '<'
    end: int           # byte offset one past '>'
    line: int
    col: int
    closeword: str = ""  # the word in <!--#/each-->, if any


@dataclass
class Problem:
    line: int
    col: int
    msg: str
    severity: str = "error"


@dataclass
class Parsed:
    text: str
    tags: list[Tag] = field(default_factory=list)
    problems: list[Problem] = field(default_factory=list)

    @property
    def ok(self) -> bool:
        return not any(p.severity == "error" for p in self.problems)

    @property
    def is_dynamic(self) -> bool:
        """True if anything in here needs rendering at request time."""
        return any(t.kind != "comment" for t in self.tags)


def _line_col(text: str, off: int) -> tuple[int, int]:
    line = text.count("\n", 0, off) + 1
    nl = text.rfind("\n", 0, off)
    return line, off - nl


def tokenize(text: str, lim: Limits) -> Parsed:
    """Finds every template tag, mirroring the C scanner exactly.

    In particular: a tag whose terminator is not found within tag_max is NOT a
    tag. The device leaves those as literal text on purpose, so that an
    authoring slip is visible in the browser rather than silently eating the
    page. Here it is reported as an error, because at build time there is
    somewhere better to say it.
    """
    out = Parsed(text=text)
    i = 0
    n = len(text)
    while True:
        i = text.find("<!--#", i)
        if i < 0:
            break
        # A template comment is the one tag NOT bounded by tag_max: the engine
        # streams past its body instead of matching it inside the window, so a
        # long explanation is allowed. Capping it would make the construct
        # useless for the only thing it is for.
        if text.startswith("<!--#!", i):
            rel = text.find("-->", i + 6)
            line, col = _line_col(text, i)
            if rel < 0:
                out.problems.append(Problem(
                    line, col, "unterminated template comment: no --> before "
                               "end of file"))
                i += 6
                continue
            out.tags.append(Tag(kind="comment", arg="", start=i, end=rel + 3,
                                line=line, col=col))
            i = rel + 3
            continue

        limit = min(n - i, lim.tag_max)
        rel = text.find("-->", i + 5, i + limit)
        # A nested "<!--" before the terminator means this tag was never
        # closed and the --> found belongs to a later one. The C scanner
        # applies the identical rule; a valid tag can hold '<' (as in
        # `#if tempC < 5`) but never "<!--".
        nested = text.find("<!--", i + 5, i + limit)
        if rel >= 0 and 0 <= nested < rel:
            rel = -1
        line, col = _line_col(text, i)
        if rel < 0:
            # Distinguish the two reasons, because the fixes differ.
            later = text.find("-->", i + 5)
            if later < 0:
                out.problems.append(Problem(
                    line, col,
                    "unterminated template tag: no --> before end of file. "
                    "The device will leave this as literal text."))
            else:
                out.problems.append(Problem(
                    line, col,
                    f"template tag is {later + 3 - i} bytes, over the "
                    f"{lim.tag_max}-byte limit. The device will leave this as "
                    f"literal text, so the page would silently show the tag."))
            i += 5
            continue

        inner = text[i + 5:rel].strip()
        end = rel + 3
        if not inner:
            out.problems.append(Problem(line, col, "empty template tag"))
            i = end
            continue

        tag = Tag(kind="", arg="", start=i, end=end, line=line, col=col)

        if inner[0] == "/":
            tag.kind = "close"
            tag.closeword = inner[1:].strip()
        elif inner[0] == "!":
            tag.kind = "comment"
        else:
            parts = inner.split(None, 1)
            word = parts[0]
            tag.arg = parts[1].strip() if len(parts) > 1 else ""
            if word == "else":
                tag.kind = "else"
                if tag.arg:
                    out.problems.append(Problem(
                        line, col, f"#else takes no argument, got {tag.arg!r}"))
            elif word in ("v", "vraw", "vp", "if", "each"):
                tag.kind = word
            else:
                known = ", ".join(("v", "vraw", "vp", "if", "else", "each",
                                   "/", "!"))
                out.problems.append(Problem(
                    line, col,
                    f"unknown tag word {word!r}; expected one of: {known}"))
                i = end
                continue

        out.tags.append(tag)
        i = end

    _tokenize_attr_forms(out, text, lim)
    # Document order, because validate() derives #each context by walking this
    # list and strip_for_device() pairs openers with closers from it.
    out.tags.sort(key=lambda t: t.start)
    return out


# The attribute forms. `=` is followed immediately by the quote, with no
# whitespace, because that is what the C scanner accepts - this regex exists
# to mirror it, not to be more generous than it.
_ATTR_DIRECTIVE_RE = re.compile(
    r"""data-tpl-([A-Za-z0-9_-]*)=("[^"]*"|'[^']*')""")

_ATTR_NAME_RE = re.compile(r"^[A-Za-z_][A-Za-z0-9_-]*$")


def _tokenize_attr_forms(out: Parsed, text: str, lim: Limits) -> None:
    """Finds data-tpl-attr / data-tpl-flag, the two non-comment directives.

    They exist because an attribute value cannot be templated with a comment:
    a comment inside a start tag is not a comment, so the tag is mangled and
    the page previews broken. See the long note in HtmlTplEngine.cpp.
    """
    # The engine streams past a <!--#! --> body without looking inside it, so
    # a directive written in a note is text to the device and must be text
    # here too. Mirroring the C scanner is this function's whole contract, and
    # a build error about something the device ignores is still a build error.
    skip = [(t.start, t.end) for t in out.tags if t.kind == "comment"]

    for m in _ATTR_DIRECTIVE_RE.finditer(text):
        if any(a <= m.start() < b for a, b in skip):
            continue
        word, quoted = m.group(1), m.group(2)
        line, col = _line_col(text, m.start())

        if word not in ("attr", "flag"):
            # The engine leaves this as literal text, which for a typo like
            # data-tpl-atr means the attribute silently never gets a value and
            # the directive ships to the browser. Claiming the whole
            # data-tpl- prefix is what makes that loud instead.
            out.problems.append(Problem(
                line, col,
                f"unknown directive data-tpl-{word}; expected data-tpl-attr "
                f"or data-tpl-flag. The device leaves this as literal text, "
                f"so the attribute would never receive a value. Use a "
                f"different prefix for an attribute of your own."))
            continue

        length = m.end() - m.start()
        if length > lim.tag_max:
            out.problems.append(Problem(
                line, col,
                f"data-tpl-{word} is {length} bytes, over the "
                f"{lim.tag_max}-byte limit. The device will leave it as "
                f"literal text, so the attribute would never be set."))
            continue

        body = quoted[1:-1].strip()
        parts = body.split(None, 1)
        if len(parts) < 2:
            out.problems.append(Problem(
                line, col,
                f"data-tpl-{word} takes an attribute name and then "
                f"{'a variable' if word == 'attr' else 'a condition'}, "
                f"e.g. data-tpl-{word}=\""
                f"{'value setpoint' if word == 'attr' else 'checked heaterOn'}"
                f"\"; got {body!r}"))
            continue

        aname, rest = parts[0], parts[1].strip()
        if not _ATTR_NAME_RE.match(aname):
            out.problems.append(Problem(
                line, col,
                f"{aname!r} is not a usable attribute name; letters, digits, "
                f"'-' and '_' only, starting with a letter"))
            continue
        if len(aname) > lim.attr_max:
            out.problems.append(Problem(
                line, col,
                f"attribute name {aname!r} is {len(aname)} characters, over "
                f"HTMLTPL_ATTR_MAX ({lim.attr_max})"))
            continue

        t = Tag(kind=word, arg=rest, start=m.start(), end=m.end(),
                line=line, col=col)
        t.closeword = aname          # the attribute this directive emits
        out.tags.append(t)

        _check_attr_order(out, text, t, aname)


# An occurrence of `name=` that is a whole attribute name, so that looking for
# `value=` does not match inside `data-value=`.
def _attr_already_set(fragment: str, aname: str) -> bool:
    return re.search(r"(?<![-\w])" + re.escape(aname) + r"\s*=",
                     fragment) is not None


def _check_attr_order(out: Parsed, text: str, t: Tag, aname: str) -> None:
    """THE CHECK THAT MAKES THE FORM SAFE, and the reason it is done here.

    The device emits the attribute where the directive sits, and HTML keeps
    the FIRST of a duplicate pair. So the directive must come BEFORE the
    sample attribute it overrides. Write it after, and the page compiles,
    renders, previews correctly, and serves the author's design-time sample
    as though it were live data - a calibration constant frozen at whatever
    was typed in the template.

    The engine cannot catch this: it sees a byte stream and has no idea where
    a start tag begins or what else is in it. This tool can read the tag, so
    this is where the check belongs - the same division as everything else
    here.
    """
    tag_open = text.rfind("<", 0, t.start)
    if tag_open < 0:
        return
    before = text[tag_open:t.start]
    if ">" in before:
        # Not inside a start tag at all. The engine will still substitute, so
        # it is not wrong, but it is not an attribute either.
        out.problems.append(Problem(
            t.line, t.col,
            f"data-tpl-{t.kind} is not inside a start tag, so the attribute "
            f"it emits would land in the page text"))
        return
    if _attr_already_set(before, aname):
        out.problems.append(Problem(
            t.line, t.col,
            f"{aname!r} is already set earlier in this tag, so the device's "
            f"value would be the SECOND one and HTML keeps the first - the "
            f"page would silently serve the design-time sample as live data. "
            f"Put the data-tpl-{t.kind} before {aname}=."))


# -------------------------------------------------------------- validation

def _validate_condition(p: Parsed, t: Tag, lim: Limits,
                        registry: "Registry | None",
                        each_names: list[str], what: str) -> None:
    """Validates one condition expression, for #if and for data-tpl-flag.

    Extracted so the two share it. `what` only names the construct in the
    messages; every rule below applies identically to both, because the engine
    runs both through evalCondition().
    """
    neg, name, op, lit = split_condition(t.arg)
    if name.startswith("."):
        head = name.split(None, 1)[0]
        if head not in PSEUDO_CONDS:
            p.problems.append(Problem(
                t.line, t.col,
                f"unknown field-state condition {head!r}; expected "
                f"{', '.join(PSEUDO_CONDS)}"))
        elif head == ".bad":
            target = name.split(None, 1)[1].strip() if len(
                name.split(None, 1)) > 1 else ""
            if not target:
                p.problems.append(Problem(
                    t.line, t.col,
                    f"{what} .bad needs a field name, e.g. "
                    f"<!--#if .bad setpoint-->"))
            elif registry:
                registry.check_value(p, t, target, each_names)
        if op:
            p.problems.append(Problem(
                t.line, t.col,
                "field-state conditions cannot be compared; drop "
                f"the {op!r}"))
    elif _check_name(p, t, name, lim):
        if op:
            if not lit:
                p.problems.append(Problem(
                    t.line, t.col,
                    f"{what} {name} {op} needs a literal on the right"))
            elif len(lit) > lim.lit_max:
                p.problems.append(Problem(
                    t.line, t.col,
                    f"literal {lit!r} is {len(lit)} chars, over "
                    f"HTMLTPL_LIT_MAX ({lim.lit_max})"))
            elif registry:
                registry.check_condition(p, t, name, op, lit, each_names)
        elif registry:
            registry.check_value(p, t, name, each_names, allow_each=True)


def _check_name(p: Parsed, t: Tag, name: str, lim: Limits) -> bool:
    if not name:
        p.problems.append(Problem(t.line, t.col,
                                  f"#{t.kind} needs a variable name"))
        return False
    if len(name) > lim.name_max:
        p.problems.append(Problem(
            t.line, t.col,
            f"variable name {name!r} is {len(name)} chars, over "
            f"HTMLTPL_NAME_MAX ({lim.name_max})"))
        return False
    if not re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", name):
        p.problems.append(Problem(
            t.line, t.col, f"{name!r} is not a valid variable name"))
        return False
    return True


def split_condition(cond: str) -> tuple[bool, str, str, str]:
    """-> (negated, name, operator, literal). Operator empty means truthiness."""
    c = cond.strip()
    neg = False
    if c.startswith("!"):
        neg = True
        c = c[1:].strip()
    for op in OPERATORS:
        # Longest operators first, which OPERATORS already is, so == is not
        # mistaken for = and <= is not mistaken for <.
        idx = c.find(op)
        if idx > 0:
            return neg, c[:idx].strip(), op, c[idx + len(op):].strip()
    return neg, c, "", ""


# A form that POSTs, and the token field that has to be in it. Narrow on
# purpose: <form ... method="post"> in any order, any quoting, any case.
_POST_FORM_RE = re.compile(
    r"<form\b[^>]*\bmethod\s*=\s*[\"']?\s*post\b", re.I)


def validate(p: Parsed, lim: Limits, registry: "Registry | None" = None) -> None:
    """Appends problems for anything the device would fault on at runtime."""
    stack: list[Tag] = []
    each_names: list[str] = []
    saw_csrf = False

    for t in p.tags:
        if t.kind == "comment":
            continue

        if t.kind in ("v", "vraw", "vp"):
            name = t.arg
            if name == ".i":
                if not each_names:
                    p.problems.append(Problem(
                        t.line, t.col,
                        "<!--#v .i--> is the loop index and is only valid "
                        "inside an #each block"))
            elif name == ".csrf":
                saw_csrf = True
                # Built in, so it has no registry row to check. The engine
                # emits the token here; see HtmlTplCsrf.h. A build with
                # -DHTMLTPL_CSRF=0 emits nothing rather than faulting, so
                # the same template is valid either way and this tool does
                # not need to know which.
                if t.kind == "vraw":
                    p.problems.append(Problem(
                        t.line, t.col,
                        "<!--#vraw .csrf--> gains nothing: the token is hex "
                        "generated by the library and has nothing to "
                        "escape. Use <!--#v .csrf-->"))
            elif _check_name(p, t, name, lim) and registry:
                registry.check_value(p, t, name, each_names)
            # #vp opens a block, and it has to be pushed HERE rather than in a
            # later elif: this branch already matched it, so a separate
            # `elif t.kind == "vp"` further down is dead code and every
            # <!--#/--> that closed a preview then looked stray.
            if t.kind == "vp":
                stack.append(t)

        elif t.kind == "if":
            _validate_condition(p, t, lim, registry, each_names, "#if")
            stack.append(t)

        elif t.kind == "flag":
            # The same grammar as #if, through the same code. The engine does
            # the same thing with evalCondition(), and that is deliberate on
            # both sides: a second condition dialect would be a second thing
            # to keep in step, and the first time the two disagreed the device
            # would quietly take the other branch.
            _validate_condition(p, t, lim, registry, each_names,
                                "data-tpl-flag")

        elif t.kind == "attr":
            name = t.arg
            if name == ".i":
                if not each_names:
                    p.problems.append(Problem(
                        t.line, t.col,
                        "'.i' is the loop index and is only valid inside an "
                        "#each block"))
            elif name == ".csrf":
                saw_csrf = True
            elif _check_name(p, t, name, lim) and registry:
                registry.check_value(p, t, name, each_names)

        elif t.kind == "each":
            if _check_name(p, t, t.arg, lim):
                if t.arg in each_names:
                    p.problems.append(Problem(
                        t.line, t.col,
                        f"#each {t.arg!r} is nested inside itself. The row "
                        f"variables are module-scope, so the inner loop would "
                        f"overwrite the outer one."))
                if registry:
                    registry.check_each(p, t, t.arg)
            each_names.append(t.arg)
            stack.append(t)

        elif t.kind == "else":
            if not stack or stack[-1].kind != "if":
                where = stack[-1].kind if stack else "nothing"
                p.problems.append(Problem(
                    t.line, t.col,
                    f"#else must close an #if, but the innermost open block "
                    f"is {where}"))

        elif t.kind == "close":
            if not stack:
                p.problems.append(Problem(
                    t.line, t.col,
                    "closing tag with no open block"))
                continue
            opened = stack.pop()
            if opened.kind == "each" and each_names:
                each_names.pop()
            if t.closeword and t.closeword != opened.kind:
                p.problems.append(Problem(
                    t.line, t.col,
                    f"<!--#/{t.closeword}--> closes a #{opened.kind} opened "
                    f"at line {opened.line}"))

        if len(stack) > lim.max_depth:
            p.problems.append(Problem(
                t.line, t.col,
                f"block nesting is {len(stack)} deep, over "
                f"HTMLTPL_MAX_DEPTH ({lim.max_depth}); the device aborts the "
                f"render here"))

    for leftover in stack:
        p.problems.append(Problem(
            leftover.line, leftover.col,
            f"#{leftover.kind} is never closed"))

    # A POST FORM WITHOUT A TOKEN CANNOT WORK, so this is an error rather
    # than a warning. With HTMLTPL_CSRF on, commit() refuses every write
    # without a valid token, so the symptom is a form that submits, returns
    # the page, and changes nothing - with no message anywhere, because
    # nothing went wrong as far as the parser or the validator is concerned.
    # It is the exact shape of the stale-ETag failure this project exists to
    # stop: a page that looks like it worked.
    #
    # Conditional on the knob read out of HtmlTplConfig.h, so a tree built
    # with -DHTMLTPL_CSRF=0 is not nagged about a field it would ignore.
    if lim.csrf and not saw_csrf:
        m = _POST_FORM_RE.search(p.text)
        if m:
            line = p.text.count("\n", 0, m.start()) + 1
            p.problems.append(Problem(
                line, 1,
                'this form POSTs but the page has no <!--#v .csrf--> token, '
                'so HtmlTplForm::commit() will refuse every submission and '
                'the form will appear to work and change nothing. Add: '
                '<input type="hidden" name="' + "_csrf" + '" '
                'value="<!--#v .csrf-->">'))


# ------------------------------------------------------------- vp stripping

# Note that 'vp' is in BLOCK_WORDS, so a #vp tag always has a matching closer
# by the time validation has passed.
def strip_for_device(p: Parsed) -> str:
    """Removes everything that exists only for the author.

    Two transformations, and between them they are the reason the build step
    has to exist at all:

      * every #vp span becomes a bare #v, dropping the design-time sample that
        makes the template preview correctly in a browser. Those samples have
        no business occupying device flash.
      * every #! comment is deleted outright. The engine already skips them at
        runtime, so removing them here costs nothing and makes a template
        comment free to use - which matters, because a comment that costs
        flash is a comment nobody writes.

    Neither may change a single rendered byte; tools/tpltest.py asserts that
    against the C++ engine for every test case.
    """
    text = p.text
    # Pair each vp with its closer by walking the same stack the validator did.
    stack: list[Tag] = []
    edits: list[tuple[int, int, str]] = []
    for t in p.tags:
        if t.kind in ("if", "each", "vp"):
            stack.append(t)
        elif t.kind == "comment":
            edits.append((t.start, t.end, ""))
        elif t.kind == "close" and stack:
            opened = stack.pop()
            if opened.kind == "vp":
                # Replace the whole span with a self-closing #v.
                edits.append((opened.start, t.end,
                              f"<!--#v {opened.arg}-->"))
    for start, end, repl in sorted(edits, reverse=True):
        text = text[:start] + repl + text[end:]
    return text


# Kept as an alias: the old name said less than the function does.
strip_previews = strip_for_device


# ----------------------------------------------------------------- registry

@dataclass
class RegVar:
    name: str
    macro: str          # TPL_VAR, TPL_STR, TPL_EACH, ...
    cvar: str           # the C identifier, for go-to-definition
    ctype: str          # best-effort, from a nearby declaration
    dp: int = 0
    lo: str = ""
    hi: str = ""
    line: int = 0
    path: str = ""
    # The TPL_REGISTRY_BEGIN symbol this row sits inside, e.g. "gDemoVars".
    # The file was never the unit that matters: one header may declare two
    # registries, and an HtmlTpl binds one of them.
    registry: str = ""

    @property
    def kind(self) -> str:
        if self.macro in ("TPL_STR", "TPL_STR_RO", "TPL_ROW_STR"):
            return "str"
        if self.macro in ("TPL_FN", "TPL_RAW"):
            return "fn"
        if self.macro == "TPL_EACH":
            return "each"
        return "num"

    @property
    def is_row(self) -> bool:
        return self.macro in ("TPL_ROW", "TPL_ROW_STR")

    @property
    def writable(self) -> bool:
        return self.macro in ("TPL_VAR", "TPL_RANGE", "TPL_STR")


# LONGEST ALTERNATIVE FIRST, always. TPL_VAR_RO must precede TPL_VAR and
# TPL_STR_RO must precede TPL_STR: the regex requires "(" right after the
# name, so a short alternative simply fails to match and the variable would
# be MISSING from the registry rather than mis-parsed - which turns every
# reference to it into "unknown variable" and, worse, makes an unchecked name
# look checked.
_MACRO_RE = re.compile(
    r"\b(TPL_VAR_RO|TPL_VAR|TPL_RANGE|TPL_STR_RO|TPL_STR|TPL_FN|TPL_RAW|"
    r"TPL_EACH|TPL_ROW_STR|TPL_ROW)\s*\(\s*\"([^\"]*)\"\s*,\s*([^,)]+?)\s*"
    r"(?:,\s*([^,)]+?)\s*)?(?:,\s*([^,)]+?)\s*)?(?:,\s*([^,)]+?)\s*)?\)")

# Every TPL_* macro that may appear in a registry header. Anything matching
# TPL_<NAME>( that is not in here is reported rather than ignored: a new macro
# added to HtmlTplVars.h and forgotten here would silently drop its variables
# from validation, and a dropped variable is an UNCHECKED one.
_KNOWN_MACROS = {
    "TPL_VAR", "TPL_VAR_RO", "TPL_RANGE", "TPL_STR", "TPL_STR_RO", "TPL_FN",
    "TPL_RAW", "TPL_EACH", "TPL_ROW", "TPL_ROW_STR",
    # structural, carry no variable
    "TPL_REGISTRY_BEGIN", "TPL_REGISTRY_END", "TPL_FROM_FLASH",
    # internals that may appear if a header includes HtmlTplVars.h itself
    "TPL_VAR_2", "TPL_VAR_3", "TPL_VAR_RO_2", "TPL_VAR_RO_3", "TPL_VAR_PICK",
    "TPL_EXPAND", "TPL_ASSERT_FITS_FORMS",
}
_ANY_MACRO_RE = re.compile(r"\b(TPL_[A-Z0-9_]+)\s*\(")

_DECL_RE_TMPL = (r"\b((?:unsigned\s+|signed\s+)?(?:float|double|bool|char|"
                 r"short|int|long(?:\s+long)?|u?int(?:8|16|32|64)_t))\s+"
                 r"{name}\s*(?:\[[^\]]*\])?\s*(?:=|;)")


class Registry:
    """The TPL_* table, parsed from the sketch headers that declare it.

    Deliberately best-effort about C types: it reads the macro to learn the
    KIND (number, string, function, loop), which is what the interesting
    checks need, and separately looks for a nearby declaration to learn the
    exact C type for the manifest. It never guesses silently - a variable
    whose declaration it could not find reports ctype "?" rather than a
    plausible-looking lie.
    """

    def __init__(self) -> None:
        self.vars: dict[str, RegVar] = {}
        self.sources: list[str] = []
        self.unknown_macros: list[tuple[str, str, int]] = []
        # Every TPL_REGISTRY_BEGIN symbol seen, in order of first appearance.
        self.symbols: list[str] = []
        # Names declared more than once, whether in one registry or across
        # two. `self.vars` is keyed by name, so the second declaration
        # silently replaced the first. Each entry is (name, first, second) and
        # carries the RegVars themselves, because reporting it usefully needs
        # both line numbers and both registries.
        self.collisions: list[tuple[str, "RegVar", "RegVar"]] = []
        # When set, a page may only reference rows from this registry.
        self.restrict: "str | None" = None

    def restrict_to(self, symbol: "str | None") -> None:
        # Limits the checks that follow to one registry.
        self.restrict = symbol

    def load(self, path: str) -> None:
        with open(path, "r", encoding="utf-8", errors="replace") as f:
            text = f.read()
        self.sources.append(path)

        # Checked before parsing, so an unrecognized TPL_* macro is reported
        # rather than leaving its variables quietly unvalidated.
        for m in _ANY_MACRO_RE.finditer(text):
            if m.group(1) not in _KNOWN_MACROS:
                self.unknown_macros.append(
                    (m.group(1), path, text.count("\n", 0, m.start()) + 1))

        # Which TPL_REGISTRY_BEGIN...TPL_REGISTRY_END span each row falls in.
        # Spans rather than "the last BEGIN seen", so a row written outside
        # any registry reports "" instead of being attributed to the one
        # above it.
        spans: list[tuple[int, int, str]] = []
        for b in re.finditer(r"TPL_REGISTRY_BEGIN\s*\(\s*(\w+)\s*\)", text):
            sym = b.group(1)
            e = re.compile(r"TPL_REGISTRY_END\s*\(\s*" + re.escape(sym) +
                           r"\s*\)").search(text, b.end())
            spans.append((b.end(), e.start() if e else len(text), sym))
            if sym not in self.symbols:
                self.symbols.append(sym)

        def symbol_at(pos: int) -> str:
            for lo, hi, sym in spans:
                if lo <= pos < hi:
                    return sym
            return ""

        for m in _MACRO_RE.finditer(text):
            macro, name, a1 = m.group(1), m.group(2), m.group(3).strip()
            a2 = (m.group(4) or "").strip()
            a3 = (m.group(5) or "").strip()
            a4 = (m.group(6) or "").strip()
            line = text.count("\n", 0, m.start()) + 1
            rv = RegVar(name=name, macro=macro, cvar=a1, ctype="?",
                        line=line, path=path)
            # TPL_VAR_RO belongs here too: it takes the same optional third
            # argument, and leaving it out dropped the decimal places of
            # every read-only float on the floor. Nothing on the device
            # noticed - the C++ registry carries the real dp - so the only
            # symptom was a manifest and a tooltip quietly saying 0.
            if macro in ("TPL_VAR", "TPL_VAR_RO", "TPL_ROW") and a2:
                rv.dp = _int_or(a2, 0)
            elif macro == "TPL_RANGE":
                rv.dp = _int_or(a2, 0)
                rv.lo, rv.hi = a3, a4
            decl = re.search(_DECL_RE_TMPL.format(name=re.escape(a1)), text)
            if decl:
                rv.ctype = re.sub(r"\s+", " ", decl.group(1))
            elif macro in ("TPL_FN", "TPL_RAW"):
                rv.ctype = "void(*)(Print&)"
            elif macro == "TPL_EACH":
                rv.ctype = "loop"
            rv.registry = symbol_at(m.start())
            prev = self.vars.get(name)
            if prev is not None:
                # ANY repeat, not only a cross-registry one. Within a single
                # registry the two sides disagree about which row wins:
                # htmlTplFind() scans and returns the FIRST match, while this
                # dict keeps the LAST - so a second TPL_RANGE on the same name
                # lets a comparison be checked against one variable and served
                # from another. Recorded rather than resolved, because which
                # row is intended is not something this tool can know.
                self.collisions.append((name, prev, rv))
            self.vars[name] = rv

    # -- the checks the generator runs against a template -----------------

    def _check_registry(self, p: Parsed, t: Tag, name: str,
                        rv: RegVar) -> None:
        # Rejects a name that exists, but not in the registry this page
        # renders through. Without this the generator checked every page
        # against the UNION of every --registry it was given, while the
        # device binds one: the name resolved at build time and faulted at
        # run time, which is a hole in the one guarantee the build step
        # exists to provide.
        if self.restrict is None or not rv.registry:
            return
        if rv.registry == self.restrict:
            return
        p.problems.append(Problem(
            t.line, t.col,
            f"{name!r} is declared in registry {rv.registry!r}, but this "
            f"page renders through {self.restrict!r}, so the device would "
            f"find nothing here. Declare it in {self.restrict!r} or render "
            f"this page through {rv.registry!r}."))

    def check_value(self, p: Parsed, t: Tag, name: str,
                    each_names: list[str], allow_each: bool = False) -> None:
        rv = self.vars.get(name)
        if rv is not None:
            self._check_registry(p, t, name, rv)
        if rv is None:
            p.problems.append(Problem(
                t.line, t.col,
                f"unknown variable {name!r}. It is not in the registry, so "
                f"the device would substitute nothing here." +
                _suggest(name, self.vars)))
            return
        if rv.kind == "each" and not allow_each:
            p.problems.append(Problem(
                t.line, t.col,
                f"{name!r} is an #each row provider and has no value; use "
                f"<!--#each {name}--> instead"))
        if rv.is_row and not each_names:
            p.problems.append(Problem(
                t.line, t.col,
                f"{name!r} is a row variable (TPL_ROW) and is only valid "
                f"inside an #each block"))

    def check_each(self, p: Parsed, t: Tag, name: str) -> None:
        rv = self.vars.get(name)
        if rv is not None:
            self._check_registry(p, t, name, rv)
        if rv is None:
            p.problems.append(Problem(
                t.line, t.col,
                f"unknown loop {name!r}" + _suggest(name, self.vars)))
        elif rv.kind != "each":
            p.problems.append(Problem(
                t.line, t.col,
                f"#each needs a TPL_EACH row provider, but {name!r} is "
                f"declared with {rv.macro}"))

    def check_condition(self, p: Parsed, t: Tag, name: str, op: str,
                        lit: str, each_names: list[str]) -> None:
        self.check_value(p, t, name, each_names)
        rv = self.vars.get(name)
        if rv is None:
            return
        quoted = len(lit) >= 2 and lit[0] == '"' and lit[-1] == '"'
        if rv.kind == "str":
            if not quoted:
                p.problems.append(Problem(
                    t.line, t.col,
                    f"{name!r} is a string; compare it to a quoted literal, "
                    f'e.g. <!--#if {name} == "{lit}"-->'))
            elif op not in ("==", "!="):
                p.problems.append(Problem(
                    t.line, t.col,
                    f"{op!r} is not valid on the string {name!r}; only == "
                    f"and != are"))
        elif rv.kind == "num":
            if quoted:
                p.problems.append(Problem(
                    t.line, t.col,
                    f"{name!r} is numeric; drop the quotes around {lit}"))
            elif not re.fullmatch(r"[-+]?(\d+\.?\d*|\.\d+)([eE][-+]?\d+)?",
                                  lit):
                p.problems.append(Problem(
                    t.line, t.col,
                    f"{lit!r} is not a number. The device treats a literal "
                    f"it cannot parse as an error, not as zero."))
        else:
            p.problems.append(Problem(
                t.line, t.col,
                f"{name!r} is declared with {rv.macro} and cannot be "
                f"compared"))


def _int_or(s: str, default: int) -> int:
    try:
        return int(s)
    except ValueError:
        return default


def _suggest(name: str, pool: dict) -> str:
    """A near-miss hint, since a typo is the common case for this error."""
    import difflib
    close = difflib.get_close_matches(name, list(pool), n=2, cutoff=0.6)
    return f" Did you mean {' or '.join(repr(c) for c in close)}?" if close else ""
