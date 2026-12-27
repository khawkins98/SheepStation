#!/usr/bin/env python3
"""Issue #205 Section 9 Anchor B live admission, unsupported-input, and recovery verifier.

Runs the clean-room ``AnchorBContractProbe`` on universal Mac OS 9.2.2 (ROM ``v02.28``,
``newworld-native-product-v0228``, private APFS clones, shared ``/tmp/ns-boot-flock``,
``NS_RTC_EPOCH=3879103029``) across four targeted arms:

1. ``accel_off`` (mode=full): guest-only ground truth (``NS_SHEEPSTATION_DISPLAY_ACCEL=off``).
2. ``accel_on_offscreen_only`` (mode=offscreen_only): runs ONLY ``ApiCompatProbe``'s exact 3
   clipped offscreen 32-bit ``srcCopy`` cases x 200 iterations (600 calls, 1,232,000 px) under
   ``NS_SHEEPSTATION_DISPLAY_ACCEL=on`` to directly measure whether QuickDraw dispatches
   offscreen GWorld ``CopyBits`` through ``NQDMisc(6)`` vs. Finder baseline (~56 BitBlts).
3. ``accel_on_full`` (mode=full): adds 100 on-screen RAM->BAR0 ``CopyBits`` plus unsupported
   inputs (non-idempotent ``srcXor``, ``7x7=49 px`` small rect, oval ``RgnHandle`` clip).
4. ``fallback_hook`` (mode=full, ``NS_SHEEPSTATION_DISPLAY_ACCEL_FALLBACK=hook``): verifies
   Stage-1 pre-write decline (``admitted.total == 0``, ``fallbacks.forced > 0``) with
   bit-exact parity to ``accel_off``.
5. ``fallback_draw`` (mode=full, ``NS_SHEEPSTATION_DISPLAY_ACCEL_FALLBACK=draw``): verifies
   Stage-2 post-commitment pure-guest PPC recovery (``admitted.total > 0``,
   ``completed.total == 0``, ``draw_fallbacks == admitted.total``) with bit-exact parity
   to ``accel_off`` (zero dropped draws and zero duplicate application).
"""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import time
from typing import Any

HERE = Path(__file__).resolve().parent
TOOLS = HERE.parent
SHEEPSHAVER = TOOLS.parent
E2E = SHEEPSHAVER / "e2e"
for _p in (HERE, TOOLS, E2E):
    if str(_p) not in sys.path:
        sys.path.insert(0, str(_p))

PROFILE = "newworld-native-product-v0228"
RTC_EPOCH = "3879103029"
DEFAULT_SYSTEM = Path("/Users/Shared/macemu/workloads/quake3-demo/fixture/quake3-installed.dsk")
DEFAULT_PROBE_BIN = SHEEPSHAVER / "build" / "api-compat-admission-probe" / "AnchorBContractProbe.bin"
APP_NAME = "AnchorBContractProbe"
JOURNAL_NAME = "anchor_b_contract_probe.txt"
MODE_FILE = "anchor_b_mode.txt"

_ATI_OFF = dict.fromkeys(
    (
        "NS_M18_DEV_ATI",
        "NS_M18_ATI_APERTURES",
        "NS_M18_ATI_AGP_TOPOLOGY",
        "NS_M18_ATI_PM4_2D",
        "NS_EXPERIMENTAL_ATI_RAGE128PS_IDENTITY",
        "NS_M18_RAGE128PS_FINDER_HOSTDATA",
        "NS_EXPERIMENTAL_ATI_R100_IDENTITY",
    ),
    "0",
)

ARMS: dict[str, dict[str, str]] = {
    "accel_off": {"accel": "off", "fallback": "off", "mode": "full", "qd_arm": "sheepstation_off"},
    "accel_on_offscreen_only": {"accel": "on", "fallback": "off", "mode": "offscreen_only", "qd_arm": "sheepstation_on"},
    "accel_on_full": {"accel": "on", "fallback": "off", "mode": "full", "qd_arm": "sheepstation_on"},
    "fallback_hook": {"accel": "on", "fallback": "hook", "mode": "full", "qd_arm": "sheepstation_fallback_hook"},
    "fallback_draw": {"accel": "on", "fallback": "draw", "mode": "full", "qd_arm": "sheepstation_fallback_draw"},
}

PROBE_TITLE_RE = re.compile(
    r"^\[APP\] frontApp='AnchorBContractProbe' modal=0 win=0x[0-9a-fA-F]+ "
    r"title='(AnchorB Done|AnchorB Fail)' ticks=(\d+)$",
    re.M,
)

