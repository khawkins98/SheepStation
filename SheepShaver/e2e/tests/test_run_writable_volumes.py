"""Offline adversarial tests for P9 evidence and cleanup orchestration."""

import argparse
import json
import signal
import subprocess

import pytest

from sse2e.volumes import VolumeEntry, VolumeList, VolumeStatus
import run_writable_volumes
from run_writable_volumes import (
    GateFailure,
    Inconclusive,
    classify_p9_cycles,
    finalize_p9_detach,
    finish_p9_phase,
    p8_result_record,
    stop_unit62_run,
    unit62_data_aperture_receipt,
    unit62_terminal_verdict,
    unit62_census_receipt,
    unit62_runtime_boot_config,
    unit62_runtime_arm_env,
    unit62_runtime_prefs_text,
    unit62_marker_after,
    wait_for_unit62_lease,
    unit62_runtime_receipt,
)


def unit62_listing(*entries: VolumeEntry) -> VolumeList:
    return VolumeList(driver_open=True, refnum=-63, window_refusals=0,
                      volumes=tuple(entries))


def unit62_entry(path: str = "/runtime.img", drive: int = 5) -> VolumeEntry:
    return VolumeEntry(path=path, drive=drive, read_only=False, installed=True,
                       host_window=False, blocks=32768, mount_state="mounted",
                       volume_name="NS1650RT")


def test_unit62_runtime_receipt_requires_one_installed_mounted_entry():
    receipt = unit62_runtime_receipt(unit62_listing(unit62_entry()), "/runtime.img", 5,
                                     mounted=True)
    assert receipt["entries"] == 1
    assert receipt["drive"] == 5


def test_unit62_runtime_receipt_rejects_duplicate_or_stale_entries():
    with pytest.raises(GateFailure, match="duplicate/stale"):
        unit62_runtime_receipt(unit62_listing(unit62_entry(), unit62_entry()),
                               "/runtime.img", 5, mounted=True)
    with pytest.raises(GateFailure, match="duplicate/stale"):
        unit62_runtime_receipt(unit62_listing(unit62_entry()), "/runtime.img", 5,
                               mounted=False)


def test_unit62_census_requires_empty_watch_drive_and_complete_rows():
    log = (
        "[EXTFS-UNIT62] census: total=1 rows=1 overflow=0 watch_drive=1 "
        "prime_to_watch_drive=0 control_to_watch_drive=0 status_to_watch_drive=0\n"
        "[EXTFS-UNIT62] census row kind=S vrefnum=2 cscode=1 result=0 count=1\n")
    assert unit62_census_receipt(log)["overflow"] == 0
    with pytest.raises(Inconclusive, match="Prime/Control/Status"):
        unit62_census_receipt(log.replace("control_to_watch_drive=0",
                                          "control_to_watch_drive=1"))


def test_unit62_runtime_lane_zero_is_explicit_and_scoped():
    default = argparse.Namespace(unit62_vmon_lane_zero=False, unit62_runtime_control=False,
                                 unit62_data_aperture=False)
    lane_zero = argparse.Namespace(unit62_vmon_lane_zero=True, unit62_runtime_control=False,
                                  unit62_data_aperture=False)
    control = argparse.Namespace(unit62_vmon_lane_zero=True, unit62_runtime_control=True,
                                 unit62_data_aperture=False)
    aperture = argparse.Namespace(unit62_vmon_lane_zero=True, unit62_runtime_control=True,
                                  unit62_data_aperture=True)
    assert unit62_runtime_arm_env(default) == [
        "NS_EXTFS_DISK_UNIT62=1", "NS_EXTFS_DISK_UNIT62_PROBE=1", "NS_UI_AUTH=1"]
    assert unit62_runtime_arm_env(lane_zero) == [
        "NS_EXTFS_DISK_UNIT62=1", "NS_EXTFS_DISK_UNIT62_PROBE=1",
        "NS_UI_AUTH=1"]
    assert unit62_runtime_arm_env(control) == [
        "NS_EXTFS_DISK_UNIT62=0", "NS_EXTFS_DISK_UNIT62_PROBE=1",
        "NS_UI_AUTH=1"]
    assert unit62_runtime_arm_env(aperture) == [
        "NS_EXTFS_DISK_UNIT62=0", "NS_EXTFS_DISK_UNIT62_PROBE=1", "NS_UI_AUTH=1",
        "NS_M18_DATA_TXN_HOST_APERTURE=1",
        "NS_M18_COMPOSITE_APERTURE_WRITES=1"]


