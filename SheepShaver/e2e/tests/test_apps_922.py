"""#2087: offline rows for run_apps_922.py's Sound control panel scorer.

Log lines are copied from real 2026-10-24 runs (see test_audio_922.py for the format). The scorer
takes the line index of the click and of the Quit, so a burst is attributed to the click only if it
falls between them, and any audible burst before the click makes the run UNMEASURED.
"""
import hashlib
import json
import os
import shlex
import shutil
import subprocess
import sys
from pathlib import Path

import pytest
from PIL import Image, ImageDraw

from sse2e.harness_boot import TEST_BOOT_ARG
from sse2e.makefile_text import read_makefile_text
import run_apps_922 as apps
import run_newworld_benchmark as benchmark
import run_photoshop_smoke as photoshop

DISK = "Using SDL/disk audio output"
BURST = ("[AUDIO-OUT] burst=1 start_ms=22686 end_ms=22900 src_frames=10134 out_frames=10134 "
         "peak=25498 sources=native, audible=1 rate=44100 ch=2 driver=sdl3")
MUTED = BURST.replace("out_frames=10134", "out_frames=0").replace("audible=1", "audible=0")
EXIT_OK = ("[AUDIO-OUT] when=exit frames=999424 out_nonsilent=10134 peak=25498 hle_nonsilent=0 "
           "native_nonsilent=10134 suppressed=0 bursts=1 audible_bursts=1 rate=44100 ch=2 "
           "device_open=1 driver=sdl3")
EXIT_CLOSED = EXIT_OK.replace("device_open=1", "device_open=0")


def log(*lines):
    return "\n".join(lines) + "\n"


def test_sound_panel_requires_current_post_open_modal_window():
    sound = "[APP] frontApp='Sound' modal=1 win=0xe3ba6f0 title='Sound' ticks=3067"
    finder = "[APP] frontApp='Finder' modal=0 win=0x1046270 title='Sound' ticks=3069"
    accepted = apps._sound_panel_front(log(finder, sound, "[HB 50s]"), 1)
    assert accepted and accepted.win == "0xe3ba6f0" and accepted.ticks == 3067
    assert apps._sound_panel_front(log(sound), 1) is None
    assert apps._sound_panel_front(log(sound, finder), 0) is None
    assert apps._sound_panel_front(log(sound.replace("modal=1", "modal=0")), 0) is None
    assert apps._sound_panel_front(log(sound.replace("0xe3ba6f0", "0x00000000")), 0) is None
    assert apps._sound_panel_front(log(sound.replace("title='Sound'", "title=''")), 0) is None


def test_sound_panel_frame_requires_layout_and_intact_click_region(tmp_path, monkeypatch):
    frame = Image.new("RGB", (640, 480), "white")
    title = (0, 0, 2, 2)
    slider = (375, 376, 378, 379)
    frame.putpixel((376, 377), (0, 0, 0))
    monkeypatch.setattr(apps, "SOUND_PANEL_REGIONS", tuple(
        (rect, hashlib.sha256(frame.crop(rect).tobytes()).hexdigest())
        for rect in (title, slider)))
    path = tmp_path / "frame.png"
    frame.save(path)
    assert apps._sound_panel_frame_matches(path)
    frame.putpixel((376, 377), (255, 255, 255))
    frame.save(path)
    assert not apps._sound_panel_frame_matches(path)
    frame.crop((0, 0, 639, 480)).save(path)
    assert not apps._sound_panel_frame_matches(path)


def test_sound_panel_snapshot_requires_current_window_or_suspect_fallback():
    bounds = {"left": 119, "top": 46, "right": 519, "bottom": 393}
    window = {"index": 0, "ptr": "0x0e3ba6f0", "title": "Sound", "visible": True,
              "active": True, "contentBounds": bounds, "structBounds": bounds}

    def verdict(**changes):
        snap = apps.uidump.Snapshot({"screen": {"width": 640, "height": 480},
                                     "frontWindowIndex": 0, "windows": [window | changes]})
        return apps._sound_panel_snapshot_matches(snap, "0xe3ba6f0")

    assert verdict() is True
    assert verdict(ptr="0x0e3ba2f0") is False
    assert verdict(active=False) is False
    assert verdict(suspect=True, title="") is None
    assert verdict(contentBounds=bounds | {"bottom": 370}) is False


def test_click_burst_with_agreeing_pcm_passes():
    text = log(DISK, "[APP] a", "[APP] b", BURST, "[APP] c", EXIT_OK)
    r = apps.score_sound_panel(text, click_line=2, quit_line=5, pcm_nonzero=10184)
    assert r["verdict"] == "PASS", r


def test_burst_only_before_click_is_fail():
    text = log(DISK, BURST, "[APP] a", "[APP] b", EXIT_OK)
    r = apps.score_sound_panel(text, click_line=2, quit_line=4, pcm_nonzero=10184)
    assert r["verdict"] == "FAIL", r


def test_audible_burst_before_click_is_unmeasured_not_pass():
    text = log(DISK, BURST, "[APP] a", BURST, "[APP] b", EXIT_OK)
    r = apps.score_sound_panel(text, click_line=2, quit_line=5, pcm_nonzero=10184)
    assert r["verdict"] == "UNMEASURED", r


def test_muted_burst_is_fail():
    text = log(DISK, "[APP] a", MUTED, "[APP] b", EXIT_OK)
    r = apps.score_sound_panel(text, click_line=1, quit_line=4, pcm_nonzero=10184)
    assert r["verdict"] == "FAIL", r


def test_no_receipt_device_pcm_or_click_is_unmeasured():
    base = log(DISK, "[APP] a", BURST, EXIT_OK)
    assert apps.score_sound_panel(log(DISK, BURST), 1, 2, 1)["verdict"] == "UNMEASURED"
    closed = log(DISK, "[APP] a", BURST, EXIT_CLOSED)
    assert apps.score_sound_panel(closed, 1, 3, 1)["verdict"] == "UNMEASURED"
    assert apps.score_sound_panel(base, 1, 3, None)["verdict"] == "UNMEASURED"
    assert apps.score_sound_panel(base, -1, 3, 10184)["verdict"] == "UNMEASURED"
    assert apps.score_sound_panel(log("x", BURST, EXIT_OK), 0, 2, 10184)["verdict"] == "UNMEASURED"


def test_instruments_disagreeing_is_fail():
    text = log(DISK, "[APP] a", BURST, EXIT_OK)
    assert apps.score_sound_panel(text, 1, 3, 0)["verdict"] == "FAIL"
    assert apps.score_sound_panel(text, 1, 3, 100)["verdict"] == "FAIL"


@pytest.mark.parametrize(("target", "runner", "lane"), [
    ("e2e-simpletext-922", "run_apps_922.py", "simpletext"),
    ("e2e-clipboard-922", "run_apps_922.py", "clipboard"),
    ("e2e-sound-panel-922", "run_apps_922.py", "sound-panel"),
    ("e2e-newworld-appleworks", "run_appleworks_smoke.py", None),
])
def test_shared_app_admission_is_in_the_make_recipe(target, runner, lane):
    lines = read_makefile_text(apps.HERE.parent / "Makefile").splitlines()
    prefix, = [line for line in lines if line.startswith("NS_E2E_ADMIT = ")]
    assert shlex.split(prefix.split("=", 1)[1]) == [
        "bash", "../tools/core/ns-boot-lock.sh", "shared", "--purpose",
        "make $@ ($(CURDIR))", "--",
    ]
    rule, = [i for i, line in enumerate(lines) if line.startswith(f"{target}:")]
    recipe = shlex.split(lines[rule + 1])
    assert recipe[:6] == [
        "cd", "e2e", "&&", "$(NS_E2E_ADMIT)", ".venv/bin/python", runner,
    ]
    if lane is not None:
        assert recipe[6] == lane
    else:
        assert recipe[6] == "--shared-slot"


@pytest.mark.parametrize(("lane", "wrapper_line"), [
    ("simpletext", "ss-slot-boot: ERROR: --exclusive under a SHARED ns-boot-lock admission"),
    ("sound-panel", "ss-slot-boot: ERROR: slot unavailable"),
    ("simpletext", "ss-slot-boot: waiting for admission"),
])
def test_unleased_launcher_reports_its_own_refusal_and_cleans_clone(
        lane, wrapper_line, isolated_media, admitted_parent, monkeypatch, tmp_path, capsys):
    source = tmp_path / "source.dsk"
    source.write_bytes(b"offline fixture")
    monkeypatch.setenv("NS_E2E_APPS922_DISK", str(source))
    monkeypatch.setenv("NS_SLOTS_ROOT", str(tmp_path / "slots"))
    monkeypatch.setattr(apps, "_clone_disk", shutil.copyfile)
    monkeypatch.setattr(apps.tempfile, "tempdir", str(tmp_path))

    # Exercise the real drain thread and lease wait with a private failing relay.
    # The launch-looking line must never bind a lease or authorize a boot-log read.
    relay = tmp_path / "sheep"
    relay.write_text("#!/bin/sh\n"
                     "printf '%s\\n' 'ss-slot-boot: launching → /other/run/boot.log'\n"
                     f"printf '%s\\n' {shlex.quote(wrapper_line)} >&2\n"
                     "exit 2\n")
    relay.chmod(0o700)
    monkeypatch.setattr(benchmark, "SHEEP", relay)

    artifacts = tmp_path / "artifacts"
    assert apps.main([lane, "--artifact-dir", str(artifacts), "--native-nvram", "off",
                      "--guest-su-schedule", "as-installed"]) == 4
    result = json.loads((artifacts / "result.json").read_text())
    assert result["verdict"] == "INCONCLUSIVE"
    reason = result["lease_refusal"]
    if wrapper_line.startswith("ss-slot-boot: ERROR:"):
        assert reason == wrapper_line
    else:
        assert reason.startswith("no slot lease from this invocation")
    assert f"{apps._verdict_prefix(lane)}: INCONCLUSIVE {reason}" in capsys.readouterr().out
    assert not (artifacts / "ui" / "slot-identity.json").exists()
    assert not (artifacts / "emulator.log").exists()
    assert list(tmp_path.glob(f"ns-{lane}-*")) == []
    assert source.read_bytes() == b"offline fixture"


