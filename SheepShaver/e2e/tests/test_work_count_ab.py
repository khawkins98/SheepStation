"""Tests for shared work-count A/B mode and e2e-newworld-bench exclusive admission."""
from __future__ import annotations

import json
from pathlib import Path
import sys

import pytest

E2E_DIR = Path(__file__).resolve().parents[1]
REPO_ROOT = E2E_DIR.parents[1]
if str(E2E_DIR) not in sys.path:
    sys.path.insert(0, str(E2E_DIR))

import run_appleworks_ab as appleworks_ab  # noqa: E402
import run_newworld  # noqa: E402
import run_newworld_benchmark as newworld_bench  # noqa: E402
import run_photoshop_ab as photoshop_ab  # noqa: E402
import run_rage128ps_metal_ab as metal_ab  # noqa: E402
from sse2e import journey, work_count  # noqa: E402
from sse2e.session import BootAdmissionError  # noqa: E402
import workload_ab  # noqa: E402


def _make_boot_log(
    *,
    blocks: int = 12000,
    j2i: int = 8676,
    ri_instructions: int = 987654321,
    rom_hits: int = 100,
    arena_hits: int = 200,
    arena_bcctr_hits: int = 30,
    ram_hits: int = 400,
    ram_ir0_hits: int = 50,
    fastpath_state: str = "LIVE",
    held: str = "none",
    observe_mask: str = "0x0000000000000000",
    observe_forced: int = 0,
) -> str:
    hits = 2_000_000 if fastpath_state == "LIVE" else 100
    miss = 0 if fastpath_state == "LIVE" else 2_000_000
    pct = "0.0%" if fastpath_state == "LIVE" else "99.9%"
    off_checks = 0 if fastpath_state == "LIVE" else 2
    return "\n".join([
        "[READY] Mac OS 9.2.2 desktop ready",
        f"[DISPATCH-OBSERVE] ready mask={observe_mask} forced={observe_forced}",
        f"[READY-WORK] blocks={blocks} comp=3400 jNK=120 jDR=80 jRAM=900 jARN=1100 j2i={j2i}",
        f"[READY-INSN] instructions={ri_instructions} cycles=123456789",
        f"[JIT-ILOOKUP] phase=ready armed=1 hits={rom_hits} miss=5",
        (f"[JIT-ILOOKUP-ARENA] phase=ready armed=1 hits={arena_hits} "
         f"bcctr_hits={arena_bcctr_hits} miss=4"),
        (f"[JIT-ILOOKUP-RAM] phase=ready armed=1 hits={ram_hits} "
         f"hits_ir0={ram_ir0_hits} miss=6"),
        f"[JIT-ILOOKUP] phase=exit armed=1 hits={rom_hits + 10} miss=5",
        (f"[JIT-ILOOKUP-ARENA] phase=exit armed=1 hits={arena_hits + 20} "
         f"bcctr_hits={arena_bcctr_hits + 3} miss=4"),
        (f"[JIT-ILOOKUP-RAM] phase=exit armed=1 hits={ram_hits + 40} "
         f"hits_ir0={ram_ir0_hits + 5} miss=6"),
        (f"[JIT-FASTPATH] when=exit state={fastpath_state} probe_hits={hits} "
         f"probe_miss_mask={miss} mask_miss_pct={pct} held_now={held} "
         f"held_while_off={held} off_checks={off_checks}"),
    ]) + "\n"


def test_parse_all_five_ilookup_counters_and_ready_work_and_insn():
    log = _make_boot_log(
        blocks=15000,
        j2i=8749,
        ri_instructions=444555666,
        rom_hits=101,
        arena_hits=202,
        arena_bcctr_hits=33,
        ram_hits=404,
        ram_ir0_hits=55,
    )
    metrics = work_count.collect_boot_work_metrics(log)

    assert metrics["qualified"] is True
    assert metrics["ready_work_blocks"] == 15000
    assert metrics["j2i"] == 8749
    assert metrics["j2i_cluster"] == "~8750"
    assert metrics["ri_instructions"] == 444555666
    assert metrics["ilookup"]["ready"]["rom_hits"] == 101
    assert metrics["ilookup"]["ready"]["arena_hits"] == 202
    assert metrics["ilookup"]["ready"]["arena_bcctr_hits"] == 33
    assert metrics["ilookup"]["ready"]["ram_hits"] == 404
    assert metrics["ilookup"]["ready"]["ram_ir0_hits"] == 55
    assert metrics["ready_ilookup_hits"] == 101 + 202 + 33 + 404 + 55
    assert metrics["ready_total_work"] == 15000 + (101 + 202 + 33 + 404 + 55)
    assert metrics["exit_ilookup_hits"] == (111 + 222 + 36 + 444 + 60)
    assert metrics["fastpath_state"] == "LIVE"


