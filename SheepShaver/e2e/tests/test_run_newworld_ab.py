import argparse
import json
import os
import subprocess
import time as _real_time
from pathlib import Path

import pytest

from sse2e.harness_boot import TEST_BOOT_ARG
import run_newworld
from sse2e import session


GATE = "NS_JIT_PERSISTENT_DISPATCH"
OBSERVER_LEASE_ARGS = ("--host-exclusive", "--host-exclusive-child")


def _args(tmp_path: Path, media: Path, *, kind: str = "timing") -> argparse.Namespace:
    return argparse.Namespace(
        profile="newworld-e2e",
        media=str(media),
        boot_timeout=120.0,
        shutdown_timeout=90.0,
        runs=4 if kind == "observer" else 3 if kind == "timing" else 1,
        artifact_dir=tmp_path / "artifacts",
        env=["COMMON=1"],
        pref=[],
        ab_env=GATE,
        ab_pref=None,
        ab_off_value=None,
        ab_on_value=None,
        ab_kind=kind,
        aa_calibration=False,
        observer_campaign=False,
        arm_label=None,
        measurement_kind=None,
        baseline_manifest=None,
        binary=None,
    )


def _scenario(arm: str) -> dict[str, object]:
    return {
        "key": f"scenario-{arm}",
        "profile": "newworld-e2e",
        "profile_sha256": f"profile-{arm}",
        "prefs_sha256": "prefs-same",
        "media": {"size": 5, "sample_sha256": "media-same"},
    }


def _resolved(binary: Path, arm: str) -> str:
    value = "1" if arm == "on" else "0"
    return (f"profile=newworld-e2e\nprefs=prefs/newworld\nbinary={binary}\n"
            f"env=COMMON=1 {GATE}={value}\n")


def _resolved_arm(overlays: list[str]) -> str:
    return "on" if overlays[-1] == f"{GATE}=1" else "off"


def _timing(arm: str, ready: float, identity: dict[str, object]) -> dict[str, object]:
    return {
        "started_at": "2026-08-12T00:00:00+00:00",
        "scenario": _scenario(arm),
        "host_seconds": {
            "preflight_media_to_launch": 1.0,
            "launch_to_ready": ready,
            "launch_to_exit": ready + 2.0,
        },
        "host_exclusive": {
            "runtime_samples": [
                {"at": "2026-08-12T00:00:02+00:00", "other_cpu_percent": 200.0},
                {"at": "2026-08-12T00:00:03+00:00", "other_cpu_percent": 200.0},
            ],
        },
        "guest": {"ready_seconds": ready * 2.0},
        "binary_identity": identity,
        "telemetry": {
            "chain_pool": ["[JIT-CHAIN] recorded=1 high_water=1/1 dropped=0 patched=1 reverted=0"],
        },
    }


def _fake_resolver(binary: Path):
    def resolve(_profile: str, _media: Path, overlays: list[str],
                binary_override: Path | None = None,
                command_prefs: list[str] | None = None):
        assert binary_override is None or binary_override.resolve() == binary.resolve()
        del command_prefs
        arm = _resolved_arm(overlays)
        return _scenario(arm), binary, _resolved(binary, arm)
    return resolve


def _install_ab_identity_mocks(monkeypatch, tmp_path: Path, binary: Path) -> Path:
    manifest = tmp_path / "baseline-manifest.json"
    manifest.write_text("{}")
    monkeypatch.setattr(run_newworld, "scenario_and_binary_for", _fake_resolver(binary))
    monkeypatch.setattr(
        run_newworld, "prepare_baseline_manifest",
        lambda *args, **kwargs: (
            manifest,
            {"baseline": {"id": "test-baseline"}, "contract_sha256": "contract"},
        ),
    )
    return manifest


def test_scenario_resolution_receives_explicit_env_overlays(tmp_path, monkeypatch):
    prefs = tmp_path / "prefs"
    prefs.write_text("machine newworld\n")
    binary = tmp_path / "SheepShaver"
    binary.write_bytes(b"binary")
    media = tmp_path / "media.iso"
    media.write_bytes(b"media")
    captured: list[str] = []

    def fake_run(command, **_kwargs):
        captured.extend(command)
        stdout = (f"profile=newworld-e2e\nprefs={prefs}\nbinary={binary}\n"
                  "assets=rom-newworld trampoline-elf iso-921\n"
                  "env=COMMON=1 FEATURE=0\n")
        return subprocess.CompletedProcess(command, 0, stdout=stdout, stderr="")

    monkeypatch.setattr(run_newworld.subprocess, "run", fake_run)
    monkeypatch.setattr(run_newworld, "resolve_asset", lambda _name: None)
    scenario, resolved_binary, resolved = run_newworld.scenario_and_binary_for(
        "newworld-e2e", media, ["COMMON=1", "FEATURE=0"])

    assert captured[-4:] == ["--env", "COMMON=1", "--env", "FEATURE=0"]
    assert resolved_binary == binary.resolve()
    assert "env=COMMON=1 FEATURE=0" in resolved
    assert scenario["key"]


def test_sheep_command_and_launch_provenance_include_env_label_and_binary(tmp_path):
    media = tmp_path / "media.iso"
    binary = tmp_path / "SheepShaver"
    binary.write_bytes(b"binary")
    args = _args(tmp_path, media)
    args.binary = binary
    args.arm_label = "off"
    args.measurement_kind = "timing"
    command = run_newworld.boot_command(args, media)

    assert command.count("--env") == 1
    assert command[-4:] == ["--", TEST_BOOT_ARG, "--label", "newworld-ab-timing-off"]
    assert not any(value.startswith("NS_JIT_PROFILE=") for value in command)
    launch = {"binary": str(binary), "env": "COMMON=1",
              "label": "newworld-ab-timing-off"}
    assert run_newworld.validate_launch_provenance(launch, args, binary) == ""
    assert "omitted the emulator binary" in run_newworld.validate_launch_provenance(
        {"env": "COMMON=1", "label": "newworld-ab-timing-off"}, args, binary)


def test_command_line_preference_is_recorded_after_slot_options(tmp_path):
    media = tmp_path / "media.iso"
    binary = tmp_path / "SheepShaver"
    binary.write_bytes(b"binary")
    args = _args(tmp_path, media)
    args.binary = binary
    args.arm_label = "on"
    args.measurement_kind = "timing"
    args.pref = ["fastappletalk=true"]

    command = run_newworld.boot_command(args, media)

    assert command[-7:] == [
        "--", TEST_BOOT_ARG, "--label", "newworld-ab-timing-on",
        "--", "--fastappletalk", "true",
    ]
    launch = {
        "binary": str(binary), "env": "COMMON=1",
        "label": "newworld-ab-timing-on",
        "args": "--fastappletalk true",
    }
    assert run_newworld.validate_launch_provenance(launch, args, binary) == ""


def test_ab_schedules_are_explicit_by_measurement_kind():
    timing = run_newworld.ab_schedule(3, "timing")
    assert timing == ("off", "on", "on", "off", "off", "on")
    assert timing.count("off") == timing.count("on") == 3
    observer = run_newworld.ab_schedule(4, "observer")
    assert observer == ("off", "on", "on", "off", "on", "off", "off", "on")
    assert list(zip(observer[::2], observer[1::2])).count(("off", "on")) == 2
    assert list(zip(observer[::2], observer[1::2])).count(("on", "off")) == 2
    assert run_newworld.ab_schedule(1, "control") == ("off", "on")


def test_dead_persistent_dispatch_observer_is_not_reported_or_armed():
    """A fabricated fixture row must not turn a non-emitter into a zero result."""
    assert "NS_JIT_PERSISTENT_PROFILE" not in run_newworld.TIMING_OBSERVER_GATES
    assert "persistent_dispatch" not in run_newworld.TELEMETRY_PREFIXES
    assert "persistent_dispatch" not in run_newworld.extract_telemetry("[JIT-PERSIST] enabled=1\n")


def test_observer_defaults_use_real_absence_and_named_sampling_contract(tmp_path, monkeypatch):
    for name in run_newworld.TIMING_OBSERVER_GATES:
        monkeypatch.delenv(name, raising=False)
    captured: list[argparse.Namespace] = []
    monkeypatch.setattr(run_newworld, "run_ab", lambda args: captured.append(args) or 7)

    code = run_newworld.main([
        "--media", str(tmp_path / "media.iso"), "--runs", "4",
        "--ab-env", "NS_JIT_PROFILE", "--ab-kind", "observer",
        *OBSERVER_LEASE_ARGS,
    ])

    assert code == 7
    args = captured[0]
    assert run_newworld.ab_env_arm_values(args) == {
        "off": run_newworld.UNSET_ENV_VALUE,
        "on": "1",
    }
    assert run_newworld.ab_arm_overlays(["COMMON=1"], args.ab_env,
                                        run_newworld.UNSET_ENV_VALUE) == ["COMMON=1"]
    contract = run_newworld.OBSERVER_MEASUREMENTS[args.ab_env]["sampling_contract"]
    assert set(contract) == {"generated", "dispatch", "fallback", "compile"}
    assert "two host-clock reads" in contract["dispatch"]


def test_observer_mode_rejects_unknown_or_ambient_observers(tmp_path, monkeypatch):
    for name in run_newworld.TIMING_OBSERVER_GATES:
        monkeypatch.delenv(name, raising=False)
    with pytest.raises(SystemExit) as unknown:
        run_newworld.main([
            "--media", str(tmp_path / "media.iso"), "--runs", "4",
            "--ab-env", "NS_UNKNOWN_PROFILE", "--ab-kind", "observer",
            *OBSERVER_LEASE_ARGS,
        ])
    assert unknown.value.code == 2

    monkeypatch.setenv("NS_JIT_INVALIDATION_PROFILE", "1")
    with pytest.raises(SystemExit) as ambient:
        run_newworld.main([
            "--media", str(tmp_path / "media.iso"), "--runs", "4",
            "--ab-env", "NS_JIT_PROFILE", "--ab-kind", "observer",
            *OBSERVER_LEASE_ARGS,
        ])
    assert ambient.value.code == 2


