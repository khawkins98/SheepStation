"""Offline controls for sse2e.native_nvram (no guest, no Apple assets, no Rust build).

The fake creator below mirrors nvram_cli.rs's observable contract only: it holds a lock on
<bundle>/.storage.lock, hands the child a dedicated FD >= 64 and a schema-1
SHEEP_NVRAM_HANDOFF. The real creator's admission logic is covered by the Rust suite.
"""
import argparse
import fcntl
import json
import os
import re
import stat
import sys
import textwrap
from pathlib import Path

import pytest

from sse2e.harness_boot import TEST_BOOT_ARG
import run_installed_target_check as check
from sse2e import native_nvram
from sse2e import nvram_storage as store

DEVICE = "0123456789abcdef0123456789abcdef"

FAKE_CREATOR = textwrap.dedent("""\
    #!{python}
    import fcntl, json, os, subprocess, sys
    args = sys.argv[1:]
    split = args.index("--")
    assert args[:2] == ["--nvram-exec", "--bundle"] and args[3] == "--create", args
    bundle, child = args[2], args[split + 1:]
    lock = os.open(os.path.join(bundle, ".storage.lock"), os.O_RDWR | os.O_CREAT, 0o600)
    fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    fd = fcntl.fcntl(lock, fcntl.F_DUPFD, 64)
    os.makedirs(os.path.join(bundle, "nvram-state"))
    engine = ["--nvram-id", "{device}", "--nvram-context-sha256", "{context}",
              "--nvram-store-dir", os.path.join(bundle, "nvram-state"),
              "--nvram-transition-fd", str(fd), "--nvram-create-transaction", "f" * 32]
    env = dict(os.environ, SHEEP_NVRAM_HANDOFF=json.dumps(
        {{"schema": 1, "bundle": bundle, "device": "{device}", "engine_args": engine}}))
    sys.exit(subprocess.run(child, env=env, pass_fds=(fd,)).returncode)
    """)


@pytest.fixture
def creator(tmp_path, monkeypatch):
    path = tmp_path / "silicon-sheep"
    path.write_text(FAKE_CREATOR.format(python=sys.executable, device=DEVICE, context=store.CONTEXT))
    path.chmod(0o755)
    monkeypatch.setenv(native_nvram.CREATOR_ENV, str(path))
    monkeypatch.delenv(native_nvram.HANDOFF_ENV, raising=False)
    return path


def test_witness_requires_owner_line_on_and_silence_off():
    owner = "x\n[NVRAM-NATIVE-WIRE] config diagnostics=0\n[NVRAM-NATIVE-WIRE] OWNER admitted generation=1 raw-hardware carrier\n"
    assert native_nvram.witness(owner, "on") == {"mode": "on", "ok": True, "owner_generation": 1}
    assert not native_nvram.witness("[READY] desktop settled\n", "on")["ok"]
    refused = owner + "[NVRAM-NATIVE-WIRE] REFUSED SIGTERM sigwait thread\n"
    assert "refused" in native_nvram.witness(refused, "on")["reason"]
    assert native_nvram.witness("[READY] desktop settled\n", "off")["ok"]
    assert not native_nvram.witness(owner, "off")["ok"]


def test_missing_or_stale_creator_is_unavailable(tmp_path, monkeypatch):
    monkeypatch.setenv(native_nvram.CREATOR_ENV, str(tmp_path / "absent"))
    with pytest.raises(native_nvram.Unavailable, match="nvram-creator"):
        native_nvram.creator_path()
    monkeypatch.delenv(native_nvram.CREATOR_ENV)
    binary = tmp_path / "target/release/silicon-sheep"
    binary.parent.mkdir(parents=True)
    binary.write_text("")
    binary.chmod(0o755)
    source = tmp_path / "src/nvram_cli.rs"
    source.parent.mkdir()
    source.write_text("")
    os.utime(binary, (1000, 1000))
    monkeypatch.setattr(native_nvram, "DEFAULT_CREATOR", binary)
    monkeypatch.setattr(native_nvram, "CREATOR_SOURCES", tmp_path)
    with pytest.raises(native_nvram.Unavailable, match="older than nvram_cli.rs"):
        native_nvram.creator_path()
    os.utime(source, (500, 500))
    assert native_nvram.creator_path() == binary