def test_unit62_vm_on_uses_canonical_profile_and_medium(monkeypatch, tmp_path):
    args = argparse.Namespace(unit62_vmon_lane_zero=True,
                              system_disk=run_writable_volumes.DEFAULT_SYSTEM)
    medium = tmp_path / "photoshop.dsk"
    medium.touch()
    monkeypatch.setattr(run_writable_volumes.run_newworld, "resolve_asset",
                        lambda name: medium if name == "disk-ata-921-photoshop" else None)
    assert unit62_runtime_boot_config(args) == ("heavy-finder-v0227-vmon", medium)


def test_unit62_vm_on_refuses_unregistered_system_disk(tmp_path):
    args = argparse.Namespace(unit62_vmon_lane_zero=True,
                              system_disk=tmp_path / "other.dsk")
    with pytest.raises(Inconclusive, match="unregistered VM-on arm"):
        unit62_runtime_boot_config(args)


def test_unit62_vm_on_keeps_canonical_prefs_and_adds_only_extfs(tmp_path):
    args = argparse.Namespace(unit62_vmon_lane_zero=True)
    text = unit62_runtime_prefs_text(args, tmp_path / "shared")
    assert "nocdrom true" in text
    assert "cdrom @asset:iso-921@" not in text
    assert f"extfs {tmp_path / 'shared'}" in text


def test_unit62_receipt_must_follow_ready_marker():
    text = "[EXTFS-UNIT62] ARMED fix=0 probe=1\n[READY] desktop settled\n"
    after_ready = text.find("[READY] desktop settled") + len("[READY] desktop settled")
    assert not unit62_marker_after(text, "[EXTFS-UNIT62] ARMED fix=0 probe=1", after_ready)


def test_unit62_seam_only_cleanup_loss_is_inconclusive_not_success():
    assert unit62_terminal_verdict(seam_only=True, ended="guest-shutdown",
                                   powerdown=False, dump_done=True) == (
                                       "INCONCLUSIVE",
                                       "reachability observation did not end in authenticated guest shutdown")
    assert unit62_terminal_verdict(seam_only=False, ended="guest-shutdown",
                                   powerdown=False, dump_done=True)[0] == "FAIL"


def test_unit62_data_aperture_requires_armed_composite_and_bar_attestation():
    line = ("[DATA-TXN-HOST-APERTURE] ARMED (#1620 T8) canonical DR=1 scalar "
            "transactions; composite WRITES back attested apertures only with "
            "NS_M18_COMPOSITE_APERTURE_WRITES=1 (#1704), which is ARMED. "
            "probe 0x81000000 attested=1 index=0")
    assert unit62_data_aperture_receipt(line) == line
    with pytest.raises(Inconclusive, match="BAR0 attestation"):
        unit62_data_aperture_receipt(line.replace("attested=1", "attested=0"))
    with pytest.raises(Inconclusive, match="composite-write ARMED"):
        unit62_data_aperture_receipt(line.replace("which is ARMED", "which is off"))


def test_unit62_lease_waits_for_wrapper_to_publish_the_child(monkeypatch, tmp_path):
    responses = iter([
        Inconclusive("slot lease lacks numeric emu_pid/start/rundir: partial"),
        {"emu_pid": 99, "started": "100", "rundir": str(tmp_path)},
    ])
    waits = []

    def receipt(_run_dir):
        answer = next(responses)
        if isinstance(answer, Exception):
            raise answer
        return answer

    monkeypatch.setattr("run_writable_volumes.unit62_lease_receipt", receipt)
    assert wait_for_unit62_lease(tmp_path, timeout_s=1, poll_s=0.0,
                                 sleep=waits.append) == {
                                     "emu_pid": 99, "started": "100",
                                     "rundir": str(tmp_path)}
    assert waits == [0.0]