def test_observer_mode_pins_true_off_and_target_on_values(tmp_path, monkeypatch):
    for name in run_newworld.TIMING_OBSERVER_GATES:
        monkeypatch.delenv(name, raising=False)
    for values in (("0", "1"), (run_newworld.UNSET_ENV_VALUE, "/tmp/profile")):
        with pytest.raises(SystemExit) as exc:
            run_newworld.main([
                "--media", str(tmp_path / "media.iso"), "--runs", "4",
                "--ab-env", "NS_JIT_PROFILE", "--ab-kind", "observer",
                "--ab-off-value", values[0], "--ab-on-value", values[1],
                *OBSERVER_LEASE_ARGS,
            ])
        assert exc.value.code == 2


def test_observer_aa_accepts_two_explicit_unset_arms(tmp_path, monkeypatch):
    for name in run_newworld.TIMING_OBSERVER_GATES:
        monkeypatch.delenv(name, raising=False)
    captured: list[argparse.Namespace] = []
    monkeypatch.setattr(run_newworld, "run_ab", lambda args: captured.append(args) or 7)

    code = run_newworld.main([
        "--media", str(tmp_path / "media.iso"), "--runs", "4",
        "--ab-env", "NS_JIT_PROFILE", "--ab-kind", "observer",
        "--ab-off-value", run_newworld.UNSET_ENV_VALUE,
        "--ab-on-value", run_newworld.UNSET_ENV_VALUE,
        "--aa-calibration",
        *OBSERVER_LEASE_ARGS,
    ])

    assert code == 7
    assert captured[0].aa_calibration is True


def test_observer_mode_requires_host_exclusive_qualification(tmp_path, monkeypatch):
    for name in run_newworld.TIMING_OBSERVER_GATES:
        monkeypatch.delenv(name, raising=False)
    with pytest.raises(SystemExit) as exc:
        run_newworld.main([
            "--media", str(tmp_path / "media.iso"), "--runs", "4",
            "--ab-env", "NS_JIT_PROFILE", "--ab-kind", "observer",
        ])
    assert exc.value.code == 2


def test_observer_campaign_accepts_busy_host_without_fixed_cpu_ceiling(
        tmp_path, monkeypatch):
    for name in run_newworld.TIMING_OBSERVER_GATES:
        monkeypatch.delenv(name, raising=False)
    captured: list[argparse.Namespace] = []
    monkeypatch.setattr(
        run_newworld, "run_observer_campaign",
        lambda args: captured.append(args) or 7,
    )

    code = run_newworld.main([
        "--media", str(tmp_path / "media.iso"), "--runs", "4",
        "--ab-env", "NS_JIT_PROFILE", "--ab-kind", "observer",
        "--observer-campaign", *OBSERVER_LEASE_ARGS,
        "--host-max-other-cpu", "1000",
    ])

    assert code == 7
    assert captured[0].host_max_other_cpu == 1000


def test_main_accepts_preference_ab_as_an_alternative_to_env(tmp_path, monkeypatch):
    captured: list[argparse.Namespace] = []
    monkeypatch.setattr(
        run_newworld, "run_ab",
        lambda args: captured.append(args) or 7,
    )
    code = run_newworld.main([
        "--media", str(tmp_path / "media.iso"), "--runs", "3",
        "--ab-pref", "fastappletalk", "--ab-kind", "timing",
    ])
    assert code == 7
    assert captured[0].ab_env is None
    assert captured[0].ab_pref == "fastappletalk"


def test_main_accepts_exact_values_for_multimode_env_ab(tmp_path, monkeypatch):
    captured: list[argparse.Namespace] = []
    monkeypatch.setattr(run_newworld, "run_ab", lambda args: captured.append(args) or 7)

    code = run_newworld.main([
        "--media", str(tmp_path / "media.iso"), "--runs", "3",
        "--ab-env", "NS_JIT_INVALIDATION_INDEXED",
        "--ab-off-value", "0", "--ab-on-value", "2",
        "--ab-kind", "timing",
    ])

    assert code == 7
    assert run_newworld.ab_env_arm_values(captured[0]) == {"off": "0", "on": "2"}


def test_main_accepts_explicit_identical_values_only_for_timing_aa(tmp_path, monkeypatch):
    captured: list[argparse.Namespace] = []
    monkeypatch.setattr(run_newworld, "run_ab", lambda args: captured.append(args) or 7)

    code = run_newworld.main([
        "--media", str(tmp_path / "media.iso"), "--runs", "3",
        "--ab-env", "NS_JIT_INVALIDATION_INDEXED",
        "--ab-off-value", "0", "--ab-on-value", "0",
        "--ab-kind", "timing", "--aa-calibration",
    ])

    assert code == 7
    assert captured[0].aa_calibration is True
    assert run_newworld.ab_env_arm_values(captured[0]) == {"off": "0", "on": "0"}


@pytest.mark.parametrize("extra", [
    ["--ab-on-value", "2"],
    ["--ab-env", GATE, "--ab-off-value", "2", "--ab-on-value", "2"],
])
def test_main_rejects_unbound_or_identical_exact_ab_values(tmp_path, extra):
    with pytest.raises(SystemExit) as exc:
        run_newworld.main([
            "--media", str(tmp_path / "media.iso"), "--runs", "3",
            "--ab-kind", "timing", *extra,
        ])
    assert exc.value.code == 2


@pytest.mark.parametrize("extra", [
    ["--ab-env", GATE, "--ab-off-value", "0", "--ab-on-value", "1",
     "--aa-calibration"],
    ["--ab-env", GATE, "--ab-off-value", "0", "--ab-on-value", "0",
     "--ab-kind", "control", "--runs", "1", "--aa-calibration"],
    ["--ab-env", GATE, "--aa-calibration"],
])
def test_main_rejects_nonidentical_nontiming_or_implicit_aa(tmp_path, extra):
    argv = ["--media", str(tmp_path / "media.iso"), "--runs", "3",
            "--ab-kind", "timing"]
    if "--ab-kind" in extra:
        argv = ["--media", str(tmp_path / "media.iso")]
    with pytest.raises(SystemExit) as exc:
        run_newworld.main([*argv, *extra])
    assert exc.value.code == 2


def test_adjacent_pair_summary_preserves_direction_and_reports_aa_noise():
    schedule = run_newworld.ab_schedule(3, "timing")
    results = [
        {"host_seconds": {"launch_to_ready": value}}
        for value in (10.0, 11.0, 12.0, 10.0, 9.0, 9.0)
    ]

    summary = run_newworld.summarize_adjacent_launch_pairs(schedule, results)

    assert summary["pairs"][0] == {
        "runs": [1, 2],
        "schedule_labels": ["off", "on"],
        "launch_to_ready_seconds": [10.0, 11.0],
        "second_minus_first_seconds": 1.0,
        "absolute_difference_seconds": 1.0,
        "absolute_difference_percent_of_pair_mean": 9.524,
    }
    assert summary["pairs"][1]["second_minus_first_seconds"] == -2.0
    assert summary["median_absolute_difference_percent"] == 9.524
    assert summary["max_absolute_difference_percent"] == 18.182
    assert "not a treatment effect" in summary["interpretation"]


def test_treatment_pair_summary_normalizes_reversed_schedule_order():
    schedule = run_newworld.ab_schedule(3, "timing")
    results = [
        {"host_seconds": {"launch_to_ready": value}}
        for value in (10.0, 9.0, 8.0, 10.0, 9.5, 9.6)
    ]

    summary = run_newworld.summarize_treatment_launch_pairs(schedule, results)

    assert summary["pairs"][0] == {
        "runs": [1, 2],
        "schedule_labels": ["off", "on"],
        "launch_to_ready_seconds": [10.0, 9.0],
        "control_seconds": 10.0,
        "treatment_seconds": 9.0,
        "treatment_minus_control_seconds": -1.0,
        "treatment_minus_control_percent_of_pair_mean": -10.526,
        "treatment_faster": True,
    }
    assert summary["pairs"][1]["schedule_labels"] == ["on", "off"]
    assert summary["pairs"][1]["treatment_minus_control_seconds"] == -2.0
    assert summary["pairs"][2]["treatment_faster"] is False
    assert summary["median_treatment_minus_control_percent"] == -10.526
    assert summary["all_pairs_treatment_faster"] is False
    assert "negative percentages" in summary["interpretation"]


def test_observer_pair_summary_uses_observer_free_denominator():
    schedule = run_newworld.ab_schedule(4, "observer")
    results = [
        {"host_seconds": {"launch_to_ready": value}}
        for value in (10.0, 12.0, 12.0, 10.0, 12.0, 10.0, 10.0, 12.0)
    ]

    summary = run_newworld.summarize_observer_launch_pairs(schedule, results)

    assert summary["pairs"][0]["overhead_percent_of_observer_free"] == 20.0
    assert summary["pairs"][1]["schedule_labels"] == ["on", "off"]
    assert summary["pairs"][1]["overhead_percent_of_observer_free"] == 20.0
    assert summary["median_overhead_percent"] == 20.0
    assert summary["all_pairs_observer_slower"] is True
    assert "not a product treatment claim" in summary["interpretation"]


def test_observer_pair_schedule_cancels_linear_order_drift():
    schedule = run_newworld.ab_schedule(4, "observer")
    # No observer effect; only a one-second secular increase per run.
    results = [{"host_seconds": {"launch_to_ready": 10.0 + index}}
               for index in range(8)]
    summary = run_newworld.summarize_observer_launch_pairs(schedule, results)
    assert [pair["observer_minus_free_seconds"] for pair in summary["pairs"]] == [1.0, -1.0, -1.0, 1.0]
    assert summary["median_overhead_percent"] == 0.0


