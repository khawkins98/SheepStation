"""sse2e/system_alert.py: an alert still up at shutdown is found, from recorded 9.2.2 evidence.

Fixtures (2026-11-01, universal 9.2.2 ISO x v02.28 x VM off, `make e2e` lane, this branch's
build; full runs under /Users/Shared/macemu/dumps/system-alert-capture-20261101/):
  * boot-922-native-{on,off}-nm-trace-excerpt.txt: the [NM-TRACE]/[READY]/[APP]/shutdown lines
    of one native-NVRAM ON boot (the AppleTalk alert was on screen) and one OFF boot (clean).
  * uidump-922-appletalk-nm-alert-unlisted.json: a UIDUMP snapshot taken while that alert was
    visible. It lists no such window, which is why the NM tracer exists.
  * uidump-922-shutdown-dialog-native.json: the harness's own Shut Down dialog (a real dialog).
"""
import errno
import json
from pathlib import Path

import pytest

from sse2e import system_alert, uidump

FIX = Path(__file__).parent / "fixtures"
ON = (FIX / "boot-922-native-on-nm-trace-excerpt.txt").read_text()
OFF = (FIX / "boot-922-native-off-nm-trace-excerpt.txt").read_text()


def snap(name):
    return uidump.Snapshot(json.loads((FIX / name).read_text()))


def test_the_appletalk_alert_is_found_from_the_recorded_on_boot():
    report = system_alert.scan_nm(ON)
    assert report.status == "alert"
    assert "AppleTalk connection" in report.reason
    assert [a["rec"] for a in report.alerts] == ["00b6c75c"]


def test_the_recorded_off_boot_is_clear_with_a_live_witness():
    report = system_alert.scan_nm(OFF)
    assert report.status == "clear"
    assert "22 install(s)" in report.reason


def test_uidump_and_app_are_blind_to_it_which_is_why_nm_trace_exists():
    # Recorded while the alert floated over the Finder: neither other reader sees it.
    assert system_alert.scan_snapshot(snap("uidump-922-appletalk-nm-alert-unlisted.json")).status \
        == "clear"
    assert system_alert.scan_log(ON).status == "clear"


def test_combined_verdict_and_modes():
    on = system_alert.combine(system_alert.scan_nm(ON), system_alert.scan_log(ON))
    off = system_alert.combine(system_alert.scan_nm(OFF), system_alert.scan_log(OFF))
    assert (on.status, off.status) == ("alert", "clear")
    assert system_alert.scored(on, "enforce") == "FAIL"
    assert system_alert.scored(on, "report") is None   # explicit diagnostic opt-out
    assert system_alert.scored(on, "off") is None
    assert system_alert.scored(off, "enforce") is None
    assert system_alert.DEFAULT_MODE == "enforce"


def test_a_missing_or_blind_tracer_is_unmeasured_not_clear():
    no_trace = "\n".join(l for l in OFF.splitlines() if "[NM-TRACE]" not in l)
    assert system_alert.scan_nm(no_trace).status == "unmeasured"
    blind = OFF.replace("summary installs=22", "summary installs=0")
    assert system_alert.scan_nm(blind).status == "unmeasured"
    assert system_alert.scored(system_alert.scan_nm(no_trace), "enforce") == "UNMEASURED"


def test_an_alert_removed_before_shutdown_is_not_outstanding():
    removed = ON.replace("[BOOT] host shutdown requested",
                         "[NM-TRACE] remove rec=00b6c75c qtype=8\n[BOOT] host shutdown requested")
    assert system_alert.scan_nm(removed).status == "clear"
    # ...but a removal after the shutdown request does not clear it.
    late = ON + "\n[NM-TRACE] remove rec=00b6c75c qtype=8\n"
    assert system_alert.scan_nm(late).status == "alert"


def test_an_unreadable_alert_text_is_unmeasured():
    unreadable = ON.replace(
        'len=120 text="An error occurred while trying to start up your AppleTalk connection.  '
        'The built-in LocalTalk port will be used instead."', "str=00b6c8a7 text=<unreadable>")
    assert unreadable != ON
    assert system_alert.scan_nm(unreadable).status == "unmeasured"


def test_dialog_readers_on_recorded_snapshots():
    shutdown = system_alert.scan_snapshot(snap("uidump-922-shutdown-dialog-native.json"))
    assert shutdown.status == "alert"
    assert "Shut Down" in shutdown.alerts[0]["buttons"]
    assert system_alert.scan_snapshot(None).status == "unmeasured"