def test_unbound_relay_that_ignores_term_keeps_private_clone(
        isolated_media, admitted_parent, monkeypatch, tmp_path):
    source = tmp_path / "source.dsk"
    source.write_bytes(b"offline fixture")
    monkeypatch.setenv("NS_E2E_APPS922_DISK", str(source))
    monkeypatch.setattr(apps, "_clone_disk", shutil.copyfile)
    monkeypatch.setattr(apps.tempfile, "tempdir", str(tmp_path))
    events = []

    class StubbornRelay:
        pid = 101
        stdout = iter(())

        def poll(self):
            return None

        def terminate(self):
            events.append("term")

        def wait(self, timeout):
            events.append(timeout)
            raise subprocess.TimeoutExpired("relay", timeout)

        def kill(self):
            pytest.fail("no SIGKILL without a bound lease")

    def missing_lease(*args, **kwargs):
        raise benchmark.LifecycleLeaseNotPublished("test relay never published a lease")

    monkeypatch.setattr(benchmark.subprocess, "Popen", lambda *a, **kw: StubbornRelay())
    monkeypatch.setattr(benchmark, "wait_for_lifecycle_lease", missing_lease)
    artifacts = tmp_path / "artifacts"
    assert apps.main(["simpletext", "--artifact-dir", str(artifacts), "--native-nvram", "off",
                      "--guest-su-schedule", "as-installed"]) == 4
    result = json.loads((artifacts / "result.json").read_text())
    assert result["verdict"] == "INCONCLUSIVE"
    assert result["lease_refusal"] == "test relay never published a lease"
    assert "still running" in result["unbound_relay_cleanup"]
    retained = Path(result["cleanup_pending"]) / "system.dsk"
    assert retained.read_bytes() == source.read_bytes()
    assert not retained.samefile(source)
    assert events == ["term", 15.0]


# Media tests exercise the real declaration/resolver. Production-clone cases use
# macOS cp -c; portable fixture-copy cases cover wiring on Linux CI. The runner
# boundary is fake: these are offline preparation evidence, never guest acceptance.
@pytest.fixture
def isolated_media(monkeypatch, tmp_path):
    monkeypatch.delenv("NS_E2E_SLOT", raising=False)
    monkeypatch.delenv("NS_E2E_APPS922_DISK", raising=False)
    monkeypatch.delenv("NS_SHEEP_DISK_APPS_922", raising=False)
    monkeypatch.setenv("NS_SHEEP_ASSETS_IGNORE_STAGED", apps.DISK_ASSET)
    monkeypatch.setattr(apps.sheep_assets, "USER_CONFIG_PATH", tmp_path / "no-config.toml")


@pytest.fixture
def admitted_parent(monkeypatch, tmp_path):
    # #62: a real ns_flock holder, as the boot wrappers publish it, held by this
    # process on behalf of a pretend ancestor pid. The retired token*/owner
    # layout this used to fabricate is written by no wrapper.
    from sse2e.session import ns_flock
    pools = []

    def release():
        while pools:
            pools.pop().release()

    def claim(mode="shared", pid=202):
        release()
        monkeypatch.setattr(photoshop, "_ancestor_pids", lambda: {os.getpid(), 202})
        monkeypatch.setenv("NS_BOOT_ADMITTED", mode)
        root = tmp_path / "boot-flock"
        monkeypatch.setenv("NS_BOOT_FLOCK_ROOT", str(root))
        pool = ns_flock.FlockPool(root, mode=mode, cap=8, owner_pid=pid,
                                  purpose="app smoke test")
        assert pool.acquire(wait_s=5)
        pools.append(pool)
        return root / "holders" / str(pid)
    claim.release = release
    claim()
    yield claim
    release()


@pytest.mark.parametrize("mode", ["shared", "exclusive"])
@pytest.mark.parametrize("slot", [None, 6])
def test_app_admission_binds_ancestor_and_leaves_auto_slot_to_wrapper(
        mode, slot, admitted_parent, tmp_path, monkeypatch):
    claim = admitted_parent(mode)
    commands = []

    class RefusedRelay:
        stdout = iter(())
        pid = 17

        def poll(self):
            return 2

    def fake_popen(command, **kwargs):
        commands.append(command)
        return RefusedRelay()

    def missing_lease(*args, **kwargs):
        raise benchmark.LifecycleLeaseNotPublished("no fixture lease")

    monkeypatch.setattr(benchmark.subprocess, "Popen", fake_popen)
    monkeypatch.setattr(benchmark, "wait_for_lifecycle_lease", missing_lease)
    for _ in range(2):
        runner = benchmark.SlotRunner(
            tmp_path / "disk", tmp_path / "ui", slot,
            slot_exclusive=False, functional_admission=True)
        assert runner.boot_admission == {"mode": mode, "token": str(claim), "owner_pid": 202,
                                         "purpose": "app smoke test"}
        with pytest.raises(benchmark.LifecycleLeaseNotPublished, match="no fixture lease"):
            runner.start()
    assert commands[0][commands[0].index("--label") + 1] != commands[1][commands[1].index("--label") + 1]
    for command in commands:
        assert "--exclusive" not in command
        assert command[command.index("--") + 1:] == ([TEST_BOOT_ARG] if slot is None
                                                      else [TEST_BOOT_ARG, "--slot", str(slot)])


@pytest.mark.parametrize("mode", ["shared", "exclusive"])
def test_app_admission_refuses_foreign_or_missing_ownership(
        mode, admitted_parent, tmp_path, monkeypatch):
    claim = admitted_parent(mode, pid=303)

    def runner():
        return benchmark.SlotRunner(tmp_path / "disk", tmp_path / "ui", None,
                                    slot_exclusive=False, functional_admission=True)

    with pytest.raises(benchmark.LifecycleLeaseNotPublished, match=f"ancestor-owned {mode}"):
        runner()
    admitted_parent.release()
    with pytest.raises(benchmark.LifecycleLeaseNotPublished, match=f"ancestor-owned {mode}"):
        runner()
    monkeypatch.delenv("NS_BOOT_ADMITTED")
    with pytest.raises(benchmark.LifecycleLeaseNotPublished, match="outer ns-boot-lock"):
        runner()


@pytest.mark.parametrize("lane", ["sound-panel", "simpletext"])
@pytest.mark.parametrize("route", ["repo", "user", "sheep", "override"])
@pytest.mark.parametrize("clone_mode", [
    "fixture-copy",
    pytest.param("production-clone", marks=pytest.mark.skipif(
        sys.platform != "darwin", reason="production clone requires macOS cp -c")),
])
def test_both_lanes_prepare_private_clone(
        lane, route, clone_mode, isolated_media, monkeypatch, tmp_path):
    if clone_mode == "fixture-copy":
        monkeypatch.setattr(apps, "_clone_disk", shutil.copyfile)
    source = tmp_path / "source.dsk"
    original = b"offline fixture, not a bootable image"
    source.write_bytes(original)
    if route == "sheep":
        monkeypatch.setenv("NS_SHEEP_DISK_APPS_922", str(source))
    elif route == "override":
        monkeypatch.setenv("NS_E2E_APPS922_DISK", str(source))
        monkeypatch.setenv("NS_SHEEP_DISK_APPS_922", str(tmp_path / "missing"))
    else:
        monkeypatch.delenv("NS_SHEEP_ASSETS_IGNORE_STAGED")
        repo = tmp_path / "assets"
        repo.mkdir()
        monkeypatch.setattr(apps.sheep_assets, "REPO_ASSETS_DIR", repo)
        if route == "repo":
            spec = apps.sheep_assets.load_manifest()[0][apps.DISK_ASSET]
            source.rename(repo / spec.filename)
            source = repo / spec.filename
        else:
            config = tmp_path / "config.toml"
            config.write_text(f'[paths]\ndisk-apps-922 = "{source}"\n')
            monkeypatch.setattr(apps.sheep_assets, "USER_CONFIG_PATH", config)

    class OfflineRunner:
        def __init__(self, media, dump_dir, slot, **kwargs):
            self.media = media
            self.boot_admission = {"mode": "shared"}
            assert slot is None
            assert kwargs["slot_exclusive"] is False
            assert kwargs["functional_admission"] is True

        def start(self):
            assert self.media != source
            assert not self.media.samefile(source)
            assert self.media.read_bytes() == original
            self.media.write_bytes(b"private guest-side mutation")

        guard = None

        def stop_for_cleanup(self, work, result):
            pass

    monkeypatch.setattr(apps, "SlotRunner", OfflineRunner)
    monkeypatch.setattr(apps, "_refresh_failure", lambda *a, **kw: None)
    reached = []

    def stop_after_preparation(runner, artifacts, result, **kwargs):
        reached.append((runner.media, result.copy()))
        # End before any VNC/guest interaction; this sentinel is deliberately FAIL.
        raise RuntimeError("offline preparation boundary reached")

    monkeypatch.setattr(apps, "_ready", stop_after_preparation)
    # Avoid the guest failure log path on the deliberately minimal offline runner.
    def report(runner, artifacts, result, exc, **kwargs):
        result.update(verdict="FAIL", error=str(exc))
        apps._write_result(artifacts, result)
        return 1
    monkeypatch.setattr(apps, "_report_failure", report)
    out = tmp_path / "result"
    # The fixture is not an HFS+ image, so the #3011 schedule edit (default `off`) cannot run on
    # it; this test is about the private clone, so it declares `as-installed`.
    assert apps.main([lane, "--artifact-dir", str(out), "--native-nvram", "off",
                      "--guest-su-schedule", "as-installed"]) == 1
    assert len(reached) == 1
    media, result = reached[0]
    assert result["source_disk"] == str(source.resolve())
    assert result["source_sha256"] == apps.file_sha256(source)
    assert source.read_bytes() == original
    assert not media.exists()  # private work cleaned after the stopped fake runner


@pytest.mark.parametrize("lane", ["sound-panel", "simpletext"])
@pytest.mark.parametrize("route", ["absent", "sheep-missing", "override-missing"])
def test_missing_media_retains_unmeasured_subprocess(lane, route, tmp_path):
    home = tmp_path / "empty-home"
    home.mkdir()
    env = {k: v for k, v in os.environ.items()
           if not k.startswith(("NS_SHEEP_", "NS_E2E_APPS922_"))}
    env.update(HOME=str(home), NS_SHEEP_ASSETS_IGNORE_STAGED=apps.DISK_ASSET)
    if route != "absent":
        env.pop("NS_SHEEP_ASSETS_IGNORE_STAGED")
    if route == "sheep-missing":
        env["NS_SHEEP_DISK_APPS_922"] = str(tmp_path / "nonexistent.dsk")
    elif route == "override-missing":
        env["NS_E2E_APPS922_DISK"] = str(tmp_path / "nonexistent.dsk")
        fallback = tmp_path / "present-but-must-not-use.dsk"
        fallback.write_bytes(b"must not be cloned")
        env["NS_SHEEP_DISK_APPS_922"] = str(fallback)
    out = tmp_path / "artifacts"
    run = subprocess.run([sys.executable, str(Path(apps.__file__).resolve()), lane,
                          "--artifact-dir", str(out), "--native-nvram", "off"],
                         env=env, capture_output=True, text=True, timeout=30)
    assert run.returncode == 4, run.stdout + run.stderr
    result = json.loads((out / "result.json").read_text())
    assert result["verdict"] == "UNMEASURED"
    assert result["lane"] == lane
    assert "missing asset disk-apps-922" in result["error"]
    assert "UNMEASURED:" in run.stdout
    assert f"artifacts: {out}" in run.stdout
    assert not (out / "ui").exists()  # refusal precedes runner construction
    assert list(home.iterdir()) == []


