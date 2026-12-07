"""VM decisions must come from the completed workload's own log."""

import json
from pathlib import Path

import pytest

import run_appleworks_smoke as appleworks
import run_newworld_workload as workload
import run_photoshop_smoke as photoshop
from test_app_fast_path_receipts import LIVE, _noop, _run
from test_newworld_benchmark import _wrapper_finishes, owned_slot
from test_vm_policy import DEFAULT_ON, HYBRID_64, PINNED


@pytest.mark.parametrize("module,receipt,want", [
    (appleworks, DEFAULT_ON, "guest-controlled"),
    (appleworks, PINNED, "hybrid"),
    (appleworks, DEFAULT_ON + "\n[VM-STATE] state=forced-zero source=test", None),
    (appleworks, "", None),
    (workload, PINNED, "hybrid"),
    (workload, DEFAULT_ON, None),
    (workload, HYBRID_64, None),
    (workload, "", None),
    (photoshop, PINNED, "hybrid"),
    (photoshop, HYBRID_64, None),
    (photoshop, "", None),
])
def test_completed_bound_run(module, receipt, want, owned_slot, tmp_path, monkeypatch):
    runner, proc, fields, processes, _ = owned_slot
    source = tmp_path / "source.dsk"
    source.touch()
    artifacts = tmp_path / "artifacts"
    boot_log = Path(fields["rundir"]) / "boot.log"
    # Both places contain good policy evidence but neither owns this boot.
    runner._lines.extend([PINNED + "\n", "BOOT-VERDICT: PASS\n"])
    (tmp_path / "boot.log").write_text(PINNED)
    proc.stdout = iter([])
    finish = _wrapper_finishes(runner, proc, fields, processes, code=0)

    def finish_with_policy(timeout):
        boot_log.write_text(receipt + "\n" + LIVE + "\n")
        processes.pop(103)
        return finish(timeout)

    proc.on_wait = finish_with_policy
    monkeypatch.setattr(runner, "request_shutdown", _noop)
    monkeypatch.setenv("NS_E2E_PHASE_PROFILE", "0")
    code = _run(module, runner, _noop, source, artifacts, monkeypatch)
    result = json.loads((artifacts / "result.json").read_text())
    assert result["bootLogReceipts"]["jitFastPathLine"] == LIVE
    if want:
        assert code == 0
        assert result["vm"]["policy"] == want
    else:
        assert code == 1
        assert result["verdict"] == "FAIL"
        assert "VM policy qualification failed" in str(result)


@pytest.mark.parametrize("module", [workload, appleworks])
def test_explicit_and_unset_treatment(module, monkeypatch):
    monkeypatch.setenv("NS_E2E_TREATMENT_ENV", "NS_M18_GUEST_VM_OFF")
    for value, text in [("0long", DEFAULT_ON), ("__UNSET__", PINNED)]:
        monkeypatch.setenv("NS_E2E_TREATMENT_VALUE", value)
        pin = (module.workload_vm_pin(measured=True) if module is workload
               else module.workload_vm_pin())
        assert pin == value
        with pytest.raises(RuntimeError, match="VM policy qualification"):
            module.qualify_workload_vm(text, pin=pin, disk_asks_for_vm=True)


def test_photoshop_canonical_and_unknown_media(tmp_path):
    unknown = tmp_path / "private.dsk"
    no_request = PINNED.replace("[VM-STATE] decision=declined", "[unused]")
    assert photoshop._qualify_vm(no_request, source=unknown, vmon=False)["state"] == "hybrid"
    with pytest.raises(RuntimeError, match="decision=declined"):
        photoshop._qualify_vm(no_request, source=photoshop.DEFAULT_DISK.resolve(), vmon=False)
    with pytest.raises(RuntimeError, match="expected source=NS_M18_GUEST_VM_OFF=0"):
        photoshop._qualify_vm(DEFAULT_ON, source=photoshop.DEFAULT_DISK.resolve(), vmon=True)


@pytest.mark.parametrize("module,measured", [(appleworks, False), (workload, False),
                                             (workload, True)])
def test_measured_quiet_and_other_ab_pins(module, measured, monkeypatch):
    def pin():
        return (module.workload_vm_pin(measured=measured) if module is workload
                else module.workload_vm_pin())

    assert pin() == ("1" if measured else None)
    monkeypatch.setenv(module.session.REQUIRE_HEARTBEAT_QUIET_ENV, "1")
    assert pin() == "1"
    monkeypatch.delenv(module.session.REQUIRE_HEARTBEAT_QUIET_ENV)
    monkeypatch.setenv("NS_E2E_TREATMENT_ENV", "NS_JIT_PROFILE")
    monkeypatch.setenv("NS_E2E_TREATMENT_VALUE", "1")
    assert pin() == "1"


@pytest.mark.parametrize("module", [workload, appleworks])
def test_requested_value_uses_emitter_bytes(module):
    receipt = PINNED.replace("OFF=1", "OFF=" + "1" * 15 + "\ufffd")
    assert module.qualify_workload_vm(
        receipt, pin="1" * 15 + "é", disk_asks_for_vm=True)["declined"]


@pytest.mark.parametrize("module,receipt", [(appleworks, DEFAULT_ON), (appleworks, PINNED),
                                             (workload, PINNED), (photoshop, PINNED)])
