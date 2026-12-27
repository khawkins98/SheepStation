#!/usr/bin/env python3
"""Issue #205 Section 9 Workstream A pilot: live 9.2.2 guest-to-guest API compatibility run.

Boots universal Mac OS 9.2.2 (ROM ``v02.28``, profile ``newworld-native-product-v0228``)
once per route on a private APFS clone, runs the **same unmodified** trap-free
``ApiCompatProbe`` binary from a ``TestOut`` exchange disk, and files each capture in the
comparator's separated stores through ``api_compat.py ingest``:

* ``sheepstation-guest-fallback``: SheepStation Display with ``NS_SHEEPSTATION_DISPLAY_ACCEL=off``
  (``NQDMisc(6)`` stays unhooked; stock QuickDraw draws every byte in the guest).
* ``sheepstation-accelerated``: SheepStation Display with ``NS_SHEEPSTATION_DISPLAY_ACCEL=on``.

Every boot pins ``NS_RTC_EPOCH=3879103029``, admits through the shared host lease, and must
show ``rom=v02.28``, ``osVersion=0x0922``, a clean DSErrCode history, a LIVE JIT fast path,
the arm's ``[SHEEPSTATION-DISPLAY]`` / ``[SHEEPSTATION-QD2D]`` adapter witness and a clean
guest shutdown before its capture is accepted. The probe's own observed route must equal
the route the harness declared (``api_compat_route.txt``). The hardware reference store is
never written here; the closing report prints ``hardware_ppc_922=UNMEASURED`` until an
attested physical-Mac capture exists.

The ``[SHEEPSTATION-QD2D]`` counters are boot-wide (Finder draws too), so they witness that
the accelerated route was armed and completing BitBlts during the boot, not that every
probe CopyBits was admitted.
"""
from __future__ import annotations

import argparse
from pathlib import Path
import json
import os
import re
import shutil
import subprocess
import sys
import time
from typing import Any

HERE = Path(__file__).resolve().parent
API_COMPAT = HERE
TOOLS = HERE.parent
SHEEPSHAVER = TOOLS.parent
E2E = SHEEPSHAVER / "e2e"
# The e2e harness (GuestSession, Finder driver, run_qd_accel_suite witnesses) is imported
# lazily inside the live functions, so this module and its offline contracts load with
# plain python3 and no e2e virtualenv.
for _p in (API_COMPAT, TOOLS, E2E):
    if str(_p) not in sys.path:
        sys.path.insert(0, str(_p))

import api_compat  # noqa: E402

PROFILE = "newworld-native-product-v0228"
RTC_EPOCH = "3879103029"
DEFAULT_PROBE_BIN = SHEEPSHAVER / "build" / "api-compat-probe" / "ApiCompatProbe.bin"
APP_NAME = "ApiCompatProbe"
JOURNAL_NAME = "api_compat_probe.txt"
ROUTE_FILE = "api_compat_route.txt"

# Route -> run_qd_accel_suite display arm (its adapter witness checks the boot log). Both
# arms use SheepStation Display so the only difference between the two boots is the
# acceleration switch.
ROUTE_ARMS = {
    api_compat.FALLBACK: "sheepstation_off",
    api_compat.ACCELERATED: "sheepstation_on",
}

# Spelled out rather than imported so the exact launch environment is reviewable here.
# The ATI keys match run_display_baseline.STANDARD_DISPLAY_ENV (every non-adapter flag
# stays on the product profile); only NS_SHEEPSTATION_DISPLAY_ACCEL differs per route.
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
ROUTE_ACCEL = {api_compat.FALLBACK: "off", api_compat.ACCELERATED: "on"}

PROBE_TITLE_RE = re.compile(
    r"^\[APP\] frontApp='ApiCompatProbe' modal=0 win=0x[0-9a-fA-F]+ "
    r"title='(API Compat Done|API Compat Fail)' ticks=(\d+)$",
    re.M,
)


