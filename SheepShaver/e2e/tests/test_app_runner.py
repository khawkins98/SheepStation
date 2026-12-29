"""Offline unit tests for Layer-4 ``sse2e.app_runner``."""
from __future__ import annotations

import argparse
from dataclasses import replace
import json
from pathlib import Path
from types import SimpleNamespace

import pytest

from sse2e import app_runner, journey, session as session_mod


def _healthy_log() -> str:
    return "\n".join(
        [
            "[UI-AUTH] AF0-LIVE t_ms=10 phase=0 from=0000 to=0000",
            "[READY] desktop settled frontApp='Finder' menubar=20 modal=0 ticks=90 (1.5s)",
            "[APP] frontApp='Finder' modal=0 win=0x0001 title='Desktop' ticks=95",
            "[ARCHITECTURE] architecture=coherent vm=on",
            "[VM-STATE] policy=guest-controlled source=default(scope=exact-v02.28/coherent/256MiB) (#1897, #3451)",
            "[VM-STATE] state=guest-controlled source=default(scope=exact-v02.28/coherent/256MiB) (#1897)",
            "[XLATE] VM-SHADOW DECLINED",
            "[JIT-FASTPATH] when=exit state=LIVE probe_hits=100 probe_miss_mask=0 mask_miss_pct=0.0 held_now=none held_while_off=none off_checks=0",
        ]
    )


def _spec(
    *,
    fail_step: bool = False,
    crash_step: bool = False,
    post_failures: list[str] | None = None,
) -> app_runner.AppWorkloadSpec:
    def _build_journey() -> journey.JourneySpec:
        def _step(ctx: journey.JourneyContext) -> str:
            if crash_step:
                raise session_mod.LifecycleLeaseExited("guest exited (status=139)")
            if fail_step:
                raise RuntimeError("step exploded")
            ctx.state["ok_flag"] = True
            return "done"

        return journey.JourneySpec(
            name="demo-app",
            profile="newworld-e2e-v0228",
            steps=(journey.JourneyStep("run", _step),),
        )

    def _post(pctx: app_runner.PostRunContext):
        return {
            "fields": {"post_checked": True, "clone_exists": pctx.clone_media.is_file()},
            "failures": list(post_failures or []),
        }

    return app_runner.AppWorkloadSpec(
        name="demo-app",
        profile="newworld-e2e-v0228",
        runner_name="demo-app-runner",
        journey_builder=_build_journey,
        post_run_verifier=_post,
        restore_settle_s=0.0,
        disk_asset="disk-apps-922",
    )


def _fake_session_factory(calls: dict[str, int], log_text: str):
    class _Runner:
        def guest_exit_outcome(self):
            return {"exit": 139, "timed_out": False, "lease_exit_status": "139"}

    class _Sess:
        def __init__(self, _src, _dump, **kw) -> None:
            self.clone_dest = Path(kw["clone_dest"])
            self.admission_mode = kw["admission_mode"]
            self._runner = _Runner()
            self.runner = self._runner
            # A second lookup after scoring could find a different boot.
            self.boot_log = self.clone_dest.parent / "reused.log"
            self.boot_log.write_text("foreign boot")

        def start(self):
            self.clone_dest.parent.mkdir(parents=True, exist_ok=True)
            self.clone_dest.write_bytes(b"clone-disk")
            return SimpleNamespace(to_dict=lambda: {"emu_pid": 5150, "start": 200})

        def attach_vnc(self, timeout: float = 15.0):
            del timeout
            return SimpleNamespace(close=lambda: None)

        def shutdown(self, timeout: float = 90.0):
            del timeout
            calls["shutdown"] += 1
            return {"exit_code": 0, "powerdown": True}

        def close(self) -> None:
            calls["close"] += 1

        def log_text(self) -> str:
            if calls["close"] and not calls["shutdown"]:
                raise RuntimeError("forced termination released the slot")
            return log_text

    return _Sess


