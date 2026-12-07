"""NS_E2E_SOUND=1 is the opt-in for guest audio in rendered e2e prefs (2026-09-29)."""
from pathlib import Path

from sse2e import disk

CONFIG = Path(__file__).resolve().parents[1] / "config"


def _render(tmp_path, monkeypatch, value):
    if value is None:
        monkeypatch.delenv("NS_E2E_SOUND", raising=False)
    else:
        monkeypatch.setenv("NS_E2E_SOUND", value)
    out = tmp_path / "out.prefs"
    disk.render_prefs(CONFIG / "test.prefs.iso.template", out, rom="r", cdrom="c", vncport=5950)
    return out.read_text()


def test_templates_default_silent(tmp_path, monkeypatch):
    for name in ("test.prefs.template", "test.prefs.iso.template"):
        assert "nosound true" in (CONFIG / name).read_text(), name
    assert "nosound true" in _render(tmp_path, monkeypatch, None)


def test_opt_in_turns_sound_on(tmp_path, monkeypatch):
    text = _render(tmp_path, monkeypatch, "1")
    assert "nosound false" in text and "nosound true" not in text
    assert "vncport 5950" in text or "5950" in text


def test_only_exact_1_arms(tmp_path, monkeypatch):
    for value in ("yes", "true", "0", ""):
        assert "nosound true" in _render(tmp_path, monkeypatch, value), value
