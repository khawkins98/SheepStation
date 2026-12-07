"""Host-only decision-driver falsifiers. No fixture launches a guest."""
import json
from hashlib import md5
from pathlib import Path
from types import SimpleNamespace

import pytest

import run_wp3_stage1 as trial
from sse2e import wp3_phase as phase


PID = 312
PAIR = ("68fff070", "68f70070")
ACTION = {"actionAttempt": 1, "targetWindow": "009e03e0", "targetControl": "009edac0"}
ACTION_LINE = ("[BOOT] WP3 shutdown-action pid=312 actionAttempt=1 targetWindow=009e03e0 "
               "targetControl=009edac0 status=qualified\n")
MODAL_LINE = "[APP] frontApp='Finder' modal=1 win=0x9e03e0 title='' ticks=1088\n"
CHAIN = ("ready", *trial.PHASE_NAMES, "shutdown-request", "shutdown-action", "exit")


def payload(seq, ordinal=0, *, pid=PID):
    def row(equal, differ):
        return dict(hits=equal + differ, equal=equal, differ=differ,
                    live=PAIR[0], forge=PAIR[1], viewChanges=0)
    return dict(version=1, status="captured", pid=pid, seq=seq, shutdownOrdinal=ordinal,
                dec=row(seq, 0), rfi=row(seq, seq), irqArena=seq + 1, irqOther=0)


def encoded(name, raw):
    if name == "shutdown-action":
        raw = ACTION | raw
    return f"{phase.PREFIX}{name} {json.dumps(raw)}\n"


def events_and_app():
    events, app = {}, {}
    for seq, name in enumerate(CHAIN, 1):
        ordinal = phase.EVENTS.get(name, 0)
        raw = payload(seq, ordinal)
        if name == "shutdown-action":
            raw.update(ACTION)
        row = phase.capture(raw, PID, ordinal, name)
        (events if name in phase.EVENTS else app)[name] = row
    return events, app


def test_full_timeline_retains_all_seven_windows():
    events, app = events_and_app()
    result = {}
    trial.score_phases(events, app, result)
    assert len(result["windows"]) == 7
    assert result["windows"]["app-active to app-end"] == {
        "dec": {"hits": 2, "equal": 2, "differ": 0, "view_changes": 0},
        "rfi": {"hits": 4, "equal": 2, "differ": 2, "view_changes": 0},
        "irq_arena": 2, "irq_other": 0, "live": PAIR[0], "forge": PAIR[1],
    }
    assert result["windows"]["app-active to app-saved"]["dec"]["equal"] == 1
    assert result["windows"]["app-active to app-saved"]["rfi"]["differ"] == 1
    assert result["windows"]["shutdown-request to shutdown-action"]["dec"]["equal"] == 1
    assert result["windows"]["shutdown-action to POWERDOWN"]["rfi"]["differ"] == 1


def test_post_save_activity_does_not_certify_active_simpletext():
    events, app = events_and_app()
    same_counts = payload(3)
    same_counts["seq"] = app["app-saved"].seq
    app["app-saved"] = phase.capture(same_counts, PID, 0, "app-saved")
    result = {}
    with pytest.raises(phase.Unmeasured, match="app-active to app-saved"):
        trial.score_phases(events, app, result)
    assert result["windows"]["app-active to app-saved"]["status"] == "UNMEASURED"
    assert result["windows"]["app-active to app-end"]["dec"]["hits"] == 2


@pytest.mark.parametrize("removed", CHAIN)
def test_every_boundary_is_required(removed):
    events, app = events_and_app()
    (events if removed in events else app).pop(removed)
    with pytest.raises(phase.Unmeasured, match=removed):
        trial.score_phases(events, app, {})


@pytest.mark.parametrize("mutant", ("zero-dec", "zero-rfi", "same-view", "different-lanes",
                                   "changed-then-restored", "moved", "unreached"))
def test_witness_mutants_cannot_certify_the_window(mutant):
    first, last = payload(4), payload(5)
    if mutant == "zero-dec":
        last["dec"] = first["dec"]
    if mutant == "zero-rfi":
        last["rfi"].update(hits=9, differ=4)
    if mutant == "same-view":
        for raw in (first, last):
            for lane in ("dec", "rfi"):
                raw[lane]["forge"] = PAIR[0]
    if mutant == "different-lanes":
        for raw in (first, last):
            raw["rfi"]["live"] = "66000070"
    if mutant == "changed-then-restored":
        last["dec"]["viewChanges"] = 2
    if mutant == "moved":
        last["rfi"]["forge"] = "68200070"
    if mutant == "unreached":
        first["rfi"] = dict(hits=0, equal=0, differ=0, live=None, forge=None, viewChanges=0)
    assert first != last
    a, b = (phase.capture(item, PID, 0, "app") for item in (first, last))
    with pytest.raises(phase.Unmeasured):
        phase.window("app", a, b)


