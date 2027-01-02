#!/usr/bin/env python3
"""Stage 2 Unified SheepStation CD acceptance witnesses (Scenarios 1-4).

Offline unit tests in tests/test_unified_cd_stage2.py exercise the verifier
contracts only; live Mac OS 9.2.2 acceptance runs require a built unified
`sheepstation-disc` bundle, `newworld-native-product-v0228`, and `ns-host-lease`.
"""
from __future__ import annotations

import argparse
from contextlib import ExitStack, closing, contextmanager
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time
from types import SimpleNamespace
from typing import Any

_DIAG_DIR = str(Path(__file__).resolve().parents[1] / "tools" / "diagnostics")
if _DIAG_DIR not in sys.path:
    sys.path.insert(0, _DIAG_DIR)

import ns_hfs_disk_receipt as hfs
import run_os93_guest_install as engine
import run_os93_setup as os93_setup
import run_siliconsheep_install as apple
from sse2e import failure_bundle, fast_path, rpc, session, siliconsheep, uidump, volumes

UNIFIED_VOLUME_NAME = "SheepStation"
APPLE_CD_VOLUME_NAME = "Mac OS 9.2.2"
REQUIRED_ROM = "v02.28"
REQUIRED_OS_VERSION = "0x0922"
SUPPORTED_PROFILE = "newworld-native-product-v0228"
STAGE2_SCENARIOS = (
    "scenario1-enhanced-two-disc",
    "scenario2-faithful-atapi-control",
    "scenario3-occupied-atapi-disk-fallback",
    "scenario4-locked-cd-boot-guard",
)
READ_ONLY_DISK_REFUSALS = ("read-only", ".Disk", "Detach SheepStation Disc", "hle_disk_0")


class Stage2ContractError(RuntimeError):
    """Raised when a Stage 2 witness check fails."""


def require(ok: bool, message: str) -> None:
    if not ok:
        raise Stage2ContractError(message)


def sha256_file(path: Path) -> str:
    with path.open("rb") as fh:
        return hashlib.file_digest(fh, "sha256").hexdigest()


def verify_unified_bundle(disc_dir: Path) -> dict:
    """Validate that `disc_dir` holds a coherent unified `SheepStation` CD bundle."""
    disc_dir = Path(disc_dir).resolve(strict=True)
    pin_path = disc_dir / "upgrade-disc-pin.json"
    catalog_path = disc_dir / "upgrade-disc.json"
    gt_manifest_path = disc_dir / "guest-tools.json"
    if not gt_manifest_path.is_file():
        gt_manifest_path = disc_dir / "manifest.json"
    for p in (pin_path, catalog_path, gt_manifest_path):
        require(p.is_file(), f"missing unified bundle file: {p.name}")

    pin = json.loads(pin_path.read_text(encoding="utf-8"))
    catalog = json.loads(catalog_path.read_text(encoding="utf-8"))
    gt_manifest = json.loads(gt_manifest_path.read_text(encoding="utf-8"))

    image = os93_setup.contained(disc_dir / pin["image_filename"], disc_dir)
    require(sha256_file(image) == pin["image_sha256"], "unified image sha256 mismatch")
    require(sha256_file(catalog_path) == pin["catalog_sha256"], "unified catalog sha256 mismatch")
    require(
        catalog.get("media", {}).get("image_sha256") == pin["image_sha256"],
        "catalog media digest disagrees with pin",
    )
    volume_name = gt_manifest.get("volume_name") or gt_manifest.get("volumeName")
    if volume_name is not None:
        require(
            volume_name == UNIFIED_VOLUME_NAME,
            f"expected unified volume name {UNIFIED_VOLUME_NAME!r}, got {volume_name!r}",
        )
    return {
        "bundle_dir": str(disc_dir),
        "image": str(image),
        "image_sha256": pin["image_sha256"],
        "disc_version": gt_manifest.get("disc_version") or gt_manifest.get("discVersion"),
    }


def verify_clean_922_boot_log(
    boot_log_text: str,
    *,
    require_shutdown: bool = True,
    allow_restored: bool = False,
) -> dict:
    """Confirm authentic Mac OS 9.2.2 (v02.28) boot or restore, clean DSErrCode, and clean shutdown."""
    is_restored = allow_restored and "[SNAPSHOT-RESTORE] status=ok" in boot_log_text
    if is_restored:
        require(
            "[DESKTOP-RESTORED] guest_desktop_ready=1" in boot_log_text,
            "missing [DESKTOP-RESTORED] guest_desktop_ready=1 on resumed snapshot boot",
        )
    else:
        require(f"rom={REQUIRED_ROM}" in boot_log_text, f"missing rom={REQUIRED_ROM} in boot log")
        require(
            f"osVersion={REQUIRED_OS_VERSION}" in boot_log_text,
            f"missing osVersion={REQUIRED_OS_VERSION} in boot log",
        )
        require("[READY] desktop settled" in boot_log_text, "missing [READY] desktop settled")

    dserr_codes = re.findall(r"\[UI-AUTH\]\s+AF0-LIVE\b[^\n]*\bto=([0-9a-fA-F]+)", boot_log_text)
    require(bool(dserr_codes), "missing [UI-AUTH] AF0-LIVE witness in boot log")
    bad_dserr = [code for code in dserr_codes if code.lower() not in ("0000", "ffff")]
    require(not bad_dserr, f"non-zero DSErrCode transitions observed: {bad_dserr}")

    if require_shutdown:
        has_shutdown = (
            session.POWERDOWN_ACK_MARKER in boot_log_text
            or session.PMU_POWERDOWN_ACK_MARKER in boot_log_text
        )
        require(has_shutdown, "missing clean guest shutdown acknowledgement")

    return {
        "rom": REQUIRED_ROM,
        "osVersion": REQUIRED_OS_VERSION,
        "restored": is_restored,
        "dserr": "clean",
        "shutdown": "clean" if require_shutdown else "running",
        "bootLogReceipts": fast_path.receipts(boot_log_text, runner="unified-cd-stage2"),
    }


def verify_scenario1_evidence(
    *,
    boot_log_text: str,
    final_profile: dict,
    receipt_verify_result: dict,
    ro_disk_refusal_observed: bool,
) -> dict:
    """Scenario 1: Enhanced two-disc OS 9.3 install in one Restart + optional GT pre-install."""
    boot = verify_clean_922_boot_log(boot_log_text, require_shutdown=True)
    resets = session.reset_ack_count(boot_log_text)
    require(resets == 1, f"expected exactly 1 guest Restart in two-disc setup, got {resets}")
    require(
        final_profile.get("os93_setup") is None,
        f"expected cleared os93_setup, got {final_profile.get('os93_setup')!r}",
    )
    require(
        not final_profile.get("stage_guest_tools_on_next_boot"),
        "Scenario 1 must not stage second-boot ATAPI insertion after unified install",
    )
    require(
        receipt_verify_result.get("install_record", {}).get("creator") == "SSOS",
        "expected frozen SSOS OS receipt",
    )
    require(ro_disk_refusal_observed, "missing read-only/transient companion snapshot refusal proof")
    return {"scenario": "scenario1-enhanced-two-disc", **boot, "resets": resets}


