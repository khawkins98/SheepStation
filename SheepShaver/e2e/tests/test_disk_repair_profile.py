from pathlib import Path

import pytest

from run_disk_repair import (
    _allocate_artifacts,
    _collect_phase_report,
    _phase_boundary,
    _qualified_attribution,
    _read_boot_log,
    repair_interval_seconds,
)


def test_concurrent_gate_allocations_never_share_paths(tmp_path):
    first = _allocate_artifacts(tmp_path)
    second = _allocate_artifacts(tmp_path)
    assert first != second
    assert (first / "dirty-repair.dsk") != (second / "dirty-repair.dsk")
    assert (first / "dirty-repair-control.dsk") != (second / "dirty-repair-control.dsk")
    assert f"disk {first / 'dirty-repair.dsk'}" in (first / "repair-e2e-86.prefs").read_text()
    assert f"disk {second / 'dirty-repair.dsk'}" in (second / "repair-e2e-86.prefs").read_text()


def test_reserved_slot_log_can_be_absent_before_launch(tmp_path):
    log = tmp_path / "future" / "boot.log"
    assert _read_boot_log(log) == ""
    log.parent.mkdir()
    log.write_text("[BOOT] started\n")
    assert _read_boot_log(log) == "[BOOT] started\n"


def test_repair_host_sample_is_bound_to_phase_and_semantic_stop():
    text = Path(__import__("run_disk_repair").__file__).read_text()
    assert "NS_E2E_REPAIR_HOST_SAMPLE_SECONDS" in text
    assert "NS_JIT_TRACE_RING=0" in text
    assert '"pid": host_sample_target_pid' in text
    assert "repair host sample requires NS_E2E_REPAIR_PHASE_LEDGER=1" in text
    assert 'rundir / "repair-host-sample.txt"' in text
    assert "host_sample.request_boundary_stop()" in text
    assert "host_sample.finish_boundary_stop(timeout=8.0)" in text
    assert '"startBoundary": "first harness observation after repair phase start"' in text


def test_repair_interval_uses_identity_start_and_explicit_confirmation():
    log = """
[REPAIR-DBG] host_ns=1000000000 head=1 fw=2 hops=0 kind=2 vis=1 items=3 def=1 ticks=10 text walked but predicate declined btn="stop" text="disk first aid checking disk"
[REPAIR-DBG] heartbeat host_ns=11000000000 head=1 fw=2 hops=0 kind=2 vis=1 items=3 def=1 ticks=610 text walked but predicate declined btn="stop" text="disk first aid checking disk"
[REPAIR-DBG] host_ns=21500000000 head=0 fw=0 hops=0 kind=? vis=? items=? def=? ticks=1240 no front window
[REPAIR] confirmed attempt=1 host_ns=21750000000
"""
    assert repair_interval_seconds(log) == 20.75


def test_repair_interval_requires_observed_end():
    log = """
[REPAIR-DBG] host_ns=100 head=1 fw=2 hops=0 kind=2 vis=1 items=3 def=1 ticks=10 text walked but predicate declined btn="stop" text="did not shut down properly"
[REPAIR-DBG] heartbeat host_ns=200 head=1 fw=2 hops=0 kind=2 vis=1 items=3 def=1 ticks=20 text walked but predicate declined btn="stop" text="did not shut down properly"
"""
    assert repair_interval_seconds(log) is None


def test_repair_interval_ignores_unrelated_dialogs_before_repair():
    log = """
[REPAIR-DBG] host_ns=10 head=1 fw=2 hops=0 kind=2 vis=1 items=3 def=1 ticks=1 text walked but predicate declined btn="ok" text="some other dialog"
[REPAIR-DBG] host_ns=20 head=1 fw=2 hops=0 kind=2 vis=1 items=3 def=1 ticks=2 text walked but predicate declined btn="stop" text="disk first aid checking disk"
[REPAIR-DBG] host_ns=70 head=0 fw=0 hops=0 kind=? vis=? items=? def=? ticks=5 no front window
[REPAIR] confirmed attempt=1 host_ns=80
"""
    assert repair_interval_seconds(log) == 0.00000006


def test_repair_interval_does_not_end_on_transient_nonrepair_debug_row():
    log = """
[REPAIR-DBG] host_ns=100 head=1 fw=2 hops=0 kind=2 vis=1 items=3 def=1 ticks=10 text walked but predicate declined btn="stop" text="disk first aid checking disk"
[REPAIR-DBG] host_ns=150 head=9 fw=9 hops=0 kind=1 vis=1 items=3 def=1 ticks=11 windowKind != 2
[REPAIR-DBG] host_ns=200 head=1 fw=2 hops=0 kind=2 vis=1 items=3 def=1 ticks=12 text walked but predicate declined btn="stop" text="disk first aid checking disk"
[REPAIR] confirmed attempt=1 host_ns=300
"""
    assert repair_interval_seconds(log) == 0.0000002