def test_creator_staleness_tracks_build_rs_and_shared_cpp_sources(tmp_path, monkeypatch):
    sources = tmp_path / "SheepStation/src-tauri"
    cpp_root = tmp_path / "SheepShaver/src"
    binary = sources / "target/release/silicon-sheep"
    binary.parent.mkdir(parents=True)
    binary.write_text("")
    binary.chmod(0o755)

    rs_file = sources / "src/nvram_cli.rs"
    rs_file.parent.mkdir(parents=True)
    rs_file.write_text("")
    cargo_toml = sources / "Cargo.toml"
    cargo_lock = sources / "Cargo.lock"
    cargo_toml.write_text("")
    cargo_lock.write_text("")
    build_rs = sources / "build.rs"
    build_rs.write_text(textwrap.dedent("""\
        fn main() {
            let root = std::path::Path::new("../../SheepShaver/src");
            let sources = [
                "Unix/nvram_full_state_owner.cpp",
                "machine/nvram_image.cpp",
            ];
            let _ = root;
            let _ = sources;
            let _ = "Unix/nvram_full_state_archive.hpp";
            for helper in ["nvram_full_state_store.hpp"] {
                let _ = helper;
            }
        }
    """))

    owner_cpp = cpp_root / "Unix/nvram_full_state_owner.cpp"
    machine_cpp = cpp_root / "machine/nvram_image.cpp"
    archive_hpp = cpp_root / "Unix/nvram_full_state_archive.hpp"
    store_hpp = cpp_root / "Unix/nvram_full_state_store.hpp"
    store_h = cpp_root / "include/nvram_store.h"
    digest_hpp = cpp_root / "include/rom_identity_digest.hpp"
    unrelated_h = cpp_root / "include/cpu_emulation.h"
    for path in (owner_cpp, machine_cpp, archive_hpp, store_hpp, store_h, digest_hpp, unrelated_h):
        path.parent.mkdir(parents=True, exist_ok=True)
    owner_cpp.write_text('#include "nvram_store.h"\n')
    machine_cpp.write_text("// image\n")
    archive_hpp.write_text("// archive\n")
    store_hpp.write_text("// store\n")
    store_h.write_text('#include "rom_identity_digest.hpp"\n')
    digest_hpp.write_text("// digest\n")
    unrelated_h.write_text("// unrelated\n")

    core = sources.parent / "core"
    core_rs = core / "src/nested/module.rs"
    core_rs.parent.mkdir(parents=True)
    core_rs.write_text("")
    core_manifest = core / "Cargo.toml"
    core_manifest.write_text("")
    core_build = core / "build.rs"
    core_build.write_text(build_rs.read_text() + '\nconst SHM: &str = "src/console_frame_shm.c";\n')
    build_rs.write_text("fn main() { tauri_build::build() }")
    shm = core / "src/console_frame_shm.c"
    shm.write_text('#include "console_frame.h"\n')
    shm_h = cpp_root / "include/console_frame.h"
    shm_h.write_text("// shared layout\n")
    tracked = [core_rs, core_manifest, core_build, shm, shm_h, rs_file, cargo_toml, cargo_lock, build_rs,
               owner_cpp, machine_cpp, archive_hpp, store_hpp, store_h, digest_hpp]
    for path in tracked:
        os.utime(path, (500, 500))
    os.utime(binary, (1000, 1000))
    os.utime(unrelated_h, (2000, 2000))

    monkeypatch.delenv(native_nvram.CREATOR_ENV, raising=False)
    monkeypatch.setattr(native_nvram, "DEFAULT_CREATOR", binary)
    monkeypatch.setattr(native_nvram, "CREATOR_SOURCES", sources)

    assert native_nvram.creator_state().problem is None

    for edited in tracked:
        os.utime(edited, (2000, 2000))
        state = native_nvram.creator_state()
        assert state.problem == "stale", f"expected stale after touching {edited}"
        assert state.newer is not None and state.newer.name == edited.name
        with pytest.raises(native_nvram.Unavailable, match=f"older than {re.escape(edited.name)}"):
            native_nvram.creator_path()
        os.utime(edited, (500, 500))
        assert native_nvram.creator_state().problem is None


def test_inputs_refuse_mismatched_arm(monkeypatch):
    monkeypatch.delenv(native_nvram.HANDOFF_ENV, raising=False)
    assert native_nvram.launch_inputs("off") == native_nvram.LaunchInputs("off")
    with pytest.raises(native_nvram.Unavailable, match="without the shared creator"):
        native_nvram.launch_inputs("on")
    monkeypatch.setenv(native_nvram.HANDOFF_ENV, "{}")
    with pytest.raises(native_nvram.Unavailable, match="asked for --native-nvram off"):
        native_nvram.launch_inputs("off")
    with pytest.raises(native_nvram.Unavailable, match="invalid native NVRAM handoff"):
        native_nvram.launch_inputs("on")