def test_unit62_lease_timeout_stays_inconclusive(monkeypatch, tmp_path):
    monkeypatch.setattr("run_writable_volumes.unit62_lease_receipt",
                        lambda _run_dir: (_ for _ in ()).throw(
                            Inconclusive("slot lease lacks numeric emu_pid")))
    ticks = iter([0.0, 0.0, 0.2])
    with pytest.raises(Inconclusive, match="did not publish numeric"):
        wait_for_unit62_lease(tmp_path, timeout_s=0.1, poll_s=0.0,
                              monotonic=lambda: next(ticks), sleep=lambda _s: None)


def test_unit62_cleanup_never_signals_a_partial_or_wrong_lease(monkeypatch, tmp_path):
    class Wrapper:
        stdout = None

        def __init__(self):
            self.terminated = False

        def poll(self):
            return None

        def terminate(self):
            self.terminated = True

        def wait(self, timeout):
            return 0

        def kill(self):
            raise AssertionError("wrapper should terminate cleanly")

    wrapper = Wrapper()
    signals = []
    # Simulate a numeric PID from a lease reused by a different slot run.  The
    # production receipt rejects this before returning it; returning it here
    # directly proves cleanup also refuses the mismatch defensively.
    monkeypatch.setattr("run_writable_volumes.unit62_lease_receipt",
                        lambda _run_dir: {"emu_pid": 9876, "started": "1",
                                          "rundir": str(tmp_path / "other-run")})
    monkeypatch.setattr("run_writable_volumes.os.kill",
                        lambda *args: signals.append(args))
    outcome = stop_unit62_run(wrapper, tmp_path,
                              {"emu_pid": 9876, "started": "1", "rundir": str(tmp_path)})
    assert outcome == "cleanup-identity-unverified"
    assert wrapper.terminated
    assert signals == []


def test_unit62_cleanup_refuses_a_terminal_matching_lease(monkeypatch, tmp_path):
    class Wrapper:
        stdout = None

        def __init__(self):
            self.terminated = False

        def poll(self):
            return None

        def terminate(self):
            self.terminated = True

        def wait(self, timeout):
            return 0

        def kill(self):
            raise AssertionError("wrapper should terminate cleanly")

    wrapper = Wrapper()
    signals = []
    monkeypatch.setattr("run_writable_volumes.newworld.key_value_file",
                        lambda _path: {"emu_pid": "25994", "wrapper_pid": "25476",
                                       "start": "123", "rundir": str(tmp_path),
                                       "exit_status": "134", "end": "456"})
    monkeypatch.setattr("run_writable_volumes.unit62_lease_receipt",
                        lambda _run_dir: (_ for _ in ()).throw(
                            AssertionError("terminal lease must not be revalidated")))
    monkeypatch.setattr("run_writable_volumes.os.kill",
                        lambda *args: signals.append(args))
    outcome = stop_unit62_run(wrapper, tmp_path,
                              {"emu_pid": 25994, "wrapper_pid": 25476,
                               "started": "123", "rundir": str(tmp_path)})
    assert outcome == "cleanup-identity-unverified"
    assert wrapper.terminated
    assert signals == []