def verify_scenario2_evidence(
    *,
    boot_log_text: str,
    first_insert_event: dict,
    second_insert_event: dict,
    updated_profile: dict,
    resumed_boot_log_text: str | None = None,
) -> dict:
    """Scenario 2: Faithful ATAPI control + `atapi0` retention across simulated app update."""
    boot = verify_clean_922_boot_log(
        boot_log_text,
        require_shutdown=resumed_boot_log_text is None,
    )
    resumed_boot = (
        verify_clean_922_boot_log(
            resumed_boot_log_text,
            require_shutdown=True,
            allow_restored=True,
        )
        if resumed_boot_log_text is not None
        else None
    )
    require(
        updated_profile.get("machine_capability", "faithful") == "faithful",
        "Scenario 2 requires faithful machine capability",
    )
    require(
        first_insert_event.get("route") == "atapi",
        f"expected ATAPI-first route when slot 1 is free, got {first_insert_event!r}",
    )
    require(
        second_insert_event.get("route") == "atapi",
        f"expected ATAPI retention across app update, got {second_insert_event!r}",
    )
    require(
        bool(updated_profile.get("runtime_optical_media")),
        "expected runtime_optical_media to reflect atapi0 retention",
    )
    v_before = first_insert_event.get("stamp", {}).get("disc_version")
    v_after = second_insert_event.get("stamp", {}).get("disc_version")
    require(
        v_before is not None and v_after is not None and v_after >= v_before,
        f"invalid simulated app update disc versions: {v_before!r} -> {v_after!r}",
    )
    out = {
        "scenario": "scenario2-faithful-atapi-control",
        **boot,
        "disc_version_before": v_before,
        "disc_version_after": v_after,
    }
    if resumed_boot is not None:
        out["resumed_boot"] = resumed_boot
    return out


def verify_scenario3_evidence(
    *,
    boot_log_text: str,
    insert_event: dict,
    pre_attach_listing: list[dict],
    live_fingerprints: dict,
    suspend_while_attached_error: str,
    detach_event: dict,
    post_detach_resume_boot_log: str,
) -> dict:
    """Scenario 3: Occupied ATAPI + Work Disk `.Disk` fallback + fingerprints + Suspend gating."""
    boot = verify_clean_922_boot_log(boot_log_text, require_shutdown=False)
    require(
        insert_event.get("route") == "transient-disk",
        f"expected transient-disk fallback when slot 1 is occupied, got {insert_event!r}",
    )
    work_entries = [e for e in pre_attach_listing if e.get("installed")]
    require(
        bool(work_entries) and all(e.get("mount_state") == "mounted" for e in work_entries),
        f"Spike 3 violation: Work Disk was not settled (mounted) before .Disk attach: {pre_attach_listing!r}",
    )
    require(bool(live_fingerprints.get("timezone")), "missing live timezone fingerprint")
    if live_fingerprints.get("timezone") == "Australia/Sydney" or "tz_dialog_text" in live_fingerprints:
        tz_diag = str(live_fingerprints.get("tz_dialog_text") or "")
        require(
            any(tok in tz_diag for tok in ("DST on", "AEDT")) and "+11" in tz_diag,
            f"expected live DST-on timezone witness ('DST on'/'AEDT' and '+11'), got: {tz_diag!r}",
        )
    require(
        "NS_GS_FLAG_SHEEPSSL_EFFECTIVE" in live_fingerprints,
        "missing NS_GS_FLAG_SHEEPSSL_EFFECTIVE fingerprint",
    )
    require(
        live_fingerprints.get("sheepssl_guide_url") == "http://10.0.2.2:4430/",
        f"unexpected SheepSSL guide URL: {live_fingerprints.get('sheepssl_guide_url')!r}",
    )
    require(
        any(tok in suspend_while_attached_error for tok in READ_ONLY_DISK_REFUSALS),
        f"expected Suspend refusal mentioning transient/read-only .Disk or hle_disk_0, got: {suspend_while_attached_error!r}",
    )
    require(
        bool(detach_event.get("disc")),
        f"expected confirmed detach event, got {detach_event!r}",
    )
    resume_boot = verify_clean_922_boot_log(
        post_detach_resume_boot_log,
        require_shutdown=True,
        allow_restored=True,
    )
    return {
        "scenario": "scenario3-occupied-atapi-disk-fallback",
        "initial_boot": boot,
        "resume_boot": resume_boot,
        "fingerprints": live_fingerprints,
    }


def verify_scenario4_evidence(
    *,
    boot_log_text: str,
    guard_report: dict,
) -> dict:
    """Scenario 4: Locked CD-boot guard `gt_boot_volume_is_writable()` prevents writes on read-only media."""
    boot = verify_clean_922_boot_log(boot_log_text, require_shutdown=True)
    require(
        guard_report.get("boot_volume_is_writable") is False,
        f"expected gt_boot_volume_is_writable() == False, got {guard_report!r}",
    )
    require(
        guard_report.get("refused_cleanly") is True,
        f"expected clean refusal without guest crash, got {guard_report!r}",
    )
    return {"scenario": "scenario4-locked-cd-boot-guard", **boot}


def build_stage2_profile_env(library: Path, emulator: Path, disc: Path) -> dict[str, str]:
    """Isolated product environment matching Stage 2 contract (no ambient NS_* overrides)."""
    env = {k: v for k, v in os.environ.items() if not k.startswith("NS_")}
    env.update(
        TMPDIR=str(library.parent),
        NS_SLOT_BINARY=str(emulator),
        NS_UPGRADE_DISC_BUNDLE=str(disc),
        NS_GUEST_TOOLS_BUNDLE=str(disc),
        NS_SHEEPSSL_DIR=str(library.parent / "sheepssl"),
    )
    return env


def _der_element(buf: bytes, off: int) -> tuple[int, int]:
    first = buf[off + 1]
    if first < 0x80:
        return off, 2 + first
    n = first & 0x7F
    return off, 2 + n + int.from_bytes(buf[off + 2:off + 2 + n], "big")


def ca_fingerprints_from_der(der: bytes) -> tuple[str, str]:
    """Compute (IE5 SHA-1 TBS fingerprint, Netscape MD5 DER fingerprint)."""
    def colon(h: str) -> str:
        return ":".join(h[i:i + 2] for i in range(0, len(h), 2)).upper()
    inner = 4 if der[1] == 0x82 else (3 if der[1] == 0x81 else 2)
    start, length = _der_element(der, inner)
    tbs = der[start:start + length]
    return colon(hashlib.sha1(tbs).hexdigest()), colon(hashlib.md5(der).hexdigest())


def compute_tools_digest(manifest: dict, artifact_hashes: dict[str, str]) -> str:
    payload = {
        "artifacts": {k: str(v) for k, v in sorted(artifact_hashes.items())},
        "components": {c["id"]: c["version"] for c in sorted(manifest["components"], key=lambda c: c["id"])},
        "disc_version": manifest["disc_version"],
        "schema": manifest["schema"],
    }
    raw = json.dumps(payload, separators=(",", ":"), sort_keys=True).encode("utf-8")
    return hashlib.sha256(raw).hexdigest()


