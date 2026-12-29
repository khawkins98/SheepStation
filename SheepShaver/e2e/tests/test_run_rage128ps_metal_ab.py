from pathlib import Path
import json

import run_rage128ps_metal_ab as metal_ab
from sse2e.makefile_text import read_makefile_text


def test_resource_parser_requires_exact_record_prefix():
    assert metal_ab.parse_resource_line("noise enabled=1") == {}
    fields = metal_ab.parse_resource_line(
        "[ATI-HOST-3D-RESOURCE] enabled=1 cached_bytes=16384 "
        "texture_cache_buffer=3/1/2/0/0/0/16384 "
        "texture_direct_decode=3/4096/16384/0 capacities=16384/4096 "
        "depth_snapshot_bytes=8192 depth_direct_upload=3/8192/0 "
        "timing=1 timing_calls=4 "
        "timing_elapsed_us=20 timing_us_per_call=5.000 "
        "timing_handled_calls=3 timing_handled_elapsed_us=18 "
        "timing_handled_us_per_call=6.000 timing_fallback_calls=1 "
        "timing_fallback_elapsed_us=2 timing_unclassified_calls=0 "
        "timing_phase_calls=3 timing_prepare_elapsed_us=3 "
        "timing_upload_elapsed_us=2 timing_encode_elapsed_us=2 "
        "timing_wait_elapsed_us=8 timing_commit_elapsed_us=2 "
        "timing_phase_unattributed_us=1")
    assert metal_ab.resource_valid(fields, "1")
    assert not metal_ab.resource_valid(fields, "0")


def test_qualification_closes_game_after_scored_pacing_window():
    source = Path(metal_ab.__file__).read_text()
    assert '"--close-game-before-shutdown"' in source


def test_documented_make_targets_canonicalize_baseline_before_cd():
    makefile = read_makefile_text(Path(metal_ab.__file__).parents[1] / "Makefile")
    assert makefile.count("--baseline-summary '$(abspath $(BASELINE_SUMMARY))'") == 5
    assert "--baseline-summary '$(BASELINE_SUMMARY)'" not in makefile


def test_parse_child_binds_terminal_report(tmp_path: Path):
    run_dir = tmp_path / "run"
    run_dir.mkdir()
    (run_dir / "boot.log").write_text(
        "[ATI-HOST-3D-RESOURCE] enabled=0 cached_bytes=0 "
        "texture_cache_buffer=2/0/0/2/0/0/0 "
        "texture_direct_decode=2/2048/8192/0 capacities=0/0 "
        "depth_snapshot_bytes=4096 depth_direct_upload=2/4096/0 "
        "timing=1 timing_calls=2 "
        "timing_elapsed_us=10 timing_us_per_call=5.000 "
        "timing_handled_calls=2 timing_handled_elapsed_us=10 "
        "timing_handled_us_per_call=5.000 timing_fallback_calls=0 "
        "timing_fallback_elapsed_us=0 timing_unclassified_calls=0 "
        "timing_phase_calls=2 timing_prepare_elapsed_us=2 "
        "timing_upload_elapsed_us=1 timing_encode_elapsed_us=1 "
        "timing_wait_elapsed_us=4 timing_commit_elapsed_us=1 "
        "timing_phase_unattributed_us=1\n")
    stdout = f"SLOT=4 RUNDIR={run_dir} EXIT=0\n"
    parsed_dir, fields, defer, async_fields = metal_ab.parse_child(stdout)
    assert parsed_dir == run_dir
    assert metal_ab.resource_valid(fields, "0")
    assert defer == {}
    assert async_fields == {}


