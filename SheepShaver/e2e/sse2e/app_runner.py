"""Layer-4 shared CLI, staging, lifecycle, and receipt runner for OS 9 app workloads.

Strictly obeys ``ARCHITECTURE.md`` §1:
  - Imports ``journey`` and Layer 1–3 modules under ``sse2e/`` plus ``sheeplib.assets``.
  - One-way dependency: ``journey.py`` never imports ``app_runner.py``.
  - Records ``dserr``, ``vm_policy``, and ``fast_path.receipts(..., runner=...)`` on
    both PASS and FAIL paths, guards ``sess.shutdown()`` behind ``if jres.ok:``,
    classifies lease refusals via ``session.classify_lease_refusal``, and writes
    formatted ``result.json`` (plus optional ``--json-out``) and ``boot.log``.
"""
from __future__ import annotations

import argparse
from contextlib import suppress
from dataclasses import dataclass, field
import json
from pathlib import Path
import shutil
import sys
import tempfile
import time
from typing import Any, Callable
import uuid

TOOLS_DIR = Path(__file__).resolve().parents[2] / "tools"
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

from sheeplib import assets as sheep_assets  # noqa: E402

from . import (
    drive,
    failure_bundle,
    fast_path,
    guards,
    journey,
    ocr,
    session as session_mod,
    shared_driver,
    vm_policy,
    waits,
)
from .driver import UiDriver


class MissingWorkloadAsset(RuntimeError):
    """Raised when a required proprietary media or Mac OS disk asset is absent."""


def resolve_disk_asset(name: str) -> Path:
    """Resolve a declared ``assets.toml`` disk asset or raise ``MissingWorkloadAsset``."""
    resolved = sheep_assets.resolve(name)
    if not resolved.ok or resolved.path is None or not Path(resolved.path).is_file():
        raise MissingWorkloadAsset(f"missing {name}: {resolved.describe_remedy()}")
    return Path(resolved.path).resolve()


@dataclass(frozen=True)
class AppRunnerConfig:
    """Common CLI options shared by Layer-4 ``app_runner`` workloads."""

    artifacts_dir: Path | None = None
    slot: int | None = None
    shared_slot: bool = False
    timeout: int = 360
    json_out: Path | None = None
    keep_workdir: bool = False
    disk: Path | None = None
    disk_asset: str = ""

    @classmethod
    def from_namespace(cls, ns: argparse.Namespace) -> "AppRunnerConfig":
        return cls(
            artifacts_dir=getattr(ns, "artifacts_dir", None),
            slot=getattr(ns, "slot", None),
            shared_slot=bool(getattr(ns, "shared_slot", False)),
            timeout=int(getattr(ns, "timeout", 360)),
            json_out=getattr(ns, "json_out", None),
            keep_workdir=bool(getattr(ns, "keep_workdir", False)),
            disk=getattr(ns, "disk", None),
            disk_asset=str(getattr(ns, "disk_asset", "") or ""),
        )


def add_common_args(
    parser: argparse.ArgumentParser,
    *,
    default_disk_asset: str = "",
    default_timeout: int = 360,
) -> argparse.ArgumentParser:
    """Register standard ``app_runner`` flags onto ``parser``."""
    parser.add_argument("--artifacts-dir", type=Path, default=None)
    parser.add_argument("--slot", type=int, default=None)
    parser.add_argument(
        "--shared-slot",
        action="store_true",
        help="Force shared boot admission instead of any exclusive default.",
    )
    parser.add_argument("--timeout", type=int, default=default_timeout)
    parser.add_argument("--json-out", type=Path, default=None)
    parser.add_argument(
        "--keep-workdir",
        action="store_true",
        help="Retain the temporary private clone working directory after exit.",
    )
    parser.add_argument("--disk", type=Path, default=None)
    parser.add_argument("--disk-asset", default=default_disk_asset)
    return parser