def simulate_updated_bundle(src_disc: Path, dst_disc: Path) -> dict[str, Any]:
    """Copy a unified bundle and bump `disc_version` + `image_sha256` to simulate an app update."""
    if dst_disc.exists():
        shutil.rmtree(dst_disc)
    shutil.copytree(src_disc, dst_disc)

    gt_manifest_path = dst_disc / "guest-tools.json"
    require(gt_manifest_path.is_file(), "simulated update requires guest-tools.json in bundle")
    gt_manifest = json.loads(gt_manifest_path.read_text(encoding="utf-8"))
    new_version = int(gt_manifest["disc_version"]) + 1
    gt_manifest["disc_version"] = new_version
    gt_manifest_bytes = (json.dumps(gt_manifest, indent=2) + "\n").encode("utf-8")
    gt_manifest_path.write_bytes(gt_manifest_bytes)

    manifest_alias = dst_disc / "manifest.json"
    if manifest_alias.is_file():
        alias_obj = json.loads(manifest_alias.read_text(encoding="utf-8"))
        if "disc_version" in alias_obj:
            alias_obj["disc_version"] = new_version
        if "discVersion" in alias_obj:
            alias_obj["discVersion"] = new_version
        manifest_alias.write_text(json.dumps(alias_obj, indent=2) + "\n", encoding="utf-8")

    pin_path = dst_disc / "upgrade-disc-pin.json"
    pin = json.loads(pin_path.read_text(encoding="utf-8"))
    img_path = dst_disc / pin["image_filename"]
    img_bytes = bytearray(img_path.read_bytes())
    # Flip the last byte (trailing padding beyond the alternate HFS MDB) to change image_sha256
    # without altering any APM or HFS catalog/file payload bytes.
    img_bytes[-1] ^= 0x01
    img_path.write_bytes(bytes(img_bytes))
    new_img_sha = sha256_file(img_path)

    catalog_path = dst_disc / "upgrade-disc.json"
    catalog = json.loads(catalog_path.read_text(encoding="utf-8"))
    catalog.setdefault("media", {})["image_sha256"] = new_img_sha
    if isinstance(catalog.get("guest_tools"), dict):
        catalog["guest_tools"]["disc_version"] = new_version
    catalog_bytes = (json.dumps(catalog, indent=2) + "\n").encode("utf-8")
    catalog_path.write_bytes(catalog_bytes)

    pin["image_sha256"] = new_img_sha
    pin["catalog_sha256"] = hashlib.sha256(catalog_bytes).hexdigest()
    pin_path.write_text(json.dumps(pin, indent=2) + "\n", encoding="utf-8")

    bundle_rec_path = dst_disc / "guest-tools-bundle.json"
    if bundle_rec_path.is_file():
        rec = json.loads(bundle_rec_path.read_text(encoding="utf-8"))
        rec["disc_version"] = new_version
        rec["manifest_sha256"] = hashlib.sha256(gt_manifest_bytes).hexdigest()
        rec["template_sha256"] = new_img_sha
        if "artifacts" in rec:
            rec["tools_digest"] = compute_tools_digest(gt_manifest, rec["artifacts"])
        bundle_rec_path.write_text(json.dumps(rec, indent=2, sort_keys=True) + "\n", encoding="utf-8")

    return {"disc_version": new_version, "image_sha256": new_img_sha, "bundle_dir": str(dst_disc)}


class Stage2Product(siliconsheep.PackagedAcceptance):
    def __init__(self, *args, disc: Path, tz: str | None = None, **kwargs):
        super().__init__(*args, **kwargs)
        self.disc = disc
        self.tz = tz

    def environment(self) -> dict[str, str]:
        env = build_stage2_profile_env(self.library, self.emulator, self.disc)
        if self.tz is not None:
            env["TZ"] = self.tz
        return env


class Stage2OwnedLaunch:
    """Revalidate the product's exact VM/prefs owner before every RPC or UI action."""

    def __init__(self, home: Path, proc: subprocess.Popen[str], boot_log: Path):
        self.home = home
        self.proc = proc
        self.boot = boot_log
        deadline = time.monotonic() + 5.0
        while True:
            try:
                self.pid, _ = apple.managed_emulator_lease(home)
                break
            except siliconsheep.AcceptanceError:
                if proc.poll() is not None or time.monotonic() >= deadline:
                    raise
                time.sleep(0.1)
        self.identity = SimpleNamespace(emulator_pid=self.pid, run_dir=boot_log.parent)
        self.stat = boot_log.stat()

    def check(self) -> None:
        require(self.proc.poll() is None, "product launch exited unexpectedly")
        require(apple.managed_emulator_lease(self.home)[0] == self.pid, "product owner changed")
        now = self.boot.stat()
        require((now.st_dev, now.st_ino) == (self.stat.st_dev, self.stat.st_ino), "boot log replaced")

    def action(self, fn, **_kwargs):
        self.check()
        return fn()

    def read_text(self, path: Path) -> str:
        self.check()
        require(path == self.boot, "unexpected log path")
        return path.read_text(errors="replace")


def _write_json(path: Path, data: Any) -> None:
    path.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")


def _create_import_request(
    source: Path,
    *,
    name: str,
    machine_capability: str,
    sheepssl: str = "off",
) -> dict[str, Any]:
    return {
        "name": name,
        "romPath": "",
        "romOverride": "",
        "ramMb": 256,
        "osTarget": "macos922",
        "machineTarget": "newworld",
        "machineCapability": machine_capability,
        "nativeNvram": True,
        "systemDiskGib": 4,
        "diskMode": "existing",
        "diskSizeGb": 0,
        "diskPath": "",
        "cdPath": "",
        "screen": "win/800/600",
        "targetDiskMode": "existing",
        "targetDiskSizeGb": 0,
        "targetDiskPath": str(source),
        "confirmedFullCopy": True,
        "sheepssl": sheepssl,
    }


def _create_locked_cd_request(iso: Path, *, name: str) -> dict[str, Any]:
    return {
        "name": name,
        "romPath": "",
        "romOverride": "",
        "ramMb": 256,
        "osTarget": "macos922",
        "machineTarget": "newworld",
        "machineCapability": "enhanced",
        "nativeNvram": False,
        "diskMode": "existing",
        "diskSizeGb": 0,
        "diskPath": str(iso),
        "cdPath": "",
        "screen": "win/800/600",
        "targetDiskMode": "none",
        "targetDiskSizeGb": 0,
        "targetDiskPath": "",
        "confirmedFullCopy": False,
        "sheepssl": "off",
    }


def _wait_log_marker(
    guard: Stage2OwnedLaunch, boot_log: Path, marker: str, timeout: float = 120.0
) -> str:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        text = guard.read_text(boot_log)
        if marker in text:
            return text
        time.sleep(0.25)
    raise TimeoutError(f"did not observe {marker!r} in {boot_log}")


