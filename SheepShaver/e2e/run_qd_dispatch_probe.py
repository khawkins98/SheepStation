#!/usr/bin/env python3
"""E2E Phase 0 & 1 QuickDraw dispatch & SheepStation Display NameRegistry probe.

Boots private clones of an installed Mac OS 9.2.2 disk (default: the prepared
Quake III fixture) on newworld-native-product-v0228 under shared host-boot
admission (`tools/ns-boot-lock.sh shared`), runs DisplayNodeProbe and
NqdDispatchProbe from a freshly formatted classic HFS TestOut volume, and
verifies across guest VM on and off:

  1. control_standard:
     - Standard Display OF node (`model=NewSheep Virtual Display`, no
       `SheepStation,display-caps` property, zero `[SHEEPSTATION-*]` lines);
     - Baseline 320x200 32-bit QuickDraw canvas FNV-1a pixel digests (`rgb24`
       and `raw32`), 8 sample pixels, guard border, and 1-pixel `NEG_CONTROL`.
  2. appl_hook_standard (Phase 0 app task-time probe):
     - Retro68 `NqdDispatchProbe_APPL` calls `InterfaceLib!NQDMisc(6, &hook)`
       for opcodes 0..7 with a pure-guest System-Heap count-and-decline PPC
       callback, returns cleanly, records live per-batch/per-opcode callbacks
       (> 0), and produces bit-exact pixels vs. `control_standard`.
  3. sheepstation_off (Phase 1 OF identity, accel off):
     - `NS_SHEEPSTATION_DISPLAY=1 NS_SHEEPSTATION_DISPLAY_ACCEL=off` publishes
       `model=SheepStation,Display`, `compatible=SheepStation,Display\\0NewSheep,Display`,
       and 16-byte `SheepStation,display-caps` v1.0 (`features=0x00000003`)
       visible to `DisplayNodeProbe` via `NameRegistryLib`, with unchanged PCI
       1234:1111, BAR0/BAR1, VBL interrupts, and bit-exact pixels.
  4. sheepstation_ndrv_probe (Phase 0/1 stock NDRV kTaskLevel DoDriverIO probe):
     - `NS_SHEEPSTATION_DISPLAY=1 NS_SHEEPSTATION_DISPLAY_ACCEL=probe` publishes
       `SheepStation,display-caps` `features=0x00000007`, arms post-READY
       runtime `DoDriverIO` registration at `CurrentExecutionLevel() == kTaskLevel`
       (0) with zero host `CallMacOS2` re-entry, records live `draw_calls > 0`
       across the QuickDraw workload, and produces bit-exact pixels vs.
       `control_standard`.
"""
from __future__ import annotations

import argparse
import datetime as dt
import importlib.util
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time
from typing import Any

HERE = Path(__file__).resolve().parent
SHEEPSHAVER = HERE.parent
REPO = SHEEPSHAVER.parent
TOOLS = SHEEPSHAVER / "tools"
SHEEP = TOOLS / "sheep"
BUILD_IDENTITY = TOOLS / "core" / "build-identity"
SS_FASTPATH = TOOLS / "diagnostics" / "ss-fastpath.py"
DEFAULT_SYSTEM = Path("/Users/Shared/macemu/workloads/quake3-demo/fixture/quake3-installed.dsk")
DEFAULT_NQD_PROBE = SHEEPSHAVER / "build" / "guest-testbench" / "NqdDispatchProbe.bin"
DEFAULT_NODE_PROBE = SHEEPSHAVER / "build" / "guest-testbench" / "DisplayNodeProbe.bin"
PROFILE = "newworld-native-product-v0228"

for entry in (TOOLS, TOOLS / "tests"):
    if str(entry) not in sys.path:
        sys.path.insert(0, str(entry))

from sheeplib.dumps import dumps_root  # noqa: E402

DUMPS_ROOT = dumps_root()

import test_testbench_io as tb_io  # noqa: E402
from run_ati_video import wait_for_desktop  # noqa: E402
from sse2e import (  # noqa: E402
    failure_bundle,
    fast_path,
    finder,
    guards,
    native_nvram,
    newworld,
    observe,
    vm_policy,
    waits,
)
from sse2e.driver import UiDriver  # noqa: E402
from sse2e.session import GuestSession, file_sha256  # noqa: E402

STANDARD_DISPLAY_ENV = dict.fromkeys((
    "NS_M18_DEV_ATI",
    "NS_M18_ATI_APERTURES",
    "NS_M18_ATI_AGP_TOPOLOGY",
    "NS_M18_ATI_PM4_2D",
    "NS_EXPERIMENTAL_ATI_RAGE128PS_IDENTITY",
    "NS_M18_RAGE128PS_FINDER_HOSTDATA",
    "NS_EXPERIMENTAL_ATI_R100_IDENTITY",
), "0")