@dataclass(frozen=True)
class AppWorkloadSpec:
    """Declarative workload specification executed by ``run_app_workload``."""

    name: str
    profile: str
    runner_name: str
    extra_env: dict[str, str] = field(default_factory=dict)
    emulator_args: tuple[str, ...] = ()
    guard_pipeline_factory: Callable[[], guards.GuardPipeline] | None = None
    journey_builder: Callable[[], journey.JourneySpec] | None = None
    post_run_verifier: Callable[["PostRunContext"], dict[str, Any] | list[str] | None] | None = None
    foreground_qualified: bool = True
    restore_settle_s: float = 6.0
    restore_reason: str = "post-READY Finder spatial RESTORE settle (READINESS-WAITS.md §5)"
    admission_mode: str = "shared"
    allow_exclusive_admission: bool = True
    su_mode: str | None = "off"
    state_keys: tuple[str, ...] = ()
    disk_asset: str = ""
    shutdown_timeout: float = 90.0
    boot_ready_timeout: float = 120.0
    ready_timeout: float = 120.0
    vnc_timeout: float = 15.0
    expected_off: str | None = None
    config_summary: dict[str, Any] = field(default_factory=dict)
    finder_shadow: bool = True


@dataclass(frozen=True)
class PostRunContext:
    """Artifacts, stopped private clone, and state passed to ``post_run_verifier``."""

    spec: AppWorkloadSpec
    artifacts: Path
    clone_media: Path
    work_dir: Path
    log_text: str
    state: dict[str, Any]
    journey_result: journey.JourneyResult
    shutdown_info: dict[str, Any] | None
    result: dict[str, Any]


def _write_json_outputs(artifacts: Path, result: dict[str, Any], json_out: Path | None) -> None:
    journey.write_result(artifacts, result)
    if json_out is not None:
        out_path = Path(json_out)
        out_path.parent.mkdir(parents=True, exist_ok=True)
        out_path.write_text(json.dumps(result, indent=2, sort_keys=True) + "\n", encoding="utf-8")


def _record_log_evidence(
    result: dict[str, Any],
    log_text: str,
    spec: AppWorkloadSpec,
    log_evidence_fn: Callable[[str], dict[str, Any]] | None,
) -> tuple[failure_bundle.DSErrSummary, list[str]]:
    dserr = failure_bundle.analyze_dserr(log_text)
    vm = vm_policy.read(log_text).to_dict()
    # Fail closed when a boot log omits [VM-STATE] policy= receipts (including
    # an empty log on a nominal PASS path), matching #3600/#3601/#3612.
    vm_failures = vm_policy.policy_failures(log_text)
    vm["failures"] = vm_failures
    result["dserr"] = {"status": dserr.status, "codes": dserr.codes}
    result["vm_policy"] = vm
    result["bootLogReceipts"] = fast_path.receipts(
        log_text,
        runner=spec.runner_name,
        expected_off=spec.expected_off,
    )
    if log_evidence_fn is not None:
        extra = log_evidence_fn(log_text)
        if extra:
            result.update(extra)
    return dserr, vm_failures