@pytest.mark.parametrize("name", ("ready", "shutdown-request", "shutdown-action", "exit"))
def test_dec_difference_falsifies_even_without_other_endpoints(name):
    raw = payload(3, phase.EVENTS[name])
    raw["dec"].update(equal=2, differ=1)
    with pytest.raises(phase.Difference, match=name):
        phase.log_events(encoded(name, raw), PID)


def test_early_live_dec_difference_without_a_phase_endpoint_falsifies():
    sample = ("[CONTRACT-DIFF] #2 name=forge.copy.ipl_dec pc=6806db94 ea=680ff070 "
              "off=070 served=00000003 other=00000004")
    phase.check_live_differences(sample.replace("ipl_dec", "ipl_rfi"))
    phase.check_live_differences(sample.replace("other=00000004", "other=00000003"))
    with pytest.raises(phase.Difference, match="live DEC"):
        phase.check_live_differences(sample)


def test_counter_reset_cannot_authenticate_a_difference():
    first, second = payload(4), payload(5, 1)
    second["dec"].update(hits=2, equal=1, differ=1)
    log = encoded("ready", first) + encoded("shutdown-request", second)
    with pytest.raises(phase.Refused, match="counter moved backwards"):
        phase.log_events(log, PID)


@pytest.mark.parametrize("change", ({"pid": 123}, {"shutdownOrdinal": 0},
                                  {"seq": 0}, {"seq": True}, {"version": True},
                                  {"irqArena": (1 << 64) - 1}))
def test_foreign_or_malformed_shutdown_snapshot_refused(change):
    raw = payload(3, 1)
    raw.update(change)
    with pytest.raises(phase.Refused):
        phase.log_events(encoded("shutdown-action", raw), PID)


@pytest.mark.parametrize("problem", ("duplicate", "reordered", "duplicate-json-key", "stale-sequence",
                                   "counter-reset"))
def test_replayed_or_reordered_evidence_refused(problem):
    ready = encoded("ready", payload(1))
    request = encoded("shutdown-request", payload(6, 1))
    confirm = encoded("shutdown-action", payload(7, 1))
    fixtures = {"duplicate": ready + request * 2, "reordered": ready + confirm + request,
                "duplicate-json-key": ready.replace('"seq": 1', '"seq": 1, "seq": 1'),
                "stale-sequence": ready + encoded("shutdown-request", payload(4, 1)),
                "counter-reset": ready + request + confirm + encoded(
                    "exit", dict(payload(8, 1), irqArena=0))}
    with pytest.raises(phase.Refused):
        events = phase.log_events(fixtures[problem], PID)
        _, app = events_and_app()
        # Complete the chain for mutations that preserve the log event order.
        valid, _ = events_and_app()
        trial.score_phases(valid | events, app, {})


def test_unavailable_does_not_supply_zero_counts():
    with pytest.raises(phase.Unmeasured, match="disabled"):
        phase.log_events(encoded("ready", dict(version=1, status="unavailable", reason="disabled")), PID)


def test_owned_request_will_not_replace_foreign_inflight_file(tmp_path):
    other = trial.PhaseRequest(tmp_path, True)
    other.submit()
    request = trial.PhaseRequest(tmp_path, True)
    with pytest.raises(FileExistsError):
        request.submit()
    request.cancel_unconsumed()
    original = json.loads((tmp_path / "ns_ui.req").read_text())
    assert original["nonce"] == other.nonce
    assert original["ownership"] == "foreground-v1"
    assert original["contractPhase"] == "wp3-stage1-v1"


@pytest.mark.parametrize("stale", ("done", "payload"))
def test_each_nonce_must_match_before_consuming(stale, tmp_path):
    request = trial.PhaseRequest(tmp_path, True)
    done, data = {"nonce": request.nonce}, {"nonce": request.nonce, "backend": "A"}
    (done if stale == "done" else data)["nonce"] = "previous"
    (tmp_path / "ns_ui.done").write_text(json.dumps(done))
    (tmp_path / "ns_ui.A.json").write_text(json.dumps(data))
    assert request.poll() is None


def test_snapshot_refuses_lease_rollover_before_reply_can_be_consumed(tmp_path):
    class Relay:
        dump_dir = tmp_path
        phase = 0

        def action(self, fn):
            self.phase += 1
            if self.phase == 2:
                raise trial.LifecycleLeaseError("rollover")
            return fn()

    with pytest.raises(trial.LifecycleLeaseError, match="rollover"):
        trial.owned_snapshot(Relay(), instrumented=True)