STANDARD_SCANOUT_RE = re.compile(
    r"^\[M11-FB\] aperture mapped: .*\(NewSheep display, quiet\)$", re.M,
)
ARCH_V0228_RE = re.compile(
    r"^\[ARCHITECTURE\] architecture=coherent\b.*\brom=v02\.28\b", re.M,
)
SYSV_0922_RE = re.compile(r"^\[SYSV\] osVersion=0x0922\b", re.I | re.M)
PIXEL_DIGEST_RE = re.compile(
    r"^PIXEL_DIGEST\s+rgb24=(0x[0-9a-fA-F]{16})\s+raw32=(0x[0-9a-fA-F]{16})\s+"
    r"samples=([0-9a-fA-F,]+)$",
    re.M,
)
SCREEN_MODE_RE = re.compile(
    r"^SCREEN_MODE\s+refnum=(-?\d+)\s+base=(0x[0-9a-fA-F]+)\s+stride=(\d+)\s+"
    r"size=(\d+x\d+)\s+depth=(\d+)$",
    re.M,
)
APPL_DISPATCH_RE = re.compile(
    r"^APPL_DISPATCH\s+total=(\d+)\s+window_total=(\d+)\s+batch_fill=(\d+)\s+"
    r"batch_copybits=(\d+)\s+batch_mask_shapes=(\d+)\s+sync=(\d+)\s+"
    r"first_params=(0x[0-9a-fA-F]+)\s+last_params=(0x[0-9a-fA-F]+)\s+"
    r"ops=([0-9,]+)$",
    re.M,
)
NODE_IDENTITY_RE = re.compile(
    r"^NODE_IDENTITY\s+name=(\S+)\s+device_type=(\S+)\s+model=(.+?)\s+"
    r"compat_count=(\d+)\s+compat_first=(\S+)\s+compat_second=(\S+)\s+compat_bytes=(\d+)$",
    re.M,
)
CAPS_RECORD_RE = re.compile(
    r"^CAPS_RECORD\s+present=1\s+size=(\d+)\s+magic=(0x[0-9a-fA-F]+)\s+"
    r"version=(0x[0-9a-fA-F]+)\s+features=(0x[0-9a-fA-F]+)\s+control_abi=(0x[0-9a-fA-F]+)$",
    re.M,
)
ATI_EXT_RE = re.compile(
    r"^ATI_EXTENSIONS\s+err=(-?\d+)\s+moved_count=(\d+)\s+"
    r"active_count=(\d+)\s+disabled_count=(\d+)$",
    re.M,
)
NDRV_ARMED_RE = re.compile(
    r"^\[SHEEPSTATION-QDDISP\] ndrv_armed table=(0x[0-9a-fA-F]+) "
    r"trigger_cmd=(\d+) trigger_kind=(\d+) desktop_ready=1 host_reentry_calls=(\d+)$",
    re.M,
)
NDRV_STATE_RE = re.compile(
    r"^\[SHEEPSTATION-QDDISP\] ndrv_state state=(\d+) hooks=(\d+) "
    r"exec_level=(\d+) reg_cmd=(\d+) reg_kind=(\d+) task_attempts=(\d+) "
    r"non_task_skips=(\d+) host_reentry_calls=(\d+)$",
    re.M,
)
NDRV_SUMMARY_RE = re.compile(
    r"^\[SHEEPSTATION-QDDISP\] ndrv_summary armed=(\d+) state=(\d+) "
    r"active=(\d+) hooks=(\d+) exec_level=(\d+) reg_cmd=(\d+) reg_kind=(\d+) "
    r"task_attempts=(\d+) non_task_skips=(\d+) draw_calls=(\d+) "
    r"sync_calls=(\d+) inactive_calls=(\d+) first_params=(0x[0-9a-fA-F]+) "
    r"last_params=(0x[0-9a-fA-F]+) ops=\[([0-9,]+)\] host_reentry_calls=(\d+)$",
    re.M,
)
NDRV_VSL_RE = re.compile(
    r"^\[VIDEO-NDRV\] guest service stats.*?\binstalled=(\d+)\b.*?"
    r"guestVSLDo=\{calls=(\d+) errors=(\d+) last=(-?\d+)\}",
    re.M,
)

ARM_SPECS: dict[str, dict[str, Any]] = {
    "control_standard": {
        "nqd_mode": "unhooked",
        "display_expect": "standard",
        "display_env": {},
    },
    "appl_hook_standard": {
        "nqd_mode": "appl_hook",
        "display_expect": "standard",
        "display_env": {},
    },
    "sheepstation_off": {
        "nqd_mode": "unhooked",
        "display_expect": "sheepstation_off",
        "display_env": {
            "NS_SHEEPSTATION_DISPLAY": "1",
            "NS_SHEEPSTATION_DISPLAY_ACCEL": "off",
        },
    },
    "sheepstation_ndrv_probe": {
        "nqd_mode": "ndrv_workload",
        "display_expect": "sheepstation_probe",
        "display_env": {
            "NS_SHEEPSTATION_DISPLAY": "1",
            "NS_SHEEPSTATION_DISPLAY_ACCEL": "probe",
        },
    },
}
ALL_ARMS = tuple(ARM_SPECS.keys())


class FatalHarnessError(RuntimeError):
    """Non-scored harness/lease identity failure (FATAL-HARNESS)."""


class PreReadyAaudStallError(RuntimeError):
    """Pre-Finder VM-off Apple Audio Extension ('aaud') 68kPC=22000407 startup race."""


def wait_for_desktop_or_aaud_stall(
    guard: Any,
    timeout: float,
    *,
    detect_aaud_stall: bool,
) -> bool:
    """Wait for settled Finder desktop, failing fast on the known VM-off 'aaud' spin."""
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            text = guard.read_text(guard.identity.run_dir / "boot.log")
            lines = text.splitlines()
            if any(
                line.startswith("[READY] desktop settled frontApp='Finder' ")
                and "modal=0" in line
                for line in lines
            ):
                return True
            if (
                detect_aaud_stall
                and "68kPC(r24)=22000407" in text
                and "61617564" in text
                and (
                    "[ALARM] boot stalled" in text
                    or "sampled 4 consecutive heartbeats" in text
                )
            ):
                raise PreReadyAaudStallError(
                    "pre-Finder Apple Audio Extension ('aaud') spin at 68kPC=22000407"
                )
        except FileNotFoundError:
            pass
        time.sleep(2.0)
    return False


def _load_exact_lease_identity():
    probe_script = TOOLS / "guest-file-mapping-probe" / "run_acceptance.py"
    spec = importlib.util.spec_from_file_location("_gfm_acceptance", probe_script)
    if spec is None or spec.loader is None:
        raise FatalHarnessError(f"cannot load exact_lease_identity from {probe_script}")
    mod = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = mod
    spec.loader.exec_module(mod)
    return mod.exact_lease_identity


EXACT_LEASE_IDENTITY = _load_exact_lease_identity()


def verify_live_exact_lease(run_dir: Path, start_floor: int) -> dict[str, Any]:
    try:
        emu_pid, start_token = EXACT_LEASE_IDENTITY(run_dir)
    except Exception as exc:
        raise FatalHarnessError(f"FATAL-HARNESS: exact_lease_identity failed: {exc}") from exc
    start_str, run_name = start_token.split(":", 1)
    start_ts = int(start_str)
    if start_ts < start_floor:
        raise FatalHarnessError(
            f"FATAL-HARNESS: stale lease start={start_ts} < floor={start_floor}"
        )
    try:
        os.kill(emu_pid, 0)
    except OSError as exc:
        raise FatalHarnessError(
            f"FATAL-HARNESS: lease emu_pid={emu_pid} is not alive: {exc}"
        ) from exc
    return {
        "emu_pid": emu_pid,
        "start_token": start_token,
        "start_epoch": start_ts,
        "rundir": str(run_dir),
        "run_name": run_name,
    }


