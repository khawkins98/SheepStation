"""Standard self-contained failure-bundle writer for Layer-2 guards and waits.

Writes each failure artifact set under:
    <artifacts_dir>/failure-bundles/<timestamp>-<seq>-<step_slug>/

See SheepShaver/e2e/ARCHITECTURE.md §4 for the schema_version=1 contract.
Every sub-artifact capture degrades non-fatally ("present": false, "error": ...)
so an unreachable VNC server, wedged guest UIDUMP, missing log, or lost lease
never crashes the bundle writer or masks the primary error.
"""
from __future__ import annotations

import json
import re
import shutil
from dataclasses import dataclass
from datetime import datetime, timezone
from pathlib import Path
from typing import Any, Callable

from . import uidump

SCHEMA_VERSION = 1

# DSErrCode [$AF0] values that do NOT represent an error: 0000 (clear) and ffff
# (ROM boot-time initialization transition 0000 -> ffff -> 0000).
AF0_CLEAN_VALUES = frozenset({"0000", "ffff"})

# Known Mac OS System Error codes for clearer diagnostics (AGENTS.md §4).
DSERR_NAMES: dict[str, str] = {
    "0001": "dsBusError",
    "0002": "dsAddressErr",
    "0003": "dsIllInstErr",
    "0004": "dsZeroDivErr",
    "0005": "dsChkErr",
    "0006": "dsOvflowErr",
    "0007": "dsPrivErr",
    "0008": "dsTraceErr",
    "0009": "dsLineAErr",
    "000a": "dsLineFErr",
    "000b": "dsMiscErr",
    "000c": "dsCoreErr",
    "000d": "dsIrqErr",
}

_AF0_LIVE_CAP = "[UI-AUTH] AF0-LIVE CAP"
_AF0_LIVE_RE = re.compile(
    r"\[UI-AUTH\] AF0-LIVE (?:HOLD )?[^\n]*?\b(?:from=(?P<from>[0-9a-fA-F]{4}|none)\s+)?"
    r"(?:to|value)=(?P<v>[0-9a-fA-F]{4})\b"
)
_AF0_BYTES_RE = re.compile(
    r"\[UI-AUTH\] BYTES field=candidate_AF0 address=00000af0 length=2 "
    r"status=1 domain=\d+ hex=(?P<v>[0-9a-fA-F]{4})\b"
)
_AF0_RECEIPT_RE = re.compile(r"\[POWER-RECEIPT\][^\n]*?\bAF0=(?P<v>[0-9a-fA-F]{4})\b")
_DSERR_TAG_RE = re.compile(
    r"\[DSErr\][^\n]*?\b(?:code|value|to|hex)=(?:0x)?(?P<v>[0-9a-fA-F]{4})\b",
    re.IGNORECASE,
)

_LOG_SLICE_RE = re.compile(
    r"\[APP\]|\[DSErr\]|DSErrCode|AF0-LIVE|candidate_AF0|\[POWER-RECEIPT\]|"
    r"\[READY\]|\[BOOT\]|\[NM-TRACE\]|\[NM-QUEUE\]|\] FATAL\b|EXC-NK FATAL|"
    r"^(?:SIG(?:SEGV|BUS|ILL|ABRT|FPE|TRAP))\b|^\[HOST-QUIT\]"
)


@dataclass(frozen=True)
class DSErrSummary:
    """Structured summary of DSErrCode [$AF0] observations."""

    status: str  # "clean" | "error" | "unmeasured"
    codes: list[str]
    samples: list[str]

    def to_dict(self) -> dict[str, Any]:
        return {"status": self.status, "codes": list(self.codes)}