def test_host_load_pairs_measure_busy_launch_windows_without_requiring_idle():
    schedule = ("off", "on", "on", "off")
    loads = ((180.0, 220.0), (190.0, 230.0),
             (400.0, 440.0), (410.0, 450.0))
    results = []
    for values in loads:
        results.append({
            "started_at": "2026-08-12T00:00:00+00:00",
            "host_seconds": {
                "preflight_media_to_launch": 1.0,
                "launch_to_ready": 5.0,
            },
            "host_exclusive": {"runtime_samples": [
                {"at": "2026-08-12T00:00:02+00:00",
                 "other_cpu_percent": values[0]},
                {"at": "2026-08-12T00:00:03+00:00",
                 "other_cpu_percent": values[1]},
            ]},
        })

    summary = run_newworld.summarize_launch_window_host_load_pairs(schedule, results)

    assert summary["pairs"][0]["launch_window_load"][0][
        "median_other_cpu_percent"] == 200.0
    assert summary["pairs"][0]["absolute_median_difference_cpu_points"] == 10.0
    assert summary["pairs"][1]["absolute_median_difference_cpu_points"] == 10.0
    assert summary["max_absolute_median_difference_cpu_points"] == 10.0


def test_observer_campaign_binds_calibration_and_ab_to_one_binary(tmp_path, monkeypatch):
    binary = tmp_path / "SheepShaver"
    binary.write_bytes(b"immutable binary")
    media = tmp_path / "media.iso"
    media.write_bytes(b"media")
    args = _args(tmp_path, media, kind="observer")
    args.ab_env = "NS_JIT_PROFILE"
    args.binary = binary
    args.observer_campaign = True
    monkeypatch.setattr(run_newworld.runner, "binary_freshness_error", lambda _path: None)

    calls: list[tuple[bool, Path, Path]] = []

    def fake_run_ab(child):
        calls.append((child.aa_calibration, child.artifact_dir, child.binary))
        child.artifact_dir.mkdir(parents=True)
        payload = {
            "verdict": "PASS",
            "binary_identity": {"size": 16, "sha256": "same"},
            "baseline_contract_sha256": "contract",
            "normalized_scenario_components": {"media": {"sha256": "same"}},
            "aa_calibration": {
                "median_absolute_difference_percent": 1.0,
                "max_absolute_difference_percent": 2.0,
            },
            "observer_perturbation": {"median_overhead_percent": 2.0},
            "host_load_pairs": {
                "max_absolute_median_difference_cpu_points":
                    10.0 if child.aa_calibration else 8.0,
            },
            "observer": {"sampling_contract": {"generated": "each"}},
        }
        run_newworld.write_result(child.artifact_dir, payload)
        return 0

    monkeypatch.setattr(run_newworld, "run_ab", fake_run_ab)
    assert run_newworld.run_observer_campaign(args) == 0
    assert calls == [
        (True, args.artifact_dir / "aa", binary),
        (False, args.artifact_dir / "ab", binary),
    ]
    summary = json.loads((args.artifact_dir / "timing.json").read_text())
    assert summary["same_binary"] is True
    assert summary["same_baseline_contract"] is True
    assert summary["same_measured_scenario"] is True
    assert summary["complete_measurements"] is True
    assert summary["calibration_resolves_floor"] is True
    assert summary["host_load_comparable"] is True
    # Only the released outer lease may promote this raw bound result.
    assert summary["observer_perturbation_claim"] is False


def test_observer_campaign_rejects_stale_binary_before_any_batch(tmp_path, monkeypatch):
    args = _args(tmp_path, tmp_path / "media.iso", kind="observer")
    args.ab_env = "NS_JIT_PROFILE"
    args.observer_campaign = True
    monkeypatch.setattr(
        run_newworld.runner, "binary_freshness_error",
        lambda _path: "binary is stale",
    )
    monkeypatch.setattr(
        run_newworld, "run_ab",
        lambda _args: pytest.fail("stale campaign must not launch a batch"),
    )
    assert run_newworld.run_observer_campaign(args) == 4
    summary = json.loads((args.artifact_dir / "timing.json").read_text())
    assert summary["verdict"] == "INCONCLUSIVE"
    assert summary["observer_perturbation_claim"] is False


def test_observer_campaign_rejects_ab_load_less_matched_than_aa(
        tmp_path, monkeypatch):
    binary = tmp_path / "SheepShaver"
    binary.write_bytes(b"immutable binary")
    args = _args(tmp_path, tmp_path / "media.iso", kind="observer")
    args.ab_env = "NS_JIT_PROFILE"
    args.binary = binary
    args.observer_campaign = True
    monkeypatch.setattr(run_newworld.runner, "binary_freshness_error", lambda _path: None)

    def fake_run_ab(child):
        child.artifact_dir.mkdir(parents=True)
        payload = {
            "verdict": "PASS",
            "binary_identity": {"size": 16, "sha256": "same"},
            "baseline_contract_sha256": "contract",
            "normalized_scenario_components": {"media": "same"},
            "aa_calibration": {"max_absolute_difference_percent": 2.0},
            "observer_perturbation": {"pairs": [1]},
            "host_load_pairs": {
                "max_absolute_median_difference_cpu_points":
                    5.0 if child.aa_calibration else 5.001,
            },
            "observer": {"sampling_contract": {"generated": "each"}},
        }
        run_newworld.write_result(child.artifact_dir, payload)
        return 0

    monkeypatch.setattr(run_newworld, "run_ab", fake_run_ab)
    assert run_newworld.run_observer_campaign(args) == 4
    summary = json.loads((args.artifact_dir / "timing.json").read_text())
    assert summary["calibration_resolves_floor"] is True
    assert summary["host_load_comparable"] is False
    assert summary["observer_perturbation_claim"] is False


def test_observer_campaign_rejects_same_contract_with_changed_scenario(tmp_path, monkeypatch):
    binary = tmp_path / "SheepShaver"
    binary.write_bytes(b"immutable binary")
    args = _args(tmp_path, tmp_path / "media.iso", kind="observer")
    args.ab_env = "NS_JIT_PROFILE"
    args.binary = binary
    args.observer_campaign = True
    monkeypatch.setattr(run_newworld.runner, "binary_freshness_error", lambda _path: None)

    def fake_run_ab(child):
        child.artifact_dir.mkdir(parents=True)
        scenario = "first" if child.aa_calibration else "changed"
        payload = {
            "verdict": "PASS",
            "binary_identity": {"size": 16, "sha256": "same"},
            "baseline_contract_sha256": "same-contract",
            "normalized_scenario_components": {"media": {"sha256": scenario}},
            "aa_calibration": {
                "pairs": [1], "max_absolute_difference_percent": 1.0,
            },
            "observer_perturbation": {"pairs": [1]},
            "host_load_pairs": {
                "max_absolute_median_difference_cpu_points": 2.0,
            },
            "observer": {"sampling_contract": {"generated": "each"}},
        }
        run_newworld.write_result(child.artifact_dir, payload)
        return 0

    monkeypatch.setattr(run_newworld, "run_ab", fake_run_ab)
    assert run_newworld.run_observer_campaign(args) == 4
    summary = json.loads((args.artifact_dir / "timing.json").read_text())
    assert summary["same_baseline_contract"] is True
    assert summary["same_measured_scenario"] is False
    assert summary["verdict"] == "INCONCLUSIVE"


def test_observer_campaign_rejects_missing_statistics(tmp_path, monkeypatch):
    binary = tmp_path / "SheepShaver"
    binary.write_bytes(b"immutable binary")
    args = _args(tmp_path, tmp_path / "media.iso", kind="observer")
    args.ab_env = "NS_JIT_PROFILE"
    args.binary = binary
    args.observer_campaign = True
    monkeypatch.setattr(run_newworld.runner, "binary_freshness_error", lambda _path: None)

    def fake_run_ab(child):
        child.artifact_dir.mkdir(parents=True)
        run_newworld.write_result(child.artifact_dir, {
            "verdict": "PASS",
            "binary_identity": {"size": 16, "sha256": "same"},
            "baseline_contract_sha256": "contract",
            "normalized_scenario_components": {"media": "same"},
        })
        return 0

    monkeypatch.setattr(run_newworld, "run_ab", fake_run_ab)
    assert run_newworld.run_observer_campaign(args) == 4
    summary = json.loads((args.artifact_dir / "timing.json").read_text())
    assert summary["calibration_resolves_floor"] is False
    assert summary["comparison_artifact"] is None


def test_observer_campaign_stops_before_ab_when_calibration_exceeds_floor(
        tmp_path, monkeypatch):
    binary = tmp_path / "SheepShaver"
    binary.write_bytes(b"immutable binary")
    args = _args(tmp_path, tmp_path / "media.iso", kind="observer")
    args.ab_env = "NS_JIT_PROFILE"
    args.binary = binary
    args.observer_campaign = True
    monkeypatch.setattr(run_newworld.runner, "binary_freshness_error", lambda _path: None)
    calls: list[bool] = []

    def fake_run_ab(child):
        calls.append(child.aa_calibration)
        child.artifact_dir.mkdir(parents=True)
        run_newworld.write_result(child.artifact_dir, {
            "verdict": "PASS",
            "aa_calibration": {"max_absolute_difference_percent": 5.001},
        })
        return 0

    monkeypatch.setattr(run_newworld, "run_ab", fake_run_ab)
    assert run_newworld.run_observer_campaign(args) == 4
    assert calls == [True]
    summary = json.loads((args.artifact_dir / "timing.json").read_text())
    assert summary["verdict"] == "INCONCLUSIVE"
    assert summary["calibration_floor_percent"] == 5.0
    assert summary["calibration_resolves_floor"] is False
    assert summary["observer_perturbation_claim"] is False
    assert summary["comparison_artifact"] is None


