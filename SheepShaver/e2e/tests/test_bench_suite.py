"""Offline checks for run_bench_suite.py: completion detectors, parity gates and admission."""
import contextlib
import hashlib
import json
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


@pytest.mark.parametrize("change, reasons", [
    ({}, 0), ({"load_post": "load1=1 load5=4.01"}, 1), ({"load_post": ""}, 1), ({"verdict": "FAIL"}, 1),
    ({"capture_retries": 1}, 1), ({"display_settings_outside_suite": ["NS_M11_FB"]}, 1)])
def test_only_a_quiet_undisturbed_pass_is_measured(change, reasons):
    result = {"verdict": "PASS", "load_post": "load1=9 load5=3.99", "capture_retries": 0,
              "display_settings_outside_suite": [], **change}
    assert len(bench.unqualified_reasons(result)) == reasons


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
def test_every_workload_is_vm_on(workload):
    assert bench.build_spec(workload, None, "").extra_env["NS_M18_GUEST_VM_OFF"] == "0"


def test_media_this_suite_added_are_optional_assets():
    from sheeplib import assets

    specs, _ = assets.load_manifest()
    for media in bench.MEDIA.values():
        for name in filter(None, media):
            # The rest are standing media other lanes already require.
            assert specs[name].optional == (name == "disk-ref-922" or "bench" in name), name


def test_media_uses_clean_disk_for_startup_and_copy_and_ref_for_rest():
    assert bench.MEDIA["startup"] == ("disk-bench-clean", None)
    assert bench.MEDIA["finder-copy"] == ("disk-bench-clean", None)
    for name in ("speedometer", "macbench", "cinebench", "itunes", "imovie", "photoshop", "fractal"):
        assert bench.MEDIA[name][0] == "disk-ref-922", name
    for name in ("speedometer", "cinebench", "imovie", "fractal"):
        assert bench.MEDIA[name][1] is None, name


def test_fractal_skips_auto_stage_when_disk_has_cl16_and_app(monkeypatch, tmp_path):
    called = []
    monkeypatch.setattr(bench.fractal, "disk_has_carbonlib16_and_app", lambda disk: True)
    monkeypatch.setattr(bench, "fractal_media", lambda disk: called.append(disk))
    monkeypatch.setenv("NS_BOOT_ADMITTED", "shared")
    monkeypatch.setattr(bench.console_frame.ConsoleFrameClient, "sender_gone_retries", 0)
    monkeypatch.setattr(bench.app_runner, "run_app_workload",
                        lambda spec, out, **kw: ((out / "boot.log").write_text(ARMED_LOG),
                                                 {"verdict": "PASS", "exit_code": 0,
                                                  **kw["extra_result_fields"]})[1])
    code = bench.main(["fractal", "--disk", "x.dsk", "--out", str(tmp_path)])
    assert code == 0 and called == []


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
ARMED_LOG = SHEEP_LOG + "[SHEEPSTATION-QD2D] ndrv_armed table=0x00125398 min_pixels=64 fallback_test=off\n"
ATI_APERTURE = "[M11-FB] aperture mapped: BAR0=0x80000000 (ATI shared APER0/APER1, quiet)\n"
ATI_GATES = "CONFIG-FP: gates=TRAMPOLINE,DEV_ATI,ATI_AGP_TOPOLOGY,ATI_PM4_2D resolved=IJIT_CACHE=1\n"
ATI_IDENTITY = "[ATI-RAGE128PS-SPIKE] identity only: authored ATY,Rage128Ps@10\n"
ATI_LOG = ATI_APERTURE + ATI_GATES + ATI_IDENTITY
R100_LOG = ATI_APERTURE + ATI_GATES + "[ATI-R100-SPIKE] identity only: authored ATY,R100@10\n"