def test_fastpath_off_and_nonzero_observe_mask_disqualify():
    off_log = _make_boot_log(fastpath_state="OFF", held="NS_JIT_PROFILE")
    off_metrics = work_count.collect_boot_work_metrics(off_log)
    assert off_metrics["fastpath_state"] == "OFF"
    assert off_metrics["qualified"] is False
    assert any("OFF" in reason for reason in off_metrics["reasons"])

    masked_log = _make_boot_log(observe_mask="0x0000000000000004", observe_forced=1)
    masked_metrics = work_count.collect_boot_work_metrics(masked_log)
    assert masked_metrics["qualified"] is False
    assert any("g_dispatch_observe_mask" in reason for reason in masked_metrics["reasons"])

    summary = work_count.summarize_work_ab({
        "off": [work_count.collect_boot_work_metrics(_make_boot_log())],
        "on": [off_metrics],
    })
    assert summary["qualified"] is False
    assert summary["fastpath_states"] == {"off": ["LIVE"], "on": ["OFF"]}


def test_j2i_boot_mode_cluster_matching():
    assert work_count.j2i_cluster(8674) == "~8675"
    assert work_count.j2i_cluster(8751) == "~8750"
    assert work_count.j2i_cluster(8802) == "~8800"

    same_cluster = work_count.summarize_work_ab({
        "off": [work_count.collect_boot_work_metrics(_make_boot_log(j2i=8672))],
        "on": [work_count.collect_boot_work_metrics(_make_boot_log(j2i=8680, blocks=11000))],
    })
    assert same_cluster["qualified"] is True
    assert same_cluster["j2i_clusters_matched"] is True
    assert same_cluster["j2i_matched_cluster"] == "~8675"
    assert same_cluster["comparisons"]["ready_work_blocks"]["delta"] == -1000.0

    cross_cluster = work_count.summarize_work_ab({
        "off": [work_count.collect_boot_work_metrics(_make_boot_log(j2i=8676))],
        "on": [work_count.collect_boot_work_metrics(_make_boot_log(j2i=8752))],
    })
    assert cross_cluster["qualified"] is False
    assert cross_cluster["j2i_clusters_matched"] is False
    assert any("j2i boot-mode cluster mismatch" in r for r in cross_cluster["reasons"])


def test_host_contention_snapshot_shared_vs_exclusive_siblings(monkeypatch):
    class FakeCompleted:
        def __init__(self, stdout: str):
            self.returncode = 0
            self.stdout = stdout
            self.stderr = ""

    ps_output = (
        "  101 15.0 /path/to/SheepShaver\n"
        "  202 25.0 /path/to/SheepShaver --nogui\n"
        "  303 1.0 python3\n"
    )
    monkeypatch.setattr(journey.subprocess, "run", lambda *_a, **_kw: FakeCompleted(ps_output))
    monkeypatch.setattr(journey.os, "getloadavg", lambda: (32.0, 20.0, 10.0))
    monkeypatch.setattr(journey.os, "cpu_count", lambda: 8)
    monkeypatch.delenv("NS_E2E_WORK_AB", raising=False)
    monkeypatch.delenv("NS_BOOT_ADMITTED", raising=False)
    monkeypatch.delenv("NS_HOST_EXCLUSIVE_TOKEN", raising=False)

    strict = journey.host_contention_snapshot(exclude_pids=frozenset({101}))
    assert strict["qualified"] is False
    assert [e["pid"] for e in strict["disqualifying_emulators"]] == [202]
    assert strict["load_qualified"] is False

    shared = journey.host_contention_snapshot(
        exclude_pids=frozenset({101}),
        allow_sibling_emulators=True,
    )
    assert shared["qualified"] is True
    assert shared["sibling_emulators_allowed"] is True
    assert shared["disqualifying_emulators"] == []
    assert [e["pid"] for e in shared["sibling_sheepshaver"]] == [202]

    # Env opt-in in shared mode allows sibling SheepShaver, while exclusive token still refuses.
    monkeypatch.setenv("NS_E2E_WORK_AB", "1")
    monkeypatch.setenv("NS_BOOT_ADMITTED", "shared")
    assert journey.host_contention_snapshot(exclude_pids=frozenset({101}))["qualified"] is True

    monkeypatch.setenv("NS_BOOT_ADMITTED", "exclusive")
    assert journey.host_contention_snapshot(exclude_pids=frozenset({101}))["qualified"] is False

    # Foreign non-SheepShaver emulators remain disqualifying even in shared work mode.
    monkeypatch.setattr(
        journey.subprocess, "run",
        lambda *_a, **_kw: FakeCompleted("  101 10.0 SheepShaver\n  404 12.0 qemu-system-ppc\n"),
    )
    foreign = journey.host_contention_snapshot(
        exclude_pids=frozenset({101}),
        allow_sibling_emulators=True,
    )
    assert foreign["qualified"] is False
    assert [e["pid"] for e in foreign["disqualifying_emulators"]] == [404]