def test_aa_runner_records_calibration_without_treatment_claim(tmp_path, monkeypatch):
    binary = tmp_path / "SheepShaver"
    binary.write_bytes(b"one immutable emulator")
    media = tmp_path / "media.iso"
    media.write_bytes(b"media")
    args = _args(tmp_path, media)
    args.artifact_dir = Path("relative-aa-artifacts")
    args.binary = binary
    args.aa_calibration = True
    args.ab_off_value = args.ab_on_value = "0"
    identity = run_newworld.file_sha256(binary)
    scenario = _scenario("off")
    manifest = tmp_path / "baseline-manifest.json"
    manifest.write_text("{}")

    def resolve(_profile, _media, overlays, **_kwargs):
        assert overlays[-1] == f"{GATE}=0"
        return scenario, binary, _resolved(binary, "off")

    monkeypatch.setattr(run_newworld, "scenario_and_binary_for", resolve)
    monkeypatch.setattr(
        run_newworld, "prepare_baseline_manifest",
        lambda *args, **kwargs: (
            manifest, {"baseline": {"id": "test-baseline"}, "contract_sha256": "contract"},
        ),
    )
    ready_values = iter((10.0, 11.0, 12.0, 10.0, 9.0, 9.0))
    monkeypatch.chdir(tmp_path)

    def fake_run(command, **_kwargs):
        artifact_arg = Path(command[command.index("--artifact-dir") + 1])
        # subprocess.run(cwd=HERE) is the production child coordinate. Before
        # canonicalization this writes outside the parent's relative run_dir.
        artifact_dir = (artifact_arg if artifact_arg.is_absolute()
                        else run_newworld.HERE / artifact_arg)
        artifact_dir.mkdir(parents=True)
        result = _timing("off", next(ready_values), identity)
        result["scenario"] = scenario
        (artifact_dir / "timing.json").write_text(json.dumps(result))
        return subprocess.CompletedProcess(command, 0)

    monkeypatch.setattr(run_newworld.subprocess, "run", fake_run)

    assert run_newworld.run_ab(args) == 0
    summary = json.loads((tmp_path / args.artifact_dir / "timing.json").read_text())
    assert summary["comparison_kind"] == "aa_calibration"
    assert summary["timing_claim"] is False
    assert summary["performance_claim"] is False
    assert summary["treatment_claim"] is False
    assert summary["gate"] == {"kind": "env", "name": GATE, "off": "0", "on": "0"}
    assert all(Path(path).is_absolute()
               for path in summary["arms"]["off"]["artifacts"] +
               summary["arms"]["on"]["artifacts"])
    assert summary["aa_calibration"]["median_absolute_difference_percent"] == 9.524
    assert "no treatment claim" in summary["reason"]

def test_timing_mode_rejects_observer_gate_names_even_when_disabled(tmp_path, monkeypatch):
    for name in run_newworld.TIMING_OBSERVER_GATES:
        monkeypatch.delenv(name, raising=False)
    with pytest.raises(SystemExit) as exc:
        run_newworld.main([
            "--media", str(tmp_path / "media.iso"), "--runs", "3",
            "--ab-env", GATE, "--ab-kind", "timing",
            "--env", "NS_JIT_PROFILE=0",
        ])
    assert exc.value.code == 2


def test_ab_runner_summarizes_each_timing_arm_from_exact_scenarios(tmp_path, monkeypatch):
    binary = tmp_path / "SheepShaver"
    binary.write_bytes(b"one immutable emulator")
    media = tmp_path / "media.iso"
    media.write_bytes(b"media")
    args = _args(tmp_path, media)
    args.binary = binary
    identity = run_newworld.file_sha256(binary)
    commands: list[list[str]] = []
    ready_values = {"off": iter((10.0, 12.0, 11.0)),
                    "on": iter((8.0, 9.0, 7.0))}

    manifest = _install_ab_identity_mocks(monkeypatch, tmp_path, binary)

    def fake_run(command, **_kwargs):
        commands.append(command)
        artifact_dir = Path(command[command.index("--artifact-dir") + 1])
        arm = command[command.index("--arm-label") + 1]
        artifact_dir.mkdir(parents=True)
        (artifact_dir / "timing.json").write_text(json.dumps(
            _timing(arm, next(ready_values[arm]), identity)
        ))
        return subprocess.CompletedProcess(command, 0)

    monkeypatch.setattr(run_newworld.subprocess, "run", fake_run)

    assert run_newworld.run_ab(args) == 0
    summary = json.loads((args.artifact_dir / "timing.json").read_text())
    assert summary["ab_kind"] == "timing"
    assert summary["timing_claim"] is True
    assert summary["expected_scenarios"] == {"off": _scenario("off"), "on": _scenario("on")}
    assert summary["schedule"] == ["off", "on", "on", "off", "off", "on"]
    assert summary["binary_identity"]["sha256"] == identity["sha256"]
    assert summary["baseline_manifest"] == str(manifest)
    assert summary["baseline_qualification"] == "non_qualifying"
    assert summary["baseline_deviations"]["named_gate"]["name"] == GATE
    assert summary["arms"]["off"]["timings"]["host_launch_to_ready"] == {
        "median": 11.0, "mad": 1.0, "min": 10.0, "max": 12.0,
    }
    assert summary["arms"]["on"]["timings"]["host_launch_to_ready"] == {
        "median": 8.0, "mad": 1.0, "min": 7.0, "max": 9.0,
    }
    assert summary["treatment_comparison"]["median_treatment_minus_control_percent"] == -28.571
    assert summary["treatment_comparison"]["all_pairs_treatment_faster"] is True
    assert summary["treatment_comparison"]["pairs"][1]["schedule_labels"] == ["on", "off"]
    assert [command[command.index("--arm-label") + 1] for command in commands] == summary["schedule"]
    assert all(command[command.index("--measurement-kind") + 1] == "timing"
               for command in commands)
    assert all(command[command.index("--baseline-manifest") + 1] == str(manifest)
               for command in commands)
    assert all(command[command.index("--binary") + 1] == str(binary)
               for command in commands)


def test_ab_runner_launches_and_records_exact_multimode_values(tmp_path, monkeypatch):
    binary = tmp_path / "SheepShaver"
    binary.write_bytes(b"one immutable emulator")
    media = tmp_path / "media.iso"
    media.write_bytes(b"media")
    args = _args(tmp_path, media, kind="control")
    args.binary = binary
    args.ab_off_value = "0"
    args.ab_on_value = "2"
    identity = run_newworld.file_sha256(binary)
    commands: list[list[str]] = []

    def resolve(_profile, _media, overlays, **_kwargs):
        value = overlays[-1].partition("=")[2]
        arm = "on" if value == "2" else "off"
        return _scenario(arm), binary, _resolved(binary, arm).replace(f"{GATE}=1", f"{GATE}=2")

    manifest = tmp_path / "baseline-manifest.json"
    manifest.write_text("{}")
    monkeypatch.setattr(run_newworld, "scenario_and_binary_for", resolve)
    monkeypatch.setattr(
        run_newworld, "prepare_baseline_manifest",
        lambda *args, **kwargs: (
            manifest, {"baseline": {"id": "test-baseline"}, "contract_sha256": "contract"},
        ),
    )

    def fake_run(command, **_kwargs):
        commands.append(command)
        artifact_dir = Path(command[command.index("--artifact-dir") + 1])
        arm = command[command.index("--arm-label") + 1]
        artifact_dir.mkdir(parents=True)
        (artifact_dir / "timing.json").write_text(json.dumps(_timing(arm, 10.0, identity)))
        return subprocess.CompletedProcess(command, 0)

    monkeypatch.setattr(run_newworld.subprocess, "run", fake_run)
    assert run_newworld.run_ab(args) == 0
    summary = json.loads((args.artifact_dir / "timing.json").read_text())
    assert summary["gate"] == {
        "kind": "env", "name": GATE, "off": "0", "on": "2",
    }
    launched = [
        next(value for value in command if value.startswith(f"{GATE}="))
        for command in commands
    ]
    assert launched == [f"{GATE}=0", f"{GATE}=2"]


def test_observer_runner_records_liveness_cost_and_no_treatment_claim(tmp_path, monkeypatch):
    binary = tmp_path / "SheepShaver"
    binary.write_bytes(b"one immutable emulator")
    media = tmp_path / "media.iso"
    media.write_bytes(b"media")
    args = _args(tmp_path, media, kind="observer")
    args.binary = binary
    args.ab_env = "NS_JIT_PROFILE"
    evidence = tmp_path / "host-exclusive.json"
    evidence.write_text(json.dumps({
        "admitted_at": "now", "foreign_emulators": [],
        "sustained_other_cpu": False,
    }))
    monkeypatch.setenv("NS_HOST_EXCLUSIVE_EVIDENCE", str(evidence))
    identity = run_newworld.file_sha256(binary)
    commands: list[list[str]] = []
    ready_values = {"off": iter((10.0, 10.0, 10.0, 10.0)),
                    "on": iter((12.0, 12.0, 12.0, 12.0))}
    manifest = tmp_path / "baseline-manifest.json"
    manifest.write_text("{}")

    def resolve(_profile, _media, overlays, **_kwargs):
        arm = "on" if "NS_JIT_PROFILE=1" in overlays else "off"
        resolved_env = " ".join(overlays)
        return (
            _scenario(arm), binary,
            f"profile=newworld-e2e\nprefs=prefs/newworld\nbinary={binary}\n"
            f"env={resolved_env}\n",
        )

    monkeypatch.setattr(run_newworld, "scenario_and_binary_for", resolve)
    monkeypatch.setattr(
        run_newworld, "prepare_baseline_manifest",
        lambda *args, **kwargs: (
            manifest, {"baseline": {"id": "test-baseline"}, "contract_sha256": "contract"},
        ),
    )

    def fake_run(command, **_kwargs):
        commands.append(command)
        artifact_dir = Path(command[command.index("--artifact-dir") + 1])
        arm = command[command.index("--arm-label") + 1]
        artifact_dir.mkdir(parents=True)
        result = _timing(arm, next(ready_values[arm]), identity)
        result["telemetry"]["jit_profile"] = (
            ["[JIT-RUN-PROFILE] guest_mips=1"] if arm == "on" else []
        )
        (artifact_dir / "timing.json").write_text(json.dumps(result))
        return subprocess.CompletedProcess(command, 0)

    monkeypatch.setattr(run_newworld.subprocess, "run", fake_run)

    assert run_newworld.run_ab(args) == 0
    summary = json.loads((args.artifact_dir / "timing.json").read_text())
    assert summary["comparison_kind"] == "observer_perturbation"
    assert summary["observer_perturbation_claim"] is False
    assert summary["timing_claim"] is False
    assert summary["performance_claim"] is False
    assert summary["treatment_claim"] is False
    assert set(summary["observer"]["sampling_contract"]) == {
        "generated", "dispatch", "fallback", "compile",
    }
    assert summary["observer"]["liveness_rows_per_run"] == {
        "off": [0, 0, 0, 0], "on": [1, 1, 1, 1],
    }
    assert summary["observer"]["dropped_records_per_run"] == {
        "off": [0, 0, 0, 0], "on": [0, 0, 0, 0],
    }
    assert summary["observer_perturbation"]["median_overhead_percent"] == 20.0
    off_commands = [command for command in commands
                    if command[command.index("--arm-label") + 1] == "off"]
    assert all(not any(value.startswith("NS_JIT_PROFILE=") for value in command)
               for command in off_commands)