def test_clone_error_remains_fail(isolated_media, monkeypatch, tmp_path):
    source = tmp_path / "source.dsk"
    source.write_bytes(b"source")
    monkeypatch.setenv("NS_E2E_APPS922_DISK", str(source))
    def refuse_clone(*args):
        raise RuntimeError("clone unavailable")
    monkeypatch.setattr(apps, "_clone_disk", refuse_clone)
    out = tmp_path / "artifacts"
    assert apps.main(["simpletext", "--artifact-dir", str(out), "--native-nvram", "off"]) == 1
    result = json.loads((out / "result.json").read_text())
    assert result["verdict"] == "FAIL"
    assert result["error"] == "clone unavailable"


@pytest.mark.parametrize("failing_wait", ["ready", "finder-answer"])
def test_ready_failure_closes_vnc_before_raising(failing_wait, monkeypatch, tmp_path, virtual_time):
    # PK-14 (#2851) st-P: _ready raised after Vnc() started vncdotool's non-daemon reactor,
    # before the lane stored it in ctx, so nothing closed it and the runner hung in
    # Py_Finalize after printing FAIL. The connection must be closed on the failure path.
    events = []

    class FakeVnc:
        def __init__(self, port):
            events.append("open")

        def close(self, **kwargs):
            events.append("close")

    class FakeRunner:
        def attach_console(self, *_args, **_kwargs):
            return FakeVnc(5999)

    monkeypatch.setattr(apps, "_validate_provenance", lambda runner: ({}, {}, {}))
    clock = virtual_time(apps)
    monkeypatch.setattr(apps, "_capture", lambda *a, **kw: None)
    monkeypatch.setattr(apps, "_await_window_restoration", lambda runner: 0.0)
    monkeypatch.setattr(apps.drive, "_await_ready",
                        lambda *a, **kw: failing_wait != "ready")

    def finder_silent(runner):
        raise RuntimeError("Finder did not answer a UI snapshot within 90s of READY")
    if failing_wait == "finder-answer":
        monkeypatch.setattr(apps, "_await_finder_answers", finder_silent)
    with pytest.raises(RuntimeError):
        apps._ready(FakeRunner(), tmp_path, {})
    assert events == ["open", "close"]
    assert clock.now == (0.0 if failing_wait == "ready" else 4.0)


def test_ready_success_leaves_vnc_open_for_the_lane(monkeypatch, tmp_path, virtual_time):
    events = []

    class FakeVnc:
        def __init__(self, port):
            events.append("open")

        def close(self, **kwargs):
            events.append("close")

    class FakeRunner:
        def attach_console(self, *_args, **_kwargs):
            return FakeVnc(5999)

    monkeypatch.setattr(apps, "_validate_provenance", lambda runner: ({}, {}, {}))
    clock = virtual_time(apps)
    monkeypatch.setattr(apps, "_capture", lambda *a, **kw: None)
    monkeypatch.setattr(apps, "_await_window_restoration", lambda runner: 0.0)
    monkeypatch.setattr(apps, "_await_finder_answers", lambda runner: 0.0)
    monkeypatch.setattr(apps.drive, "_await_ready", lambda *a, **kw: True)
    assert isinstance(apps._ready(FakeRunner(), tmp_path, {}), FakeVnc)
    assert events == ["open"]
    assert clock.now == 4.0


# --- #3399: transient Finder / Control Strip bounce after Sound Control Panel opens ---

_I3399_PREFIX = (
    "[APP] frontApp='Finder' modal=0 win=0x923990 title='Control Panels' ticks=2801",
    "[AUDIO-AWACS] native dispatcher bridge offset=0x38b4 resource-size=23780",
)
_I3399_SOUND_2823 = "[APP] frontApp='Sound' modal=1 win=0xf0c28e0 title='Sound' ticks=2823"
_I3399_FINDER_2825 = "[APP] frontApp='Finder' modal=0 win=0x923990 title='Control Panels' ticks=2825"
_I3399_SOUND_2825 = "[APP] frontApp='Sound' modal=1 win=0xf0c28e0 title='Sound' ticks=2825"
_I3399_FINDER_2838 = "[APP] frontApp='Finder' modal=0 win=0x923990 title='Control Panels' ticks=2838"
_I3399_SOUND_2848 = "[APP] frontApp='Sound' modal=1 win=0xf0c28e0 title='Sound' ticks=2848"
_I3399_CLOCK_3108 = (
    "[GUEST-CLOCK] host_us=554440339368 ticks=3108 unix60=301 mode68k=0 guest60=1 "
    "owner=guest dec=5743 paced_us=554440336681"
)
_I3399_FINDER_3139 = "[APP] frontApp='Finder' modal=0 win=0x923990 title='Control Panels' ticks=3139"
_I3399_SOUND_3148 = "[APP] frontApp='Sound' modal=1 win=0xf0c28e0 title='Sound' ticks=3148"
_CONTROL_STRIP_2826 = (
    "[APP] frontApp='Control Strip Extension' modal=0 win=0xf496ac0 title='' ticks=2826"
)


class _SequenceRunner:
    def __init__(self, logs: list[str], *, running: list[bool] | None = None):
        self._logs = list(logs)
        self._running = list(running) if running is not None else None
        self.reads = 0

    def is_running(self) -> bool:
        if self._running is None:
            return True
        return self._running.pop(0) if len(self._running) > 1 else self._running[0]

    def log_text(self) -> str:
        self.reads += 1
        return self._logs.pop(0) if len(self._logs) > 1 else self._logs[0]


def test_await_sound_panel_front_replays_issue_3399_finder_alternation():
    """Exact replay of #3399 ticks=2823..2848 (and post-dwell 3139..3148) Sound/Finder flaps."""
    open_line = len(_I3399_PREFIX)
    read1 = log(*_I3399_PREFIX, _I3399_SOUND_2823, _I3399_FINDER_2825)
    read2 = log(*_I3399_PREFIX, _I3399_SOUND_2823, _I3399_FINDER_2825,
                _I3399_SOUND_2825, _I3399_FINDER_2838)
    read3 = log(*_I3399_PREFIX, _I3399_SOUND_2823, _I3399_FINDER_2825,
                _I3399_SOUND_2825, _I3399_FINDER_2838, _I3399_SOUND_2848)

    # Point-in-time _sound_panel_front() must remain strict on the mid-flap snapshots.
    assert apps._sound_panel_front(read1, open_line) is None
    assert apps._sound_panel_front(read2, open_line) is None

    runner = _SequenceRunner([read1, read2, read3])
    sleeps: list[float] = []
    clock = [0.0]

    def fake_sleep(dt: float) -> None:
        sleeps.append(dt)
        clock[0] += dt

    front, witnessed_log = apps._await_sound_panel_front(
        runner, open_line, monotonic=lambda: clock[0], sleep=fake_sleep,
    )
    assert front.app == "Sound" and front.win == "0xf0c28e0" and front.ticks == 2848
    assert witnessed_log == read3
    assert len(sleeps) == 2 and all(dt == pytest.approx(apps._SOUND_FRONT_POLL_S) for dt in sleeps)

    # Post-dwell bounce ~300 ticks later (ticks=3139 -> 3148) must also recover with expected_win.
    post_dwell_flap = read3 + log(_I3399_CLOCK_3108, _I3399_FINDER_3139)
    post_dwell_back = post_dwell_flap + log(_I3399_SOUND_3148)
    runner2 = _SequenceRunner([post_dwell_flap, post_dwell_back])
    sleeps2: list[float] = []
    latest, final_log = apps._await_sound_panel_front(
        runner2, open_line, expected_win=front.win,
        monotonic=lambda: clock[0], sleep=lambda dt: sleeps2.append(dt),
    )
    assert latest.win == "0xf0c28e0" and latest.ticks == 3148
    assert final_log == post_dwell_back
    assert len(sleeps2) == 1


def test_await_sound_panel_front_tolerates_transient_control_strip_and_partial_line():
    open_line = len(_I3399_PREFIX)
    cs_flap = log(*_I3399_PREFIX, _I3399_SOUND_2823, _CONTROL_STRIP_2826)
    partial = log(*_I3399_PREFIX, _I3399_SOUND_2823) + "[APP] frontApp='Sound' modal=1 win=0xf0c"
    recovered = log(*_I3399_PREFIX, _I3399_SOUND_2823, _CONTROL_STRIP_2826, _I3399_SOUND_2848)

    assert apps._sound_panel_front(cs_flap, open_line) is None
    assert apps._sound_panel_front(partial, open_line) is None

    runner = _SequenceRunner([cs_flap, partial, recovered])
    sleeps: list[float] = []
    front, _ = apps._await_sound_panel_front(
        runner, open_line, monotonic=lambda: 0.0, sleep=lambda dt: sleeps.append(dt),
    )
    assert front.win == "0xf0c28e0" and front.ticks == 2848
    assert len(sleeps) == 2

    # Control Strip Extension with a non-empty title fails closed immediately.
    titled_cs = log(
        *_I3399_PREFIX, _I3399_SOUND_2823,
        _CONTROL_STRIP_2826.replace("title=''", "title='Unexpected'"),
    )
    bad_runner = _SequenceRunner([titled_cs])
    with pytest.raises(RuntimeError, match="Sound control panel lost its front-window witness"):
        apps._await_sound_panel_front(
            bad_runner, open_line, monotonic=lambda: 0.0, sleep=lambda _: pytest.fail("no retry"),
        )
    assert bad_runner.reads == 1