def test_wrap_runs_child_with_one_private_device_and_its_lock_fd(creator, tmp_path):
    child = tmp_path / "child.py"
    child.write_text(textwrap.dedent(f"""\
        import json, os, sys
        sys.path.insert(0, {str(Path(check.__file__).parent)!r})
        from sse2e import native_nvram
        inputs = native_nvram.launch_inputs("on")
        held = os.fstat(inputs.pass_fds[0])
        named = os.stat(inputs.bundle / ".storage.lock")
        print(json.dumps({{"env": inputs.env, "trailing": inputs.trailing, "device": inputs.device,
                          "same_lock": (held.st_dev, held.st_ino) == (named.st_dev, named.st_ino),
                          "argv": sys.argv[1:]}}))
        sys.exit(7)
        """))
    root = tmp_path / "evidence" / "native-nvram"
    real_run = native_nvram.subprocess.run
    captured = {}

    def run(command, **kw):
        out = real_run(command, capture_output=True, text=True, **kw)
        captured["out"] = out.stdout + out.stderr
        return out
    native_nvram.subprocess.run = run
    try:
        code = native_nvram.wrap(["--flag", "x"], child, root)
    finally:
        native_nvram.subprocess.run = real_run
    assert code == 7, captured["out"]
    record = json.loads(captured["out"].strip().splitlines()[-1])
    assert record["same_lock"] and record["device"] == DEVICE and record["argv"] == ["--flag", "x"]
    assert record["env"] == ["NS_NVRAM_NATIVE_WIRE=1"]
    assert record["trailing"][0] == "--nvram-id" and "--nvram-transition-fd" in record["trailing"]
    bundle = root / "vm.sheepvm"
    assert stat.S_IMODE(bundle.stat().st_mode) == 0o700
    with pytest.raises(FileExistsError):  # a second wrap never reuses a device
        native_nvram.wrap([], child, root)


def test_store_witness_separates_unreadable_from_invalid(tmp_path):
    bundle = tmp_path / "vm.sheepvm"
    inputs = native_nvram.LaunchInputs("on", device=DEVICE, bundle=bundle)
    missing = native_nvram.store_witness(inputs)
    assert missing["ok"] is False and missing["readable"] is False
    (bundle / "nvram-state").mkdir(parents=True)
    (bundle / "nvram-state/state.v1").write_bytes(b"\0" * store.STORE_BYTES)
    invalid = native_nvram.store_witness(inputs)
    assert invalid["ok"] is False and invalid["readable"] is True
    assert native_nvram.store_witness(native_nvram.LaunchInputs("off"))["ok"] is True


# --- run_installed_target_check: default arm and its witnesses ------------------------------

def _boot(monkeypatch, tmp_path, log_text):
    from test_installed_target_check import _fake_boot
    system, rundir, work, launched = _fake_boot(monkeypatch, tmp_path)
    # #3011: the default schedule-off step cannot edit this non-HFS fixture; stand in a receipt.
    monkeypatch.setattr(check.gsu, "disable_schedule",
                        lambda clone, *, source: {"changed": True, "after_sha256": "fixture"})
    (rundir / "boot.log").write_text(log_text)
    return system, launched


def test_default_on_reexecs_under_the_creator_before_cloning(monkeypatch, tmp_path):
    system, launched = _boot(monkeypatch, tmp_path, "")
    monkeypatch.delenv(native_nvram.HANDOFF_ENV, raising=False)
    calls = []
    monkeypatch.setattr(check.native_nvram, "wrap",
                        lambda argv, script, root: calls.append((argv, script, root)) or 5)
    rc = check.main(["--system", str(system), "--artifacts", str(tmp_path / "ev"), "--", "--x", "1"])
    assert rc == 5 and launched == [] and not (tmp_path / "work").exists()
    argv, script, root = calls[0]
    assert argv[-5:] == ["--artifacts", str((tmp_path / "ev").resolve()), "--", "--x", "1"]
    assert script.name == "run_installed_target_check.py" and root == (tmp_path / "ev").resolve() / "native-nvram"


def test_creator_refusal_and_missing_creator_are_unmeasured(monkeypatch, tmp_path):
    system, launched = _boot(monkeypatch, tmp_path, "")
    monkeypatch.delenv(native_nvram.HANDOFF_ENV, raising=False)
    monkeypatch.setenv(native_nvram.CREATOR_ENV, str(tmp_path / "absent"))
    assert check.main(["--system", str(system), "--artifacts", str(tmp_path / "ev")]) == 3
    monkeypatch.setattr(check.native_nvram, "wrap", lambda *a: 2)
    assert check.main(["--system", str(system), "--artifacts", str(tmp_path / "ev2")]) == 3
    assert launched == []