DIGEST_KEYS = (
    "offscreen.aligned.roi_fnv",
    "offscreen.aligned.pad_fnv",
    "offscreen.aligned.guard_fnv",
    "offscreen.aligned.tail_fnv",
    "offscreen.unaligned.roi_fnv",
    "offscreen.unaligned.pad_fnv",
    "offscreen.unaligned.guard_fnv",
    "offscreen.unaligned.tail_fnv",
    "offscreen.clip_edge.roi_fnv",
    "offscreen.clip_edge.pad_fnv",
    "offscreen.clip_edge.guard_fnv",
    "offscreen.clip_edge.tail_fnv",
    "offscreen.small49.roi_fnv",
    "offscreen.small49.pad_fnv",
    "offscreen.small49.guard_fnv",
    "offscreen.small49.tail_fnv",
    "unsupported.srcxor.roi_fnv",
    "unsupported.oval_clip.img_fnv",
)


def arm_env(arm_name: str) -> dict[str, str]:
    cfg = ARMS[arm_name]
    env = {
        **_ATI_OFF,
        "NS_SHEEPSTATION_DISPLAY": "1",
        "NS_SHEEPSTATION_DISPLAY_ACCEL": cfg["accel"],
        "NS_OPENGL_SPIKE": "0",
        "NS_DYNAMIC_RESIZE": "1",
        "NS_UI_AUTH": "1",
        "NS_READY_CPU": "1",
        "NS_TERM_DUMP": "1",
        "NS_JIT_PHASE_LEDGER": "1",
        "NS_RTC_EPOCH": RTC_EPOCH,
        "NS_M18_GUEST_VM_OFF": "0",
        "NS_M18_DISK_CLASSIC": "1",
        "NS_M18_DISK_CLASSIC_DELAY": "2",
    }
    if cfg["fallback"] != "off":
        env["NS_SHEEPSTATION_DISPLAY_ACCEL_FALLBACK"] = cfg["fallback"]
    return env


def parse_journal(text: str) -> dict[str, str]:
    out: dict[str, str] = {}
    for raw in text.replace("\r", "\n").splitlines():
        line = raw.strip()
        if not line:
            continue
        k, sep, v = line.partition("=")
        if not sep:
            raise ValueError(f"malformed journal line: {line!r}")
        out[k] = v
    return out


def build_exchange_disk(run_dir: Path, probe_bin: Path, mode: str) -> Path:
    import run_display_baseline as base

    disk = base.build_testout_disk(run_dir, probe_bin, app_name=APP_NAME)
    hint = run_dir / MODE_FILE
    hint.write_text(mode + "\n", encoding="ascii")
    hfs_home = run_dir / "hfs-mode"
    hfs_home.mkdir(exist_ok=True)
    env = {**os.environ, "HOME": str(hfs_home)}
    tools = {n: shutil.which(n) for n in ("hmount", "hcopy", "humount")}
    mnt = subprocess.run(
        [str(tools["hmount"]), str(disk), "1"], env=env, text=True, capture_output=True, timeout=60
    )
    if mnt.returncode != 0:
        raise RuntimeError(f"hmount TestOut failed: {mnt.stdout}{mnt.stderr}")
    try:
        cp = subprocess.run(
            [str(tools["hcopy"]), "-t", str(hint), f":{MODE_FILE}"],
            env=env,
            text=True,
            capture_output=True,
            timeout=60,
        )
        if cp.returncode != 0:
            raise RuntimeError(f"hcopy {MODE_FILE} failed: {cp.stdout}{cp.stderr}")
    finally:
        subprocess.run([str(tools["humount"])], env=env, text=True, capture_output=True, timeout=60)
    return disk


def _drive_probe(guest: Any, driver: Any) -> dict[str, Any]:
    import run_display_baseline as base
    from sse2e import finder, waits

    finder.open_path(
        driver, ("TestOut",), focus_desktop=True, timeout=35.0, settle_restore=waits.DEFAULT_RESTORE_SETTLE_S
    )
    launch_offset = len(guest.log_text())
    for attempt in range(2):
        try:
            finder.open_app(driver, APP_NAME, parent_title="TestOut", title_contains="AnchorB", timeout=45.0)
            break
        except finder.FinderOpenError:
            if attempt == 1:
                raise
            driver.key("ret")
            time.sleep(0.5)
            driver.key("esc")
            time.sleep(0.4)
    deadline = time.monotonic() + 45.0
    match = None
    while time.monotonic() < deadline:
        match = PROBE_TITLE_RE.search(guest.log_text()[launch_offset:])
        if match:
            break
        time.sleep(0.1)
    if match is None:
        raise RuntimeError("AnchorBContractProbe never reported 'AnchorB Done|Fail'")
    quit_offset = len(guest.log_text())
    quit_deadline = time.monotonic() + 40.0
    finder_match = None
    last_send = 0.0
    while time.monotonic() < quit_deadline:
        finder_match = base.FINDER_RETURN_RE.search(guest.log_text()[quit_offset:])
        if finder_match:
            break
        if time.monotonic() - last_send >= 2.0:
            driver.type_text("q", delay=0.02)
            last_send = time.monotonic()
        time.sleep(0.1)
    if finder_match is None:
        raise RuntimeError("AnchorBContractProbe did not return foreground ownership to Finder")
    finder.close_to_desktop(driver, timeout=25.0)
    return {"title": match.group(1), "done_ticks": int(match.group(2))}