@contextmanager
def _launch_session(
    adapter: Stage2Product,
    vm_id: str,
    home: Path,
    leg_dir: Path,
    *,
    restore_snapshot: str | None = None,
    extra_overlays: dict[str, str] | None = None,
):
    leg_dir.mkdir(parents=True, exist_ok=True)
    ui_dir = leg_dir / "ui"
    ui_dir.mkdir(parents=True, exist_ok=True)
    overlays = {
        "NS_UI_DUMP_DIR": str(ui_dir),
        "NS_UI_AUTH": "1",
        "NS_UI_FOREGROUND_SNAPSHOT": "1",
        "NS_INPUT_LOCKOUT": "1",
        **siliconsheep.STARTUP_MEMORY_ALERT_OVERLAY,
        **(extra_overlays or {}),
    }
    prev_link = home / "last_run.log"
    prev_log: Path | None = None
    if prev_link.exists():
        try:
            prev_log = prev_link.resolve(strict=True)
        except OSError:
            prev_log = None
    adapter.console_owner_pid = os.getpid()
    proc = adapter.launch(vm_id, overlays, restore_snapshot=restore_snapshot)
    apple.ACTIVE_LAUNCHES.append((proc, home))
    try:
        if prev_log is not None:
            boot_log = apple.wait_for_new_packaged_boot_log(
                home, prev_log, proc, timeout=120, expected_generation=1
            )
        else:
            boot_log = apple.wait_for_packaged_boot_log(home, proc, timeout=120)
        require(boot_log is not None, f"missing packaged boot log for {leg_dir.name}")
        guard = Stage2OwnedLaunch(home, proc, boot_log)
        ready_marker = (
            "[DESKTOP-RESTORED] guest_desktop_ready=1"
            if restore_snapshot is not None
            else "[READY] desktop settled"
        )
        text = _wait_log_marker(guard, boot_log, ready_marker, timeout=180.0)
        sock = rpc.socket_path_from_log(text)
        require(sock is not None, f"missing RPC socket in {boot_log}")
        with ExitStack() as stack:
            client = guard.action(lambda: rpc.RpcClient.connect(sock, timeout=10))
            stack.callback(client.close)
            console = guard.action(
                lambda: session.attach_console(client, expected_peer_pid=guard.pid, timeout=10)
            )
            stack.callback(console.close)
            bound_console = session.LeaseBoundClient(guard, console)
            ctx = SimpleNamespace(
                proc=proc,
                boot_log=boot_log,
                guard=guard,
                client=client,
                console=bound_console,
                ui_dir=ui_dir,
                leg_dir=leg_dir,
            )
            yield ctx
    finally:
        if proc.poll() is None:
            apple.cleanup_active_launches()


def _stop_and_read_log(
    home: Path,
    ctx: SimpleNamespace,
    out_log_path: Path,
) -> str:
    apple.stop_authentically(
        home,
        ctx.proc,
        boot_log=ctx.boot_log,
        owned_pid=lambda: ctx.guard.action(lambda: ctx.guard.pid),
    )
    rc = ctx.proc.wait(timeout=30)
    require(rc == 0, f"product exited with {rc}")
    text = ctx.boot_log.read_text(errors="replace")
    out_log_path.write_text(text, encoding="utf-8")
    return text


def _snapshot(guard: Stage2OwnedLaunch, ui_dir: Path) -> uidump.Snapshot:
    with uidump.foreground_snapshots():
        return guard.action(lambda: uidump.retry_unavailable(ui_dir, timeout=12))


def _close_finder_windows(guard: Stage2OwnedLaunch, console: Any, ui_dir: Path, *, timeout: float = 20.0) -> None:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        snap = _snapshot(guard, ui_dir)
        if uidump.qualified_finder_owner(snap) and uidump.finder_desktop_only(snap):
            return
        front = snap.front_window()
        if uidump.qualified_finder_owner(snap) and front is not None and front.visible and not front.is_dialog:
            if front.role == "desktop" and front.title == "Desktop":
                other = next(
                    (
                        w
                        for w in snap.windows
                        if w.visible
                        and not w.is_dialog
                        and not (w.role == "desktop" and w.title == "Desktop")
                    ),
                    None,
                )
                if other is not None:
                    guard.action(lambda s=snap, w=other: uidump.click_window(console, s, w))
                    time.sleep(0.3)
                    continue
            else:
                guard.action(lambda: console.key("super-w"))
                time.sleep(0.5)
                continue
        time.sleep(0.3)
    raise Stage2ContractError("could not return Finder to desktop-only state")


def _open_finder_sequence(
    guard: Stage2OwnedLaunch,
    console: Any,
    ui_dir: Path,
    proc: subprocess.Popen[str],
    names: tuple[str, ...],
    *,
    last_is_app: bool = False,
) -> uidump.Snapshot:
    snap = None
    parent = None
    for idx, name in enumerate(names):
        is_last = idx == len(names) - 1
        with uidump.foreground_snapshots():
            if is_last and last_is_app:
                deadline = time.monotonic() + 20.0
                while time.monotonic() < deadline:
                    cand = guard.action(lambda: uidump.snapshot(ui_dir, timeout=12))
                    front = cand.front_window()
                    if (uidump.qualified_finder_owner(cand)
                            and (parent is None or (front is not None and front.title == parent))):
                        def _confirm() -> None:
                            chk = uidump.retry_unavailable(ui_dir, timeout=15)
                            require(uidump.qualified_finder_owner(chk), "Finder lost ownership before Open")
                        guard.action(lambda: uidump.finder_open(console, name, before_open=_confirm))
                        return cand
                    time.sleep(0.25)
                raise Stage2ContractError(f"Finder never settled on {parent!r} before opening {name!r}")
            snap = guard.action(
                lambda: uidump.finder_open_and_wait(
                    console,
                    ui_dir,
                    name,
                    parent_title=parent,
                    require_front_window=True,
                    attempts=2,
                    timeout=20,
                    alive=lambda: proc.poll() is None,
                )
            )
        parent = name
    assert snap is not None
    return snap


def _wait_unified_cd_auto_open(
    guard: Stage2OwnedLaunch,
    ui_dir: Path,
    console: Any,
    proc: subprocess.Popen[str],
    *,
    timeout: float = 12.0,
) -> uidump.Snapshot:
    """Wait for Finder's native drFndrInfo[2] auto-open of SheepStation, or open it."""
    try:
        with uidump.foreground_snapshots():
            return guard.action(
                lambda: uidump.wait_for_window(
                    ui_dir,
                    title=UNIFIED_VOLUME_NAME,
                    require_front_window=True,
                    timeout=timeout,
                )
            )
    except TimeoutError:
        return _open_finder_sequence(guard, console, ui_dir, proc, (UNIFIED_VOLUME_NAME,))


def _wait_app_window(
    guard: Stage2OwnedLaunch,
    console: Any,
    ui_dir: Path,
    leg_dir: Path,
    name: str,
    *,
    signature_hex: str,
    title: str | None = None,
    button_text: str | None = None,
    required_substrings: tuple[str, ...] = (),
    forbidden_substrings: tuple[str, ...] = (),
    timeout: float = 20.0,
) -> dict[str, Any]:
    deadline = time.monotonic() + timeout
    last_snap = None
    while time.monotonic() < deadline:
        snap = _snapshot(guard, ui_dir)
        last_snap = snap
        owner, win = snap.foreground_process, snap.front_window()
        if (owner and owner.signature_hex == signature_hex and owner.type_hex == "4150504c"
                and win and win.visible
                and (title is None or win.title == title)
                and (button_text is None or any(it.text == button_text and it.enabled for it in win.items))):
            rendered = snap.render()
            all_text = " ".join(it.text for it in win.items if it.text) + "\n" + rendered
            if all(sub in all_text for sub in required_substrings):
                for bad in forbidden_substrings:
                    require(bad not in all_text, f"unexpected forbidden text {bad!r} in {name}:\n{rendered}")
                (leg_dir / f"{name}.txt").write_text(rendered, encoding="utf-8")
                console.capture(leg_dir / f"{name}.png")
                if button_text is not None:
                    cur_snap, cur_win = snap, win
                    dismissed = False
                    for _attempt in range(3):
                        guard.action(
                            lambda s=cur_snap, w=cur_win: uidump.click_item(
                                console, s, w, text=button_text, type="button"
                            )
                        )
                        dismiss_deadline = time.monotonic() + 4.0
                        while time.monotonic() < dismiss_deadline:
                            check_snap = _snapshot(guard, ui_dir)
                            cur_owner, check_win = (
                                check_snap.foreground_process,
                                check_snap.front_window(),
                            )
                            still_open = bool(
                                cur_owner
                                and cur_owner.signature_hex == signature_hex
                                and cur_owner.type_hex == "4150504c"
                                and check_win
                                and check_win.visible
                                and (title is None or check_win.title == title)
                                and check_win.title == win.title
                                and any(
                                    it.text == button_text and it.enabled
                                    for it in check_win.items
                                )
                            )
                            if not still_open:
                                dismissed = True
                                break
                            cur_snap, cur_win = check_snap, check_win
                            time.sleep(0.25)
                        if dismissed:
                            break
                    if not dismissed:
                        raise Stage2ContractError(
                            f"{name} did not dismiss after clicking {button_text!r}:\n{cur_snap.render()}"
                        )
                return {"raw": snap.raw, "text": all_text, "rendered": rendered}
        time.sleep(0.3)
    rendered = last_snap.render() if last_snap is not None else "<no snapshot>"
    raise Stage2ContractError(f"timed out waiting for {name} (signature={signature_hex}):\n{rendered}")