def test_defer_parser_requires_exact_active_or_inactive_mechanism():
    resource_off = metal_ab.parse_resource_line(
        "[ATI-HOST-3D-RESOURCE] enabled=1 timing=0 "
        "batch_compat=0/0/0/0/0/0/0/0/0 batch_union=0")
    assert metal_ab.defer_resource_valid(resource_off, {}, "0")
    resource_on = metal_ab.parse_resource_line(
        "[ATI-HOST-3D-RESOURCE] enabled=1 timing=0 "
        "batch_compat=12/12/0/0/0/0/0/0/0 batch_union=3 "
        "mixed_texture_pool=20/2/18/0/0/0/2/32768 "
        "mixed_texture_decode=20/81920/327680/0")
    defer = metal_ab.parse_defer_line(
        "[ATI-HOST-3D-DEFER] enabled=1 enqueued=27 executed=27 queued=0 "
        "conserve=1 cpu_fallback=0 ownership_fallback=0 capacity_flushes=0 "
        "batch=12/12/25/0 batch_reasons=0/0/0/0 compare=0/0/0/0/0")
    assert metal_ab.defer_resource_valid(resource_on, defer, "1")
    broken = dict(defer, executed="26")
    assert not metal_ab.defer_resource_valid(resource_on, broken, "1")
    broken = dict(resource_on, batch_compat="12/11/0/0/0/1/0/0/0")
    assert not metal_ab.defer_resource_valid(broken, defer, "1")
    broken = dict(resource_on, mixed_texture_pool="20/2/17/0/0/0/2/32768")
    assert not metal_ab.defer_resource_valid(broken, defer, "1")
    broken = dict(resource_on, mixed_texture_decode="20/81920/327676/0")
    assert not metal_ab.defer_resource_valid(broken, defer, "1")
    assert metal_ab.parse_defer_line(
        "[ATI-HOST-3D-DEFER] armed max=64 mode=compatible-batch") == {}


def test_defer_treatment_keeps_unrelated_timing_observer_off():
    controls = metal_ab.treatment_controls("defer", "on", False, "0", "0")
    assert controls["NS_M18_RAGE128PS_3D_RESOURCE_CACHE"] == "1"
    assert controls["NS_M18_RAGE128PS_3D_DEFER"] == "1"
    assert controls["NS_M18_RAGE128PS_3D_TIMING"] == "0"
    assert controls["NS_M18_RAGE128PS_3D_COMPARE"] == "0"
    assert controls["NS_M18_RAGE128PS_3D_DEFER_COMPARE"] == "0"
    assert controls["NS_M18_RAGE128PS_3D_ASYNC"] == "0"
    calibration = metal_ab.treatment_controls(
        "defer", "off", True, "0", "1")
    assert calibration["NS_M18_RAGE128PS_3D_DEFER"] == "1"


def test_async_treatment_requires_conserved_capacity_submit_retire():
    controls = metal_ab.treatment_controls("async", "on", False, "0", "0")
    assert controls["NS_M18_RAGE128PS_3D_RESOURCE_CACHE"] == "1"
    assert controls["NS_M18_RAGE128PS_3D_DEFER"] == "1"
    assert controls["NS_M18_RAGE128PS_3D_ASYNC"] == "1"
    assert controls["NS_M18_RAGE128PS_3D_ASYNC_CHAIN"] == "0"
    assert controls["NS_M18_RAGE128PS_3D_ASYNC_COMPARE"] == "0"
    assert metal_ab.selected_treatment_value("async", controls) == "1"
    off_controls = metal_ab.treatment_controls(
        "async", "off", False, "0", "0")
    assert metal_ab.selected_treatment_value("async", off_controls) == "0"
    resource = metal_ab.parse_resource_line(
        "[ATI-HOST-3D-RESOURCE] enabled=1 timing=0 "
        "batch_compat=12/12/0/0/0/0/0/0/0 batch_union=3 "
        "mixed_texture_pool=20/2/18/0/0/0/2/32768 "
        "mixed_texture_decode=20/81920/327680/0")
    defer = metal_ab.parse_defer_line(
        "[ATI-HOST-3D-DEFER] enabled=1 enqueued=128 executed=128 queued=0 "
        "conserve=1 cpu_fallback=0 ownership_fallback=0 capacity_flushes=2 "
        "batch=12/12/120/0 batch_reasons=0/0/0/0 compare=0/0/0/0/0")
    async_on = metal_ab.parse_async_line(
        "[ATI-HOST-3D-ASYNC] enabled=1 pending=0 submitted=2 retired=2 "
        "retire_fallback=0 commands=128 conserve=1 chain=0 appended=0 "
        "pending_batches=0 max_batches=1 command_conserve=1 ownership_us=100 "
        "retire_us=200 max=60/120")
    assert metal_ab.async_resource_valid(resource, defer, async_on, "1")
    assert not metal_ab.async_resource_valid(
        resource, defer, dict(async_on, retired="1"), "1")
    async_off = metal_ab.parse_async_line(
        "[ATI-HOST-3D-ASYNC] enabled=0 pending=0 submitted=0 retired=0 "
        "retire_fallback=0 commands=0 conserve=1 chain=0 appended=0 "
        "pending_batches=0 max_batches=0 command_conserve=1 ownership_us=0 "
        "retire_us=0 max=0/0")
    assert metal_ab.async_resource_valid(resource, defer, async_off, "0")