def test_await_sound_panel_front_fails_closed_on_closed_sound_panel():
    """Observed post-Cmd-W Finder/Control Strip cycling (>2 non-Sound events) fails immediately."""
    open_line = len(_I3399_PREFIX)
    closed_cycle = log(
        *_I3399_PREFIX,
        _I3399_SOUND_2848,
        "[APP] frontApp='Finder' modal=0 win=0x90eed0 title='Control Panels' ticks=3631",
        "[APP] frontApp='Control Strip Extension' modal=0 win=0xf496ac0 title='' ticks=3642",
        "[APP] frontApp='Finder' modal=0 win=0x90eed0 title='Control Panels' ticks=3643",
    )
    runner = _SequenceRunner([closed_cycle])
    with pytest.raises(RuntimeError, match="Sound control panel lost its front-window witness"):
        apps._await_sound_panel_front(
            runner, open_line, monotonic=lambda: 0.0, sleep=lambda _: pytest.fail("must not retry"),
        )
    assert runner.reads == 1

    # Single Finder event whose guest clock has advanced >= 60 ticks also fails immediately.
    stale_guest_clock = log(
        *_I3399_PREFIX,
        _I3399_SOUND_2848,
        "[APP] frontApp='Finder' modal=0 win=0x90eed0 title='Control Panels' ticks=3631",
        "[GUEST-CLOCK] host_us=1 ticks=3691 unix60=301 mode68k=0 guest60=1 owner=guest dec=0 paced_us=1",
    )
    runner2 = _SequenceRunner([stale_guest_clock])
    with pytest.raises(RuntimeError, match="Sound control panel lost its front-window witness"):
        apps._await_sound_panel_front(
            runner2, open_line, monotonic=lambda: 0.0, sleep=lambda _: pytest.fail("must not retry"),
        )
    assert runner2.reads == 1


@pytest.mark.parametrize(("name", "trailing_lines"), [
    ("persistent-other-app", (
        "[APP] frontApp='SimpleText' modal=0 win=0x123456 title='Untitled' ticks=2826",
    )),
    ("finder-modal-dialog", (
        "[APP] frontApp='Finder' modal=1 win=0x922470 title='' ticks=2826",
    )),
    ("modal-then-finder", (
        "[APP] frontApp='Finder' modal=1 win=0x922470 title='' ticks=2826",
        "[APP] frontApp='Finder' modal=0 win=0x923990 title='Control Panels' ticks=2827",
    )),
    ("sound-error-modal", (
        "[APP] frontApp='Sound' modal=1 win=0xf0c9999 title='Alert' ticks=2826",
    )),
    ("guest-reset", (
        "[CUDA] authentic guest RESET acknowledged; unwinding CPU",
        "[APP] frontApp='Finder' modal=0 win=0x923990 title='Control Panels' ticks=2826",
    )),
    ("tick-regression", (
        "[APP] frontApp='Finder' modal=0 win=0x923990 title='Control Panels' ticks=2820",
    )),
])
def test_await_sound_panel_front_fails_closed_immediately_on_non_transient_states(
        name, trailing_lines):
    open_line = len(_I3399_PREFIX)
    text = log(*_I3399_PREFIX, _I3399_SOUND_2823, *trailing_lines)
    runner = _SequenceRunner([text])
    with pytest.raises(RuntimeError, match="Sound control panel lost its front-window witness"):
        apps._await_sound_panel_front(
            runner, open_line, monotonic=lambda: 0.0,
            sleep=lambda _: pytest.fail(f"unexpected retry on {name}"),
        )
    assert runner.reads == 1


def test_await_sound_panel_front_fails_closed_on_guest_crash_and_window_drift():
    open_line = len(_I3399_PREFIX)
    crashed = log(
        *_I3399_PREFIX, _I3399_SOUND_2823,
        "SIGSEGV", "  pc 0x50310000", "  ea 0x400000000000",
    )
    assert apps._sound_panel_front(crashed, open_line) is None
    runner = _SequenceRunner([crashed])
    with pytest.raises(RuntimeError, match="guest crashed while confirming Sound control panel"):
        apps._await_sound_panel_front(
            runner, open_line, monotonic=lambda: 0.0, sleep=lambda _: pytest.fail("no retry"),
        )
    assert runner.reads == 1

    drifted = log(
        *_I3399_PREFIX,
        "[APP] frontApp='Sound' modal=1 win=0x0e3ba6f0 title='Sound' ticks=2848",
    )
    runner2 = _SequenceRunner([drifted])
    with pytest.raises(RuntimeError, match="Sound control panel lost its front-window witness"):
        apps._await_sound_panel_front(
            runner2, open_line, expected_win="0xf0c28e0",
            monotonic=lambda: 0.0, sleep=lambda _: pytest.fail("no retry"),
        )
    assert runner2.reads == 1


def test_await_sound_panel_front_fails_closed_past_retry_budget_and_deadline():
    open_line = len(_I3399_PREFIX)
    stuck_finder = log(*_I3399_PREFIX, _I3399_SOUND_2823, _I3399_FINDER_2825)

    # 1. Exhaust retry budget before deadline.
    clock1 = [0.0]
    sleeps1: list[float] = []
    runner1 = _SequenceRunner([stuck_finder])
    with pytest.raises(RuntimeError, match="Sound control panel lost its front-window witness"):
        apps._await_sound_panel_front(
            runner1, open_line, timeout=10.0, max_retries=3, poll_interval=0.13,
            monotonic=lambda: clock1[0],
            sleep=lambda dt: (sleeps1.append(dt), clock1.__setitem__(0, clock1[0] + dt)),
        )
    assert len(sleeps1) == 3
    assert runner1.reads == 4

    # 2. Exhaust wall-clock deadline before retry budget.
    clock2 = [0.0]
    sleeps2: list[float] = []
    runner2 = _SequenceRunner([stuck_finder])
    with pytest.raises(RuntimeError, match="Sound control panel lost its front-window witness"):
        apps._await_sound_panel_front(
            runner2, open_line, timeout=0.3, max_retries=20, poll_interval=0.13,
            monotonic=lambda: clock2[0],
            sleep=lambda dt: (sleeps2.append(dt), clock2.__setitem__(0, clock2[0] + dt)),
        )
    assert clock2[0] == pytest.approx(0.3)
    assert len(sleeps2) == 3
    assert sleeps2[-1] == pytest.approx(0.04)
    assert runner2.reads == 4


def test_await_sound_panel_front_fails_closed_on_emulator_exit():
    open_line = len(_I3399_PREFIX)
    flap = log(*_I3399_PREFIX, _I3399_SOUND_2823, _I3399_FINDER_2825)

    # Exits during transient wait (after first poll).
    runner = _SequenceRunner([flap], running=[True, True, False])
    sleeps: list[float] = []
    with pytest.raises(RuntimeError, match="emulator exited while confirming Sound control panel"):
        apps._await_sound_panel_front(
            runner, open_line, monotonic=lambda: 0.0, sleep=lambda dt: sleeps.append(dt),
        )
    assert len(sleeps) == 1
    assert runner.reads == 1

    # Exits during log_text() settle even if final log ended on Sound.
    settled_sound = log(*_I3399_PREFIX, _I3399_SOUND_2823)
    runner2 = _SequenceRunner([settled_sound], running=[True, False])
    with pytest.raises(RuntimeError, match="emulator exited while confirming Sound control panel"):
        apps._await_sound_panel_front(
            runner2, open_line, monotonic=lambda: 0.0, sleep=lambda _: pytest.fail("no retry"),
        )
    assert runner2.reads == 1


def test_run_sound_panel_replays_issue_3399_flap_end_to_end_and_refuses_closed_panel(
        monkeypatch, tmp_path):
    """Offline end-to-end check of run_sound_panel() across both front-window witnesses."""
    pre_open = log(DISK, "Audio: 44100 Hz, 16-bit, 2 ch", *_I3399_PREFIX)
    flap1 = pre_open + log(_I3399_SOUND_2823, _I3399_FINDER_2825)
    flap2 = flap1 + log(_I3399_SOUND_2825, _I3399_FINDER_2838)
    back1 = flap2 + log(_I3399_SOUND_2848)
    pre_click_flap = back1 + log(_I3399_CLOCK_3108, _I3399_FINDER_3139)
    pre_click_back = pre_click_flap + log(_I3399_SOUND_3148)
    final_log = pre_click_back + log(
        BURST,
        "[APP] frontApp='Finder' modal=0 win=0x923990 title='Control Panels' ticks=3631",
        EXIT_OK,
    )

    class FakeVnc:
        def __init__(self):
            self.clicks: list[tuple[int, int]] = []
            self.keys: list[str] = []

        def held_click(self, x, y, **kwargs):
            self.clicks.append((x, y))

        def key(self, key):
            self.keys.append(key)

        def close(self):
            pass

    class FakeRunner:
        def __init__(self, logs):
            self._logs = list(logs)
            self.dump_dir = tmp_path / "ui"
            self.dump_dir.mkdir(exist_ok=True)
            self.guard = None

        def is_running(self):
            return True

        def verify(self, *, require_live=True):
            pass

        def guarded_client(self, client):
            return client

        def log_text(self):
            return self._logs.pop(0) if len(self._logs) > 1 else self._logs[0]

    bounds = {"left": 119, "top": 46, "right": 519, "bottom": 393}
    sound_snap = apps.uidump.Snapshot({
        "nonce": "snap-3399",
        "screen": {"width": 640, "height": 480},
        "frontWindowIndex": 0,
        "windows": [{
            "index": 0, "ptr": "0x0f0c28e0", "title": "Sound", "visible": True,
            "active": True, "contentBounds": bounds, "structBounds": bounds,
        }],
    })

    # Passing replay: _nlines -> _await_since -> post-open flap1/flap2/back1 -> pre-click flap/back -> quit _nlines.
    runner_ok = FakeRunner([
        pre_open, pre_open + log(_I3399_SOUND_2823),
        flap1, flap2, back1,
        pre_click_flap, pre_click_back,
        final_log,
    ])
    vnc_ok = FakeVnc()
    captures: list[str] = []
    artifacts_ok = tmp_path / "ok"
    artifacts_ok.mkdir()
    result_ok: dict = {"guest_su_schedule": "off", "su_schedule_edit": None}

    monkeypatch.setattr(apps, "_boot", lambda *a, **kw: (runner_ok, tmp_path / "dsk", tmp_path))
    monkeypatch.setattr(apps, "_ready", lambda *a, **kw: vnc_ok)
    monkeypatch.setattr(apps, "_open_finder_path", lambda *a, **kw: None)
    def dispatch(driver, name, *, parent_title, cursor, **kwargs):
        assert (name, parent_title) == ("Sound", "Control Panels")
        return cursor()

    monkeypatch.setattr(apps.finder_mod, "dispatch_open", dispatch)
    monkeypatch.setattr(apps, "_capture", lambda vnc, art, name: captures.append(name))
    monkeypatch.setattr(apps, "_record_pass", lambda *a, **kw: None)
    monkeypatch.setattr(apps.time, "sleep", lambda _: None)
    monkeypatch.setattr(apps.uidump, "snapshot", lambda *a, **kw: sound_snap)

    def fake_shutdown(runner, vnc, artifacts, result, **kwargs):
        pcm_files = list(artifacts.glob("capture-*.pcm"))
        if not pcm_files:
            (artifacts / f"capture-{result['token']}.pcm").write_bytes(b"\x01" * 16)
        return final_log

    monkeypatch.setattr(apps, "_shutdown", fake_shutdown)
    monkeypatch.setattr(apps, "pcm_nonzero_frames", lambda *a, **kw: 10184)

    rc = apps.run_sound_panel(artifacts_ok, result_ok, {"native": None, "su_mode": "off"})
    assert rc == 0
    assert result_ok["verdict"] == "PASS"
    assert result_ok["sound_open_witness"] == {"win": "0xf0c28e0", "ticks": 2848}
    assert result_ok["click_line"] == len(pre_click_back.splitlines())
    assert vnc_ok.clicks == [(376, 377)]
    assert "02-sound-panel" in captures

    # Negative replay: Sound closes persistently after opening -> raises without clicking, still captures 02-sound-panel.
    closed_log = pre_open + log(
        _I3399_SOUND_2823,
        "[APP] frontApp='Finder' modal=0 win=0x923990 title='Control Panels' ticks=2825",
        "[APP] frontApp='Control Strip Extension' modal=0 win=0xf496ac0 title='' ticks=2835",
        "[APP] frontApp='Finder' modal=0 win=0x923990 title='Control Panels' ticks=2836",
    )
    runner_fail = FakeRunner([pre_open, pre_open + log(_I3399_SOUND_2823), closed_log])
    vnc_fail = FakeVnc()
    captures_fail: list[str] = []
    artifacts_fail = tmp_path / "fail"
    artifacts_fail.mkdir()
    monkeypatch.setattr(apps, "_boot", lambda *a, **kw: (runner_fail, tmp_path / "dsk", tmp_path))
    monkeypatch.setattr(apps, "_ready", lambda *a, **kw: vnc_fail)
    monkeypatch.setattr(apps, "_capture", lambda vnc, art, name: captures_fail.append(name))

    with pytest.raises(RuntimeError, match="Sound control panel lost its front-window witness"):
        apps.run_sound_panel(artifacts_fail, {}, {"native": None, "su_mode": "off"})
    assert vnc_fail.clicks == []
    assert "02-sound-panel" in captures_fail