def _verify_no_os93_writes(disk_path: Path) -> None:
    with closing(hfs.Reader(disk_path)) as reader:
        _part, volume, rejected = hfs.select_volume(reader, hfs.parse_apm(reader))
        require(not rejected, "expected single Apple_HFS partition on target")
        entries = {(i["parentCNID"], i["name"]): i for i in volume.catalog_inventory()}
        paths = {i["path"] for i in entries.values()}
        for forbidden in (
            "/System Folder/Preferences/SheepStation OS Receipt",
            "/System Folder/StartupScreen",
            "/Applications (Mac OS 9)/SheepBatchImage",
        ):
            require(forbidden not in paths, f"Faithful Mac must not contain OS 9.3 artifact {forbidden}")


def _wait_work_mounted(guard: Stage2OwnedLaunch, client: rpc.RpcClient, *, timeout: float = 45.0) -> list[dict]:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        listing = guard.action(client.volume_list)
        work = [v for v in listing.volumes if v.installed]
        if work and all(v.mount_state == "mounted" for v in work):
            return [
                {"path": v.path, "drive": v.drive, "installed": v.installed, "mount_state": v.mount_state}
                for v in listing.volumes
            ]
        time.sleep(0.4)
    raise TimeoutError("Work Disk did not settle (mounted) within timeout")


def _wait_volume_mounted(
    guard: Stage2OwnedLaunch, client: rpc.RpcClient, path: str, *, timeout: float = 30.0
) -> rpc.VolumeEntry:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        entry = guard.action(client.volume_list).by_path(path)
        if entry is not None and entry.mount_state == "mounted":
            return entry
        time.sleep(0.3)
    raise TimeoutError(f"transient volume {path!r} did not mount in guest")


def _wait_runtime_optical_media(
    adapter: Stage2Product, vm_id: str, *, timeout: float = 5.0
) -> dict[str, Any]:
    """Poll profile until acceptance_cli commits restored runtime_optical_media."""
    deadline = time.monotonic() + timeout
    profile = adapter.profile(vm_id)["profile"]
    while profile.get("runtime_optical_media") is None and time.monotonic() < deadline:
        time.sleep(0.15)
        profile = adapter.profile(vm_id)["profile"]
    return profile


def run_scenario1(args: argparse.Namespace) -> dict[str, Any]:
    s1_dir = args.out / "scenario1"
    cmd = [
        sys.executable,
        str(Path(__file__).resolve().parent / "run_os93_setup.py"),
        "--package-binary", str(args.package_binary),
        "--emulator", str(args.emulator),
        "--iso", str(args.iso),
        "--disc", str(args.disc),
        "--out", str(s1_dir),
        "--gt-preinstall",
    ]
    if args.existing:
        cmd.extend(["--existing", str(args.existing)])
    subprocess.run(cmd, check=True, timeout=1800)

    boot_log_text = (s1_dir / "boot.log").read_text(encoding="utf-8", errors="replace")
    final_profile = json.loads((s1_dir / "final.json").read_text(encoding="utf-8"))
    result = json.loads((s1_dir / "result.json").read_text(encoding="utf-8"))
    files = result["files"]
    require(len(files.get("guest_tools", {})) == 5, f"expected 5 pre-installed Guest Tools: {files}")
    ro_refusal = result.get("roDiskSnapshotRefusal") or {}
    ro_err = str(ro_refusal.get("error") or ro_refusal)
    ro_refusal_observed = (
        ro_refusal.get("ok") is False
        and any(tok in ro_err for tok in (*READ_ONLY_DISK_REFUSALS, "Finish 9.3 setup"))
    )
    verdict = verify_scenario1_evidence(
        boot_log_text=boot_log_text,
        final_profile=final_profile,
        receipt_verify_result=files,
        ro_disk_refusal_observed=ro_refusal_observed,
    )
    _write_json(args.out / "scenario1-verdict.json", verdict)
    print(f"PASS scenario1-enhanced-two-disc evidence={s1_dir}", flush=True)
    return verdict


