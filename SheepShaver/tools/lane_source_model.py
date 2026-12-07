#!/usr/bin/env python3
"""lane_source_model.py -- a deliberately small structural model of a C++ file.

WHY THIS EXISTS, AND WHAT IT REFUSES TO CLAIM
---------------------------------------------
`lane-visibility-audit.py` used to TRUST a hand-written `hosted_by` field to say
where an instrument is called from.  Two of those declarations were wrong and the
audit stayed green through both (#1151, 2026-09-02/03).  A declaration the tool
believes is not a check.  So hosting is now DERIVED from the source, and the
declaration is compared against the derivation.

This module is that derivation.  It is NOT a C++ parser and never pretends to be:
it strips comments/strings, tracks brace nesting, and attributes every
`identifier(` call site to the innermost enclosing function-shaped brace frame.
That is sound for the thing we need (which lexical region is this call in?) and
unsound for anything involving templates, overloads, macros that hide braces,
function pointers, or virtual dispatch.  Every such limit is surfaced to the
caller as an explicit UNVERIFIED reason rather than being silently resolved --
the audit prints them on every run.

Hard failures (raise SourceModelError) rather than degrading silently:
  * unbalanced braces at end of file
  * an unterminated block comment or string literal
  * a raw string literal (not modelled)
"""

import re


class SourceModelError(Exception):
    pass


CONTROL_KEYWORDS = {
    "if", "for", "while", "switch", "catch", "do", "else", "return", "sizeof",
    "alignof", "decltype", "typeid", "noexcept", "static_assert",
}

# Identifiers that appear as `name(` but are casts/keywords/CPP noise, never a
# call to a function whose lane we could resolve.
NON_CALL_IDENTS = CONTROL_KEYWORDS | {
    "static_cast", "reinterpret_cast", "const_cast", "dynamic_cast",
    "int", "unsigned", "signed", "char", "short", "long", "float", "double",
    "bool", "void", "size_t", "ssize_t", "intptr_t", "uintptr_t", "ptrdiff_t",
    "uint8", "uint16", "uint32", "uint64", "int8", "int16", "int32", "int64",
    "uint8_t", "uint16_t", "uint32_t", "uint64_t",
    "int8_t", "int16_t", "int32_t", "int64_t",
    "and", "or", "not", "new", "delete", "throw", "case", "goto",
}


# --------------------------------------------------------------------------
# 1. lexical strip
# --------------------------------------------------------------------------

def _at_line_start(text, i):
    """True when only whitespace separates `i` from the start of its line."""
    k = i - 1
    while k >= 0 and text[k] in " \t":
        k -= 1
    return k < 0 or text[k] == "\n"


def strip_noncode(text):
    """Replace comment, string-literal and preprocessor bytes with spaces.

    Offsets and newlines are preserved so line numbers stay exact.  Raises
    rather than guessing on constructs it does not model.

    Preprocessor directives are blanked because `#if defined(X)` otherwise
    parses as a function-shaped declarator named `defined`, and a `#define`
    with an unbalanced brace would corrupt the whole scope tree.  The
    consequence is that `#if 0` blocks are modelled as LIVE CODE -- an
    instrument inside one would be reported as present when the compiler drops
    it.  That is a known, deliberate over-approximation: it can only make the
    audit demand more, never less.
    """
    out = list(text)
    n = len(text)
    i = 0
    while i < n:
        c = text[i]
        if c == "#" and _at_line_start(text, i):
            j = i
            end = n
            while j < n:
                nl = text.find("\n", j)
                if nl < 0:
                    end = n
                    break
                if text[nl - 1:nl] == "\\":     # line continuation
                    j = nl + 1
                    continue
                end = nl
                break
            for k in range(i, end):
                if out[k] != "\n":
                    out[k] = " "
            i = end
        elif c == "/" and i + 1 < n and text[i + 1] == "/":
            j = text.find("\n", i)
            j = n if j < 0 else j
            for k in range(i, j):
                out[k] = " "
            i = j
        elif c == "/" and i + 1 < n and text[i + 1] == "*":
            j = text.find("*/", i + 2)
            if j < 0:
                raise SourceModelError("unterminated /* block comment at offset %d" % i)
            for k in range(i, j + 2):
                if out[k] != "\n":
                    out[k] = " "
            i = j + 2
        elif c in "\"'":
            # Reject raw strings: R"delim( ... )delim" is not modelled.
            if c == '"' and i > 0 and text[i - 1] == "R" and (
                    i < 2 or not (text[i - 2].isalnum() or text[i - 2] == "_")):
                raise SourceModelError(
                    "raw string literal at offset %d is not modelled -- the "
                    "structural model would mis-parse it; teach strip_noncode() "
                    "about R\"...\" before trusting this audit again" % i)
            quote = c
            j = i + 1
            while j < n:
                if text[j] == "\\":
                    j += 2
                    continue
                if text[j] == quote:
                    break
                if text[j] == "\n" and quote == "'":
                    # A lone apostrophe in a stripped-away context should never
                    # reach here; if it does the model is off.
                    raise SourceModelError(
                        "unterminated character literal at offset %d" % i)
                j += 1
            if j >= n:
                raise SourceModelError("unterminated %s literal at offset %d" % (quote, i))
            for k in range(i, j + 1):
                if out[k] != "\n":
                    out[k] = " "
            i = j + 1
        else:
            i += 1
    return "".join(out)