def compute_binary_build_id(binary_path: Path, launch_record: Path) -> str:
    if launch_record.is_file():
        kv = newworld.key_value_file(launch_record)
        bid = kv.get("binary_build_id", "")
        if bid.startswith("macho-loaded-v1:"):
            return bid
    proc = subprocess.run(
        [str(BUILD_IDENTITY), str(binary_path)],
        capture_output=True, text=True, check=True,
    )
    token = proc.stdout.strip().split()[0]
    if not token.startswith("macho-loaded-v1:"):
        raise FatalHarnessError(f"FATAL-HARNESS: invalid binary_build_id {token!r}")
    return token


def run_ss_fastpath_tool(boot_log: Path) -> dict[str, Any]:
    proc = subprocess.run(
        [sys.executable, str(SS_FASTPATH), str(boot_log)],
        capture_output=True, text=True, check=False,
    )
    return {
        "returncode": proc.returncode,
        "stdout": proc.stdout.strip(),
        "stderr": proc.stderr.strip(),
    }


def build_qd_testout_disk(
    work: Path,
    nqd_probe_bin: Path,
    node_probe_bin: Path,
    *,
    nqd_mode: str,
    display_expect: str,
) -> Path:
    tools = {name: shutil.which(name) for name in ("hformat", "hmount", "hcopy", "humount")}
    missing = [name for name, path in tools.items() if path is None]
    if missing:
        raise RuntimeError(f"missing hfsutils tools: {', '.join(missing)}")
    for path in (nqd_probe_bin, node_probe_bin):
        if not path.is_file():
            raise FileNotFoundError(
                f"missing guest probe {path}; run make -C SheepShaver guest-testbench"
            )

    bare = work / "testout.hfs"
    wrapped = work / "testout.dsk"
    with bare.open("wb") as fh:
        fh.truncate(64 * 1024 * 1024)
    fmt = subprocess.run(
        [str(tools["hformat"]), "-f", "-l", "TestOut", str(bare)],
        text=True, capture_output=True,
    )
    if fmt.returncode != 0:
        raise RuntimeError(f"hformat failed: {fmt.stdout}{fmt.stderr}")
    with bare.open("r+b") as fh:
        fh.write(b"LK")

    mode_file = work / "nqd_mode.txt"
    mode_file.write_text(nqd_mode + "\n", encoding="ascii")
    expect_file = work / "display_expect.txt"
    expect_file.write_text(display_expect + "\n", encoding="ascii")

    hfs_home = work / "hfs-home"
    hfs_home.mkdir(exist_ok=True)
    env = {**os.environ, "HOME": str(hfs_home)}
    mnt = subprocess.run(
        [str(tools["hmount"]), str(bare)], env=env, text=True, capture_output=True,
    )
    if mnt.returncode != 0:
        raise RuntimeError(f"hmount failed: {mnt.stdout}{mnt.stderr}")
    try:
        for cmd in (
            [str(tools["hcopy"]), "-m", str(nqd_probe_bin), ":NqdDispatchProbe"],
            [str(tools["hcopy"]), "-m", str(node_probe_bin), ":DisplayNodeProbe"],
            [str(tools["hcopy"]), "-r", str(mode_file), ":nqd_mode.txt"],
            [str(tools["hcopy"]), "-r", str(expect_file), ":display_expect.txt"],
        ):
            cp = subprocess.run(cmd, env=env, text=True, capture_output=True)
            if cp.returncode != 0:
                raise RuntimeError(f"hcopy failed ({cmd}): {cp.stdout}{cp.stderr}")
    finally:
        subprocess.run([str(tools["humount"])], env=env, text=True, capture_output=True)

    wrap = subprocess.run(
        [str(SHEEP), "media", "wrap", str(bare), "--output", str(wrapped), "--writable"],
        text=True, capture_output=True,
    )
    if wrap.returncode != 0:
        raise RuntimeError(f"sheep media wrap failed: {wrap.stdout}{wrap.stderr}")
    bare.unlink(missing_ok=True)
    return wrapped


def read_testout_file(disk: Path, work: Path, filename: str) -> str:
    tools = {name: shutil.which(name) for name in ("hmount", "hcopy", "humount")}
    missing = [name for name, path in tools.items() if path is None]
    if missing:
        raise RuntimeError(f"missing hfsutils tools: {', '.join(missing)}")
    hfs_home = work / f"hfs-read-{filename}"
    hfs_home.mkdir(exist_ok=True)
    env = {**os.environ, "HOME": str(hfs_home)}
    mnt = subprocess.run(
        [str(tools["hmount"]), str(disk), "1"], env=env, text=True, capture_output=True,
    )
    if mnt.returncode != 0:
        raise RuntimeError(f"hmount TestOut failed: {mnt.stdout}{mnt.stderr}")
    out_path = work / filename
    try:
        cp = subprocess.run(
            [str(tools["hcopy"]), "-r", f":{filename}", str(out_path)],
            env=env, text=True, capture_output=True,
        )
        if cp.returncode != 0:
            raise RuntimeError(f"hcopy :{filename} failed: {cp.stdout}{cp.stderr}")
    finally:
        subprocess.run([str(tools["humount"])], env=env, text=True, capture_output=True)
    return out_path.read_text(encoding="utf-8", errors="replace")


def launch_app_from_testout(
    guest: GuestSession,
    driver: UiDriver,
    app_name: str,
    *,
    reopen_window: bool = False,
    run_timeout: float = 45.0,
) -> Any:
    if reopen_window:
        finder.open_path(
            driver, ("TestOut",), focus_desktop=True, timeout=30,
            settle_restore=waits.DEFAULT_RESTORE_SETTLE_S,
        )
    for attempt in range(2):
        offset = finder.dispatch_open(
            driver, app_name, parent_title="TestOut",
            key_delay=0.07, cursor=lambda: len(guest.log_text()),
        )

        marker = f"[APP] frontApp='{app_name}'"
        deadline = time.monotonic() + (12.0 if attempt == 0 else 20.0)
        seen = False
        while time.monotonic() < deadline:
            guest.verify(require_live=True)
            if marker in guest.log_text()[offset:]:
                seen = True
                break
            time.sleep(0.25)
        if seen:
            return driver.wait_for(
                finder.is_finder_owner,
                timeout=run_timeout,
                step=f"{app_name} exited to Finder",
            )
        if attempt == 0:
            finder.open_path(
                driver, ("TestOut",), focus_desktop=True, timeout=30,
                settle_restore=waits.DEFAULT_RESTORE_SETTLE_S,
            )
    raise RuntimeError(f"guest never entered frontApp={app_name!r} from TestOut")