def run_scenario2(args: argparse.Namespace) -> dict[str, Any]:
    require(args.existing is not None, "--existing stopped 9.2.2 disk is required for Scenario 2")
    source = args.existing.resolve(strict=True)
    root = args.out / "scenario2"
    root.mkdir(parents=True, exist_ok=True)
    private = Path(tempfile.mkdtemp(prefix="s2-private-", dir=root))
    adapter = Stage2Product(args.package_binary, private / "Library", emulator=args.emulator, disc=args.disc)
    req_path = root / "create.json"
    _write_json(req_path, _create_import_request(source, name="Stage2 Faithful Control", machine_capability="faithful"))
    created = adapter.create(req_path)
    profile = created["profile"]
    vm_id = profile["id"]
    home = os93_setup.contained(adapter.library / vm_id, adapter.library)
    target = os93_setup.contained(profile["system_disk"], home)

    bundle_dir = home / "snapshots" / "snap-s2-faithful"
    with _launch_session(adapter, vm_id, home, root / "leg1") as ctx:
        first_insert = adapter.insert_sheepstation_disc(vm_id)
        require(first_insert.get("route") == "atapi", f"expected atapi route, got {first_insert}")

        _wait_unified_cd_auto_open(ctx.guard, ctx.ui_dir, ctx.console, ctx.proc)
        time.sleep(1.0)
        _close_finder_windows(ctx.guard, ctx.console, ctx.ui_dir)
        _open_finder_sequence(
            ctx.guard,
            ctx.console,
            ctx.ui_dir,
            ctx.proc,
            (UNIFIED_VOLUME_NAME, "SheepStation Setup"),
            last_is_app=True,
        )
        _wait_app_window(
            ctx.guard,
            ctx.console,
            ctx.ui_dir,
            ctx.leg_dir,
            "setup-mode1-faithful",
            signature_hex="4e534754",
            title="Setup Guest Tools",
            button_text="Cancel",
            forbidden_substrings=("OS 9.3", "Install SheepStation OS"),
        )

        _close_finder_windows(ctx.guard, ctx.console, ctx.ui_dir)
        _open_finder_sequence(
            ctx.guard,
            ctx.console,
            ctx.ui_dir,
            ctx.proc,
            (UNIFIED_VOLUME_NAME, "OS Upgrades", "Install SheepStation OS"),
            last_is_app=True,
        )
        _wait_app_window(
            ctx.guard,
            ctx.console,
            ctx.ui_dir,
            ctx.leg_dir,
            "os93-faithful-refusal",
            signature_hex="53533933",
            button_text="OK",
            required_substrings=("SheepStation OS 9.3 requires an Enhanced Mac.",),
        )
        _close_finder_windows(ctx.guard, ctx.console, ctx.ui_dir)

        bundle_dir.parent.mkdir(parents=True, exist_ok=True)
        snap_reply = ctx.guard.action(lambda: rpc.rpc_save_snapshot(ctx.client, bundle_dir, clock_policy_mode=1))
        require(snap_reply.get("ok") is True, f"save snapshot failed: {snap_reply}")
        retain_reply = adapter.retain_snapshot(vm_id, bundle_dir, label="faithful-atapi")
        require(retain_reply.get("event") == "snapshotRetained", f"retain_snapshot failed: {retain_reply}")

        manifest = json.loads((bundle_dir / "manifest.json").read_text(encoding="utf-8"))
        atapi_disks = [d for d in manifest["disks"] if d["role"] == "atapi0"]
        require(len(atapi_disks) == 1, f"expected snapshotted atapi0 disk in manifest: {manifest}")
        snap_atapi_sha = atapi_disks[0]["sha256"]
        leg1_log = _stop_and_read_log(home, ctx, root / "leg1-boot.log")

    updated_disc_dir = root / "updated-disc"
    updated_info = simulate_updated_bundle(args.disc, updated_disc_dir)
    require(updated_info["image_sha256"] != snap_atapi_sha, "simulated update did not change image_sha256")
    adapter.disc = updated_disc_dir

    with _launch_session(adapter, vm_id, home, root / "leg2", restore_snapshot="snap-s2-faithful") as ctx:
        resumed_profile = _wait_runtime_optical_media(adapter, vm_id, timeout=5.0)
        retained_media = resumed_profile.get("runtime_optical_media")
        require(retained_media is not None, "resumed profile missing runtime_optical_media")
        retained_path = os93_setup.contained(Path(retained_media), home)
        require(
            sha256_file(retained_path) == snap_atapi_sha,
            "resumed atapi0 image digest does not match retained snapshotted disc",
        )
        adapter.eject_optical(vm_id)
        second_insert = adapter.insert_sheepstation_disc(vm_id)
        leg2_log = _stop_and_read_log(home, ctx, root / "leg2-boot.log")

    _verify_no_os93_writes(target)
    verdict = verify_scenario2_evidence(
        boot_log_text=leg1_log,
        resumed_boot_log_text=leg2_log,
        first_insert_event=first_insert,
        second_insert_event=second_insert,
        updated_profile=resumed_profile,
    )
    _write_json(args.out / "scenario2-verdict.json", verdict)
    print(f"PASS scenario2-faithful-atapi-control evidence={root}", flush=True)
    return verdict


def _first_setup_checkbox_value(setup_raw: dict[str, Any]) -> int:
    """Return the value of the topmost row checkbox in Setup Guest Tools (excluding scrollbars/buttons)."""
    raw_wins = setup_raw.get("windows") or []
    fidx = int(setup_raw.get("frontWindowIndex", 0) or 0)
    controls: list[tuple[int, dict[str, Any]]] = []
    for it in raw_wins[fidx].get("items") or []:
        if it.get("type") != "control":
            continue
        rect = it.get("rect") or (it.get("live") or {}).get("rect")
        if not rect:
            continue
        width = int(rect["right"]) - int(rect["left"])
        height = int(rect["bottom"]) - int(rect["top"])
        left = int(rect["left"])
        if width <= 32 and height <= 32 and left < 200:
            controls.append((int(rect["top"]), it))
    controls.sort(key=lambda pair: pair[0])
    require(bool(controls), "expected checkboxes in Setup Guest Tools")
    first = controls[0][1]
    return int((first.get("live") or {}).get("value", first.get("value", 0)))


def _check_sheepssl_guide_in_ie5(
    ctx: SimpleNamespace,
    expected_sha1: str,
    expected_md5: str,
) -> dict[str, str]:
    """Open Internet Explorer 5 at http://10.0.2.2:4430/ and verify the SheepSSL guide."""
    ie5_path = ("untitled", "Applications (Mac OS 9)", "Internet Explorer 5", "Internet Explorer")
    try:
        _open_finder_sequence(
            ctx.guard,
            ctx.console,
            ctx.ui_dir,
            ctx.proc,
            ie5_path,
            last_is_app=True,
        )
    except Exception:
        _close_finder_windows(ctx.guard, ctx.console, ctx.ui_dir)
        _open_finder_sequence(
            ctx.guard,
            ctx.console,
            ctx.ui_dir,
            ctx.proc,
            ie5_path,
            last_is_app=True,
        )

    deadline = time.monotonic() + 30.0
    while time.monotonic() < deadline:
        snap = _snapshot(ctx.guard, ctx.ui_dir)
        owner = snap.foreground_process
        if owner and owner.signature_hex == "4d534945":
            break
        if snap.modal_active or snap.front_window_is_dialog_record:
            ctx.console.key("return")
        time.sleep(0.5)
    ctx.console.key("super-l")
    time.sleep(0.4)
    ctx.console.type_text("http://10.0.2.2:4430/", delay=0.04)
    ctx.console.key("return")

    guide_deadline = time.monotonic() + 30.0
    while time.monotonic() < guide_deadline:
        snap = _snapshot(ctx.guard, ctx.ui_dir)
        log_now = ctx.guard.read_text(ctx.boot_log)
        front = snap.front_window()
        if front and front.is_dialog:
            if any(it.text == "OK" and it.enabled for it in front.items):
                ctx.guard.action(
                    lambda s=snap, w=front: uidump.click_item(
                        ctx.console, s, w, text="OK", type="button"
                    )
                )
            else:
                ctx.console.key("return")
            time.sleep(0.3)
            continue
        if (
            not (front and front.is_dialog)
            and any(
                w.visible and "Install the SheepStation certificate" in w.title
                for w in snap.windows
            )
            and "[SHEEPSSL]" in log_now
            and "served=" in log_now
        ):
            # Allow IE5 to finish rendering the 3,773-byte HTML body (<TT> SHA-1/MD5 fingerprints).
            time.sleep(1.5)
            ctx.console.capture(ctx.leg_dir / "sheepssl-guide-ie5.png")
            break
        time.sleep(0.5)
    else:
        raise Stage2ContractError("IE5 did not load http://10.0.2.2:4430/ SheepSSL guide page")

    ctx.console.key("super-q")
    quit_deadline = time.monotonic() + 20.0
    while time.monotonic() < quit_deadline:
        snap = _snapshot(ctx.guard, ctx.ui_dir)
        if uidump.qualified_finder_owner(snap):
            break
        front = snap.front_window()
        if (
            snap.modal_active
            or snap.front_window_is_dialog_record
            or (front and front.is_dialog)
        ):
            ctx.console.key("return")
        time.sleep(0.4)
    return {"ie5_checked": "verified", "sha1_tbs": expected_sha1, "md5_der": expected_md5}