def test_app_reader_window_and_allowlist():
    ready = "[READY] desktop settled frontApp='Finder' menubar=20 modal=0 ticks=906 (15.1s)"
    pre = "[APP] frontApp='Finder' modal=0 win=0x9e0190 title='Mac OS 9.2.2' ticks=782"
    dialog = "[APP] frontApp='Finder' modal=1 win=0x83c810 title='' ticks=4611"
    assistant = "[APP] frontApp='Mac OS Setup Assistant' modal=1 win=0x1 title='' ticks=5000"
    stop = "[BOOT] host shutdown requested — ADB Power key down"
    assert system_alert.scan_log("\n".join([pre, ready, dialog, stop])).status == "alert"
    # After the harness's own request the Shut Down dialog is expected.
    assert system_alert.scan_log("\n".join([pre, ready, stop, dialog])).status == "clear"
    # The harness's own Cmd-Q of the Setup Assistant is allowlisted with a reason.
    assert system_alert.scan_log("\n".join([pre, ready, assistant, stop])).status == "clear"
    assert all(a.reason for a in system_alert.ALLOWLIST)
    assert system_alert.scan_log(ready).status == "unmeasured"   # no [APP] printer at all


def test_installed_target_judge_scores_only_when_enforcing():
    import run_installed_target_check as check
    log = check.SYSV_922 + "\n" + check.READY + "\n" + check.VM_POLICY_HYBRID + "\n" + check.VM_HYBRID + "\n" + check.VM_DECLINED
    alert = system_alert.scan_nm(ON)
    clean = {"status": "clean"}
    no_modal = {"awaiting_input": False}
    assert check.judge(log, dserr=clean, modal=no_modal, alert=alert,
                       alert_mode="report")[0] == "PASS"
    verdict, reasons = check.judge(log, dserr=clean, modal=no_modal, alert=alert)
    assert verdict == "FAIL" and any("AppleTalk" in r for r in reasons)


def test_installed_target_arms_the_tracer_only_when_asked(tmp_path):
    import run_installed_target_check as check
    base = check.product_boot_command(tmp_path / "d.dsk", "p", "l", 60, tmp_path)
    armed = check.product_boot_command(tmp_path / "d.dsk", "p", "l", 60, tmp_path, nm_trace=True)
    assert system_alert.NM_TRACE_ENV not in base
    assert armed[-2:] == ["--env", system_alert.NM_TRACE_ENV]