def test_observer_liveness_rejects_silent_on_arm(tmp_path):
    args = _args(tmp_path, tmp_path / "media.iso", kind="observer")
    args.ab_env = "NS_JIT_PROFILE"
    silent = {"telemetry": {"jit_profile": []}}
    with pytest.raises(ValueError, match="observer-on arm did not emit"):
        run_newworld.summarize_observer_liveness(
            args, {"off": [silent] * 4, "on": [silent] * 4}
        )


def test_observer_liveness_rejects_named_rows_in_free_arm(tmp_path):
    args = _args(tmp_path, tmp_path / "media.iso", kind="observer")
    args.ab_env = "NS_JIT_PROFILE"
    silent = {"telemetry": {"jit_profile": []}}
    live = {"telemetry": {"jit_profile": ["[JIT-RUN-PROFILE] guest_mips=1"]}}
    with pytest.raises(ValueError, match="observer-free arm emitted"):
        run_newworld.summarize_observer_liveness(
            args, {"off": [silent, live, silent, silent], "on": [live] * 4}
        )


def test_observer_aa_requires_both_nominal_arms_to_remain_silent(tmp_path):
    args = _args(tmp_path, tmp_path / "media.iso", kind="observer")
    args.ab_env = "NS_JIT_PROFILE"
    args.aa_calibration = True
    args.ab_off_value = run_newworld.UNSET_ENV_VALUE
    args.ab_on_value = run_newworld.UNSET_ENV_VALUE
    silent = {"telemetry": {"jit_profile": []}}
    live = {"telemetry": {"jit_profile": ["[JIT-RUN-PROFILE] guest_mips=1"]}}

    summary = run_newworld.summarize_observer_liveness(
        args, {"off": [silent] * 4, "on": [silent] * 4}
    )
    assert summary["liveness_rows_per_run"] == {
        "off": [0, 0, 0, 0], "on": [0, 0, 0, 0],
    }
    with pytest.raises(ValueError, match="observer-free A/A arm emitted"):
        run_newworld.summarize_observer_liveness(
            args, {"off": [silent] * 4, "on": [silent, live, silent, silent]}
        )


def test_observer_liveness_rejects_profile_slot_saturation(tmp_path):
    args = _args(tmp_path, tmp_path / "media.iso", kind="observer")
    args.ab_env = "NS_JIT_PROFILE"
    silent = {"telemetry": {"jit_profile": [], "jit_profile_overflow": []}}
    live = {"telemetry": {
        "jit_profile": ["[JIT-RUN-PROFILE] guest_mips=1"],
        "jit_profile_overflow": [],
    }}
    overflowed = {"telemetry": {
        "jit_profile": ["[JIT-RUN-PROFILE] guest_mips=1"],
        "jit_profile_overflow": ["  [WARN: slot table full (262144) — some blocks dropped]"],
    }}

    with pytest.raises(ValueError, match="slot table saturated"):
        run_newworld.summarize_observer_liveness(
            args,
            {"off": [silent] * 4, "on": [live, overflowed, live, live]},
        )


def test_control_mode_is_one_by_one_and_never_claims_timing(tmp_path, monkeypatch):
    binary = tmp_path / "SheepShaver"
    binary.write_bytes(b"one immutable emulator")
    media = tmp_path / "media.iso"
    media.write_bytes(b"media")
    args = _args(tmp_path, media, kind="control")
    args.binary = binary
    args.env.append("NS_JIT_INVALIDATION_PROFILE=1")
    identity = run_newworld.file_sha256(binary)
    commands: list[list[str]] = []
    _install_ab_identity_mocks(monkeypatch, tmp_path, binary)

    def fake_run(command, **_kwargs):
        commands.append(command)
        artifact_dir = Path(command[command.index("--artifact-dir") + 1])
        arm = command[command.index("--arm-label") + 1]
        artifact_dir.mkdir(parents=True)
        (artifact_dir / "timing.json").write_text(json.dumps(_timing(arm, 10.0, identity)))
        return subprocess.CompletedProcess(command, 0)

    monkeypatch.setattr(run_newworld.subprocess, "run", fake_run)
    assert run_newworld.run_ab(args) == 0
    summary = json.loads((args.artifact_dir / "timing.json").read_text())
    assert summary["schedule"] == ["off", "on"]
    assert summary["timing_claim"] is False
    assert "timings" not in summary["arms"]["off"]
    assert "no timing claim" in summary["reason"]
    assert all(command[command.index("--measurement-kind") + 1] == "control"
               for command in commands)


def test_ab_runner_stops_inconclusive_on_exact_scenario_mismatch(tmp_path, monkeypatch):
    binary = tmp_path / "SheepShaver"
    binary.write_bytes(b"expected emulator")
    media = tmp_path / "media.iso"
    media.write_bytes(b"media")
    args = _args(tmp_path, media)
    args.binary = binary
    identity = run_newworld.file_sha256(binary)
    calls = 0
    _install_ab_identity_mocks(monkeypatch, tmp_path, binary)

    def fake_run(command, **_kwargs):
        nonlocal calls
        calls += 1
        artifact_dir = Path(command[command.index("--artifact-dir") + 1])
        arm = command[command.index("--arm-label") + 1]
        result = _timing(arm, 10.0, identity)
        result["scenario"] = {**_scenario(arm), "prefs_sha256": "changed"}
        artifact_dir.mkdir(parents=True)
        (artifact_dir / "timing.json").write_text(json.dumps(result))
        return subprocess.CompletedProcess(command, 0)

    monkeypatch.setattr(run_newworld.subprocess, "run", fake_run)
    assert run_newworld.run_ab(args) == 4
    assert calls == 1
    summary = json.loads((args.artifact_dir / "timing.json").read_text())
    assert "exact preflight identity" in summary["reason"]


def test_ab_runner_stops_after_irrecoverable_foreign_emulator_contamination(
        tmp_path, monkeypatch):
    binary = tmp_path / "SheepShaver"
    binary.write_bytes(b"expected emulator")
    media = tmp_path / "media.iso"
    media.write_bytes(b"media")
    args = _args(tmp_path, media, kind="observer")
    args.ab_env = "NS_JIT_PROFILE"
    args.binary = binary
    identity = run_newworld.file_sha256(binary)
    calls = 0
    _install_ab_identity_mocks(monkeypatch, tmp_path, binary)

    def fake_run(command, **_kwargs):
        nonlocal calls
        calls += 1
        artifact_dir = Path(command[command.index("--artifact-dir") + 1])
        arm = command[command.index("--arm-label") + 1]
        result = _timing(arm, 10.0, identity)
        result["host_exclusive"]["foreign_emulators"] = [
            {"pid": 42, "command": "/other/SheepShaver"},
        ]
        artifact_dir.mkdir(parents=True)
        (artifact_dir / "timing.json").write_text(json.dumps(result))
        return subprocess.CompletedProcess(command, 4)

    monkeypatch.setattr(run_newworld.subprocess, "run", fake_run)
    assert run_newworld.run_ab(args) == 4
    assert calls == 1
    summary = json.loads((args.artifact_dir / "timing.json").read_text())
    assert "foreign emulator" in summary["reason"]


def test_host_exclusive_lease_is_inherited_and_released(tmp_path, monkeypatch, virtual_time):
    virtual_time(session)
    monkeypatch.setattr(run_newworld, "_host_processes", lambda: {})
    monkeypatch.setattr(run_newworld, "_thermal_snapshot", lambda: "thermal-ok")
    monkeypatch.delenv("NS_HOST_EXCLUSIVE_TOKEN", raising=False)
    monkeypatch.delenv("NS_HOST_EXCLUSIVE_EVIDENCE", raising=False)
    monkeypatch.delenv("NS_HOST_EXCLUSIVE_ROOT", raising=False)
    root = tmp_path / "host-exclusive"

    with run_newworld.HostExclusiveLease(
        idle_seconds=0, max_other_cpu=0, wait_seconds=2, root=root,
    ) as lease:
        assert (root / "holders" / f"{os.getpid()}.token").read_text().strip() == lease.token
        assert os.environ["NS_HOST_EXCLUSIVE_TOKEN"] == lease.token
        assert os.environ["NS_HOST_EXCLUSIVE_ROOT"] == str(root.resolve())
        assert os.environ["NS_BOOT_ADMITTED"] == "exclusive"
        evidence = run_newworld.host_exclusive_evidence()
        assert evidence is not None
        assert evidence["admitted_other_cpu_percent"] == 0

    assert not (root / "holders" / f"{os.getpid()}.token").exists()
    assert not (root / "holders" / str(os.getpid())).exists()
    assert "NS_HOST_EXCLUSIVE_TOKEN" not in os.environ
    assert "NS_HOST_EXCLUSIVE_EVIDENCE" not in os.environ
    assert "NS_HOST_EXCLUSIVE_ROOT" not in os.environ