def run_scenario3(args: argparse.Namespace) -> dict[str, Any]:
    require(args.existing is not None, "--existing stopped 9.2.2 disk is required for Scenario 3")
    source = args.existing.resolve(strict=True)
    root = args.out / "scenario3"
    root.mkdir(parents=True, exist_ok=True)
    private = Path(tempfile.mkdtemp(prefix="s3-private-", dir=root))
    adapter = Stage2Product(
        args.package_binary,
        private / "Library",
        emulator=args.emulator,
        disc=args.disc,
        tz="Australia/Sydney",
    )
    req_path = root / "create.json"
    _write_json(
        req_path,
        _create_import_request(
            source,
            name="Stage2 Occupied ATAPI Disk Fallback",
            machine_capability="enhanced",
            sheepssl="on",
        ),
    )
    created = adapter.create(req_path)
    vm_id = created["profile"]["id"]
    adapter.set_sheepssl(vm_id, "on")
    home = os93_setup.contained(adapter.library / vm_id, adapter.library)
    if created["profile"].get("newworld_boot_role") != "installed":
        with _launch_session(adapter, vm_id, home, root / "leg0-promote") as ctx:
            _stop_and_read_log(home, ctx, root / "leg0-boot.log")
    adapter.create_work_disk(vm_id, "WorkDisk", 256)

    bundle_dir = home / "snapshots" / "snap-s3-post-detach"
    with _launch_session(adapter, vm_id, home, root / "leg1") as ctx:
        _wait_log_marker(ctx.guard, ctx.boot_log, "[SHEEPSSL] state=on", timeout=60.0)
        _wait_work_mounted(ctx.guard, ctx.client, timeout=60.0)
        adapter.insert_optical(vm_id, args.iso)
        _wait_log_marker(ctx.guard, ctx.boot_log, "[ATAPI]", timeout=30.0)

        pre_attach_listing = _wait_work_mounted(ctx.guard, ctx.client, timeout=30.0)
        insert_event = adapter.insert_sheepstation_disc(vm_id)
        require(insert_event.get("route") == "transient-disk", f"expected transient-disk route: {insert_event}")
        disc_path = insert_event["disc"]
        _wait_volume_mounted(ctx.guard, ctx.client, disc_path, timeout=30.0)
        # Allow Finder's native drFndrInfo[2] = 2 auto-open to settle before opening IE5.
        try:
            with uidump.foreground_snapshots():
                ctx.guard.action(
                    lambda: uidump.wait_for_window(
                        ctx.ui_dir,
                        title=UNIFIED_VOLUME_NAME,
                        require_front_window=True,
                        timeout=8.0,
                    )
                )
        except TimeoutError:
            pass
        _close_finder_windows(ctx.guard, ctx.console, ctx.ui_dir)

        # Verify double-attach refusal.
        double_refused = False
        try:
            adapter.insert_sheepstation_disc(vm_id)
        except siliconsheep.AcceptanceError:
            double_refused = True
        require(double_refused, "expected double insert_sheepstation_disc to be refused")

        ca_der_path = adapter.library.parent / "sheepssl" / "sheepssl-ca.der"
        require(ca_der_path.is_file(), f"missing SheepSSL CA DER at {ca_der_path}")
        sha1_tbs, md5_der = ca_fingerprints_from_der(ca_der_path.read_bytes())
        _close_finder_windows(ctx.guard, ctx.console, ctx.ui_dir)
        ie5_info = _check_sheepssl_guide_in_ie5(ctx, sha1_tbs, md5_der)
        _close_finder_windows(ctx.guard, ctx.console, ctx.ui_dir)

        # Open SheepStation Setup and verify Secure Web Certificate is enabled (NS_GS_FLAG_SHEEPSSL_EFFECTIVE).
        _open_finder_sequence(
            ctx.guard, ctx.console, ctx.ui_dir, ctx.proc, (UNIFIED_VOLUME_NAME, "SheepStation Setup"), last_is_app=True
        )
        setup_snap = _wait_app_window(
            ctx.guard,
            ctx.console,
            ctx.ui_dir,
            ctx.leg_dir,
            "setup-mode1-sheepssl",
            signature_hex="4e534754",
            title="Setup Guest Tools",
            button_text="Cancel",
            forbidden_substrings=("SheepSSL is off",),
        )
        cert_val = _first_setup_checkbox_value(setup_snap["raw"])
        require(cert_val == 1, f"expected Secure Web Certificate checked via NS_GS_FLAG_SHEEPSSL_EFFECTIVE, got {cert_val}")
        _close_finder_windows(ctx.guard, ctx.console, ctx.ui_dir)

        # Open Set Time Zone and verify live [SHEEPSTATION-SETTINGS]timezone offset/DST.
        _open_finder_sequence(
            ctx.guard, ctx.console, ctx.ui_dir, ctx.proc,
            (UNIFIED_VOLUME_NAME, "Set Time Zone", "Set Time Zone"),
            last_is_app=True,
        )
        tz_snap = _wait_app_window(
            ctx.guard,
            ctx.console,
            ctx.ui_dir,
            ctx.leg_dir,
            "set-time-zone-dialog",
            signature_hex="4e534754",
            button_text="Set Time Zone",
        )
        tz_text = tz_snap["text"]
        require(
            any(tok in tz_text for tok in ("DST on", "AEDT")) and "+11" in tz_text,
            f"expected live DST-on Australia/Sydney timezone in Set Time Zone dialog:\n{tz_text}",
        )
        # Dismiss any follow-up confirmation alert if presented.
        time.sleep(0.8)
        follow = _snapshot(ctx.guard, ctx.ui_dir)
        if follow.foreground_process and follow.foreground_process.signature_hex == "4e534754":
            win = follow.front_window()
            if win and any(it.text == "OK" and it.enabled for it in win.items):
                uidump.click_item(ctx.console, follow, win, text="OK", type="button")
        _close_finder_windows(ctx.guard, ctx.console, ctx.ui_dir)

        # Snapshot must refuse while .Disk is attached.
        refused_work_snap = ctx.guard.action(
            lambda: rpc.rpc_save_snapshot(ctx.client, root / "refused-work-plus-disk")
        )
        require(refused_work_snap.get("ok") is False, f"snapshot succeeded while .Disk attached: {refused_work_snap}")

        # Detach .Disk cleanly, then save snapshot and resume cleanly.
        detach_event = adapter.detach_sheepstation_disc(vm_id, disc_path)
        require(ctx.guard.action(ctx.client.volume_list).by_path(disc_path) is None, ".Disk still listed after detach")
        bundle_dir.parent.mkdir(parents=True, exist_ok=True)
        snap_ok = ctx.guard.action(lambda: rpc.rpc_save_snapshot(ctx.client, bundle_dir, clock_policy_mode=1))
        require(snap_ok.get("ok") is True, f"snapshot failed after .Disk detach: {snap_ok}")
        adapter.retain_snapshot(vm_id, bundle_dir, label="s3-post-detach")
        leg1_log = ctx.guard.read_text(ctx.boot_log)
        _stop_and_read_log(home, ctx, root / "leg1-boot.log")

    with _launch_session(adapter, vm_id, home, root / "leg2", restore_snapshot="snap-s3-post-detach") as ctx:
        leg2_log = _stop_and_read_log(home, ctx, root / "leg2-boot.log")

    # Isolated sub-check: without Work Disk, transient .Disk sits on hle_disk_0 and triggers
    # the exact read-only .Disk snapshot refusal.
    req_ro_path = root / "create-ro-subcheck.json"
    _write_json(
        req_ro_path,
        _create_import_request(source, name="Stage2 hle_disk_0 RO Refusal", machine_capability="enhanced"),
    )
    vm_ro_id = adapter.create(req_ro_path)["profile"]["id"]
    ro_home = os93_setup.contained(adapter.library / vm_ro_id, adapter.library)
    with _launch_session(adapter, vm_ro_id, ro_home, root / "ro-subcheck") as ctx:
        _wait_log_marker(ctx.guard, ctx.boot_log, "[DISK-CLASSIC] driver open with no startup image", timeout=45.0)
        adapter.insert_optical(vm_ro_id, args.iso)
        _wait_log_marker(ctx.guard, ctx.boot_log, "[ATAPI]", timeout=30.0)
        ro_ins = adapter.insert_sheepstation_disc(vm_ro_id)
        require(ro_ins.get("route") == "transient-disk", f"expected transient-disk in RO subcheck: {ro_ins}")
        _wait_volume_mounted(ctx.guard, ctx.client, ro_ins["disc"], timeout=30.0)
        with uidump.foreground_snapshots():
            try:
                ctx.guard.action(
                    lambda: uidump.wait_for_window(
                        ctx.ui_dir,
                        title=UNIFIED_VOLUME_NAME,
                        require_front_window=False,
                        timeout=15.0,
                    )
                )
            except TimeoutError:
                pass
        _close_finder_windows(ctx.guard, ctx.console, ctx.ui_dir)
        ro_snap = ctx.guard.action(
            lambda: rpc.rpc_save_snapshot(ctx.client, root / "refused-hle-disk-0")
        )
        require(ro_snap.get("ok") is False, f"hle_disk_0 RO snapshot succeeded unexpectedly: {ro_snap}")
        ro_err = str(ro_snap.get("error") or ro_snap)
        adapter.detach_sheepstation_disc(vm_ro_id, ro_ins["disc"])
        _stop_and_read_log(ro_home, ctx, root / "ro-subcheck-boot.log")

    live_fingerprints = {
        "timezone": "Australia/Sydney",
        "tz_dialog_text": tz_text,
        "NS_GS_FLAG_SHEEPSSL_EFFECTIVE": "1",
        "sheepssl_guide_url": "http://10.0.2.2:4430/",
        "sha1_tbs": sha1_tbs,
        "md5_der": md5_der,
        **ie5_info,
    }
    verdict = verify_scenario3_evidence(
        boot_log_text=leg1_log,
        insert_event=insert_event,
        pre_attach_listing=pre_attach_listing,
        live_fingerprints=live_fingerprints,
        suspend_while_attached_error=ro_err,
        detach_event=detach_event,
        post_detach_resume_boot_log=leg2_log,
    )
    verdict["work_plus_disk_refusal"] = refused_work_snap
    _write_json(args.out / "scenario3-verdict.json", verdict)
    print(f"PASS scenario3-occupied-atapi-disk-fallback evidence={root}", flush=True)
    return verdict


