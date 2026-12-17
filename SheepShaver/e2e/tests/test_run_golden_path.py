from pathlib import Path
import json
import sys
import types

import pytest

import run_golden_path as golden


def test_run_captures_failing_childs_output_tail(tmp_path, capsys):
    """A failing child's own diagnostic must reach the raised GoldenPathError, not just the
    terminal -- that message is what ends up in the FAIL line and golden-path.json, the
    machine-readable evidence a later reader or agent parses. Before this fix, `run()` used
    subprocess.run() without capturing output, so only the exit code and command line were
    recorded and the child's own JourneyError-style diagnostic was lost.
    """
    script = tmp_path / "child.py"
    script.write_text(
        "import sys\n"
        "print('line one: setting up')\n"
        "print('line two: the real cause of the failure is X')\n"
        "sys.exit(7)\n"
    )

    with pytest.raises(golden.GoldenPathError) as excinfo:
        golden.run([sys.executable, str(script)], cwd=tmp_path)

    message = str(excinfo.value)
    assert "exited 7" in message
    assert "the real cause of the failure is X" in message

    # Also streamed live to the terminal -- these stages run for minutes, so a silent run is
    # unacceptable even though the tail is also captured for the exception.
    captured = capsys.readouterr()
    assert "the real cause of the failure is X" in captured.out


def test_run_tail_is_bounded(tmp_path):
    """A chatty failing stage must not balloon the error message or golden-path.json."""
    script = tmp_path / "chatty.py"
    script.write_text(
        "import sys\n"
        "for i in range(200):\n"
        "    print(f'line {i}')\n"
        "sys.exit(1)\n"
    )

    with pytest.raises(golden.GoldenPathError) as excinfo:
        golden.run([sys.executable, str(script)], cwd=tmp_path)

    message = str(excinfo.value)
    # Only the bounded tail survives -- earliest lines are gone, latest lines are present.
    assert "line 0\n" not in message
    assert "line 199" in message
    assert message.count("line ") <= golden.TAIL_LINES


def test_run_succeeds_silently(tmp_path):
    script = tmp_path / "ok.py"
    script.write_text("print('all good')\n")
    golden.run([sys.executable, str(script)], cwd=tmp_path)


def _install_stage_env(monkeypatch, tmp_path, base_env):
    seen = {}
    monkeypatch.setattr(golden, "run", lambda command, *, cwd, env=None: seen.update(env=env))
    library = tmp_path / "VMs"
    library.mkdir()
    (library / "vms.json").write_text('[{"id": "mac-1"}]')
    stage = next(s for s in golden.STAGES if s.name == "install")
    golden.run_stage(stage, base_env=base_env, library=library, work=tmp_path,
                  iso=tmp_path / "x.iso", package_binary=tmp_path / "app",
                  emulator=tmp_path / "SheepShaver")
    return seen["env"]


def test_install_stage_gets_the_measured_copy_budgets(monkeypatch, tmp_path):
    # #2090: the 900 s runner default cannot fit a real 9.2.2 copy.
    env = _install_stage_env(monkeypatch, tmp_path, {"PATH": "/bin"})
    assert env["NS_E2E_INSTALLER_COPY_TIMEOUT"] == "4200"
    assert env["NS_E2E_NATIVE_ATAPI_INSTALLER_BOOT_TIMEOUT"] == "5400"
    assert env["PATH"] == "/bin"


@pytest.mark.parametrize("name", ["install", "shared-folder", "create"])
def test_golden_only_install_stage_delegates_admission(monkeypatch, tmp_path, name):
    commands = []
    monkeypatch.setattr(golden, "run", lambda command, **_kwargs: commands.append(command))
    library = tmp_path / "VMs"
    library.mkdir()
    (library / "vms.json").write_text('[{"id": "mac-1"}]')
    golden.run_stage(_stage(name), base_env={}, library=library, work=tmp_path,
                     iso=tmp_path / "media.iso", package_binary=tmp_path / "app",
                     emulator=tmp_path / "engine")
    command, = commands
    if name == "install":
        assert command[:2] == [sys.executable, str(golden.HERE / "run_native_atapi_install.py")]
        assert "--existing-library" in command and "--existing-vm-id" in command
    elif name == "create":
        assert command[:10] == [
            str(golden.HOST_LEASE), "shared", "--purpose", f"golden path {name}", "--",
            str(golden.HOST_LEASE), "gui", "--purpose", f"golden path {name}", "--",
        ]
    else:
        assert command[:5] == [str(golden.HOST_LEASE), "shared", "--purpose",
                               f"golden path {name}", "--"]