def launch(attempt=1, arm="A"):
    rundir = f"/tmp/ss-slots/slot3/runs/20261118-22000{attempt}.31{attempt}"
    media = Path(f"/private/tmp/ns-simpletext-clone{attempt}/system.dsk")
    ui = Path(f"/evidence/{attempt:02d}-decision-{arm}/ui")
    launch = {"profile": trial.PROFILE, "label": f"workload-{attempt:032x}", "rom_md5": trial.ROM_MD5,
              "binary_md5": "abc", "binary_build_id": "macho-loaded-v1:" + 64 * "1",
              "dry_run": "0", "host_exclusive": "acquired", "git_dirty": "no"}
    overlays = ({"HOME": rundir, "NS_M18_DISK_SERVE": "1", "NS_NVRAM_NATIVE_WIRE": "1",
                 "NS_NEWWORLD_RESTART": "0", "NS_TIME_SCALE": "1", "NS_GUEST_CLOCK_TRACE": "1",
                 "NS_M18_DISK_ISO": str(media.resolve()), "NS_M18_ATA_IMAGE": str(media),
                 "NS_UI_DUMP_DIR": str(ui)}
                | trial.COMMON | trial.INSTRUMENTED)
    overlays["NS_WP3"] = trial.TREATMENTS[arm]
    launch["env"] = " ".join(f"{key}={value}" for key, value in overlays.items())
    return launch, dict(label=launch["label"], rundir=rundir, media=media, ui=ui,
                        binary_md5="abc", instrumented=True, arm=arm)


def test_distinct_owned_launch_paths_match_after_validation():
    control, first = launch()
    treatment, second = launch(2, "B")
    assert first["rundir"] != second["rundir"]
    assert first["media"] != second["media"]
    assert first["ui"] != second["ui"]
    normalized = trial.launch_arm(control, **first)
    assert trial.launch_arm(treatment, **second) == normalized
    assert "NS_WINDOW_TITLE=WP3-stage1" in normalized
    assert "NS_M18_DISK_SERVE=1" in normalized


@pytest.mark.parametrize("value", ("wrong", "stale", "duplicate", "missing"))
def test_home_must_exactly_match_this_lease(value):
    _, previous = launch()
    receipt, expected = launch(2, "B")
    correct = f"HOME={expected['rundir']}"
    replacement = {"wrong": "HOME=/shared/home", "stale": f"HOME={previous['rundir']}",
                   "duplicate": f"{correct} {correct}", "missing": ""}[value]
    receipt["env"] = receipt["env"].replace(correct, replacement)
    with pytest.raises(phase.Refused, match="overlay for HOME"):
        trial.launch_arm(receipt, **expected)


def test_stale_disk_serve_path_and_dynamic_window_title_are_refused():
    receipt, expected = launch(2, "B")
    for field, good, bad in [
        ("NS_M18_DISK_ISO", expected["media"].resolve(), "/shared/master.dsk"),
        ("NS_WINDOW_TITLE", "WP3-stage1", f"slot 3 · #? · {expected['label']}"),
    ]:
        edited = receipt | {"env": receipt["env"].replace(f"{field}={good}", f"{field}={bad}")}
        with pytest.raises(phase.Refused, match=f"overlay for {field}"):
            trial.launch_arm(edited, **expected)


@pytest.mark.parametrize("change", [
    {"dry_run": "1"}, {"profile": "newworld-e2e-v0228"}, {"label": "previous"},
    {"rom_md5": "other"}, {"binary_md5": "other"}, {"binary_build_id": ""},
    {"host_exclusive": "off"}, {"git_dirty": "yes"},
])
def test_launch_provenance_refuses_nonmatching_arm(change):
    receipt, expected = launch()
    with pytest.raises(phase.Refused):
        trial.launch_arm(receipt | change, **expected)


@pytest.mark.parametrize("overlay", ("NS_WP3=", "NS_M18_ATA_IMAGE=/master", "NS_CONTRACT_TRIPWIRE=0"))
def test_duplicate_or_forged_launch_overlay_is_refused(overlay):
    receipt, expected = launch()
    receipt["env"] += " " + overlay
    with pytest.raises(phase.Refused):
        trial.launch_arm(receipt, **expected)


def test_same_binary_and_planned_treatment_env(monkeypatch):
    monkeypatch.setenv("NS_SLOT_BINARY", "/wrong")
    monkeypatch.setenv("NS_VIRT_CLOCK", "armed")
    monkeypatch.setenv("NS_BOOT_LOCK_ROOT", "/bypassed")
    env = trial.child_env(dict(revision="head", binary_sha256="sha", experiment="exp"), "B")
    assert env["NS_E2E_TREATMENT_VALUE"] == trial.TREATMENT
    assert env["NS_E2E_EXPECTED_BINARY_SHA256"] == "sha"
    assert env["NS_E2E_EXPECTED_GIT_REVISION"] == "head"
    assert not {"NS_SLOT_BINARY", "NS_VIRT_CLOCK", "NS_BOOT_LOCK_ROOT"} & env.keys()


