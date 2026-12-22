#!/usr/bin/env python3
"""E2E ATI Rage 128 Pro RAVE/OpenGL in-guest pixel-witness gate (Wave 2B).

Builds a writable classic HFS exchange volume ("TestOut") carrying
RaveGlWitness.bin, boots a private clone of an installed Mac OS 9.2.2 system
disk on newworld-ati-cursor-v0228 with NS_M18_RAGE128PS_TOPOLOGY_EXPAND=1 and
NS_TESTBENCH=1, launches RaveGlWitness from Finder, and verifies:
  1. Authenticated [TESTBENCH] rc=0 nonce=<nonce> + GUEST-VERDICT: PASS rc=0
  2. TestOut:rave_gl_witness.txt journal has zero FAIL/interrupted lines
  3. Explicit PASS NEG_CONTROL receipt (1-pixel negative control)
  4. All 7 RAVE subtests and all 9 OpenGL subtests recorded PASS.

Clean-room Tier 2 technique inspiration (zero code imported): Ptolemy v1.0-gold
(dadanobel/ptolemy, commit 0f2112f4686204bd01d5a381d0adaee706b013ab,
guest/antiochus/os9/main.c, PROTOCOL.md, GPL-2.0-or-later): pre-commit
interrupted journal and mandatory 1-pixel negative control receipt verification.
"""
from __future__ import annotations

import argparse
import os
import re
import secrets
import shutil
import signal
import stat
import subprocess
import sys
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
SHEEPSHAVER = HERE.parent
REPO = SHEEPSHAVER.parent
TOOLS = SHEEPSHAVER / "tools"
SHEEP = TOOLS / "sheep"

for _tools_entry in (TOOLS, TOOLS / "core", TOOLS / "diagnostics", TOOLS / "tests"):
    if str(_tools_entry) not in sys.path:
        sys.path.insert(0, str(_tools_entry))

import test_testbench_io as tb_io  # noqa: E402
from sse2e import fast_path, finder as finder_mod, session  # noqa: E402
from sse2e import guards, native_nvram  # noqa: E402
from sse2e.disk import copy_pristine  # noqa: E402
from sse2e.driver import UiDriver  # noqa: E402
from sse2e.harness_boot import TEST_BOOT_ARG, mark_test_boot  # noqa: E402
from sse2e.session import FilePollSnapshotTransport, LeaseBoundClient  # noqa: E402
from run_ati_video import (  # noqa: E402
    DEFAULT_SYSTEM,
    PROFILE,
    wait_for_desktop,
)
from run_newworld import (  # noqa: E402
    LifecycleLeaseError,
    LifecycleLeaseExited,
    LifecycleLeaseGuard,
    stop_unbound_relay,
    wait_for_lifecycle_lease,
)

REQUIRED_RECEIPTS = (
    "NEG_CONTROL",
    "RAVE_GOURAUD",
    "RAVE_ZTEST",
    "RAVE_ALPHA",
    "RAVE_HAZE",
    "RAVE_T1555",
    "RAVE_T555",
    "RAVE_T8888",
    "GL_GOURAUD",
    "GL_ZTEST",
    "GL_ALPHA",
    "GL_FOG",
    "GL_TEX_NEAREST",
    "GL_TEX_BILINEAR",
    "GL_TEX_MIPMAP",
    "GL_TEX_WRAP_CLAMP",
    "GL_STRIP_FAN",
)

DEFAULT_APP_BIN = SHEEPSHAVER / "build" / "guest-testbench" / "RaveGlWitness.bin"
BOOT_TIMEOUT = 240.0
SLOT_TIMEOUT = 300
RUN_TIMEOUT = 330.0