def test_chain_treatment_varies_only_bounded_ordered_appends():
    controls = metal_ab.treatment_controls("chain", "on", False, "0", "0")
    assert controls["NS_M18_RAGE128PS_3D_RESOURCE_CACHE"] == "1"
    assert controls["NS_M18_RAGE128PS_3D_DEFER"] == "1"
    assert controls["NS_M18_RAGE128PS_3D_ASYNC"] == "1"
    assert controls["NS_M18_RAGE128PS_3D_ASYNC_CHAIN"] == "1"
    assert metal_ab.selected_treatment_value("chain", controls) == "1"
    off = metal_ab.treatment_controls("chain", "off", False, "0", "0")
    assert off["NS_M18_RAGE128PS_3D_ASYNC"] == "1"
    assert off["NS_M18_RAGE128PS_3D_ASYNC_CHAIN"] == "0"
    calibration = metal_ab.treatment_controls(
        "chain", "off", True, "0", "0", "1")
    assert calibration["NS_M18_RAGE128PS_3D_ASYNC_CHAIN"] == "1"
    resource = metal_ab.parse_resource_line(
        "[ATI-HOST-3D-RESOURCE] enabled=1 timing=0 "
        "batch_compat=12/12/0/0/0/0/0/0/0 batch_union=3 "
        "mixed_texture_pool=20/2/18/0/0/0/2/32768 "
        "mixed_texture_decode=20/81920/327680/0")
    defer = metal_ab.parse_defer_line(
        "[ATI-HOST-3D-DEFER] enabled=1 enqueued=256 executed=256 queued=0 "
        "conserve=1 cpu_fallback=0 ownership_fallback=0 capacity_flushes=4 "
        "batch=12/12/120/0 batch_reasons=0/0/0/0 compare=0/0/0/0/0")
    chained = metal_ab.parse_async_line(
        "[ATI-HOST-3D-ASYNC] enabled=1 pending=0 submitted=1 retired=1 "
        "retire_fallback=0 commands=256 conserve=1 chain=1 appended=3 "
        "pending_batches=0 max_batches=4 command_conserve=1 ownership_us=100 "
        "retire_us=200 max=60/120")
    assert metal_ab.async_resource_valid(resource, defer, chained, "1", "1")
    one_batch = dict(chained, chain="0", appended="0", commands="64",
                     max_batches="1")
    assert metal_ab.async_resource_valid(resource, defer, one_batch, "1", "0")
    assert not metal_ab.async_resource_valid(
        resource, defer, one_batch, "1", "1")
    assert not metal_ab.async_resource_valid(
        resource, defer, dict(chained, max_batches="5"), "1", "1")
    assert not metal_ab.async_resource_valid(
        resource, defer, dict(chained, commands="192"), "1", "1")
    assert not metal_ab.async_resource_valid(
        resource, defer, dict(chained, appended="0", commands="64",
                              max_batches="1"), "1", "1")