def test_install_stage_budget_stays_caller_overridable(monkeypatch, tmp_path):
    env = _install_stage_env(monkeypatch, tmp_path,
                             {"NS_E2E_INSTALLER_COPY_TIMEOUT": "60",
                              "NS_E2E_NATIVE_ATAPI_INSTALLER_BOOT_TIMEOUT": "120"})
    assert env["NS_E2E_INSTALLER_COPY_TIMEOUT"] == "60"
    assert env["NS_E2E_NATIVE_ATAPI_INSTALLER_BOOT_TIMEOUT"] == "120"


# --- #2501: a locked host desktop is UNMEASURED, never a FAIL ---------------------------------

def _stage(name):
    return next(s for s in golden.STAGES if s.name == name)


def test_only_webview_stages_need_the_host_desktop():
    assert [s.name for s in golden.STAGES if s.needs_host_desktop] == [
        "create", "return", "console-interaction", "console-lifecycle", "unclassic"]


def test_precheck_refuses_only_a_measured_lock(monkeypatch, capsys):
    monkeypatch.setattr(golden, "desktop_lock_state",
                        lambda: ("locked", "current-user console is locked"))
    with pytest.raises(golden.StageUnmeasured, match="console-interaction"):
        golden.require_host_desktop(_stage("console-interaction"))
    # A helper stage does not read the lock at all.
    monkeypatch.setattr(golden, "desktop_lock_state",
                        lambda: pytest.fail("install must not probe the desktop"))
    golden.require_host_desktop(_stage("install"))
    # Unknown is never "unlocked", but it is not a measured lock either: proceed with a note
    # and leave the decision to the spec's own visibility check.
    monkeypatch.setattr(golden, "desktop_lock_state",
                        lambda: ("unknown", "desktop lock state UNMEASURED: x"))
    golden.require_host_desktop(_stage("console-interaction"))
    assert "UNMEASURED: x" in capsys.readouterr().out
    monkeypatch.setattr(golden, "desktop_lock_state", lambda: ("unlocked", "flag false"))
    golden.require_host_desktop(_stage("console-interaction"))


def _webview_failure(monkeypatch, tmp_path, record):
    """Run a webview stage whose wdio child fails after writing `record` (or nothing)."""
    def fake_run(command, *, cwd, env=None):
        if record is not None:
            payload = dict(record)
            if payload.get("nonce") == "<attempt>":
                payload["nonce"] = env[golden.REFUSAL_NONCE_ENV]
            golden.Path(env[golden.REFUSAL_FILE_ENV]).write_text(json.dumps(payload))
        raise golden.GoldenPathError("exited 1: wdio")
    monkeypatch.setattr(golden, "run", fake_run)
    golden.run_stage(_stage("console-interaction"), base_env={}, library=tmp_path / "VMs",
                     work=tmp_path, iso=tmp_path / "x.iso", package_binary=tmp_path / "app",
                     emulator=tmp_path / "SheepShaver")


def test_spec_refusal_with_this_attempts_nonce_is_unmeasured(monkeypatch, tmp_path):
    with pytest.raises(golden.StageUnmeasured, match="host desktop locked"):
        _webview_failure(monkeypatch, tmp_path,
                         {"nonce": "<attempt>", "state": "locked", "detail": "locked"})


def test_failure_without_a_matching_locked_refusal_stays_fail(monkeypatch, tmp_path):
    for record in (None,
                   {"nonce": "<attempt>", "state": "unknown", "detail": "not published"},
                   {"nonce": "<attempt>", "state": "unlocked", "detail": "flag false"},
                   {"nonce": "stale-run", "state": "locked", "detail": "locked"}):
        with pytest.raises(golden.GoldenPathError) as excinfo:
            _webview_failure(monkeypatch, tmp_path, record)
        assert not isinstance(excinfo.value, golden.StageUnmeasured), record