@pytest.mark.parametrize("fault", ["owned", "symlink", "replacement", "snapshot", "during-read", "publication"])
def test_scored_log_identity(module, receipt, fault, owned_slot, tmp_path, monkeypatch):
    runner, proc, fields, processes, _ = owned_slot
    boot_log = Path(fields["rundir"]) / "boot.log"
    source = tmp_path / "source.dsk"
    source.touch()
    artifacts = tmp_path / "artifacts"
    successor = tmp_path / "successor.log"
    marker = "successor-only-contents"
    successor.write_text(receipt + "\n" + LIVE + "\n" + marker)
    runner._lines.append("BOOT-VERDICT: PASS\n")
    proc.stdout = iter([])
    finish = _wrapper_finishes(runner, proc, fields, processes, code=0)

    def complete(timeout):
        boot_log.write_text(receipt + "\n" + LIVE + "\n")
        processes.pop(103)
        status = finish(timeout)
        if fault == "symlink":
            boot_log.unlink()
            boot_log.symlink_to(successor)
        elif fault == "replacement":
            successor.replace(boot_log)
        elif fault == "snapshot":
            lease = runner.guard.identity.lease_path.read_text()
            boot_log.with_name("lease.snapshot").write_text(lease.replace("emu_pid=103", "emu_pid=999"))
        return status

    if fault == "during-read":
        read = runner._read_pinned_boot_log

        def swap_during_read():
            text = read()
            if proc.poll() is not None:
                successor.replace(boot_log)
            return text

        monkeypatch.setattr(runner, "_read_pinned_boot_log", swap_during_read)

    if fault == "publication":
        write = Path.write_text

        def swap_after_score(path, text, *args, **kwargs):
            count = write(path, text, *args, **kwargs)
            if path.parent.name.startswith(".scored-result-"):
                successor.replace(boot_log)
            return count

        monkeypatch.setattr(Path, "write_text", swap_after_score)

    proc.on_wait = complete
    monkeypatch.setattr(runner, "request_shutdown", _noop)
    monkeypatch.setenv("NS_E2E_PHASE_PROFILE", "0")
    code = _run(module, runner, _noop, source, artifacts, monkeypatch)
    path = artifacts / "result.json"
    result = json.loads(path.read_text()) if path.exists() else {}
    if fault == "owned":
        assert code == 0
        assert result["vm"]["policy"] in ("hybrid", "guest-controlled")
        assert result["bootLogReceipts"]["jitFastPathLine"] == LIVE
    else:
        assert code != 0
        assert result.get("verdict") != "PASS"
        assert "bootLogReceipts" not in result
        assert "vm" not in result
        for log in artifacts.glob("*.log"):
            assert marker not in log.read_text()


@pytest.mark.parametrize("module,receipt", [(appleworks, DEFAULT_ON), (appleworks, PINNED),
                                             (workload, PINNED), (photoshop, PINNED)])
@pytest.mark.parametrize("linked,proved", [(False, True), (True, True), (True, False)])
def test_bound_exit_precedes_optional_log(module, receipt, linked, proved, owned_slot,
                                         tmp_path, monkeypatch):
    runner, proc, fields, processes, _ = owned_slot
    boot_log = Path(fields["rundir"]) / "boot.log"
    source = tmp_path / "source.dsk"
    source.touch()
    artifacts = tmp_path / "artifacts"
    successor = tmp_path / "successor.log"
    marker = "successor-only-contents"
    successor.write_text(receipt + "\n" + LIVE + "\n" + marker)
    proc.stdout = iter([])
    finish = _wrapper_finishes(runner, proc, fields, processes, code=70)

    def complete(timeout):
        boot_log.write_text(receipt + "\n" + LIVE + "\n")
        processes.pop(103)
        status = finish(timeout)
        if not proved:
            # Relay exit alone cannot authenticate a crash.
            runner._lines.clear()
        if linked:
            boot_log.unlink()
            boot_log.symlink_to(successor)
        return status

    proc.on_wait = complete
    monkeypatch.setattr(runner, "request_shutdown", _noop)
    monkeypatch.setenv("NS_E2E_PHASE_PROFILE", "0")
    code = _run(module, runner, _noop, source, artifacts, monkeypatch)
    if not proved:
        assert code == 4
        path = artifacts / ("refusal.json" if module is workload else "result.json")
        refusal = json.loads(path.read_text())
        assert refusal["verdict"] in ("FATAL-HARNESS", "INCONCLUSIVE")
        assert "slot_outcome" not in refusal
        assert "bootLogReceipts" not in refusal
        return
    assert code == 1
    path = artifacts / "result.json"
    result = json.loads(path.read_text())
    assert result["verdict"] == "FAIL"
    assert result["slot_outcome"] == {
        "exit": 70, "timed_out": False, "relay_exit": 70, "lease_exit_status": "70"}
    if linked:
        assert "refus" in result.get("artifact_log_refusal", result.get("artifact_refresh_refusal", ""))
        assert "bootLogReceipts" not in result
        for log in artifacts.glob("*.log"):
            assert marker not in log.read_text()
    else:
        assert result["bootLogReceipts"]["jitFastPathLine"] == LIVE