def _run_newworld_stubbed(tmp_path, monkeypatch, boot_log_text, extra_argv=()):
    """Run production run_newworld.main() with stubbed launch/VNC/shutdown so CLI parsing,
    arm_nm_reader, alert judging, and fast_path recording execute for real."""
    from types import SimpleNamespace
    import run_newworld

    tmp_path.mkdir(parents=True, exist_ok=True)
    media = tmp_path / "media.iso"
    media.write_bytes(b"media")
    binary = tmp_path / "SheepShaver"
    binary.write_bytes(b"binary")
    run_dir = tmp_path / "slots" / "slot0" / "runs" / "admitted"
    run_dir.mkdir(parents=True, exist_ok=True)
    (run_dir / "boot.log").write_text(boot_log_text)
    (run_dir / "prefs").write_text("vncport 5901\n")
    (run_dir / "launch").write_text(f"binary={binary}\nlabel=newworld-e2e\n")
    identity = run_newworld.LifecycleLeaseIdentity(
        lease_path=run_dir.parents[1] / "lease", run_dir=run_dir,
        rundir_text=str(run_dir), wrapper_pid=100, emulator_pid=101, start=1000,
        label="newworld-e2e", binary=binary)
    manifest = tmp_path / "baseline.json"
    manifest.write_text("{}")
    observed_envs: list[list[str]] = []

    class Proc:
        pid = 50
        stdout = None

        def poll(self):
            return None

        def wait(self, **_kw):
            return 0

        def terminate(self):
            pass

        def kill(self):
            pass

    class Reader:
        def __init__(self, _proc):
            self.thread = SimpleNamespace(join=lambda **_kw: None)

        def text(self):
            return "BOOT-VERDICT: PASS\n"

    class FakeVnc:
        def __init__(self, port):
            self.port = port

        def capture(self, path):
            Path(path).write_bytes(b"png")

        def close(self):
            pass

    def fake_scenario(_profile, _media, env, **_kw):
        observed_envs.append(list(env))
        return {"key": "scenario"}, binary, "profile=newworld-e2e-v0228\nlabel=newworld-e2e\n"

    monkeypatch.setattr(run_newworld, "prepare_baseline_manifest",
                        lambda *_a, **_kw: (manifest, {"baseline": {"id": "test"}}))
    monkeypatch.setattr(run_newworld, "scenario_and_binary_for", fake_scenario)
    monkeypatch.setattr(run_newworld, "boot_command", lambda *_a, **_kw: ["fake-boot"])
    monkeypatch.setattr(run_newworld.subprocess, "Popen", lambda *_a, **_kw: Proc())
    monkeypatch.setattr(run_newworld, "OutputReader", Reader)
    monkeypatch.setattr(run_newworld, "wait_for_lifecycle_lease", lambda *_a, **_kw: identity)
    monkeypatch.setattr(run_newworld, "revalidate_lifecycle_lease", lambda *_a, **_kw: None)
    monkeypatch.setattr(run_newworld, "wait_for_text",
                        lambda *_a, **_kw: (boot_log_text, 1.0))
    monkeypatch.setattr(run_newworld, "ready_sysv_error", lambda *_a, **_kw: None)
    monkeypatch.setattr(run_newworld, "wait_for_socket", lambda *_a, **_kw: True)
    monkeypatch.setattr(run_newworld, "Vnc", FakeVnc)
    monkeypatch.setattr(run_newworld.time, "sleep", lambda _s: None)
    monkeypatch.setattr(run_newworld.newworld, "assess_frame",
                        lambda _p: SimpleNamespace(ok=True, to_dict=lambda: {"ok": True}))
    monkeypatch.setattr(run_newworld.newworld, "stable_frame_distance", lambda _a, _b: 0)
    monkeypatch.setattr(
        run_newworld, "wait_for_qualified_guest_clock",
        lambda *_a, **_kw: (SimpleNamespace(to_dict=lambda: {"valid": True}), 2.0))
    monkeypatch.setattr(run_newworld.os, "kill", lambda *_a, **_kw: None)
    monkeypatch.setattr(
        run_newworld.shutdown_wait, "wait_for_shutdown",
        lambda **_kw: SimpleNamespace(timed_out=False, unmeasured=False, exit_code=0,
                                      to_dict=lambda: {"outcome": "clean"}))
    monkeypatch.setattr(run_newworld, "missing_lifecycle_markers", lambda *_a, **_kw: [])
    monkeypatch.setattr(run_newworld, "rom_cutover_contract_error", lambda *_a, **_kw: None)
    monkeypatch.setattr(run_newworld, "pointer_motion_error", lambda *_a, **_kw: None)
    monkeypatch.setattr(run_newworld.hle_span, "refusal_error", lambda *_a, **_kw: None)
    monkeypatch.setattr(run_newworld, "validate_launch_provenance", lambda *_a, **_kw: "")
    monkeypatch.setattr(
        run_newworld.guest_clock, "qualify",
        lambda *_a, **_kw: SimpleNamespace(valid=True, reason="", to_dict=lambda: {"valid": True}))
    monkeypatch.setattr(run_newworld.newworld, "append_timing_history", lambda *_a, **_kw: None)

    artifact_dir = tmp_path / "artifacts"
    code = run_newworld.main([
        "--profile", "newworld-e2e-v0228", "--media", str(media), "--binary", str(binary),
        "--runs", "1", "--artifact-dir", str(artifact_dir), "--native-nvram", "off",
        "--console-transport", "vnc", "--skip-mouse-capture-rpc", *extra_argv,
    ])
    result = json.loads((artifact_dir / "timing.json").read_text())
    return code, result, observed_envs[0]


@pytest.mark.parametrize(("failed_write", "status"), [(1, 4), (2, 0)])
def test_single_run_requires_current_timing_but_keeps_pass_if_history_link_fails(
        tmp_path, monkeypatch, capsys, failed_write, status):
    artifact_dir = tmp_path / "artifacts"
    artifact_dir.mkdir()
    timing = artifact_dir / "timing.json"
    timing.write_text('{"verdict":"PASS","prior_invocation":true}\n')
    writes = []
    partial = []
    original_write = Path.write_text

    def write_text(path, data, *args, **kwargs):
        if path.name == "timing.json" and path.parent.parent == artifact_dir:
            writes.append(path)
            if len(writes) == failed_write:
                partial.append(original_write(path, data[:7], *args, **kwargs))
                raise OSError(errno.ENOSPC, "disk full after partial write", str(path))
        return original_write(path, data, *args, **kwargs)

    monkeypatch.setattr(Path, "write_text", write_text)
    code, result, _ = _run_newworld_stubbed(
        tmp_path, monkeypatch, _queue_log(), extra_argv=("--system-alert", "off"))
    assert code == status
    assert partial == [7]
    assert len(writes) == failed_write
    assert "history" not in result
    log = capsys.readouterr()
    assert "disk full after partial write" in log.err
    if status == 4:
        assert result["prior_invocation"]
        assert "INCONCLUSIVE: timing result could not be published" in log.out
        assert "PASS:" not in log.out
    else:
        assert "prior_invocation" not in result
        assert result["verdict"] == "PASS"
        assert "PASS:" in log.out