@pytest.mark.parametrize("log_end", ("", "Shutdown complete.", "[BOOT] dialog cleared"))
def test_fake_exit_does_not_substitute_for_powerdown(log_end):
    with pytest.raises(RuntimeError, match="POWERDOWN"):
        trial.check_shutdown("[BOOT] host shutdown requested\n" + log_end,
                             {"shutdown_exit_code": 0}, {"exit": 0, "timed_out": False},
                             pid=PID, instrumented=True)


def test_authentic_exit_with_action_outside_window_is_refused():
    log = ("[BOOT] host shutdown requested\n" + encoded("shutdown-request", payload(6, 1))
           + ACTION_LINE + trial.POWERDOWN + "\n"
           + encoded("shutdown-action", payload(7, 1)) + encoded("exit", payload(8, 1))
           + "PPC-JIT-A64: session end\n")
    with pytest.raises(phase.Refused, match="outside the registered log boundaries"):
        trial.check_shutdown(log, {"shutdown_exit_code": 0}, {"exit": 0, "timed_out": False},
                             pid=PID, instrumented=True)


@pytest.mark.parametrize(("answers", "expected", "verdict"), [
    (["PASS"] * 6, "A+B+A+B+A-B-", "PASS"),
    (["UNMEASURED", "PASS", "UNMEASURED", "PASS", "PASS", "PASS", "PASS", "PASS"],
     "A+A+B+B+A+B+A-B-", "PASS"),
    (["UNMEASURED"] * 3, "A+A+A+", "UNMEASURED"),
    (["PASS", "FALSIFIED"], "A+B+", "FALSIFIED"),
    (["FAIL"], "A+", "FAIL"),
    (["FATAL-HARNESS"], "A+", "FATAL-HARNESS"),
    (["PASS"] * 4 + ["UNMEASURED"], "A+B+A+B+A-", "UNMEASURED"),
])
def test_schedule_fixed_order_and_stop_conditions(answers, expected, verdict):
    summary = {"attempts": []}
    seen = []

    def record(index, arm, instrumented):
        seen.append(arm + ("+" if instrumented else "-"))
        return {"verdict": answers[index - 1], "matched_overlays": []}

    assert trial.schedule(record, summary, lambda: None) == verdict
    assert "".join(seen) == expected


def test_schedule_rejects_hidden_treatment_change():
    summary = {"attempts": []}

    def drift(index, arm, instrumented):
        return {"verdict": "PASS", "matched_overlays": [str(index)]}

    assert trial.schedule(drift, summary, lambda: None) == "FATAL-HARNESS"
    assert len(summary["attempts"]) == 2


def test_mismatched_campaign_retains_dec_difference_without_scoring_it():
    summary = {"attempts": []}
    readings = iter([
        {"verdict": "PASS", "matched_overlays": ["NS_TIME_SCALE=1"]},
        {"verdict": "FALSIFIED", "matched_overlays": ["NS_TIME_SCALE=2"],
         "error": "authenticated DEC difference"},
    ])
    assert trial.schedule(lambda *_: next(readings), summary, lambda: None) == "FATAL-HARNESS"
    attempt = summary["attempts"][-1]
    assert attempt["error"] == "authenticated DEC difference"
    assert attempt["campaign_refusal"] == summary["error"]


def stub_owned_attempt(tmp_path, monkeypatch, log, arm):
    binary = tmp_path / "SheepShaver"
    binary.write_bytes(b"fixture for file identity")
    registration = {"binary_sha256": trial.file_sha256(binary), "revision": "head",
                    "source": "/source/fixture", "source_sha256": "source-sha"}
    receipt, expected = launch(2, arm)
    receipt["binary_md5"] = md5(binary.read_bytes()).hexdigest()
    identity = SimpleNamespace(label=expected["label"], rundir_text=expected["rundir"],
                               start=2, emulator_pid=PID, to_dict=lambda: {})
    guard = SimpleNamespace(identity=identity, invocation_start=1, invocation_pid=4)
    runner = SimpleNamespace(
        guard=guard, run_dir=Path(expected["rundir"]), dump_dir=expected["ui"],
        verify=lambda: None, launch_metadata=lambda: receipt, report_log=lambda _: log,
        log_text=lambda: log, slot_outcome=lambda: {"exit": 0, "timed_out": False},
        guarded_client=lambda client: client,
        terminate=lambda: None, is_running=lambda: False)

    def boot(*args, owner, **kwargs):
        owner["runner"] = runner
        return runner, expected["media"], None

    native = SimpleNamespace(bundle=tmp_path / "native-nvram/vm.sheepvm", record=lambda: {})
    monkeypatch.setattr(trial, "EMULATOR", binary)
    monkeypatch.setattr(trial, "git_revision", lambda: "head")
    monkeypatch.setattr(trial.native_nvram, "launch_inputs", lambda _: native)
    monkeypatch.setattr(trial, "_validate_provenance", lambda _: (binary, {}, {}))
    monkeypatch.setattr(trial.apps, "_boot", boot)
    return registration


