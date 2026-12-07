"""Offline unit tests for structured region OCR & wait helpers in sse2e.ocr."""
from __future__ import annotations

import ast
from pathlib import Path

import pytest
from PIL import Image, ImageDraw
from pyflakes import api as pyflakes_api
from pyflakes.reporter import Reporter

from sse2e import guards, ocr, uidump, waits

E2E_DIR = Path(__file__).resolve().parents[1]


class _FakeClock:
    def __init__(self, start: float = 0.0) -> None:
        self.now = start

    def __call__(self) -> float:
        return self.now

    def sleep(self, seconds: float) -> None:
        self.now += max(0.0, seconds)


def _sample_image(width: int = 320, height: int = 240, *, bg=(240, 240, 240)) -> Image.Image:
    img = Image.new("RGB", (width, height), bg)
    draw = ImageDraw.Draw(img)
    draw.rectangle((40, 50, 140, 80), fill=(255, 255, 255), outline=(0, 0, 0))
    draw.text((48, 58), "Carbon OK", fill=(0, 0, 0))
    return img


# ---- read_region & preprocessing -------------------------------------------

def test_read_region_crops_upscales_preprocesses_and_returns_structured_result(
    monkeypatch, tmp_path
):
    frame_path = tmp_path / "frame.png"
    _sample_image().save(frame_path)

    captured_crops: list[tuple[tuple[int, int], str]] = []
    seen_argvs: list[list[str]] = []

    monkeypatch.setattr(ocr.shutil, "which", lambda _name: "/usr/bin/tesseract")

    def fake_run(argv, **_kwargs):
        seen_argvs.append(list(argv))
        with Image.open(argv[1]) as crop_img:
            captured_crops.append((crop_img.size, crop_img.mode))
        return type("R", (), {"returncode": 0, "stdout": "Carbon OK\n", "stderr": ""})()

    monkeypatch.setattr(ocr.subprocess, "run", fake_run)

    crop_out = tmp_path / "crops" / "label.png"
    res = ocr.read_region(
        frame_path,
        (40, 50, 140, 80),
        scale=4,
        grayscale=True,
        threshold=128,
        invert=True,
        psm=7,
        timeout=12.0,
        save_crop_path=crop_out,
    )

    assert isinstance(res, ocr.RegionOcrResult)
    assert res.text == "Carbon OK"
    assert res.raw_result == "Carbon OK\n"
    assert res.region == (40, 50, 140, 80)
    assert res.psm == 7
    assert res.scale == 4
    assert crop_out.is_file()
    assert captured_crops == [((400, 120), "L")]
    assert seen_argvs[-1][-2:] == ["--psm", "7"]


def test_read_region_accepts_pil_image_and_rect_and_clamps_partial_bounds(monkeypatch):
    img = _sample_image(100, 80)
    rect = uidump.Rect(80, 60, 120, 100)  # extends past (100, 80)

    monkeypatch.setattr(ocr.shutil, "which", lambda _name: "/usr/bin/tesseract")
    seen_sizes: list[tuple[int, int]] = []

    def fake_run(argv, **_kwargs):
        with Image.open(argv[1]) as crop_img:
            seen_sizes.append(crop_img.size)
        return type("R", (), {"returncode": 0, "stdout": "Edge", "stderr": ""})()

    monkeypatch.setattr(ocr.subprocess, "run", fake_run)

    res = ocr.read_region(img, rect, scale=2)
    assert res.region == (80, 60, 100, 80)
    assert seen_sizes == [(40, 40)]


def test_read_region_validates_inputs_and_propagates_unmeasured(monkeypatch, tmp_path):
    img = _sample_image(100, 80)

    with pytest.raises(ValueError, match="non-empty"):
        ocr.read_region(img, (50, 10, 50, 40))
    with pytest.raises(ValueError, match="non-empty"):
        ocr.read_region(img, (10, 40, 50, 20))
    with pytest.raises(ValueError, match="4 elements"):
        ocr.read_region(img, (1, 2, 3))  # type: ignore[arg-type]
    with pytest.raises(ValueError, match="scale"):
        ocr.read_region(img, (0, 0, 10, 10), scale=0)
    with pytest.raises(ValueError, match="threshold"):
        ocr.read_region(img, (0, 0, 10, 10), threshold=300)

    with pytest.raises(ocr.OcrUnmeasured, match="does not overlap"):
        ocr.read_region(img, (200, 200, 250, 250))

    with pytest.raises(ocr.OcrUnmeasured, match="cannot open image"):
        ocr.read_region(tmp_path / "missing.png", (0, 0, 20, 20))

    monkeypatch.setattr(ocr.shutil, "which", lambda _name: None)
    with pytest.raises(ocr.OcrUnavailable):
        ocr.read_region(img, (0, 0, 20, 20))


# ---- confirm_region_text (confirm-never-refute) ----------------------------