def test_run_newworld_arms_the_tracer_only_on_functional_runs(tmp_path, monkeypatch):
    import argparse
    import run_newworld

    def ns(**over):
        base = dict(ab_env=None, ab_pref=None, observer_campaign=None, aa_calibration=False,
                    host_exclusive=False, arm_label=None, measurement_kind="functional")
        base.update(over)
        return argparse.Namespace(**base)

    assert run_newworld.measured_run(ns()) is False
    for over in ({"ab_env": "NS_X"}, {"measurement_kind": "timing"}, {"arm_label": "on"},
                 {"host_exclusive": True}):
        assert run_newworld.measured_run(ns(**over)) is True, over
    assert [system_alert.wants_trace(m) for m in system_alert.MODES] == [False, True, True]

    # Exercise production main() CLI parsing and arm_nm_reader() wiring behaviorally.
    _, _, default_env = _run_newworld_stubbed(tmp_path / "default", monkeypatch, _queue_log())
    assert system_alert.NM_QUEUE_ENV in default_env
    assert system_alert.NM_TRACE_ENV not in default_env

    _, _, trace_env = _run_newworld_stubbed(
        tmp_path / "trace", monkeypatch, OFF, extra_argv=("--nm-reader", "trace"))
    assert system_alert.NM_TRACE_ENV in trace_env
    assert system_alert.NM_QUEUE_ENV not in trace_env

    _, _, off_env = _run_newworld_stubbed(
        tmp_path / "off", monkeypatch, _queue_log(), extra_argv=("--system-alert", "off"))
    assert system_alert.NM_QUEUE_ENV not in off_env
    assert system_alert.NM_TRACE_ENV not in off_env


def test_nm_readers_are_timing_observer_gates():
    import run_newworld
    assert {"NS_NM_TRACE", "NS_NM_QUEUE"} <= run_newworld.TIMING_OBSERVER_GATES


# ---- #3175: the queue reader (NS_NM_QUEUE), which leaves the JIT fast path live ----------------

def _queue_log(records=(), *, identity="verified handler=0020be90 routine=0020bd94 hdr=00085700", malformed=None, polls=40):
    lines = ["[NM-QUEUE] armed: Notification Manager queue (header pointer at [0x0b60]) read at "
             "guest idle and at the host shutdown request (read-only; no dispatch observer)",
             f"[NM-QUEUE] identity={identity}",
             "[READY] desktop settled frontApp='Finder' menubar=20 modal=0 ticks=906 (15.1s)"]
    if malformed:
        lines.append(f"[NM-QUEUE] request polls={polls} malformed={malformed}")
    else:
        alerts = 0
        for rec, rest in records:
            alerts += " alert=1" in rest
            lines.append(f"[NM-QUEUE] request-record rec={rec} {rest}")
        lines.append(f"[NM-QUEUE] request polls={polls} records={len(records)} alerts={alerts} seen=5")
    lines.append(system_alert.SHUTDOWN_MARKER + " — ADB Power key down")
    return "\n".join(lines) + "\n"


APPLETALK = ('qtype=8 alert=1 len=120 text="An error occurred while trying to start up your '
             'AppleTalk connection.  The built-in LocalTalk port will be used instead."')


def test_queue_reader_finds_a_queued_alert_and_clears_an_empty_queue():
    hit = system_alert.scan_nm_queue(_queue_log([("00b6c75c", APPLETALK),
                                                 ("0097fe60", "qtype=8 alert=0")]))
    assert hit.status == "alert" and "AppleTalk connection" in hit.reason
    assert [a["rec"] for a in hit.alerts] == ["00b6c75c"]
    assert system_alert.scored(hit, "enforce") == "FAIL"
    clear = system_alert.scan_nm_queue(_queue_log([("0097fe60", "qtype=8 alert=0")]))
    assert clear.status == "clear" and "1 record(s)" in clear.reason


def test_queue_reader_without_identity_snapshot_or_walk_is_unmeasured_not_clear():
    for log in (_queue_log(identity="unverified handler=00000000 reason=no-handler"),
                "\n".join(l for l in _queue_log().splitlines() if "identity=" not in l),
                _queue_log(malformed="tail-not-reached"),
                "\n".join(l for l in _queue_log().splitlines() if "request polls" not in l)):
        report = system_alert.scan_nm_queue(log)
        assert report.status == "unmeasured", log
        assert system_alert.scored(report, "enforce") == "UNMEASURED"
    no_request = _queue_log().replace(system_alert.SHUTDOWN_MARKER, "[BOOT] something else")
    assert system_alert.scan_nm_queue(no_request).status == "unmeasured"


def test_queue_reader_refuses_a_lost_record_line_and_unreadable_text():
    lost = _queue_log([("00b6c75c", APPLETALK)]).replace(
        "[NM-QUEUE] request-record rec=00b6c75c", "[OTHER] rec=00b6c75c")
    assert system_alert.scan_nm_queue(lost).status == "unmeasured"
    unreadable = _queue_log([("00b6c75c", "qtype=8 alert=1 str=00b6c8a7 text=<unreadable>")])
    assert system_alert.scan_nm_queue(unreadable).status == "unmeasured"