def test_only_vacuous_pre_viewport_sigsegv_is_retryable(tmp_path: Path):
    run_dir = tmp_path / "run"
    run_dir.mkdir()
    (run_dir / "boot.log").write_text("guest startup\nSIGSEGV\n")
    resource = metal_ab.parse_resource_line(
        "[ATI-HOST-3D-RESOURCE] enabled=1 timing=0 timing_calls=0 "
        "batch_compat=0/0/0/0/0/0/0/0/0 mixed=0/0/0/0/0")
    defer = metal_ab.parse_defer_line(
        "[ATI-HOST-3D-DEFER] enabled=1 enqueued=0 executed=0 queued=0 "
        "conserve=1 capacity_flushes=0 batch=0/0/0/0")
    async_fields = metal_ab.parse_async_line(
        "[ATI-HOST-3D-ASYNC] enabled=1 pending=0 submitted=0 retired=0 "
        "retire_fallback=0 commands=0 conserve=1 ownership_us=0 retire_us=0")
    assert metal_ab.pre_treatment_crash_retryable(
        70, "stage=game-front", run_dir, resource, defer, async_fields)
    assert not metal_ab.pre_treatment_crash_retryable(
        70, "RAGE128PS_LAUNCH_STAGE stage=game-viewport", run_dir,
        resource, defer, async_fields)
    assert not metal_ab.pre_treatment_crash_retryable(
        70, "stage=game-front", run_dir,
        dict(resource, batch_compat="1/1/0/0/0/0/0/0/0"),
        defer, async_fields)
    assert not metal_ab.pre_treatment_crash_retryable(
        70, "stage=game-front", run_dir, resource, defer,
        dict(async_fields, submitted="1", retired="1", commands="64"))
    assert not metal_ab.pre_treatment_crash_retryable(
        70, "stage=game-front", run_dir, resource, defer,
        dict(async_fields, appended="1", max_batches="2"))
    (run_dir / "boot.log").write_text("ordinary exit\n")
    assert not metal_ab.pre_treatment_crash_retryable(
        70, "stage=game-front", run_dir, resource, defer, async_fields)


def test_resource_parser_rejects_unconserved_phase_timing():
    fields = metal_ab.parse_resource_line(
        "[ATI-HOST-3D-RESOURCE] enabled=1 cached_bytes=16384 "
        "texture_cache_buffer=2/1/1/0/0/0/16384 "
        "texture_direct_decode=2/2048/8192/0 capacities=16384/4096 "
        "depth_snapshot_bytes=8192 depth_direct_upload=2/8192/0 "
        "timing=1 timing_calls=2 "
        "timing_elapsed_us=10 timing_us_per_call=5.000 "
        "timing_handled_calls=2 timing_handled_elapsed_us=10 "
        "timing_handled_us_per_call=5.000 timing_fallback_calls=0 "
        "timing_fallback_elapsed_us=0 timing_unclassified_calls=0 "
        "timing_phase_calls=1 timing_prepare_elapsed_us=2 "
        "timing_upload_elapsed_us=1 timing_encode_elapsed_us=1 "
        "timing_wait_elapsed_us=4 timing_commit_elapsed_us=1 "
        "timing_phase_unattributed_us=1")
    assert not metal_ab.resource_valid(fields, "1")
    fields["timing_phase_calls"] = "2"
    assert metal_ab.resource_valid(fields, "1")
    fields["timing_wait_elapsed_us"] = "14"
    assert not metal_ab.resource_valid(fields, "1")
    del fields["timing_upload_elapsed_us"]
    assert not metal_ab.resource_valid(fields, "1")