def run_arm(
    arm_name: str,
    *,
    system_disk: Path,
    probe_bin: Path,
    run_dir: Path,
) -> dict[str, Any]:
    import run_display_baseline as base
    import run_qd_accel_suite as qd
    from sse2e import failure_bundle, fast_path, guards, native_nvram, observe, rpc, vm_policy
    from sse2e import newworld as nw_mod
    from sse2e.driver import UiDriver
    from sse2e.session import GuestSession, file_sha256

    cfg = ARMS[arm_name]
    run_dir = run_dir.resolve()
    run_dir.mkdir(parents=True, exist_ok=True)
    clone_disk = run_dir / "system.dsk"
    invocation_start = int(time.time())
    exchange = build_exchange_disk(run_dir, probe_bin.resolve(), cfg["mode"])
    env = {**arm_env(arm_name), "NS_M18_DISK_CLASSIC_IMAGE": str(exchange)}
    record: dict[str, Any] = {"arm": arm_name, "mode": cfg["mode"], "profile": PROFILE}

    try:
        shutdown: dict[str, Any] | None = None
        slot_run_dir: Path | None = None
        with GuestSession(
            system_disk.resolve(),
            run_dir / "ui",
            profile=PROFILE,
            clone_dest=clone_disk,
            extra_env=env,
            native=native_nvram.launch_inputs("off"),
            foreground_qualified=True,
            admission_mode="shared",
            allow_exclusive_admission=True,
            timeout=360,
            emulator_args=("--ether", "slirp", "--screen", "win/1024/768"),
        ) as guest:
            try:
                slot_run_dir = guest.lease_identity.run_dir
                _, lease_token = base.exact_lease_identity(
                    slot_run_dir, min_start=invocation_start, require_live=True
                )
                binary_path = Path(guest.lease_identity.binary).resolve()
                record["binary_sha256"] = file_sha256(binary_path)
                record["binary_build_id"] = base.build_identity_for(binary_path)
                record["lease_token"] = lease_token
                if not qd.wait_for_desktop_fast_aaud(guest, 160.0):
                    raise RuntimeError("Finder desktop not reached within 160s")
                time.sleep(3.0)
                if rpc.socket_path_from_log(guest.log_text()) is None:
                    raise RuntimeError("C2.0 RPC endpoint missing from boot.log")
                mount_deadline = time.monotonic() + 45.0
                while "[DISK-CLASSIC] MOUNTED " not in guest.log_text():
                    if time.monotonic() > mount_deadline:
                        raise RuntimeError("TestOut exchange disk did not mount within 45s")
                    time.sleep(0.3)
                console = guest.attach_console()
                driver = UiDriver(
                    session=guest,
                    console=console,
                    snapshot_transport=guest.snapshot_transport,
                    dump_dir=guest.dump_dir,
                    artifacts_dir=run_dir,
                    guard_pipeline=guards.GuardPipeline([guards.DSErrGuard(), guards.DiskRepairGuard()]),
                )
                record["probe_focus"] = _drive_probe(guest, driver)
                base.exact_lease_identity(slot_run_dir, min_start=invocation_start, require_live=True)
                shutdown = guest.shutdown(timeout=90.0)
                record["shutdown"] = shutdown
            finally:
                base._safe_copy_artifacts(guest, slot_run_dir, run_dir)
                qd._terminate_bound_lease_if_unclean(guest, slot_run_dir, shutdown, invocation_start)
    finally:
        clone_disk.unlink(missing_ok=True)

    boot_log_path = run_dir / "boot.log"
    boot_log = boot_log_path.read_text(errors="replace")
    launch = nw_mod.key_value_file(run_dir / "launch")
    if launch.get("binary_build_id") != record["binary_build_id"]:
        raise RuntimeError("launch binary_build_id mismatch")
    if not base.ARCH_FINAL_RE.findall(boot_log) or not base.SYSV_922_RE.search(boot_log):
        raise RuntimeError("missing rom=v02.28 or osVersion=0x0922 witness")
    vm_fails = vm_policy.policy_failures(boot_log, expect=vm_policy.GUEST_CONTROLLED, disk_asks_for_vm=True)
    if vm_fails:
        raise RuntimeError(f"VM policy check failed: {vm_fails}")
    dserr = failure_bundle.analyze_dserr(boot_log)
    record["dserr"] = dserr.status
    if dserr.status != "clean" or observe.saw_guest_crash(boot_log):
        raise RuntimeError(f"guest DSErrCode/crash detected: {dserr.status}")
    fp = fast_path.receipts(boot_log, runner="anchor-b-contracts-922")
    ss_fp = subprocess.check_output(
        [sys.executable, str(TOOLS / "diagnostics" / "ss-fastpath.py"), str(boot_log_path)],
        text=True,
        timeout=60,
    ).strip()
    record["fastpath"] = ss_fp
    if fp.get("jitFastPathState") != "LIVE":
        raise RuntimeError(f"JIT fast path not LIVE: {fp}")
    qd2d = qd.parse_qd2d_counters(boot_log)
    record["qd2d"] = qd2d.get("summary")
    qd.verify_arm_adapter_witness(cfg["qd_arm"], boot_log, base.parse_boot_counters(boot_log), qd2d, "anchor-b")
    sd = record["shutdown"]
    clean = sd.get("exit_code") == 0 and bool(sd.get("powerdown")) and observe.saw_clean_shutdown(boot_log)
    if not clean:
        raise RuntimeError(f"unclean shutdown: {sd}")

    journal_text = base.read_testout_journal(exchange, run_dir, journal_name=JOURNAL_NAME)
    (run_dir / JOURNAL_NAME).write_text(journal_text)
    exchange.unlink(missing_ok=True)
    fields = parse_journal(journal_text)
    if fields.get("probe_status") != "complete" or fields.get("self_check") != "pass":
        raise RuntimeError(f"probe failed: status={fields.get('probe_status')} self_check={fields.get('self_check')}")
    record["fields"] = fields
    (run_dir / "result.json").write_text(json.dumps(record, indent=2, sort_keys=True, default=str) + "\n")

    s2d = record["qd2d"]
    print(
        f"PASS [arm={arm_name} mode={cfg['mode']}] "
        f"shutdown=exit_code={sd.get('exit_code')} powerdown={bool(sd.get('powerdown'))} clean={clean} "
        f"dserr={record['dserr']} binary_sha256={record['binary_sha256']} build_id={record['binary_build_id']}",
        flush=True,
    )
    print(f"  ss-fastpath: {ss_fp}", flush=True)
    print(
        f"  qd2d: attempts.bitblt={s2d['attempts']['bitblt']} admitted.bitblt={s2d['admitted']['bitblt']} "
        f"completed.bitblt={s2d['completed']['bitblt']} pixels.bitblt={s2d['pixels']['bitblt']} "
        f"draw_fallbacks={s2d['draw_fallbacks']} fallbacks={s2d['fallbacks']}",
        flush=True,
    )
    return record