def test_wrapped_child_forwards_wire_handoff_and_records_arm(monkeypatch, tmp_path):
    system, launched = _boot(monkeypatch, tmp_path, "[NVRAM-NATIVE-WIRE] OWNER admitted generation=1\n")
    observed = []
    parent = check.subprocess.Popen

    def popen(command, **kw):
        if command[0] == str(check.SHEEP):
            observed.append(kw.get("pass_fds"))
        return parent(command, **kw)
    monkeypatch.setattr(check.subprocess, "Popen", popen)
    with (tmp_path / "lock").open("w+b") as lock:
        fd = fcntl.fcntl(lock.fileno(), fcntl.F_DUPFD_CLOEXEC, 64)
        native = ["--nvram-id", DEVICE, "--nvram-transition-fd", str(fd)]
        inputs = native_nvram.LaunchInputs("on", ["NS_NVRAM_NATIVE_WIRE=1", "NS_NEWWORLD_RESTART=0"],
                                           native, (fd,), DEVICE, tmp_path / "vm.sheepvm")
        monkeypatch.setenv(native_nvram.HANDOFF_ENV, "{}")
        monkeypatch.setattr(check.native_nvram, "launch_inputs", lambda mode, **kw: inputs)
        try:
            rc = check.main(["--system", str(system), "--artifacts", str(tmp_path / "ev")])
        finally:
            os.close(fd)
    command = launched[0]
    assert rc == 1  # the fake has no READY: the native arm cannot rescue a FAIL
    assert observed == [(fd,)] and command[-len(native) - 3:] == ["--", TEST_BOOT_ARG, "--", *native]
    assert "NS_NVRAM_NATIVE_WIRE=1" in command and "NS_NEWWORLD_RESTART=0" in command
    result = json.loads((tmp_path / "ev/installed-target-check.json").read_text())
    assert result["native_nvram"]["witness"]["ok"] and result["native_nvram"]["device"] == DEVICE


@pytest.mark.parametrize("log,store_result,expected", [
    ("", None, "UNMEASURED"),
    ("[NVRAM-NATIVE-WIRE] OWNER admitted generation=1\n",
     {"ok": False, "readable": False, "reason": "absent"}, "UNMEASURED"),
    ("[NVRAM-NATIVE-WIRE] OWNER admitted generation=1\n",
     {"ok": False, "readable": True, "reason": "no bank"}, "FAIL"),
    ("[NVRAM-NATIVE-WIRE] OWNER admitted generation=1\n", {"ok": True, "readable": True}, "PASS"),
])
def test_native_verdict_never_upgrades_and_needs_both_witnesses(monkeypatch, log, store_result, expected):
    monkeypatch.setattr(check.native_nvram, "store_witness", lambda inputs: store_result)
    inputs = native_nvram.LaunchInputs("on", device=DEVICE)
    assert check.native_verdict(inputs, log, "PASS", [], {})[0] == expected
    assert check.native_verdict(inputs, log, "FAIL", ["x"], {})[0] == "FAIL"


def test_off_arm_launch_is_unchanged_and_flags_a_stray_wire(monkeypatch, tmp_path):
    system, launched = _boot(monkeypatch, tmp_path, "")
    monkeypatch.delenv(native_nvram.HANDOFF_ENV, raising=False)
    check.main(["--system", str(system), "--artifacts", str(tmp_path / "ev"), "--native-nvram", "off"])
    assert not any("NVRAM" in token for token in launched[0])
    off = native_nvram.LaunchInputs("off")
    assert check.native_verdict(off, "[NVRAM-NATIVE-WIRE] config diagnostics=0\n", "PASS", [], {})[0] == "UNMEASURED"


# --- run_newworld: which runs get the device, and where the handoff goes -------------------

def _nw_args(**overrides):
    import argparse
    values = dict(profile="newworld-e2e-v0228", native_nvram="auto", ab_env=None, ab_pref=None,
                  observer_campaign=False, aa_calibration=False, host_exclusive=False,
                  arm_label=None, measurement_kind=None)
    values.update(overrides)
    return argparse.Namespace(**values)


@pytest.mark.parametrize("overrides,expected", [
    ({}, "on"),
    ({"profile": "newworld-e2e"}, "off"),            # v02.27 9.2.1: the engine refuses it
    ({"native_nvram": "off"}, "off"),
    ({"arm_label": "on", "measurement_kind": "timing"}, "off"),  # shared timing history
    ({"host_exclusive": True}, "off"),
    ({"observer_campaign": True}, "off"),
])
def test_newworld_auto_is_functional_v0228_only(overrides, expected):
    import run_newworld
    assert run_newworld.resolve_native_mode(_nw_args(**overrides)) == expected


@pytest.mark.parametrize("overrides", [{"native_nvram": "on", "profile": "newworld-e2e"},
                                       {"native_nvram": "on", "ab_env": "NS_X"}])
def test_newworld_explicit_on_outside_scope_is_refused(overrides):
    import run_newworld
    with pytest.raises(ValueError):
        run_newworld.resolve_native_mode(_nw_args(**overrides))


def test_newworld_handoff_follows_prefs_after_second_separator(tmp_path):
    import argparse
    import run_newworld
    args = argparse.Namespace(boot_timeout=120.0, shutdown_timeout=90.0, profile="newworld-e2e-v0228",
                              env=["NS_NVRAM_NATIVE_WIRE=1"], verify_pointer=False,
                              host_exclusive=False, slot_exclusive=False, arm_label=None,
                              pref=["ramsize=1"])
    native = ["--nvram-id", DEVICE, "--nvram-transition-fd", "64"]
    command = run_newworld.boot_command(args, tmp_path / "m.iso", native)
    assert command[-9:] == ["--", TEST_BOOT_ARG, "--", "--ramsize", "1", *native]
    args.pref = []
    assert run_newworld.boot_command(args, tmp_path / "m.iso", native)[-7:] == ["--", TEST_BOOT_ARG, "--", *native]
    assert run_newworld.boot_command(args, tmp_path / "m.iso")[-2:] == ["--", TEST_BOOT_ARG]


