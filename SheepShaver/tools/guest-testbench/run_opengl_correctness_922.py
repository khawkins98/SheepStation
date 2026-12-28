#!/usr/bin/env python3
"""Functional shared-lease runner for #279 Section 2 OpenGL correctness checks.

Runs on the supported Mac OS 9.2.2 x v02.28 ROM x Coherent Memory arm using
FUNCTIONAL SHARED-LEASE BOOTS ONLY (`admission_mode="shared"`, never `--exclusive`).

Modes:
  apple-indexed           Stock Apple Software GL (NS_OPENGL_SPIKE=0) -> OpenGLIndexedProbe
  hosted-indexed-cva-on   Hosted GL CVA ON (NS_OPENGL_SPIKE=1, CVA=1) -> OpenGLIndexedProbe
  hosted-indexed-cva-off  Hosted GL CVA OFF (NS_OPENGL_SPIKE=1, CVA=0) -> OpenGLIndexedProbe
  hosted-pair-interleaved Hosted GL (NS_OPENGL_SPIKE=1) -> OpenGLPairInterleavedProbe

No MCP or Guest Agent verdict channels. Evidence is retained outside /tmp.
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import re
import sys
import time
from typing import Any

HERE = Path(__file__).resolve().parent
TOOLS = HERE.parent
SHEEPSHAVER = TOOLS.parent
E2E = SHEEPSHAVER / "e2e"
API_COMPAT = TOOLS / "api-compat"
for _p in (HERE, TOOLS, E2E, API_COMPAT):
    if str(_p) not in sys.path:
        sys.path.insert(0, str(_p))

import opengl_correctness_journal as ocj  # noqa: E402

PROFILE = "newworld-native-product-v0228"
RTC_EPOCH = "3879103029"
DEFAULT_BUILD_DIR = SHEEPSHAVER / "build" / "guest-testbench"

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

OPENGL_SUMMARY_RE = re.compile(
    r"^\[OPENGL-SPIKE\] summary swaps=(\d+) rejected=(\d+) swap-us=(\d+) "
    r"readback-us=(\d+) max-swap-us=(\d+) timed=(\d+)$",
    re.M,
)
OPENGL_CVA_RE = re.compile(r"^\[OPENGL-SPIKE\] cva=([01]) \(NS_OPENGL_SPIKE_CVA\)$", re.M)

MODES = (
    "apple-indexed",
    "hosted-indexed-cva-on",
    "hosted-indexed-cva-off",
    "hosted-pair-interleaved",
)


def mode_spec(mode: str) -> dict[str, Any]:
    if mode == "apple-indexed":
        return {
            "app": "OpenGLIndexedProbe",
            "journal": "opengl_indexed_probe.txt",
            "hosted": False,
            "cva": False,
            "expected_swaps": 0,
            "kind": "indexed",
            "route": "apple-gl",
        }
    if mode == "hosted-indexed-cva-on":
        return {
            "app": "OpenGLIndexedProbe",
            "journal": "opengl_indexed_probe.txt",
            "hosted": True,
            "cva": True,
            "expected_swaps": 19,
            "kind": "indexed",
            "route": "hosted-gl",
        }
    if mode == "hosted-indexed-cva-off":
        return {
            "app": "OpenGLIndexedProbe",
            "journal": "opengl_indexed_probe.txt",
            "hosted": True,
            "cva": False,
            "expected_swaps": 13,
            "kind": "indexed",
            "route": "hosted-gl",
        }
    if mode == "hosted-pair-interleaved":
        return {
            "app": "OpenGLPairInterleavedProbe",
            "journal": "opengl_abi_probe.txt",
            "hosted": True,
            "cva": True,
            "expected_swaps": 15,
            "kind": "pair",
            "route": "hosted-gl",
        }
    raise ValueError(f"unsupported mode: {mode!r}")


def mode_env(mode: str) -> dict[str, str]:
    spec = mode_spec(mode)
    env = {
        **_ATI_OFF,
        "NS_SHEEPSTATION_DISPLAY": "1",
        "NS_SHEEPSTATION_DISPLAY_ACCEL": "off",
        "NS_OPENGL_SPIKE": "1" if spec["hosted"] else "0",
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
    if spec["hosted"]:
        env["NS_OPENGL_SPIKE_TIMINGS"] = "1"
        env["NS_OPENGL_SPIKE_CVA"] = "1" if spec["cva"] else "0"
    return env


def run_mode(
    mode: str,
    *,
    system_disk: Path,
    probe_bin: Path,
    run_dir: Path,
    keep_clones: bool = False,
) -> dict[str, Any]:
    import run_display_baseline as base
    import run_qd_accel_suite as qd
    from sse2e import failure_bundle, fast_path, finder, guards, native_nvram, observe, rpc, vm_policy, waits
    from sse2e import newworld as nw_mod
    from sse2e.driver import UiDriver
    from sse2e.session import GuestSession, file_sha256

    spec = mode_spec(mode)
    app_name = spec["app"]
    journal_name = spec["journal"]
    run_dir = run_dir.resolve()
    run_dir.mkdir(parents=True, exist_ok=True)
    clone_disk = run_dir / "system.dsk"
    invocation_start = int(time.time())
    exchange = base.build_testout_disk(run_dir, probe_bin.resolve(), app_name=app_name)
    env = {**mode_env(mode), "NS_M18_DISK_CLASSIC_IMAGE": str(exchange)}

    record: dict[str, Any] = {
        "mode": mode,
        "app": app_name,
        "profile": PROFILE,
        "admission": "shared",
        "verdict": "UNMEASURED",
        "system_disk": str(system_disk.resolve()),
        "probe_sha256": file_sha256(probe_bin.resolve()),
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
            allow_exclusive_admission=False,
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
                finder.open_path(
                    driver,
                    ("TestOut",),
                    focus_desktop=True,
                    timeout=35.0,
                    settle_restore=waits.DEFAULT_RESTORE_SETTLE_S,
                )
                driver.key("esc")
                driver.type_text(app_name, delay=0.06)
                time.sleep(0.7)
                launch_offset = len(guest.log_text())
                driver.key("super-o")
                if spec["hosted"]:
                    deadline = time.monotonic() + 45.0
                    while time.monotonic() < deadline and "[OPENGL-SPIKE] selector=408 " not in guest.log_text()[launch_offset:]:
                        time.sleep(0.3)
                else:
                    time.sleep(2.5)
                driver.wait_for(finder.is_finder_owner, timeout=45.0, step=f"{app_name} returned to Finder")
                finder.close_to_desktop(driver, timeout=25.0)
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

    arch_match = re.search(r"^\[ARCHITECTURE\] architecture=coherent .*$", boot_log, re.M)
    arch_lines = base.ARCH_FINAL_RE.findall(boot_log)
    sysv_match = base.SYSV_922_RE.search(boot_log)
    if not arch_lines or not arch_match or not sysv_match:
        raise RuntimeError("missing rom=v02.28 Coherent Memory or osVersion=0x0922 witness")
    record["arch_witness"] = arch_match.group(0)
    record["sysv_witness"] = sysv_match.group(0)

    vm_fails = vm_policy.policy_failures(boot_log, expect=vm_policy.GUEST_CONTROLLED, disk_asks_for_vm=True)
    vm_info = vm_policy.read(boot_log).to_dict()
    record["vm_policy"] = vm_info
    if vm_fails:
        raise RuntimeError(f"VM policy check failed: {vm_fails}")

    dserr = failure_bundle.analyze_dserr(boot_log)
    record["dserr"] = {"status": dserr.status, "transitions": base.dserr_transitions(dserr.samples)}
    if dserr.status != "clean" or observe.saw_guest_crash(boot_log):
        raise RuntimeError(f"guest DSErrCode/crash detected: {record['dserr']}")

    fp = fast_path.receipts(boot_log, runner=f"opengl-correctness-{mode}")
    record["fastpath_state"] = fp.get("jitFastPathState")
    if fp.get("jitFastPathState") != "LIVE":
        raise RuntimeError(f"JIT fast path not LIVE: {fp}")

    cva_matches = OPENGL_CVA_RE.findall(boot_log)
    gl_summaries = [
        {
            "swaps": int(m.group(1)),
            "rejected": int(m.group(2)),
            "swap_us": int(m.group(3)),
            "readback_us": int(m.group(4)),
            "max_swap_us": int(m.group(5)),
            "timed": int(m.group(6)),
        }
        for m in OPENGL_SUMMARY_RE.finditer(boot_log)
    ]
    record["opengl_spike_cva"] = cva_matches
    record["opengl_spike_summaries"] = gl_summaries
    if spec["hosted"]:
        exp_cva_str = "1" if spec["cva"] else "0"
        if cva_matches != [exp_cva_str]:
            raise RuntimeError(f"expected [OPENGL-SPIKE] cva={exp_cva_str}, got {cva_matches}")
        if (
            len(gl_summaries) != 1
            or gl_summaries[0]["swaps"] != spec["expected_swaps"]
            or gl_summaries[0]["rejected"] != 0
        ):
            raise RuntimeError(
                f"expected 1 Hosted GL summary swaps={spec['expected_swaps']} rejected=0, got {gl_summaries}"
            )
    else:
        if gl_summaries or cva_matches:
            raise RuntimeError(f"unexpected Hosted GL lines on apple-gl route: cva={cva_matches} summaries={gl_summaries}")

    sd = record["shutdown"]
    clean = sd.get("exit_code") == 0 and bool(sd.get("powerdown")) and observe.saw_clean_shutdown(boot_log)
    record["clean_shutdown"] = clean
    if not clean:
        raise RuntimeError(f"unclean shutdown: {sd}")

    journal = base.read_testout_journal(exchange, run_dir, journal_name=journal_name)
    (run_dir / journal_name).write_text(journal, encoding="ascii")
    if not keep_clones:
        exchange.unlink(missing_ok=True)

    if spec["kind"] == "indexed":
        parsed = ocj.validate_indexed_journal(journal, expect_route=spec["route"], expect_cva=spec["cva"])
    else:
        parsed = ocj.validate_pair_interleaved_journal(journal)
    record["journal_check"] = parsed
    record["verdict"] = "PASS"
    (run_dir / "result.json").write_text(json.dumps(record, indent=2, sort_keys=True, default=str) + "\n")
    print(
        f"VERDICT PASS [mode={mode}] shutdown=exit_code={sd.get('exit_code')} powerdown={bool(sd.get('powerdown'))} "
        f"clean={clean} dserr={dserr.status} fastpath={fp.get('jitFastPathState')} "
        f"vm={vm_info.get('label')} binary_sha256={record['binary_sha256']} probe_sha256={record['probe_sha256']}",
        flush=True,
    )
    print(f"  arch={record['arch_witness']} sysv={record['sysv_witness']}", flush=True)
    if gl_summaries:
        print(f"  opengl_spike_cva={cva_matches} summary={gl_summaries[0]}", flush=True)
    return record


def main(argv: list[str] | None = None) -> int:
    import run_display_baseline as base
    import run_sheepstation_hosted_opengl as ho

    ap = argparse.ArgumentParser(description=__doc__.split("\n", 1)[0])
    ap.add_argument("--mode", choices=MODES, required=True)
    ap.add_argument("--system", type=Path, default=base.DEFAULT_SYSTEM)
    ap.add_argument("--probe-bin", type=Path, default=None)
    ap.add_argument("--run-dir", type=Path, required=True)
    ap.add_argument("--keep-clones", action="store_true")
    args = ap.parse_args(argv)

    spec = mode_spec(args.mode)
    probe_bin = args.probe_bin or (DEFAULT_BUILD_DIR / f"{spec['app']}.bin")
    if not probe_bin.is_file():
        print(f"UNMEASURED: probe binary missing at {probe_bin}", file=sys.stderr)
        return 2
    st = ho.inspect_hfs_opengl_state(args.system)
    active = tuple(st["libraries"].get("Extensions/OpenGLLibrary", ()))
    if spec["hosted"]:
        if active != ho.HOSTED_OPENGL_FORKS:
            raise RuntimeError(f"system disk does not carry Hosted OpenGLLibrary: {st['libraries']}")
    else:
        if active != ho.APPLE_OPENGL_FORKS:
            raise RuntimeError(f"system disk does not carry stock Apple OpenGLLibrary: {st['libraries']}")

    run_mode(
        args.mode,
        system_disk=args.system,
        probe_bin=probe_bin,
        run_dir=args.run_dir,
        keep_clones=args.keep_clones,
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