def test_stale_refusal_file_is_removed_before_the_attempt(monkeypatch, tmp_path):
    (tmp_path / "host-refusal-console-interaction.json").write_text(
        '{"nonce": "x", "state": "locked"}')
    seen = {}

    def fake_run(command, *, cwd, env=None):
        seen["exists"] = golden.Path(env[golden.REFUSAL_FILE_ENV]).exists()
    monkeypatch.setattr(golden, "run", fake_run)
    golden.run_stage(_stage("console-interaction"), base_env={}, library=tmp_path / "VMs",
                     work=tmp_path, iso=tmp_path / "x.iso", package_binary=tmp_path / "app",
                     emulator=tmp_path / "SheepShaver")
    assert seen == {"exists": False}


def _saved_mac(library, machine_type):
    library.mkdir(exist_ok=True)
    (library / "vms.json").write_text(json.dumps([{
        "id": "test.sheepvm", "machine_target": "newworld", "machine_type": machine_type,
    }]))


@pytest.mark.parametrize(("saved", "requested"), [("desktop", "laptop"), ("laptop", "desktop"),
                                                  ("auto", "laptop")])
def test_resume_rejects_mismatched_machine_type(tmp_path, saved, requested):
    _saved_mac(tmp_path, saved)
    with pytest.raises(golden.GoldenPathError, match=f"configured as {saved}"):
        golden.resume_machine_type(tmp_path, requested)
    assert golden.resume_machine_type(tmp_path, None) == saved


def _main(monkeypatch, tmp_path, *, lock, stage_error=None):
    """Drive main() for one stage with every host boundary substituted."""
    monkeypatch.setitem(sys.modules, "run_native_atapi_install",
                        types.SimpleNamespace(resolve=lambda name: tmp_path / "x.iso"))
    monkeypatch.setitem(sys.modules, "run_siliconsheep_install",
                        types.SimpleNamespace(PACKAGED_BINARY=tmp_path / "app",
                                              EMULATOR=tmp_path / "SheepShaver"))
    (tmp_path / "x.iso").write_text("")
    _saved_mac(tmp_path / "VMs", "desktop")
    monkeypatch.setattr(golden, "desktop_lock_state", lambda: lock)
    reaped = []
    monkeypatch.setattr(golden, "reap_stage_leftovers", lambda library: reaped.append(library))

    def fake_stage(stage, **_):
        if stage_error is not None:
            raise stage_error
    monkeypatch.setattr(golden, "run_stage", fake_stage)
    code = golden.main(["--stage", "console-interaction", "--library", str(tmp_path / "VMs"),
                        "--work", str(tmp_path)])
    record = json.loads((tmp_path / "artifacts" / "golden-path.json").read_text())
    return code, record, reaped


def _verdicts(out):
    return [line for line in out.splitlines() if line.startswith(golden.VERDICT_PREFIX)]


def test_main_scores_a_measured_lock_unmeasured_with_its_own_verdict(monkeypatch, tmp_path,
                                                                     capsys):
    code, record, reaped = _main(monkeypatch, tmp_path,
                                 lock=("locked", "current-user console is locked"))
    out = capsys.readouterr().out
    assert code == golden.UNMEASURED_EXIT
    assert record["verdict"] == "UNMEASURED"
    assert record["unmeasuredStage"] == "console-interaction"
    assert ("UNMEASURED: host desktop locked (current-user console) -- unlock and rerun from "
            "stage `console-interaction`") in out
    assert "FAIL" not in out
    # The last verdict line is what tools/gates.sh scores.
    assert _verdicts(out)[-1] == ("GOLDEN-PATH: UNMEASURED host-desktop-locked "
                                  "stage=console-interaction")
    assert reaped


def test_main_keeps_a_real_failure_on_a_visible_desktop_fail(monkeypatch, tmp_path, capsys):
    code, record, _ = _main(monkeypatch, tmp_path, lock=("unlocked", "flag false"),
                            stage_error=golden.GoldenPathError("guest regression"))
    assert code == 1 and record["verdict"] == "FAIL"
    assert _verdicts(capsys.readouterr().out)[-1] == "GOLDEN-PATH: FAIL stage=console-interaction"


def test_main_hidden_console_with_unknown_lock_stays_fail(monkeypatch, tmp_path, capsys):
    code, record, _ = _main(
        monkeypatch, tmp_path, lock=("unknown", "desktop lock state UNMEASURED: x"),
        stage_error=golden.GoldenPathError("Console is hidden; lock state UNKNOWN"))
    assert code == 1 and record["verdict"] == "FAIL"
    assert _verdicts(capsys.readouterr().out)[-1] == "GOLDEN-PATH: FAIL stage=console-interaction"


