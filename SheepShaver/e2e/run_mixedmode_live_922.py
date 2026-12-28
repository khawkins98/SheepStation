#!/usr/bin/env python3
"""Issue #205 Section 9 Anchor C: live Mac OS 9.2.2 (v02.28) Mixed-Mode callback probe runner.

Extends #209's offline Mixed-Mode callback contract to a booted universal Mac OS 9.2.2
(ROM ``v02.28``, profile ``newworld-native-product-v0228``) guest on a private APFS clone
under the shared host lease (``/tmp/ns-boot-flock``) with ``NS_RTC_EPOCH=3879103029``.

Launches the clean-room Retro68 PEF application ``MixedModeLiveProbe`` from a writable
``TestOut`` exchange disk, verifies its journal (callee ``r2``, argument order, return
value, ``RoutineDescriptor`` layout, restored caller ``r2``/``r1``, plus in-guest ``r2``
and argument-order negative controls), runs independent host-side mutant kills against
the captured journal, and requires clean DSErrCode, LIVE JIT fast path, and authentic
guest shutdown.
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import re
import subprocess
import sys
import time
from typing import Any

HERE = Path(__file__).resolve().parent
SHEEPSHAVER = HERE.parent
TOOLS = SHEEPSHAVER / "tools"
for _p in (HERE, TOOLS):
    if str(_p) not in sys.path:
        sys.path.insert(0, str(_p))

PROFILE = "newworld-native-product-v0228"
RTC_EPOCH = "3879103029"
DEFAULT_SYSTEM = Path("/Users/Shared/macemu/workloads/quake3-demo/fixture/quake3-installed.dsk")
DEFAULT_PROBE_BIN = SHEEPSHAVER / "build" / "guest-mixedmode-probe" / "MixedModeLiveProbe.bin"
APP_NAME = "MixedModeLiveProbe"
JOURNAL_NAME = "mixedmode_live_probe.txt"

PROBE_SCHEMA = "mixedmode-live-probe-v1"
PROBE_ID = "mixedmode-live-callback-v1"
TWO_ARG_C_PROC_INFO = 0x000003F1
ARG0 = 0x13572468
ARG1 = 0x24681357
SYNTHETIC_TOC = 0xCAFEBABE
MUTATED_TOC = 0xCAFEBABF
MIXED_MODE_TRAP = 0xAAFE
RD_VERSION = 7
POWERPC_ISA = 1

PROBE_TITLE_RE = re.compile(
    r"^\[APP\] frontApp='MixedModeLiveProbe' modal=0 win=0x[0-9a-fA-F]+ "
    r"title='(MixedMode Done|MixedMode Fail)' ticks=(\d+)$",
    re.M,
)


def expected_result(a: int, b: int, r2_val: int) -> int:
    return ((((a * 3) & 0xFFFFFFFF) ^ (b & 0xFFFFFFFF)) + (r2_val & 0xFFFF)) & 0xFFFFFFFF


def launch_env() -> dict[str, str]:
    """Pinned 9.2.2 product environment (private clone + shared lease, RTC pinned)."""
    return {
        "NS_UI_AUTH": "1",
        "NS_READY_CPU": "1",
        "NS_TERM_DUMP": "1",
        "NS_JIT_PHASE_LEDGER": "1",
        "NS_RTC_EPOCH": RTC_EPOCH,
        "NS_M18_GUEST_VM_OFF": "0",
        "NS_M18_DISK_CLASSIC": "1",
        "NS_M18_DISK_CLASSIC_DELAY": "2",
    }


def parse_journal(text: str) -> dict[str, str]:
    fields: dict[str, str] = {}
    for raw in text.replace("\r", "\n").splitlines():
        line = raw.strip()
        if not line:
            continue
        key, sep, value = line.partition("=")
        if not sep:
            raise ValueError(f"malformed journal line: {line!r}")
        if key in fields and key != "probe_status":
            raise ValueError(f"duplicate journal key: {key}")
        fields[key] = value
    return fields


def _u32(fields: dict[str, str], key: str) -> int:
    if key not in fields:
        raise AssertionError(f"missing required field {key}")
    return int(fields[key], 0) & 0xFFFFFFFF


def verify_journal(
    fields: dict[str, str],
    *,
    expected_synth_toc: int = SYNTHETIC_TOC,
    expected_real_args: tuple[int, int] = (ARG0, ARG1),
    require_os_922: bool = True,
) -> dict[str, Any]:
    """Verify every Mixed-Mode callback contract invariant from a parsed journal."""
    if fields.get("schema") != PROBE_SCHEMA:
        raise AssertionError(f"unexpected schema: {fields.get('schema')!r}")
    if fields.get("probe_id") != PROBE_ID:
        raise AssertionError(f"unexpected probe_id: {fields.get('probe_id')!r}")
    if fields.get("probe_status") != "complete":
        raise AssertionError(f"probe_status={fields.get('probe_status')!r} != 'complete'")
    if fields.get("mixedmode_contract") != "pass":
        raise AssertionError(f"mixedmode_contract={fields.get('mixedmode_contract')!r} != 'pass'")
    if require_os_922 and fields.get("os_version", "").lower() != "0x0922":
        raise AssertionError(f"os_version={fields.get('os_version')!r} != '0x0922'")

    caller_r2 = _u32(fields, "caller_r2_before")
    caller_r1 = _u32(fields, "caller_r1_before")
    if caller_r2 == 0:
        raise AssertionError("caller_r2_before must be nonzero")
    if caller_r1 == 0:
        raise AssertionError("caller_r1_before must be nonzero")

    # 1. Real compiler-emitted TVector + 2-arg RoutineDescriptor
    if fields.get("real_rd.alloc_ok") != "1" or fields.get("real_rd.ok") != "1":
        raise AssertionError(f"real_rd did not succeed: alloc={fields.get('real_rd.alloc_ok')} ok={fields.get('real_rd.ok')}")
    real_exp_toc = _u32(fields, "real_rd.expected_toc")
    real_r2 = _u32(fields, "real_rd.callee_r2")
    real_a = _u32(fields, "real_rd.arg0")
    real_b = _u32(fields, "real_rd.arg1")
    real_r1 = _u32(fields, "real_rd.callee_r1")
    real_ret = _u32(fields, "real_rd.retval")
    real_r2_after = _u32(fields, "real_rd.caller_r2_after")
    real_r1_after = _u32(fields, "real_rd.caller_r1_after")
    if real_exp_toc == 0 or real_r2 != real_exp_toc:
        raise AssertionError(f"real_rd callee_r2=0x{real_r2:08x} != expected_toc=0x{real_exp_toc:08x}")
    if (real_a, real_b) != expected_real_args:
        raise AssertionError(
            f"real_rd arg order mismatch: got (0x{real_a:08x}, 0x{real_b:08x}), "
            f"expected (0x{expected_real_args[0]:08x}, 0x{expected_real_args[1]:08x})"
        )
    if real_r1 == 0 or real_r1 > caller_r1 or (real_r1 & 0xF) != 0:
        raise AssertionError(
            f"real_rd callee_r1=0x{real_r1:08x} invalid vs caller_r1=0x{caller_r1:08x} (must be nonzero, <= caller_r1, 16B-aligned)"
        )
    want_real_ret = expected_result(real_a, real_b, real_exp_toc)
    if real_ret != want_real_ret:
        raise AssertionError(f"real_rd retval=0x{real_ret:08x} != expected 0x{want_real_ret:08x}")
    if real_r2_after != caller_r2:
        raise AssertionError(f"real_rd clobbered caller_r2: 0x{real_r2_after:08x} != 0x{caller_r2:08x}")
    if real_r1_after != caller_r1:
        raise AssertionError(f"real_rd clobbered caller_r1: 0x{real_r1_after:08x} != 0x{caller_r1:08x}")

    # 2. Guest-owned TVector with distinct nonzero synthetic TOC + RoutineDescriptor header
    if fields.get("synth_rd.alloc_ok") != "1" or fields.get("synth_rd.ok") != "1":
        raise AssertionError(f"synth_rd did not succeed: alloc={fields.get('synth_rd.alloc_ok')} ok={fields.get('synth_rd.ok')}")
    if _u32(fields, "synth_rd.rd_trap") != MIXED_MODE_TRAP:
        raise AssertionError(f"synth_rd.rd_trap={fields.get('synth_rd.rd_trap')!r} != 0x{MIXED_MODE_TRAP:04x}")
    if _u32(fields, "synth_rd.rd_version") != RD_VERSION:
        raise AssertionError(f"synth_rd.rd_version={fields.get('synth_rd.rd_version')!r} != {RD_VERSION}")
    if _u32(fields, "synth_rd.rd_isa") != POWERPC_ISA:
        raise AssertionError(f"synth_rd.rd_isa={fields.get('synth_rd.rd_isa')!r} != {POWERPC_ISA}")
    if _u32(fields, "synth_rd.rd_proc_info") != TWO_ARG_C_PROC_INFO:
        raise AssertionError(
            f"synth_rd.rd_proc_info={fields.get('synth_rd.rd_proc_info')!r} != 0x{TWO_ARG_C_PROC_INFO:08x}"
        )
    if fields.get("synth_rd.rd_proc_desc_matches_tv") != "1":
        raise AssertionError("synth_rd RoutineDescriptor procDescriptor does not point to guest TVector")

    synth_r2 = _u32(fields, "synth_rd.callee_r2")
    synth_a = _u32(fields, "synth_rd.arg0")
    synth_exp_a = _u32(fields, "synth_rd.expected_arg0")
    synth_b = _u32(fields, "synth_rd.arg1")
    synth_r1 = _u32(fields, "synth_rd.callee_r1")
    synth_ret = _u32(fields, "synth_rd.retval")
    synth_r2_after = _u32(fields, "synth_rd.caller_r2_after")
    synth_r1_after = _u32(fields, "synth_rd.caller_r1_after")
    if expected_synth_toc == 0 or expected_synth_toc == caller_r2:
        raise AssertionError(
            f"synthetic TOC 0x{expected_synth_toc:08x} must be nonzero and distinct from caller_r2 0x{caller_r2:08x}"
        )
    if synth_r2 != expected_synth_toc:
        raise AssertionError(f"synth_rd callee_r2=0x{synth_r2:08x} != expected 0x{expected_synth_toc:08x}")
    if synth_exp_a == 0 or synth_a != synth_exp_a or synth_b != ARG1:
        raise AssertionError(
            f"synth_rd arg order mismatch: got (0x{synth_a:08x}, 0x{synth_b:08x}), "
            f"expected (0x{synth_exp_a:08x}, 0x{ARG1:08x})"
        )
    if synth_r1 == 0 or synth_r1 > caller_r1 or (synth_r1 & 0xF) != 0:
        raise AssertionError(
            f"synth_rd callee_r1=0x{synth_r1:08x} invalid vs caller_r1=0x{caller_r1:08x} (must be nonzero, <= caller_r1, 16B-aligned)"
        )
    want_synth_ret = expected_result(synth_exp_a, ARG1, expected_synth_toc)
    if synth_ret != want_synth_ret:
        raise AssertionError(f"synth_rd retval=0x{synth_ret:08x} != expected 0x{want_synth_ret:08x}")
    if synth_r2_after != caller_r2:
        raise AssertionError(f"synth_rd clobbered caller_r2: 0x{synth_r2_after:08x} != 0x{caller_r2:08x}")
    if synth_r1_after != caller_r1:
        raise AssertionError(f"synth_rd clobbered caller_r1: 0x{synth_r1_after:08x} != 0x{caller_r1:08x}")

    # 3. Live guest negative control: mutated TVector TOC
    if fields.get("neg_toc.killed") != "1":
        raise AssertionError(f"neg_toc negative control was not killed: {fields.get('neg_toc.killed')!r}")
    mut_r2 = _u32(fields, "neg_toc.callee_r2")
    mut_exp_a = _u32(fields, "neg_toc.expected_arg0")
    mut_a = _u32(fields, "neg_toc.arg0")
    mut_b = _u32(fields, "neg_toc.arg1")
    mut_ret = _u32(fields, "neg_toc.retval")
    if mut_r2 != MUTATED_TOC or mut_r2 == SYNTHETIC_TOC:
        raise AssertionError(f"neg_toc callee_r2=0x{mut_r2:08x} != mutated 0x{MUTATED_TOC:08x}")
    if mut_a != mut_exp_a or mut_b != ARG1:
        raise AssertionError("neg_toc corrupted arguments")
    if mut_ret != expected_result(mut_exp_a, ARG1, MUTATED_TOC) or mut_ret == expected_result(mut_exp_a, ARG1, SYNTHETIC_TOC):
        raise AssertionError(f"neg_toc retval=0x{mut_ret:08x} did not reflect mutated TOC")
    if _u32(fields, "neg_toc.caller_r2_after") != caller_r2 or _u32(fields, "neg_toc.caller_r1_after") != caller_r1:
        raise AssertionError("neg_toc did not restore caller r2/r1")

    # 4. Live guest negative control: swapped argument order
    if fields.get("neg_swap.killed") != "1":
        raise AssertionError(f"neg_swap negative control was not killed: {fields.get('neg_swap.killed')!r}")
    swap_a = _u32(fields, "neg_swap.arg0")
    swap_b = _u32(fields, "neg_swap.arg1")
    swap_ret = _u32(fields, "neg_swap.retval")
    if (swap_a, swap_b) != (ARG1, ARG0):
        raise AssertionError(f"neg_swap args=(0x{swap_a:08x}, 0x{swap_b:08x}) != swapped (0x{ARG1:08x}, 0x{ARG0:08x})")
    if swap_ret != expected_result(ARG1, ARG0, real_exp_toc) or swap_ret == want_real_ret:
        raise AssertionError(f"neg_swap retval=0x{swap_ret:08x} did not reflect swapped argument order")
    if _u32(fields, "neg_swap.caller_r2_after") != caller_r2 or _u32(fields, "neg_swap.caller_r1_after") != caller_r1:
        raise AssertionError("neg_swap did not restore caller r2/r1")

    return {
        "os_version": fields.get("os_version"),
        "rom_version": fields.get("rom_version"),
        "vm_state": fields.get("vm_state"),
        "caller_r2": f"0x{caller_r2:08x}",
        "caller_r1": f"0x{caller_r1:08x}",
        "synth_callee_r2": f"0x{synth_r2:08x}",
        "synth_retval": f"0x{synth_ret:08x}",
        "neg_toc_killed": True,
        "neg_swap_killed": True,
    }


def run_host_mutant_kills(fields: dict[str, str], *, require_os_922: bool = True) -> list[str]:
    """Run independent host-side mutant kills against a passing journal."""
    killed: list[str] = []
    mutants: tuple[tuple[str, dict[str, str]], ...] = (
        ("r2_mutated_to_caller_toc", {"synth_rd.callee_r2": fields["caller_r2_before"]}),
        ("r2_mutated_to_zero", {"synth_rd.callee_r2": "0x00000000"}),
        ("arg_order_swapped_real", {"real_rd.arg0": f"0x{ARG1:08x}", "real_rd.arg1": f"0x{ARG0:08x}"}),
        ("arg_order_swapped_synth", {"synth_rd.arg0": f"0x{ARG1:08x}", "synth_rd.arg1": fields["synth_rd.expected_arg0"]}),
        ("caller_r2_clobbered", {"synth_rd.caller_r2_after": f"0x{SYNTHETIC_TOC:08x}"}),
        ("caller_r1_clobbered", {"synth_rd.caller_r1_after": f"0x{(_u32(fields, 'caller_r1_before') - 64):08x}"}),
    )
    for name, patch in mutants:
        mutated = dict(fields)
        mutated.update(patch)
        try:
            verify_journal(mutated, require_os_922=require_os_922)
        except AssertionError:
            killed.append(name)
        else:
            raise AssertionError(f"verifier failed to kill mutant {name}")
    return killed


def _drive_probe(guest: Any, driver: Any, *, shadow=None) -> dict[str, Any]:
    import run_display_baseline as base
    from sse2e import finder, waits

    finder.open_path(
        driver, ("TestOut",), focus_desktop=True, timeout=35.0, settle_restore=waits.DEFAULT_RESTORE_SETTLE_S
    )
    launch_offset = len(guest.log_text())
    finder.open_app(driver, APP_NAME, parent_title="TestOut", title_contains="MixedMode", timeout=45.0,
                    shadow=shadow)
    deadline = time.monotonic() + 30.0
    match = None
    while time.monotonic() < deadline:
        match = PROBE_TITLE_RE.search(guest.log_text()[launch_offset:])
        if match:
            break
        time.sleep(0.1)
    if match is None:
        raise RuntimeError("MixedModeLiveProbe never reported 'MixedMode Done|Fail' foreground ownership")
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
        raise RuntimeError("MixedModeLiveProbe did not return foreground ownership to Finder")
    finder.close_to_desktop(driver, timeout=25.0)
    return {"title": match.group(1), "done_ticks": int(match.group(2))}


def run_live(
    *,
    system_disk: Path,
    probe_bin: Path,
    run_dir: Path,
    keep_clones: bool = False,
    finder_shadow: bool = False,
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
    exchange = base.build_testout_disk(run_dir, probe_bin.resolve(), app_name=APP_NAME)
    env = {**launch_env(), "NS_M18_DISK_CLASSIC_IMAGE": str(exchange)}
    record: dict[str, Any] = {"profile": PROFILE, "verdict": "UNMEASURED"}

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
                from sse2e.finder_shadow import FinderShadow
                record["probe_focus"] = _drive_probe(
                    guest, driver, shadow=FinderShadow(guest) if finder_shadow else None
                )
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
    fp = fast_path.receipts(boot_log, runner="mixedmode-live-922")
    ss_fp = subprocess.check_output(
        [sys.executable, str(TOOLS / "diagnostics" / "ss-fastpath.py"), str(boot_log_path)],
        text=True,
        timeout=60,
    ).strip()
    record["fastpath"] = {"state": fp.get("jitFastPathState"), "ss_fastpath_cli": ss_fp}
    if fp.get("jitFastPathState") != "LIVE":
        raise RuntimeError(f"JIT fast path not LIVE: {fp}")
    sd = record["shutdown"]
    clean = sd.get("exit_code") == 0 and bool(sd.get("powerdown")) and observe.saw_clean_shutdown(boot_log)
    record["clean_shutdown"] = clean
    if not clean:
        raise RuntimeError(f"unclean shutdown: {sd}")

    journal_text = base.read_testout_journal(exchange, run_dir, journal_name=JOURNAL_NAME)
    (run_dir / JOURNAL_NAME).write_text(journal_text)
    if not keep_clones:
        exchange.unlink(missing_ok=True)

    fields = parse_journal(journal_text)
    summary = verify_journal(fields, require_os_922=True)
    killed = run_host_mutant_kills(fields, require_os_922=True)
    record["probe_fields"] = fields
    record["probe_summary"] = summary
    record["host_mutant_kills"] = killed
    record["verdict"] = "PASS"
    (run_dir / "result.json").write_text(json.dumps(record, indent=2, sort_keys=True, default=str) + "\n")

    shutdown_str = f"exit_code={sd.get('exit_code')} powerdown={bool(sd.get('powerdown'))} clean={clean}"
    print(
        f"PASS [mixedmode-live-922 profile={PROFILE}] shutdown={shutdown_str} "
        f"dserr={record['dserr']['status']} fastpath={fp.get('jitFastPathState')} "
        f"binary_sha256={record['binary_sha256']} build_id={record['binary_build_id']}",
        flush=True,
    )
    print(f"  ss-fastpath: {ss_fp}", flush=True)
    print(
        f"  probe: os={summary['os_version']} rom={summary['rom_version']} vm={summary['vm_state']} "
        f"caller_r2={summary['caller_r2']} synth_r2={summary['synth_callee_r2']} "
        f"neg_toc_killed={summary['neg_toc_killed']} neg_swap_killed={summary['neg_swap_killed']} "
        f"host_mutants_killed={len(killed)}",
        flush=True,
    )
    return record


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n", 1)[0])
    ap.add_argument("--system", type=Path, default=DEFAULT_SYSTEM)
    ap.add_argument("--probe-bin", type=Path, default=DEFAULT_PROBE_BIN)
    ap.add_argument("--run-dir", type=Path, required=True)
    ap.add_argument("--keep-clones", action="store_true")
    ap.add_argument("--finder-shadow", action="store_true",
                    help="Compare experimental Finder memory before launch (diagnostic only)")
    args = ap.parse_args(argv)
    if not args.probe_bin.is_file():
        print(f"UNMEASURED: probe binary missing at {args.probe_bin}", file=sys.stderr)
        return 2
    if not args.system.is_file():
        print(f"UNMEASURED: system disk missing at {args.system}", file=sys.stderr)
        return 2
    run_live(
        system_disk=args.system,
        probe_bin=args.probe_bin,
        run_dir=args.run_dir,
        keep_clones=args.keep_clones,
        finder_shadow=args.finder_shadow,
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