@pytest.mark.parametrize("log, wanted, got, verdict", [
    (ARMED_LOG, "sheepstation", "sheepstation", "PASS"),
    (SHEEP_LOG, "sheepstation", "sheepstation-unarmed", "FAIL"),
    (ARMED_LOG + "[SHEEPSTATION-QD2D] summary accel=on arms=1 disarms=0(guest=0)\n",
     "sheepstation", "sheepstation", "PASS"),
    (ARMED_LOG + "[SHEEPSTATION-QD2D] summary accel=on arms=1 disarms=1(guest=1)\n",
     "sheepstation", "sheepstation-unarmed", "FAIL"),
    (STANDARD_LOG, "standard", "standard", "PASS"),
    (ATI_LOG, "sheepstation", "rage128", "FAIL"),
    (ATI_LOG, "rage128", "rage128", "PASS"),
    (ARMED_LOG, "rage128", "sheepstation", "FAIL"),
    ("", "standard", "unknown", "FAIL"),
    (ARMED_LOG.replace("=off", "=draw"), "sheepstation", "sheepstation-fallback", "FAIL"),
    (ARMED_LOG.replace(" fallback_test=off", ""), "sheepstation", "sheepstation-fallback", "FAIL"),
    (R100_LOG, "rage128", "r100", "FAIL"),
    (ATI_APERTURE + ATI_GATES, "rage128", "ati-unknown", "FAIL"),
    (ATI_LOG.replace(",ATI_PM4_2D", ""), "rage128", "rage128-no-2d", "FAIL"),
])
def test_a_run_on_another_display_is_not_scored(log, wanted, got, verdict):
    result = {"verdict": "PASS", "exit_code": 0}
    bench.check_display(result, log, wanted)
    assert (result["display"], result["verdict"]) == (got, verdict)


def test_sheepstation_display_turns_every_ati_setting_off():
    from run_display_baseline import STANDARD_DISPLAY_ENV

    for env in (bench.DISPLAY_ENV["sheepstation"], bench.DISPLAY_ENV["standard"]):
        assert {k: env[k] for k in STANDARD_DISPLAY_ENV} == STANDARD_DISPLAY_ENV


@pytest.mark.parametrize("text, dialog", [     # Tesseract output from real frames
    ("2 Hol u er Name:\n\n2 The tests are done!\n\n> q\n1", "done"),
    ("This machine does not support\nmonochrome graphics. Graf Test\nwill be skipped.\nOK", "alert"),
    ("a Tia.o3T q er Name:\n\n2 339381 1 . uter:", None),
])
def test_speedometer_dialogs_are_told_apart(text, dialog):
    assert bench.speedometer_dialog(text) == dialog


DISPLAY_LOGS = {"sheepstation": ARMED_LOG, "standard": STANDARD_LOG, "rage128": ATI_LOG}
# What the December 28 figures booted, read back from their logs. Not to follow the default.
PUBLISHED_ADAPTER = dict.fromkeys(bench.WORKLOADS, "rage128") | {
    "imovie": "standard", "fractal": "standard"}


def _run_main(monkeypatch, tmp_path, log, *args, workload="macbench", post="load5=1.00",
              admitted="shared", retries=0):
    """bench.main() with the boot replaced: returns the env it asked for and the saved result."""
    seen = {}

    def fake_run(spec, out, **kw):
        seen.update(spec.extra_env, profile=spec.profile)
        (out / "boot.log").write_text(log)
        bench.console_frame.ConsoleFrameClient.sender_gone_retries += retries
        return {"verdict": "PASS", "exit_code": 0, **kw["extra_result_fields"]}

    def fake_startup(out, disk, disc, extra, timeout):
        return fake_run(bench.build_spec("startup", disc, "", extra["env"], profile=extra["profile"]),
                        out, extra_result_fields=extra)

    monkeypatch.setenv("NS_BOOT_ADMITTED", admitted)
    monkeypatch.setattr(bench.console_frame.ConsoleFrameClient, "sender_gone_retries", 5)
    monkeypatch.setattr(bench.app_runner, "run_app_workload", fake_run)
    monkeypatch.setattr(bench, "run_startup", fake_startup)
    monkeypatch.setattr(bench, "fractal_media",
                        lambda disk: contextlib.nullcontext((disk, tmp_path / "disc.img")))
    monkeypatch.setattr(bench.fractal, "disk_has_carbonlib16_and_app", lambda disk: False)
    monkeypatch.setattr(bench, "loadgate", lambda *a, log: post)
    code = bench.main([workload, "--disk", "x.dsk", "--disc", "y.img", "--out", str(tmp_path), *args])
    (saved,) = tmp_path.glob("*/result.json")
    return code, seen, json.loads(saved.read_text()) | {"dir": saved.parent.name}