def test_unit62_cleanup_terminates_only_the_verified_wrapper_after_timeout(monkeypatch, tmp_path):
    class Wrapper:
        stdout = None

        def __init__(self):
            self.waits = 0

        def poll(self):
            return None

        def wait(self, timeout):
            self.waits += 1
            if self.waits == 1:
                raise subprocess.TimeoutExpired("sheep", timeout)
            return 0

        def terminate(self):
            raise AssertionError("verified wrapper cleanup should finish first")

        def kill(self):
            raise AssertionError("verified wrapper cleanup should finish first")

    wrapper = Wrapper()
    signals = []
    monkeypatch.setattr("run_writable_volumes.newworld.key_value_file",
                        lambda _path: {"emu_pid": "25994", "wrapper_pid": "25476",
                                       "start": "123", "rundir": str(tmp_path)})
    monkeypatch.setattr("run_writable_volumes.unit62_lease_receipt",
                        lambda _run_dir: {"emu_pid": 25994, "wrapper_pid": 25476,
                                          "started": "123", "rundir": str(tmp_path)})
    monkeypatch.setattr("run_writable_volumes.os.kill",
                        lambda *args: signals.append(args))
    outcome = stop_unit62_run(wrapper, tmp_path,
                              {"emu_pid": 25994, "wrapper_pid": 25476,
                               "started": "123", "rundir": str(tmp_path)})
    assert outcome == "wrapper-terminated-after-guest-shutdown-timeout"
    assert wrapper.waits == 2
    assert signals == [(25994, signal.SIGUSR1), (25476, signal.SIGTERM)]


def mounted_cycle(cycle: int) -> dict[str, object]:
    return {
        "cycle": cycle, "phase": "mount", "outcome": "mounted", "mounted": True,
        "target_drive": 3, "mount_state_observed": "mounted",
        "dqe": [{"drive": 3, "in_place": 1}], "vcb": [{"drive": 3}],
        "automount_attempts": ["attempt=1/3"],
        "modal_events": [], "guest_responsive": True, "guest_liveness": "pong",
        "evidence_controls": {
            "queue_dump": True, "log_read": True, "queue_parse": True,
            "modal_parse": True, "mount_list": True, "guest_ping": True,
        },
    }


def authentic_failure() -> dict[str, object]:
    return {
        "cycle": 2, "phase": "mount", "outcome": "never-mounted",
        "mounted": False, "target_drive": 3, "still_installed": True,
        "mount_state": "not-mounted",
        "dqe": [{"drive": 3, "in_place": 1}],
        "vcb": [{"drive": 1}],
        "automount_attempts": ["attempt=1/3", "attempt=2/3", "attempt=3/3"],
        "modal_events": [{"modal": True}], "mount_state_observed": "not-mounted",
        "guest_responsive": True, "guest_liveness": "pong",
        "evidence_controls": {
            "queue_dump": True, "log_read": True, "queue_parse": True,
            "modal_parse": True, "mount_list": True, "guest_ping": True,
        },
    }


def detach_status(*, ok: bool, outcome: str, path: str = "/fixture-b.img",
                  drive: int = 3) -> VolumeStatus:
    return VolumeStatus(
        ok=ok, outcome=outcome, path=path, drive=drive, os_err=0,
        was_mounted=False, blocks=32768, volume_name="NS1012B", elapsed_ms=1,
        error="" if ok else outcome, request_id=1, mailbox_slot=0,
        enqueue_idle=0, dequeue_idle=0, mailbox_completed=True,
        mailbox_cleaned=True, loss_boundary="none")


def test_authentic_signature_performs_one_destructive_detach_and_stays_reproduced():
    calls = []

    def detach():
        calls.append("detach")
        return detach_status(ok=True, outcome="ok")

    failure = authentic_failure()
    cleanup = detach()
    failure["cleanup"] = {
        "operation": "detach", "ok": cleanup.ok, "outcome": cleanup.outcome,
        "path": cleanup.path, "canonical_path": cleanup.path,
        "drive": cleanup.drive, "identity_match": True,
        "receipt": cleanup.describe(),
    }
    final = finalize_p9_detach(
        detach, failure["cleanup"], "/fixture-b.img", 3)

    assert calls == ["detach"]
    assert final == {
        "operation": "detach", "ok": True, "outcome": "ok",
        "path": "/fixture-b.img", "canonical_path": "/fixture-b.img", "drive": 3,
        "source": "cycle-post-snapshot-cleanup", "destructive_call": False,
        "receipt": cleanup.describe(),
    }
    verdict = classify_p9_cycles([mounted_cycle(1), failure], 4)
    phase = {"failure_reproduced": True, "reproduction_verdict": verdict}
    with pytest.raises(GateFailure, match="retained the authentic"):
        finish_p9_phase(phase, final, verdict)
    assert phase["reproduction_verdict"] == "REPRODUCED"