@pytest.mark.parametrize("runtime_state", ["admitted", "wrong-stage", "pre-SYSV"])
def test_pre_ready_difference_requires_an_admitted_arm(tmp_path, monkeypatch, runtime_state):
    log = "\n".join([
        "[ARCHITECTURE] architecture=coherent source=prefs rom=v02.28 vm=off xlate=requested ok",
        f"[WP3] stages={'none' if runtime_state == 'wrong-stage' else trial.TREATMENT} default_on=1",
        f"[ROMPATCH] NewWorld ROM identity container-md5={trial.ROM_MD5} (v02.28)",
        "[ROM-COMPAT-CUTOVER] COMMITTED: sealed plan 87/87, legacy-mutators=skipped, identity=ecc6f29a,",
        "[SYSV] osVersion=0x0922 (9.2.2)",
        "[VM-STATE] policy=hybrid source=NS_M18_GUEST_VM_OFF=1 default_here=guest-controlled (#1897, #3451)",
        "[VM-STATE] state=hybrid",
        "[VM-STATE] decision=declined",
        "[NVRAM-NATIVE-WIRE] OWNER admitted generation=1",
        "[CONTRACT-DIFF] #1 name=forge.copy.ipl_dec pc=6806db94 ea=680ff070 "
        "off=070 served=00000003 other=00000004",
    ])
    if runtime_state == "pre-SYSV":
        log = log.replace("[SYSV] osVersion=0x0922 (9.2.2)\n", "")
    registration = stub_owned_attempt(tmp_path, monkeypatch, log, "B")

    def ready(*args, **kwargs):
        raise RuntimeError("Finder did not settle")

    monkeypatch.setattr(trial.apps, "_ready", ready)
    result = trial.run_attempt(tmp_path, registration, "B", True)
    assert "forge.copy.ipl_dec" in (tmp_path / "emulator.log").read_text()
    if runtime_state == "admitted":
        assert result["verdict"] == "FALSIFIED"
        assert result["other_failure"] == {"verdict": "FAIL", "error": "Finder did not settle"}
    else:
        assert result["verdict"] == "FAIL"
        assert result["error"] == "Finder did not settle"
        assert "live DEC difference:" in result["unscored_difference"]["observation"]
        assert "WP3 treatment unproven" in result["unscored_difference"]["reason"]


@pytest.mark.parametrize(("case", "reason"), [
    ("clear", None),
    ("missing-summary", "no .* summary"),
    ("outstanding-unreadable", "whose text could not be read"),
    ("blind", "saw no _NMInstall"),
    ("refused-unreadable", "incomplete or refused"),
    ("late-alert", "Unexpected shutdown alert"),
    ("post-poweroff", None),
])
def test_final_health_requires_clear_notification_coverage(case, reason):
    fixture = Path(__file__).parent / "fixtures/boot-922-native-off-nm-trace-excerpt.txt"
    archived = fixture.read_text()
    summary = "[NM-TRACE] summary installs=22 alerts=0 removes=27 refused=0"
    assert summary in archived
    archived = archived.replace(summary, trial.POWERDOWN + "\n" + summary)
    if case == "missing-summary":
        archived = archived.replace(summary, "")
    elif case == "outstanding-unreadable":
        archived = archived.replace("[BOOT] host shutdown requested",
            "[NM-TRACE] install rec=01020304 qtype=8 alert=1 str=01020506 text=<unreadable>\n"
            "[BOOT] host shutdown requested").replace("alerts=0", "alerts=1")
    elif case == "blind":
        archived = archived.replace("installs=22", "installs=0")
    elif case == "refused-unreadable":
        archived = archived.replace("[BOOT] host shutdown requested",
            "[NM-TRACE] install rec=01020304 refused=unreadable\n"
            "[BOOT] host shutdown requested").replace("refused=0", "refused=1")
    elif case == "late-alert":
        archived = archived.replace(trial.POWERDOWN,
            '[NM-TRACE] install rec=01020304 qtype=8 alert=1 text="Unexpected shutdown alert"\n'
            "[NM-TRACE] remove rec=01020304 qtype=8\n" + trial.POWERDOWN).replace("alerts=0", "alerts=1")
    elif case == "post-poweroff":
        archived = archived.replace(trial.POWERDOWN, trial.POWERDOWN +
            '\n[NM-TRACE] install rec=01020304 qtype=8 alert=1 text="After POWERDOWN"')
    log = archived + "\n[UI-AUTH] BEGIN fixture\n[UI-AUTH] END fixture\n[GUEST-CLOCK] OWNER=guest\n"
    dserr = lambda _: {"status": "clean"}
    if case != "late-alert":
        assert trial.health(log, instrumented=False, dserr=dserr)
    if reason is None:
        assert trial.health(log, final=True, instrumented=False, dserr=dserr)[
            "notification_manager"]["status"] == "clear"
    else:
        error_type = RuntimeError if case == "late-alert" else phase.Unmeasured
        with pytest.raises(error_type, match=reason) as caught:
            trial.health(log, final=True, instrumented=False, dserr=dserr)
        if case == "late-alert":
            assert not isinstance(caught.value, phase.Unmeasured)


