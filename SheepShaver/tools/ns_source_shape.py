"""Shared harness for SOURCE-SHAPE (structural) tests -- #1307 item 1.

WHAT A GREEN RESULT FROM A SOURCE-SHAPE TEST CERTIFIES
------------------------------------------------------
Exactly one thing: **the named seam is still present in the source text.**
It catches an accidental deletion, an accidental duplication, and a
re-ordering of two seams within a function body. That is a real guard and
the reason these tests are kept rather than deleted.

WHAT IT DOES *NOT* CERTIFY
--------------------------
* that the seam is ever executed -- a seam wrapped in `if (false)` passes;
* that it is reached on any boot arm (ROM x VM on/off x medium);
* that it produces a correct value, or any value at all;
* that the mechanism it belongs to works.

A source-shape PASS is therefore **never** evidence for a pillar, a boot
claim, or a mechanism. `SheepShaver/Makefile`'s `test-all-offline` tier
prints these separately for that reason; see `docs/DIAGNOSTICS.md`,
"Source-shape (structural) tests".

WHY MATCHING IS WHITESPACE-NORMALISED
-------------------------------------
The pre-#1307 form of these tests matched raw substrings that carried
embedded tabs and newlines (for example
`"c5_payload_observer ||\\n\\t\\t\\t\\t\\t                        ledger_exact_block"`).
Such an assertion fails on a semantically identical reformat -- a red that
says nothing about the seam, only about the indenter. Every needle and
haystack here is put through `normalize()` first, which collapses
whitespace runs and drops whitespace that is not between two word
characters. The guard still fires when the seam is deleted; it no longer
fires when the seam is merely re-indented or re-wrapped.

ACCEPTED LOOSENESS (deliberate, do not silently widen further):
normalisation also applies inside string literals, so `"samples=%u "` and
`"samples=%u"` become the same needle. The assertions are made slightly
more permissive, never differently targeted. If a test ever needs exact
byte-for-byte text (a literal whose internal spacing is load-bearing), use
`SourceText.raw` explicitly and say in the assertion message why.
"""

from __future__ import annotations

import re
import sys
import unittest
from pathlib import Path

__all__ = [
    "SOURCE_SHAPE_TAG",
    "SourceText",
    "SourceShapeTestCase",
    "banner",
    "load",
    "normalize",
    "passed",
]

SOURCE_SHAPE_TAG = "SOURCE-SHAPE"

TOOLS_DIR = Path(__file__).resolve().parent
SHEEPSHAVER_DIR = TOOLS_DIR.parent

_WS_RUN = re.compile(r"\s+")
# Drop a space unless it separates two word characters: `a ||\n\tb` and
# `a||b` normalise alike, while `const bool x` keeps its token boundaries.
_WS_TRIM = re.compile(r"(?<![A-Za-z0-9_]) | (?![A-Za-z0-9_])")


def normalize(text: str) -> str:
    """Collapse formatting-only differences out of C/C++ source text."""
    return _WS_TRIM.sub("", _WS_RUN.sub(" ", text))


def _short(needle: str, limit: int = 90) -> str:
    flat = _WS_RUN.sub(" ", needle).strip()
    return flat if len(flat) <= limit else flat[: limit - 3] + "..."


class MissingSeam(AssertionError):
    """A source-shape needle was absent -- i.e. the seam may have been deleted."""