def test_shutdown_scores_either_vm_policy_but_not_disagreeing_receipts(monkeypatch, tmp_path):
    """#3451: the functional lanes follow the default VM policy. Either policy passes, but a
    guest-controlled policy with a hybrid decline (or a missing policy) does not."""
    from types import SimpleNamespace

    vm_on = ("[VM-STATE] policy=guest-controlled source=default(scope=exact-v02.28/coherent/"
             "256MiB) (#1897, #3451)\n[VM-STATE] state=guest-controlled source=x (#1897)\n")
    hybrid = ("[VM-STATE] policy=hybrid source=NS_M18_GUEST_VM_OFF=1 (#1897, #3451)\n"
              "[VM-STATE] decision=declined disk-asked-for-VM (#1897)\n"
              "[VM-STATE] state=hybrid source=x (#1897)\n")
    monkeypatch.setattr(apps.drive, "clean_shutdown", lambda code, log: True)
    boot_log = tmp_path / "boot.log"
    boot_log.write_text("")

    def run(log):
        runner = SimpleNamespace(request_shutdown=lambda: None, wait=lambda t: 0,
                                 log_text=lambda: log, boot_log=boot_log, native=None)
        result = {}
        apps._shutdown(runner, SimpleNamespace(close=lambda: None), tmp_path, result)
        return result

    assert run(vm_on)["vm"]["label"] == "vm-on(guest-controlled, not started)"
    assert run(hybrid)["vm"]["label"] == "vm-off(hybrid, declined)"
    for bad in (vm_on + "[VM-STATE] decision=declined disk-asked-for-VM (#1897)\n", ""):
        with pytest.raises(RuntimeError, match="VM receipts disagree"):
            run(bad)


def test_apps_922_and_audio_receipt_have_zero_cross_runner_imports():
    import ast
    e2e = Path(apps.__file__).resolve().parent
    for path in (e2e / "run_apps_922.py", e2e / "sse2e" / "audio_receipt.py"):
        tree = ast.parse(path.read_text(encoding="utf-8"), filename=str(path))
        imported = []
        for node in ast.walk(tree):
            if isinstance(node, ast.Import):
                imported.extend(alias.name.split(".")[0] for alias in node.names)
            elif isinstance(node, ast.ImportFrom) and node.module:
                imported.append(node.module.split(".")[0])
        assert not [m for m in imported if m.startswith("run_")], path


def test_simpletext_activity_uses_finder_and_file_dialog_without_blind_sleeps(monkeypatch, tmp_path):
    def make_snap(title, *, menu_titles=("File", "Edit", "Special"), modal=False, dialog=False,
                  items=(), extra_windows=(), nonce="n1", fg=None, ptr="0x1000"):
        menus = [{"title": t, "items": []} for t in menu_titles]
        win = {
            "index": 0, "ptr": ptr, "title": title, "visible": True, "active": True,
            "collapsed": False, "suspect": False, "isDialog": dialog, "windowClass": "dialog" if dialog else "document",
            "role": "desktop" if title == "Desktop" else None,
            "contentBounds": {"left": 0, "top": 20, "right": 640, "bottom": 480},
            "structBounds": {"left": 0, "top": 20, "right": 640, "bottom": 480},
            "items": list(items),
        }
        windows = [win, *extra_windows]
        raw = {
            "nonce": nonce,
            "ticks": 100,
            "screen": {"width": 640, "height": 480},
            "modalActive": modal,
            "frontWindowIsDialogRecord": dialog,
            "frontWindowIndex": 0,
            "windows": windows,
            "menuBar": {"menus": menus},
        }
        if fg is not None:
            raw["foregroundProcess"] = fg
        return apps.uidump.Snapshot(raw)

    save_items = [
        {"index": 0, "type": "editText", "text": "untitled", "enabled": True, "hidden": False, "actionable": True,
         "rect": {"left": 100, "top": 100, "right": 260, "bottom": 120},
         "liveState": "live", "live": {"source": "TERecord", "focused": True, "text": "untitled", "complete": True}},
        {"index": 1, "type": "button", "text": "Save", "enabled": True, "hidden": False, "actionable": True,
         "rect": {"left": 300, "top": 180, "right": 370, "bottom": 200}},
        {"index": 2, "type": "button", "text": "Cancel", "enabled": True, "hidden": False, "actionable": True,
         "rect": {"left": 210, "top": 180, "right": 280, "bottom": 200}},
    ]
    save_named_items = [
        {**save_items[0], "text": apps.SAVE_NAME,
         "live": {"source": "TERecord", "focused": True, "text": apps.SAVE_NAME, "complete": True}},
        save_items[1],
        save_items[2],
    ]
    apps_folder_win = {
        "index": 1, "ptr": "0x2000", "title": "Applications (Mac OS 9)", "visible": True,
        "active": False, "collapsed": False, "suspect": False, "isDialog": False,
        "windowClass": "document", "contentBounds": {"left": 20, "top": 40, "right": 320, "bottom": 300},
        "structBounds": {"left": 20, "top": 40, "right": 320, "bottom": 300}, "items": [],
    }
    snaps = iter([
        make_snap("Desktop", nonce="s1"),
        make_snap("Desktop", nonce="s2"),
        make_snap("Desktop", nonce="s2-pre-open"),
        make_snap("untitled", nonce="s3"),
        make_snap("untitled", nonce="s4"),
        make_snap("untitled", nonce="s4-pre-open"),
        make_snap("Applications (Mac OS 9)", nonce="s5"),
        make_snap("Applications (Mac OS 9)", nonce="s6"),
        make_snap("Applications (Mac OS 9)", nonce="s6-pre-open"),
        make_snap("untitled", menu_titles=("File", "Edit"), nonce="s7", ptr="0x4000"),
        make_snap("untitled", menu_titles=("File", "Edit"), nonce="s8", ptr="0x4000"),
        make_snap("Save", menu_titles=("File", "Edit"), modal=True, dialog=True, items=save_items, nonce="s9", ptr="0x3000"),
        make_snap("Save", menu_titles=("File", "Edit"), modal=True, dialog=True, items=save_named_items, nonce="s10", ptr="0x3000"),
        make_snap(apps.SAVE_NAME, menu_titles=("File", "Edit"), nonce="s11", ptr="0x4000"),
        make_snap(apps.SAVE_NAME, menu_titles=("File", "Edit"), nonce="s12", ptr="0x4000"),
        make_snap("Applications (Mac OS 9)", extra_windows=[apps_folder_win], nonce="s13"),
        make_snap("Applications (Mac OS 9)", extra_windows=[apps_folder_win], nonce="s14"),
        make_snap("Applications (Mac OS 9)", extra_windows=[apps_folder_win], nonce="s15"),
    ])

    keys: list[str] = []
    typed: list[str] = []
    clicks: list[tuple[int, int, float]] = []
    log_lines = [
        "[APP] frontApp='Finder' modal=0 win=0x1000 title='Desktop' ticks=90\n",
        "[READY] desktop settled\n",
    ]

    class FakeVnc:
        def key(self, k):
            keys.append(k)
            if k == "super-o" and "SimpleText" in typed:
                log_lines.append("[APP] frontApp='SimpleText' modal=0 win=0x4000 title='untitled' ticks=110\n")
            if k == "super-q":
                log_lines.append("[APP] frontApp='Finder' modal=0 win=0x2000 title='Applications (Mac OS 9)' ticks=130\n")

        def type_text(self, text, **_kw):
            typed.append(text)

        def click(self, x, y, settle=0.2, **_kw):
            clicks.append((x, y, settle))

        def capture(self, path):
            Image.new("RGB", (640, 480), "white").save(path)

    class FakeRunner:
        extra_env = {}
        dump_dir = tmp_path / "ui"

        def __init__(self):
            self.dump_dir.mkdir(exist_ok=True)

        def is_running(self):
            return True

        def verify(self, **_kw):
            pass

        def action(self, cb):
            return cb()

        def log_text(self):
            return "".join(log_lines)

    monkeypatch.setattr(apps.uidump, "snapshot", lambda *_a, **_kw: next(snaps))
    monkeypatch.setattr(apps, "_ocr", lambda _p: "NewSheep SimpleText lifecycle line.")
    monkeypatch.setattr(apps.time, "sleep", lambda _s: None)
    apps._simpletext_activity(FakeRunner(), FakeVnc(), tmp_path)
    assert typed == ["untitled", "Applications", "SimpleText", apps.TEXT_WITNESS.decode(), apps.SAVE_NAME]
    assert "super-s" in keys and "super-q" in keys
    assert (335, 190, 3.0) in clicks  # clicked Save button structurally with ADB convergence settle