# --- wave 2: apps-922 lanes and audio-922 --------------------------------------------------

@pytest.mark.parametrize("lane", ["sound-panel", "simpletext"])
def test_apps_default_on_without_creator_is_unmeasured_and_boots_nothing(lane, tmp_path, monkeypatch):
    import run_apps_922 as apps
    monkeypatch.setattr(apps, "SlotRunner", lambda *a, **k: pytest.fail("no runner may be built"))
    assert apps.main([lane, "--artifact-dir", str(tmp_path / "out")]) == 4


def test_apps_native_check_maps_witnesses():
    import run_apps_922 as apps
    on = native_nvram.LaunchInputs("on", device=DEVICE, bundle=Path("/nonexistent/vm.sheepvm"))
    with pytest.raises(native_nvram.Unavailable, match="unproven"):
        apps._native_check(on, "[READY]\n", {})
    with pytest.raises(native_nvram.Unavailable, match="unreadable"):
        apps._native_check(on, "[NVRAM-NATIVE-WIRE] OWNER admitted generation=1\n", {})
    result: dict = {}
    apps._native_check(native_nvram.LaunchInputs("off"), "[READY]\n", result)
    assert result["native_nvram"]["witness"]["ok"]


def test_apps_wrapped_child_hands_native_inputs_to_the_slot_runner(tmp_path, monkeypatch):
    import run_apps_922 as apps
    inputs = native_nvram.LaunchInputs("on", ["NS_NVRAM_NATIVE_WIRE=1"], ["--nvram-id", DEVICE], (70,),
                                       DEVICE, tmp_path / "vm.sheepvm")
    monkeypatch.setenv(native_nvram.HANDOFF_ENV, "{}")
    monkeypatch.setattr(apps.native_nvram, "launch_inputs", lambda mode: inputs)
    seen = {}

    def boot(lane, artifacts, result, env, sound=False, native=None, su_mode="off", *, owner=None, functional_slot=False):
        seen["native"] = native
        raise apps.MissingMedia("stop before any guest")
    monkeypatch.setattr(apps, "_boot", boot)
    out = tmp_path / "out"
    (out / "native-nvram").mkdir(parents=True)  # what the parent's wrap leaves behind
    assert apps.main(["simpletext", "--artifact-dir", str(out)]) == 4
    assert seen["native"] is inputs
    assert json.loads((out / "result.json").read_text())["native_nvram"]["device"] == DEVICE


def test_audio_forwards_arm_and_refuses_a_different_scored_arm(tmp_path, monkeypatch):
    import run_audio_922 as audio
    calls = []

    def run(command, **_):
        calls.append(command)
        nw = Path(command[command.index("--artifact-dir") + 1])
        nw.mkdir(parents=True)
        pcm = next(c.split("=", 1)[1] for c in command if c.startswith("SDL_AUDIO_DISK_OUTPUT_FILE="))
        (nw / "timing.json").write_text(json.dumps({
            "verdict": "PASS", "run_dir": "/r", "lifecycle_lease": {"rundir": "/r"},
            "launch_env": f"SDL_AUDIO_DISK_OUTPUT_FILE={pcm}", "native_nvram": {"mode": "off"}}))
        return type("R", (), {"returncode": 0})()
    monkeypatch.setattr(audio.subprocess, "run", run)
    assert audio.main(["--artifact-dir", str(tmp_path / "a")]) == audio.EXIT_UNMEASURED
    assert calls[0][calls[0].index("--native-nvram") + 1] == "on"
    record = json.loads((tmp_path / "a/audio-922.json").read_text())
    assert record["verdict"] == "FATAL-HARNESS" and "not the requested" in record["reasons"][0]


# --- wave 3: ATI video and the native ISO install journey ----------------------------------

@pytest.mark.parametrize("mode,profile,expected", [
    ("auto", "newworld-ati-cursor-v0228", "on"), ("auto", "newworld-ati-cursor", "off"),
    ("off", "newworld-ati-cursor-v0228", "off"), ("on", "newworld-ati-cursor-v0228", "on")])
def test_profile_rule(mode, profile, expected):
    assert native_nvram.resolve_for_profile(mode, profile) == expected


def test_profile_rule_refuses_on_for_a_v0227_profile():
    with pytest.raises(ValueError, match="v0228"):
        native_nvram.resolve_for_profile("on", "newworld-ati-cursor")


def test_ati_default_on_without_creator_is_inconclusive_and_launches_nothing(tmp_path, monkeypatch):
    import run_ati_video as ati
    disk = tmp_path / "system.dsk"
    disk.write_bytes(b"")
    monkeypatch.setattr(ati.subprocess, "Popen", lambda *a, **k: pytest.fail("no launch"))
    monkeypatch.setattr(sys, "argv", ["run_ati_video.py", "--system", str(disk)])
    assert ati.main() == 4