def test_queue_reader_ignores_records_after_the_request():
    log = _queue_log() + f"[NM-QUEUE] request-record rec=00b6c75c {APPLETALK}\n"
    assert system_alert.scan_nm_queue(log).status == "clear"


def test_reader_env_and_selection():
    assert system_alert.reader_env("enforce") == [system_alert.NM_QUEUE_ENV]
    assert system_alert.reader_env("report", "trace") == [system_alert.NM_TRACE_ENV]
    assert system_alert.reader_env("off", "trace") == []
    assert system_alert.DEFAULT_NM_READER == "queue"
    assert system_alert.scan_nm_for("trace", ON).status == "alert"
    assert system_alert.scan_nm_for("queue", ON).status == "unmeasured"   # trace lines only


def _run_installed_target_stubbed(tmp_path, monkeypatch, boot_log_text, extra_argv=()):
    """Run production run_installed_target_check.main() with stubbed clone/launch so CLI
    parsing, NM reader arming, and fast_path recording execute behaviorally."""
    from types import SimpleNamespace
    import run_installed_target_check as check

    tmp_path.mkdir(parents=True, exist_ok=True)
    system = tmp_path / "sys.dsk"
    system.write_bytes(b"disk")
    artifacts = tmp_path / "ev"
    boot_log = tmp_path / "boot.log"
    boot_log.write_text(boot_log_text)
    launched: list[list[str]] = []

    class Proc:
        returncode = 0
        stdout = None

        def poll(self):
            return 0

        def wait(self, **_kw):
            return 0

        def terminate(self):
            pass

    class Reader:
        def __init__(self, _proc):
            self.thread = SimpleNamespace(join=lambda **_kw: None)

    monkeypatch.setattr(check, "clone_disk", lambda _src, dst: dst.write_bytes(b"clone"))
    monkeypatch.setattr(check, "selected_profile", lambda _disk: "newworld-native-product-v0228")
    monkeypatch.setattr(check.gsu, "apply_off", lambda _disk, **_kw: {"absent": "stub"})
    monkeypatch.setattr(check.subprocess, "Popen",
                        lambda cmd, **_kw: (launched.append(list(cmd)), Proc())[1])
    monkeypatch.setattr(check.run_newworld, "OutputReader", Reader)
    monkeypatch.setattr(check.run_newworld, "wait_for_launch", lambda *_a, **_kw: boot_log)
    monkeypatch.setattr(check.run_newworld, "wait_for_text", lambda *_a, **_kw: (boot_log_text, None))

    rc = check.main(["--system", str(system), "--artifacts", str(artifacts),
                     "--native-nvram", "off", *extra_argv])
    record = json.loads((artifacts / "installed-target-check.json").read_text())
    return rc, record, launched[0]


def test_installed_target_default_arms_the_queue_reader_not_the_tracer(tmp_path, monkeypatch):
    import run_installed_target_check as check
    queue = check.product_boot_command(tmp_path / "d.dsk", "p", "l", 60, tmp_path, nm_queue=True)
    assert queue[-2:] == ["--env", system_alert.NM_QUEUE_ENV]
    assert system_alert.NM_TRACE_ENV not in queue

    # Exercise production main() CLI parsing and reader_env() wiring behaviorally.
    _, _, default_cmd = _run_installed_target_stubbed(tmp_path / "default", monkeypatch, "")
    assert system_alert.NM_QUEUE_ENV in default_cmd
    assert system_alert.NM_TRACE_ENV not in default_cmd

    _, _, trace_cmd = _run_installed_target_stubbed(
        tmp_path / "trace", monkeypatch, "", extra_argv=("--nm-reader", "trace"))
    assert system_alert.NM_TRACE_ENV in trace_cmd
    assert system_alert.NM_QUEUE_ENV not in trace_cmd

    _, _, off_cmd = _run_installed_target_stubbed(
        tmp_path / "off", monkeypatch, "", extra_argv=("--system-alert", "off"))
    assert system_alert.NM_QUEUE_ENV not in off_cmd
    assert system_alert.NM_TRACE_ENV not in off_cmd