def route_env(route: str) -> dict[str, str]:
    """Exact environment for one route; RTC is pinned so both boots see the same clock."""
    return {
        **_ATI_OFF,
        "NS_SHEEPSTATION_DISPLAY": "1",
        "NS_SHEEPSTATION_DISPLAY_ACCEL": ROUTE_ACCEL[route],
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


def scrub_host_paths(text: str, boot_log_path: Path) -> str:
    """Committed captures carry no maintainer-host paths; keep only the log's file name."""
    return text.replace(str(boot_log_path), boot_log_path.name)


def build_exchange_disk(run_dir: Path, probe_bin: Path, route: str) -> Path:
    """Writable HFS ``TestOut`` disk holding the probe plus the declared-route hint."""
    import run_display_baseline as base

    disk = base.build_testout_disk(run_dir, probe_bin, app_name=APP_NAME)
    hint = run_dir / ROUTE_FILE
    hint.write_text(route + "\n", encoding="ascii")
    hfs_home = run_dir / "hfs-route"
    hfs_home.mkdir(exist_ok=True)
    env = {**os.environ, "HOME": str(hfs_home)}
    tools = {n: shutil.which(n) for n in ("hmount", "hcopy", "humount")}
    mnt = subprocess.run([str(tools["hmount"]), str(disk), "1"], env=env, text=True, capture_output=True)
    if mnt.returncode != 0:
        raise RuntimeError(f"hmount TestOut failed: {mnt.stdout}{mnt.stderr}")
    try:
        cp = subprocess.run(
            [str(tools["hcopy"]), "-t", str(hint), f":{ROUTE_FILE}"], env=env, text=True, capture_output=True
        )
        if cp.returncode != 0:
            raise RuntimeError(f"hcopy {ROUTE_FILE} failed: {cp.stdout}{cp.stderr}")
    finally:
        subprocess.run([str(tools["humount"])], env=env, text=True, capture_output=True)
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
            finder.open_app(driver, APP_NAME, parent_title="TestOut", title_contains="API Compat", timeout=45.0)
            break
        except finder.FinderOpenError:
            if attempt == 1:
                raise
            driver.key("ret")
            time.sleep(0.5)
            driver.key("esc")
            time.sleep(0.4)
    deadline = time.monotonic() + 30.0
    match = None
    while time.monotonic() < deadline:
        match = PROBE_TITLE_RE.search(guest.log_text()[launch_offset:])
        if match:
            break
        time.sleep(0.1)
    if match is None:
        raise RuntimeError("ApiCompatProbe never reported 'API Compat Done|Fail' foreground ownership")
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
        raise RuntimeError("ApiCompatProbe did not return foreground ownership to Finder")
    finder.close_to_desktop(driver, timeout=25.0)
    return {"title": match.group(1), "done_ticks": int(match.group(2))}


def run_route(
    route: str,
    *,
    system_disk: Path,
    probe_bin: Path,
    run_dir: Path,
    store_root: Path,
    keep_clones: bool = False,
) -> dict[str, Any]:
    import run_display_baseline as base
    import run_qd_accel_suite as qd
    from sse2e import failure_bundle, fast_path, guards, native_nvram, observe, rpc, vm_policy
    from sse2e import newworld as nw_mod
    from sse2e.driver import UiDriver
    from sse2e.session import GuestSession, file_sha256

    arm = ROUTE_ARMS[route]
    run_dir = run_dir.resolve()
    run_dir.mkdir(parents=True, exist_ok=True)
    clone_disk = run_dir / "system.dsk"
    invocation_start = int(time.time())
    exchange = build_exchange_disk(run_dir, probe_bin.resolve(), route)
    env = {**route_env(route), "NS_M18_DISK_CLASSIC_IMAGE": str(exchange)}
    record: dict[str, Any] = {"route": route, "arm": arm, "profile": PROFILE, "verdict": "UNMEASURED"}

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
                emu_pid, lease_token = base.exact_lease_identity(
                    slot_run_dir, min_start=invocation_start, require_live=True
                )
                binary_path = Path(guest.lease_identity.binary).resolve()
                record["binary"] = str(binary_path)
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
        if not keep_clones:
            clone_disk.unlink(missing_ok=True)

    boot_log_path = run_dir / "boot.log"
    boot_log = boot_log_path.read_text(errors="replace")
    launch = nw_mod.key_value_file(run_dir / "launch")
    record["boot_sig"] = launch.get("boot_sig")
    if launch.get("binary_build_id") != record["binary_build_id"]:
        raise RuntimeError("launch binary_build_id mismatch")
    if not base.ARCH_FINAL_RE.findall(boot_log) or not base.SYSV_922_RE.search(boot_log):
        raise RuntimeError("missing rom=v02.28 Coherent Memory or osVersion=0x0922 witness")
    vm_fails = vm_policy.policy_failures(boot_log, expect=vm_policy.GUEST_CONTROLLED, disk_asks_for_vm=True)
    record["vm_policy"] = vm_policy.read(boot_log).to_dict()
    if vm_fails:
        raise RuntimeError(f"VM policy check failed: {vm_fails}")
    dserr = failure_bundle.analyze_dserr(boot_log)
    record["dserr"] = {"status": dserr.status, "transitions": base.dserr_transitions(dserr.samples)}
    if dserr.status != "clean" or observe.saw_guest_crash(boot_log):
        raise RuntimeError(f"guest DSErrCode/crash detected: {record['dserr']}")
    fp = fast_path.receipts(boot_log, runner="api-compat-pilot")
    ss_fp = scrub_host_paths(
        subprocess.check_output(
            [sys.executable, str(TOOLS / "diagnostics" / "ss-fastpath.py"), str(boot_log_path)], text=True
        ).strip(),
        boot_log_path,
    )
    record["fastpath"] = {"state": fp.get("jitFastPathState"), "ss_fastpath_cli": ss_fp}
    if fp.get("jitFastPathState") != "LIVE":
        raise RuntimeError(f"JIT fast path not LIVE: {fp}")
    qd2d = qd.parse_qd2d_counters(boot_log)
    witness = qd.verify_arm_adapter_witness(arm, boot_log, base.parse_boot_counters(boot_log), qd2d, "api-compat")
    record["adapter_witness"] = witness
    record["qd2d_summary"] = qd2d.get("summary")
    sd = record["shutdown"]
    clean = sd.get("exit_code") == 0 and bool(sd.get("powerdown")) and observe.saw_clean_shutdown(boot_log)
    record["clean_shutdown"] = clean
    if not clean:
        raise RuntimeError(f"unclean shutdown: {sd}")

    journal = base.read_testout_journal(exchange, run_dir, journal_name=JOURNAL_NAME)
    (run_dir / JOURNAL_NAME).write_text(journal)
    if not keep_clones:
        exchange.unlink(missing_ok=True)
    host = {
        "emulator": "SheepStation",
        "profile": PROFILE,
        "display_arm": arm,
        "rtc_epoch": RTC_EPOCH,
        "binary_sha256": record["binary_sha256"],
        "binary_build_id": record["binary_build_id"],
        "boot_sig": record["boot_sig"],
        "lease_token": record["lease_token"],
        "shutdown": f"exit_code={sd.get('exit_code')} powerdown={bool(sd.get('powerdown'))} clean={clean}",
        "dserr": record["dserr"]["status"],
        "fastpath": ss_fp,
        "vm_policy": record["vm_policy"],
        "adapter_witness": witness.get("kind"),
        "qd2d": record["qd2d_summary"],
    }
    _, findings = api_compat.ingest(journal, profile=route, root=store_root, host=host, probe_bin=probe_bin)
    record["ingest_findings"] = [f.line() for f in findings]
    record["verdict"] = "FAIL" if findings else "PASS"
    (run_dir / "result.json").write_text(json.dumps(record, indent=2, sort_keys=True, default=str) + "\n")
    print(
        f"{record['verdict']} [route={route} arm={arm}] shutdown={host['shutdown']} "
        f"dserr={host['dserr']} fastpath={fp.get('jitFastPathState')} "
        f"binary_sha256={record['binary_sha256']} build_id={record['binary_build_id']}",
        flush=True,
    )
    print(f"  ss-fastpath: {ss_fp}", flush=True)
    for line in record["ingest_findings"]:
        print(f"  {line}", flush=True)
    return record


def main(argv: list[str] | None = None) -> int:
    import run_display_baseline as base

    ap = argparse.ArgumentParser(description=__doc__.split("\n", 1)[0])
    ap.add_argument("--system", type=Path, default=base.DEFAULT_SYSTEM)
    ap.add_argument("--probe-bin", type=Path, default=DEFAULT_PROBE_BIN)
    ap.add_argument("--run-dir", type=Path, required=True)
    ap.add_argument("--store", type=Path, default=API_COMPAT)
    ap.add_argument("--routes", nargs="+", choices=tuple(ROUTE_ARMS), default=list(ROUTE_ARMS))
    ap.add_argument("--keep-clones", action="store_true")
    args = ap.parse_args(argv)
    if not args.probe_bin.is_file():
        print(f"UNMEASURED: probe binary missing at {args.probe_bin}", file=sys.stderr)
        return 2
    failed = False
    for route in args.routes:
        try:
            rec = run_route(
                route,
                system_disk=args.system,
                probe_bin=args.probe_bin,
                run_dir=args.run_dir / route,
                store_root=args.store,
                keep_clones=args.keep_clones,
            )
            failed = failed or rec["verdict"] != "PASS"
        except Exception as exc:  # noqa: BLE001 - report and continue to the next route
            print(f"FAIL [route={route}] {type(exc).__name__}: {exc}", flush=True)
            failed = True
    report = api_compat.build_report(args.store)
    print("\n".join(report.lines), flush=True)
    return 1 if failed or report.failing else 0


if __name__ == "__main__":
    sys.exit(main())