@pytest.mark.parametrize("rom,native,guest,packaged,expected", [
    ("auto", "auto", "922", False, ("v02.28", "on")),   # the migrated default
    ("auto", "off", "922", False, ("v02.27", "off")),   # NATIVE_NVRAM=off: the old journey
    ("v02.27", "auto", "922", False, ("v02.27", "off")),
    ("auto", "auto", "921", False, ("v02.27", "off")),
    ("v02.28", "on", "922", False, ("v02.28", "on")),
    ("auto", "auto", "922", True, ("v02.27", "off")),    # the app owns a packaged device
])
def test_native_install_arm_resolution(rom, native, guest, packaged, expected):
    import run_native_atapi_install as install
    assert install.resolve_native_install_arm(rom, native, guest, packaged) == expected


@pytest.mark.parametrize("rom,native,guest,packaged", [
    ("v02.27", "on", "922", False), ("auto", "on", "921", False), ("auto", "on", "922", True)])
def test_native_install_refuses_an_ineligible_on(rom, native, guest, packaged):
    import run_native_atapi_install as install
    with pytest.raises(ValueError):
        install.resolve_native_install_arm(rom, native, guest, packaged)


def test_native_install_launches_carry_the_device_only_when_set(tmp_path, monkeypatch):
    import run_native_atapi_install as install
    seen = []

    class Proc:
        stdout = iter(())
        def poll(self):
            return 0
    def popen(command, **kwargs):
        seen.append((list(command), kwargs.get("pass_fds")))
        return Proc()
    monkeypatch.setattr(install.subprocess, "Popen", popen)
    monkeypatch.setattr(install.run_newworld, "OutputReader", lambda proc: None)
    monkeypatch.setattr(install.run_newworld, "wait_for_launch", lambda *a: tmp_path / "boot.log")
    monkeypatch.setattr(install.product_target, "selected_profile", lambda disk: "newworld-native-product-v0228")
    native = native_nvram.LaunchInputs("on", ["NS_NVRAM_NATIVE_WIRE=1"], ["--nvram-id", DEVICE], (71,), DEVICE)
    monkeypatch.setattr(install, "NATIVE", native)
    install.launch(profile="p", label="l", env={"A": "1"}, expect="")
    install.launch_product_target(tmp_path / "t.dsk", "l", tmp_path)
    (slot, slot_fds), (product, product_fds) = seen
    assert slot[-3:] == ["--", "--nvram-id", DEVICE]
    assert "NS_NVRAM_NATIVE_WIRE=1" in slot and slot_fds == (71,)
    assert product[-5:] == ["--", TEST_BOOT_ARG, "--", "--nvram-id", DEVICE] and product_fds == (71,)
    monkeypatch.setattr(install, "NATIVE", None)
    seen.clear()
    install.launch(profile="p", label="l", env={}, expect="")
    assert seen[0][1] == () and not any("NVRAM" in token for token in seen[0][0])


def test_native_install_witness_needs_both_boots_and_a_valid_store(tmp_path, monkeypatch):
    import run_native_atapi_install as install
    owner = "[NVRAM-NATIVE-WIRE] OWNER admitted generation=1\n"
    installer_log, target_log = tmp_path / "i.log", tmp_path / "t.log"
    installer_log.write_text(owner)
    target_log.write_text("[READY]\n")
    native = native_nvram.LaunchInputs("on", device=DEVICE, bundle=tmp_path / "vm.sheepvm")
    monkeypatch.setattr(install.native_nvram, "store_witness",
                        lambda inputs: {"ok": True, "readable": True})
    assert install.native_install_witness(None, installer_log, target_log) == {"mode": "off"}
    assert "target" in install.native_install_witness(native, installer_log, target_log)["unproven"][0]
    target_log.write_text(owner)
    assert "unproven" not in install.native_install_witness(native, installer_log, target_log)
    monkeypatch.setattr(install.native_nvram, "store_witness",
                        lambda inputs: {"ok": False, "readable": True, "reason": "no bank"})
    with pytest.raises(install.JourneyError, match="no bank"):
        install.native_install_witness(native, installer_log, target_log)


def test_ati_accepts_the_wire_timeout_exit_only_on_the_native_arm():
    import inspect
    import run_ati_video as ati
    source = inspect.getsource(ati.main)
    # A source-level pin: the only accepted non-zero status is the native-arm 124.
    assert 'timeout_exit = native.mode == "on" and rc == 124' in source
    assert 'elif rc != 0:' in source


# --- wave 4: app-created Macs must actually run the default-on device -----------------------

