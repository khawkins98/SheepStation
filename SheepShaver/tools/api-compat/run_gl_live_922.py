#!/usr/bin/env python3
"""Issue #205 Section 9A OpenGL API compat pilot: live 9.2.2 Apple GL vs Hosted GL run.

Boots universal Mac OS 9.2.2 (ROM ``v02.28``, profile ``newworld-native-product-v0228``)
at least twice per route on private APFS clones with ``NS_RTC_EPOCH=3879103029`` pinned,
running the **same unmodified** trap-free ``ApiCompatGLProbe`` PEF binary from a ``TestOut``
exchange disk under both routes:

* ``sheepstation-guest-fallback``: stock Apple Software OpenGL (``NS_OPENGL_SPIKE=0`` with
  Apple's ``OpenGLLibrary`` in ``Extensions``).
* ``sheepstation-accelerated``: SheepStation Hosted OpenGL Preview (``NS_OPENGL_SPIKE=1``
  with SheepRazor's ``OpenGLLibrary`` installed onto a private clone via
  ``Hosted OpenGL Setup.iso``).

Each repeat is staged via ``api_compat.stage_raw_run`` and verified for zero non-allowlisted
drift across repeats via ``api_compat.check_repeatability`` before filing into
``observations/``. ``references/hardware-ppc-922/`` is never written here and remains
explicitly ``UNMEASURED``.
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
API_COMPAT = HERE
TOOLS = HERE.parent
SHEEPSHAVER = TOOLS.parent
E2E = SHEEPSHAVER / "e2e"
for _p in (API_COMPAT, TOOLS, E2E):
    if str(_p) not in sys.path:
        sys.path.insert(0, str(_p))

import api_compat  # noqa: E402

PROFILE = "newworld-native-product-v0228"
RTC_EPOCH = "3879103029"
DEFAULT_PROBE_BIN = SHEEPSHAVER / "build" / "api-compat-gl-probe" / "ApiCompatGLProbe.bin"
DEFAULT_HOSTED_SETUP_ISO = Path(
    "/Users/Shared/macemu/workloads/quake3-demo/branch-review.uPkgWv/managed_setup_out/Hosted OpenGL Setup.iso"
)
APP_NAME = "ApiCompatGLProbe"
JOURNAL_NAME = "api_compat_probe.txt"
ROUTE_FILE = "api_compat_route.txt"
ROUTES = (api_compat.FALLBACK, api_compat.ACCELERATED)
EXPECTED_OFFSCREEN_SWAPS = 3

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

PROBE_TITLE_RE = re.compile(
    r"^\[APP\] frontApp='ApiCompatGLProbe' modal=0 win=0x[0-9a-fA-F]+ "
    r"title='(API GL Done|API GL Fail)' ticks=(\d+)$",
    re.M,
)
OPENGL_SUMMARY_RE = re.compile(
    r"^\[OPENGL-SPIKE\] summary swaps=(\d+) rejected=(\d+) swap-us=(\d+) readback-us=(\d+) max-swap-us=(\d+) timed=(\d+)$",
    re.M,
)


def route_env(route: str) -> dict[str, str]:
    """Exact launch environment for one OpenGL compat route."""
    if route not in ROUTES:
        raise ValueError(f"unsupported live GL route: {route!r}")
    hosted = route == api_compat.ACCELERATED
    env = {
        **_ATI_OFF,
        "NS_SHEEPSTATION_DISPLAY": "1",
        "NS_SHEEPSTATION_DISPLAY_ACCEL": "off",
        "NS_OPENGL_SPIKE": "1" if hosted else "0",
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
    if hosted:
        env["NS_OPENGL_SPIKE_TIMINGS"] = "1"
    return env


def scrub_host_paths(text: str, boot_log_path: Path) -> str:
    return text.replace(str(boot_log_path), boot_log_path.name)


def parse_opengl_spike_summary(boot_log: str) -> list[dict[str, int]]:
    out = []
    for m in OPENGL_SUMMARY_RE.finditer(boot_log):
        out.append(
            {
                "swaps": int(m.group(1)),
                "rejected": int(m.group(2)),
                "swap_us": int(m.group(3)),
                "readback_us": int(m.group(4)),
                "max_swap_us": int(m.group(5)),
                "timed": int(m.group(6)),
            }
        )
    return out


def build_exchange_disk(run_dir: Path, probe_bin: Path, route: str) -> Path:
    import run_display_baseline as base

    disk = base.build_testout_disk(run_dir, probe_bin, app_name=APP_NAME)
    hint = run_dir / ROUTE_FILE
    hint.write_text(route + "\n", encoding="ascii")
    hfs_home = run_dir / "hfs-route"
    hfs_home.mkdir(exist_ok=True)
    env = {**os.environ, "HOME": str(hfs_home)}
    tools = {n: shutil.which(n) for n in ("hmount", "hcopy", "humount")}
    mnt = subprocess.run(
        [str(tools["hmount"]), str(disk), "1"], env=env, text=True, capture_output=True, timeout=30
    )
    if mnt.returncode != 0:
        raise RuntimeError(f"hmount TestOut failed: {mnt.stdout}{mnt.stderr}")
    try:
        cp = subprocess.run(
            [str(tools["hcopy"]), "-t", str(hint), f":{ROUTE_FILE}"],
            env=env,
            text=True,
            capture_output=True,
            timeout=30,
        )
        if cp.returncode != 0:
            raise RuntimeError(f"hcopy {ROUTE_FILE} failed: {cp.stdout}{cp.stderr}")
    finally:
        subprocess.run([str(tools["humount"])], env=env, text=True, capture_output=True, timeout=30)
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
            finder.open_app(driver, APP_NAME, parent_title="TestOut", title_contains="API GL", timeout=45.0)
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
        raise RuntimeError("ApiCompatGLProbe never reported 'API GL Done|Fail' foreground ownership")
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
        raise RuntimeError("ApiCompatGLProbe did not return foreground ownership to Finder")
    finder.close_to_desktop(driver, timeout=25.0)
    return {"title": match.group(1), "done_ticks": int(match.group(2))}


def prepare_hosted_opengl_disk(source_disk: Path, dest_disk: Path, setup_iso: Path, prep_dir: Path) -> Path:
    import run_display_baseline as base
    import run_qd_accel_suite as qd
    import run_sheepstation_hosted_opengl as ho
    from sse2e import finder, guards, native_nvram, observe, volumes, waits
    from sse2e.driver import UiDriver
    from sse2e.session import GuestSession

    st = ho.inspect_hfs_opengl_state(source_disk)
    if tuple(st["libraries"].get("Extensions/OpenGLLibrary", ())) != ho.APPLE_OPENGL_FORKS:
        raise RuntimeError(f"source disk does not carry stock Apple OpenGLLibrary: {st['libraries']}")
    if not setup_iso.is_file():
        raise RuntimeError(f"Hosted OpenGL Setup.iso missing at {setup_iso}")
    print(f"Preparing private Hosted OpenGL clone at {dest_disk} using {setup_iso.name}...", flush=True)
    prep_dir = prep_dir.resolve()
    prep_dir.mkdir(parents=True, exist_ok=True)
    staging_disk = dest_disk.with_suffix(".staging.dsk")
    staging_disk.unlink(missing_ok=True)
    env = {
        **_ATI_OFF,
        "NS_SHEEPSTATION_DISPLAY": "1",
        "NS_SHEEPSTATION_DISPLAY_ACCEL": "off",
        "NS_OPENGL_SPIKE": "1",
        "NS_UI_AUTH": "1",
        "NS_RTC_EPOCH": RTC_EPOCH,
        "NS_M18_GUEST_VM_OFF": "0",
        "NS_M18_ATAPI_DEVICE": "1",
    }
    invocation_start = int(time.time())
    shutdown: dict[str, Any] | None = None
    slot_run_dir: Path | None = None
    try:
        with GuestSession(
            source_disk.resolve(),
            prep_dir / "ui",
            profile=PROFILE,
            clone_dest=staging_disk,
            extra_env=env,
            native=native_nvram.launch_inputs("off"),
            foreground_qualified=True,
            admission_mode="shared",
            allow_exclusive_admission=True,
            timeout=300,
            emulator_args=("--ether", "slirp", "--screen", "win/1024/768"),
        ) as guest:
            try:
                slot_run_dir = guest.lease_identity.run_dir
                base.exact_lease_identity(slot_run_dir, min_start=invocation_start, require_live=True)
                if not qd.wait_for_desktop_fast_aaud(guest, 160.0):
                    raise RuntimeError("Finder desktop not reached during Hosted OpenGL install")
                time.sleep(2.0)
                inserted = volumes.optical_insert(guest.attach_rpc(), str(setup_iso))
                if not (inserted.get("ok") and inserted.get("present")):
                    raise RuntimeError(f"optical_insert failed: {inserted}")
                console = guest.attach_console()
                driver = UiDriver(
                    session=guest,
                    console=console,
                    snapshot_transport=guest.snapshot_transport,
                    dump_dir=guest.dump_dir,
                    artifacts_dir=prep_dir,
                    guard_pipeline=guards.GuardPipeline([guards.DSErrGuard(), guards.DiskRepairGuard()]),
                )
                finder.open_path(
                    driver,
                    ("Hosted OpenGL Setup", "Hosted OpenGL"),
                    focus_desktop=True,
                    timeout=35.0,
                    settle_restore=waits.DEFAULT_RESTORE_SETTLE_S,
                )
                driver.key("esc")
                driver.type_text("Install Hosted OpenGL", delay=0.06)
                time.sleep(0.7)
                driver.key("super-o")
                modal_snap = driver.wait_for(
                    lambda s: s.modal_active or s.front_window_is_dialog_record,
                    timeout=30.0,
                    step="Install Hosted OpenGL completion dialog",
                )
                detail = json.dumps(modal_snap.raw)
                if "Hosted OpenGL setup stopped." in detail or "Could not open the setup log." in detail:
                    raise RuntimeError(f"Install Hosted OpenGL failed: {detail}")
                driver.key("return")
                driver.wait_for(finder.is_finder_owner, timeout=25.0, step="Install Hosted OpenGL returned to Finder")
                shutdown = guest.shutdown(timeout=90.0)
            finally:
                base._safe_copy_artifacts(guest, slot_run_dir, prep_dir)
                qd._terminate_bound_lease_if_unclean(guest, slot_run_dir, shutdown, invocation_start)
        boot_log = (prep_dir / "boot.log").read_text(errors="replace")
        if not (shutdown and shutdown.get("exit_code") == 0 and shutdown.get("powerdown") and observe.saw_clean_shutdown(boot_log)):
            raise RuntimeError(f"Hosted OpenGL install boot did not shut down cleanly: {shutdown}")
        hfs_state = ho.inspect_hfs_opengl_state(staging_disk)
        libs = hfs_state["libraries"]
        if (
            tuple(libs.get("Extensions/OpenGLLibrary", ())) != ho.HOSTED_OPENGL_FORKS
            or tuple(libs.get("OpenGL Spike Backup/OpenGLLibrary", ())) != ho.APPLE_OPENGL_FORKS
        ):
            raise RuntimeError(f"Hosted OpenGL install verification failed: {libs}")
        os.replace(staging_disk, dest_disk)
    except BaseException:
        staging_disk.unlink(missing_ok=True)
        raise
    print(f"Prepared Hosted OpenGL clone: OpenGLLibrary={libs['Extensions/OpenGLLibrary'][0][:16]}...", flush=True)
    return dest_disk


def run_repeat(
    route: str,
    repeat_idx: int,
    *,
    system_disk: Path,
    probe_bin: Path,
    run_dir: Path,
    staged_dir: Path,
    keep_clones: bool = False,
) -> dict[str, Any]:
    import run_display_baseline as base
    import run_qd_accel_suite as qd
    from sse2e import failure_bundle, fast_path, guards, native_nvram, observe, rpc, vm_policy
    from sse2e import newworld as nw_mod
    from sse2e.driver import UiDriver
    from sse2e.session import GuestSession, file_sha256

    run_dir = run_dir.resolve()
    run_dir.mkdir(parents=True, exist_ok=True)
    clone_disk = run_dir / "system.dsk"
    invocation_start = int(time.time())
    exchange = build_exchange_disk(run_dir, probe_bin.resolve(), route)
    env = {**route_env(route), "NS_M18_DISK_CLASSIC_IMAGE": str(exchange)}
    record: dict[str, Any] = {
        "route": route,
        "repeat": repeat_idx,
        "profile": PROFILE,
        "verdict": "UNMEASURED",
    }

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
    fp = fast_path.receipts(boot_log, runner="api-compat-gl-pilot")
    ss_fp = scrub_host_paths(
        subprocess.check_output(
            [sys.executable, str(TOOLS / "diagnostics" / "ss-fastpath.py"), str(boot_log_path)],
            text=True,
            timeout=60,
        ).strip(),
        boot_log_path,
    )
    record["fastpath"] = {"state": fp.get("jitFastPathState"), "ss_fastpath_cli": ss_fp}
    if fp.get("jitFastPathState") != "LIVE":
        raise RuntimeError(f"JIT fast path not LIVE: {fp}")

    gl_summaries = parse_opengl_spike_summary(boot_log)
    record["opengl_spike"] = gl_summaries
    if route == api_compat.ACCELERATED:
        if len(gl_summaries) != 1 or gl_summaries[0]["swaps"] != EXPECTED_OFFSCREEN_SWAPS or gl_summaries[0]["rejected"] != 0:
            raise RuntimeError(
                f"expected 1 Hosted OpenGL summary with swaps={EXPECTED_OFFSCREEN_SWAPS}, rejected=0; got {gl_summaries}"
            )
    else:
        if gl_summaries:
            raise RuntimeError(f"unexpected Hosted OpenGL summary on fallback route: {gl_summaries}")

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
        "rtc_epoch": RTC_EPOCH,
        "binary_sha256": record["binary_sha256"],
        "binary_build_id": record["binary_build_id"],
        "boot_sig": record["boot_sig"],
        "lease_token": record["lease_token"],
        "shutdown": f"exit_code={sd.get('exit_code')} powerdown={bool(sd.get('powerdown'))} clean={clean}",
        "dserr": record["dserr"]["status"],
        "fastpath": ss_fp,
        "vm_policy": record["vm_policy"],
        "opengl_spike": {
            "enabled": route == api_compat.ACCELERATED,
            "summaries": gl_summaries,
        },
    }
    api_compat.stage_raw_run(
        journal,
        run_dir=staged_dir,
        profile=route,
        host=host,
        probe_bin=probe_bin,
    )
    record["staged_dir"] = str(staged_dir)
    record["host"] = host
    record["verdict"] = "PASS"
    (run_dir / "result.json").write_text(json.dumps(record, indent=2, sort_keys=True, default=str) + "\n")
    print(
        f"REPEAT {repeat_idx} PASS [route={route}] shutdown={host['shutdown']} "
        f"dserr={host['dserr']} fastpath={fp.get('jitFastPathState')} "
        f"binary_sha256={record['binary_sha256']} build_id={record['binary_build_id']}",
        flush=True,
    )
    print(f"  ss-fastpath: {ss_fp}", flush=True)
    if gl_summaries:
        print(f"  opengl_spike: {gl_summaries[0]}", flush=True)
    return record


def main(argv: list[str] | None = None) -> int:
    import run_display_baseline as base
    import run_sheepstation_hosted_opengl as ho

    ap = argparse.ArgumentParser(description=__doc__.split("\n", 1)[0])
    ap.add_argument("--system", type=Path, default=base.DEFAULT_SYSTEM)
    ap.add_argument("--hosted-system", type=Path, help="Optional pre-installed Hosted OpenGL 9.2.2 disk")
    ap.add_argument("--hosted-setup-iso", type=Path, default=DEFAULT_HOSTED_SETUP_ISO)
    ap.add_argument("--probe-bin", type=Path, default=DEFAULT_PROBE_BIN)
    ap.add_argument("--run-dir", type=Path, required=True)
    ap.add_argument("--store", type=Path, default=API_COMPAT)
    ap.add_argument("--routes", nargs="+", choices=ROUTES, default=list(ROUTES))
    ap.add_argument("--repeats", type=int, default=2)
    ap.add_argument("--no-ingest", action="store_true")
    ap.add_argument("--keep-clones", action="store_true")
    args = ap.parse_args(argv)
    if args.repeats < 2:
        print("FAIL: --repeats must be at least 2 for check-repeats verification", file=sys.stderr)
        return 1
    if not args.probe_bin.is_file():
        print(f"UNMEASURED: probe binary missing at {args.probe_bin}", file=sys.stderr)
        return 2

    args.run_dir.mkdir(parents=True, exist_ok=True)
    allowlist = api_compat.load_allowlist(args.store / "normalization.json")
    prepared_hosted: Path | None = None
    failed = False

    try:
        for route in args.routes:
            if route == api_compat.FALLBACK:
                disk = args.system
                st = ho.inspect_hfs_opengl_state(disk)
                if tuple(st["libraries"].get("Extensions/OpenGLLibrary", ())) != ho.APPLE_OPENGL_FORKS:
                    raise RuntimeError(f"fallback disk does not carry Apple OpenGLLibrary: {st['libraries']}")
            else:
                if args.hosted_system is not None:
                    disk = args.hosted_system
                    st = ho.inspect_hfs_opengl_state(disk)
                    if tuple(st["libraries"].get("Extensions/OpenGLLibrary", ())) != ho.HOSTED_OPENGL_FORKS:
                        raise RuntimeError(f"--hosted-system does not carry Hosted OpenGLLibrary: {st['libraries']}")
                else:
                    prepared_hosted = args.run_dir / "prepared-hosted-system.dsk"
                    disk = prepare_hosted_opengl_disk(
                        args.system,
                        prepared_hosted,
                        args.hosted_setup_iso,
                        args.run_dir / "prepare-hosted-opengl",
                    )

            staged_dirs: list[Path] = []
            for idx in range(1, args.repeats + 1):
                staged = args.run_dir / route / "staged" / f"run-{idx:02d}"
                run_repeat(
                    route,
                    idx,
                    system_disk=disk,
                    probe_bin=args.probe_bin,
                    run_dir=args.run_dir / route / f"repeat-{idx:02d}",
                    staged_dir=staged,
                    keep_clones=args.keep_clones,
                )
                staged_dirs.append(staged)

            ok, rep_lines, _ = api_compat.check_repeatability(staged_dirs, profile=route, allowlist=allowlist)
            print("\n".join(rep_lines), flush=True)
            if not ok:
                failed = True
                continue

            if not args.no_ingest:
                first_raw = (staged_dirs[0] / api_compat.RAW_PROBE_FILENAME).read_text(errors="replace")
                first_meta = json.loads((staged_dirs[0] / api_compat.RAW_META_FILENAME).read_text())
                _, findings = api_compat.ingest(
                    first_raw,
                    profile=route,
                    root=args.store,
                    host=first_meta.get("host"),
                    probe_bin=args.probe_bin,
                )
                for f in findings:
                    print(f.line(), flush=True)
                if any(not f.advisory for f in findings):
                    failed = True
                    continue
                print(f"INGESTED profile={route} probe_id={api_compat.GL_PROBE_ID}", flush=True)
    finally:
        if prepared_hosted is not None and not args.keep_clones:
            prepared_hosted.unlink(missing_ok=True)

    report = api_compat.build_report(args.store, probe_id=api_compat.GL_PROBE_ID)
    print("\n".join(report.lines), flush=True)
    return 1 if failed or report.failing else 0


if __name__ == "__main__":
    sys.exit(main())