@pytest.mark.parametrize("workload", bench.WORKLOADS)
def test_every_workload_defaults_to_sheepstation_display(monkeypatch, tmp_path, workload):
    code, env, result = _run_main(monkeypatch, tmp_path, ARMED_LOG, workload=workload)
    assert (env["NS_SHEEPSTATION_DISPLAY"], env["NS_SHEEPSTATION_DISPLAY_ACCEL"],
            env["NS_M18_DEV_ATI"]) == ("1", "on", "0")
    assert env["profile"] == result["profile"] == "newworld-native-product-v0228"
    assert (code, result["display"], result["timing"]) == (0, "sheepstation", "UNQUALIFIED")
    assert result["dir"] == f"{workload}-sheepstation-01"


@pytest.mark.parametrize("workload", bench.WORKLOADS)
@pytest.mark.parametrize("booted", ["rage128", "standard"])
def test_the_default_fails_on_any_other_adapter(monkeypatch, tmp_path, workload, booted):
    code, _, result = _run_main(monkeypatch, tmp_path, DISPLAY_LOGS[booted], "--measure",
                                workload=workload, admitted="exclusive")
    assert (code, result["verdict"], result["timing"]) == (1, "FAIL", "UNQUALIFIED")
    assert (result["display_wanted"], result["display"]) == ("sheepstation", booted)


@pytest.mark.parametrize("workload", bench.WORKLOADS)
def test_published_runs_keep_their_profile_and_adapter(monkeypatch, tmp_path, workload):
    adapter = PUBLISHED_ADAPTER[workload]
    code, env, result = _run_main(monkeypatch, tmp_path, DISPLAY_LOGS[adapter],
                                  "--display", "published", workload=workload)
    assert env["profile"] == result["profile"] == (
        "newworld-e2e-v0228" if adapter == "standard" else "newworld-native-product-v0228")
    assert result["env"] == {}          # the profile alone, as measured
    assert (code, result["display_option"], result["display"]) == (0, "published", adapter)
    assert result["dir"] == f"{workload}-published-{adapter}-01"


@pytest.mark.parametrize("workload", bench.WORKLOADS)
def test_a_published_run_fails_on_the_new_default(monkeypatch, tmp_path, workload):
    code, _, result = _run_main(monkeypatch, tmp_path, ARMED_LOG, "--display", "published",
                                workload=workload)
    assert (code, result["verdict"]) == (1, "FAIL")


@pytest.mark.parametrize("post, timing", [("load5=1.00", "MEASURED"), ("load5=6.01", "UNQUALIFIED")])
def test_main_labels_timing_from_the_load_after_the_run(monkeypatch, tmp_path, post, timing):
    result = _run_main(monkeypatch, tmp_path, ARMED_LOG, "--measure", post=post,
                       admitted="exclusive")[2]
    assert result["timing"] == timing


def _measure(monkeypatch, tmp_path, *args, log=ARMED_LOG, **kw):
    return _run_main(monkeypatch, tmp_path, log, "--measure", *args, admitted="exclusive", **kw)[2]


@pytest.mark.parametrize("env", [
    "NS_SHEEPSTATION_DISPLAY_ACCEL_FALLBACK=off", "NS_ATI_2D_GENERAL=0", "NS_M18_ATI_PM4_TRACE=1",
    "NS_EXPERIMENTAL_ATI_R100_IDENTITY=1", "NS_M18_RAGE128PS_3D_BACKEND=cpu", "NS_M11_FB=0",
    "NS_RAGE128_MONO_INVERT32=0", "NS_VIDEO_MODE_LIST=1", "NS_DYNAMIC_RESIZE=1",
    "NS_SDL_HIDE_WINDOW=0", "NS_M18_NO_DISPLAY_VBL=1", "NS_OPENGL_SPIKE=1"])