class SourceText:
    """A whitespace-normalised view of one source file (or a slice of one).

    Every query works in normalised space, so index comparisons between
    two `index()` results are consistent and survive a reformat.
    """

    def __init__(self, text: str, label: str):
        self.raw = text
        self.label = label
        self.norm = normalize(text)

    # -- construction -----------------------------------------------------
    @classmethod
    def read(cls, relative_path: str) -> "SourceText":
        path = SHEEPSHAVER_DIR / relative_path
        return cls(path.read_text(), relative_path)

    def between(self, start: str, end: str, *, why: str = "") -> "SourceText":
        """Slice from the first `start` to the next `end` after it."""
        a = self.index(start, why=why or "slice start")
        b = self.index(end, start=a, why=why or "slice end")
        return SourceText.__from_norm(self.norm[a:b], f"{self.label}[{_short(start, 40)}..]")

    def raw_between(self, start: str, end: str, *, why: str = "") -> "SourceText":
        """Slice on RAW text, for delimiters whose whitespace is load-bearing.

        The only legitimate use is a layout marker that normalisation would
        destroy -- notably `"\\n}\\n"`, a closing brace in column 0, which is
        how these suites bound a function body. Normalising that needle would
        collapse it to `}` and slice at the first inner brace instead.
        """
        a = self.raw.find(start)
        if a < 0:
            raise MissingSeam(
                f"{SOURCE_SHAPE_TAG}: seam absent from {self.label}: "
                f"{_short(start)!r}" + (f" -- {why}" if why else ""))
        b = self.raw.find(end, a)
        if b < 0:
            raise MissingSeam(
                f"{SOURCE_SHAPE_TAG}: end delimiter absent from {self.label} "
                f"after {_short(start)!r}" + (f" -- {why}" if why else ""))
        return SourceText(self.raw[a:b], f"{self.label}[{_short(start, 40)}..]")

    def after(self, start: str, *, why: str = "") -> "SourceText":
        a = self.index(start, why=why or "slice start")
        return SourceText.__from_norm(self.norm[a:], f"{self.label}[{_short(start, 40)}..]")

    @classmethod
    def __from_norm(cls, norm_text: str, label: str) -> "SourceText":
        obj = cls.__new__(cls)
        obj.raw = norm_text
        obj.label = label
        obj.norm = norm_text
        return obj

    # -- container protocol -----------------------------------------------
    # `assertIn(needle, source)` / `source.count(...)` / `source[a:b]` keep
    # working on existing suites, but with normalised semantics and -- via
    # __repr__ -- a one-line failure message instead of the multi-megabyte
    # source dump the raw-string form produced (7.2 MB for a single run).
    def __contains__(self, needle: str) -> bool:
        return self.contains(needle)

    def __repr__(self) -> str:
        return (f"<{SOURCE_SHAPE_TAG} {self.label}: "
                f"{len(self.norm)} normalised chars>")

    def __len__(self) -> int:
        return len(self.norm)

    def __getitem__(self, item):
        if isinstance(item, slice):
            return SourceText.__from_norm(self.norm[item], f"{self.label}[slice]")
        return self.norm[item]

    def split(self, sep: str, maxsplit: int = -1) -> list:
        return [SourceText.__from_norm(part, f"{self.label}[split]")
                for part in self.norm.split(normalize(sep), maxsplit)]

    # -- queries ----------------------------------------------------------
    def contains(self, needle: str) -> bool:
        return normalize(needle) in self.norm

    def count(self, needle: str) -> int:
        return self.norm.count(normalize(needle))

    def index(self, needle: str, start: int = 0, *, why: str = "") -> int:
        pos = self.norm.find(normalize(needle), start)
        if pos < 0:
            raise MissingSeam(
                f"{SOURCE_SHAPE_TAG}: seam absent from {self.label}: "
                f"{_short(needle)!r}" + (f" -- {why}" if why else ""))
        return pos

    def rindex(self, needle: str, end: int | None = None, *, why: str = "") -> int:
        pos = self.norm.rfind(normalize(needle), 0,
                              len(self.norm) if end is None else end)
        if pos < 0:
            raise MissingSeam(
                f"{SOURCE_SHAPE_TAG}: seam absent from {self.label}: "
                f"{_short(needle)!r}" + (f" -- {why}" if why else ""))
        return pos

    # -- bare-script assertions -------------------------------------------
    def require(self, needle: str, why: str = "") -> None:
        if not self.contains(needle):
            raise MissingSeam(
                f"{SOURCE_SHAPE_TAG}: seam absent from {self.label}: "
                f"{_short(needle)!r}" + (f" -- {why}" if why else ""))

    def forbid(self, needle: str, why: str = "") -> None:
        if self.contains(needle):
            raise AssertionError(
                f"{SOURCE_SHAPE_TAG}: forbidden text present in {self.label}: "
                f"{_short(needle)!r}" + (f" -- {why}" if why else ""))

    def require_count(self, needle: str, expected: int, why: str = "") -> None:
        actual = self.count(needle)
        if actual != expected:
            raise AssertionError(
                f"{SOURCE_SHAPE_TAG}: {self.label} has {actual} occurrence(s) of "
                f"{_short(needle)!r}, expected {expected}"
                + (f" -- {why}" if why else ""))

    def require_order(self, *needles: str, why: str = "") -> None:
        """Assert the needles appear in this order, each after the previous."""
        pos = 0
        previous = None
        for needle in needles:
            at = self.index(needle, pos, why=why)
            if previous is not None and at < pos:  # pragma: no cover - defensive
                raise AssertionError(
                    f"{SOURCE_SHAPE_TAG}: {self.label}: {_short(needle)!r} "
                    f"precedes {_short(previous)!r}" + (f" -- {why}" if why else ""))
            previous, pos = needle, at + 1


