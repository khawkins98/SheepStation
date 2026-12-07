from __future__ import annotations

import json

import run_newworld
import pytest


def marker(name: str, monotonic_ns: int) -> str:
    return f"[BOOT-PHASE] name={name} monotonic_ns={monotonic_ns}"


def platform_marker() -> str:
    ata = {field: 0 for field in run_newworld.BOOT_PHASE_ATA_FIELDS}
    ata["sectorsRead"] = 42
    counters = {
        "coverage": "phase-local-storage-cumulative-delta",
        "frozen": True,
        "qualified": True,
        "monotonic": True,
        "guestTicks": 1,
        "hostThreadCpuClockValid": True,
        "hostThreadCpuNs": 2,
        "ata": ata,
    }
    return (
        "[BOOT-PHASE-PLATFORM] start=boot_volume_mount_continuation "
        f"stop=sysv_identified json={json.dumps(counters, separators=(',', ':'))}"
    )


def test_extract_boot_phases_complete_uses_only_absolute_markers() -> None:
    start = 10_000_000_000
    text = "\n".join(
        marker(name, start + index * 250_000_000)
        for index, name in enumerate(run_newworld.BOOT_PHASE_ORDER)
    )

    result = run_newworld.extract_boot_phases(text)

    assert result["status"] == "COMPLETE"
    assert result["missing"] == []
    milestones = result["milestones"]
    assert milestones[0]["offset_seconds"] == 0.0
    assert milestones[0]["adjacent_seconds"] is None
    assert milestones[-1]["offset_seconds"] == (
        len(run_newworld.BOOT_PHASE_ORDER) - 1
    ) * 0.25
    assert milestones[-1]["adjacent_seconds"] == 0.25


def test_extract_boot_phases_partial_fails_closed() -> None:
    text = "\n".join((
        marker("machine_setup_complete", 100),
        "[JIT 99.00s] unrelated timestamp must not fill a phase",
        marker("jit_initialized", 200),
    ))

    result = run_newworld.extract_boot_phases(text)

    assert result["status"] == "UNMEASURED"
    assert "trampoline_entry" in result["missing"]
    assert len(result["milestones"]) == 2


def test_extract_boot_phases_rejects_duplicate_or_reordered_markers() -> None:
    duplicate = "\n".join((
        marker("machine_setup_complete", 100),
        marker("machine_setup_complete", 200),
    ))
    reordered = "\n".join((
        marker("jit_initialized", 100),
        marker("machine_setup_complete", 200),
    ))

    assert run_newworld.extract_boot_phases(duplicate)["status"] == "INCONCLUSIVE"
    assert run_newworld.extract_boot_phases(reordered)["status"] == "INCONCLUSIVE"


def test_extract_boot_phases_rejects_nonmonotonic_or_malformed_markers() -> None:
    nonmonotonic = "\n".join((
        marker("machine_setup_complete", 200),
        marker("jit_initialized", 100),
    ))
    malformed = "[BOOT-PHASE] name=jit_initialized monotonic_ns=not-a-number"

    assert run_newworld.extract_boot_phases(nonmonotonic)["status"] == "INCONCLUSIVE"
    assert run_newworld.extract_boot_phases(malformed)["status"] == "INCONCLUSIVE"


def test_extract_boot_phases_without_markers_is_unmeasured() -> None:
    result = run_newworld.extract_boot_phases("[READY] but no phase producer")

    assert result["status"] == "UNMEASURED"
    assert result["milestones"] == []
    assert result["missing"] == list(run_newworld.BOOT_PHASE_ORDER)


def test_boot_phases_convenience_flag_is_not_timing_evidence() -> None:
    with pytest.raises(SystemExit):
        run_newworld.main([
            "--boot-phases",
            "--ab-pref", "fastappletalk",
            "--ab-kind", "timing",
            "--runs", "3",
        ])


def test_boot_phase_reconciliation_keeps_harness_edges_explicit() -> None:
    start = 20_000_000_000
    text = "\n".join(
        marker(name, start + index * 100_000_000)
        for index, name in enumerate(run_newworld.BOOT_PHASE_ORDER)
    )
    phases = run_newworld.extract_boot_phases(text)

    result = run_newworld.reconcile_boot_phases(
        phases, 19_700_000_000, 21_250_000_000,
    )

    assert result["status"] == "PASS"
    assert result["launch_to_machine_setup_seconds"] == 0.3
    assert result["machine_setup_to_ready_marker_seconds"] == 1.0
    assert result["ready_marker_to_poll_observation_seconds"] == 0.25
    assert result["observed_launch_to_ready_seconds"] == 1.55
    assert result["absolute_error_seconds"] == 0.0


def test_boot_phase_reconciliation_requires_canonical_endpoints() -> None:
    phases = run_newworld.extract_boot_phases(marker("jit_initialized", 100))

    result = run_newworld.reconcile_boot_phases(phases, 0, 1_000_000_000)

    assert result["status"] == "UNMEASURED"


def test_extract_boot_phase_platform_interval() -> None:
    result = run_newworld.extract_boot_phases(platform_marker())

    assert result["platform_status"] == "COMPLETE"
    assert result["platform_intervals"][0]["counters"]["ata"]["sectorsRead"] == 42


def test_extract_boot_phase_platform_rejects_incomplete_counter_shape() -> None:
    incomplete = (
        "[BOOT-PHASE-PLATFORM] start=boot_volume_mount_continuation "
        "stop=sysv_identified json={\"coverage\":\"phase-local-ata-cumulative-delta\"}"
    )

    result = run_newworld.extract_boot_phases(incomplete)

    assert result["platform_status"] == "INCONCLUSIVE"
    assert result["platform_intervals"] == []