def strip_comments(text):
    """Blank COMMENT bytes only, preserving string literals and offsets.

    `strip_noncode` blanks strings too, which is right for scope/call parsing and
    wrong for "is this literal referenced in real code, or only in a comment?".
    That question is load-bearing: a declared env gate that appears ONLY inside a
    comment is unarmable, and NS_VM_PAGE_CENSUS_TOUCH was exactly that.

    Preprocessor lines are KEPT here (unlike strip_noncode) -- a gate name may be
    introduced by a #define, and dropping those would make the reference check
    fail on code that is in fact present.  Raises on the same unmodelled
    constructs strip_noncode rejects, so the two views cannot disagree about what
    is parseable.
    """
    out = list(text)
    n = len(text)
    i = 0
    while i < n:
        c = text[i]
        if c == "/" and i + 1 < n and text[i + 1] == "/":
            j = text.find("\n", i)
            j = n if j < 0 else j
            for k in range(i, j):
                out[k] = " "
            i = j
        elif c == "/" and i + 1 < n and text[i + 1] == "*":
            j = text.find("*/", i + 2)
            if j < 0:
                raise SourceModelError("unterminated /* block comment at offset %d" % i)
            for k in range(i, j + 2):
                if out[k] != "\n":
                    out[k] = " "
            i = j + 2
        elif c in "\"'":
            if c == '"' and i > 0 and text[i - 1] == "R" and (
                    i < 2 or not (text[i - 2].isalnum() or text[i - 2] == "_")):
                raise SourceModelError(
                    "raw string literal at offset %d is not modelled" % i)
            quote = c
            j = i + 1
            while j < n:
                if text[j] == "\\":
                    j += 2
                    continue
                if text[j] == quote:
                    break
                j += 1
            if j >= n:
                raise SourceModelError(
                    "unterminated %s literal at offset %d" % (quote, i))
            i = j + 1
        else:
            i += 1
    return "".join(out)


def line_index(text):
    """offsets of the start of each line; use bisect to map offset -> line no."""
    starts = [0]
    for m in re.finditer(r"\n", text):
        starts.append(m.end())
    return starts


# --------------------------------------------------------------------------
# 2. brace scopes
# --------------------------------------------------------------------------

DECL_NAME_RE = re.compile(r"([A-Za-z_~][A-Za-z0-9_]*(?:\s*::\s*[A-Za-z_~][A-Za-z0-9_]*)*)\s*$")
CONTAINER_RE = re.compile(r"\b(struct|class|union|enum|namespace)\b")
TRAILING_RETURN_RE = re.compile(r"(?<=\))\s*->\s*[A-Za-z_][A-Za-z0-9_:<>\s\*&]*$")
TRAILING_ATTR_RE = re.compile(r"(?<=\))\s*(?:__attribute__\s*\(\([^()]*\)\)\s*)+$")


class Scope(object):
    __slots__ = ("kind", "name", "start", "end", "parent", "decl", "decl_start")

    def __init__(self, kind, name, start, parent, decl, decl_start=None):
        self.kind = kind        # 'function' | 'container' | 'block'
        self.name = name
        self.start = start      # offset of the '{'
        # offset where the declarator begins (previous ';'/'{'/'}').  The
        # audit needs the FULL span, not the truncated `decl` text, to tell a
        # definition's own name from a call to it -- a 200-char parameter list
        # otherwise pushed the definition outside a fixed-size window and the
        # definition was misread as a file-scope call.
        self.decl_start = start if decl_start is None else decl_start
        self.end = None         # offset of the matching '}'
        self.parent = parent
        self.decl = decl

    def __repr__(self):
        return "<Scope %s %r %d-%s>" % (self.kind, self.name, self.start, self.end)