def test_simpletext_post_quit_uses_single_log_read_for_cursor(monkeypatch, tmp_path):
    def make_snap(title, *, menu_titles=("File", "Edit", "Special"), modal=False, dialog=False,
                  items=(), extra_windows=(), nonce="n1", ptr="0x1000"):
        return apps.uidump.Snapshot({
            "nonce": nonce,
            "ticks": 100,
            "screen": {"width": 640, "height": 480},
            "modalActive": modal,
            "frontWindowIsDialogRecord": dialog,
            "frontWindowIndex": 0,
            "windows": [{
                "index": 0, "ptr": ptr, "title": title, "visible": True, "active": True,
                "collapsed": False, "suspect": False, "isDialog": dialog,
                "windowClass": "dialog" if dialog else "document",
                "role": "desktop" if title == "Desktop" else None,
                "contentBounds": {"left": 0, "top": 20, "right": 640, "bottom": 480},
                "structBounds": {"left": 0, "top": 20, "right": 640, "bottom": 480},
                "items": list(items),
            }, *extra_windows],
            "menuBar": {"menus": [{"title": t, "items": []} for t in menu_titles]},
        })

    save_items = [
        {"index": 0, "type": "editText", "text": "untitled", "enabled": True, "hidden": False, "actionable": True,
         "rect": {"left": 100, "top": 100, "right": 260, "bottom": 120},
         "liveState": "live", "live": {"source": "TERecord", "focused": True, "text": "untitled", "complete": True}},
        {"index": 1, "type": "button", "text": "Save", "enabled": True, "hidden": False, "actionable": True,
         "rect": {"left": 300, "top": 180, "right": 370, "bottom": 200}},
    ]
    save_named_items = [
        {**save_items[0], "text": apps.SAVE_NAME,
         "live": {"source": "TERecord", "focused": True, "text": apps.SAVE_NAME, "complete": True}},
        save_items[1],
    ]
    apps_folder_win = {
        "index": 1, "ptr": "0x2000", "title": "Applications (Mac OS 9)", "visible": True,
        "active": False, "collapsed": False, "suspect": False, "isDialog": False,
        "windowClass": "document", "contentBounds": {"left": 20, "top": 40, "right": 320, "bottom": 300},
        "structBounds": {"left": 20, "top": 40, "right": 320, "bottom": 300}, "items": [],
    }
    snaps = iter([
        make_snap("Desktop", nonce="s1"),
        make_snap("Desktop", nonce="s2"),
        make_snap("Desktop", nonce="s2-pre-open"),
        make_snap("untitled", nonce="s3"),
        make_snap("untitled", nonce="s4"),
        make_snap("untitled", nonce="s4-pre-open"),
        make_snap("Applications (Mac OS 9)", nonce="s5"),
        make_snap("Applications (Mac OS 9)", nonce="s6"),
        make_snap("Applications (Mac OS 9)", nonce="s6-pre-open"),
        make_snap("untitled", menu_titles=("File", "Edit"), nonce="s7", ptr="0x4000"),
        make_snap("untitled", menu_titles=("File", "Edit"), nonce="s8", ptr="0x4000"),
        make_snap("Save", menu_titles=("File", "Edit"), modal=True, dialog=True, items=save_items, nonce="s9", ptr="0x3000"),
        make_snap("Save", menu_titles=("File", "Edit"), modal=True, dialog=True, items=save_named_items, nonce="s10", ptr="0x3000"),
        make_snap(apps.SAVE_NAME, menu_titles=("File", "Edit"), nonce="s11", ptr="0x4000"),
        make_snap(apps.SAVE_NAME, menu_titles=("File", "Edit"), nonce="s12", ptr="0x4000"),
    ])

    st_line = "[APP] frontApp='SimpleText' modal=0 win=0x4000 title='untitled' ticks=110\n"
    st_quit_bounce = "[APP] frontApp='SimpleText' modal=0 win=0x4000 title='SimpleText' ticks=125\n"
    finder_line = "[APP] frontApp='Finder' modal=0 win=0x2000 title='Applications (Mac OS 9)' ticks=130\n"
    base_log = "[APP] frontApp='Finder' modal=0 win=0x1000 title='Desktop' ticks=90\n[READY] desktop settled\n"

    typed = []

    class FakeVnc:
        def key(self, k):
            if k == "super-o" and "SimpleText" in typed:
                runner.stage = "st"

        def type_text(self, text, **_kw):
            typed.append(text)

        def click(self, x, y, **_kw):
            pass

        def capture(self, path):
            Image.new("RGB", (640, 480), "white").save(path)

    class DelayedFinderRunner:
        extra_env = {}
        dump_dir = tmp_path / "ui"

        def __init__(self):
            self.dump_dir.mkdir(exist_ok=True)
            self.stage = "init"
            self.post_quit_reads = 0

        def is_running(self):
            return True

        def verify(self, **_kw):
            pass

        def action(self, cb):
            return cb()

        def log_text(self):
            if self.stage == "init":
                return base_log
            if self.stage == "st":
                return base_log + st_line
            self.post_quit_reads += 1
            # First post-quit read (quit_lines) sees SimpleText bounce after quit_since;
            # second read (wait_for_app_event) sees Finder. A duplicate read for cursor
            # would skip finder_line and time out.
            if self.post_quit_reads == 1:
                return base_log + st_line + st_quit_bounce
            return base_log + st_line + st_quit_bounce + finder_line

    runner = DelayedFinderRunner()

    def fake_quit_to_finder(*_a, **_kw):
        runner.stage = "quit_done"
        return make_snap("Applications (Mac OS 9)", extra_windows=[apps_folder_win], nonce="s13")

    monkeypatch.setattr(apps.uidump, "snapshot", lambda *_a, **_kw: next(snaps))
    monkeypatch.setattr(apps.finder_mod, "quit_to_finder", fake_quit_to_finder)
    monkeypatch.setattr(apps, "_ocr", lambda _p: "NewSheep SimpleText lifecycle line.")
    clock = [0.0]

    def fake_monotonic():
        clock[0] += 0.05
        return clock[0]

    monkeypatch.setattr(apps.time, "monotonic", fake_monotonic)
    monkeypatch.setattr(apps.time, "sleep", lambda _s: None)
    apps._simpletext_activity(runner, FakeVnc(), tmp_path)
    assert runner.post_quit_reads >= 2


def test_simpletext_save_button_uses_click_when_converged_when_available(monkeypatch, tmp_path):
    def make_snap(title, *, menu_titles=("File", "Edit", "Special"), modal=False, dialog=False,
                  items=(), extra_windows=(), nonce="n1", ptr="0x1000"):
        return apps.uidump.Snapshot({
            "nonce": nonce,
            "ticks": 100,
            "screen": {"width": 640, "height": 480},
            "modalActive": modal,
            "frontWindowIsDialogRecord": dialog,
            "frontWindowIndex": 0,
            "windows": [{
                "index": 0, "ptr": ptr, "title": title, "visible": True, "active": True,
                "collapsed": False, "suspect": False, "isDialog": dialog,
                "windowClass": "dialog" if dialog else "document",
                "role": "desktop" if title == "Desktop" else None,
                "contentBounds": {"left": 0, "top": 20, "right": 640, "bottom": 480},
                "structBounds": {"left": 0, "top": 20, "right": 640, "bottom": 480},
                "items": list(items),
            }, *extra_windows],
            "menuBar": {"menus": [{"title": t, "items": []} for t in menu_titles]},
        })

    save_items = [
        {"index": 0, "type": "editText", "text": "untitled", "enabled": True, "hidden": False, "actionable": True,
         "rect": {"left": 100, "top": 100, "right": 260, "bottom": 120},
         "liveState": "live", "live": {"source": "TERecord", "focused": True, "text": "untitled", "complete": True}},
        {"index": 1, "type": "button", "text": "Save", "enabled": True, "hidden": False, "actionable": True,
         "rect": {"left": 300, "top": 180, "right": 370, "bottom": 200}},
    ]
    save_named_items = [
        {**save_items[0], "text": apps.SAVE_NAME,
         "live": {"source": "TERecord", "focused": True, "text": apps.SAVE_NAME, "complete": True}},
        save_items[1],
    ]
    apps_folder_win = {
        "index": 1, "ptr": "0x2000", "title": "Applications (Mac OS 9)", "visible": True,
        "active": False, "collapsed": False, "suspect": False, "isDialog": False,
        "windowClass": "document", "contentBounds": {"left": 20, "top": 40, "right": 320, "bottom": 300},
        "structBounds": {"left": 20, "top": 40, "right": 320, "bottom": 300}, "items": [],
    }
    snaps = iter([
        make_snap("Desktop", nonce="s1"),
        make_snap("Desktop", nonce="s2"),
        make_snap("Desktop", nonce="s2-pre-open"),
        make_snap("untitled", nonce="s3"),
        make_snap("untitled", nonce="s4"),
        make_snap("untitled", nonce="s4-pre-open"),
        make_snap("Applications (Mac OS 9)", nonce="s5"),
        make_snap("Applications (Mac OS 9)", nonce="s6"),
        make_snap("Applications (Mac OS 9)", nonce="s6-pre-open"),
        make_snap("untitled", menu_titles=("File", "Edit"), nonce="s7", ptr="0x4000"),
        make_snap("untitled", menu_titles=("File", "Edit"), nonce="s8", ptr="0x4000"),
        make_snap("Save", menu_titles=("File", "Edit"), modal=True, dialog=True, items=save_items, nonce="s9", ptr="0x3000"),
        make_snap("Save", menu_titles=("File", "Edit"), modal=True, dialog=True, items=save_named_items, nonce="s10", ptr="0x3000"),
        make_snap(apps.SAVE_NAME, menu_titles=("File", "Edit"), nonce="s11", ptr="0x4000"),
        make_snap(apps.SAVE_NAME, menu_titles=("File", "Edit"), nonce="s12", ptr="0x4000"),
        make_snap("Applications (Mac OS 9)", extra_windows=[apps_folder_win], nonce="s13"),
        make_snap("Applications (Mac OS 9)", extra_windows=[apps_folder_win], nonce="s14"),
        make_snap("Applications (Mac OS 9)", extra_windows=[apps_folder_win], nonce="s15"),
    ])

    typed: list[str] = []
    clicks: list[tuple[str, int, int, float]] = []
    log_lines = [
        "[APP] frontApp='Finder' modal=0 win=0x1000 title='Desktop' ticks=90\n",
        "[READY] desktop settled\n",
    ]

    class ConvergingVnc:
        def key(self, k):
            if k == "super-o" and "SimpleText" in typed:
                log_lines.append("[APP] frontApp='SimpleText' modal=0 win=0x4000 title='untitled' ticks=110\n")
            if k == "super-q":
                log_lines.append("[APP] frontApp='Finder' modal=0 win=0x2000 title='Applications (Mac OS 9)' ticks=130\n")

        def type_text(self, text, **_kw):
            typed.append(text)

        def click(self, x, y, settle=0.2, **_kw):
            clicks.append(("click", x, y, settle))

        def click_when_converged(self, x, y, settle=3.0):
            clicks.append(("click_when_converged", x, y, settle))

        def capture(self, path):
            Image.new("RGB", (640, 480), "white").save(path)

    class FakeRunner:
        extra_env = {}
        dump_dir = tmp_path / "ui"

        def __init__(self):
            self.dump_dir.mkdir(exist_ok=True)

        def is_running(self):
            return True

        def verify(self, **_kw):
            pass

        def action(self, cb):
            return cb()

        def log_text(self):
            return "".join(log_lines)

    monkeypatch.setattr(apps.uidump, "snapshot", lambda *_a, **_kw: next(snaps))
    monkeypatch.setattr(apps, "_ocr", lambda _p: "NewSheep SimpleText lifecycle line.")
    monkeypatch.setattr(apps.time, "sleep", lambda _s: None)
    apps._simpletext_activity(FakeRunner(), ConvergingVnc(), tmp_path)
    assert ("click_when_converged", 335, 190, 3.0) in clicks
    assert not any(ev[:3] == ("click", 335, 190) for ev in clicks)


