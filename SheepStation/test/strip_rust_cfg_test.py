#!/usr/bin/env python3
"""Strip Rust `#[cfg(test)]` and `#[cfg(...)]` test-only items from source.

Outputs `path:lineno:line` for remaining production lines while preserving line
numbers. Unlike a naive regex that exits at the first `#[cfg(test)]`, this
skips only the annotated test item/field/statement so production code following
an inline `#[cfg(test)]` helper continues to be scanned.
"""

from __future__ import annotations

import re
import sys

RAW_STR_RE = re.compile(r"(?:b|c)?r(#*)\"")
IDENT_RE = re.compile(r"[A-Za-z_][A-Za-z0-9_]*")
MULTI_OPS = ("->", "=>", "<=", ">=", "<<", ">>", "==", "!=", "::")
DECL_KEYWORDS = frozenset(
    {
        "fn",
        "mod",
        "struct",
        "enum",
        "union",
        "trait",
        "impl",
        "type",
        "static",
        "const",
        "use",
        "macro_rules",
    }
)


def _split_top_level_commas(tokens: list[tuple[str, str, int, int]]) -> list[list[tuple[str, str, int, int]]]:
    parts: list[list[tuple[str, str, int, int]]] = []
    cur: list[tuple[str, str, int, int]] = []
    depth = 0
    for tok in tokens:
        t = tok[0]
        if t in ("(", "[", "{"):
            depth += 1
        elif t in (")", "]", "}"):
            depth = max(0, depth - 1)
        elif t == "," and depth == 0:
            parts.append(cur)
            cur = []
            continue
        cur.append(tok)
    if cur:
        parts.append(cur)
    return parts


def _cfg_expr_is_test_only(tokens: list[tuple[str, str, int, int]]) -> bool:
    if not tokens:
        return False
    if len(tokens) == 1:
        return tokens[0][0] == "word" and tokens[0][1] == "test"
    if (
        len(tokens) >= 4
        and tokens[0][0] == "word"
        and tokens[1][0] == "("
        and tokens[-1][0] == ")"
    ):
        op = tokens[0][1]
        inner = _split_top_level_commas(tokens[2:-1])
        if op == "all":
            return any(_cfg_expr_is_test_only(part) for part in inner)
        if op == "any":
            return bool(inner) and all(_cfg_expr_is_test_only(part) for part in inner)
    return False


def _is_test_only_cfg_attr(attr_tokens: list[tuple[str, str, int, int]]) -> bool:
    # Expect `#` `[` `cfg` `(` ... `)` `]`
    if (
        len(attr_tokens) >= 6
        and attr_tokens[0][0] == "#"
        and attr_tokens[1][0] == "["
        and attr_tokens[2][0] == "word"
        and attr_tokens[2][1] == "cfg"
        and attr_tokens[3][0] == "("
        and attr_tokens[-1][0] == "]"
        and attr_tokens[-2][0] == ")"
    ):
        return _cfg_expr_is_test_only(attr_tokens[4:-2])
    return False


def _tokenize(src: str) -> list[tuple[str, str, int, int]]:
    """Return (kind, text, start, end) tokens outside comments and literals."""
    n = len(src)
    tokens: list[tuple[str, str, int, int]] = []
    i = 0

    while i < n:
        c = src[i]
        if c.isspace():
            i += 1
            continue

        if c == "/" and i + 1 < n:
            nxt = src[i + 1]
            if nxt == "/":
                j = src.find("\n", i)
                i = n if j == -1 else j + 1
                continue
            if nxt == "*":
                depth = 1
                i += 2
                while i < n and depth > 0:
                    if src[i] == "/" and i + 1 < n and src[i + 1] == "*":
                        depth += 1
                        i += 2
                    elif src[i] == "*" and i + 1 < n and src[i + 1] == "/":
                        depth -= 1
                        i += 2
                    else:
                        i += 1
                continue

        if c in ("r", "b", "c"):
            m = RAW_STR_RE.match(src, i)
            if m:
                end_pat = '"' + m.group(1)
                j = src.find(end_pat, m.end())
                i = n if j == -1 else j + len(end_pat)
                continue

        if c == '"' or (c in ("b", "c") and i + 1 < n and src[i + 1] == '"'):
            if c != '"':
                i += 1
            i += 1
            while i < n:
                ch = src[i]
                if ch == "\\":
                    i += 2
                elif ch == '"':
                    i += 1
                    break
                else:
                    i += 1
            continue

        if c == "'" or (c == "b" and i + 1 < n and src[i + 1] == "'"):
            start = i
            if c == "b":
                i += 1
            if i + 2 < n and src[i + 1] == "\\":
                j = i + 3
                while j < n and src[j] != "'" and src[j] != "\n":
                    j += 1
                if j < n and src[j] == "'":
                    i = j + 1
                    continue
            elif i + 2 < n and src[i + 2] == "'" and src[i + 1] != "\n":
                i += 3
                continue
            i = start + 1
            continue

        matched_op = False
        for op in MULTI_OPS:
            if src.startswith(op, i):
                tokens.append((op, op, i, i + 2))
                i += 2
                matched_op = True
                break
        if matched_op:
            continue

        m = IDENT_RE.match(src, i)
        if m:
            tokens.append(("word", m.group(0), i, m.end()))
            i = m.end()
            continue

        if c in "{}()[]<>;:#,!":
            tokens.append((c, c, i, i + 1))
        i += 1

    return tokens