@pytest.mark.parametrize("profile,log,ok,reason", [
    ({"native_nvram_device": DEVICE}, "[NVRAM-NATIVE-WIRE] OWNER admitted generation=1\n", True, None),
    ({}, "[NVRAM-NATIVE-WIRE] OWNER admitted generation=1\n", False, "no enabled native NVRAM device"),
    ({"native_nvram_device": DEVICE, "native_nvram_disabled": True}, "", False, "no enabled"),
    ({"native_nvram_device": DEVICE}, "[READY] desktop settled\n", False, "app launch:"),
])
def test_app_default_witness(profile, log, ok, reason):
    record = native_nvram.app_default_witness(profile, log)
    assert record["ok"] is ok
    if reason:
        assert reason in record["reason"]


@pytest.mark.parametrize("module", ["run_siliconsheep_import", "run_siliconsheep_optical",
                                    "run_software_stage", "run_siliconsheep_shared_folder",
                                    "run_siliconsheep_exchange_disk"])
def test_app_lanes_raise_acceptance_error_on_a_missing_default(module):
    import importlib
    import inspect
    source = inspect.getsource(importlib.import_module(module))
    # Each created-Mac lane checks the stored profile and that boot's own log, and fails.
    assert 'native_nvram.app_default_witness(adapter.profile(vm_id)["profile"]' in source
    assert 'raise siliconsheep.AcceptanceError(native["reason"])' in source


def test_siliconsheep_runners_omit_retired_restart_env(tmp_path):
    """#3360 Stage 3a: packaged and VM runners rely on same-PID default with no NS_NEWWORLD_RESTART."""
    import ast
    import run_newworld_virtual_memory as vm
    import run_siliconsheep_install as ss_install

    assert "NS_NEWWORLD_RESTART" not in ss_install.launch_overlays(tmp_path / "ui")
    assert "NS_NEWWORLD_RESTART" not in vm.launch_overlays(tmp_path / "ui")

    e2e_dir = Path(__file__).resolve().parents[1]
    for runner_name in ("run_siliconsheep_shared_folder.py", "run_siliconsheep_exchange_disk.py"):
        runner_tree = ast.parse((e2e_dir / runner_name).read_text())
        gen1_calls = [
            n for n in ast.walk(runner_tree)
            if isinstance(n, ast.Call)
            and (
                (isinstance(n.func, ast.Attribute) and n.func.attr == "wait_for_new_packaged_boot_log")
                or (isinstance(n.func, ast.Name) and n.func.id == "wait_for_new_packaged_boot_log")
            )
            and any(kw.arg == "expected_generation" and isinstance(kw.value, ast.Constant) and kw.value.value == 1 for kw in n.keywords)
        ]
        assert gen1_calls, f"{runner_name}: missing cold wait_for_new_packaged_boot_log call with expected_generation=1"


def test_siliconsheep_cold_boot_refuses_stale_restart_log(tmp_path):
    """Verify cold launches (expected_generation=1) refuse stale previous logs."""
    import run_siliconsheep_exchange_disk as exchange

    vm_home = tmp_path / "vm"
    vm_home.mkdir()
    boot_log = vm_home / "boot.log"
    boot_log.write_text(
        "[SYSV] osVersion=0x0922\n[READY] desktop settled\n"
        "[RESTART] machine reset/rebind complete\n"
        "[SYSV] osVersion=0x0922\n[READY] desktop settled\n"
    )

    class DummyProc:
        def poll(self):
            return None

    proc = DummyProc()
    # Cold boot (expected_generation=1) MUST NOT return current == previous.
    res = exchange.installer.wait_for_new_packaged_boot_log(
        vm_home, boot_log, proc, timeout=0.1, expected_generation=1,
    )
    assert res is None

    # Restart validation (expected_generation=2) DOES accept the same boot.log.
    res2 = exchange.installer.wait_for_new_packaged_boot_log(
        vm_home, boot_log, proc, timeout=0.1, expected_generation=2,
    )
    assert res2 == boot_log


def test_run_nvram_prepare_su_system_modes_and_refusals(monkeypatch, tmp_path):
    from types import SimpleNamespace
    import run_nvram
    from sse2e import guest_software_update as gsu

    source = tmp_path / "source.dsk"
    source.write_bytes(b"original-bytes")

    # Default as-installed leaves source untouched and returns no edit receipt.
    assert run_nvram.prepare_su_system(source, tmp_path, "as-installed") == (source, None)

    # cp -c failure refuses cleanly without falling back to a full copy.
    monkeypatch.setattr(
        run_nvram.subprocess, "run",
        lambda cmd, **kw: SimpleNamespace(returncode=1),
    )
    with pytest.raises(run_nvram.hilite.HarnessRefusal, match="APFS clone"):
        run_nvram.prepare_su_system(source, tmp_path, "off")
    assert not (tmp_path / "system-su-off.dsk").exists()

    # ScheduleError unlinks the temporary clone and refuses fail-closed.
    def fake_cp_ok(cmd, **kw):
        Path(cmd[3]).write_bytes(Path(cmd[2]).read_bytes())
        return SimpleNamespace(returncode=0)

    monkeypatch.setattr(run_nvram.subprocess, "run", fake_cp_ok)
    monkeypatch.setattr(run_nvram.gsu, "apply_off", lambda *a, **k: (_ for _ in ()).throw(gsu.ScheduleError("bad scpp")))
    with pytest.raises(run_nvram.hilite.HarnessRefusal, match="bad scpp"):
        run_nvram.prepare_su_system(source, tmp_path, "off")
    assert not (tmp_path / "system-su-off.dsk").exists()

    # Successful --guest-su-schedule off returns the clone path and receipt.
    receipt = {"changed": True, "after_sha256": "deadbeef"}
    monkeypatch.setattr(run_nvram.gsu, "apply_off", lambda clone, source: receipt)
    clone, edit = run_nvram.prepare_su_system(source, tmp_path, "off")
    assert clone == tmp_path / "system-su-off.dsk"
    assert clone.exists()
    assert edit == receipt
    assert source.read_bytes() == b"original-bytes"


