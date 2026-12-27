#!/usr/bin/env python3
"""Issue #205 Section 9B second API compat pilot: live 9.2.2 Sound Manager capture.

Boots universal Mac OS 9.2.2 (ROM ``v02.28``, profile ``newworld-native-product-v0228``)
at least twice on private APFS clones with ``NS_RTC_EPOCH=3879103029`` pinned and
SDL's ``disk`` audio driver capturing emulated Core99 AWACS output silently. Each repeat
runs the unmodified trap-free ``ApiCompatSoundProbe`` PEF binary from a ``TestOut``
exchange disk, stages its raw output and host metadata with ``api_compat.stage_raw_run``,
and checks zero non-allowlisted drift across repeats via ``api_compat.check_repeatability``
before ingesting into ``observations/sheepstation-guest-fallback/``.

Neither ``references/hardware-ppc-922/`` (physical PowerPC Mac OS 9.2.2 hardware) nor
``observations/sheepstation-accelerated/`` (prospective native Sound Manager mixing, not
implemented) is written here; both remain explicitly ``UNMEASURED``.
"""
from __future__ import annotations

import argparse
import array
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
DEFAULT_PROBE_BIN = SHEEPSHAVER / "build" / "api-compat-sound-probe" / "ApiCompatSoundProbe.bin"
APP_NAME = "ApiCompatSoundProbe"
JOURNAL_NAME = "api_compat_probe.txt"
ROUTE_FILE = "api_compat_route.txt"
ACTIVE_ROUTE = api_compat.FALLBACK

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
    r"^\[APP\] frontApp='ApiCompatSoundProbe' modal=0 win=0x[0-9a-fA-F]+ "
    r"title='(API Sound Done|API Sound Fail)' ticks=(\d+)$",
    re.M,
)
AUDIO_FORMAT_RE = re.compile(r"^Audio: (?P<rate>\d+) Hz, (?P<bits>\d+)-bit, (?P<channels>\d+) ch", re.M)
AUDIO_EXIT_RE = re.compile(r"^\[AUDIO-OUT\] when=exit (?P<body>.*)$", re.M)
AUDIO_BURST_RE = re.compile(
    r"^\[AUDIO-OUT\] burst=(?P<n>\d+) start_ms=(?P<start>\d+) end_ms=(?P<end>\d+) "
    r"src_frames=(?P<src>\d+) out_frames=(?P<out>\d+) peak=(?P<peak>\d+) "
    r"sources=(?P<sources>\S*) audible=(?P<audible>[01])\b",
    re.M,
)


def sound_env(pcm_path: Path) -> dict[str, str]:
    """Exact launch environment for one live Sound Manager probe repeat."""
    return {
        **_ATI_OFF,
        "NS_SHEEPSTATION_DISPLAY": "1",
        "NS_SHEEPSTATION_DISPLAY_ACCEL": "off",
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
        "SDL_AUDIODRIVER": "disk",
        "SDL_AUDIO_DISK_OUTPUT_FILE": str(pcm_path),
        "NS_AUDIO_OUT_RECEIPT": "1",
    }


def scrub_host_paths(text: str, boot_log_path: Path) -> str:
    return text.replace(str(boot_log_path), boot_log_path.name)


def parse_audio_out(boot_log: str, pcm_path: Path) -> dict[str, Any]:
    """Summarize [AUDIO-OUT] receipt and captured SDL/disk PCM frames (no host paths)."""
    fmt_m = AUDIO_FORMAT_RE.search(boot_log)
    exit_matches = list(AUDIO_EXIT_RE.finditer(boot_log))
    exit_kv: dict[str, str] = {}
    if exit_matches:
        for part in exit_matches[-1].group("body").split():
            if "=" in part:
                k, v = part.split("=", 1)
                exit_kv[k] = v
    bursts = [
        {k: (v if k == "sources" else int(v)) for k, v in m.groupdict().items()}
        for m in AUDIO_BURST_RE.finditer(boot_log)
    ]
    pcm_nonzero: int | None = None
    if pcm_path.is_file() and fmt_m:
        bits = int(fmt_m.group("bits"))
        ch = int(fmt_m.group("channels"))
        if bits == 16:
            data = pcm_path.read_bytes()
            fb = 2 * ch
            data = data[: len(data) - len(data) % fb]
            if fb == 4:
                words = array.array("I")
                words.frombytes(data)
                pcm_nonzero = len(words) - words.count(0)
            elif fb == 2:
                words = array.array("H")
                words.frombytes(data)
                pcm_nonzero = len(words) - words.count(0)
    return {
        "driver": "SDL/disk" if "Using SDL/disk audio output" in boot_log else "unknown",
        "guest_audio_path": "Mac OS 9.2.2 Sound Manager -> Core99 AWACS/Screamer DBDMA (dev_awacs.cpp) -> SDL3",
        "format": fmt_m.groupdict() if fmt_m else None,
        "exit_receipt": exit_kv,
        "burst_count": len(bursts),
        "audible_bursts": sum(1 for b in bursts if b.get("audible")),
        "pcm_nonzero_frames": pcm_nonzero,
    }


def build_exchange_disk(run_dir: Path, probe_bin: Path, route: str) -> Path:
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
            finder.open_app(driver, APP_NAME, parent_title="TestOut", title_contains="API Sound", timeout=45.0)
            break
        except finder.FinderOpenError:
            if attempt == 1:
                raise
            driver.key("ret")
            time.sleep(0.5)
            driver.key("esc")
            time.sleep(0.4)
    deadline = time.monotonic() + 40.0
    match = None
    while time.monotonic() < deadline:
        match = PROBE_TITLE_RE.search(guest.log_text()[launch_offset:])
        if match:
            break
        time.sleep(0.1)
    if match is None:
        raise RuntimeError("ApiCompatSoundProbe never reported 'API Sound Done|Fail' foreground ownership")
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
        raise RuntimeError("ApiCompatSoundProbe did not return foreground ownership to Finder")
    finder.close_to_desktop(driver, timeout=25.0)
    return {"title": match.group(1), "done_ticks": int(match.group(2))}