def test_runners_record_the_fast_path_line_through_the_shared_helper(tmp_path, monkeypatch, capsys):
    """Behaviorally verify that the core runners record `[JIT-FASTPATH]` through sse2e/fast_path.py."""
    from types import SimpleNamespace
    import run_native_atapi_install as native

    off_line = ("[JIT-FASTPATH] when=exit state=OFF probe_hits=0 probe_miss_mask=143897365 "
                "mask_miss_pct=100.0 held_now=NM_TRACE held_while_off=NM_TRACE off_checks=6")
    live_line = ("[JIT-FASTPATH] when=exit state=LIVE probe_hits=351526272 probe_miss_mask=9087886 "
                 "mask_miss_pct=2.5 held_now=none held_while_off=none off_checks=0")

    # 1. installed-target runner records OFF line and warns on stderr.
    _, it_record, _ = _run_installed_target_stubbed(
        tmp_path / "it", monkeypatch, off_line + "\n", extra_argv=("--system-alert", "off"))
    assert it_record["bootLogReceipts"] == {
        "jitFastPathLine": off_line, "jitFastPathState": "OFF", "jitFastPathHeld": ["NM_TRACE"]}
    assert "installed-target JIT fast path was OFF" in capsys.readouterr().err

    # 2. installer runner records LIVE line silently.
    rundir = tmp_path / "inst" / "rundir"
    rundir.mkdir(parents=True)
    boot_log = rundir / "boot.log"
    boot_log.write_text(live_line + "\n")
    inst_ev = tmp_path / "inst" / "artifacts"
    inst_ev.mkdir(parents=True)
    proc = SimpleNamespace(poll=lambda: 0)
    inst_record = native.retain_installer_run_evidence(
        inst_ev, boot_log, proc, outcome="passed", stop_emulator=False)
    assert inst_record["bootLogReceipts"]["jitFastPathLine"] == live_line
    assert inst_record["bootLogReceipts"]["jitFastPathState"] == "LIVE"
    assert inst_record["bootLogReceipts"]["jitFastPathHeld"] == []
    assert capsys.readouterr().err == ""

    # 3. make e2e (run_newworld) records OFF line in timing.json and warns on stderr.
    _, nw_record, _ = _run_newworld_stubbed(
        tmp_path / "nw", monkeypatch, _queue_log() + off_line + "\n",
        extra_argv=("--system-alert", "off"))
    assert nw_record["bootLogReceipts"] == {
        "jitFastPathLine": off_line, "jitFastPathState": "OFF", "jitFastPathHeld": ["NM_TRACE"]}
    assert "make e2e (run_newworld) JIT fast path was OFF" in capsys.readouterr().err


# Real receipts: one installed-target boot with BOTH readers armed (2026-11-19, 9.2.2, v02.28,
# Coherent Memory, VM off, macos922-productivity-photoshop701-appleworks62.dsk clone, native NVRAM
# off; /Users/Shared/macemu/dumps/standard-install-baseline-3110/nm-trace-3175-r1/B3-both-readers).
BOTH = (FIX / "boot-922-installed-target-nm-queue-and-trace-excerpt.txt").read_text()


def test_real_boot_both_readers_agree_and_the_queue_identity_is_verified():
    queue, trace = system_alert.scan_nm_queue(BOTH), system_alert.scan_nm(BOTH)
    assert (queue.status, trace.status) == ("clear", "clear")
    assert "header identity verified" in queue.reason and "27 install(s)" in trace.reason
    lines = BOTH.splitlines()
    # Every record the queue saw leave was removed through _NMRemove first, per the trace.
    for i, line in enumerate(lines):
        if line.startswith("[NM-QUEUE] gone rec="):
            rec = line.split("rec=")[1][:8]
            assert any(l.startswith(f"[NM-TRACE] remove rec={rec}") for l in lines[:i]), rec


def test_positive_control_on_real_receipts_an_alert_queued_at_the_request_fails():
    """Unit-level positive control (#3175): the real B3 request block with one AppleTalk alert
    record added (the text the 2026-11-01 native-ON boot really posted) must FAIL under enforce.
    A live alert was not provoked for this change; this is the minimum control, not a live one."""
    request = "[NM-QUEUE] request polls=4325 records=0 alerts=0 seen=7"
    assert BOTH.count(request) == 1
    planted = BOTH.replace(request, f"[NM-QUEUE] request-record rec=00b6c75c {APPLETALK}\n"
                           "[NM-QUEUE] request polls=4325 records=1 alerts=1 seen=7")
    report = system_alert.scan_nm_queue(planted)
    assert report.status == "alert" and "AppleTalk connection" in report.reason
    assert system_alert.scored(report, "enforce") == "FAIL"
    # The record line without the matching count is refused, not silently read.
    miscounted = BOTH.replace(request, f"[NM-QUEUE] request-record rec=00b6c75c {APPLETALK}\n"
                              + request)
    assert system_alert.scan_nm_queue(miscounted).status == "unmeasured"


# ---- #3175 second half: `make e2e` (run_newworld) moves to the queue reader -------------------

