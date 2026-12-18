#!/usr/bin/env python3
"""Strip Rust `#[cfg(test)]` and `#[cfg(all(..., test, ...))]` items from source.

Outputs `path:lineno:line` for remaining production lines while preserving line
numbers. Unlike a naive regex that exits at the first `#[cfg(test)]`, this
skips only the annotated test item/module so production code following an
inline `#[cfg(test)]` helper continues to be scanned.
"""

from __future__ import annotations

import re
import sys

RAW_STR_RE = re.compile(r"(?:b|c)?r(#*)\"")
CFG_ALL_TEST_RE = re.compile(r"^#\[cfg\(all\((?:[^()]*,)?test(?:,[^()]*)?\)\)\]$")


def _mask_cfg_test_spans(src: str) -> str:
    n = len(src)
    tokens: list[tuple[str, int, int]] = []
    i = 0

    while i < n:
        c = src[i]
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

        if c in "{}();#[]":
            tokens.append((c, i, i + 1))
        i += 1

    buf = list(src)
    ti = 0
    nt = len(tokens)
    while ti < nt:
        tok, start_off, _ = tokens[ti]
        if tok == "#" and ti + 1 < nt and tokens[ti + 1][0] == "[":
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
            attr_compact = re.sub(r"\s+", "", src[start_off : tokens[tj][2]])
            if attr_compact == "#[cfg(test)]" or CFG_ALL_TEST_RE.match(attr_compact):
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

                depth = 0
                end_off = n
                while tk < nt:
                    t = tokens[tk][0]
                    if t == "{":
                        depth += 1
                    elif t == "}":
                        depth -= 1
                        if depth == 0:
                            end_off = tokens[tk][2]
                            tk += 1
                            break
                    elif t == ";" and depth == 0:
                        end_off = tokens[tk][2]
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