def test_cleanup_refusal_remains_inconclusive_even_if_final_detach_succeeds():
    replies = iter([
        detach_status(ok=False, outcome="not-attached"),
        detach_status(ok=True, outcome="ok"),
    ])
    calls = []

    def detach():
        calls.append("detach")
        return next(replies)

    failure = authentic_failure()
    cleanup = detach()
    failure["cleanup"] = {
        "operation": "detach", "ok": cleanup.ok, "outcome": cleanup.outcome,
        "path": cleanup.path, "canonical_path": cleanup.path,
        "drive": cleanup.drive, "identity_match": True,
        "receipt": cleanup.describe(),
    }
    failure["control_failure"] = True
    final = finalize_p9_detach(
        detach, failure["cleanup"], "/fixture-b.img", 3)

    assert calls == ["detach", "detach"]
    assert final["ok"] is True
    assert final["source"] == "phase-final-cleanup"
    verdict = classify_p9_cycles([failure], 4)
    phase = {"failure_reproduced": False, "reproduction_verdict": verdict}
    with pytest.raises(Inconclusive, match="did not complete or retain"):
        finish_p9_phase(phase, final, verdict)
    assert phase["reproduction_verdict"] == "INCONCLUSIVE"


@pytest.mark.parametrize("path,drive", [
    ("/other.img", 3),
    ("/fixture-b.img", 99),
])
def test_mismatched_cleanup_receipt_detaches_target_and_stays_inconclusive(path, drive):
    calls = []

    def detach():
        calls.append("target-detach")
        return detach_status(ok=True, outcome="ok")

    failure = authentic_failure()
    failure["cleanup"] = {
        "operation": "detach", "ok": True, "outcome": "ok",
        "path": path, "canonical_path": path, "drive": drive,
        "identity_match": False, "receipt": "mismatched receipt",
    }
    failure["control_failure"] = True
    final = finalize_p9_detach(
        detach, failure["cleanup"], "/fixture-b.img", 3)

    assert calls == ["target-detach"]
    assert final["source"] == "phase-final-cleanup"
    assert final["destructive_call"] is True
    verdict = classify_p9_cycles([failure], 4)
    phase = {"failure_reproduced": False, "reproduction_verdict": verdict}
    with pytest.raises(Inconclusive):
        finish_p9_phase(phase, final, verdict)
    assert phase["reproduction_verdict"] == "INCONCLUSIVE"


def test_receipt_cannot_forge_a_matching_canonical_path_for_another_raw_path():
    calls = []

    def detach():
        calls.append("target-detach")
        return detach_status(ok=True, outcome="ok")

    cleanup = {
        "operation": "detach", "ok": True, "outcome": "ok",
        "path": "/other.img", "canonical_path": "/fixture-b.img", "drive": 3,
        "receipt": "internally contradictory receipt",
    }
    final = finalize_p9_detach(detach, cleanup, "/fixture-b.img", 3)

    assert calls == ["target-detach"]
    assert final["source"] == "phase-final-cleanup"


@pytest.mark.parametrize("ok,outcome", [
    (False, "refused-busy"),
    (False, "not-attached"),
])
def test_target_final_detach_refusal_is_inconclusive(ok, outcome):
    def detach():
        return detach_status(ok=ok, outcome=outcome)

    final = finalize_p9_detach(detach, None, "/fixture-b.img", 3)
    phase = {"failure_reproduced": False, "reproduction_verdict": "REPRODUCED"}
    with pytest.raises(Inconclusive, match="final detach control failed"):
        finish_p9_phase(phase, final, "REPRODUCED")
    assert phase["reproduction_verdict"] == "INCONCLUSIVE"


def test_all_intended_cycles_clean_is_not_reproduced():
    assert classify_p9_cycles([mounted_cycle(n) for n in range(1, 5)], 4) == (
        "NOT_REPRODUCED")


def test_clean_synchronous_mounts_need_no_automount_fallback_attempt():
    cycles = [mounted_cycle(n) for n in range(1, 5)]
    for cycle in cycles:
        cycle["automount_attempts"] = []
    assert classify_p9_cycles(cycles, 4) == "NOT_REPRODUCED"