def shutdown_log(*, instrumented=True, passive=ACTION_LINE, unexpected=""):
    req = encoded("shutdown-request", payload(6, 1)) if instrumented else ""
    action = encoded("shutdown-action", payload(7, 1)) if instrumented else ""
    stop = encoded("exit", payload(8, 1)) if instrumented else ""
    return ("[BOOT] host shutdown requested\n" + req + MODAL_LINE + action + passive
            + unexpected + trial.POWERDOWN + "\n" + stop + "PPC-JIT-A64: session end\n")


@pytest.mark.parametrize("instrumented", [True, False])
def test_shutdown_clean_needs_same_owned_success(instrumented):
    fixture = Path(__file__).parent / "fixtures/uidump-922-shutdown-dialog-native.json"
    snapshot = json.loads(fixture.read_text())
    window = snapshot["windows"][snapshot["frontWindowIndex"]]
    default = next(item for item in window["items"] if item.get("default"))
    assert window["title"] == "" and window["visible"] and window["isDialog"]
    assert int(window["ptr"], 16) == int(ACTION["targetWindow"], 16)
    assert default["textSource"] == "ControlRecord" and default["live"]["title"] == "Shut Down"
    log = shutdown_log(instrumented=instrumented)
    result = {"shutdown_exit_code": 0}
    slot = {"exit": 0, "timed_out": False}
    trial.check_shutdown(log, result, slot, pid=PID, instrumented=instrumented)
    assert result["shutdown"]["powerdown_count"] == 1
    assert result["shutdown"]["action"]["window"] == ACTION["targetWindow"]
    assert result["shutdown"]["dialog_dismissal"] == "UNMEASURED"
    with pytest.raises(RuntimeError, match="owned clean exit"):
        trial.check_shutdown(log, result, slot | {"timed_out": True}, pid=PID, instrumented=instrumented)


@pytest.mark.parametrize(("passive", "error"), [
    ("", phase.Unmeasured),
    (ACTION_LINE.replace("status=qualified", "status=unexpected-action-title"), phase.Unmeasured),
    (ACTION_LINE.replace("pid=312", "pid=912"), phase.Refused),
    (ACTION_LINE.replace("actionAttempt=1", "actionAttempt=2"), phase.Refused),
    (ACTION_LINE.replace("targetControl=009edac0", "targetControl=019edac0"), phase.Refused),
    (ACTION_LINE + ACTION_LINE, phase.Refused),
])
def test_shutdown_action_target_is_bound_to_exactly_one_qualified_return(passive, error):
    log = shutdown_log(passive=passive)
    with pytest.raises(error):
        trial.check_shutdown(log, {"shutdown_exit_code": 0}, {"exit": 0, "timed_out": False},
                             pid=PID, instrumented=True)


@pytest.mark.parametrize("unexpected", [
    MODAL_LINE.replace("0x9e03e0", "0x9df000"),
    MODAL_LINE.replace("title=''", "title='A shutdown error'"),
    "[BOOT] modal candidate fw=009df000 visible=1 items=00a02000 default=1\n",
])
def test_other_shutdown_modal_after_return_is_a_failure(unexpected):
    log = shutdown_log(unexpected=unexpected)
    with pytest.raises(RuntimeError, match="unexpected shutdown modal"):
        trial.check_shutdown(log, {"shutdown_exit_code": 0}, {"exit": 0, "timed_out": False},
                             pid=PID, instrumented=True)


def test_action_markers_must_follow_production_order():
    log = shutdown_log()
    encoded_action = encoded("shutdown-action", payload(7, 1))
    log = log.replace(encoded_action + ACTION_LINE, ACTION_LINE + encoded_action)
    with pytest.raises(phase.Refused, match="outside the registered log boundaries"):
        trial.check_shutdown(log, {"shutdown_exit_code": 0}, {"exit": 0, "timed_out": False},
                             pid=PID, instrumented=True)