@pytest.mark.parametrize("exported", [False, True])
def test_a_foreign_display_setting_is_not_a_measurement(monkeypatch, tmp_path, env, exported):
    name, value = env.split("=")
    if exported:
        monkeypatch.setenv(name, value)
    result = _measure(monkeypatch, tmp_path, *(() if exported else ("--env", env)))
    # The launcher lays the suite's own settings over exported ones, so those cannot take effect.
    overruled = exported and name in ("NS_SDL_HIDE_WINDOW", "NS_EXPERIMENTAL_ATI_R100_IDENTITY")
    assert result["display_settings_outside_suite"] == ([] if overruled else [name])
    assert result["timing"] == ("MEASURED" if overruled else "UNQUALIFIED")
    assert (result["env_inherited"] if exported else result["env"])[name] == value


@pytest.mark.parametrize("env", [
    "NS_JIT_SAME_PAGE_EBB=0", "NS_ALTIVEC_ROUTE_NATIVE_FORCED=1", "NS_M18_ATAPI_DMA=0"])
@pytest.mark.parametrize("exported", [False, True])
def test_an_engine_experiment_stays_measurable_and_recorded(monkeypatch, tmp_path, env, exported):
    name, value = env.split("=")
    if exported:
        monkeypatch.setenv(name, value)
    result = _measure(monkeypatch, tmp_path, *(() if exported else ("--env", env)))
    assert (result["timing"], result["unqualified"]) == ("MEASURED", [])
    assert (result["env_inherited"] if exported else result["env"])[name] == value


def test_the_published_ati_run_is_measured_only_with_its_own_settings(monkeypatch, tmp_path):
    published = ("--display", "published")
    assert _measure(monkeypatch, tmp_path / "a", *published, log=ATI_LOG)["timing"] == "MEASURED"
    result = _measure(monkeypatch, tmp_path / "b", *published, "--env", "NS_M18_ATI_PM4_2D=0",
                      log=ATI_LOG)
    assert result["timing"] == "UNQUALIFIED"


def test_a_scheduled_display_treatment_is_not_a_measurement(monkeypatch, tmp_path):
    monkeypatch.setenv("NS_E2E_TREATMENT_ENV", "NS_SHEEPSTATION_DISPLAY")
    monkeypatch.setenv("NS_E2E_TREATMENT_VALUE", "0")
    assert _measure(monkeypatch, tmp_path)["timing"] == "UNQUALIFIED"


@pytest.mark.parametrize("workload", ["startup", "macbench"])
@pytest.mark.parametrize("retries, timing", [(0, "MEASURED"), (2, "UNQUALIFIED")])
def test_a_repeated_capture_is_not_a_measurement(monkeypatch, tmp_path, workload, retries, timing):
    result = _measure(monkeypatch, tmp_path, workload=workload, retries=retries)
    assert (result["capture_retries"], result["timing"]) == (retries, timing)
    assert result["verdict"] == "PASS"


@pytest.mark.parametrize("workload", bench.WORKLOADS)
def test_display_choices_never_share_or_overwrite_results(monkeypatch, tmp_path, workload):
    adapter = PUBLISHED_ADAPTER[workload]
    choices = ("published", adapter)
    for choice in choices:
        with monkeypatch.context() as patch, contextlib.suppress(ValueError):   # two saved results
            assert _run_main(patch, tmp_path, DISPLAY_LOGS[adapter], "--display", choice,
                             workload=workload)[0] == 0
    saved = {p: p.read_bytes() for p in tmp_path.glob("*/result.json")}
    assert len(saved) == 2
    for choice in choices:
        with monkeypatch.context() as patch, pytest.raises(SystemExit):
            _run_main(patch, tmp_path, DISPLAY_LOGS[adapter], "--display", choice, "--runs", "2",
                      workload=workload)
    assert {p: p.read_bytes() for p in tmp_path.glob("*/result.json")} == saved
    assert len(list(tmp_path.iterdir())) == 2       # refused before anything was made


VGA, BASE_ENV = ("--screen", "win/640/480"), {
    "NS_M18_GUEST_VM_OFF": "0", "NS_UI_AUTH": "1", "NS_SDL_HIDE_WINDOW": "1"}