def _newworld_args(**over):
    import argparse
    base = dict(ab_env=None, ab_pref=None, observer_campaign=None, aa_calibration=False,
                host_exclusive=False, arm_label=None, measurement_kind="functional",
                profile="newworld-e2e-v0228", nm_reader="auto", system_alert="enforce", env=[])
    base.update(over)
    return argparse.Namespace(**base)


def test_resolve_reader_is_queue_only_on_v0228_profiles():
    assert system_alert.resolve_reader("auto", "newworld-e2e-v0228") == "queue"
    assert system_alert.resolve_reader("auto", "newworld-native-product-v0228") == "queue"
    # The 9.2.1 research scene keeps the trace: the identity check is exact for 9.2.2's code.
    assert system_alert.resolve_reader("auto", "newworld-e2e") == "trace"
    assert system_alert.resolve_reader("trace", "newworld-e2e-v0228") == "trace"
    assert system_alert.resolve_reader("queue", "newworld-e2e") == "queue"
    with pytest.raises(ValueError):
        system_alert.resolve_reader("both", "newworld-e2e-v0228")


def test_make_e2e_default_arms_the_queue_reader_not_the_tracer():
    import run_newworld
    args = _newworld_args()
    run_newworld.arm_nm_reader(args)
    assert args.nm_reader == "queue"
    assert args.env == [system_alert.NM_QUEUE_ENV]


def test_make_e2e_trace_selection_and_other_profiles_keep_the_old_arming():
    import run_newworld
    for over in ({"nm_reader": "trace"}, {"profile": "newworld-e2e"}):
        args = _newworld_args(**over)
        run_newworld.arm_nm_reader(args)
        assert (args.nm_reader, args.env) == ("trace", [system_alert.NM_TRACE_ENV]), over


def test_make_e2e_arms_nothing_on_measured_runs_off_mode_or_over_an_explicit_overlay():
    import run_newworld
    for over in ({"measurement_kind": "timing"}, {"ab_env": "NS_X"}, {"system_alert": "off"}):
        args = _newworld_args(**over)
        run_newworld.arm_nm_reader(args)
        assert args.env == [], over
        assert args.nm_reader == "queue"        # still resolved, so the judge names its reader
    explicit = _newworld_args(env=["NS_NM_QUEUE=0"])
    run_newworld.arm_nm_reader(explicit)
    assert explicit.env == ["NS_NM_QUEUE=0"]     # the judge then scores UNMEASURED, never clear


def test_make_e2e_explicit_trace_overlay_selects_the_trace_judge_under_auto():
    # Review of #3175: `--env NS_NM_TRACE=1` on a 9.2.2 profile used to arm BOTH readers and
    # score from the queue. The explicit overlay now picks the trace, and only the trace.
    import run_newworld
    name = system_alert.NM_TRACE_ENV.partition("=")[0]
    explicit = _newworld_args(env=[name + "=1"])
    run_newworld.arm_nm_reader(explicit)
    assert (explicit.nm_reader, explicit.env) == ("trace", [name + "=1"])
    # A disabled overlay is not a request for the trace: auto still resolves to the queue.
    disabled = _newworld_args(env=[name + "=0"])
    run_newworld.arm_nm_reader(disabled)
    assert disabled.nm_reader == "queue" and system_alert.NM_QUEUE_ENV in disabled.env
    # An explicit --nm-reader always wins over the overlay.
    forced = _newworld_args(nm_reader="queue", env=[name + "=1"])
    run_newworld.arm_nm_reader(forced)
    assert forced.nm_reader == "queue"


def test_make_e2e_repeated_children_keep_an_explicit_reader(tmp_path):
    import run_newworld
    args = _newworld_args(boot_timeout=60, shutdown_timeout=30, pref=[], native_nvram="off")
    assert "--nm-reader" not in run_newworld.child_run_command(args, "m.iso", tmp_path, [])
    args.nm_reader = "trace"
    command = run_newworld.child_run_command(args, "m.iso", tmp_path, [])
    assert command[command.index("--nm-reader") + 1] == "trace"


def test_make_e2e_judge_reads_the_resolved_reader(tmp_path, monkeypatch):
    # Queue-only alert on default v0228 profile must FAIL via the queue reader.
    queue_alert = _queue_log([("00b6c75c", APPLETALK)])
    code, result, _ = _run_newworld_stubbed(tmp_path / "queue-alert", monkeypatch, queue_alert)
    assert code == 3
    assert result["verdict"] == "FAIL"
    assert result["system_alert"]["reader"] == "queue"
    assert result["system_alert"]["status"] == "alert"

    # Trace-only alert on default v0228 profile must be UNMEASURED under queue (never falling back
    # to scan_nm), while --nm-reader trace reads the trace alert and FAILS.
    code_q, res_q, _ = _run_newworld_stubbed(tmp_path / "trace-under-queue", monkeypatch, ON)
    assert code_q == 4
    assert res_q["verdict"] == "INCONCLUSIVE"
    assert res_q["system_alert"]["reader"] == "queue"
    assert res_q["system_alert"]["status"] == "unmeasured"

    code_t, res_t, _ = _run_newworld_stubbed(
        tmp_path / "trace-under-trace", monkeypatch, ON, extra_argv=("--nm-reader", "trace"))
    assert code_t == 3
    assert res_t["verdict"] == "FAIL"
    assert res_t["system_alert"]["reader"] == "trace"
    assert res_t["system_alert"]["status"] == "alert"