CONTROL_RUNTIME_LOG = ("[ARCHITECTURE] architecture=coherent source=prefs rom=v02.28 vm=off xlate=requested ok\n"
           "[WP3] stages=none default_on=1\n"
           f"[ROMPATCH] NewWorld ROM identity container-md5={trial.ROM_MD5} (v02.28)\n"
           "[ROM-COMPAT-CUTOVER] COMMITTED: sealed plan 87/87, legacy-mutators=skipped, identity=ecc6f29a,\n"
           "[SYSV] osVersion=0x0922 (9.2.2)\n[VM-STATE] policy=hybrid source=NS_M18_GUEST_VM_OFF=1 (#1897, #3451)\n"
           "[VM-STATE] state=hybrid\n[VM-STATE] decision=declined\n"
           "[NVRAM-NATIVE-WIRE] OWNER admitted generation=1\n"
           "[GUEST-CLOCK] OWNER=guest evidence=fixture\n[READY] desktop settled\n"
           "[APP] frontApp='Finder' modal=0 win=0x1000 title='Desktop' ticks=1\n")


@pytest.mark.parametrize(("failure", "expected"), [
    ("titled", "A shutdown error"),
    ("foreign", "Other Application"),
    ("crash", "guest crash or fatal"),
    ("dserr", "DSErr 0001"),
    ("preclassifier-dserr", "DSErr 0001"),
    ("nm-without-summary", "Unexpected shutdown alert"),
    ("dec-difference", "live DEC difference"),
])
@pytest.mark.parametrize("target", ["missing", "unqualified"])
def test_shutdown_gap_never_retries_observed_guest_failure(tmp_path, monkeypatch, failure, expected, target):
    error_lines = {
        "titled": "[APP] frontApp='Finder' modal=1 win=0x9df000 title='A shutdown error' ticks=999\n",
        "foreign": "[APP] frontApp='Other Application' modal=1 win=0x9df000 title='' ticks=999\n",
        "crash": "FATAL: guest raised an exception\n",
        "dserr": "",
        "preclassifier-dserr": "",
        "nm-without-summary": ('[NM-TRACE] install rec=01020304 qtype=8 alert=1 '
                               'text="Unexpected shutdown alert"\n'),
        "dec-difference": ("[CONTRACT-DIFF] #1 name=forge.copy.ipl_dec pc=6806db94 ea=680ff070 "
                           "off=070 served=00000003 other=00000004\n"
                           "[APP] frontApp='Finder' modal=1 win=0x9df000 title='A shutdown error' ticks=999\n"),
    }
    passive = "" if target == "missing" else ACTION_LINE.replace("status=qualified",
                                                                 "status=unexpected-action-title")
    dserr = "0001" if failure.endswith("dserr") else "0000"
    log = (CONTROL_RUNTIME_LOG + shutdown_log(passive=passive, unexpected=error_lines[failure]) +
           "[UI-AUTH] BEGIN reason=fixture\n[UI-AUTH] RECORD ns=10\n"
           f"[UI-AUTH] BYTES field=candidate_AF0 address=00000af0 length=2 status=1 domain=1 hex={dserr}\n"
           "[UI-AUTH] END reason=fixture\n")
    if failure != "nm-without-summary":
        log += "[NM-TRACE] summary installs=1 alerts=0 removes=0 refused=0\n"
    if failure == "preclassifier-dserr":
        log = encoded("ready", {"version": 1, "status": "unavailable", "reason": "test gap"}) + log
    registration = stub_owned_attempt(tmp_path, monkeypatch, log, "A")
    monkeypatch.setattr(trial.apps, "_ready", lambda *_args, **_kwargs: SimpleNamespace(close=lambda: None))

    def activity(*_args, phase):
        if failure == "preclassifier-dserr":
            phase("app-begin")

    monkeypatch.setattr(trial.apps, "_simpletext_activity", activity)

    def shutdown(_runner, _client, _artifacts, result, *, before_request):
        result["shutdown_exit_code"] = 0
        return log

    monkeypatch.setattr(trial.apps, "_shutdown", shutdown)
    campaign = {"attempts": []}

    def run(number, arm, instrumented):
        if number == 1:
            return trial.run_attempt(tmp_path, registration, arm, instrumented)
        return {"verdict": "PASS"}  # The retained reproduction passed after replacing the error.

    verdict = "FALSIFIED" if failure == "dec-difference" else "FAIL"
    assert trial.schedule(run, campaign, lambda: None) == verdict
    assert len(campaign["attempts"]) == 1
    assert expected in campaign["attempts"][0]["error"]


def test_missing_target_does_not_identify_an_untitled_finder_modal():
    log = shutdown_log(passive="", unexpected=MODAL_LINE.replace("0x9e03e0", "0x9df000"))
    with pytest.raises(phase.Unmeasured, match="target witness missing"):
        trial.check_shutdown(log, {"shutdown_exit_code": 0}, {"exit": 0, "timed_out": False},
                             pid=PID, instrumented=True)


LIVE_NM_ALERT = ('[NM-TRACE] install rec=01020304 qtype=8 alert=1 len=25 '
                 'text="Observed live guest alert"\n')