def test_resource_parser_requires_cache_and_direct_depth_mechanism_separation():
    line = (
        "[ATI-HOST-3D-RESOURCE] enabled=0 cached_bytes=0 "
        "texture_cache_buffer=1/0/0/1/0/0/0 "
        "texture_direct_decode=1/1024/4096/0 capacities=0/0 "
        "depth_snapshot_bytes=4096 depth_direct_upload=1/4096/0 "
        "timing=1 timing_calls=1 "
        "timing_elapsed_us=10 timing_us_per_call=10.000 "
        "timing_handled_calls=1 timing_handled_elapsed_us=10 "
        "timing_handled_us_per_call=10.000 timing_fallback_calls=0 "
        "timing_fallback_elapsed_us=0 timing_unclassified_calls=0 "
        "timing_phase_calls=1 timing_prepare_elapsed_us=2 "
        "timing_upload_elapsed_us=1 timing_encode_elapsed_us=1 "
        "timing_wait_elapsed_us=4 timing_commit_elapsed_us=1 "
        "timing_phase_unattributed_us=1")
    fields = metal_ab.parse_resource_line(line)
    assert metal_ab.resource_valid(fields, "0")
    assert not metal_ab.resource_valid(fields, "1")
    fields.update({"enabled": "1", "cached_bytes": "16384",
                   "texture_cache_buffer": "2/1/1/0/0/0/16384",
                   "texture_direct_decode": "2/2048/8192/0",
                   "capacities": "16384/4096"})
    assert metal_ab.resource_valid(fields, "1")


def test_frame_pacing_parser_requires_one_nonvacuous_stable_record():
    line = (
        "RAGE128PS_FRAME_PACING schema=1 boundary=deus-ex-viewport "
        "requested_ms=10000 elapsed_us=10000123 start_generation=100 "
        "end_generation=130 generation_delta=30 updates_per_s=5.999852 "
        "start_exact=0 end_exact=1 monotonic=1 nonvacuous=1")
    fields = metal_ab.parse_frame_pacing(f"noise\n{line}\n")
    assert metal_ab.frame_pacing_valid(fields)
    assert metal_ab.parse_frame_pacing(f"{line}\n{line}\n") == {}
    fields["generation_delta"] = "29"
    assert not metal_ab.frame_pacing_valid(fields)


def test_busy_frame_pacing_validates_its_longer_window():
    fields = metal_ab.parse_frame_pacing(
        "RAGE128PS_FRAME_PACING schema=1 boundary=deus-ex-viewport "
        "requested_ms=30000 elapsed_us=30000123 start_generation=100 "
        "end_generation=130 generation_delta=30 updates_per_s=0.999996 "
        "start_exact=1 end_exact=1 monotonic=1 nonvacuous=1\n")
    assert metal_ab.frame_pacing_valid(
        fields, metal_ab.BUSY_FRAME_PACING_SECONDS)
    assert not metal_ab.frame_pacing_valid(fields)


def test_pair_summary_never_promotes_end_to_end_claim():
    records = [
        {"arm": "off", "valid": True, "us_per_call": 10.0},
        {"arm": "on", "valid": True, "us_per_call": 8.0},
    ]
    comparison = metal_ab.paired_reduction(records)
    assert comparison["median_reduction_pct"] == 20.0
    assert comparison["all_pairs_favor_cache"] is True


def test_viewport_pacing_requires_unanimous_five_percent_improvement():
    records = [
        {"arm": "off", "valid": True, "updates_per_s": 10.0},
        {"arm": "on", "valid": True, "updates_per_s": 11.0},
        {"arm": "off", "valid": True, "updates_per_s": 10.2},
        {"arm": "on", "valid": True, "updates_per_s": 10.8},
        {"arm": "off", "valid": True, "updates_per_s": 9.8},
        {"arm": "on", "valid": True, "updates_per_s": 10.7},
    ]
    comparison = metal_ab.paired_frame_pacing(records)
    assert round(comparison["median_improvement_pct"], 6) == 8.0
    assert comparison["all_pairs_favor_cache"] is True
    assert metal_ab.viewport_pacing_claim(comparison, True, False)
    assert not metal_ab.viewport_pacing_claim(comparison, False, False)
    assert not metal_ab.viewport_pacing_claim(comparison, True, True)
    comparison["median_improvement_pct"] = 4.99
    assert not metal_ab.viewport_pacing_claim(comparison, True, False)