# Real receipts, `make e2e` lane, BOTH readers armed, the alert really on screen (2026-11-20,
# universal 9.2.2 ISO x v02.28, Coherent Memory, VM off, native NVRAM on, NS_NW_GMAC=0 so the
# guest posts the AppleTalk fallback alert it posted on 2026-11-01; run_newworld FAILED it):
# /Users/Shared/macemu/dumps/standard-install-baseline-3110/e2e-fastpath-3175-r1/PC-gmac-off-both-readers
APPLETALK_LIVE = (FIX / "boot-922-make-e2e-appletalk-alert-both-readers-excerpt.txt").read_text()


def test_live_positive_control_the_queue_reader_fails_the_real_appletalk_alert():
    """The live control the #3194 unit control could not be: the alert was really posted and
    left up, and the queue reader lists it at the shutdown request exactly as the trace scores
    it outstanding. The Notification Manager did not dequeue it while it was on screen."""
    queue = system_alert.scan_nm_queue(APPLETALK_LIVE)
    trace = system_alert.scan_nm(APPLETALK_LIVE)
    assert (queue.status, trace.status) == ("alert", "alert")
    assert [a["rec"] for a in queue.alerts] == [a["rec"] for a in trace.alerts] == ["00b5f6fc"]
    assert queue.alerts[0]["text"] == trace.alerts[0]["text"]
    assert "AppleTalk connection" in queue.reason
    combined = system_alert.combine(queue, system_alert.scan_log(APPLETALK_LIVE))
    assert system_alert.scored(combined, "enforce") == "FAIL"
    # The trace never saw it removed, and the queue never saw it leave.
    assert "remove rec=00b5f6fc" not in APPLETALK_LIVE
    assert "gone rec=00b5f6fc" not in APPLETALK_LIVE


def test_live_positive_control_refusals_stay_unmeasured():
    lines = APPLETALK_LIVE.splitlines()
    no_identity = "\n".join(l for l in lines if "[NM-QUEUE] identity=" not in l)
    no_request = "\n".join(l for l in lines if "[NM-QUEUE] request" not in l)
    unverified = APPLETALK_LIVE.replace(
        "identity=verified handler=001f9ed0 routine=001f9dd4 hdr=0008dbd0",
        "identity=unverified handler=001f9ed0 hdr=0008dbd0 reason=routine-does-not-load-header")
    for log in (no_identity, no_request, unverified):
        report = system_alert.scan_nm_queue(log)
        assert report.status == "unmeasured"
        assert system_alert.scored(report, "enforce") == "UNMEASURED"
    # Its text unreadable: still not clear.
    unreadable = APPLETALK_LIVE.replace(
        'request-record rec=00b5f6fc qtype=8 alert=1 len=120 text="An error occurred while '
        'trying to start up your AppleTalk connection.  The built-in LocalTalk port will be used '
        'instead."', "request-record rec=00b5f6fc qtype=8 alert=1 str=00b5f7a3 text=<unreadable>")
    assert unreadable != APPLETALK_LIVE
    assert system_alert.scan_nm_queue(unreadable).status == "unmeasured"


def test_nm_scan_through_poweroff_counts_shutdown_alerts_up_to_the_marker():
    poweroff = "[CUDA] authentic guest POWERDOWN acknowledged; Shutdown complete."
    summary = "[NM-TRACE] summary installs=2 alerts=1 removes=1 refused=0"
    alert = '[NM-TRACE] install rec=01020304 qtype=8 alert=1 text="Unexpected shutdown alert"'
    remove = "[NM-TRACE] remove rec=01020304 qtype=8"

    def scan(*lines, marker=poweroff):
        text = "\n".join((system_alert.SHUTDOWN_MARKER, *lines))
        return system_alert.scan_nm(text, through_poweroff=marker).status

    assert scan(poweroff, summary) == "clear"
    # Installed and removed again during shutdown: still an alert, but only in this mode.
    assert scan(alert, remove, poweroff, summary) == "alert"
    assert scan(alert, remove, poweroff, summary, marker=None) == "clear"
    # Anything after power-off is outside the check.
    assert scan(poweroff, alert, summary) == "clear"
    # Without the exit summary nothing proves the tracer was live.
    assert scan(poweroff) == "unmeasured"