def run_app_workload(
    spec: AppWorkloadSpec,
    artifacts: Path,
    *,
    source_disk: Path | None = None,
    disk_asset: str | None = None,
    disk_resolver: Callable[[str], Path] = resolve_disk_asset,
    session_factory: Callable[..., Any] = session_mod.GuestSession,
    driver_factory: Callable[..., Any] = UiDriver,
    await_boot_ready_fn: Callable[..., Any] = drive._await_boot_ready,
    await_ready_fn: Callable[..., bool] = drive._await_ready,
    restore_settle_fn: Callable[..., Any] = waits.restore_settle,
    extra_result_fields: dict[str, Any] | None = None,
    log_evidence_fn: Callable[[str], dict[str, Any]] | None = None,
    state_finalizer: Callable[[dict[str, Any]], dict[str, Any]] | None = None,
    slot: int | None = None,
    timeout: int = 360,
    shared_slot: bool | None = None,
    keep_workdir: bool = False,
    json_out: Path | None = None,
) -> dict[str, Any]:
    """Execute one isolated app workload boot with unified lifecycle, guards, and receipts."""
    artifacts = Path(artifacts).resolve()
    artifacts.mkdir(parents=True, exist_ok=True)
    result: dict[str, Any] = {
        "schema_version": 1,
        "profile": spec.profile,
        "verdict": "UNMEASURED",
        "exit_code": 4,
    }
    if spec.config_summary:
        result["config"] = dict(spec.config_summary)
    if extra_result_fields:
        result.update(extra_result_fields)

    if source_disk is not None:
        resolved_disk = Path(source_disk)
        if not resolved_disk.is_file():
            raise MissingWorkloadAsset(f"missing source disk: {resolved_disk}")
    else:
        asset_name = disk_asset if disk_asset is not None else spec.disk_asset
        if not asset_name:
            raise MissingWorkloadAsset("no source_disk or disk_asset specified")
        resolved_disk = disk_resolver(asset_name)

    dump_dir = artifacts / "ui"
    dump_dir.mkdir(exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix=f"ns-{spec.name}-"))
    clone_media = work / "system.dsk"
    admission_mode = "shared" if shared_slot else spec.admission_mode

    sess = session_factory(
        resolved_disk,
        dump_dir,
        slot=slot,
        profile=spec.profile,
        foreground_qualified=spec.foreground_qualified,
        extra_env=dict(spec.extra_env),
        emulator_args=tuple(spec.emulator_args),
        timeout=timeout,
        admission_mode=admission_mode,
        allow_exclusive_admission=spec.allow_exclusive_admission,
        clone_dest=clone_media,
        su_mode=spec.su_mode,
        # Keep legacy factories compatible and let the session honor global opt-out.
        **({} if spec.finder_shadow else {"finder_shadow": False}),
    )

    driver: Any = None
    jres: journey.JourneyResult | None = None
    shutdown_info: dict[str, Any] | None = None
    log_recorded = False
    log_text = ""
    try:
        ident = sess.start()
        result["lease"] = ident.to_dict() if hasattr(ident, "to_dict") else dict(ident)

        boot_ev = await_boot_ready_fn(sess.runner, spec.boot_ready_timeout)
        if boot_ev is None:
            raise RuntimeError("guest boot did not reach [READY]")
        attach = getattr(sess, "attach_console", None) or sess.attach_vnc
        vnc = attach(timeout=spec.vnc_timeout)
        if not await_ready_fn(sess.runner, spec.ready_timeout, vnc=vnc, artifacts=artifacts):
            raise RuntimeError("guest boot did not reach settled Finder")

        guard_pipeline = (
            spec.guard_pipeline_factory()
            if spec.guard_pipeline_factory is not None
            else guards.default_pipeline()
        )
        driver = driver_factory(
            sess,
            vnc=vnc,
            dump_dir=dump_dir,
            artifacts_dir=artifacts,
            guard_pipeline=guard_pipeline,
            capture_bundle_on_failure=True,
        )
        if spec.restore_settle_s > 0:
            restore_settle_fn(
                spec.restore_settle_s,
                reason=spec.restore_reason,
                guards_pipeline=None,
                session=sess,
                artifacts_dir=artifacts,
                capture_bundle_on_failure=False,
            )

        if spec.journey_builder is None:
            raise ValueError(f"AppWorkloadSpec {spec.name!r} has no journey_builder")
        ctx = journey.JourneyContext(
            session=sess,
            driver=driver,
            artifacts_dir=artifacts,
            dump_dir=dump_dir,
            state={},
        )
        jres = journey.JourneyRunner(capture_bundle_on_step_error=True).run(
            spec.journey_builder(), ctx
        )
        result["journey"] = jres.to_dict()
        if jres.lease_refusal is not None:
            result["lease_refusal"] = jres.lease_refusal

        if spec.state_keys:
            state_out = {k: ctx.state[k] for k in spec.state_keys if k in ctx.state}
        else:
            state_out = dict(ctx.state)
        if state_finalizer is not None:
            state_out = state_finalizer(state_out)
        result["state"] = state_out

        with suppress(Exception):
            driver.close(close_session=False)
        driver = None

        if jres.ok:
            shutdown_info = sess.shutdown(timeout=spec.shutdown_timeout)
            result["shutdown"] = shutdown_info

            with suppress(Exception):
                sess.close()

        # On failure, forced termination can invalidate the slot lease.
        # Read while still bound and let finally close the failed session.
        with suppress(Exception):
            log_text = sess.log_text()

        dserr, vm_failures = _record_log_evidence(result, log_text, spec, log_evidence_fn)
        log_recorded = True

        if not jres.ok:
            result["verdict"] = jres.verdict
            result["exit_code"] = jres.exit_code
            result["error"] = jres.reason
            return result

        post_failures: list[str] = []
        if spec.post_run_verifier is not None:
            post_out = spec.post_run_verifier(
                PostRunContext(
                    spec=spec,
                    artifacts=artifacts,
                    clone_media=clone_media,
                    work_dir=work,
                    log_text=log_text,
                    state=ctx.state,
                    journey_result=jres,
                    shutdown_info=shutdown_info,
                    result=result,
                )
            )
            if isinstance(post_out, dict):
                fields = post_out.get("fields")
                if isinstance(fields, dict):
                    result.update(fields)
                else:
                    for key, val in post_out.items():
                        if key not in ("ok", "failures", "reasons"):
                            result[key] = val
                extra_fail = list(post_out.get("failures") or post_out.get("reasons") or [])
                if post_out.get("ok") is False and not extra_fail:
                    extra_fail.append("post-run verification failed")
                post_failures.extend(extra_fail)
            elif isinstance(post_out, (list, tuple)):
                post_failures.extend(str(item) for item in post_out)

        shutdown_ok = (
            isinstance(shutdown_info, dict)
            and shutdown_info.get("exit_code") == 0
            and shutdown_info.get("powerdown") is True
        )
        dserr_ok = dserr.status == "clean" and not dserr.codes
        vm_ok = not vm_failures

        if shutdown_ok and dserr_ok and vm_ok and not post_failures:
            result["verdict"] = "PASS"
            result["exit_code"] = 0
        else:
            reasons: list[str] = []
            if not shutdown_ok:
                reasons.append(f"shutdown={shutdown_info!r}")
            if not dserr_ok:
                reasons.append(f"dserr={result['dserr']!r}")
            if not vm_ok:
                reasons.append(f"vm_policy_failures={vm_failures!r}")
            reasons.extend(post_failures)
            result["verdict"] = "FAIL"
            result["exit_code"] = 1
            result["error"] = "; ".join(reasons)
        return result
    except session_mod.LifecycleLeaseError as exc:
        if not log_recorded:
            with suppress(Exception):
                log_text = sess.log_text()
                if log_text:
                    _record_log_evidence(result, log_text, spec, log_evidence_fn)
                    log_recorded = True
        refusal = session_mod.classify_lease_refusal(getattr(sess, "_runner", None), exc)
        result["lease_refusal"] = refusal
        is_guest_crash = refusal.get("verdict") == "FAIL"
        result["verdict"] = "FAIL" if is_guest_crash else "UNMEASURED"
        result["exit_code"] = 1 if is_guest_crash else 4
        result["error"] = str(refusal.get("reason") or exc)
        return result
    except (
        session_mod.BootAdmissionError,
        session_mod.HostExclusiveError,
        session_mod.CloneRefused,
        shared_driver.SharedDriverError,
    ) as exc:
        if not log_recorded:
            with suppress(Exception):
                log_text = sess.log_text()
                if log_text:
                    _record_log_evidence(result, log_text, spec, log_evidence_fn)
                    log_recorded = True
        result["verdict"] = "UNMEASURED"
        result["exit_code"] = 4
        result["error"] = str(exc)
        return result
    except ocr.OcrUnmeasured as exc:
        if not log_recorded:
            with suppress(Exception):
                log_text = sess.log_text()
                if log_text:
                    _record_log_evidence(result, log_text, spec, log_evidence_fn)
                    log_recorded = True
        result["verdict"] = "INCONCLUSIVE"
        result["exit_code"] = 4
        result["ocr_unmeasured"] = str(exc)
        result["error"] = f"{type(exc).__name__}: {exc}"
        return result
    except Exception as exc:
        if not log_recorded:
            with suppress(Exception):
                log_text = sess.log_text()
                if log_text:
                    _record_log_evidence(result, log_text, spec, log_evidence_fn)
                    log_recorded = True
        result["verdict"] = "FAIL"
        result["exit_code"] = 1
        result["error"] = f"{type(exc).__name__}: {exc}"
        return result
    finally:
        if driver is not None:
            with suppress(Exception):
                driver.close(close_session=False)
        # Archive exactly the lease-checked text used to score this run.
        # A later path lookup can fail after slot reuse or see another boot.
        if log_text:
            with suppress(OSError):
                (artifacts / "boot.log").write_text(log_text, encoding="utf-8")
        with suppress(Exception):
            sess.close()
        if keep_workdir:
            result["workdir"] = str(work)
        else:
            shutil.rmtree(work, ignore_errors=True)
        _write_json_outputs(artifacts, result, json_out)