def run_repeat(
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
    pcm_path = run_dir / "capture.pcm"
    invocation_start = int(time.time())
    exchange = build_exchange_disk(run_dir, probe_bin.resolve(), ACTIVE_ROUTE)
    env = {**sound_env(pcm_path), "NS_M18_DISK_CLASSIC_IMAGE": str(exchange)}
    record: dict[str, Any] = {
        "repeat": repeat_idx,
        "route": ACTIVE_ROUTE,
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
            emulator_args=("--nosound", "false", "--ether", "slirp", "--screen", "win/1024/768"),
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
    fp = fast_path.receipts(boot_log, runner="api-compat-sound-pilot")
    ss_fp = scrub_host_paths(
        subprocess.check_output(
            [sys.executable, str(TOOLS / "diagnostics" / "ss-fastpath.py"), str(boot_log_path)], text=True
        ).strip(),
        boot_log_path,
    )
    record["fastpath"] = {"state": fp.get("jitFastPathState"), "ss_fastpath_cli": ss_fp}
    if fp.get("jitFastPathState") != "LIVE":
        raise RuntimeError(f"JIT fast path not LIVE: {fp}")
    sd = record["shutdown"]
    clean = sd.get("exit_code") == 0 and bool(sd.get("powerdown")) and observe.saw_clean_shutdown(boot_log)
    record["clean_shutdown"] = clean
    if not clean:
        raise RuntimeError(f"unclean shutdown: {sd}")

    audio_out = parse_audio_out(boot_log, pcm_path)
    record["audio_out"] = audio_out
    if not keep_clones:
        pcm_path.unlink(missing_ok=True)
    if audio_out["exit_receipt"].get("device_open") != "1":
        raise RuntimeError(f"audio device did not open: {audio_out}")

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
        "audio_out": audio_out,
    }
    api_compat.stage_raw_run(
        journal,
        run_dir=staged_dir,
        profile=ACTIVE_ROUTE,
        host=host,
        probe_bin=probe_bin,
    )
    record["staged_dir"] = str(staged_dir)
    record["host"] = host
    record["verdict"] = "PASS"
    (run_dir / "result.json").write_text(json.dumps(record, indent=2, sort_keys=True, default=str) + "\n")
    print(
        f"REPEAT {repeat_idx} PASS [route={ACTIVE_ROUTE}] shutdown={host['shutdown']} "
        f"dserr={host['dserr']} fastpath={fp.get('jitFastPathState')} "
        f"binary_sha256={record['binary_sha256']} build_id={record['binary_build_id']}",
        flush=True,
    )
    print(f"  ss-fastpath: {ss_fp}", flush=True)
    print(
        f"  audio_out: driver={audio_out['driver']} bursts={audio_out['burst_count']} "
        f"audible={audio_out['audible_bursts']} pcm_nonzero_frames={audio_out['pcm_nonzero_frames']}",
        flush=True,
    )
    return record


def main(argv: list[str] | None = None) -> int:
    import run_display_baseline as base

    ap = argparse.ArgumentParser(description=__doc__.split("\n", 1)[0])
    ap.add_argument("--system", type=Path, default=base.DEFAULT_SYSTEM)
    ap.add_argument("--probe-bin", type=Path, default=DEFAULT_PROBE_BIN)
    ap.add_argument("--run-dir", type=Path, required=True)
    ap.add_argument("--store", type=Path, default=API_COMPAT)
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

    staged_dirs: list[Path] = []
    records: list[dict[str, Any]] = []
    for idx in range(1, args.repeats + 1):
        staged = args.run_dir / "staged" / f"run-{idx:02d}"
        rec = run_repeat(
            idx,
            system_disk=args.system,
            probe_bin=args.probe_bin,
            run_dir=args.run_dir / f"repeat-{idx:02d}",
            staged_dir=staged,
            keep_clones=args.keep_clones,
        )
        records.append(rec)
        staged_dirs.append(staged)

    allowlist = api_compat.load_allowlist(args.store / "normalization.json")
    ok, rep_lines, _ = api_compat.check_repeatability(staged_dirs, profile=ACTIVE_ROUTE, allowlist=allowlist)
    print("\n".join(rep_lines), flush=True)
    if not ok:
        return 1

    if not args.no_ingest:
        first_raw = (staged_dirs[0] / api_compat.RAW_PROBE_FILENAME).read_text(errors="replace")
        first_meta = json.loads((staged_dirs[0] / api_compat.RAW_META_FILENAME).read_text())
        _, findings = api_compat.ingest(
            first_raw,
            profile=ACTIVE_ROUTE,
            root=args.store,
            host=first_meta.get("host"),
            probe_bin=args.probe_bin,
        )
        for f in findings:
            print(f.line(), flush=True)
        if any(not f.advisory for f in findings):
            return 1
        print(f"INGESTED profile={ACTIVE_ROUTE} probe_id={api_compat.SOUND_PROBE_ID}", flush=True)

    report = api_compat.build_report(args.store, probe_id=api_compat.SOUND_PROBE_ID)
    print("\n".join(report.lines), flush=True)
    return 1 if report.failing else 0


if __name__ == "__main__":
    sys.exit(main())