def verify_cross_arm_parity(records: dict[str, dict[str, Any]]) -> None:
    base = records["accel_off"]["fields"]
    for name in ("accel_on_full", "fallback_hook", "fallback_draw"):
        if name not in records:
            continue
        obs = records[name]["fields"]
        for key in DIGEST_KEYS:
            if obs.get(key) != base.get(key):
                raise AssertionError(f"{name} diverged from accel_off on {key}: {obs.get(key)} != {base.get(key)}")
    if "accel_on_offscreen_only" in records:
        obs = records["accel_on_offscreen_only"]["fields"]
        for key in DIGEST_KEYS[:12]:
            if obs.get(key) != base.get(key):
                raise AssertionError(
                    f"accel_on_offscreen_only diverged from accel_off on {key}: {obs.get(key)} != {base.get(key)}"
                )


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n", 1)[0])
    ap.add_argument("--system", type=Path, default=DEFAULT_SYSTEM)
    ap.add_argument("--probe-bin", type=Path, default=DEFAULT_PROBE_BIN)
    ap.add_argument("--run-dir", type=Path, required=True)
    ap.add_argument("--arms", nargs="+", choices=tuple(ARMS), default=list(ARMS))
    args = ap.parse_args(argv)
    if not args.probe_bin.is_file():
        print(f"UNMEASURED: missing probe binary {args.probe_bin}", file=sys.stderr)
        return 2
    records: dict[str, dict[str, Any]] = {}
    for arm in args.arms:
        records[arm] = run_arm(
            arm,
            system_disk=args.system,
            probe_bin=args.probe_bin,
            run_dir=args.run_dir / arm,
        )
    if "accel_off" in records:
        verify_cross_arm_parity(records)
        print("CROSS-ARM-PARITY PASS (accel_off == accel_on_full == fallback_hook == fallback_draw)", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