def _simpletext_frame(*, typed_chars: int = 20, caret: bool = False, extra_box: bool = False) -> Image.Image:
    im = Image.new("RGB", (640, 480), "white")
    draw = ImageDraw.Draw(im)
    if typed_chars > 0:
        draw.rectangle([20, 48, 20 + typed_chars * 5, 56], fill=(0, 0, 0))
    if caret:
        caret_x = 20 + typed_chars * 5 + 1
        draw.line([(caret_x, 47), (caret_x, 58)], fill=(0, 0, 0))
    if extra_box:
        draw.rectangle([60, 80, 180, 140], fill=(0, 0, 0))
    return im


def _make_settle_driver(frames: list[Image.Image], tmp_path: Path):
    idx = 0
    ticks = [0.0]

    def fake_clock():
        ticks[0] += 0.25
        return ticks[0]

    class FakeSession:
        def is_running(self):
            return True

        def log_text(self):
            return "[READY] desktop settled\n"

    class FakeVnc:
        def capture(self, path):
            nonlocal idx
            frame = frames[min(idx, len(frames) - 1)]
            idx += 1
            frame.save(path)

    driver = apps.UiDriver(
        session=FakeSession(),
        vnc=FakeVnc(),
        snapshot_transport=apps.session.FilePollSnapshotTransport(tmp_path),
        dump_dir=tmp_path,
        artifacts_dir=tmp_path,
        clock=fake_clock,
        sleep=lambda _s: None,
    )
    return driver, lambda: idx


def test_simpletext_typed_settle_tolerates_blinking_caret_after_typing_finishes(tmp_path):
    frames = [
        _simpletext_frame(typed_chars=6, caret=True),
        _simpletext_frame(typed_chars=14, caret=False),
        _simpletext_frame(typed_chars=24, caret=True),
        _simpletext_frame(typed_chars=24, caret=False),
        _simpletext_frame(typed_chars=24, caret=True),
    ]
    driver, count = _make_settle_driver(frames, tmp_path)
    apps._wait_simpletext_typed_settle(driver, poll=0.25, timeout=5.0)
    assert count() == 5


def test_simpletext_typed_settle_rejects_ongoing_typing_and_large_flicker(tmp_path):
    progressing = [_simpletext_frame(typed_chars=i * 2, caret=(i % 2 == 0)) for i in range(1, 25)]
    driver, _ = _make_settle_driver(progressing, tmp_path)
    with pytest.raises(apps.waits.WaitTimeoutError):
        apps._wait_simpletext_typed_settle(driver, poll=0.25, timeout=2.0)

    flickering = [
        _simpletext_frame(typed_chars=20, extra_box=(i % 2 == 1))
        for i in range(15)
    ]
    driver_flicker, _ = _make_settle_driver(flickering, tmp_path)
    with pytest.raises(apps.waits.WaitTimeoutError):
        apps._wait_simpletext_typed_settle(driver_flicker, poll=0.25, timeout=2.0)


# --- #3741 clipboard lane -----------------------------------------------------------------

@pytest.mark.parametrize("lane,expected", [("simpletext", "true"), ("clipboard", "false")])
def test_only_the_clipboard_lane_turns_host_clipboard_sharing_on(
        lane, expected, isolated_media, monkeypatch, tmp_path):
    """#561 keeps --noclipboard true on every app lane; #3741's lane is the one exception."""
    source = tmp_path / "source.dsk"
    source.write_bytes(b"offline fixture")
    monkeypatch.setenv("NS_E2E_APPS922_DISK", str(source))
    monkeypatch.setattr(apps, "_clone_disk", shutil.copyfile)
    seen = {}

    class OfflineRunner:
        def __init__(self, media, dump_dir, slot, **kwargs):
            seen["args"] = kwargs["emulator_args"]
            self.boot_admission = {"mode": "shared"}

        def start(self):
            pass

    monkeypatch.setattr(apps, "SlotRunner", OfflineRunner)
    artifacts = tmp_path / "artifacts"
    artifacts.mkdir()
    _runner, _media, work = apps._boot(lane, artifacts, {}, {}, su_mode="as-installed",
                                       functional_slot=True, clipboard=(lane == "clipboard"))
    shutil.rmtree(work, ignore_errors=True)
    args = list(seen["args"])
    assert args[args.index("--noclipboard") + 1] == expected


def test_clip_import_receipt_parser_reads_counts_only():
    log_text = log(
        "[CLIPBOARD] host sharing enabled",
        "[CLIPBOARD] host import #1 change_count=2102 text=18 styl=22 utxt=36 pict=0 other=0",
        "[CLIPBOARD] host import #2 change_count=2105 text=30 styl=0 utxt=60 pict=0 other=1",
    )
    assert apps._clip_imports(log_text) == [
        {"n": 1, "cc": 2102, "text": 18, "styl": 22, "utxt": 36, "pict": 0, "other": 0},
        {"n": 2, "cc": 2105, "text": 30, "styl": 0, "utxt": 60, "pict": 0, "other": 1},
    ]
    assert apps._clip_imports("[CLIP-DIAG] import end\n") == []


def test_clipboard_lane_is_unmeasured_without_a_host_pasteboard(monkeypatch, tmp_path):
    def unavailable(name):
        raise apps.host_pasteboard.Unavailable("osascript not found: the host pasteboard lane needs macOS")

    monkeypatch.setattr(apps.host_pasteboard, "state", unavailable)
    monkeypatch.setattr(apps.host_pasteboard, "release", lambda name: None)
    monkeypatch.setattr(apps, "_boot", lambda *a, **kw: pytest.fail("must not boot"))
    out = tmp_path / "result"
    assert apps.main(["clipboard", "--artifact-dir", str(out), "--native-nvram", "off"]) == 4
    assert json.loads((out / "result.json").read_text())["verdict"] == "UNMEASURED"


@pytest.mark.parametrize("token", ["", "has space", "brace}", "café"])
def test_styled_token_refuses_rtf_unsafe_text(token):
    with pytest.raises(ValueError):
        apps.host_pasteboard.write_styled_token(apps.host_pasteboard.private_name("t"), token)


@pytest.mark.parametrize("name", ["", "Apple CFPasteboard general", "com.apple.pasteboard.general",
                                  "my general board", "has space", "x" * 65, "slash/name"])
def test_host_pasteboard_refuses_general_or_invalid_names(name):
    # #3741 review: the lane must never be able to address the user's general pasteboard.
    with pytest.raises(ValueError):
        apps.host_pasteboard.state(name)
    with pytest.raises(ValueError):
        apps.host_pasteboard.write_styled_token(name, "TOKEN1")
    with pytest.raises(ValueError):
        apps.host_pasteboard.release(name)


def test_host_pasteboard_scripts_never_name_the_general_pasteboard():
    hp = apps.host_pasteboard
    for script in (hp._READ_JS, hp._WRITE_STYLED_JS, hp._RELEASE_JS):
        assert "generalPasteboard" not in script
        assert "pasteboardWithName" in script


def test_private_pasteboard_names_are_fresh_and_valid():
    a, b = apps.host_pasteboard.private_name("clip"), apps.host_pasteboard.private_name("clip")
    assert a != b
    assert apps.host_pasteboard._check(a) == a


def test_clipboard_lane_boots_on_its_private_pasteboard_and_releases_it(monkeypatch, tmp_path):
    seen = {}

    def fake_boot(lane, artifacts, result, extra_env, **kw):
        seen["env"] = dict(extra_env)
        raise apps.MissingMedia("stop after boot arguments are known")

    monkeypatch.setattr(apps.host_pasteboard, "state",
                        lambda name: apps.host_pasteboard.PasteboardState(0, ()))
    monkeypatch.setattr(apps.host_pasteboard, "release", lambda name: seen.setdefault("released", name))
    monkeypatch.setattr(apps, "_boot", fake_boot)
    out = tmp_path / "result"
    apps.main(["clipboard", "--artifact-dir", str(out), "--native-nvram", "off"])
    name = seen["env"]["NS_CLIPBOARD_PASTEBOARD_NAME"]
    assert name.startswith("com.sheepstation.e2e.clip.")
    assert seen["released"] == name


# --- #3741 trigger 2: staged-replay receipts, steps, guest -> host ------------------------

def test_clip_import_receipt_with_replay_fields_still_parses():
    line = ("[CLIPBOARD] host import #3 change_count=7 text=29000 styl=0 utxt=58000 pict=0 other=0 "
            "staged=2 put=2 put_err=0 skipped=0 echo_swallowed=2 depth=stub")
    assert apps._clip_imports(log(line)) == [
        {"n": 3, "cc": 7, "text": 29000, "styl": 0, "utxt": 58000, "pict": 0, "other": 0}]
    tail = apps.CLIP_REPLAY_RE.search(line)
    assert tail and tail.groupdict() == {"staged": "2", "put": "2", "put_err": "0",
                                         "skipped": "0", "echo": "2", "depth": "stub"}


_STUB_RECEIPT = {"cc": 7, "text": 18, "staged": 2, "put": 2, "put_err": 0, "skipped": 0,
                 "echo": 2, "depth": "stub"}
_OLD_RECEIPT = {"cc": 7, "text": 18, "styl": 0, "utxt": 36, "pict": 0, "other": 0}