def build_testout_disk(
    work: Path, app_bin: Path, *, app_name: str = "RaveGlWitness",
) -> Path:
    tools = {
        name: shutil.which(name)
        for name in ("hformat", "hmount", "hcopy", "humount")
    }
    missing = [name for name, path in tools.items() if path is None]
    if missing:
        raise RuntimeError(f"missing hfsutils tools: {', '.join(missing)}")
    if not app_bin.is_file():
        raise FileNotFoundError(
            f"missing {app_name} binary ({app_bin}); run make -C SheepShaver guest-testbench"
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

    hfs_home = work / "hfs-home"
    hfs_home.mkdir()
    env = {**os.environ, "HOME": str(hfs_home)}
    mnt = subprocess.run(
        [str(tools["hmount"]), str(bare)], env=env, text=True, capture_output=True,
    )
    if mnt.returncode != 0:
        raise RuntimeError(f"hmount failed: {mnt.stdout}{mnt.stderr}")
    try:
        cp = subprocess.run(
            [str(tools["hcopy"]), "-m", str(app_bin), f":{app_name}"],
            env=env, text=True, capture_output=True,
        )
        if cp.returncode != 0:
            raise RuntimeError(f"hcopy -m failed: {cp.stdout}{cp.stderr}")
    finally:
        subprocess.run([str(tools["humount"])], env=env, text=True, capture_output=True)

    wrap = subprocess.run(
        [str(SHEEP), "media", "wrap", str(bare), "--output", str(wrapped), "--writable"],
        text=True, capture_output=True,
    )
    if wrap.returncode != 0:
        raise RuntimeError(f"sheep media wrap failed: {wrap.stdout}{wrap.stderr}")
    return wrapped


def read_testout_journal(
    disk: Path, work: Path, *, journal_name: str = "rave_gl_witness.txt",
) -> str:
    tools = {name: shutil.which(name) for name in ("hmount", "hcopy", "humount")}
    missing = [name for name, path in tools.items() if path is None]
    if missing:
        raise RuntimeError(f"missing hfsutils tools: {', '.join(missing)}")
    hfs_home = work / "hfs-read"
    hfs_home.mkdir(exist_ok=True)
    env = {**os.environ, "HOME": str(hfs_home)}
    mnt = subprocess.run(
        [str(tools["hmount"]), str(disk), "1"], env=env, text=True, capture_output=True,
    )
    if mnt.returncode != 0:
        raise RuntimeError(f"hmount TestOut failed: {mnt.stdout}{mnt.stderr}")
    out_txt = work / journal_name
    try:
        cp = subprocess.run(
            [str(tools["hcopy"]), "-r", f":{journal_name}", str(out_txt)],
            env=env, text=True, capture_output=True,
        )
        if cp.returncode != 0:
            raise RuntimeError(f"hcopy {journal_name} failed: {cp.stdout}{cp.stderr}")
    finally:
        subprocess.run([str(tools["humount"])], env=env, text=True, capture_output=True)
    return out_txt.read_text(encoding="utf-8", errors="replace")


def private_system_copy(source: Path, root: Path) -> Path:
    private = copy_pristine(source.resolve(), root)
    if os.path.samefile(source, private):
        raise ValueError("private system disk aliases source")
    private.chmod(private.stat().st_mode | stat.S_IWUSR)
    return private


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--system", type=Path, default=DEFAULT_SYSTEM)
    ap.add_argument("--profile", default=PROFILE)
    ap.add_argument("--app-bin", type=Path, default=DEFAULT_APP_BIN)
    ap.add_argument("--defer", default="1", choices=("0", "1"))
    native_nvram.add_argument(ap, default="auto", allow_auto=True)
    args = ap.parse_args()

    try:
        native_mode = native_nvram.resolve_for_profile(args.native_nvram, args.profile)
    except ValueError as exc:
        ap.error(str(exc))

    if not args.system.exists():
        print(f"INCONCLUSIVE: system disk not found: {args.system}")
        return 4

    try:
        if native_mode == "on" and not native_nvram.wrapped():
            root = Path(tempfile.mkdtemp(prefix="ati-witness-nvram-")).resolve()
            code = native_nvram.wrap(
                [*sys.argv[1:], "--native-nvram", "on"],
                Path(__file__).resolve(),
                root,
            )
            return 4 if native_nvram.refused(code) else code
        native = native_nvram.launch_inputs(native_mode)
    except native_nvram.Unavailable as exc:
        print(f"INCONCLUSIVE: {exc}")
        return 4

    artifacts = Path(tempfile.mkdtemp(prefix="ati-pixel-witness-")).resolve()
    ui_dir = artifacts / "ui-dump"
    ui_dir.mkdir(parents=True, exist_ok=True)
    media = private_system_copy(args.system, artifacts)
    try:
        exchange_disk = build_testout_disk(artifacts, args.app_bin)
    except (OSError, RuntimeError, FileNotFoundError) as exc:
        print(f"INCONCLUSIVE: could not build TestOut volume: {exc}")
        return 4

    nonce = secrets.token_hex(6)
    label = artifacts.name
    env_vars = [
        "NS_M18_RAGE128PS_TOPOLOGY_EXPAND=1",
        f"NS_M18_RAGE128PS_3D_DEFER={args.defer}",
        "NS_M18_DISK_CLASSIC=1",
        f"NS_M18_DISK_CLASSIC_IMAGE={exchange_disk}",
        "NS_M18_DISK_CLASSIC_DELAY=2",
        "NS_UI_AUTH=1",
        f"NS_UI_DUMP_DIR={ui_dir}",
        "NS_UI_FOREGROUND_SNAPSHOT=1",
    ]
    console_env: dict[str, str] = {}
    session.apply_console_transport_env(console_env)
    for k, v in console_env.items():
        env_vars.append(f"{k}={v}")
    for item in native.env:
        key = item.split("=", 1)[0]
        if not any(e.startswith(f"{key}=") for e in env_vars):
            env_vars.append(item)

    cmd = [
        str(SHEEP), "boot",
        "--profile", args.profile,
        "--system", str(media),
        "--label", label,
        "--timeout", str(SLOT_TIMEOUT),
    ]
    for kv in env_vars:
        cmd += ["--env", kv]
    cmd += ["--", "--testbench", "--testbench-nonce", nonce]
    if native.trailing:
        cmd += ["--", *native.trailing]
    cmd = mark_test_boot(cmd)

    print(f"launching: {' '.join(cmd)}", flush=True)
    print(f"retained witness artifacts: {artifacts}", flush=True)

    relay_log = (artifacts / "wrapper.log").open("w")
    proc = guard = vnc = None
    failures: list[str] = []
    rc = -1
    text = ""
    invocation_start = int(time.time())
    deadline = time.monotonic() + RUN_TIMEOUT
    expected_binary = Path(
        os.environ.get("NS_SLOT_BINARY") or SHEEPSHAVER / "src/Unix/SheepShaver"
    ).expanduser().resolve()

    try:
        proc = subprocess.Popen(
            cmd, cwd=REPO, stdout=relay_log, stderr=subprocess.STDOUT, text=True,
            pass_fds=native.pass_fds,
            env={**os.environ, "PYTHONUNBUFFERED": "1"},
        )
        identity = wait_for_lifecycle_lease(
            proc, invocation_start=invocation_start,
            expected_binary=expected_binary, expected_label=label, timeout=30.0,
        )
        guard = LifecycleLeaseGuard(
            identity, proc.pid, invocation_start, expected_binary, label,
        )
        run_dir = identity.run_dir
        prefs = guard.read_text(run_dir / "prefs")
        ports = [
            line.split()[1]
            for line in prefs.splitlines()
            if len(line.split()) == 2 and line.split()[0] == "vncport"
        ]
        if len(ports) != 1 or not ports[0].isdigit():
            raise LifecycleLeaseError("bound run lacks valid vncport")
        port = int(ports[0])

        if not wait_for_desktop(guard, BOOT_TIMEOUT):
            failures.append(f"no Finder desktop within {BOOT_TIMEOUT:.0f}s")
        else:
            time.sleep(15.0)
            vnc = LeaseBoundClient(
                guard,
                session.open_console_for_log(
                    run_dir / "boot.log",
                    expected_peer_pid=identity.emulator_pid,
                    legacy_port=port,
                ),
            )
            driver = UiDriver(
                session=guard,
                vnc=vnc,
                snapshot_transport=FilePollSnapshotTransport(ui_dir),
                dump_dir=ui_dir,
                artifacts_dir=artifacts,
                guard_pipeline=guards.GuardPipeline(
                    [guards.DSErrGuard(), guards.DiskRepairGuard()]
                ),
                clock=time.monotonic,
                sleep=time.sleep,
            )
            try:
                mount_deadline = time.monotonic() + 30.0
                while time.monotonic() < mount_deadline:
                    log_now = guard.read_text(run_dir / "boot.log", require_live=False)
                    if "[DISK-CLASSIC] MOUNTED " in log_now:
                        break
                    time.sleep(0.5)
                snap0 = driver.snapshot(timeout=10.0)
                if finder_mod.is_control_strip_owner(snap0) or not finder_mod.is_finder_owner(snap0):
                    driver.click(80, 80, settle=0.5)
                driver.wait_for(
                    lambda s: (
                        finder_mod.is_finder_owner(s)
                        and not finder_mod.is_control_strip_owner(s)
                        and finder_mod.effective_front_window(s) is not None
                    ),
                    step="finder_ready_before_launch",
                    timeout=30.0,
                )
                finder_mod.open_app(
                    driver,
                    "RaveGlWitness",
                    folder_path=("TestOut",),
                    window_title="RaveGlWitness",
                    timeout=60.0,
                )
            except LifecycleLeaseExited:
                # App completed and terminated SheepShaver via tb_report_auto before snapshot
                pass
            except Exception as exc:
                # App may complete and terminate SheepShaver via tb_report_auto before snapshot
                if proc.poll() is None:
                    failures.append(f"failed to launch RaveGlWitness: {exc}")

        if failures and proc.poll() is None:
            try:
                guard.action(
                    lambda: os.kill(guard.identity.emulator_pid, signal.SIGTERM),
                    allow_clean_exit=True,
                )
                rc = proc.wait(timeout=15)
            except Exception:
                rc = proc.wait(timeout=max(1.0, deadline - time.monotonic()))
        else:
            rc = proc.wait(timeout=max(1.0, deadline - time.monotonic()))
        text = guard.read_text(run_dir / "boot.log", require_live=False)
        (artifacts / "boot.log").write_text(text)
    except LifecycleLeaseExited as exc:
        try:
            rc = proc.wait(timeout=15)
            text = guard.read_text(run_dir / "boot.log", require_live=False)
            (artifacts / "boot.log").write_text(text)
        except Exception as teardown:
            print(f"FATAL-HARNESS: exited witness evidence unavailable: {teardown}")
            return 4
    except LifecycleLeaseError as exc:
        print(f"FATAL-HARNESS: witness run identity refused: {exc}")
        return 4
    finally:
        if vnc is not None:
            try:
                vnc.close()
            except Exception:
                pass
        if proc is not None and proc.poll() is None:
            if guard is None:
                print(stop_unbound_relay(proc, None))
            else:
                try:
                    guard.action(
                        lambda: os.kill(guard.identity.emulator_pid, signal.SIGTERM),
                        allow_clean_exit=True,
                    )
                    proc.wait(timeout=15)
                except Exception:
                    pass
        relay_log.close()

    tb_pat = re.compile(rf"^\[TESTBENCH\] rc=0 nonce={re.escape(nonce)}$", re.MULTILINE)
    if text:
        fast_path.receipts(text, runner="ati-pixel-witness")
    if rc != 0:
        failures.append(f"boot wrapper exited {rc} (expected 0 on authenticated testbench pass)")
    if not tb_pat.search(text):
        failures.append(f"missing authenticated '[TESTBENCH] rc=0 nonce={nonce}' in boot.log")

    try:
        journal = read_testout_journal(exchange_disk, artifacts)
        (artifacts / "rave_gl_witness.txt").write_text(journal)
        ok, parsed, j_errors = tb_io.verify_pixel_witness_journal(
            journal, required_receipts=REQUIRED_RECEIPTS,
        )
        if not ok:
            failures.extend(j_errors)
        print(
            f"journal passed={len(parsed.passed_tags)} "
            f"failed={len(parsed.failed_tags)} "
            f"interrupted={len(parsed.interrupted_tags)}",
            flush=True,
        )
    except Exception as exc:
        failures.append(f"could not read/parse TestOut:rave_gl_witness.txt: {exc}")

    for f in failures:
        print(f"FAIL: {f}")
    print("PASS" if not failures else f"FAILED ({len(failures)} check(s))")
    return 0 if not failures else 1


if __name__ == "__main__":
    sys.exit(main())