def prepare_no_ati_base_clone(
    source_fixture: Path,
    nqd_probe: Path,
    node_probe: Path,
    *,
    native_mode: str,
    prep_dir: Path,
    prepared_disk_out: Path,
) -> dict[str, Any]:
    """Create a private base clone with stock ATI extensions moved to Extensions (Disabled).

    Stock ATI INITs on the Quake III fixture probe absent ATI hardware when
    NS_M18_DEV_ATI=0; with NS_M18_GUEST_VM_OFF=1 that raw combination stalls
    during INIT loading before Finder. Moving ATI* and OpenGLRendererATI into
    Extensions (Disabled) via an authentic VM-on guest File Manager pass keeps
    source_fixture untouched and gives all Standard/SheepStation Display arms a
    matched private base image for both VM on and VM off.
    """
    prep_dir.mkdir(parents=True, exist_ok=True)
    exchange = build_qd_testout_disk(
        prep_dir,
        nqd_probe,
        node_probe,
        nqd_mode="unhooked",
        display_expect="prepare_disable_ati",
    )
    env = {
        **STANDARD_DISPLAY_ENV,
        "NS_UI_AUTH": "1",
        "NS_M18_GUEST_VM_OFF": "0",
        "NS_M18_DISK_CLASSIC": "1",
        "NS_M18_DISK_CLASSIC_DELAY": "2",
        "NS_M18_DISK_CLASSIC_IMAGE": str(exchange),
    }

    start_floor = int(time.time()) - 2
    with GuestSession(
        source_fixture,
        prep_dir / "ui",
        profile=PROFILE,
        clone_dest=prepared_disk_out,
        extra_env=env,
        native=native_nvram.launch_inputs(native_mode),
        admission_mode="shared",
        foreground_qualified=True,
        # This shared seed feeds the independent Standard Display control.
        finder_shadow=False,
        timeout=300,
        emulator_args=("--ether", "slirp", "--screen", "win/800/600"),
    ) as guest:
        if os.path.samefile(source_fixture, prepared_disk_out):
            raise FatalHarnessError("FATAL-HARNESS: prepared_disk_out aliases source_fixture")
        exact_lease = verify_live_exact_lease(
            Path(guest.lease_identity.rundir_text), start_floor,
        )
        binary_path = Path(guest.lease_identity.binary)
        binary_sha256 = file_sha256(binary_path)
        binary_build_id = compute_binary_build_id(
            binary_path, Path(guest.lease_identity.rundir_text) / "launch",
        )
        try:
            if not wait_for_desktop(guest.guard, 120):
                raise RuntimeError("Finder desktop readiness ([READY]) was not observed during ATI-disable prep")
            driver = UiDriver(
                session=guest,
                console=guest.attach_console(),
                snapshot_transport=guest.snapshot_transport,
                dump_dir=guest.dump_dir,
                artifacts_dir=prep_dir,
                guard_pipeline=guards.GuardPipeline(
                    [guards.DSErrGuard(), guards.DiskRepairGuard()]
                ),
            )
            finder.open_path(
                driver, ("TestOut",), focus_desktop=True, timeout=30,
                settle_restore=waits.DEFAULT_RESTORE_SETTLE_S,
            )
            snapshot = launch_app_from_testout(
                guest, driver, "DisplayNodeProbe", reopen_window=False, run_timeout=30.0,
            )
            outcome = guest.shutdown(timeout=90)
        finally:
            guest.runner.copy_artifacts(prep_dir)

    boot_log = prep_dir / "boot.log"
    log = boot_log.read_text(encoding="utf-8", errors="replace")
    dserr = failure_bundle.analyze_dserr(log, snapshot=snapshot)
    fp_receipt = fast_path.receipts(log, runner="qd-dispatch-prep")
    ss_fp_tool = run_ss_fastpath_tool(boot_log)
    if (
        not observe.saw_clean_shutdown(log)
        or not outcome["powerdown"]
        or outcome["exit_code"] != 0
        or observe.saw_guest_crash(log)
        or dserr.status != "clean"
    ):
        raise RuntimeError(
            f"ATI-disable prep boot failed health/shutdown: outcome={outcome} dserr={dserr.to_dict()}"
        )
    node_journal = read_testout_file(exchange, prep_dir, "display_node_probe.txt")
    exchange.unlink(missing_ok=True)
    ok_node, _, node_errs = tb_io.verify_pixel_witness_journal(
        node_journal,
        required_receipts=(
            "PREPARE_DISABLE_ATI",
            "DISPLAY_NODE_LOOKUP",
            "PCI_BAR_INVARIANTS",
            "EXPECT_MATCH",
            "DISPLAY_NODE_PROBE",
        ),
    )
    if not ok_node or not node_journal.rstrip().endswith("END display_node_probe rc=0"):
        raise RuntimeError(f"ATI-disable prep DisplayNodeProbe failed: {node_errs}\n{node_journal}")
    ext_m = ATI_EXT_RE.search(node_journal)
    if ext_m is None or int(ext_m.group(1)) != 0 or int(ext_m.group(3)) != 0:
        raise RuntimeError(f"ATI-disable prep left active ATI extensions:\n{node_journal}")

    prep_result = {
        "verdict": "PASS",
        "step": "prep_disable_ati",
        "profile": PROFILE,
        "rom": "v02.28",
        "os_version": "0x0922",
        "source_fixture": str(source_fixture),
        "prepared_clone_sha256": file_sha256(prepared_disk_out),
        "binary_build_id": binary_build_id,
        "binary_sha256": binary_sha256,
        "display_node_probe_sha256": file_sha256(node_probe),
        "exact_lease_identity": exact_lease,
        "dserr": dserr.to_dict(),
        "fast_path": fp_receipt,
        "ss_fastpath_tool": ss_fp_tool,
        "ati_extensions": {
            "err": int(ext_m.group(1)),
            "moved_count": int(ext_m.group(2)),
            "active_count": int(ext_m.group(3)),
            "disabled_count": int(ext_m.group(4)),
        },
        "shutdown": outcome,
    }
    (prep_dir / "result.json").write_text(
        json.dumps(prep_result, indent=2) + "\n", encoding="utf-8",
    )
    return prep_result