def _starts_declaration(tokens: list[tuple[str, str, int, int]], idx: int) -> bool:
    nt = len(tokens)
    k = idx
    while k < nt:
        kind, text, _, _ = tokens[k]
        if kind != "word":
            return False
        if text == "pub":
            k += 1
            if k < nt and tokens[k][0] == "(":
                pdepth = 0
                while k < nt:
                    if tokens[k][0] == "(":
                        pdepth += 1
                    elif tokens[k][0] == ")":
                        pdepth -= 1
                        if pdepth == 0:
                            k += 1
                            break
                    k += 1
            continue
        if text in ("async", "unsafe", "default"):
            k += 1
            continue
        if text == "extern":
            # ABI string literal (if any) was already skipped by the tokenizer.
            k += 1
            continue
        if text == "const":
            if (
                k + 1 < nt
                and tokens[k + 1][0] == "word"
                and tokens[k + 1][1] in ("fn", "unsafe", "extern")
            ):
                k += 1
                continue
            return True
        return text in DECL_KEYWORDS
    return False


def _mask_cfg_test_spans(src: str) -> str:
    n = len(src)
    tokens = _tokenize(src)
    buf = list(src)
    ti = 0
    nt = len(tokens)

    while ti < nt:
        kind, _, start_off, _ = tokens[ti]
        if kind == "#" and ti + 1 < nt and tokens[ti + 1][0] == "[":
            bdepth = 0
            tj = ti + 1
            while tj < nt:
                if tokens[tj][0] == "[":
                    bdepth += 1
                elif tokens[tj][0] == "]":
                    bdepth -= 1
                    if bdepth == 0:
                        break
                tj += 1
            if tj >= nt:
                break
            if _is_test_only_cfg_attr(tokens[ti : tj + 1]):
                tk = tj + 1
                while tk < nt and tokens[tk][0] == "#" and tk + 1 < nt and tokens[tk + 1][0] == "[":
                    bd = 0
                    tk += 1
                    while tk < nt:
                        if tokens[tk][0] == "[":
                            bd += 1
                        elif tokens[tk][0] == "]":
                            bd -= 1
                            if bd == 0:
                                break
                        tk += 1
                    tk += 1

                is_decl = _starts_declaration(tokens, tk)
                brace_depth = 0
                paren_depth = 0
                bracket_depth = 0
                angle_depth = 0
                saw_brace = False
                end_off = n

                while tk < nt:
                    t = tokens[tk][0]
                    if t == "{":
                        brace_depth += 1
                        saw_brace = True
                        angle_depth = 0
                    elif t == "}":
                        if brace_depth == 0:
                            # Enclosing scope `}` (e.g. final `#[cfg(test)]` field in struct/literal):
                            # leave the closing `}` intact for the parent block.
                            end_off = tokens[tk][2]
                            break
                        brace_depth -= 1
                        if brace_depth == 0 and saw_brace:
                            end_off = tokens[tk][3]
                            tk += 1
                            break
                    elif t == "(":
                        paren_depth += 1
                    elif t == ")":
                        paren_depth = max(0, paren_depth - 1)
                    elif t == "[":
                        bracket_depth += 1
                    elif t == "]":
                        bracket_depth = max(0, bracket_depth - 1)
                    elif not is_decl and brace_depth == 0 and paren_depth == 0 and bracket_depth == 0:
                        if t == "<":
                            angle_depth += 1
                        elif t == ">":
                            angle_depth = max(0, angle_depth - 1)
                        elif t == "," and angle_depth == 0:
                            end_off = tokens[tk][3]
                            tk += 1
                            break
                        elif t == ";":
                            end_off = tokens[tk][3]
                            tk += 1
                            break
                    elif is_decl and t == ";" and brace_depth == 0 and paren_depth == 0 and bracket_depth == 0:
                        end_off = tokens[tk][3]
                        tk += 1
                        break
                    tk += 1

                for idx in range(start_off, end_off):
                    if buf[idx] != "\n":
                        buf[idx] = " "
                ti = tk
                continue
        ti += 1

    return "".join(buf)


def strip_file_lines(path: str) -> list[str]:
    with open(path, "r", encoding="utf-8") as fh:
        src = fh.read()
    masked = _mask_cfg_test_spans(src)
    return [f"{path}:{lineno}:{line}" for lineno, line in enumerate(masked.splitlines(), start=1)]


def main(argv: list[str]) -> int:
    for path in argv[1:]:
        for entry in strip_file_lines(path):
            print(entry)
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
