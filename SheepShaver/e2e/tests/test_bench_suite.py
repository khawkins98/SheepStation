"""Offline checks for run_bench_suite.py: completion detectors, parity gates and admission."""
import hashlib
import os
from types import SimpleNamespace

import pytest
from PIL import Image

import run_bench_suite as bench


def _table(filled):
    image = Image.new("RGB", (800, 600), "white")
    for name in filled:
        image.paste((0, 0, 0), bench.MACBENCH_SCORES[name])
    return image


def test_macbench_needs_all_four_scores():
    blank = _table([])
    assert not bench.macbench_finished(blank, blank)
    assert not bench.macbench_finished(blank, _table(["processor", "disk", "graphics"]))
    assert bench.macbench_finished(blank, _table(bench.MACBENCH_SCORES))


def test_macbench_graphics_drawing_over_the_table_is_not_completion():
    drawing = Image.new("RGB", (800, 600), "red")
    assert not bench.macbench_finished(_table([]), drawing)


@pytest.mark.parametrize("banner,footer,done", [
    ("Converting Fixture", "2 songs, 1:00 total time", False),
    ("", "1 song, 0:30 total time", False),
    ("", "2 songs, 1:00 total time, 5.7 MB", True),
])
def test_itunes_completion_needs_second_song_and_no_banner(banner, footer, done):
    assert bench.itunes_complete(banner, footer) is done


def test_process_start_is_the_kernel_start_time():
    before = bench.process_start_epoch(os.getpid())
    assert before == bench.process_start_epoch(os.getpid())
    assert 0 < bench.time.time() - before < 86400


def test_wrong_mp3_fails_parity(monkeypatch, tmp_path):
    pctx = SimpleNamespace(clone_media=tmp_path, artifacts=tmp_path)
    monkeypatch.setattr(bench.hfs_extract, "extract_unique_data_file",
                        lambda image, name: (name, b"wrong", [name]))
    out = bench.verify_itunes(pctx)
    assert out["failures"] and out["fields"]["mp3_sha256"] == hashlib.sha256(b"wrong").hexdigest()
    assert (tmp_path / bench.ITUNES_MP3).read_bytes() == b"wrong"


@pytest.mark.parametrize("size,video,failures", [
    (bench.IMOVIE_EXPORT_SIZE, bench.IMOVIE_VIDEO_SHA256_PREFIX + "00", 0),
    (bench.IMOVIE_EXPORT_SIZE - 1, bench.IMOVIE_VIDEO_SHA256_PREFIX + "00", 1),
    (bench.IMOVIE_EXPORT_SIZE, "0" * 64, 1),
])
def test_imovie_parity(monkeypatch, tmp_path, size, video, failures):
    monkeypatch.setattr(bench, "export_one", lambda pctx, name: (tmp_path, bytes(size)))
    monkeypatch.setattr(bench, "stream_hashes", lambda path, *codec: [video, "audio"])
    assert len(bench.verify_imovie(SimpleNamespace())["failures"]) == failures


def test_measure_refuses_without_the_exclusive_lease(monkeypatch, tmp_path):
    monkeypatch.setenv("NS_BOOT_ADMITTED", "shared")
    monkeypatch.setattr(bench.app_runner, "run_app_workload",
                        lambda *a, **k: pytest.fail("booted without the lease"))
    with pytest.raises(SystemExit):
        bench.main(["speedometer", "--disk", "x.dsk", "--out", str(tmp_path), "--measure"])


@pytest.mark.parametrize("workload", bench.WORKLOADS)
def test_every_workload_is_vm_on_on_the_product_profile(workload):
    spec = bench.build_spec(workload, None, "")
    assert spec.profile == "newworld-native-product-v0228"
    assert spec.extra_env["NS_M18_GUEST_VM_OFF"] == "0"