def test_live_nm_install_forbids_replacing_ready_gap(tmp_path, monkeypatch):
    log = CONTROL_RUNTIME_LOG + LIVE_NM_ALERT + encoded(
        "ready", {"version": 1, "status": "unavailable", "reason": "unpaired-comparison"})
    registration = stub_owned_attempt(tmp_path, monkeypatch, log, "A")
    monkeypatch.setattr(trial.apps, "_ready", lambda *_a, **_k: SimpleNamespace(close=lambda: None))
    monkeypatch.setattr(trial.apps, "_simpletext_activity", lambda *_a, phase: phase("app-begin"))
    campaign = {"attempts": []}

    def run(number, arm, instrumented):
        if number == 1:
            return trial.run_attempt(tmp_path, registration, arm, instrumented)
        return {"verdict": "PASS"}

    assert trial.schedule(run, campaign, lambda: None) == "FAIL"
    assert len(campaign["attempts"]) == 1
    assert "Observed live guest alert" in campaign["attempts"][0]["error"]


@pytest.mark.parametrize(("stage", "boundary"), [
    ("READY", ""),
    ("app", "[APP] frontApp='SimpleText' modal=0 win=0x1200 title='Untitled' ticks=2\n"),
    ("shutdown", "[BOOT] host shutdown requested\n"),
    ("final", "[BOOT] host shutdown requested\n"),
])
@pytest.mark.parametrize("witness", ["readable", "unreadable", "absent"])
def test_wp3_nm_positive_evidence_and_missing_summary(stage, boundary, witness):
    observed = {"readable": LIVE_NM_ALERT, "unreadable": LIVE_NM_ALERT.replace(
        'text="Observed live guest alert"', "text=<unreadable>"), "absent": ""}[witness]
    log = CONTROL_RUNTIME_LOG + boundary + observed
    final = stage == "final"
    if final:
        log += trial.POWERDOWN + "\n[UI-AUTH] BEGIN fixture\n[UI-AUTH] END fixture\n"
    if witness == "readable":
        with pytest.raises(RuntimeError, match="Observed live guest alert") as caught:
            trial.health(log, final=final, instrumented=False, dserr=lambda _: {"status": "clean"})
        assert not isinstance(caught.value, phase.Unmeasured)
    elif final:
        with pytest.raises(phase.Unmeasured, match="no .* summary"):
            trial.health(log, final=True, instrumented=False, dserr=lambda _: {"status": "clean"})
    else:
        health = trial.health(log, instrumented=False, dserr=lambda _: {"status": "clean"})
        assert health["notification_manager"]["status"] == "unmeasured"


def test_wp3_keeps_the_nm_trace_and_records_its_fast_path_cost_by_design(
        tmp_path, monkeypatch, capsys):
    """#3175: WP3 counts notifications installed and removed between guest idles (through
    POWERDOWN), which the NS_NM_QUEUE reader cannot see, so it keeps NS_NM_TRACE and runs with
    the JIT fast path OFF on purpose. Its evidence must say so rather than look like a baseline."""
    assert trial.COMMON["NS_NM_TRACE"] == "1" and "NS_NM_QUEUE" not in trial.COMMON
    assert "between guest idles" in trial.NM_TRACE_BY_DESIGN
    off = ("[JIT-FASTPATH] when=exit state=OFF probe_hits=0 probe_miss_mask=143897365 "
           "mask_miss_pct=100.0 held_now=NM_TRACE held_while_off=NM_TRACE off_checks=6")
    log = (CONTROL_RUNTIME_LOG + shutdown_log()
           + "[UI-AUTH] BEGIN reason=fixture\n[UI-AUTH] RECORD ns=10\n"
           + "[UI-AUTH] BYTES field=candidate_AF0 address=00000af0 length=2 status=1 domain=1 hex=0000\n"
           + "[UI-AUTH] END reason=fixture\n"
           + "[NM-TRACE] summary installs=1 alerts=0 removes=0 refused=0\n"
           + off + "\n")
    registration = stub_owned_attempt(tmp_path, monkeypatch, log, "A")
    monkeypatch.setattr(trial.apps, "_ready", lambda *_a, **_k: SimpleNamespace(close=lambda: None))
    monkeypatch.setattr(trial.apps, "_simpletext_activity", lambda *_a, **_k: None)

    def shutdown(_runner, _client, _artifacts, result, *, before_request):
        result["shutdown_exit_code"] = 0
        return log

    monkeypatch.setattr(trial.apps, "_shutdown", shutdown)
    result = trial.run_attempt(tmp_path, registration, "A", instrumented=True)
    assert result["bootLogReceipts"] == {
        "jitFastPathLine": off,
        "jitFastPathState": "OFF",
        "jitFastPathHeld": ["NM_TRACE"],
        "jitFastPathOffByDesign": trial.NM_TRACE_BY_DESIGN,
    }
    err = capsys.readouterr().err
    assert "WP3 stage 1 JIT fast path was OFF for this run by design" in err
    assert trial.NM_TRACE_BY_DESIGN in err
