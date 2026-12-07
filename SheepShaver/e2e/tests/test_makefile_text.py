"""Tests for sse2e.makefile_text include resolution."""

import pytest

from sse2e.makefile_text import read_makefile_text


def test_reads_literal_mk_includes_and_guards_cycles(tmp_path):
    mk = tmp_path / "mk"
    mk.mkdir()
    (mk / "a.mk").write_text("target-a:\n\t@echo a\ninclude mk/b.mk\n")
    (mk / "b.mk").write_text("target-b:\n\t@echo b\ninclude mk/a.mk\n")
    entry = tmp_path / "Makefile"
    entry.write_text("top:\ninclude mk/a.mk\n")

    text = read_makefile_text(entry)
    assert "top:" in text
    assert "target-a:" in text
    assert "target-b:" in text


def test_missing_required_include_fails_closed(tmp_path):
    entry = tmp_path / "Makefile"
    entry.write_text("include mk/missing.mk\n")

    with pytest.raises(FileNotFoundError):
        read_makefile_text(entry)


def test_optional_missing_include_is_ignored(tmp_path):
    entry = tmp_path / "Makefile"
    entry.write_text("-include mk/optional.mk\nkeep:\n")

    assert "keep:" in read_makefile_text(entry)