def test_confirm_region_text_confirms_and_never_refutes(monkeypatch):
    img = _sample_image()
    monkeypatch.setattr(ocr.shutil, "which", lambda _name: "/usr/bin/tesseract")
    monkeypatch.setattr(
        ocr.subprocess,
        "run",
        lambda *_a, **_k: type(
            "R", (), {"returncode": 0, "stdout": "Render Complete\n", "stderr": ""}
        )(),
    )

    hit = ocr.confirm_region_text(img, (10, 10, 200, 100), "complete")
    assert hit.confirmed is True
    assert bool(hit) is True
    assert hit.result.text == "Render Complete"

    case_miss = ocr.confirm_region_text(
        img, (10, 10, 200, 100), "complete", case_sensitive=True
    )
    assert case_miss.confirmed is False
    assert bool(case_miss) is False
    assert "not a guest failure" in case_miss.reason

    pred_hit = ocr.confirm_region_text(
        img, (10, 10, 200, 100), predicate=lambda t: t.startswith("Render")
    )
    assert pred_hit.confirmed is True

    pred_miss = ocr.confirm_region_text(
        img, (10, 10, 200, 100), predicate=lambda t: "Missing" in t
    )
    assert pred_miss.confirmed is False

    with pytest.raises(ValueError, match="expected substring or predicate"):
        ocr.confirm_region_text(img, (10, 10, 200, 100))

    monkeypatch.setattr(ocr.shutil, "which", lambda _name: None)
    with pytest.raises(ocr.OcrUnavailable):
        ocr.confirm_region_text(img, (10, 10, 200, 100), "Render")


# ---- wait_for_region_ocr & wait_for_region_change_ocr ----------------------

def test_wait_for_region_ocr_settles_first_then_confirms(monkeypatch):
    clock = _FakeClock()
    frames = [
        _sample_image(bg=(10, 10, 10)),   # transitioning 1
        _sample_image(bg=(80, 80, 80)),   # transitioning 2
        _sample_image(bg=(240, 240, 240)),  # settled 1
        _sample_image(bg=(240, 240, 240)),  # settled 2 -> settle_first passes here
        _sample_image(bg=(240, 240, 240)),  # OCR attempt 1 -> mismatch
        _sample_image(bg=(240, 240, 240)),  # OCR attempt 2 -> confirmed
    ]
    idx = {"i": 0}
    ocr_calls = {"n": 0}

    def capture(path: str) -> None:
        pos = min(idx["i"], len(frames) - 1)
        idx["i"] += 1
        frames[pos].save(path)

    monkeypatch.setattr(ocr.shutil, "which", lambda _name: "/usr/bin/tesseract")

    def fake_run(*_a, **_k):
        ocr_calls["n"] += 1
        text = "Still Loading" if ocr_calls["n"] == 1 else "Done!"
        return type("R", (), {"returncode": 0, "stdout": text, "stderr": ""})()

    monkeypatch.setattr(ocr.subprocess, "run", fake_run)

    res = ocr.wait_for_region_ocr(
        capture,
        (20, 20, 180, 100),
        "Done",
        settle_first=True,
        settle_consecutive=2,
        timeout=10.0,
        poll=0.5,
        clock=clock,
        sleep=clock.sleep,
    )
    assert res.confirmed is True
    assert res.result.text == "Done!"
    # 4 captures used for settle (2 unstable + 2 settled), then 2 for OCR.
    assert idx["i"] == 6
    assert ocr_calls["n"] == 2


def test_wait_for_region_ocr_timeout_raises_unmeasured_and_unavailable_fails_fast(monkeypatch):
    clock = _FakeClock()
    frame = _sample_image()
    monkeypatch.setattr(ocr.shutil, "which", lambda _name: "/usr/bin/tesseract")
    monkeypatch.setattr(
        ocr.subprocess,
        "run",
        lambda *_a, **_k: type("R", (), {"returncode": 0, "stdout": "Other Text", "stderr": ""})(),
    )

    def _capture():
        clock.now += 0.5
        return frame

    with pytest.raises(ocr.OcrUnmeasured, match="Other Text"):
        ocr.wait_for_region_ocr(
            _capture,
            (20, 20, 180, 100),
            "Expected Banner",
            settle_first=False,
            timeout=2.0,
            poll=0.5,
            clock=clock,
            sleep=clock.sleep,
        )

    # Missing tesseract propagates OcrUnavailable immediately on first poll.
    clock2 = _FakeClock()
    calls = {"n": 0}
    monkeypatch.setattr(ocr.shutil, "which", lambda _name: None)

    def _capture2():
        calls["n"] += 1
        return frame

    with pytest.raises(ocr.OcrUnavailable):
        ocr.wait_for_region_ocr(
            _capture2,
            (20, 20, 180, 100),
            "Expected Banner",
            settle_first=False,
            timeout=10.0,
            poll=0.5,
            clock=clock2,
            sleep=clock2.sleep,
        )
    assert calls["n"] == 1
    assert clock2.now == 0.0


