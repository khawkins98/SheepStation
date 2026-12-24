"""Fail-explicit helpers for tests that deliberately inspect product source.

These tests own placement and cross-file topology that a behavioral unit cannot
observe. A moved subject must therefore say that the subject disappeared; a raw
``str.index`` ValueError or generic substring assertion makes a real regression
look like routine test maintenance, which is the failure class tracked by #859.
"""

from pathlib import Path
import re
import unittest


def _missing(subject) -> str:
    return f"could not find code under test: {subject!r}"


class SourceText(str):
    """A string whose positional searches retain an explicit failure contract."""

    def index(self, sub, start=0, end=None):
        try:
            if end is None:
                return super().index(sub, start)
            return super().index(sub, start, end)
        except ValueError as error:
            raise AssertionError(_missing(sub)) from error

    def rindex(self, sub, start=0, end=None):
        try:
            if end is None:
                return super().rindex(sub, start)
            return super().rindex(sub, start, end)
        except ValueError as error:
            raise AssertionError(_missing(sub)) from error

    def __getitem__(self, key):
        value = super().__getitem__(key)
        return SourceText(value) if isinstance(value, str) else value

    def __add__(self, other):
        return SourceText(super().__add__(other))


def read_source(path: Path, **kwargs) -> SourceText:
    return SourceText(path.read_text(**kwargs))


class SourceAuditCase(unittest.TestCase):
    """Assertions whose failure distinguishes a missing subject from bad behavior."""

    def assertIn(self, member, container, msg=None):
        if isinstance(member, str) and isinstance(container, str) and member not in container:
            detail = f" ({msg})" if msg else ""
            self.fail(f"{_missing(member)}{detail}")
        return super().assertIn(member, container, msg)

    def assertSourceCount(self, source: str, subject: str, expected: int):
        actual = source.count(subject)
        if actual == 0 and expected != 0:
            self.fail(f"{_missing(subject)} (expected {expected} occurrence(s), found 0)")
        if actual != expected:
            self.fail(
                f"code under test occurrence mismatch for {subject!r}: "
                f"expected {expected}, found {actual}"
            )

    def requireRegex(self, pattern: str, source: str, flags=0):
        match = re.search(pattern, source, flags)
        if match is None:
            self.fail(_missing(pattern))
        return match