def test_run_newworld_observer_work_ready_cpu_no_conflict_and_rejects_timing_observers(
    monkeypatch, tmp_path,
):
    # timing_observer_conflicts permits NS_READY_CPU=1 while rejecting TIMING_OBSERVER_GATES.
    monkeypatch.delenv("NS_JIT_PROFILE", raising=False)
    assert run_newworld.timing_observer_conflicts(["NS_READY_CPU=1"]) == []
    assert run_newworld.timing_observer_conflicts(["NS_JIT_PROFILE=1"]) == [
        "NS_JIT_PROFILE=1 (explicit)"
    ]
    assert run_newworld.ab_schedule(1, "observer-work") == ("off", "on")

    # Rejects NS_READY_CPU as --ab-env in observer-work.
    with pytest.raises(SystemExit) as exc_ready:
        run_newworld.main([
            "--profile", "newworld-e2e-v0228",
            "--ab-env", "NS_READY_CPU",
            "--ab-kind", "observer-work",
            "--runs", "1",
        ])
    assert exc_ready.value.code == 2

    # Rejects timing-heavy observer gate as --ab-env in observer-work.
    with pytest.raises(SystemExit) as exc_obs:
        run_newworld.main([
            "--profile", "newworld-e2e-v0228",
            "--ab-env", "NS_JIT_PROFILE",
            "--ab-kind", "observer-work",
            "--runs", "1",
        ])
    assert exc_obs.value.code == 2

    # Runs observer-work without HostExclusiveLease and collects work metrics.
    monkeypatch.setattr(
        run_newworld,
        "HostExclusiveLease",
        lambda *_a, **_kw: pytest.fail("observer-work must not take HostExclusiveLease"),
    )
    fake_iso = tmp_path / "mac922.iso"
    fake_iso.write_bytes(b"iso")
    fake_bin = tmp_path / "SheepShaver"
    fake_bin.write_bytes(b"emu")
    monkeypatch.setattr(run_newworld, "resolve_iso", lambda _p: str(fake_iso))
    monkeypatch.setattr(run_newworld, "resolve_launch_binary", lambda: fake_bin)
    baseline_manifest = tmp_path / "baseline-manifest.json"
    baseline_manifest.write_text("{}\n")
    monkeypatch.setattr(
        run_newworld,
        "prepare_baseline_manifest",
        lambda *_a, **_kw: (baseline_manifest, {
            "baseline": {"id": "base-1"},
            "contract_sha256": "deadbeef",
        }),
    )

    def fake_scenario_and_binary(profile, media_path, overlays, *, binary_override=None, command_prefs=()):
        scenario = {
            "profile": profile,
            "media": str(media_path),
            "prefs": list(command_prefs),
        }
        resolved = f"binary={fake_bin}\nrom=v02.28\nosVersion=0x0922\nenv={' '.join(overlays)}\n"
        return scenario, fake_bin, resolved

    monkeypatch.setattr(run_newworld, "scenario_and_binary_for", fake_scenario_and_binary)

    seen_cmds: list[list[str]] = []

    class _Done:
        returncode = 0

    def fake_subprocess_run(cmd, **_kwargs):
        seen_cmds.append(list(cmd))
        assert "NS_READY_CPU=1" in cmd
        art_idx = cmd.index("--artifact-dir") + 1
        arm_idx = cmd.index("--arm-label") + 1
        run_dir = Path(cmd[art_idx])
        arm_label = cmd[arm_idx]
        run_dir.mkdir(parents=True, exist_ok=True)
        arm_val = "0" if arm_label == "off" else "1"
        overlays = ["NS_READY_CPU=1", f"NS_TEST_WORK_FEATURE={arm_val}"]
        log = _make_boot_log(
            blocks=12000 if arm_label == "off" else 11000,
            j2i=8675 if arm_label == "off" else 8678,
        )
        (run_dir / "boot.log").write_text(log)
        (run_dir / "timing.json").write_text(json.dumps({
            "schema_version": 1,
            "verdict": "PASS",
            "boot_elapsed_s": 5.0,
            "boot_duration_s": 5.0,
            "scenario": {
                "profile": "newworld-e2e-v0228",
                "media": str(fake_iso),
                "prefs": [],
            },
            "binary_identity": run_newworld.file_sha256(fake_bin),
            "work_counts": work_count.collect_boot_work_metrics(log),
            "launch_provenance": {
                "scenario": {"rom": "v02.28", "os_version": "0x0922"},
                "launch": {"env": " ".join(overlays)},
                "resolved": "rom=v02.28\nosVersion=0x0922",
            },
        }))
        return _Done()

    monkeypatch.setattr(run_newworld.subprocess, "run", fake_subprocess_run)

    batch_dir = tmp_path / "artifacts" / "work-ab-batch"
    rc = run_newworld.main([
        "--profile", "newworld-e2e-v0228",
        "--ab-env", "NS_TEST_WORK_FEATURE",
        "--ab-kind", "observer-work",
        "--runs", "1",
        "--artifact-dir", str(batch_dir),
    ])
    assert rc == 0
    assert len(seen_cmds) == 2

    summary = json.loads((batch_dir / "timing.json").read_text())
    assert summary["ab_kind"] == "observer-work"
    assert summary["comparison_kind"] == "observer_work"
    assert summary["work_qualified"] is True
    assert summary["work_count_claim"] is True
    assert summary["timing_claim"] is False
    assert summary["performance_claim"] is False
    assert summary["treatment_claim"] is False
    assert summary["work_counts"]["j2i_matched_cluster"] == "~8675"
    assert summary["work_counts"]["comparisons"]["ready_work_blocks"]["delta"] == -1000.0