def test_calibrated_host_lease_admits_busy_host_without_foreign_emulator(
        tmp_path, monkeypatch, virtual_time):
    virtual_time(session)
    calls = 0

    def busy_processes():
        nonlocal calls
        calls += 1
        return {999999: {
            "pid": 999999, "ppid": 1,
            "cpu_seconds": float(calls * 10), "command": "/tmp/busy-worker",
        }}

    monkeypatch.setattr(run_newworld, "_host_processes", busy_processes)
    monkeypatch.setattr(run_newworld, "_thermal_snapshot", lambda: "thermal-ok")
    root = tmp_path / "host-exclusive"

    with run_newworld.HostExclusiveLease(
        idle_seconds=0, max_other_cpu=0, wait_seconds=2, root=root,
        calibrated_load=True,
    ) as lease:
        assert lease.evidence["load_policy"] == "calibrated-pair-matching"
        assert lease.evidence["max_other_cpu_percent"] is None
        assert lease.evidence["admitted_other_cpu_percent"] > 0


def test_host_cpu_uses_interval_deltas_not_lifetime_average():
    assert run_newworld._parse_ps_cpu_time("365:49.19") == pytest.approx(21949.19)
    assert run_newworld._parse_ps_cpu_time("1:02:03.45") == pytest.approx(3723.45)
    assert run_newworld._parse_ps_cpu_time("2-01:02:03.45") == pytest.approx(176523.45)

    previous = {
        10: {"cpu_seconds": 100.0},
        20: {"cpu_seconds": 50.0},
    }
    current = {
        10: {"cpu_seconds": 100.5},  # Busy old process: half a core now.
        20: {"cpu_seconds": 0.2},    # Recycled PID: use the new lifetime.
        30: {"cpu_seconds": 0.1},    # New process: all work is in the interval.
    }

    assert run_newworld._interval_process_cpu(previous, current, 1.0) == pytest.approx({
        10: 50.0, 20: 20.0, 30: 10.0,
    })


def test_host_census_reads_cumulative_time_instead_of_ps_percent(monkeypatch):
    commands: list[list[str]] = []

    def fake_run(command, **_kwargs):
        commands.append(command)
        return subprocess.CompletedProcess(
            command, 0, stdout=(
                "10 1 1:02.34 S+ /tmp/SheepShaver --config prefs\n"
                "11 10 0:00.00 Z <defunct>\n"
                "12 10 0:00.00 ?E (sleep)\n"), stderr="")

    monkeypatch.setattr(run_newworld.subprocess, "run", fake_run)

    # The CPU-census fields are unchanged; `stat` is additive (#1876: it is
    # the reliable zombie signal the lease guard needs).
    assert run_newworld._host_processes() == {
        10: {
            "pid": 10, "ppid": 1, "cpu_seconds": 62.34, "stat": "S+",
            "command": "/tmp/SheepShaver --config prefs",
        },
        11: {
            "pid": 11, "ppid": 10, "cpu_seconds": 0.0, "stat": "Z",
            "command": "<defunct>",
        },
        12: {
            "pid": 12, "ppid": 10, "cpu_seconds": 0.0, "stat": "?E",
            "command": "(sleep)",
        },
    }
    assert commands == [["ps", "-ww", "-axo", "pid=,ppid=,time=,stat=,command="]]


def test_host_exclusive_cancellation_during_admission_releases_lease(tmp_path, monkeypatch):
    monkeypatch.setattr(run_newworld, "_thermal_snapshot", lambda: "thermal-ok")
    monkeypatch.setattr(
        run_newworld.HostExclusiveLease, "_wait_for_idle",
        lambda _self, _deadline: (_ for _ in ()).throw(KeyboardInterrupt()),
    )
    root = tmp_path / "host-exclusive"
    lease = run_newworld.HostExclusiveLease(
        idle_seconds=20, max_other_cpu=100, wait_seconds=2, root=root,
    )

    with pytest.raises(KeyboardInterrupt):
        lease.__enter__()

    assert not (root / "holders" / f"{os.getpid()}.token").exists()
    assert not (root / "holders" / str(os.getpid())).exists()
    assert "NS_HOST_EXCLUSIVE_TOKEN" not in os.environ


def test_host_exclusive_wrapper_persists_cancelled_admission(tmp_path, monkeypatch):
    artifact_dir = tmp_path / "artifacts"
    root = tmp_path / "host-exclusive"
    monkeypatch.setenv("NS_HOST_EXCLUSIVE_ROOT", str(root))
    monkeypatch.setattr(run_newworld, "_thermal_snapshot", lambda: "thermal-ok")
    monkeypatch.setattr(
        run_newworld.HostExclusiveLease, "_wait_for_idle",
        lambda _self, _deadline: (_ for _ in ()).throw(KeyboardInterrupt()),
    )

    code = run_newworld.main([
        "--media", str(tmp_path / "media.iso"), "--runs", "3",
        "--ab-pref", "fastappletalk", "--ab-kind", "timing",
        "--host-exclusive", "--artifact-dir", str(artifact_dir),
    ])

    assert code == 130
    assert not (root / "lock").exists()
    summary = json.loads((artifact_dir / "timing.json").read_text())
    isolation = json.loads((artifact_dir / "host-exclusive.json").read_text())
    assert summary["verdict"] == "INCONCLUSIVE"
    assert "cancelled" in summary["reason"]
    assert summary["host_exclusive"] == isolation
    assert isolation["released_at"]


def test_observer_campaign_admission_failure_is_explicitly_non_claiming(
        tmp_path, monkeypatch):
    artifact_dir = tmp_path / "artifacts"
    root = tmp_path / "host-exclusive"
    monkeypatch.setenv("NS_HOST_EXCLUSIVE_ROOT", str(root))
    monkeypatch.setattr(run_newworld, "_thermal_snapshot", lambda: "thermal-ok")
    monkeypatch.setattr(
        run_newworld.HostExclusiveLease, "_wait_for_idle",
        lambda _self, _deadline: (_ for _ in ()).throw(
            TimeoutError("host stayed busy")),
    )

    code = run_newworld.main([
        "--media", str(tmp_path / "media.iso"), "--runs", "4",
        "--ab-env", "NS_JIT_PROFILE", "--ab-kind", "observer",
        "--observer-campaign", "--host-exclusive",
        "--host-max-other-cpu", "10", "--artifact-dir", str(artifact_dir),
    ])

    assert code == 4
    summary = json.loads((artifact_dir / "timing.json").read_text())
    assert summary["verdict"] == "INCONCLUSIVE"
    assert summary["mode"] == "observer_campaign"
    assert summary["comparison_kind"] == "observer_campaign"
    assert summary["observer_perturbation_claim"] is False
    assert summary["host_exclusive"]["released_at"]


@pytest.mark.parametrize("real_run_seconds", [0.0, 1.8], ids=["fast", "monitor-samples"])
def test_host_exclusive_wrapper_persists_post_release_evidence(
        tmp_path, monkeypatch, virtual_time, real_run_seconds):
    virtual_time(session)
    artifact_dir = tmp_path / "artifacts"
    monkeypatch.setenv("NS_HOST_EXCLUSIVE_ROOT", str(tmp_path / "lease"))
    monkeypatch.setattr(run_newworld, "_host_processes", lambda: {})
    monkeypatch.setattr(run_newworld, "_thermal_snapshot", lambda: "thermal-ok")

    def fake_run_ab(args):
        if real_run_seconds:
            _real_time.sleep(real_run_seconds)  # past one real monitor tick (#3654)
        run_newworld.write_result(args.artifact_dir, {
            "schema_version": 1, "verdict": "PASS", "reason": "six runs passed",
        })
        return 0

    monkeypatch.setattr(run_newworld, "run_ab", fake_run_ab)
    code = run_newworld.main([
        "--media", str(tmp_path / "media.iso"), "--runs", "3",
        "--ab-pref", "fastappletalk", "--ab-kind", "timing",
        "--host-exclusive", "--host-idle-seconds", "0",
        "--artifact-dir", str(artifact_dir),
    ])

    assert code == 0
    summary = json.loads((artifact_dir / "timing.json").read_text())
    isolation = json.loads((artifact_dir / "host-exclusive.json").read_text())
    assert summary["host_exclusive"] == isolation
    assert isolation["thermal_before"] == "thermal-ok"
    assert isolation["thermal_after"] == "thermal-ok"
    assert isolation["released_at"]
    if real_run_seconds:
        # The held case only proves the fix if the monitor really sampled.
        assert isolation.get("runtime_sample_count", 0) >= 1


def test_post_release_contamination_clears_observer_claim(tmp_path, monkeypatch):
    artifact_dir = tmp_path / "artifacts"

    class ContaminatedLease:
        def __init__(self, **_kwargs):
            self.evidence = {
                "admitted_at": "now",
                "foreign_emulators": [],
                "sustained_other_cpu": True,
            }

        def __enter__(self):
            return self

        def __exit__(self, *_args):
            return None

    def fake_run_ab(args):
        run_newworld.write_result(args.artifact_dir, {
            "schema_version": 1,
            "verdict": "PASS",
            "reason": "six runs passed",
            "comparison_kind": "observer_perturbation",
            "observer_perturbation_claim": True,
        })
        return 0

    monkeypatch.setattr(run_newworld, "HostExclusiveLease", ContaminatedLease)
    monkeypatch.setattr(run_newworld, "run_ab", fake_run_ab)
    code = run_newworld.main([
        "--media", str(tmp_path / "media.iso"), "--runs", "4",
        "--ab-env", "NS_JIT_PROFILE", "--ab-kind", "observer",
        "--host-exclusive", "--artifact-dir", str(artifact_dir),
    ])

    assert code == 4
    summary = json.loads((artifact_dir / "timing.json").read_text())
    assert summary["verdict"] == "INCONCLUSIVE"
    assert summary["observer_perturbation_claim"] is False