def test_run_nvram_main_guest_su_schedule_off_passes_clone_and_cleans_up(monkeypatch, tmp_path, capsys):
    import json
    from types import SimpleNamespace
    import run_nvram

    source = tmp_path / "source.dsk"
    app = tmp_path / "silicon-sheep"
    engine = tmp_path / "SheepShaver"
    source.write_bytes(b"source-disk")
    app.write_bytes(b"app-bin")
    engine.write_bytes(b"engine-bin")
    artifacts = tmp_path / "ev"

    receipt = {"changed": True, "after_sha256": "abc12345"}
    stage_systems = []

    def fake_check_output(cmd, **kw):
        if cmd[:3] == ["git", "status", "--porcelain"]:
            return ""
        if cmd[:3] == ["git", "rev-parse", "HEAD"]:
            return "deadbeef"
        raise AssertionError(f"unexpected check_output: {cmd}")

    def fake_run(cmd, **kw):
        if "check-build-fresh.sh" in str(cmd[0]):
            return SimpleNamespace(returncode=0, stdout="", stderr="")
        if cmd[:2] == ["cp", "-c"]:
            Path(cmd[3]).write_bytes(Path(cmd[2]).read_bytes())
            return SimpleNamespace(returncode=0)
        if "--stage" in cmd:
            sys_arg = Path(cmd[cmd.index("--system") + 1])
            assert sys_arg.exists()
            stage_systems.append(sys_arg)
            return SimpleNamespace(returncode=0)
        raise AssertionError(f"unexpected subprocess.run: {cmd}")

    monkeypatch.setattr(run_nvram.subprocess, "check_output", fake_check_output)
    monkeypatch.setattr(run_nvram.subprocess, "run", fake_run)
    monkeypatch.setattr(run_nvram.gsu, "apply_off", lambda clone, source: receipt)

    rc = run_nvram.main([
        "--system", str(source), "--app", str(app), "--engine", str(engine),
        "--backend", "app", "--stages", "health", "--artifacts", str(artifacts),
        "--guest-su-schedule", "off",
    ])
    assert rc == 0
    assert stage_systems == [artifacts / "system-su-off.dsk"]
    # Temporary clone must be deleted in finally.
    assert not (artifacts / "system-su-off.dsk").exists()
    out = capsys.readouterr().out
    assert "su_schedule=disabled-on-clone(sha=abc12345)" in out
    plan = json.loads((artifacts / "plan.json").read_text())
    result = json.loads((artifacts / "result.json").read_text())
    assert plan["guest_su_schedule"] == "off"
    assert plan["guest_su_edit"] == receipt
    assert result["guest_su_schedule"] == "off"
    assert result["guest_su_edit"] == receipt


def test_post_restart_slice_guards_against_stale_sysv():
    """Verify post_restart_slice prevents stale Gen-1 markers from false-passing Gen-2."""
    import run_siliconsheep_install as ss_install

    # With no reset marker yet, yields empty slice.
    pre_reset_log = "[SYSV] osVersion=0x0922\n[READY] desktop settled\n"
    assert ss_install.post_restart_slice(pre_reset_log) == ""

    # Where Gen 1 succeeded but Gen 2 crashed before emitting [SYSV]:
    # the stale Gen-1 [SYSV] must NOT be present in the post-reset slice.
    crashed_gen2_log = (
        "[SYSV] osVersion=0x0922\n"
        "[READY] desktop settled\n"
        "[CUDA] authentic guest RESET acknowledged\n"
        "[RESTART] machine reset/rebind complete\n"
        "[EARLY] crashed before osVersion\n"
    )
    post = ss_install.post_restart_slice(crashed_gen2_log)
    assert "[SYSV] osVersion=0x0922" not in post

    # Where Gen 2 booted successfully:
    healthy_gen2_log = crashed_gen2_log + "[SYSV] osVersion=0x0922\n[READY] desktop settled\n"
    post2 = ss_install.post_restart_slice(healthy_gen2_log)
    assert "[SYSV] osVersion=0x0922" in post2