def test_phase_boundary_requires_named_timestamped_observer_event():
    log = """
[REPAIR-PHASE] start host_ns=100 epoch=1 boundary=identity
[READY] desktop settled ticks=20
[REPAIR-PHASE] stop host_ns=900 epoch=2 boundary=settled-finder ticks=20
"""
    assert _phase_boundary(log, "start") == (
        100, 1, None, "[REPAIR-PHASE] start host_ns=100 epoch=1 boundary=identity"
    )
    assert _phase_boundary(log, "stop") == (
        900, 2, 20,
        "[REPAIR-PHASE] stop host_ns=900 epoch=2 boundary=settled-finder ticks=20"
    )
    assert _phase_boundary("[READY] desktop settled ticks=20", "stop") is None


def test_phase_boundary_rejects_duplicate_or_unversioned_rows():
    with pytest.raises(RuntimeError, match="2 start boundaries"):
        _phase_boundary(
            "[REPAIR-PHASE] start host_ns=100 epoch=1 boundary=identity\n"
            "[REPAIR-PHASE] start host_ns=200 epoch=3 boundary=identity\n",
            "start",
        )
    with pytest.raises(RuntimeError, match="omitted host_ns or epoch"):
        _phase_boundary("[REPAIR-PHASE] stop host_ns=200 boundary=settled-finder", "stop")


def _frozen_platform(expected=16, qualified=16):
    return {
        "platform": {
            "coverage": "phase-local-storage-cumulative-delta",
            "qualified": True,
            "frozen": True,
            "monotonic": True,
            "hostThreadCpuClockValid": True,
            "hostThreadCpuNs": 400,
            "backend": {
                "observerArmed": True,
                "expectedMask": expected,
                "qualifiedMask": qualified,
                "readNs": 100,
                "writeNs": 50,
                "sources": [
                    {"name": "ata-primary", "readCalls": 0, "writeCalls": 0,
                     "readBytes": 0, "writeBytes": 0, "readNs": 0, "writeNs": 0},
                    {"name": "classic-disk", "readCalls": 4, "writeCalls": 1,
                     "readBytes": 2048, "writeBytes": 512, "readNs": 100, "writeNs": 50},
                ],
            },
        }
    }


def test_repair_attribution_preserves_overlapping_clocks_and_unknown_residual():
    result = _qualified_attribution(_frozen_platform(), 1000, 2000)
    assert result["wallHostNs"] == 1000
    assert result["emulatorThreadCpuNs"] == 400
    assert result["hostStorageElapsedNs"] == 150
    assert result["unclassified"]["status"] == "UNKNOWN"
    assert "no performance treatment claim" in result["claim"]


def test_repair_attribution_fails_closed_on_missing_backend_coverage():
    with pytest.raises(RuntimeError, match="exact classic-disk coverage 16/16"):
        _qualified_attribution(_frozen_platform(16, 0), 1000, 2000)


def test_repair_attribution_rejects_wrong_topology_or_nonclassic_work():
    with pytest.raises(RuntimeError, match="exact classic-disk coverage 16/16"):
        _qualified_attribution(_frozen_platform(1, 1), 1000, 2000)
    frozen = _frozen_platform()
    frozen["platform"]["backend"]["sources"][0]["readCalls"] = 1
    with pytest.raises(RuntimeError, match="non-classic source work"):
        _qualified_attribution(frozen, 1000, 2000)


def test_repair_attribution_fails_closed_on_nonadvancing_boundary():
    with pytest.raises(RuntimeError, match="did not advance"):
        _qualified_attribution(_frozen_platform(), 2000, 2000)


def test_phase_report_rejects_intervening_profiler_epoch(monkeypatch, tmp_path):
    log = """
[RPC] C2.0 server listening at /tmp/fake-rpc
[REPAIR-PHASE] start host_ns=100 epoch=1 boundary=identity
[READY] desktop settled frontApp='Finder' ticks=20
[REPAIR-PHASE] stop host_ns=900 epoch=4 boundary=settled-finder ticks=20
"""

    class FakeClient:
        def __enter__(self):
            return self

        def __exit__(self, *_args):
            return None

    monkeypatch.setattr("run_disk_repair.rpc.RpcClient.connect", lambda _endpoint: FakeClient())
    monkeypatch.setattr(
        "run_disk_repair._wait_for_frozen_phase",
        lambda _client: {
            "profile_state": "frozen",
            "profile_requested_epoch": "4",
            "profile_applied_epoch": "4",
        },
    )
    frozen = _frozen_platform()
    frozen.update({"state": "frozen", "coverage": "semantic-ledger-only", "epoch": 4})
    monkeypatch.setattr(
        "run_disk_repair.phase_profile.read_frozen_profile",
        lambda _client: __import__("json").dumps(frozen),
    )
    with pytest.raises(RuntimeError, match="do not correlate"):
        _collect_phase_report(tmp_path, log)