def test_wait_for_region_ocr_propagates_guards_and_guest_exit(monkeypatch):
    clock = _FakeClock()
    frame = _sample_image()
    monkeypatch.setattr(ocr.shutil, "which", lambda _name: "/usr/bin/tesseract")

    with pytest.raises(waits.GuestExitedError):
        ocr.wait_for_region_ocr(
            lambda: frame,
            (10, 10, 100, 60),
            "Ready",
            settle_first=False,
            alive=lambda: False,
            timeout=10.0,
            clock=clock,
            sleep=clock.sleep,
        )

    with pytest.raises(guards.GuardTrippedError):
        ocr.wait_for_region_ocr(
            lambda: frame,
            (10, 10, 100, 60),
            "Ready",
            settle_first=False,
            log_fn=lambda: "[UI-AUTH] AF0-LIVE t_ms=100 phase=1 from=0000 to=000a\n",
            guards_pipeline=guards.GuardPipeline([guards.check_dserr]),
            timeout=10.0,
            clock=clock,
            sleep=clock.sleep,
        )


def test_wait_for_region_change_ocr_detects_change_settles_and_confirms(monkeypatch):
    clock = _FakeClock()
    baseline = _sample_image(bg=(20, 20, 20))
    changed = _sample_image(bg=(235, 235, 235))
    sequence = [baseline, baseline, changed, changed, changed, changed]
    pos = {"i": 0}

    def capture():
        cur = sequence[min(pos["i"], len(sequence) - 1)]
        pos["i"] += 1
        clock.now += 0.25
        return cur

    monkeypatch.setattr(ocr.shutil, "which", lambda _name: "/usr/bin/tesseract")
    monkeypatch.setattr(
        ocr.subprocess,
        "run",
        lambda *_a, **_k: type("R", (), {"returncode": 0, "stdout": "Updated Screen\n", "stderr": ""})(),
    )

    res = ocr.wait_for_region_change_ocr(
        capture,
        (20, 20, 180, 100),
        baseline,
        "Updated",
        min_change_rms=5.0,
        settle_first=True,
        settle_consecutive=2,
        timeout=10.0,
        poll=0.25,
        clock=clock,
        sleep=clock.sleep,
    )
    assert res.confirmed is True
    assert res.result.text == "Updated Screen"
    assert pos["i"] >= 5


# ---- Layering & static checks ----------------------------------------------

def test_ocr_module_respects_layer3_downward_imports_and_pyflakes():
    ocr_path = E2E_DIR / "sse2e" / "ocr.py"
    tree = ast.parse(ocr_path.read_text(encoding="utf-8"))
    forbidden_sse2e = {"driver", "menus", "finder", "file_dialog", "journey", "inspect_ui"}
    for node in ast.walk(tree):
        if isinstance(node, ast.Import):
            for alias in node.names:
                assert not alias.name.startswith("run_")
        elif isinstance(node, ast.ImportFrom):
            mod = node.module or ""
            assert not mod.startswith("run_")
            for alias in node.names:
                assert alias.name not in forbidden_sse2e

    class _Collector(Reporter):
        def __init__(self) -> None:
            self.issues: list[str] = []

        def unexpectedError(self, filename, msg):
            self.issues.append(f"{filename}: {msg}")

        def syntaxError(self, filename, msg, lineno, offset, text):
            self.issues.append(f"{filename}:{lineno}: {msg}")

        def flake(self, message):
            self.issues.append(str(message))

    collector = _Collector()
    for target in (ocr_path, Path(__file__)):
        pyflakes_api.checkPath(str(target), collector)
    assert collector.issues == []


def test_ocr_read_resolves_symlinks_and_decodes_stderr_lossily(monkeypatch, tmp_path):
    real_dir = tmp_path / "real"
    real_dir.mkdir()
    img_path = real_dir / "sample.png"
    _sample_image(64, 32).save(img_path)
    link_dir = tmp_path / "link"
    link_dir.symlink_to(real_dir)
    link_path = link_dir / "sample.png"

    seen_kwargs: list[dict] = []
    seen_argvs: list[list[str]] = []

    monkeypatch.setattr(ocr.shutil, "which", lambda _name: "/usr/bin/tesseract")

    def fake_run(argv, **kwargs):
        seen_argvs.append(list(argv))
        seen_kwargs.append(dict(kwargs))
        return type("R", (), {"returncode": 1, "stdout": "", "stderr": "bad \ufffdPNG"})()

    monkeypatch.setattr(ocr.subprocess, "run", fake_run)
    with pytest.raises(ocr.OcrUnmeasured, match="could not read"):
        ocr.read(link_path)

    assert Path(seen_argvs[0][1]) == img_path.resolve()
    assert seen_kwargs[0].get("errors") == "replace"