def test_treatment_requires_same_binary_qualified_aa(tmp_path: Path):
    path = tmp_path / "summary.json"
    assert "requires" in metal_ab.baseline_problem(None, "abc")
    path.write_text(json.dumps({
        "schema_version": 3,
        "experiment_kind": "aa",
        "treatment": "cache",
        "baseline_qualification": "qualified",
        "binary_sha256": "abc",
        "host_exclusive_qualified": True,
        "frame_pacing_qualification": "qualified",
    }))
    assert metal_ab.baseline_problem(path, "abc") == ""
    assert "different" in metal_ab.baseline_problem(path, "def")
    assert "treatment" in metal_ab.baseline_problem(path, "abc", "defer")


def test_busy_host_load_requires_balanced_adjacent_pairs():
    records = []
    for index, (arm, load) in enumerate((
            ("off", 180.0), ("on", 170.0),
            ("on", 205.0), ("off", 200.0),
            ("off", 150.0), ("on", 145.0)), 1):
        records.append({
            "index": index, "arm": arm,
            "busy_host_load": metal_ab.busy_load_summary([
                {"other_cpu_percent": load, "foreign_emulator_pids": []}
                for _ in range(3)]),
        })
    comparison = metal_ab.paired_busy_load(records)
    assert comparison["qualified"] is True
    records[1]["busy_host_load"]["median_other_cpu_percent"] = 80.0
    comparison = metal_ab.paired_busy_load(records)
    assert comparison["qualified"] is False


def test_busy_host_load_requires_matching_foreign_emulator_occupancy():
    load = metal_ab.busy_load_summary([
        {"other_cpu_percent": 150.0, "foreign_emulator_pids": [42]},
        {"other_cpu_percent": 160.0, "foreign_emulator_pids": []},
        {"other_cpu_percent": 155.0, "foreign_emulator_pids": [42]},
    ])
    assert load["foreign_emulator_pids"] == [42]
    records = [
        {"index": 1, "arm": "off", "busy_host_load": load},
        {"index": 2, "arm": "on", "busy_host_load": load},
    ]
    assert metal_ab.paired_busy_load(records)["qualified"] is True
    records[1]["busy_host_load"] = metal_ab.busy_load_summary([
        {"other_cpu_percent": 150.0, "foreign_emulator_pids": []},
        {"other_cpu_percent": 160.0, "foreign_emulator_pids": []},
        {"other_cpu_percent": 155.0, "foreign_emulator_pids": []},
    ])
    assert metal_ab.paired_busy_load(records)["qualified"] is False
    assert "mismatched emulator" in metal_ab.completed_busy_pair_problem(records)


def test_busy_pair_admission_counts_only_latest_foreign_free_tail():
    samples = [
        {"sample_interval_seconds": 5.0, "foreign_emulator_pids": []},
        {"sample_interval_seconds": 5.0, "foreign_emulator_pids": [42]},
        {"sample_interval_seconds": 6.0, "foreign_emulator_pids": []},
        {"sample_interval_seconds": 7.0, "foreign_emulator_pids": []},
    ]
    assert metal_ab.foreign_emulator_free_tail_seconds(samples) == 13.0
    samples.append({"sample_interval_seconds": 1.0,
                    "foreign_emulator_pids": [43]})
    assert metal_ab.foreign_emulator_free_tail_seconds(samples) == 0.0


def test_busy_pair_admission_keeps_ordinary_cpu_load_admitted():
    class Lease:
        evidence = {"runtime_samples": [{
            "sample_interval_seconds": 20.0,
            "foreign_emulator_pids": [],
            "other_cpu_percent": 900.0,
        }]}

    lease = Lease()
    metal_ab.wait_for_busy_pair_admission(lease, 2, 20.0, 1.0)
    admission = lease.evidence["pair_admissions"][0]
    assert admission["pair"] == 2
    assert admission["ordinary_cpu_policy"] == "measured-not-rejected"