def test_photoshop_and_appleworks_shared_work_ab_allow_siblings_and_enforce_fastpath(
    monkeypatch, tmp_path,
):
    fake_emu = tmp_path / "SheepShaver"
    fake_emu.write_bytes(b"emu")
    fake_disk = tmp_path / "disk.dsk"
    fake_disk.write_bytes(b"disk")

    for mod, artifacts_sub, disk_env, runs_env in (
        (photoshop_ab, "photoshop-filter-ps-work-1", "NS_E2E_PHOTOSHOP_DISK", "NS_E2E_PHOTOSHOP_RUNS"),
        (appleworks_ab, "appleworks-aw-work-1", "NS_E2E_APPLEWORKS_DISK", "NS_E2E_APPLEWORKS_RUNS"),
    ):
        monkeypatch.setattr(mod, "HERE", tmp_path)
        monkeypatch.setattr(mod, "EMULATOR", fake_emu)
        monkeypatch.setattr(mod, "git_revision", lambda: "deadbeef")
        monkeypatch.setattr(
            mod, "HostExclusiveLease",
            lambda *_a, **_kw: pytest.fail("work-count mode must not use HostExclusiveLease"),
        )

    # First exercise workload_ab.run_shared_work_batch directly rejecting BootAdmissionError.
    def deny_admission():
        raise BootAdmissionError("missing shared admission")

    rc_denied = workload_ab.run_shared_work_batch(
        main=lambda: pytest.fail("main must not run when shared admission fails"),
        experiment_id="denied-1",
        batch=tmp_path / "never",
        runs=1,
        treatment_env="NS_TREATMENT",
        a_value="0",
        b_value="1",
        admission_probe=deny_admission,
    )
    assert rc_denied == 4

    # Exercise Photoshop shared work-count A/B with sibling SheepShaver allowed and LIVE fastpath.
    monkeypatch.setenv("NS_E2E_EXPERIMENT_ID", "ps-work-1")
    monkeypatch.setenv("NS_E2E_AB_ENV", "NS_TREATMENT")
    monkeypatch.setenv("NS_E2E_AB_A", "0")
    monkeypatch.setenv("NS_E2E_AB_B", "1")
    monkeypatch.setenv("NS_E2E_PHOTOSHOP_RUNS", "1")
    monkeypatch.setenv("NS_E2E_PHOTOSHOP_DISK", str(fake_disk))
    monkeypatch.delenv("NS_E2E_AA", raising=False)
    monkeypatch.setattr(
        photoshop_ab, "_host_contention_snapshot",
        lambda allow_sibling_emulators=False: {
            "qualified": allow_sibling_emulators,
            "disqualifying_emulators": [] if allow_sibling_emulators else ["SheepShaver (pid 9)"],
        },
    )

    def fake_ps_child(cmd, *, env):
        assert env["NS_E2E_WORK_AB"] == "1"
        assert env["NS_READY_CPU"] == "1"
        art = Path(env["NS_E2E_PHOTOSHOP_ARTIFACT_DIR"])
        art.mkdir(parents=True, exist_ok=True)
        log = _make_boot_log(
            blocks=14000 if env["NS_ARM"] == "A" else 13000,
            j2i=8748 if env["NS_ARM"] == "A" else 8752,
        ) if "NS_ARM" in env else _make_boot_log(
            blocks=14000 if env["NS_E2E_ARM"] == "A" else 13000,
            j2i=8748 if env["NS_E2E_ARM"] == "A" else 8752,
        )
        (art / "boot.log").write_text(log)
        (art / "result.json").write_text(json.dumps({
            "source_sha256": photoshop_ab.file_sha256(fake_disk),
            "launch_provenance": {"experiment": {
                "binary_sha256": photoshop_ab.file_sha256(fake_emu),
                "heartbeat_quiet": True,
            }, "launch": {"env": "NS_READY_CPU=1"}},
            "clean_shutdown": True,
            "app_launch_s": 2.0,
            "filter_workload": {
                "fixture_sha256": photoshop_ab.FIXTURE_SHA256,
                "filter_s": 3.0,
                "host_contention": {
                    "activity_start": {
                        "qualified": False,
                        "disqualifying_emulators": [
                            {"pid": 9, "cpu_pct": 12.0, "command": "/path/to/SheepShaver --nogui"},
                        ],
                    },
                    "activity_end": {"qualified": True, "disqualifying_emulators": []},
                },
            },
        }))
        return 0

    monkeypatch.setattr(photoshop_ab, "run_owned_child", fake_ps_child)
    rc_ps = workload_ab.run_shared_work_batch(
        main=photoshop_ab.main,
        experiment_id="ps-work-1",
        batch=tmp_path / "artifacts" / "photoshop-filter-ps-work-1",
        runs=1,
        treatment_env="NS_TREATMENT",
        a_value="0",
        b_value="1",
        admission_probe=lambda: {"mode": "shared", "owner_pid": 555},
    )
    assert rc_ps == 0
    ps_summary = json.loads(
        (tmp_path / "artifacts" / "photoshop-filter-ps-work-1" / "summary.json").read_text()
    )
    assert ps_summary["admission"] == "shared"
    assert ps_summary["work_qualified"] is True
    assert ps_summary["work_count_claim"] is True
    assert ps_summary["timing_qualified"] is False
    assert ps_summary["timing_claim"] is False

    # Exercise AppleWorks shared work-count A/B failing closed on OFF fastpath.
    monkeypatch.setenv("NS_E2E_EXPERIMENT_ID", "aw-work-1")
    monkeypatch.setenv("NS_E2E_APPLEWORKS_RUNS", "1")
    monkeypatch.setenv("NS_E2E_APPLEWORKS_DISK", str(fake_disk))
    monkeypatch.setattr(
        appleworks_ab, "_host_contention_snapshot",
        lambda allow_sibling_emulators=False: {
            "qualified": allow_sibling_emulators,
            "disqualifying_emulators": [],
        },
    )

    def fake_aw_child(cmd, *, env):
        assert env["NS_E2E_WORK_AB"] == "1"
        assert env["NS_READY_CPU"] == "1"
        art = Path(env["NS_E2E_APPLEWORKS_ARTIFACT_DIR"])
        art.mkdir(parents=True, exist_ok=True)
        state = "LIVE" if env["NS_E2E_ARM"] == "A" else "OFF"
        (art / "emulator.log").write_text(_make_boot_log(fastpath_state=state))
        (art / "result.json").write_text(json.dumps({
            "source_sha256": appleworks_ab.file_sha256(fake_disk),
            "launch_provenance": {"experiment": {
                "binary_sha256": appleworks_ab.file_sha256(fake_emu),
                "heartbeat_quiet": True,
            }},
            "treatment": {"name": "NS_TREATMENT", "value": env["NS_E2E_TREATMENT_VALUE"]},
            "replacement_count": appleworks_ab.EXPECTED_REPLACEMENTS,
            "timing_observer_free": True,
            "verified": True,
            "clean_shutdown": True,
            "change_all_s": 1.5,
            "host_contention": {
                "activity_start": {"qualified": True},
                "activity_end": {"qualified": True},
            },
        }))
        return 0

    monkeypatch.setattr(appleworks_ab, "run_owned_child", fake_aw_child)
    rc_aw = workload_ab.run_shared_work_batch(
        main=appleworks_ab.main,
        experiment_id="aw-work-1",
        batch=tmp_path / "artifacts" / "appleworks-aw-work-1",
        runs=1,
        treatment_env="NS_TREATMENT",
        a_value="0",
        b_value="1",
        admission_probe=lambda: {"mode": "shared", "owner_pid": 556},
    )
    assert rc_aw == 3
    aw_summary = json.loads(
        (tmp_path / "artifacts" / "appleworks-aw-work-1" / "summary.json").read_text()
    )
    assert aw_summary["work_qualified"] is False
    assert aw_summary["work_count_claim"] is False
    assert aw_summary["work_counts"]["fastpath_states"]["B"] == ["OFF"]