def _run_admitted_host_exclusive_calibration(tmp_path, monkeypatch, *,
                                              ambient: dict[str, str],
                                              real_run_seconds: float = 0.0) -> int:
    boot_lock_root = os.environ["NS_BOOT_LOCK_ROOT"]
    artifact_dir = tmp_path / "artifacts"
    media = tmp_path / "media.iso"
    media.write_bytes(b"media")
    binary = tmp_path / "SheepShaver"
    binary.write_bytes(b"binary")
    # This regression models the release calibration environment, so it starts
    # from an environment with NO ambient NS_* control. The gate runner's own
    # variables leak in otherwise: NS_HARNESS_BATCH from the JIT gate, and
    # NS_GATES_QOS from `tools/gates.sh` under a `taskpolicy -b` clamp, which is
    # why this test failed only under -b (#2052, #2063). Clearing them does not
    # weaken the check: `ambient` re-injects controls, and the companion test
    # proves an injected control is still refused.
    for name in [name for name in os.environ if name.startswith("NS_")]:
        monkeypatch.delenv(name, raising=False)
    for name, value in ambient.items():
        monkeypatch.setenv(name, value)
    # Keep the suite's private namespace through real lease admission. Clearing
    # it with the release controls would read another agent's live boot lock.
    monkeypatch.setenv("NS_BOOT_LOCK_ROOT", boot_lock_root)
    monkeypatch.setenv("NS_HOST_EXCLUSIVE_ROOT", str(tmp_path / "lease"))
    monkeypatch.setattr(run_newworld, "_host_processes", lambda: {})
    monkeypatch.setattr(run_newworld, "_thermal_snapshot", lambda: "thermal-ok")
    contract = type("Contract", (), {
        "id": "test", "profile": "newworld-e2e", "guest_os": "Mac OS 9.2.1",
        "source_media_asset": "iso-921",
    })()
    monkeypatch.setattr(run_newworld.baseline_mod, "load_contract",
                        lambda _path=None: contract)

    def generate(_contract, **kwargs):
        # This is the production rejection boundary that caught the first live
        # A/A after successful host admission. Internal lease plumbing must be
        # gone, while any other ambient NS_* control would still raise here.
        run_newworld.baseline_mod.validate_release_environment(kwargs["ambient_env"])
        return {"schema_version": 1, "baseline": {"id": "test"}}

    monkeypatch.setattr(run_newworld.baseline_mod, "generate_evidence", generate)

    def write_evidence(path, evidence):
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(json.dumps(evidence))

    monkeypatch.setattr(run_newworld.baseline_mod, "write_evidence", write_evidence)

    def fake_run_ab(args):
        # Admission is finished; the simulated release baseline must still see
        # no test-only control, and must reject every injected ambient control.
        if real_run_seconds:
            # Outlast the monitor's real 1 s tick so it samples during the run.
            _real_time.sleep(real_run_seconds)
        monkeypatch.delenv("NS_BOOT_LOCK_ROOT")
        assert all(os.environ.get(name)
                   for name in run_newworld.HOST_EXCLUSIVE_PLUMBING_ENV)
        baseline_path, _ = run_newworld.prepare_baseline_manifest(
            args.artifact_dir / "baseline-manifest.json", Path(args.media),
            args.profile, binary=Path(args.binary))
        owner = int(os.environ["NS_HOST_EXCLUSIVE_TOKEN"].split("-", 1)[0])
        simulated_child = owner + 10000
        monkeypatch.setattr(run_newworld.os, "getpid", lambda: simulated_child)
        monkeypatch.setattr(run_newworld, "_host_processes", lambda: {
            simulated_child: {"pid": simulated_child, "ppid": owner},
            owner: {"pid": owner, "ppid": 1},
        })
        monkeypatch.setattr(
            run_newworld.baseline_mod, "validate_evidence",
            lambda _evidence, _contract, **kwargs:
                run_newworld.baseline_mod.validate_release_environment(
                    kwargs["ambient_env"]),
        )
        run_newworld.prepare_baseline_manifest(
            args.artifact_dir / "child-baseline.json", Path(args.media),
            args.profile, existing=baseline_path, binary=Path(args.binary))
        run_newworld.write_result(args.artifact_dir, {
            "schema_version": 1, "verdict": "PASS", "reason": "baseline accepted",
        })
        return 0

    monkeypatch.setattr(run_newworld, "run_ab", fake_run_ab)
    # The fake contract above is the 9.2.1 `newworld-e2e` baseline; name that profile, since
    # run_newworld's default profile is now the 9.2.2 product one.
    code = run_newworld.main([
        "--profile", "newworld-e2e",
        "--media", str(media), "--binary", str(binary), "--runs", "3",
        "--ab-env", "NS_JIT_INVALIDATION_INDEXED",
        "--ab-off-value", "0", "--ab-on-value", "0",
        "--ab-kind", "timing", "--aa-calibration",
        "--host-exclusive", "--host-idle-seconds", "0",
        "--artifact-dir", str(artifact_dir),
    ])
    return code


def _calibration_outcome(tmp_path) -> str:
    """The run's own explanation, so a CI failure is diagnosable from its log (#3649)."""
    artifact_dir = tmp_path / "artifacts"
    parts = []
    for name, keys in (("timing.json", ("verdict", "reason")),
                       ("host-exclusive.json", ("evidence_error", "runtime_sample_count"))):
        try:
            data = json.loads((artifact_dir / name).read_text())
            parts.append(f"{name}: " + ", ".join(f"{k}={data.get(k)!r}" for k in keys))
        except (OSError, ValueError) as exc:
            parts.append(f"{name}: unreadable ({exc})")
    return "; ".join(parts)


@pytest.mark.parametrize("real_run_seconds", [0.0, 1.8], ids=["fast", "monitor-samples"])
def test_admitted_host_exclusive_run_does_not_fail_its_own_baseline(
        tmp_path, monkeypatch, virtual_time, real_run_seconds):
    virtual_time(session)
    code = _run_admitted_host_exclusive_calibration(
        tmp_path, monkeypatch, ambient={}, real_run_seconds=real_run_seconds)

    assert code == 0, _calibration_outcome(tmp_path)
    artifact_dir = tmp_path / "artifacts"
    assert json.loads((artifact_dir / "timing.json").read_text())["verdict"] == "PASS"
    evidence = json.loads((artifact_dir / "host-exclusive.json").read_text())
    if real_run_seconds:
        # The regression is only exercised if the monitor really sampled.
        assert evidence.get("runtime_sample_count", 0) >= 1, _calibration_outcome(tmp_path)


@pytest.mark.parametrize("control", ["NS_GATES_QOS", "NS_HARNESS_BATCH"])
def test_admitted_host_exclusive_run_still_refuses_an_ambient_control(
        tmp_path, monkeypatch, control, virtual_time):
    virtual_time(session)
    # Negative control for the test above: only the lease plumbing is exempt.
    # A gate-runner variable present in the environment must still be refused
    # at the release boundary, so clearing the environment there hides nothing.
    with pytest.raises(run_newworld.baseline_mod.BaselineError, match=control):
        _run_admitted_host_exclusive_calibration(
            tmp_path, monkeypatch, ambient={control: "background"})


def test_foreign_emulator_makes_exclusive_result_inconclusive(tmp_path, monkeypatch):
    evidence = tmp_path / "evidence.json"
    evidence.write_text(json.dumps({
        "mode": "host-exclusive",
        "foreign_emulators": [{"pid": 42, "command": "/tmp/SheepShaver"}],
    }))
    monkeypatch.setenv("NS_HOST_EXCLUSIVE_EVIDENCE", str(evidence))
    result: dict[str, object] = {}

    verdict, reason, code = run_newworld.apply_host_exclusive_verdict(
        result, "PASS", "lifecycle passed", 0)

    assert (verdict, code) == ("INCONCLUSIVE", 4)
    assert "foreign emulator" in reason
    assert result["host_exclusive"]["foreign_emulators"][0]["pid"] == 42


def test_sustained_unrelated_cpu_makes_exclusive_result_inconclusive(tmp_path, monkeypatch):
    evidence = tmp_path / "evidence.json"
    evidence.write_text(json.dumps({
        "mode": "host-exclusive", "foreign_emulators": [],
        "sustained_other_cpu": True,
    }))
    monkeypatch.setenv("NS_HOST_EXCLUSIVE_EVIDENCE", str(evidence))

    verdict, reason, code = run_newworld.apply_host_exclusive_verdict(
        {}, "PASS", "lifecycle passed", 0)

    assert (verdict, code) == ("INCONCLUSIVE", 4)
    assert "unrelated CPU load" in reason


def test_busy_observed_child_defers_cpu_balance_to_parent(tmp_path, monkeypatch):
    evidence = tmp_path / "evidence.json"
    evidence.write_text(json.dumps({
        "mode": "host-observed-busy",
        "foreign_emulators": [{"pid": 42, "command": "/tmp/SheepShaver"}],
        "sustained_other_cpu": True,
    }))
    monkeypatch.setenv("NS_HOST_EXCLUSIVE_EVIDENCE", str(evidence))

    verdict, reason, code = run_newworld.apply_host_exclusive_verdict(
        {}, "PASS", "lifecycle passed", 0)

    assert (verdict, reason, code) == ("PASS", "lifecycle passed", 0)


def test_busy_lease_runtime_samples_have_monotonic_ordinals(tmp_path, monkeypatch):
    snapshots = iter((
        {1: {"pid": 1, "ppid": 0, "cpu_seconds": 0.0, "command": "owner"}},
        {1: {"pid": 1, "ppid": 0, "cpu_seconds": 0.1, "command": "owner"}},
        {1: {"pid": 1, "ppid": 0, "cpu_seconds": 0.2, "command": "owner"}},
    ))
    monkeypatch.setattr(run_newworld, "_host_processes", lambda: next(snapshots))
    monkeypatch.setattr(run_newworld.HostExclusiveLease, "_write_evidence", lambda _self: None)
    lease = run_newworld.HostExclusiveLease(
        idle_seconds=0, max_other_cpu=100, wait_seconds=1,
        root=tmp_path, admit_busy=True)
    lease.owner_pid = 1
    calls = 0

    def stop_after_two(_seconds):
        nonlocal calls
        calls += 1
        return calls > 2

    monkeypatch.setattr(lease._stop, "wait", stop_after_two)
    lease._monitor_host()

    samples = lease.evidence["runtime_samples"]
    assert [sample["ordinal"] for sample in samples] == [1, 2]
    assert lease.evidence["runtime_sample_count"] == 2