def test_completed_busy_pair_stops_only_on_irreversible_pair_failure():
    def record(index: int, arm: str, load: float) -> dict[str, object]:
        return {
            "index": index, "arm": arm,
            "busy_host_load": metal_ab.busy_load_summary([
                {"other_cpu_percent": load, "foreign_emulator_pids": []}
                for _ in range(3)]),
        }

    records = [record(1, "off", 120.0)]
    assert metal_ab.completed_busy_pair_problem(records) == ""
    records.append(record(2, "on", 110.0))
    assert metal_ab.completed_busy_pair_problem(records) == ""
    records.extend([record(3, "on", 200.0), record(4, "off", 100.0)])
    assert "load-balance limits" in \
        metal_ab.completed_busy_pair_problem(records)


def test_busy_host_baseline_cannot_cross_claim_classes(tmp_path: Path):
    path = tmp_path / "summary.json"
    path.write_text(json.dumps({
        "schema_version": 4,
        "experiment_kind": "aa",
        "treatment": "defer",
        "baseline_qualification": "qualified",
        "binary_sha256": "abc",
        "host_condition": "busy-observed",
        "busy_host_qualification": "qualified",
        "host_exclusive_qualified": False,
        "frame_pacing_qualification": "qualified",
    }))
    assert metal_ab.baseline_problem(path, "abc", "defer", True) == ""
    assert "isolation" in metal_ab.baseline_problem(path, "abc", "defer", False)


def test_busy_claim_class_is_named_separately_in_source():
    source = Path(metal_ab.__file__).read_text()
    assert '"viewport_pacing_claim": visible_claim and not args.busy_host' in source
    assert '"end_to_end_claim": visible_claim and not args.busy_host' in source


def test_normalize_busy_claim_class_preserves_narrow_claim_only():
    normalized = metal_ab.normalize_claim_class({
        "host_condition": "busy-observed",
        "viewport_pacing_claim": True,
        "end_to_end_claim": True,
        "contended_viewport_pacing_claim": True,
        "mechanism_claim": True,
    })
    assert normalized["viewport_pacing_claim"] is False
    assert normalized["end_to_end_claim"] is False
    assert normalized["contended_viewport_pacing_claim"] is True
    assert normalized["mechanism_claim"] is True


def test_metal_uses_existing_census_driver():
    assert metal_ab.CENSUS.is_file()


def test_metal_delegates_to_census_and_refuses_missing_frame_receipts(tmp_path, monkeypatch):
    """Run the actual argument handoff without admitting a boot or staging media."""
    import sys
    from unittest.mock import MagicMock

    out = tmp_path / "measurement"
    monkeypatch.setattr(sys, "argv", ["metal", "--aa-calibration", "--artifact-dir", str(out)])
    monkeypatch.setattr(metal_ab, "BINARY", Path(__file__))
    lease = MagicMock(evidence={})
    monkeypatch.setattr(metal_ab, "HostExclusiveLease", lambda **kwargs: lease)
    monkeypatch.setattr(metal_ab, "apply_host_exclusive_evidence", lambda *_: "")
    # If census loses its preflight refusal, an absent disk still forbids a boot.
    monkeypatch.setenv("NS_RAGE128PS_GAMES_DISK", str(tmp_path / "absent.dsk"))
    popen = metal_ab.subprocess.Popen

    def census_child(command, **kwargs):
        assert command[:3] == [sys.executable, str(metal_ab.CENSUS), "deus-ex"]
        assert "--close-game-before-shutdown" in command
        assert "--fast-iteration" in command
        assert float(command[command.index("--frame-pacing-seconds") + 1]) == 10.0
        assert kwargs["cwd"] == metal_ab.SHEEPSHAVER.parent
        assert kwargs["env"]["NS_M18_RAGE128PS_FRAME_LIFECYCLE"] == "1"
        return popen(command, **kwargs)

    monkeypatch.setattr(metal_ab.subprocess, "Popen", census_child)
    assert metal_ab.main() == 4
    summary = json.loads((out / "summary.json").read_text())
    assert len(summary["attempts"]) == 1
    assert summary["attempts"][0]["exit"] == 2
    assert not summary["complete"] and not summary["viewport_pacing_claim"]
    assert summary["baseline_qualification"] == "non_qualifying"
    assert "requires the retired VNC frame-receipt" in next(out.glob("*.log")).read_text()