def test_main_pass_prints_pass_verdict(monkeypatch, tmp_path, capsys):
    code, record, reaped = _main(monkeypatch, tmp_path, lock=("unlocked", "flag false"))
    assert code == 0 and record["verdict"] == "PASS" and not reaped
    assert _verdicts(capsys.readouterr().out) == ["GOLDEN-PATH: PASS"]


def test_wizard_choices_reach_every_stage_and_the_record(monkeypatch, tmp_path):
    monkeypatch.setitem(sys.modules, "run_native_atapi_install",
                        types.SimpleNamespace(resolve=lambda name: tmp_path / "x.iso"))
    monkeypatch.setitem(sys.modules, "run_siliconsheep_install",
                        types.SimpleNamespace(PACKAGED_BINARY=tmp_path / "app",
                                              EMULATOR=tmp_path / "SheepShaver"))
    (tmp_path / "x.iso").write_text("")
    monkeypatch.setattr(golden, "desktop_lock_state", lambda: ("unlocked", "flag false"))
    monkeypatch.setattr(golden, "reap_stage_leftovers", lambda library: None)
    for argv, expected in (
        ([], ("on", "desktop")),
        (["--native-nvram", "off", "--machine-type", "laptop"], ("off", "laptop")),
    ):
        _saved_mac(tmp_path / "VMs", expected[1])
        seen = []
        monkeypatch.setattr(golden, "run_stage",
                            lambda stage, base_env, **_: seen.append(
                                (base_env["NS_SILICONSHEEP_UI_TEST_NATIVE_NVRAM"],
                                 base_env["NS_SILICONSHEEP_UI_TEST_MACHINE_TYPE"])))
        assert golden.main(["--stage", "console-interaction", "--library", str(tmp_path / "VMs"),
                            "--work", str(tmp_path), *argv]) == 0
        assert seen == [expected]
        record = json.loads((tmp_path / "artifacts" / "golden-path.json").read_text())
        assert (record["nativeNvram"], record["machineType"]) == expected


def test_desktop_lock_state_uses_the_shared_sheeplib_reader(monkeypatch):
    tools = str(golden.REPO / "SheepShaver" / "tools")
    monkeypatch.syspath_prepend(tools)
    from sheeplib import golden_path
    monkeypatch.setattr(golden_path, "desktop_lock_state", lambda: ("locked", "shared"))
    assert golden.desktop_lock_state() == ("locked", "shared")


# #2502: the install stage's load-confounded shutdown arrives as an in-band refusal file.
def _install_failure(monkeypatch, tmp_path, record):
    (tmp_path / "VMs").mkdir(exist_ok=True)
    (tmp_path / "VMs" / "vms.json").write_text(json.dumps([{"id": "vm-1"}]))
    seen = {}

    def fake_run(command, *, cwd, env=None):
        seen["env"] = env
        if record is not None:
            payload = dict(record)
            if payload.get("nonce") == "<attempt>":
                payload["nonce"] = env[golden.REFUSAL_NONCE_ENV]
            golden.Path(env[golden.REFUSAL_FILE_ENV]).write_text(json.dumps(payload))
        raise golden.GoldenPathError("exited 5: run_native_atapi_install.py")
    monkeypatch.setattr(golden, "run", fake_run)
    try:
        golden.run_stage(_stage("install"), base_env={}, library=tmp_path / "VMs",
                         work=tmp_path, iso=tmp_path / "x.iso", package_binary=tmp_path / "app",
                         emulator=tmp_path / "SheepShaver")
    finally:
        assert golden.REFUSAL_FILE_ENV in seen["env"]


def test_install_load_refusal_for_this_attempt_is_unmeasured(monkeypatch, tmp_path):
    with pytest.raises(golden.StageUnmeasured) as excinfo:
        _install_failure(monkeypatch, tmp_path, {"nonce": "<attempt>",
                                                 "state": "load-confounded-shutdown",
                                                 "detail": "mutated-target: UNMEASURED"})
    assert excinfo.value.reason == "load-confounded-shutdown"
    assert "load-confounded shutdown during stage `install`" in str(excinfo.value)