def test_add_common_args_and_resolve_disk_asset_missing(tmp_path, monkeypatch):
    parser = app_runner.add_common_args(
        argparse.ArgumentParser(), default_disk_asset="disk-apps-922", default_timeout=420
    )
    ns = parser.parse_args(
        ["--slot", "3", "--shared-slot", "--keep-workdir", "--json-out", str(tmp_path / "out.json")]
    )
    cfg = app_runner.AppRunnerConfig.from_namespace(ns)
    assert cfg.slot == 3
    assert cfg.shared_slot is True
    assert cfg.keep_workdir is True
    assert cfg.timeout == 420
    assert cfg.disk_asset == "disk-apps-922"

    monkeypatch.setattr(
        app_runner.sheep_assets,
        "resolve",
        lambda _n: SimpleNamespace(ok=False, path=None, describe_remedy=lambda: "stage disk"),
    )
    with pytest.raises(app_runner.MissingWorkloadAsset, match="stage disk"):
        app_runner.resolve_disk_asset("disk-apps-922")


def test_run_app_workload_pass_fail_crash_keep_workdir_and_json_out(tmp_path):
    disk = tmp_path / "source.dsk"
    disk.write_bytes(b"src")

    # 1. PASS path with --keep-workdir and --json-out
    calls_ok = {"shutdown": 0, "close": 0}
    json_out = tmp_path / "nested" / "extra.json"
    art_ok = tmp_path / "art_ok"
    res_ok = app_runner.run_app_workload(
        _spec(),
        art_ok,
        source_disk=disk,
        session_factory=_fake_session_factory(calls_ok, _healthy_log()),
        driver_factory=lambda _s, **_kw: SimpleNamespace(close=lambda **_ck: None),
        await_boot_ready_fn=lambda *_a, **_kw: True,
        await_ready_fn=lambda *_a, **_kw: True,
        keep_workdir=True,
        json_out=json_out,
    )
    assert res_ok["verdict"] == "PASS"
    assert res_ok["exit_code"] == 0
    assert calls_ok["shutdown"] == 1
    assert res_ok["post_checked"] is True
    assert res_ok["clone_exists"] is True
    assert res_ok["bootLogReceipts"]["jitFastPathState"] == "LIVE"
    assert res_ok["vm_policy"]["failures"] == []
    assert Path(res_ok["workdir"]).is_dir()
    assert json_out.is_file()
    assert json.loads(json_out.read_text())["verdict"] == "PASS"
    assert (art_ok / "boot.log").read_text() == _healthy_log()

    # 2. Failed journey: conditional shutdown skipped, receipts still recorded, workdir cleaned
    calls_fail = {"shutdown": 0, "close": 0}
    art_fail = tmp_path / "art_fail"
    res_fail = app_runner.run_app_workload(
        _spec(fail_step=True),
        art_fail,
        source_disk=disk,
        session_factory=_fake_session_factory(calls_fail, _healthy_log()),
        driver_factory=lambda _s, **_kw: SimpleNamespace(close=lambda **_ck: None),
        await_boot_ready_fn=lambda *_a, **_kw: True,
        await_ready_fn=lambda *_a, **_kw: True,
    )
    assert res_fail["verdict"] == "FAIL"
    assert res_fail["exit_code"] == 1
    assert calls_fail["shutdown"] == 0
    assert (art_fail / "boot.log").read_text() == _healthy_log()
    assert "workdir" not in res_fail
    assert res_fail["bootLogReceipts"]["jitFastPathState"] == "LIVE"
    assert res_fail["vm_policy"]["failures"] == []

    # 3. Guest crash during journey -> classify_lease_refusal FAIL (1)
    calls_crash = {"shutdown": 0, "close": 0}
    res_crash = app_runner.run_app_workload(
        _spec(crash_step=True),
        tmp_path / "art_crash",
        source_disk=disk,
        session_factory=_fake_session_factory(calls_crash, _healthy_log()),
        driver_factory=lambda _s, **_kw: SimpleNamespace(close=lambda **_ck: None),
        await_boot_ready_fn=lambda *_a, **_kw: True,
        await_ready_fn=lambda *_a, **_kw: True,
    )
    assert res_crash["verdict"] == "FAIL"
    assert res_crash["exit_code"] == 1
    assert calls_crash["shutdown"] == 0
    assert res_crash["lease_refusal"]["verdict"] == "FAIL"

    # 4. Post-run verifier failure turns clean journey into FAIL
    calls_post = {"shutdown": 0, "close": 0}
    res_post = app_runner.run_app_workload(
        _spec(post_failures=["output missing"]),
        tmp_path / "art_post",
        source_disk=disk,
        session_factory=_fake_session_factory(calls_post, _healthy_log()),
        driver_factory=lambda _s, **_kw: SimpleNamespace(close=lambda **_ck: None),
        await_boot_ready_fn=lambda *_a, **_kw: True,
        await_ready_fn=lambda *_a, **_kw: True,
    )
    assert res_post["verdict"] == "FAIL"
    assert "output missing" in res_post["error"]