def load(relative_path: str) -> SourceText:
    return SourceText.read(relative_path)


def banner(name: str, *sources: SourceText | str) -> None:
    """Print the category banner so no reader can take a green line as behavioural."""
    files = ", ".join(s.label if isinstance(s, SourceText) else str(s) for s in sources)
    print(f"[{SOURCE_SHAPE_TAG}] {name}: STRUCTURAL guard over {files} -- "
          f"asserts source SHAPE (seam present), NOT behaviour "
          f"(seam executed / reached / correct).", flush=True)


def passed(name: str) -> None:
    print(f"[{SOURCE_SHAPE_TAG}] PASS (structural, not behavioural): {name}", flush=True)


class SourceShapeTestCase(unittest.TestCase):
    """Base class marking a suite as source-shape. Subclasses set SHAPE_SOURCES.

    The banner is printed once per class so a green `unittest` line in a
    scrollback cannot be mistaken for behavioural evidence.
    """

    #: iterable of SourceText (or path strings) this suite reads
    SHAPE_SOURCES: tuple = ()

    # Never splice a multi-megabyte haystack into a failure message: the
    # pre-#1307 assertIn() form dumped the whole of ppc-cpu.cpp on every red,
    # which made real failures unreadable (7.2 MB for one run).
    longMessage = True
    maxDiff = 2000

    @classmethod
    def setUpClass(cls) -> None:
        banner(cls.__name__, *cls.SHAPE_SOURCES)

    # -- helpers ----------------------------------------------------------
    def assertShape(self, source: SourceText, needle: str, why: str = "") -> None:
        if not source.contains(needle):
            self.fail(f"{SOURCE_SHAPE_TAG}: seam absent from {source.label}: "
                      f"{_short(needle)!r}" + (f" -- {why}" if why else ""))

    def assertNoShape(self, source: SourceText, needle: str, why: str = "") -> None:
        if source.contains(needle):
            self.fail(f"{SOURCE_SHAPE_TAG}: forbidden text present in "
                      f"{source.label}: {_short(needle)!r}"
                      + (f" -- {why}" if why else ""))

    def assertShapeCount(self, source: SourceText, needle: str, expected: int,
                         why: str = "") -> None:
        actual = source.count(needle)
        if actual != expected:
            self.fail(f"{SOURCE_SHAPE_TAG}: {source.label} has {actual} "
                      f"occurrence(s) of {_short(needle)!r}, expected {expected}"
                      + (f" -- {why}" if why else ""))


def main(name: str, *sources: SourceText) -> None:  # pragma: no cover - trivial
    """Convenience for bare scripts: banner now, PASS line via `passed(name)`."""
    banner(name, *sources)


if __name__ == "__main__":  # pragma: no cover - self-check
    sample = SourceText("int  a\t=\n1;", "<self-check>")
    assert sample.contains("int a = 1;")
    assert sample.contains("int a=1;")
    assert not sample.contains("int b = 1;")
    print(f"[{SOURCE_SHAPE_TAG}] ns_source_shape self-check: PASS", file=sys.stderr)