def analyze_dserr(
    log_text: str | None = None,
    *,
    snapshot: Any = None,
) -> DSErrSummary:
    """Analyze DSErrCode [$AF0] readings from log text and/or a UI snapshot.

    Ignores ROM initialization values (``0000`` and ``ffff``, including
    ``0000 -> ffff`` and ``none -> ffff``). Any reading outside ``{0000, ffff}``
    sets ``status = "error"`` and records unique non-clean 4-hex codes in order.
    """
    samples: list[str] = []
    cap_seen = False
    post_cap_confirmed_zero = False
    if log_text:
        for line in log_text.splitlines():
            if _AF0_LIVE_CAP in line:
                cap_seen = True
            for pattern in (_AF0_LIVE_RE, _AF0_BYTES_RE, _AF0_RECEIPT_RE, _DSERR_TAG_RE):
                for match in pattern.finditer(line):
                    val = match.group("v").lower()
                    samples.append(val)
                    if cap_seen and pattern is _AF0_BYTES_RE and val == "0000":
                        post_cap_confirmed_zero = True

    raw = getattr(snapshot, "raw", None) if snapshot is not None else None
    if isinstance(raw, dict):
        dserr_sample = raw.get("dserrCode")
        if isinstance(dserr_sample, dict) and dserr_sample.get("status") == "readable":
            val = dserr_sample.get("valueHex")
            if isinstance(val, str) and re.fullmatch(r"[0-9a-fA-F]{4}", val):
                norm_val = val.lower()
                samples.append(norm_val)
                if norm_val == "0000":
                    post_cap_confirmed_zero = True

    error_codes: list[str] = []
    seen_errors: set[str] = set()
    for val in samples:
        if val not in AF0_CLEAN_VALUES and val not in seen_errors:
            seen_errors.add(val)
            error_codes.append(val)

    if error_codes:
        return DSErrSummary(status="error", codes=error_codes, samples=samples)
    if not samples:
        return DSErrSummary(status="unmeasured", codes=[], samples=[])
    if cap_seen and not post_cap_confirmed_zero:
        # AF0-LIVE hit the 256-line cap and no post-cap exit BYTES / snapshot dserrCode
        # confirmed 0000, so pre-cap 0000 cannot certify clean (ss-screen-verdict.py).
        return DSErrSummary(status="unmeasured", codes=[], samples=samples)
    if samples[-1] == "0000":
        return DSErrSummary(status="clean", codes=[], samples=samples)
    # Only ffff observed (initialization never settled to 0000): unmeasured, not clean.
    return DSErrSummary(status="unmeasured", codes=[], samples=samples)


def extract_log_slice(log_text: str, *, since_line: int = 0) -> str:
    """Extract [APP], [DSErr] / DSErrCode, and lifecycle context lines from the run window."""
    lines = log_text.splitlines()
    window = lines[max(0, since_line):]
    kept = [line for line in window if _LOG_SLICE_RE.search(line)]
    return ("\n".join(kept) + "\n") if kept else ""


def sanitize_step_slug(step: str, *, max_length: int = 48) -> str:
    """Sanitize a step identifier into a safe directory-name slug."""
    cleaned = re.sub(r"[^A-Za-z0-9._-]+", "-", (step or "").strip())
    cleaned = cleaned.strip("-.")
    if not cleaned or cleaned in (".", ".."):
        return "step"
    return cleaned[:max_length].rstrip("-.") or "step"


def _coerce_int(value: Any) -> int | None:
    if isinstance(value, bool) or value is None:
        return None
    if isinstance(value, int):
        return value
    if isinstance(value, str) and value.isdigit():
        return int(value)
    return None


def _coerce_str(value: Any) -> str | None:
    if value is None:
        return None
    text = str(value).strip()
    return text or None