def run_app_cli(
    spec_or_factory: AppWorkloadSpec | Callable[[argparse.Namespace, Path], AppWorkloadSpec],
    parser: argparse.ArgumentParser,
    argv: list[str] | None = None,
    *,
    run_fn: Callable[..., dict[str, Any]] | None = None,
    artifacts_root: Path | None = None,
    status_line_fn: Callable[[argparse.Namespace, dict[str, Any]], str] | None = None,
) -> int:
    """Parse CLI args, run ``spec_or_factory``, print status + artifacts, and return exit code."""
    ns = parser.parse_args(argv)
    common = AppRunnerConfig.from_namespace(ns)
    if callable(spec_or_factory):
        temp_label = getattr(ns, "name", None) or parser.prog or "app"
        default_dir_name = f"{temp_label}-{time.strftime('%Y%m%d-%H%M%S')}-{uuid.uuid4().hex[:8]}"
        base_root = artifacts_root or (Path(__file__).resolve().parents[1] / "artifacts")
        artifacts = common.artifacts_dir if common.artifacts_dir is not None else (base_root / default_dir_name)
        spec = spec_or_factory(ns, artifacts)
    else:
        spec = spec_or_factory
        base_root = artifacts_root or (Path(__file__).resolve().parents[1] / "artifacts")
        artifacts = (
            common.artifacts_dir
            if common.artifacts_dir is not None
            else (base_root / f"{spec.name}-{time.strftime('%Y%m%d-%H%M%S')}-{uuid.uuid4().hex[:8]}")
        )

    try:
        if run_fn is not None:
            res = run_fn(ns, artifacts)
        else:
            res = run_app_workload(
                spec,
                artifacts,
                source_disk=common.disk,
                disk_asset=common.disk_asset or spec.disk_asset,
                slot=common.slot,
                timeout=common.timeout,
                shared_slot=common.shared_slot or None,
                keep_workdir=common.keep_workdir,
                json_out=common.json_out,
            )
    except MissingWorkloadAsset as exc:
        artifacts.mkdir(parents=True, exist_ok=True)
        out = {
            "schema_version": 1,
            "verdict": "UNMEASURED",
            "exit_code": 4,
            "error": str(exc),
        }
        _write_json_outputs(artifacts, out, common.json_out)
        print(f"UNMEASURED: {spec.name}: {exc}", flush=True)
        print(f"artifacts: {artifacts}", flush=True)
        return 4

    if status_line_fn is not None:
        print(status_line_fn(ns, res), flush=True)
    else:
        err = f": {res.get('error')}" if res.get("error") else ""
        print(f"{res['verdict']}: {spec.name} (exit={res['exit_code']}){err}", flush=True)
    print(f"artifacts: {artifacts}", flush=True)
    return int(res.get("exit_code", 1))