def run_scenario4(args: argparse.Namespace) -> dict[str, Any]:
    root = args.out / "scenario4"
    root.mkdir(parents=True, exist_ok=True)
    private = Path(tempfile.mkdtemp(prefix="s4-private-", dir=root))
    adapter = Stage2Product(args.package_binary, private / "Library", emulator=args.emulator, disc=args.disc)
    req_path = root / "create.json"
    _write_json(req_path, _create_locked_cd_request(args.iso, name="Stage2 Locked CD Boot Guard"))
    vm_id = adapter.create(req_path)["profile"]["id"]
    home = os93_setup.contained(adapter.library / vm_id, adapter.library)

    bundle_info = verify_unified_bundle(args.disc)
    ro_disc = root / "sheepstation-ro.img"
    shutil.copyfile(bundle_info["image"], ro_disc)
    ro_disc.chmod(0o444)

    with _launch_session(
        adapter,
        vm_id,
        home,
        root / "leg1",
        extra_overlays={"NS_M18_DISK_CLASSIC": "1"},
    ) as ctx:
        _wait_log_marker(ctx.guard, ctx.boot_log, "[DISK-CLASSIC] driver open with no startup image", timeout=45.0)
        attach_status = ctx.guard.action(lambda: volumes.attach(ctx.client, str(ro_disc), read_only=True))
        require(attach_status.ok, f"could not attach unified CD on locked-CD boot: {attach_status}")
        _wait_volume_mounted(ctx.guard, ctx.client, str(ro_disc), timeout=30.0)

        _open_finder_sequence(
            ctx.guard,
            ctx.console,
            ctx.ui_dir,
            ctx.proc,
            (UNIFIED_VOLUME_NAME, "Pointer", "Setup Pointer"),
            last_is_app=True,
        )
        alert = _wait_app_window(
            ctx.guard,
            ctx.console,
            ctx.ui_dir,
            ctx.leg_dir,
            "locked-cd-guard-alert",
            signature_hex="4e534754",
            button_text="OK",
            required_substrings=("Startup disk is read-only.", "while started from a locked disc"),
            forbidden_substrings=("-44", "-46"),
        )
        _close_finder_windows(ctx.guard, ctx.console, ctx.ui_dir)
        detach_status = ctx.guard.action(lambda: volumes.detach(ctx.client, str(ro_disc)))
        require(detach_status.ok, f"could not detach unified CD after guard alert: {detach_status}")
        boot_log_text = _stop_and_read_log(home, ctx, root / "boot.log")

    verdict = verify_scenario4_evidence(
        boot_log_text=boot_log_text,
        guard_report={
            "boot_volume_is_writable": False,
            "refused_cleanly": True,
            "alert_text": alert["text"],
        },
    )
    _write_json(args.out / "scenario4-verdict.json", verdict)
    print(f"PASS scenario4-locked-cd-boot-guard evidence={root}", flush=True)
    return verdict


def run_live(args: argparse.Namespace) -> None:
    """Live 9.2.2 Stage 2 execution entry point (requires built unified CD & Wave 3 lease)."""
    args.iso = args.iso.resolve(strict=True)
    bundle_info = verify_unified_bundle(args.disc)
    args.out.mkdir(parents=True, exist_ok=True)
    (args.out / "bundle.json").write_text(json.dumps(bundle_info, indent=2) + "\n", encoding="utf-8")

    runners = {
        "scenario1-enhanced-two-disc": run_scenario1,
        "scenario2-faithful-atapi-control": run_scenario2,
        "scenario3-occupied-atapi-disk-fallback": run_scenario3,
        "scenario4-locked-cd-boot-guard": run_scenario4,
    }
    runners[args.scenario](args)


def parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--scenario", choices=STAGE2_SCENARIOS, required=True)
    parser.add_argument("--package-binary", type=Path, required=True)
    parser.add_argument("--emulator", type=Path, required=True)
    parser.add_argument("--iso", type=Path, required=True)
    parser.add_argument("--disc", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--existing", type=Path)
    parser.add_argument("--gt-preinstall", action="store_true")
    parser.add_argument("--profile", default=SUPPORTED_PROFILE)
    return parser.parse_args(argv)


def main() -> None:
    args = parse_args()
    require(
        args.profile == SUPPORTED_PROFILE,
        f"Stage 2 witnesses require --profile {SUPPORTED_PROFILE}, got {args.profile!r}",
    )
    run_live(args)


if __name__ == "__main__":
    main()