def extract_lease_record(
    lease: Any = None,
    *,
    session: Any = None,
    verify: bool = True,
) -> dict[str, Any]:
    """Extract a normalized lease receipt dict without raising on lost/partial leases."""
    source = lease
    verifier: Callable[[], Any] | None = None

    if session is not None:
        if source is None:
            for attr in ("lease", "identity", "lease_identity", "lease_guard"):
                candidate = getattr(session, attr, None)
                if candidate is not None:
                    source = candidate() if callable(candidate) else candidate
                    break
        for v_attr in ("verify_lease", "check_lease"):
            candidate_v = getattr(session, v_attr, None)
            if callable(candidate_v):
                verifier = candidate_v
                break

    if source is not None:
        if verifier is None and hasattr(source, "verify") and callable(source.verify):
            verifier = source.verify
        # Unwrap LifecycleLeaseGuard.identity unconditionally even when session already
        # supplied verify_lease/check_lease, because identity fields live on .identity.
        identity = getattr(source, "identity", None)
        if identity is not None:
            source = identity

    data: dict[str, Any] = {}
    if isinstance(source, dict):
        data = dict(source)
    elif source is not None:
        to_dict = getattr(source, "to_dict", None)
        if callable(to_dict):
            try:
                maybe = to_dict()
                if isinstance(maybe, dict):
                    data = maybe
            except Exception:
                data = {}
        if not data:
            for attr in ("emu_pid", "emulator_pid", "start", "rundir", "rundir_text",
                         "run_dir", "wrapper_pid", "label", "valid"):
                if hasattr(source, attr):
                    data[attr] = getattr(source, attr)

    emu_pid = _coerce_int(data.get("emu_pid") if "emu_pid" in data else data.get("emulator_pid"))
    start_raw = data.get("start")
    start = _coerce_str(start_raw)
    rundir = _coerce_str(
        data.get("rundir")
        or data.get("rundir_text")
        or data.get("run_dir")
    )
    wrapper_pid = _coerce_int(data.get("wrapper_pid"))
    label = _coerce_str(data.get("label"))

    explicit_valid = data.get("valid")
    has_identity = emu_pid is not None and start is not None and rundir is not None
    valid = bool(explicit_valid) if isinstance(explicit_valid, bool) else has_identity
    if not has_identity:
        valid = False

    if verify and verifier is not None and valid:
        try:
            verifier()
        except Exception:
            valid = False

    return {
        "emu_pid": emu_pid,
        "start": start,
        "rundir": rundir,
        "wrapper_pid": wrapper_pid,
        "label": label,
        "valid": valid,
    }


@dataclass(frozen=True)
class FailureBundle:
    """Result returned by ``capture_failure_bundle``."""

    bundle_dir: Path
    bundle_json_path: Path
    metadata: dict[str, Any]
    artifacts: dict[str, dict[str, Any]]

    def missing_artifacts(self) -> list[str]:
        return [name for name, info in self.artifacts.items() if not info.get("present")]


def _allocate_bundle_dir(artifacts_dir: Path, timestamp_dir: str, slug: str) -> Path:
    bundles_root = artifacts_dir / "failure-bundles"
    bundles_root.mkdir(parents=True, exist_ok=True)
    prefix = f"{timestamp_dir}-"
    highest_seq = 0
    for existing in bundles_root.iterdir():
        name = existing.name
        if not name.startswith(prefix):
            continue
        rest = name[len(prefix):]
        seq_part, _, _ = rest.partition("-")
        if seq_part.isdigit():
            highest_seq = max(highest_seq, int(seq_part))

    for offset in range(1, 1000):
        seq = highest_seq + offset
        candidate = bundles_root / f"{timestamp_dir}-{seq:03d}-{slug}"
        try:
            candidate.mkdir(parents=False, exist_ok=False)
            return candidate
        except FileExistsError:
            continue
    raise RuntimeError(f"could not allocate unique failure bundle dir under {bundles_root}")