def test_install_failure_without_a_matching_load_refusal_stays_fail(monkeypatch, tmp_path):
    for record in (None,
                   {"nonce": "<attempt>", "state": "locked", "detail": "wrong state"},
                   {"nonce": "stale-run", "state": "load-confounded-shutdown"}):
        with pytest.raises(golden.GoldenPathError) as excinfo:
            _install_failure(monkeypatch, tmp_path, record)
        assert not isinstance(excinfo.value, golden.StageUnmeasured), record


def test_main_scores_a_load_confounded_install_unmeasured(monkeypatch, tmp_path, capsys):
    code, record, reaped = _main(
        monkeypatch, tmp_path, lock=("unlocked", "flag false"),
        stage_error=golden.StageUnmeasured("load-confounded shutdown during stage `x`: d",
                                           reason="load-confounded-shutdown"))
    out = capsys.readouterr().out
    assert code == golden.UNMEASURED_EXIT
    assert record["verdict"] == "UNMEASURED" and record["reason"] == "load-confounded-shutdown"
    assert "host desktop locked" not in out
    assert _verdicts(out)[-1] == ("GOLDEN-PATH: UNMEASURED load-confounded-shutdown "
                                  "stage=console-interaction")
    assert reaped


@pytest.mark.parametrize("choice", ["on", "off"])
def test_console_phase_arms_passive_service_in_actual_app_environment(monkeypatch, tmp_path, choice):
    # The frontend's diagnostic allowlist strips this producer from localStorage.
    # Both routes must actually arm it before the real app starts; absence is not zero.
    seen = {}
    def stop_before_webview(command, *, cwd, env=None):
        seen.update(env)
        raise golden.GoldenPathError("fixture stop before webview")
    monkeypatch.setattr(golden, "run", stop_before_webview)
    stage = next(s for s in golden.STAGES if s.name == "console-lifecycle")
    base = {"NS_SILICONSHEEP_UI_TEST_NATIVE_NVRAM": choice}
    with pytest.raises(golden.GoldenPathError, match="fixture stop"):
        golden.run_stage(stage, base_env=base, library=tmp_path / "VMs", work=tmp_path,
                         iso=tmp_path / "media.iso", package_binary=tmp_path / "app",
                         emulator=tmp_path / "engine")
    assert seen["NS_NVRAM_SERVICE_WITNESS"] == "1"
    assert "NS_NVRAM_NATIVE_WIRE" not in seen
    assert "NS_NVRAM_SERVICE_WITNESS" not in base


def test_unclassic_requires_a_fresh_completed_webview(tmp_path, monkeypatch):
    stage = _stage("unclassic")
    assert stage not in golden.DEFAULT_STAGES
    assert "Software Center" in stage.summary and "Firefox" in stage.summary
    assert "Calculator" not in stage.summary and "Mousepad" not in stage.summary
    assert "unclassic-dev" in golden.resume_hint(stage, tmp_path, tmp_path)
    monkeypatch.delenv("NS_UNCLASSIC_KIT", raising=False)
    with pytest.raises(SystemExit):
        golden.main(["--stage", "unclassic", "--library", str(tmp_path)])
    monkeypatch.setenv("NS_UNCLASSIC_KIT", str(tmp_path))
    with pytest.raises(SystemExit):
        golden.main(["--all", "--stage", "unclassic"])
    with pytest.raises(SystemExit):
        golden.main(["--stage", "create", "--stage", "unclassic"])
    monkeypatch.setattr(golden, "webview_env", lambda base, phase: dict(base))

    def complete(command, *, cwd, env):
        assert env["NS_SILICONSHEEP_UI_TEST_UNCLASSIC"] == "on"
        (Path(env["NS_PHASE_ARTIFACT_ROOT"]) / "unclassic-complete.json").write_text("{}")

    args = dict(base_env={}, library=tmp_path, work=tmp_path, iso=tmp_path,
                package_binary=tmp_path, emulator=tmp_path)
    monkeypatch.setattr(golden, "run", complete)
    golden.run_stage(stage, **args)
    monkeypatch.setattr(golden, "run", lambda *a, **kw: None)
    with pytest.raises(golden.GoldenPathError, match="post-shutdown"):
        golden.run_stage(stage, **args)