def test_record_only_runtime_keeps_load_and_foreign_evidence_without_cpu_void(
        tmp_path, monkeypatch):
    processes = {999: {"pid": 999, "ppid": 1, "cpu_seconds": 1.0,
                       "command": "/other/SheepShaver"}}
    monkeypatch.setattr(run_newworld, "_host_processes", lambda: processes)
    monkeypatch.setattr(run_newworld, "_interval_process_cpu", lambda *_: {999: 1200.0})
    monkeypatch.setattr(run_newworld, "_top_other_consumers", lambda *_: [])
    monkeypatch.setattr(run_newworld, "_is_descendant", lambda *_: False)
    lease = run_newworld.HostExclusiveLease(
        idle_seconds=0, max_other_cpu=100, wait_seconds=1, root=tmp_path,
        record_load_only=True)
    monkeypatch.setattr(lease, "_write_evidence", lambda: None)
    waits = iter([False] * 6 + [True])
    monkeypatch.setattr(lease._stop, "wait", lambda seconds: next(waits))
    lease._monitor_host()
    assert lease.evidence["runtime_sample_count"] == 6
    assert all(sample["other_cpu_percent"] == 1200.0
               for sample in lease.evidence["runtime_samples"])
    assert lease.evidence["foreign_emulators"][0]["pid"] == 999
    assert not lease.evidence.get("sustained_other_cpu")


def test_record_only_functional_admission_cannot_qualify_benchmark_timing():
    evidence = {"mode": "host-exclusive", "load_policy": "record-only",
                "admitted_at": "measured", "foreign_emulators": []}
    result = {"host_exclusive": evidence}
    assert not run_newworld.host_exclusive_claim_qualified(result, 0)
    verdict, reason, code = run_newworld.apply_host_exclusive_verdict(
        {}, "PASS", "guest lifecycle passed", 0, evidence=evidence)
    assert (verdict, code) == ("INCONCLUSIVE", 4)
    assert "does not qualify benchmark timing" in reason


def test_measured_claim_requires_affirmative_host_admission():
    assert not run_newworld.host_exclusive_claim_qualified({}, 0)
    qualified = {
        "host_exclusive": {
            "admitted_at": "now", "foreign_emulators": [],
            "sustained_other_cpu": False,
        },
    }
    assert run_newworld.host_exclusive_claim_qualified(qualified, 0)
    assert not run_newworld.host_exclusive_claim_qualified(qualified, 4)


def test_observer_claim_requires_bound_campaign_and_comparable_host_load():
    result = {
        "comparison_kind": "observer_campaign",
        "same_binary": True,
        "same_baseline_contract": True,
        "same_measured_scenario": True,
        "complete_measurements": True,
        "calibration_resolves_floor": True,
        "host_load_comparable": True,
        "host_exclusive": {
            "admitted_at": "now", "foreign_emulators": [],
            "sustained_other_cpu": False, "max_other_cpu_percent": None,
        },
    }
    assert run_newworld.observer_claim_qualified(result, 0)
    result["host_load_comparable"] = False
    assert not run_newworld.observer_claim_qualified(result, 0)
    result["host_load_comparable"] = True
    result["same_binary"] = False
    assert not run_newworld.observer_claim_qualified(result, 0)
    result["same_binary"] = True
    result["calibration_resolves_floor"] = False
    assert not run_newworld.observer_claim_qualified(result, 0)


def test_ab_runner_stops_inconclusive_on_binary_identity_mismatch(tmp_path, monkeypatch):
    binary = tmp_path / "SheepShaver"
    binary.write_bytes(b"expected emulator")
    media = tmp_path / "media.iso"
    media.write_bytes(b"media")
    args = _args(tmp_path, media)
    args.binary = binary
    identity = run_newworld.file_sha256(binary)
    calls = 0
    _install_ab_identity_mocks(monkeypatch, tmp_path, binary)

    def fake_run(command, **_kwargs):
        nonlocal calls
        calls += 1
        artifact_dir = Path(command[command.index("--artifact-dir") + 1])
        arm = command[command.index("--arm-label") + 1]
        observed = dict(identity)
        if calls == 2:
            observed["sha256"] = "different"
        artifact_dir.mkdir(parents=True)
        (artifact_dir / "timing.json").write_text(json.dumps(
            _timing(arm, 10.0, observed)
        ))
        return subprocess.CompletedProcess(command, 0)

    monkeypatch.setattr(run_newworld.subprocess, "run", fake_run)
    assert run_newworld.run_ab(args) == 4
    assert calls == 2
    summary = json.loads((args.artifact_dir / "timing.json").read_text())
    assert summary["verdict"] == "INCONCLUSIVE"
    assert "binary identity" in summary["reason"]


def test_top_other_consumers_ranks_and_excludes_our_own_tree():
    """Attribution must blame unrelated load, never the run's own processes."""
    processes = {
        1: {"pid": 1, "ppid": 0, "command": "/sbin/launchd"},
        732: {"pid": 732, "ppid": 1, "command": "/usr/libexec/duetexpertd"},
        400: {"pid": 400, "ppid": 1, "command": "/usr/libexec/aned --flag"},
        900: {"pid": 900, "ppid": 1, "command": "/quiet/daemon"},
        50: {"pid": 50, "ppid": 1, "command": "python run_photoshop_ab.py"},
        51: {"pid": 51, "ppid": 50, "command": "SheepShaver --config x"},
    }
    interval = {732: 98.3, 400: 12.0, 900: 0.0, 50: 4.0, 51: 190.0}
    top = run_newworld._top_other_consumers(processes, interval, owner_pid=50)

    # Our own emulator child dominates the host and must not be blamed.
    assert [entry["pid"] for entry in top] == [732, 400]
    assert top[0]["command"] == "/usr/libexec/duetexpertd"
    assert top[0]["cpu_percent"] == 98.3
    # Only the executable is kept; a full argv would swamp the report.
    assert top[1]["command"] == "/usr/libexec/aned"


def test_top_other_consumers_limit_is_honoured():
    processes = {pid: {"pid": pid, "ppid": 1, "command": f"/bin/p{pid}"}
                 for pid in range(10, 20)}
    interval = {pid: float(pid) for pid in range(10, 20)}
    # owner_pid is deliberately outside this tree: with owner_pid=1 every
    # process here is its descendant and the correct answer is the empty list.
    top = run_newworld._top_other_consumers(processes, interval, owner_pid=9999,
                                            limit=2)
    assert [entry["pid"] for entry in top] == [19, 18]


def test_describe_consumers_states_when_nothing_was_attributed():
    assert run_newworld._describe_consumers([]) == (
        "no unrelated process accounted for it")


def _ns_boot_lock(root, pid, mode="exclusive"):
    root.mkdir()
    (root / "owner").write_text(f"pid={pid}\nstarted=x\npurpose=test\n"
                                + (f"mode={mode}\n" if mode else ""))


def _live_foreign_pid(request):
    proc = subprocess.Popen(["sleep", "30"])
    request.addfinalizer(lambda: (proc.kill(), proc.wait()))
    return proc.pid


def test_host_lease_waits_for_an_admitted_ns_boot_lock_exclusive_run(
        tmp_path, monkeypatch, request, virtual_time):
    virtual_time(session)
    # #2269 follow-up: the batch parent takes this lease itself, so its slot wrappers inherit
    # it and never reach their own boot-lock check. The parent must wait instead.
    monkeypatch.setattr(run_newworld, "_host_processes", lambda: {})
    monkeypatch.setattr(run_newworld, "_thermal_snapshot", lambda: "thermal-ok")
    boot_lock = tmp_path / "ns-boot-lock"
    monkeypatch.setenv("NS_BOOT_LOCK_ROOT", str(boot_lock))
    _ns_boot_lock(boot_lock, _live_foreign_pid(request))
    root = tmp_path / "host-exclusive"
    with pytest.raises(TimeoutError, match="ns-boot-lock.sh exclusive run"):
        with run_newworld.HostExclusiveLease(
                idle_seconds=0, max_other_cpu=0, wait_seconds=1.5, root=root):
            pass
    assert not (root / "lock").exists(), "held the lease while waiting"


@pytest.mark.parametrize("case", ["hand-rolled", "dead", "ancestor", "admitted"])
def test_host_lease_ignores_boot_locks_that_are_not_a_foreign_admitted_run(
        tmp_path, monkeypatch, request, case, virtual_time):
    virtual_time(session)
    monkeypatch.setattr(run_newworld, "_host_processes", lambda: {})
    monkeypatch.setattr(run_newworld, "_thermal_snapshot", lambda: "thermal-ok")
    monkeypatch.delenv("NS_HOST_EXCLUSIVE_TOKEN", raising=False)
    monkeypatch.delenv("NS_HOST_EXCLUSIVE_EVIDENCE", raising=False)
    monkeypatch.delenv("NS_HOST_EXCLUSIVE_ROOT", raising=False)
    boot_lock = tmp_path / "ns-boot-lock"
    monkeypatch.setenv("NS_BOOT_LOCK_ROOT", str(boot_lock))
    pid = {"hand-rolled": _live_foreign_pid(request), "dead": 99999999,
           "ancestor": os.getpid(), "admitted": _live_foreign_pid(request)}[case]
    _ns_boot_lock(boot_lock, pid, mode=None if case == "hand-rolled" else "exclusive")
    if case == "admitted":
        monkeypatch.setenv("NS_BOOT_ADMITTED", "exclusive")
    with run_newworld.HostExclusiveLease(
            idle_seconds=0, max_other_cpu=0, wait_seconds=2, root=tmp_path / "hx"):
        pass