def test_authentic_no_vcb_exhausted_modal_signature_is_reproduced():
    assert classify_p9_cycles([mounted_cycle(1), authentic_failure()], 4) == "REPRODUCED"


def test_attach_or_transport_control_failure_is_inconclusive():
    failure = {"cycle": 1, "phase": "attach", "outcome": "timeout",
               "mounted": False, "control_failure": True}
    assert classify_p9_cycles([failure], 4) == "INCONCLUSIVE"


def test_partial_signature_is_inconclusive_not_reproduced():
    failure = authentic_failure()
    failure["modal_events"] = []
    assert classify_p9_cycles([failure], 4) == "INCONCLUSIVE"


def test_cleanup_control_failure_overrides_an_authentic_looking_signature():
    failure = authentic_failure()
    failure["control_failure"] = True
    assert classify_p9_cycles([failure], 4) == "INCONCLUSIVE"


@pytest.mark.parametrize("attempts", [
    ["attempt=1/3", "attempt=1/3", "attempt=1/3"],
    ["attempt=1/3", "attempt=2/3", "attempt=3/3", "attempt=4/3"],
    ["attempt=1/3", "attempt=3/3"],
    ["attempt=1/3", "attempt=2/3", "malformed"],
    ["attempt=1/3 attempt=4/3", "attempt=2/3", "attempt=3/3"],
])
def test_duplicate_amplified_gapped_or_malformed_attempts_are_inconclusive(attempts):
    failure = authentic_failure()
    failure["automount_attempts"] = attempts
    assert classify_p9_cycles([failure], 4) == "INCONCLUSIVE"


def test_four_mounts_with_failed_liveness_are_inconclusive():
    cycles = [mounted_cycle(n) for n in range(1, 5)]
    cycles[2]["guest_responsive"] = False
    cycles[2]["guest_liveness"] = ""
    cycles[2]["evidence_controls"]["guest_ping"] = False
    assert classify_p9_cycles(cycles, 4) == "INCONCLUSIVE"


def test_four_mounts_with_empty_queue_evidence_are_inconclusive():
    cycles = [mounted_cycle(n) for n in range(1, 5)]
    cycles[1]["dqe"] = []
    cycles[1]["vcb"] = []
    assert classify_p9_cycles(cycles, 4) == "INCONCLUSIVE"


def test_four_mounts_with_a_modal_event_are_inconclusive():
    cycles = [mounted_cycle(n) for n in range(1, 5)]
    cycles[1]["modal_events"] = [{"modal": True}]
    assert classify_p9_cycles(cycles, 4) == "INCONCLUSIVE"


def test_four_mounts_with_no_medium_dqe_are_inconclusive():
    cycles = [mounted_cycle(n) for n in range(1, 5)]
    cycles[1]["dqe"] = [{"drive": 3, "in_place": 0}]
    assert classify_p9_cycles(cycles, 4) == "INCONCLUSIVE"


@pytest.mark.parametrize("control", [
    "queue_dump", "log_read", "queue_parse", "modal_parse", "mount_list", "guest_ping",
])
def test_each_evidence_control_loss_is_inconclusive(control):
    failure = authentic_failure()
    failure["evidence_controls"][control] = False
    assert classify_p9_cycles([failure], 4) == "INCONCLUSIVE"


def test_p8_hfsplus_result_schema_serializes_without_legacy_catalog_evidence():
    record = p8_result_record(
        drive=5,
        volume_name="NS1012SW",
        guest_write="create_err=0 open_err=0",
        survived_detach_reattach="err=0 lglen=0",
    )

    assert json.loads(json.dumps(record)) == record
    assert record == {
        "shape": "apm-hfsplus-data",
        "drive": 5,
        "volume_name": "NS1012SW",
        "guest_write": "create_err=0 open_err=0",
        "survived_detach_reattach": "err=0 lglen=0",
        "cache_byte_identical": True,
    }
    assert "host_catalog_keys" not in record