DISC_ENV = {"NS_M18_ATAPI_DEVICE": "1", "NS_M18_ATAPI_IMAGE": "d.img"}
# What the December 28 runs passed to the emulator besides the profile. Not to follow the code.
LAUNCH = {
    "startup": (VGA, BASE_ENV),
    "finder-copy": (VGA, BASE_ENV),
    "speedometer": (VGA, BASE_ENV | DISC_ENV),
    "macbench": (("--screen", "win/800/600"), BASE_ENV | DISC_ENV),
    "itunes": (VGA, BASE_ENV | DISC_ENV),
    "imovie": (("--screen", "win/1024/768", "--mousebus", "adb"), BASE_ENV),
    "cinebench": (VGA, BASE_ENV | DISC_ENV),
    "photoshop": (VGA, BASE_ENV | DISC_ENV),
    "fractal": (VGA, BASE_ENV | DISC_ENV | {"NS_ALTIVEC_FALLBACK_CENSUS": "1"}),
}


@pytest.mark.parametrize("workload", bench.WORKLOADS)
def test_every_workload_launches_with_its_published_settings(workload):
    disc = bench.Path("d.img") if "NS_M18_ATAPI_IMAGE" in LAUNCH[workload][1] else None
    spec = bench.build_spec(workload, disc, "")
    assert (spec.emulator_args, spec.extra_env) == LAUNCH[workload]
    assert spec.finder_shadow is False


@pytest.mark.parametrize("choice", ["sheepstation", "published", "standard"])
def test_startup_boots_the_selected_profile_and_settings(monkeypatch, tmp_path, choice):
    seen = {}

    class Session:
        def __init__(self, disk, dump, **kw):
            seen.update(kw, disk=disk)

        def start(self):
            raise RuntimeError("no guest in this test")

        def close(self):
            pass

        def log_text(self):
            return ""

    _, _, env = bench.display_setup("startup", choice)
    monkeypatch.setattr(bench.session, "GuestSession", Session)
    result = bench.run_startup(tmp_path, bench.Path("x.dsk"), None,
                               {"profile": "the-profile", "env": env}, 60)
    assert seen["profile"] == "the-profile" and seen["disk"] == bench.Path("x.dsk")
    assert seen["emulator_args"] == VGA and seen["extra_env"] == BASE_ENV | env
    assert (result["verdict"], result["error"]) == ("UNMEASURED", "RuntimeError: no guest in this test")


def test_an_explicit_env_wins_over_the_display_preset(monkeypatch, tmp_path):
    env = _run_main(monkeypatch, tmp_path, SHEEP_LOG,
                    "--env", "NS_SHEEPSTATION_DISPLAY_ACCEL=off")[1]
    assert env["NS_SHEEPSTATION_DISPLAY_ACCEL"] == "off"


def _speedometer_run(monkeypatch, tmp_path, frames):
    """Run the suite step against a list of OCR readings; returns the keys it pressed."""
    keys, typed, now, frames = [], [], [0.0], iter(frames)
    monkeypatch.setattr(bench, "capture", lambda ctx, name: tmp_path / name)
    monkeypatch.setattr(bench.desktop, "ocr_text", lambda *a, **k: next(frames, ""))
    ctx = SimpleNamespace(
        clock=lambda: now[0], sleep=lambda s: now.__setitem__(0, now[0] + s), state={},
        driver=SimpleNamespace(key=keys.append, type_text=lambda t, **k: typed.append(t),
                               wait_for=lambda *a, **k: None,
                               vnc=SimpleNamespace(click=lambda *a: None)))
    dict((s.name, s.action) for s in bench.speedometer_steps("v"))["run_suite"](ctx)
    assert typed == [bench.SYSTEM_VOLUME]
    return keys


ALERT, DONE = "Graf Test\nwill be skipped.", "The tests are done!"
START = ["super-a", "super-d", "enter"]


@pytest.mark.parametrize("frames, returns", [
    (["", DONE], 1),
    (["", ALERT, "", "", DONE], 2),
    ([ALERT, ALERT, "", DONE], 2),      # a stale frame must not earn a second Return
])
def test_speedometer_presses_return_once_per_dialog(monkeypatch, tmp_path, frames, returns):
    assert _speedometer_run(monkeypatch, tmp_path, frames) == START + ["enter"] * returns


def test_speedometer_without_a_final_dialog_is_unmeasured(monkeypatch, tmp_path):
    with pytest.raises(bench.ocr.OcrUnmeasured):
        _speedometer_run(monkeypatch, tmp_path, ["", ALERT, ""])