def test_speedometer_and_metal_fps_remain_exclusive_and_bench_targets_admitted():
    # Speedometer benchmark and Metal FPS remain exclusive.
    bench_src = (E2E_DIR / "run_newworld_benchmark.py").read_text()
    assert "HostExclusiveLease" in bench_src or "measured=True" in bench_src
    metal_src = (E2E_DIR / "run_rage128ps_metal_ab.py").read_text()
    assert "lease = HostExclusiveLease(" in metal_src
    assert metal_ab.HostExclusiveLease is not None
    assert newworld_bench.SlotRunner is not None

    e2e_mk = (REPO_ROOT / "SheepShaver" / "mk" / "e2e.mk").read_text()
    for target in (
        "e2e-newworld-bench:",
        "e2e-newworld-bench-ab:",
        "e2e-newworld-bench-profile:",
    ):
        block = e2e_mk.split(target, 1)[1].split("\n\n", 1)[0]
        assert "$(NS_E2E_ADMIT_EXCLUSIVE)" in block, f"{target} missing NS_E2E_ADMIT_EXCLUSIVE"

    for target in (
        "e2e-newworld-work-ab:",
        "e2e-newworld-photoshop-work-ab:",
        "e2e-newworld-appleworks-work-ab:",
    ):
        block = e2e_mk.split(target, 1)[1].split("\n\n", 1)[0]
        assert "$(NS_E2E_ADMIT)" in block, f"{target} missing shared NS_E2E_ADMIT"
        assert "--host-exclusive" not in block

    jit_profile_block = e2e_mk.split("e2e-newworld-jit-profile:", 1)[1].split("\n\n", 1)[0]
    assert "ifeq ($(WORK_AB),1)" in jit_profile_block
    assert "$(NS_E2E_ADMIT)" in jit_profile_block
    assert "--ab-kind observer-work" in jit_profile_block