def test_run_app_workload_fails_closed_when_vm_policy_missing(tmp_path):
    disk = tmp_path / "source.dsk"
    disk.write_bytes(b"src")

    for label, bad_log in (
        ("empty", ""),
        ("missing_policy", "[READY] desktop settled frontApp='Finder'\n[JIT-FASTPATH] when=exit state=LIVE\n"),
    ):
        calls = {"shutdown": 0, "close": 0}
        res = app_runner.run_app_workload(
            _spec(),
            tmp_path / f"art_{label}",
            source_disk=disk,
            session_factory=_fake_session_factory(calls, bad_log),
            driver_factory=lambda _s, **_kw: SimpleNamespace(close=lambda **_ck: None),
            await_boot_ready_fn=lambda *_a, **_kw: True,
            await_ready_fn=lambda *_a, **_kw: True,
        )
        assert res["verdict"] == "FAIL", label
        assert res["exit_code"] == 1, label
        assert res["vm_policy"]["failures"], label
        assert "vm_policy_failures=" in res["error"], label


def test_run_app_cli_missing_asset_writes_result_and_json_out(tmp_path):
    parser = app_runner.add_common_args(argparse.ArgumentParser())
    art = tmp_path / "art"
    jout = tmp_path / "out.json"
    rc = app_runner.run_app_cli(
        _spec(),
        parser,
        ["--disk", str(tmp_path / "absent.dsk"), "--artifacts-dir", str(art), "--json-out", str(jout)],
    )
    assert rc == 4
    assert json.loads((art / "result.json").read_text())["verdict"] == "UNMEASURED"
    assert json.loads(jout.read_text())["exit_code"] == 4


def test_run_app_workload_maps_ocr_unmeasured_to_inconclusive(tmp_path):
    from sse2e import ocr

    disk = tmp_path / "source.dsk"
    disk.write_bytes(b"src")

    def _build_journey() -> journey.JourneySpec:
        return journey.JourneySpec(
            name="ocr-post-unmeasured",
            profile="newworld-e2e-v0228",
            steps=(journey.JourneyStep("run", lambda _ctx: "ok"),),
        )

    def _post(_pctx):
        raise ocr.OcrUnmeasured("tesseract missing or unreadable")

    spec = app_runner.AppWorkloadSpec(
        name="demo-ocr",
        profile="newworld-e2e-v0228",
        runner_name="demo-ocr-runner",
        journey_builder=_build_journey,
        post_run_verifier=_post,
        restore_settle_s=0.0,
        disk_asset="disk-apps-922",
    )
    calls = {"shutdown": 0, "close": 0}
    res = app_runner.run_app_workload(
        spec,
        tmp_path / "art_ocr_unmeasured",
        source_disk=disk,
        session_factory=_fake_session_factory(calls, _healthy_log()),
        driver_factory=lambda _s, **_kw: SimpleNamespace(close=lambda **_ck: None),
        await_boot_ready_fn=lambda *_a, **_kw: True,
        await_ready_fn=lambda *_a, **_kw: True,
    )
    assert res["verdict"] == "INCONCLUSIVE"
    assert res["exit_code"] == 4
    assert "tesseract" in res["ocr_unmeasured"]


@pytest.mark.parametrize("enabled", [True, False])
def test_workload_only_forwards_explicit_finder_opt_out(tmp_path, enabled):
    disk = tmp_path / "source.dsk"
    disk.write_bytes(b"src")
    create = _fake_session_factory({"shutdown": 0, "close": 0}, _healthy_log())
    options = {}

    def factory(*args, **kwargs):
        options.update(kwargs)
        return create(*args, **kwargs)

    spec = _spec()
    if not enabled:
        spec = replace(spec, finder_shadow=False)
    result = app_runner.run_app_workload(
        spec, tmp_path / "artifacts", source_disk=disk,
        session_factory=factory,
        driver_factory=lambda _s, **_kw: SimpleNamespace(close=lambda **_ck: None),
        await_boot_ready_fn=lambda *_a, **_kw: True,
        await_ready_fn=lambda *_a, **_kw: True,
    )
    assert result["verdict"] == "PASS"
    if enabled:
        assert "finder_shadow" not in options
    else:
        assert options["finder_shadow"] is False