def test_clip_fix_arm_requires_the_staged_replay():
    apps._clip_check_replay("short", dict(_STUB_RECEIPT), require_stub=True)
    # A build without the stub prints the pre-#3748 receipt: the default arm refuses it.
    with pytest.raises(RuntimeError, match="the fix did not run"):
        apps._clip_check_replay("short", dict(_OLD_RECEIPT), require_stub=True)
    with pytest.raises(RuntimeError, match="the fix did not run"):
        apps._clip_check_replay("short", {**_STUB_RECEIPT, "depth": "nested"}, require_stub=True)
    # The base arm accepts the old receipt but still refuses a short replay.
    apps._clip_check_replay("short", dict(_OLD_RECEIPT), require_stub=False)
    with pytest.raises(RuntimeError, match="replay put 1 of 2"):
        apps._clip_check_replay("short", {**_STUB_RECEIPT, "put": 1}, require_stub=False)


def test_clipboard_base_arm_flag_drops_only_the_stub_requirement(monkeypatch, tmp_path):
    seen = {}

    def fake_boot(lane, artifacts, result, extra_env, **kw):
        seen["require"] = result["clipboard_require_stub"]
        raise apps.MissingMedia("stop after boot arguments are known")

    monkeypatch.setattr(apps.host_pasteboard, "state",
                        lambda name: apps.host_pasteboard.PasteboardState(0, ()))
    monkeypatch.setattr(apps.host_pasteboard, "release", lambda name: None)
    monkeypatch.setattr(apps, "_boot", fake_boot)
    for argv, want in ((["--clipboard-base-arm"], False), ([], True)):
        seen.clear()
        apps.main(["clipboard", "--artifact-dir", str(tmp_path / str(want)), "--native-nvram", "off",
                   *argv])
        assert seen["require"] is want


def test_clip_long_text_is_the_trigger_size_and_carries_the_token():
    text = apps._clip_long_text("NSClipABC123")
    assert len(text) == apps.CLIP_LONG_CHARS >= 28837
    assert text.startswith("NSClipABC123 ") and text.isascii() and text.isprintable()
    assert apps.CLIP_LONG_CHARS < 32767   # one SimpleText document


@pytest.mark.parametrize("bad", ["", "long,bogus", ",", ",".join(["short"] * 13)])
def test_clipboard_steps_option_refuses_unknown_or_repeated(monkeypatch, tmp_path, bad):
    monkeypatch.setattr(apps, "_boot", lambda *a, **kw: pytest.fail("must not boot"))
    assert apps.main(["clipboard", "--artifact-dir", str(tmp_path / "r"), "--native-nvram", "off",
                      "--clipboard-steps", bad]) == 2


def test_clipboard_vm_off_arm_sets_the_policy_env(monkeypatch, tmp_path):
    seen = {}

    def fake_boot(lane, artifacts, result, extra_env, **kw):
        seen["env"] = dict(extra_env)
        seen["steps"] = result["clipboard_steps"]
        raise apps.MissingMedia("stop after boot arguments are known")

    monkeypatch.setattr(apps.host_pasteboard, "state",
                        lambda name: apps.host_pasteboard.PasteboardState(0, ()))
    monkeypatch.setattr(apps.host_pasteboard, "release", lambda name: None)
    monkeypatch.setattr(apps, "_boot", fake_boot)
    apps.main(["clipboard", "--artifact-dir", str(tmp_path / "r"), "--native-nvram", "off",
               "--clipboard-steps", "long,short", "--clipboard-vm-off"])
    assert seen["env"]["NS_M18_GUEST_VM_OFF"] == "1"
    assert seen["steps"] == ["long", "short"]
    # The Quit check's foreground-v1 reply is armed on every clipboard boot (ns3748f).
    assert seen["env"]["NS_UI_FOREGROUND_SNAPSHOT"] == "1"


# --- ns3748f: the clipboard lane's Quit check reads the real front process -----------------

def _save_and_quit_harness(monkeypatch, tmp_path, extra_env):
    """Drive _simpletext_save_and_quit with the Save dialog stubbed; record the Quit scope."""
    seen = {}

    class Runner:
        def __init__(self):
            self.extra_env = dict(extra_env)

        def log_text(self):
            return ""

    class FakeVnc:
        def key(self, _k):
            pass

        def type_text(self, *_a, **_kw):
            pass

    def fake_quit(*_a, **_kw):
        # foreground_snapshots() is the only switch that turns plain Backend A requests
        # into foreground-v1 requests (uidump._snapshot / driver.snapshot read this var).
        seen["qualified"] = apps.uidump._foreground_requests.get()
        seen["settle_frames"] = _kw.get("settle_frames")
        seen["save_policy"] = _kw.get("save_policy")

    fd = apps.file_dialog
    monkeypatch.setattr(fd, "wait_for_dialog", lambda *a, **kw: object())
    monkeypatch.setattr(fd, "is_file_dialog", lambda *a, **kw: object())
    monkeypatch.setattr(fd, "find_edit_field", lambda *a, **kw: None)
    monkeypatch.setattr(fd, "find_button", lambda *a, **kw: None)
    monkeypatch.setattr(fd, "wait_dialog_dismissed", lambda *a, **kw: None)
    monkeypatch.setattr(apps, "_capture", lambda *a, **kw: None)
    monkeypatch.setattr(apps.time, "sleep", lambda _s: None)
    monkeypatch.setattr(apps.finder_mod, "quit_to_finder", fake_quit)
    return Runner(), FakeVnc(), seen


def test_clipboard_quit_check_asks_for_the_front_process(monkeypatch, tmp_path):
    runner, vnc, seen = _save_and_quit_harness(
        monkeypatch, tmp_path, {"NS_UI_FOREGROUND_SNAPSHOT": "1"})
    apps._simpletext_save_and_quit(runner, vnc, tmp_path, object(), qualified_quit=True)
    assert seen["qualified"] is True
    # Only the sampled process context changes; the settle rule and Save policy do not.
    assert seen["settle_frames"] == 3 and seen["save_policy"] == "fail"
    assert apps.uidump._foreground_requests.get() is False   # scope ends with the Quit


def test_plain_simpletext_quit_check_is_unchanged(monkeypatch, tmp_path):
    runner, vnc, seen = _save_and_quit_harness(monkeypatch, tmp_path, {})
    apps._simpletext_save_and_quit(runner, vnc, tmp_path, object())
    assert seen["qualified"] is False


def test_qualified_quit_refuses_without_the_guest_gate(monkeypatch, tmp_path):
    runner, vnc, seen = _save_and_quit_harness(monkeypatch, tmp_path, {})
    with pytest.raises(ValueError, match="NS_UI_FOREGROUND_SNAPSHOT"):
        apps._simpletext_save_and_quit(runner, vnc, tmp_path, object(), qualified_quit=True)
    assert "qualified" not in seen


@pytest.mark.parametrize("override,expected", [(None, True), (False, False)])
def test_launch_simpletext_qualified_override(monkeypatch, tmp_path, override, expected):
    seen = {}

    class Runner:
        extra_env = {"NS_UI_FOREGROUND_SNAPSHOT": "1"}
        dump_dir = tmp_path / "ui"

    def fake_open(_runner, _vnc, _artifacts, _path, *, qualified_navigation=False):
        seen["qualified"] = qualified_navigation
        raise apps.MissingMedia("stop after the navigation mode is known")

    monkeypatch.setattr(apps, "_open_finder_path", fake_open)
    with pytest.raises(apps.MissingMedia):
        apps._launch_simpletext(Runner(), object(), tmp_path, qualified=override)
    assert seen["qualified"] is expected


@pytest.mark.parametrize("osascript", ["/usr/bin/osascript", None])
def test_new_host_pasteboard_scripts_never_name_the_general_pasteboard(monkeypatch, osascript):
    hp = apps.host_pasteboard
    # The general-pasteboard refusal must not depend on the host (Linux CI has no osascript).
    monkeypatch.setattr(hp.shutil, "which", lambda _n: osascript)
    monkeypatch.setattr(hp.subprocess, "run", lambda *a, **kw: pytest.fail("must refuse first"))
    for script in (hp._WRITE_PLAIN_JS, hp._WRITE_PNG_JS, hp._HAS_TOKEN_JS):
        assert "generalPasteboard" not in script
        assert "pasteboardWithName" in script
    for call in (lambda n: hp.write_plain(n, "abc"), lambda n: hp.write_image(n),
                 lambda n: hp.has_token(n, "TOKEN1")):
        with pytest.raises(ValueError):
            call("Apple CFPasteboard general")


def test_lane_png_is_a_valid_small_png():
    import struct
    import zlib
    png = apps.host_pasteboard._png(64, 48)
    assert png[:8] == b"\x89PNG\r\n\x1a\n"
    width, height = struct.unpack(">II", png[16:24])
    assert (width, height) == (64, 48)
    idat_len = struct.unpack(">I", png[33:37])[0]
    raw = zlib.decompress(png[41:41 + idat_len])
    assert len(raw) == 48 * (1 + 64 * 3)


def test_run_simpletext_qualifies_quit_check_and_keeps_launch_unqualified(monkeypatch, tmp_path):
    seen = {}

    class Runner:
        extra_env = {"NS_UI_FOREGROUND_SNAPSHOT": "1"}
        dump_dir = tmp_path / "ui"

        def guarded_client(self, client):
            return client

        def log_text(self):
            return ""

        def emulator_sha256(self):
            return "abc"

    def fake_boot(lane, artifacts, result, extra_env, **_kw):
        seen["lane"] = lane
        seen["boot_env"] = dict(extra_env)
        return Runner(), tmp_path / "media.dsk", tmp_path / "work"

    def fake_activity(runner, vnc, artifacts, *, phase=None, qualified_launch=None, qualified_quit=False):
        seen["qualified_launch"] = qualified_launch
        seen["qualified_quit"] = qualified_quit
        raise apps.MissingMedia("stop after simpletext activity options recorded")

    monkeypatch.setattr(apps, "_boot", fake_boot)
    monkeypatch.setattr(apps, "_ready", lambda *_a, **_kw: object())
    monkeypatch.setattr(apps, "_simpletext_activity", fake_activity)
    with pytest.raises(apps.MissingMedia):
        apps.run_simpletext(
            tmp_path / "art",
            {},
            {"native": None, "su_mode": "off", "vnc": None},
        )
    assert seen == {
        "lane": "simpletext",
        "boot_env": {"NS_UI_FOREGROUND_SNAPSHOT": "1"},
        "qualified_launch": False,
        "qualified_quit": True,
    }

    # Default _simpletext_activity() keeps qualified_quit=False so run_wp3_stage1.py stays unchanged.
    runner, vnc, quit_seen = _save_and_quit_harness(
        monkeypatch, tmp_path, {"NS_UI_FOREGROUND_SNAPSHOT": "1"}
    )
    apps._simpletext_save_and_quit(runner, vnc, tmp_path, object())
    assert quit_seen["qualified"] is False
