"""OCR may confirm, never refute: only sse2e/ocr.py runs tesseract (sse2e/ocr.py rule)."""
import re
from pathlib import Path

import pytest

from sse2e import ocr

E2E = Path(__file__).resolve().parents[1]
# A quoted program name is how every subprocess call spells it; prose mentions are unquoted.
TESSERACT = re.compile(r"""["']tesseract["']""")
PENDING_MIGRATION: set[str] = set()


def _harness_sources():
    for path in sorted(E2E.rglob("*.py")):
        rel = path.relative_to(E2E)
        if rel.parts[0] in (".venv", "tests") or rel.name.startswith("test_"):
            continue
        yield rel, path.read_text(errors="replace")


def test_only_the_ocr_module_runs_tesseract():
    offenders = [str(rel) for rel, text in _harness_sources()
                 if TESSERACT.search(text) and rel != Path("sse2e/ocr.py")
                 and str(rel) not in PENDING_MIGRATION]
    assert offenders == [], (
        f"{offenders} run tesseract directly. Use sse2e.ocr.read(), whose OcrUnmeasured a "
        "runner must score INCONCLUSIVE, never FAIL: an OCR misread is not a guest defect.")


def test_runners_that_read_ocr_score_ocr_unmeasured_as_inconclusive():
    # Every runner importing the OCR helper must name OcrUnmeasured in its verdict mapping.
    users = [(rel, text) for rel, text in _harness_sources()
             if re.search(r"from sse2e import[^\n]*\bocr\b|from sse2e import \([^)]*\bocr\b",
                          text) and rel.parts[0] != "sse2e"]
    assert users, "expected at least one runner to use sse2e.ocr"
    for rel, text in users:
        assert "OcrUnmeasured" in text and "INCONCLUSIVE" in text, rel


def test_read_reports_unavailable_and_failed_ocr_as_unmeasured(monkeypatch, tmp_path):
    monkeypatch.setattr(ocr.shutil, "which", lambda _name: None)
    with pytest.raises(ocr.OcrUnavailable):
        ocr.read(tmp_path / "frame.png")
    assert issubclass(ocr.OcrUnavailable, ocr.OcrUnmeasured)

    monkeypatch.setattr(ocr.shutil, "which", lambda _name: "/usr/bin/tesseract")
    calls = []

    def failing(argv, **_kwargs):
        calls.append(argv)
        return type("R", (), {"returncode": 1, "stdout": "", "stderr": "bad image"})()

    monkeypatch.setattr(ocr.subprocess, "run", failing)
    with pytest.raises(ocr.OcrUnmeasured, match="bad image"):
        ocr.read(tmp_path / "frame.png", psm=7)
    assert calls[-1][-2:] == ["--psm", "7"]

    monkeypatch.setattr(ocr.subprocess, "run", lambda argv, **_k: type(
        "R", (), {"returncode": 0, "stdout": "Untitled\n", "stderr": ""})())
    assert ocr.read(tmp_path / "frame.png") == "Untitled\n"