def capture_failure_bundle(
    artifacts_dir: Path | str,
    step: str,
    reason: str,
    *,
    verdict_class: str = "FAIL",
    lease: Any = None,
    session: Any = None,
    vnc: Any = None,
    snapshot: Any = None,
    dump_dir: Path | str | None = None,
    snapshot_fn: Callable[[], Any] | None = None,
    snapshot_timeout: float = 2.0,
    screenshot_path: Path | str | None = None,
    log_text: str | None = None,
    log_path: Path | str | None = None,
    log_fn: Callable[[], str] | None = None,
    since_line: int = 0,
    dserr: dict[str, Any] | None = None,
    now: datetime | None = None,
) -> FailureBundle:
    """Capture a self-contained failure bundle with non-fatal partial-artifact degradation.

    Any unreachable sub-artifact (VNC, snapshot, log, lease) records
    ``"present": false`` and ``"error": "..."`` in ``bundle.json`` instead of
    raising and masking the primary failure.
    """
    ts = (now or datetime.now(timezone.utc)).astimezone(timezone.utc)
    created_at_utc = ts.strftime("%Y-%m-%dT%H:%M:%SZ")
    timestamp_dir = ts.strftime("%Y%m%dT%H%M%SZ")
    slug = sanitize_step_slug(step)
    bundle_dir = _allocate_bundle_dir(Path(artifacts_dir), timestamp_dir, slug)

    # Resolve duck-typed session helpers when callers pass a GuestSession-like object.
    prefetched_log_error: str | None = None
    if session is not None:
        if vnc is None:
            vnc = getattr(session, "console", None) or getattr(session, "vnc", None)
        if dump_dir is None:
            dump_dir = getattr(session, "dump_dir", None)
        if snapshot_fn is None:
            sess_snap = getattr(session, "snapshot", None)
            if callable(sess_snap):
                snapshot_fn = sess_snap
        if log_fn is None and log_text is None and log_path is None:
            try:
                sess_log = getattr(session, "log_text", None)
            except Exception as exc:
                sess_log = None
                prefetched_log_error = str(exc) or type(exc).__name__
            if callable(sess_log):
                log_fn = sess_log
            elif isinstance(sess_log, str):
                log_text = sess_log
            elif getattr(session, "log_path", None) is not None:
                log_path = getattr(session, "log_path")

    artifacts: dict[str, dict[str, Any]] = {}

    # 1. Lease receipt (never raises).
    lease_record = extract_lease_record(lease, session=session, verify=True)
    lease_dest = bundle_dir / "lease.json"
    try:
        lease_dest.write_text(json.dumps(lease_record, indent=2, sort_keys=True) + "\n")
        artifacts["lease_json"] = {"path": "lease.json", "present": True, "error": None}
    except Exception as exc:
        artifacts["lease_json"] = {
            "path": "lease.json",
            "present": False,
            "error": str(exc) or type(exc).__name__,
        }

    # 2. Screenshot capture (pre-captured file or VNC capture).
    screenshot_dest = bundle_dir / "screenshot.png"
    try:
        if screenshot_path is not None:
            src = Path(screenshot_path)
            if not src.is_file() or src.stat().st_size == 0:
                raise FileNotFoundError(f"screenshot source missing or empty: {src}")
            shutil.copyfile(src, screenshot_dest)
            artifacts["screenshot"] = {"path": "screenshot.png", "present": True, "error": None}
        elif vnc is not None:
            vnc.capture(str(screenshot_dest))
            if not screenshot_dest.is_file() or screenshot_dest.stat().st_size == 0:
                screenshot_dest.unlink(missing_ok=True)
                raise RuntimeError("VNC capture produced missing or empty screenshot.png")
            artifacts["screenshot"] = {"path": "screenshot.png", "present": True, "error": None}
        else:
            artifacts["screenshot"] = {
                "path": "screenshot.png",
                "present": False,
                "error": "VNC client and screenshot_path unavailable",
            }
    except Exception as exc:
        screenshot_dest.unlink(missing_ok=True)
        artifacts["screenshot"] = {
            "path": "screenshot.png",
            "present": False,
            "error": str(exc) or type(exc).__name__,
        }

    # 3. UI snapshot (use supplied snapshot first; otherwise query snapshot_fn / dump_dir).
    snap_error: str | None = None
    if snapshot is None:
        try:
            if snapshot_fn is not None:
                snapshot = snapshot_fn()
            elif dump_dir is not None:
                snapshot = uidump.snapshot(dump_dir, timeout=snapshot_timeout)
            else:
                snap_error = "snapshot, snapshot_fn, and dump_dir unavailable"
        except Exception as exc:
            snap_error = str(exc) or type(exc).__name__

    # 3a. uidump.txt (Snapshot.render())
    uidump_dest = bundle_dir / "uidump.txt"
    if snapshot is not None:
        try:
            rendered = snapshot.render()
            uidump_dest.write_text(str(rendered).rstrip("\n") + "\n")
            artifacts["uidump_text"] = {"path": "uidump.txt", "present": True, "error": None}
        except Exception as exc:
            uidump_dest.unlink(missing_ok=True)
            artifacts["uidump_text"] = {
                "path": "uidump.txt",
                "present": False,
                "error": str(exc) or type(exc).__name__,
            }
    else:
        artifacts["uidump_text"] = {
            "path": "uidump.txt",
            "present": False,
            "error": snap_error or "snapshot unavailable",
        }

    # 3b. snapshot.json (Snapshot.raw)
    snap_json_dest = bundle_dir / "snapshot.json"
    if snapshot is not None:
        try:
            raw = getattr(snapshot, "raw", None)
            if raw is None and isinstance(snapshot, dict):
                raw = snapshot
            if raw is None:
                raise ValueError("snapshot has no raw payload")
            snap_json_dest.write_text(json.dumps(raw, indent=2, sort_keys=True) + "\n")
            artifacts["snapshot_json"] = {"path": "snapshot.json", "present": True, "error": None}
        except Exception as exc:
            snap_json_dest.unlink(missing_ok=True)
            artifacts["snapshot_json"] = {
                "path": "snapshot.json",
                "present": False,
                "error": str(exc) or type(exc).__name__,
            }
    else:
        artifacts["snapshot_json"] = {
            "path": "snapshot.json",
            "present": False,
            "error": snap_error or "snapshot unavailable",
        }

    # 4. Log slice ([APP] and [DSErr] / DSErrCode lines from current run window).
    resolved_log: str | None = log_text
    log_error: str | None = prefetched_log_error
    if resolved_log is None:
        try:
            if log_fn is not None:
                resolved_log = log_fn()
            elif log_path is not None:
                lp = Path(log_path)
                if not lp.is_file():
                    raise FileNotFoundError(f"boot log missing: {lp}")
                resolved_log = lp.read_text(errors="replace")
            else:
                log_error = "log_text, log_fn, and log_path unavailable"
        except Exception as exc:
            log_error = str(exc) or type(exc).__name__

    log_dest = bundle_dir / "log_slice.txt"
    if resolved_log is not None:
        try:
            sliced = extract_log_slice(resolved_log, since_line=since_line)
            log_dest.write_text(sliced)
            artifacts["log_slice"] = {"path": "log_slice.txt", "present": True, "error": None}
        except Exception as exc:
            log_dest.unlink(missing_ok=True)
            artifacts["log_slice"] = {
                "path": "log_slice.txt",
                "present": False,
                "error": str(exc) or type(exc).__name__,
            }
    else:
        artifacts["log_slice"] = {
            "path": "log_slice.txt",
            "present": False,
            "error": log_error or "log unavailable",
        }

    # 5. DSErr summary + bundle.json
    if dserr is not None:
        dserr_dict = {
            "status": str(dserr.get("status", "unmeasured")),
            "codes": [str(c).lower() for c in (dserr.get("codes") or [])],
        }
    else:
        dserr_dict = analyze_dserr(resolved_log, snapshot=snapshot).to_dict()

    metadata: dict[str, Any] = {
        "schema_version": SCHEMA_VERSION,
        "created_at_utc": created_at_utc,
        "step": step,
        "reason": reason,
        "verdict_class": verdict_class,
        "dserr": dserr_dict,
        "lease": lease_record,
        "artifacts": artifacts,
    }
    bundle_json_path = bundle_dir / "bundle.json"
    bundle_json_path.write_text(json.dumps(metadata, indent=2, sort_keys=True) + "\n")

    return FailureBundle(
        bundle_dir=bundle_dir,
        bundle_json_path=bundle_json_path,
        metadata=metadata,
        artifacts=artifacts,
    )
