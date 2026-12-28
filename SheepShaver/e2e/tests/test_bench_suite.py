"""Offline checks for run_bench_suite.py: completion detectors, parity gates and admission."""
import contextlib
import hashlib
import os
import sys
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


@pytest.mark.skipif(sys.platform != "darwin", reason="reads libproc")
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


def test_a_stale_screen_is_not_scored():
    bench.require_image("fractal", bench.IMAGE_SHA256_PREFIX["fractal"] + "00")
    with pytest.raises(RuntimeError, match="fractal painted"):
        bench.require_image("fractal", "29d900c3a571")      # an empty desktop, seen on RC3


@pytest.mark.parametrize("verdict,load,label", [
    ("PASS", "3.99", "MEASURED"), ("PASS", "4.01", "UNQUALIFIED"), ("FAIL", "1.00", "UNQUALIFIED")])
def test_only_a_quiet_pass_is_measured(verdict, load, label):
    assert bench.timing_label({"verdict": verdict, "load_post": f"load1=9 load5={load}"}) == label


@pytest.mark.parametrize("copied,failures", [(1855, 0), (1854, 1)])
def test_a_short_copy_fails(monkeypatch, copied, failures):
    paths = [f"/System Folder/{n}" for n in range(1854)]
    paths += [f"/System Folder copy/{n}" for n in range(copied - 1)]
    volume = SimpleNamespace(catalog_inventory=lambda: [{"path": p} for p in paths])
    monkeypatch.setattr(bench, "stopped_volume", lambda media: contextlib.nullcontext(volume))
    checked = bench.verify_finder_copy(SimpleNamespace(clone_media=None))
    assert len(checked["failures"]) == failures


def test_measure_refuses_without_the_exclusive_lease(monkeypatch, tmp_path):
    monkeypatch.setenv("NS_BOOT_ADMITTED", "shared")
    monkeypatch.setattr(bench.app_runner, "run_app_workload",
                        lambda *a, **k: pytest.fail("booted without the lease"))
    with pytest.raises(SystemExit):
        bench.main(["speedometer", "--disk", "x.dsk", "--out", str(tmp_path), "--measure"])


@pytest.mark.parametrize("workload", bench.WORKLOADS)
def test_every_workload_is_vm_on_on_its_published_profile(workload):
    spec = bench.build_spec(workload, None, "")
    # iMovie hangs on the product profile (see IMOVIE_PROFILE); Fractal keeps its own runner's.
    assert spec.profile == ("newworld-e2e-v0228" if workload in ("imovie", "fractal")
                            else "newworld-native-product-v0228")
    assert spec.extra_env["NS_M18_GUEST_VM_OFF"] == "0"


def test_media_this_suite_added_are_optional_assets():
    from sheeplib import assets

    specs, _ = assets.load_manifest()
    for media in bench.MEDIA.values():
        for name in filter(None, media):
            # The rest are standing media other lanes already require.
            assert specs[name].optional == ("bench" in name), name


def test_copy_dialog_is_seen_where_it_overlaps_the_desktop():
    before = Image.new("RGB", (640, 480), (90, 90, 150))
    during = before.copy()
    during.paste((221, 221, 221), (175, 72, 466, 185))      # dialog bounds from a real run
    after = before.copy()
    after.paste((0, 0, 0), (20, 70, 130, 135))              # the new folder's icon
    assert bench.copy_dialog_open(before, during)
    assert not bench.copy_dialog_open(before, after)


STANDARD_LOG = "[M11-FB] aperture mapped: BAR0=0x81000000 (NewSheep display, quiet)\n"
SHEEP_LOG = STANDARD_LOG + ("[SHEEPSTATION-DISPLAY] authored OF identity on video@e: "
                            "model=SheepStation,Display accel=on\n")
ARMED_LOG = SHEEP_LOG + "[SHEEPSTATION-QD2D] ndrv_armed table=0x00125398\n"
ATI_LOG = "[M11-FB] aperture mapped: BAR0=0x80000000 (ATI shared APER0/APER1, quiet)\n"


@pytest.mark.parametrize("log, wanted, got, verdict", [
    (ARMED_LOG, "sheepstation", "sheepstation", "PASS"),
    (SHEEP_LOG, "sheepstation", "sheepstation-unarmed", "FAIL"),
    (STANDARD_LOG, "standard", "standard", "PASS"),
    (ATI_LOG, "sheepstation", "rage128", "FAIL"),
    (ATI_LOG, None, "rage128", "PASS"),
    ("", "standard", "unknown", "FAIL"),
])
def test_a_run_on_another_display_is_not_scored(log, wanted, got, verdict):
    result = {"verdict": "PASS", "exit_code": 0}
    bench.check_display(result, log, wanted)
    assert (result["display"], result["verdict"]) == (got, verdict)


def test_sheepstation_display_turns_every_ati_setting_off():
    from run_display_baseline import STANDARD_DISPLAY_ENV

    for env in bench.DISPLAY_ENV.values():
        assert {k: env[k] for k in STANDARD_DISPLAY_ENV} == STANDARD_DISPLAY_ENV


@pytest.mark.parametrize("text, dialog", [     # Tesseract output from real frames
    ("2 Hol u er Name:\n\n2 The tests are done!\n\n> q\n1", "done"),
    ("This machine does not support\nmonochrome graphics. Graf Test\nwill be skipped.\nOK", "alert"),
    ("a Tia.o3T q er Name:\n\n2 339381 1 . uter:", None),
])
def test_speedometer_dialogs_are_told_apart(text, dialog):
    assert bench.speedometer_dialog(text) == dialog