def run_single_arm(
    system: Path,
    nqd_probe: Path,
    node_probe: Path,
    *,
    source_fixture: Path,
    base_clone_kind: str,
    arm: str,
    guest_vm: str,
    native_mode: str,
    arm_dir: Path,
    max_vm_off_aaud_retries: int = 3,
) -> dict[str, Any]:
    spec = ARM_SPECS[arm]
    arm_dir.mkdir(parents=True, exist_ok=True)
    exchange = build_qd_testout_disk(
        arm_dir,
        nqd_probe,
        node_probe,
        nqd_mode=spec["nqd_mode"],
        display_expect=spec["display_expect"],
    )
    env = {
        **STANDARD_DISPLAY_ENV,
        **spec["display_env"],
        "NS_UI_AUTH": "1",
        "NS_M18_GUEST_VM_OFF": "1" if guest_vm == "off" else "0",
        "NS_M18_DISK_CLASSIC": "1",
        "NS_M18_DISK_CLASSIC_DELAY": "2",
        "NS_M18_DISK_CLASSIC_IMAGE": str(exchange),
    }

    max_attempts = 1 + (max_vm_off_aaud_retries if guest_vm == "off" else 0)
    aaud_stall_attempts: list[dict[str, Any]] = []
    exact_lease: dict[str, Any] = {}
    binary_sha256 = ""
    binary_build_id = ""
    snapshot: Any = None
    outcome: dict[str, Any] = {}
    boot_attempts = 0

    for attempt in range(1, max_attempts + 1):
        boot_attempts = attempt
        start_floor = int(time.time()) - 2
        shutil.rmtree(arm_dir / "ui", ignore_errors=True)
        attempt_stalled: PreReadyAaudStallError | None = None
        with tempfile.TemporaryDirectory(prefix=f"qd-clone-{arm}-{guest_vm}-a{attempt}-") as clone_tmp:
            clone_path = Path(clone_tmp) / "system.dsk"
            with GuestSession(
                system,
                arm_dir / "ui",
                profile=PROFILE,
                clone_dest=clone_path,
                extra_env=env,
                native=native_nvram.launch_inputs(native_mode),
                admission_mode="shared",
                foreground_qualified=True,
                # Keep probe and control launches identical across dispatch arms.
                finder_shadow=False,
                timeout=300,
                emulator_args=("--ether", "slirp", "--screen", "win/800/600"),
            ) as guest:
                if os.path.samefile(system, clone_path) or os.path.samefile(source_fixture, clone_path):
                    raise FatalHarnessError("FATAL-HARNESS: clone_dest aliases source or base fixture")
                exact_lease = verify_live_exact_lease(
                    Path(guest.lease_identity.rundir_text), start_floor,
                )
                binary_path = Path(guest.lease_identity.binary)
                binary_sha256 = file_sha256(binary_path)
                binary_build_id = compute_binary_build_id(
                    binary_path, Path(guest.lease_identity.rundir_text) / "launch",
                )
                try:
                    if not wait_for_desktop_or_aaud_stall(
                        guest.guard,
                        120,
                        detect_aaud_stall=(guest_vm == "off"),
                    ):
                        raise RuntimeError("Finder desktop readiness ([READY]) was not observed")
                    driver = UiDriver(
                        session=guest,
                        console=guest.attach_console(),
                        snapshot_transport=guest.snapshot_transport,
                        dump_dir=guest.dump_dir,
                        artifacts_dir=arm_dir,
                        guard_pipeline=guards.GuardPipeline(
                            [guards.DSErrGuard(), guards.DiskRepairGuard()]
                        ),
                    )
                    finder.open_path(
                        driver, ("TestOut",), focus_desktop=True, timeout=30,
                        settle_restore=waits.DEFAULT_RESTORE_SETTLE_S,
                    )
                    launch_app_from_testout(
                        guest, driver, "DisplayNodeProbe", reopen_window=False, run_timeout=30.0,
                    )
                    snapshot = launch_app_from_testout(
                        guest, driver, "NqdDispatchProbe", reopen_window=False, run_timeout=45.0,
                    )
                    outcome = guest.shutdown(timeout=90)
                except PreReadyAaudStallError as exc:
                    attempt_stalled = exc
                    if attempt >= max_attempts:
                        raise
                finally:
                    if attempt_stalled is not None and attempt < max_attempts:
                        stall_dir = arm_dir / f"aaud_stall_attempt_{attempt}"
                        stall_dir.mkdir(parents=True, exist_ok=True)
                        guest.runner.copy_artifacts(stall_dir)
                    else:
                        guest.runner.copy_artifacts(arm_dir)

        if attempt_stalled is None:
            break
        stall_rec = {
            "attempt": attempt,
            "reason": str(attempt_stalled),
            "exact_lease_identity": exact_lease,
            "retained_dir": str(arm_dir / f"aaud_stall_attempt_{attempt}"),
        }
        aaud_stall_attempts.append(stall_rec)
        print(
            f"[WARN] arm={arm} vm={guest_vm} attempt={attempt}/{max_attempts} hit "
            f"pre-Finder 'aaud' 68kPC=22000407 race (lease={exact_lease['start_token']}); "
            f"retained in {stall_rec['retained_dir']} and retrying fresh clone",
            flush=True,
        )

    boot_log = arm_dir / "boot.log"
    log = boot_log.read_text(encoding="utf-8", errors="replace")
    dserr = failure_bundle.analyze_dserr(log, snapshot=snapshot)
    fp_receipt = fast_path.receipts(log, runner="qd-dispatch-probe")
    ss_fp_tool = run_ss_fastpath_tool(boot_log)

    if (
        not observe.saw_clean_shutdown(log)
        or not outcome["powerdown"]
        or outcome["exit_code"] != 0
        or observe.saw_guest_crash(log)
        or dserr.status != "clean"
    ):
        raise RuntimeError(
            f"guest health or authentic shutdown failed: outcome={outcome} dserr={dserr.to_dict()}"
        )
    if not ARCH_V0228_RE.search(log):
        raise RuntimeError("missing in-band [ARCHITECTURE] coherent rom=v02.28 receipt")
    if not SYSV_0922_RE.search(log):
        raise RuntimeError("missing in-band [SYSV] osVersion=0x0922 receipt")
    if not STANDARD_SCANOUT_RE.search(log):
        raise RuntimeError("native BAR0 scanout receipt was not confirmed")

    vm = vm_policy.read(log)
    if guest_vm == "on" and (vm.policy != vm_policy.GUEST_CONTROLLED or not vm.vm_started):
        raise RuntimeError(f"guest VM on was not confirmed in-band: {vm.to_dict()}")
    if guest_vm == "off" and (vm.policy != vm_policy.HYBRID or vm.state != vm_policy.HYBRID or vm.vm_started):
        raise RuntimeError(f"guest VM off (hybrid) was not confirmed in-band: {vm.to_dict()}")

    vsl_match = NDRV_VSL_RE.search(log)
    if vsl_match is None:
        raise RuntimeError("missing [VIDEO-NDRV] guest service stats line")
    vsl_stats = {
        "installed": int(vsl_match.group(1)),
        "guest_vsl_do_calls": int(vsl_match.group(2)),
        "guest_vsl_do_errors": int(vsl_match.group(3)),
        "guest_vsl_do_last": int(vsl_match.group(4)),
    }
    if vsl_stats["installed"] != 1 or vsl_stats["guest_vsl_do_calls"] <= 0 or vsl_stats["guest_vsl_do_errors"] != 0:
        raise RuntimeError(f"VBL interrupt service degraded: {vsl_stats}")

    node_journal = read_testout_file(exchange, arm_dir, "display_node_probe.txt")
    nqd_journal = read_testout_file(exchange, arm_dir, "nqd_dispatch_probe.txt")
    exchange.unlink(missing_ok=True)

    ok_node, _, node_errs = tb_io.verify_pixel_witness_journal(
        node_journal,
        required_receipts=(
            "DISPLAY_NODE_LOOKUP",
            "PCI_BAR_INVARIANTS",
            "CAPS_RECORD",
            "EXPECT_MATCH",
            "DISPLAY_NODE_PROBE",
        ),
    )
    if not ok_node or not node_journal.rstrip().endswith("END display_node_probe rc=0"):
        raise RuntimeError(f"DisplayNodeProbe journal failed: {node_errs}\n{node_journal}")

    nqd_required = ["PIXMAP_AUTH", "NEG_CONTROL", "GUARD_BORDER"]
    if spec["nqd_mode"] == "appl_hook":
        nqd_required.extend(["STUB_SELFTEST", "NQDMISC_REGISTER", "APPL_DISPATCH_LIVE"])
    else:
        nqd_required.extend(["DRIVER_STATUS_TASK_LEVEL", "WORKLOAD_COMPLETE"])
    ok_nqd, _, nqd_errs = tb_io.verify_pixel_witness_journal(
        nqd_journal, required_receipts=tuple(nqd_required),
    )
    if not ok_nqd or not nqd_journal.rstrip().endswith(f"END nqd_dispatch_probe mode={spec['nqd_mode']} rc=0"):
        raise RuntimeError(f"NqdDispatchProbe journal failed: {nqd_errs}\n{nqd_journal}")

    px_match = PIXEL_DIGEST_RE.search(nqd_journal)
    sc_match = SCREEN_MODE_RE.search(nqd_journal)
    id_match = NODE_IDENTITY_RE.search(node_journal)
    if px_match is None or sc_match is None or id_match is None:
        raise RuntimeError("missing PIXEL_DIGEST, SCREEN_MODE, or NODE_IDENTITY line")

    pixel_info = {
        "rgb24": px_match.group(1).lower(),
        "raw32": px_match.group(2).lower(),
        "samples": px_match.group(3).lower().split(","),
        "screen": {
            "refnum": int(sc_match.group(1)),
            "base": sc_match.group(2).lower(),
            "stride": int(sc_match.group(3)),
            "size": sc_match.group(4),
            "depth": int(sc_match.group(5)),
        },
    }
    node_info: dict[str, Any] = {
        "name": id_match.group(1),
        "device_type": id_match.group(2),
        "model": id_match.group(3),
        "compat_count": int(id_match.group(4)),
        "compat_first": id_match.group(5),
        "compat_second": id_match.group(6),
        "compat_bytes": int(id_match.group(7)),
    }
    caps_match = CAPS_RECORD_RE.search(node_journal)
    if caps_match is not None:
        node_info["caps_record"] = {
            "present": True,
            "size": int(caps_match.group(1)),
            "magic": caps_match.group(2).lower(),
            "version": caps_match.group(3).lower(),
            "features": caps_match.group(4).lower(),
            "control_abi": caps_match.group(5).lower(),
        }
    else:
        node_info["caps_record"] = {"present": False}

    ext_match = ATI_EXT_RE.search(node_journal)
    ati_ext_info = (
        {
            "err": int(ext_match.group(1)),
            "moved_count": int(ext_match.group(2)),
            "active_count": int(ext_match.group(3)),
            "disabled_count": int(ext_match.group(4)),
        }
        if ext_match is not None
        else None
    )

    appl_dispatch: dict[str, Any] | None = None
    ndrv_dispatch: dict[str, Any] | None = None

    if arm in ("control_standard", "appl_hook_standard"):
        if "[SHEEPSTATION-DISPLAY]" in log or "[SHEEPSTATION-QDDISP]" in log:
            raise RuntimeError(f"unexpected SheepStation Display marker on Standard arm {arm}")

    if arm == "appl_hook_standard":
        ad = APPL_DISPATCH_RE.search(nqd_journal)
        if ad is None:
            raise RuntimeError("missing APPL_DISPATCH receipt")
        ops = [int(x) for x in ad.group(9).split(",")]
        appl_dispatch = {
            "total": int(ad.group(1)),
            "window_total": int(ad.group(2)),
            "batch_fill": int(ad.group(3)),
            "batch_copybits": int(ad.group(4)),
            "batch_mask_shapes": int(ad.group(5)),
            "sync": int(ad.group(6)),
            "first_params": ad.group(7).lower(),
            "last_params": ad.group(8).lower(),
            "ops": ops,
        }
        if appl_dispatch["window_total"] <= 0 or appl_dispatch["batch_fill"] <= 0 or appl_dispatch["batch_copybits"] <= 0:
            raise RuntimeError(f"appl_hook callbacks were not live: {appl_dispatch}")

    if arm == "sheepstation_off":
        if "[SHEEPSTATION-DISPLAY] policy latched: identity=SheepStation,Display accel=off" not in log:
            raise RuntimeError("missing latched SheepStation Display accel=off policy receipt")
        if "[SHEEPSTATION-QDDISP]" in log:
            raise RuntimeError("unexpected [SHEEPSTATION-QDDISP] output when accel=off")

    if arm == "sheepstation_ndrv_probe":
        if "[SHEEPSTATION-DISPLAY] policy latched: identity=SheepStation,Display accel=probe" not in log:
            raise RuntimeError("missing latched SheepStation Display accel=probe policy receipt")
        m_arm = NDRV_ARMED_RE.search(log)
        m_state = NDRV_STATE_RE.search(log)
        m_sum = NDRV_SUMMARY_RE.search(log)
        if m_arm is None or m_state is None or m_sum is None:
            raise RuntimeError(
                f"missing [SHEEPSTATION-QDDISP] NDRV probe receipts: "
                f"armed={bool(m_arm)} state={bool(m_state)} summary={bool(m_sum)}"
            )
        ops = [int(x) for x in m_sum.group(15).split(",")]
        ndrv_dispatch = {
            "table": m_arm.group(1).lower(),
            "trigger_cmd": int(m_arm.group(2)),
            "trigger_kind": int(m_arm.group(3)),
            "armed": int(m_sum.group(1)),
            "state": int(m_sum.group(2)),
            "active_at_dump": int(m_sum.group(3)),
            "hooks_installed": int(m_sum.group(4)),
            "exec_level": int(m_sum.group(5)),
            "reg_cmd": int(m_sum.group(6)),
            "reg_kind": int(m_sum.group(7)),
            "task_attempts": int(m_sum.group(8)),
            "non_task_skips": int(m_sum.group(9)),
            "draw_calls": int(m_sum.group(10)),
            "sync_calls": int(m_sum.group(11)),
            "inactive_calls": int(m_sum.group(12)),
            "first_params": m_sum.group(13).lower(),
            "last_params": m_sum.group(14).lower(),
            "ops": ops,
            "host_reentry_calls": int(m_sum.group(16)),
        }
        if (
            ndrv_dispatch["state"] != 2
            or ndrv_dispatch["hooks_installed"] != 8
            or ndrv_dispatch["exec_level"] != 0
            or ndrv_dispatch["reg_cmd"] not in (4, 5)
            or ndrv_dispatch["host_reentry_calls"] != 0
            or ndrv_dispatch["draw_calls"] <= 0
        ):
            raise RuntimeError(f"NDRV kTaskLevel probe contract failed: {ndrv_dispatch}")

    result = {
        "verdict": "PASS",
        "arm": arm,
        "profile": PROFILE,
        "rom": "v02.28",
        "os_version": "0x0922",
        "guest_vm": guest_vm,
        "guest_vm_witness": vm.to_dict(),
        "system_fixture": str(source_fixture),
        "boot_base_clone_kind": base_clone_kind,
        "ati_extensions": ati_ext_info,
        "binary_build_id": binary_build_id,
        "binary_sha256": binary_sha256,
        "nqd_probe_sha256": file_sha256(nqd_probe),
        "display_node_probe_sha256": file_sha256(node_probe),
        "exact_lease_identity": exact_lease,
        "boot_attempts": boot_attempts,
        "pre_ready_aaud_stall_attempts": aaud_stall_attempts,
        "dserr": dserr.to_dict(),
        "fast_path": fp_receipt,
        "ss_fastpath_tool": ss_fp_tool,
        "vbl_service": vsl_stats,
        "display_node": node_info,
        "pixels": pixel_info,
        "appl_dispatch": appl_dispatch,
        "ndrv_dispatch": ndrv_dispatch,
        "shutdown": outcome,
    }
    (arm_dir / "result.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    return result


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--system", type=Path, default=DEFAULT_SYSTEM)
    parser.add_argument("--source-fixture", type=Path, help=argparse.SUPPRESS)
    parser.add_argument("--base-clone-kind", default="direct_private_clone", help=argparse.SUPPRESS)
    parser.add_argument("--nqd-probe", type=Path, default=DEFAULT_NQD_PROBE)
    parser.add_argument("--node-probe", type=Path, default=DEFAULT_NODE_PROBE)
    parser.add_argument("--guest-vm", choices=("on", "off", "both"), default="both")
    parser.add_argument("--arm", choices=("all", *ALL_ARMS), default="all")
    parser.add_argument("--prepare-disable-ati", choices=("auto", "on", "off"), default="auto",
                        help="Prepare a private ATI-disabled base clone before matrix runs (default: auto)")
    parser.add_argument("--max-vm-off-aaud-retries", type=int, default=3,
                        help="Bounded retries for pre-Finder VM-off 'aaud' 68kPC=22000407 race (default: 3)")
    parser.add_argument("--native-nvram", choices=("on", "off"), default="off")
    parser.add_argument("--artifacts-dir", type=Path)
    parser.add_argument("--single-boot", action="store_true", help=argparse.SUPPRESS)
    parser.add_argument("--prepare-only-out", type=Path, help=argparse.SUPPRESS)
    args = parser.parse_args()

    for path in (args.system, args.nqd_probe, args.node_probe):
        if not path.is_file():
            parser.error(f"missing required file: {path}")

    if args.prepare_only_out is not None:
        if args.artifacts_dir is None:
            parser.error("--prepare-only-out requires --artifacts-dir")
        if args.native_nvram == "on" and not native_nvram.wrapped():
            wrap_root = Path(tempfile.mkdtemp(prefix="qd-nvram-prep-")).resolve()
            return native_nvram.wrap(sys.argv[1:], Path(__file__).resolve(), wrap_root)
        prep_res = prepare_no_ati_base_clone(
            args.system.resolve(),
            args.nqd_probe.resolve(),
            args.node_probe.resolve(),
            native_mode=args.native_nvram,
            prep_dir=args.artifacts_dir.resolve(),
            prepared_disk_out=args.prepare_only_out.resolve(),
        )
        print(
            f"PASS prep_disable_ati moved={prep_res['ati_extensions']['moved_count']} "
            f"active={prep_res['ati_extensions']['active_count']} "
            f"disabled={prep_res['ati_extensions']['disabled_count']} "
            f"lease={prep_res['exact_lease_identity']['start_token']}"
        )
        return 0

    if args.single_boot:
        if args.guest_vm == "both" or args.arm == "all" or args.artifacts_dir is None:
            parser.error("--single-boot requires explicit --guest-vm, --arm, and --artifacts-dir")
        if args.native_nvram == "on" and not native_nvram.wrapped():
            wrap_root = Path(tempfile.mkdtemp(prefix="qd-nvram-")).resolve()
            return native_nvram.wrap(sys.argv[1:], Path(__file__).resolve(), wrap_root)
        src_fix = args.source_fixture.resolve() if args.source_fixture else args.system.resolve()
        res = run_single_arm(
            args.system.resolve(),
            args.nqd_probe.resolve(),
            args.node_probe.resolve(),
            source_fixture=src_fix,
            base_clone_kind=args.base_clone_kind,
            arm=args.arm,
            guest_vm=args.guest_vm,
            native_mode=args.native_nvram,
            arm_dir=args.artifacts_dir.resolve(),
            max_vm_off_aaud_retries=max(0, args.max_vm_off_aaud_retries),
        )
        print(
            f"PASS arm={res['arm']} vm={res['guest_vm']} "
            f"rgb24={res['pixels']['rgb24']} raw32={res['pixels']['raw32']} "
            f"lease={res['exact_lease_identity']['start_token']}"
        )
        return 0

    stamp = dt.datetime.now().strftime("%Y%m%d-%H%M%S")
    base_root = DUMPS_ROOT if DUMPS_ROOT.is_dir() else Path(tempfile.gettempdir())
    artifacts_root = (
        args.artifacts_dir.resolve()
        if args.artifacts_dir is not None
        else (base_root / f"{stamp}-w1-qd-dispatch").resolve()
    )
    artifacts_root.mkdir(parents=True, exist_ok=True)

    system_resolved = args.system.resolve()
    fixture_before = {
        "size": system_resolved.stat().st_size,
        "mtime_ns": system_resolved.stat().st_mtime_ns,
    }

    vms = ("on", "off") if args.guest_vm == "both" else (args.guest_vm,)
    arms = ALL_ARMS if args.arm == "all" else (args.arm,)
    need_prep = (
        args.prepare_disable_ati == "on"
        or (args.prepare_disable_ati == "auto" and "off" in vms)
    )

    print(f"artifacts_root={artifacts_root}", flush=True)
    prep_receipt: dict[str, Any] | None = None
    summary_runs: list[dict[str, Any]] = []
    with tempfile.TemporaryDirectory(prefix="qd-base-clone-") as base_tmp:
        boot_base_system = system_resolved
        base_clone_kind = "direct_private_clone"
        if need_prep:
            prepared_disk = Path(base_tmp) / "prepared-no-ati.dsk"
            prep_dir = artifacts_root / "prep_disable_ati"
            print(f"=== Preparing private ATI-disabled base clone -> {prep_dir} ===", flush=True)
            prep_cmd = [
                sys.executable,
                str(Path(__file__).resolve()),
                "--system", str(system_resolved),
                "--nqd-probe", str(args.nqd_probe.resolve()),
                "--node-probe", str(args.node_probe.resolve()),
                "--native-nvram", args.native_nvram,
                "--artifacts-dir", str(prep_dir),
                "--prepare-only-out", str(prepared_disk),
            ]
            prep_proc = subprocess.run(prep_cmd, text=True)
            if prep_proc.returncode != 0:
                raise RuntimeError(f"prep_disable_ati failed with rc={prep_proc.returncode}")
            prep_receipt = json.loads((prep_dir / "result.json").read_text(encoding="utf-8"))
            boot_base_system = prepared_disk
            base_clone_kind = "prepared_private_clone_ati_disabled"

        for vm_mode in vms:
            vm_results: dict[str, dict[str, Any]] = {}
            for arm_name in arms:
                arm_dir = artifacts_root / f"vm-{vm_mode}" / arm_name
                print(f"=== Running arm={arm_name} guest_vm={vm_mode} -> {arm_dir} ===", flush=True)
                cmd = [
                    sys.executable,
                    str(Path(__file__).resolve()),
                    "--single-boot",
                    "--system", str(boot_base_system),
                    "--source-fixture", str(system_resolved),
                    "--base-clone-kind", base_clone_kind,
                    "--nqd-probe", str(args.nqd_probe.resolve()),
                    "--node-probe", str(args.node_probe.resolve()),
                    "--guest-vm", vm_mode,
                    "--arm", arm_name,
                    "--max-vm-off-aaud-retries", str(max(0, args.max_vm_off_aaud_retries)),
                    "--native-nvram", args.native_nvram,
                    "--artifacts-dir", str(arm_dir),
                ]
                proc = subprocess.run(cmd, text=True)
                if proc.returncode != 0:
                    raise RuntimeError(
                        f"sub-run arm={arm_name} guest_vm={vm_mode} failed with rc={proc.returncode}"
                    )
                res = json.loads((arm_dir / "result.json").read_text(encoding="utf-8"))
                vm_results[arm_name] = res
                summary_runs.append(res)

            if "control_standard" in vm_results:
                ref = vm_results["control_standard"]["pixels"]
                for arm_name, res in vm_results.items():
                    got = res["pixels"]
                    if (
                        got["rgb24"] != ref["rgb24"]
                        or got["raw32"] != ref["raw32"]
                        or got["samples"] != ref["samples"]
                    ):
                        raise RuntimeError(
                            f"pixel mismatch on guest_vm={vm_mode} arm={arm_name}: "
                            f"got={got} != control={ref}"
                        )

    if len(summary_runs) >= 2:
        first_px = summary_runs[0]["pixels"]
        for res in summary_runs[1:]:
            if res["pixels"]["rgb24"] != first_px["rgb24"]:
                raise RuntimeError(
                    f"cross-VM pixel digest drift: {res['arm']}/{res['guest_vm']} "
                    f"{res['pixels']['rgb24']} != {first_px['rgb24']}"
                )

    fixture_after = {
        "size": system_resolved.stat().st_size,
        "mtime_ns": system_resolved.stat().st_mtime_ns,
    }
    if fixture_after != fixture_before:
        raise FatalHarnessError(
            f"FATAL-HARNESS: source fixture metadata changed: {fixture_before} -> {fixture_after}"
        )

    matrix_summary = {
        "verdict": "PASS",
        "artifacts_root": str(artifacts_root),
        "system_fixture": str(system_resolved),
        "fixture_stat_unchanged": True,
        "prep_disable_ati": prep_receipt,
        "runs": summary_runs,
    }
    (artifacts_root / "matrix_summary.json").write_text(
        json.dumps(matrix_summary, indent=2) + "\n", encoding="utf-8",
    )
    print(f"MATRIX PASS ({len(summary_runs)} runs) -> {artifacts_root / 'matrix_summary.json'}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