def _classify(decl):
    """Classify the text preceding a '{'.  Returns (kind, name)."""
    d = decl.strip()
    if not d:
        return ("block", None)
    # Constructor member-init lists: `Foo::Foo(a) : x(1), y(2) {`
    m = re.search(r"\)\s*:\s*[^)]*$", d)
    if m:
        d = d[:m.start() + 1]
    if d.endswith("="):
        return ("block", None)
    # A trailing return type and GNU attributes follow the parameter list, so
    # the last ')' would otherwise be the attribute's and its "name" would be
    # `__attribute__` (#2927 WP5 C1: `[...](args) __attribute__((noinline,
    # cold)) -> bool {` lambdas inside execute()).  Strip them so the parameter
    # list decides: a lambda's `](` has no declarator name and stays a block;
    # `int f(x) __attribute__((cold)) {` still names f.
    d = TRAILING_RETURN_RE.sub("", d)
    d = TRAILING_ATTR_RE.sub("", d)
    last = d.rfind(")")
    if last < 0:
        if CONTAINER_RE.search(d):
            return ("container", (DECL_NAME_RE.search(d).group(1)
                                  if DECL_NAME_RE.search(d) else None))
        return ("block", None)
    # Anything after the last ')' that is an assignment means an initializer.
    tail = d[last + 1:]
    if "=" in tail:
        return ("block", None)
    # Walk back to the matching '('.
    depth = 0
    k = last
    while k >= 0:
        if d[k] == ")":
            depth += 1
        elif d[k] == "(":
            depth -= 1
            if depth == 0:
                break
        k -= 1
    if k < 0:
        return ("block", None)
    m = DECL_NAME_RE.search(d[:k])
    if not m:
        return ("block", None)
    name = re.sub(r"\s+", "", m.group(1))
    if name.split("::")[-1] in CONTROL_KEYWORDS:
        return ("block", None)
    if not d[:k].strip().replace(name, "").strip() and "::" not in name:
        # bare `name(...)` with no return type -- a call expression, not a defn.
        return ("block", None)
    return ("function", name)


def parse_scopes(code):
    """Return (root_children, all_scopes). `code` must be comment/string stripped."""
    stack = []
    all_scopes = []
    roots = []
    last_boundary = 0
    n = len(code)
    i = 0
    while i < n:
        c = code[i]
        if c == "{":
            decl = code[last_boundary:i]
            parent = stack[-1] if stack else None
            if parent is not None and parent.kind == "function":
                kind, name = ("block", None)
            else:
                kind, name = _classify(decl)
            sc = Scope(kind, name, i, parent, decl.strip()[-160:], last_boundary)
            all_scopes.append(sc)
            if parent is None:
                roots.append(sc)
            stack.append(sc)
            last_boundary = i + 1
        elif c == "}":
            if not stack:
                raise SourceModelError("unbalanced '}' at offset %d" % i)
            stack.pop().end = i
            last_boundary = i + 1
        elif c == ";":
            last_boundary = i + 1
        i += 1
    if stack:
        raise SourceModelError(
            "unbalanced '{' -- %d scope(s) never closed (innermost decl %r)"
            % (len(stack), stack[-1].decl))
    return roots, all_scopes


def enclosing_function(scopes_sorted, offset):
    """Innermost scope of kind 'function' containing `offset`, or None."""
    best = None
    for sc in scopes_sorted:
        if sc.start > offset:
            break
        if sc.end is not None and sc.end > offset and sc.kind == "function":
            if best is None or sc.start > best.start:
                best = sc
    return best


# --------------------------------------------------------------------------
# 3. call sites
# --------------------------------------------------------------------------

CALL_RE = re.compile(r"\b([A-Za-z_][A-Za-z0-9_]*)\s*\(")


def find_calls(code):
    """Yield (name, offset) for every call-shaped identifier in stripped code."""
    for m in CALL_RE.finditer(code):
        name = m.group(1)
        if name in NON_CALL_IDENTS:
            continue
        # `foo` preceded by `.`/`->`/`::` is a member call; keep the bare name
        # (we only ever compare against file-local free functions, and a member
        # call will simply not resolve to one).
        yield name, m.start(1)


# --------------------------------------------------------------------------
# 4. if-statement regions
# --------------------------------------------------------------------------

def _match_paren(code, open_idx):
    depth = 0
    i = open_idx
    n = len(code)
    while i < n:
        if code[i] == "(":
            depth += 1
        elif code[i] == ")":
            depth -= 1
            if depth == 0:
                return i
        i += 1
    raise SourceModelError("unbalanced '(' at offset %d" % open_idx)


def _controlled_region(code, cond_close):
    """Given the ')' of an if-condition, return (start, end) of the statement."""
    i = cond_close + 1
    n = len(code)
    while i < n and code[i].isspace():
        i += 1
    if i >= n:
        raise SourceModelError("if-statement runs off the end of the file")
    if code[i] == "{":
        depth = 0
        j = i
        while j < n:
            if code[j] == "{":
                depth += 1
            elif code[j] == "}":
                depth -= 1
                if depth == 0:
                    return (i, j + 1)
            j += 1
        raise SourceModelError("unbalanced '{' after if-condition at %d" % i)
    # single statement: to the next ';' at paren depth 0
    depth = 0
    j = i
    while j < n:
        if code[j] == "(":
            depth += 1
        elif code[j] == ")":
            depth -= 1
        elif code[j] == ";" and depth == 0:
            return (i, j + 1)
        j += 1
    raise SourceModelError("unterminated statement after if-condition at %d" % i)


IF_RE = re.compile(r"\bif\s*\(")


def find_if_regions(code, predicate):
    """[(cond_text, start, end)] for every `if` whose condition satisfies
    `predicate(cond_text, cond_open_offset)`."""
    out = []
    for m in IF_RE.finditer(code):
        open_idx = m.end() - 1
        close_idx = _match_paren(code, open_idx)
        cond = code[open_idx + 1:close_idx]
        if predicate(cond, open_idx):
            out.append((cond, ) + _controlled_region(code, close_idx))
    return out
