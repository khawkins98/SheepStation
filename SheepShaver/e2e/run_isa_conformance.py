#!/usr/bin/env python3
"""E2E Mac OS 9.2.2 PEF ISA Conformance Capsule (JIT vs NS_JIT_INTERP_RANGE).

Builds a writable classic HFS exchange volume ("TestOut") carrying
IsaConformancePef.bin, boots a private clone of an installed Mac OS 9.2.2
system disk on newworld-native-product-v0228 with NS_TESTBENCH=1, launches
IsaConformancePef from Finder, and verifies two passes:
  - Pass A: full AArch64 JIT
  - Pass B: NS_JIT_INTERP_RANGE=<pef_code_lo>-<pef_code_hi> (with NS_USE_JIT=0
    fallback if guest PEF placement drifts outside Pass A's loaded range)
comparing all 6 deterministic capsule digests (CAP_GPR, CAP_CR_XER, CAP_FP_FPSCR,
CAP_ALTIVEC_VRSAVE, CAP_LLSC, CAP_BRANCH).

Clean-room Tier 2 technique inspiration (zero code imported): Ptolemy v1.0-gold
(dadanobel/ptolemy, commit 0f2112f4686204bd01d5a381d0adaee706b013ab,
guest/antiochus/cpu/{pef.py,build-pef.sh,fuzz.py,capsule.py,generate.py,oracle.py},
GPL-2.0-or-later):
  - Self-reported guest PEF code range driving NS_JIT_INTERP_RANGE differential;
  - Pre-commit "FAIL <tag> interrupted" + FlushVol journal verification;
  - Deterministic two-pass digest parity + --inject-mismatch negative control.
"""
from __future__ import annotations

import argparse
from dataclasses import dataclass
import json
import os
from pathlib import Path
import re
import secrets
import shutil
import signal
import stat
import subprocess
import sys
import tempfile
import time

HERE = Path(__file__).resolve().parent
SHEEPSHAVER = HERE.parent
REPO = SHEEPSHAVER.parent
TOOLS = SHEEPSHAVER / "tools"
SHEEP = TOOLS / "sheep"

if str(TOOLS / "tests") not in sys.path:
    sys.path.insert(0, str(TOOLS / "tests"))

import test_testbench_io as tb_io  # noqa: E402
from sse2e import fast_path, native_nvram  # noqa: E402
from sse2e.disk import copy_pristine  # noqa: E402
from sse2e.harness_boot import TEST_BOOT_ARG, mark_test_boot  # noqa: E402

PROFILE = "newworld-native-product-v0228"
DEFAULT_SYSTEM = Path("/Users/Shared/macemu/macos922-productivity-photoshop701-appleworks62.dsk")
FALLBACK_SYSTEM = Path("/Users/Shared/macemu/macos922-games-installed.dsk")
DEFAULT_APP_BIN = SHEEPSHAVER / "build" / "guest-testbench" / "IsaConformancePef.bin"

REQUIRED_CAPSULES = (
    "CAP_GPR",
    "CAP_CR_XER",
    "CAP_FP_FPSCR",
    "CAP_ALTIVEC_VRSAVE",
    "CAP_LLSC",
    "CAP_BRANCH",
)

BOOT_TIMEOUT = 240.0
SLOT_TIMEOUT = 300
RUN_TIMEOUT = 330.0

_CODE_RANGE_RE = re.compile(
    r"^CODE_RANGE\s+lo=0x([0-9a-fA-F]+)\s+hi=0x([0-9a-fA-F]+)\s+"
    r"min_pc=0x([0-9a-fA-F]+)\s+max_pc=0x([0-9a-fA-F]+)$",
    re.MULTILINE,
)
_PASS_CAPSULE_RE = re.compile(
    r"^PASS\s+(CAP_\S+)\s+digest=([0-9a-fA-F]+)\s+cases=(\d+)\s+aux=(0x[0-9a-fA-F]+)",
    re.MULTILINE,
)


@dataclass(frozen=True)
class CapsuleDigest:
    tag: str
    digest: str
    cases: int
    aux: str


@dataclass(frozen=True)
class CodeBounds:
    lo: int
    hi: int
    min_pc: int
    max_pc: int

    @property
    def range_arg(self) -> str:
        return f"{self.lo:08x}-{self.hi:08x}"

    def contains_pcs(self, other: "CodeBounds") -> bool:
        return self.lo <= other.min_pc and other.max_pc < self.hi


def parse_code_bounds(journal_text: str) -> CodeBounds:
    m = _CODE_RANGE_RE.search(journal_text)
    if not m:
        raise ValueError("missing CODE_RANGE line in isa_conformance.txt")
    return CodeBounds(
        lo=int(m.group(1), 16),
        hi=int(m.group(2), 16),
        min_pc=int(m.group(3), 16),
        max_pc=int(m.group(4), 16),
    )


def parse_capsule_digests(journal_text: str) -> dict[str, CapsuleDigest]:
    digests: dict[str, CapsuleDigest] = {}
    for m in _PASS_CAPSULE_RE.finditer(journal_text):
        tag = m.group(1)
        digests[tag] = CapsuleDigest(
            tag=tag,
            digest=m.group(2).lower(),
            cases=int(m.group(3)),
            aux=m.group(4).lower(),
        )
    return digests


def mutate_journal_digest(journal_text: str, tag: str = "CAP_GPR") -> str:
    """Negative-control mutator: flip one hex nibble in the named PASS capsule digest."""
    def _flip(m: re.Match[str]) -> str:
        d = m.group(2)
        flipped = ("1" if d[0].lower() != "1" else "2") + d[1:]
        return f"PASS {m.group(1)} digest={flipped} cases={m.group(3)} aux={m.group(4)}"

    pat = re.compile(
        rf"^PASS\s+({re.escape(tag)})\s+digest=([0-9a-fA-F]+)\s+cases=(\d+)\s+aux=(0x[0-9a-fA-F]+)",
        re.MULTILINE,
    )
    out, count = pat.subn(_flip, journal_text, count=1)
    if count != 1:
        raise ValueError(f"could not inject mismatch into {tag}")
    return out


def compare_conformance_journals(
    journal_a: str,
    journal_b: str,
    *,
    required_capsules: tuple[str, ...] = REQUIRED_CAPSULES,
) -> tuple[bool, list[str], dict[str, CapsuleDigest], dict[str, CapsuleDigest]]:
    """Verify both journals are clean and match bit-for-bit on every capsule digest."""
    errors: list[str] = []
    for label, text in (("passA", journal_a), ("passB", journal_b)):
        ok, _, j_errs = tb_io.verify_pixel_witness_journal(
            text, required_receipts=required_capsules,
        )
        if not ok:
            errors.extend(f"{label}: {e}" for e in j_errs)

    digests_a = parse_capsule_digests(journal_a)
    digests_b = parse_capsule_digests(journal_b)
    for tag in required_capsules:
        da = digests_a.get(tag)
        db = digests_b.get(tag)
        if da is None:
            errors.append(f"passA missing digest for {tag}")
            continue
        if db is None:
            errors.append(f"passB missing digest for {tag}")
            continue
        if da != db:
            errors.append(
                f"digest mismatch for {tag}: passA=({da.digest},{da.cases},{da.aux}) "
                f"!= passB=({db.digest},{db.cases},{db.aux})"
            )
    return not errors, errors, digests_a, digests_b


def build_testout_disk(work: Path, app_bin: Path) -> Path:
    tools = {
        name: shutil.which(name)
        for name in ("hformat", "hmount", "hcopy", "humount")
    }
    missing = [name for name, path in tools.items() if path is None]
    if missing:
        raise RuntimeError(f"missing hfsutils tools: {', '.join(missing)}")
    if not app_bin.is_file():
        raise FileNotFoundError(
            f"missing IsaConformancePef.bin ({app_bin}); run make -C SheepShaver guest-testbench"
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
            [str(tools["hcopy"]), "-m", str(app_bin), ":IsaConformancePef"],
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


def read_testout_journal(disk: Path, work: Path) -> str:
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
    out_txt = work / "isa_conformance.txt"
    try:
        cp = subprocess.run(
            [str(tools["hcopy"]), "-r", ":isa_conformance.txt", str(out_txt)],
            env=env, text=True, capture_output=True,
        )
        if cp.returncode != 0:
            raise RuntimeError(f"hcopy isa_conformance.txt failed: {cp.stdout}{cp.stderr}")
    finally:
        subprocess.run([str(tools["humount"])], env=env, text=True, capture_output=True)
    return out_txt.read_text(encoding="utf-8", errors="replace")


def private_system_copy(source: Path, root: Path) -> Path:
    private = copy_pristine(source.resolve(), root)
    if os.path.samefile(source, private):
        raise ValueError("private system disk aliases source")
    private.chmod(private.stat().st_mode | stat.S_IWUSR)
    return private


def run_single_boot_pass(args: argparse.Namespace) -> int:
    """Execute one guest boot pass in its own process (one Vnc Twisted reactor)."""
    from sse2e import finder as finder_mod
    from sse2e import guards, session
    from sse2e.driver import UiDriver
    from sse2e.session import FilePollSnapshotTransport, LeaseBoundClient
    from run_ati_video import wait_for_desktop
    from run_newworld import (
        LifecycleLeaseError,
        LifecycleLeaseExited,
        LifecycleLeaseGuard,
        stop_unbound_relay,
        wait_for_lifecycle_lease,
    )

    try:
        native_mode = native_nvram.resolve_for_profile(args.native_nvram, args.profile)
    except ValueError as exc:
        print(f"INCONCLUSIVE: {exc}")
        return 4

    try:
        if native_mode == "on" and not native_nvram.wrapped():
            root = Path(tempfile.mkdtemp(prefix="isa-conf-nvram-")).resolve()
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

    artifacts = Path(tempfile.mkdtemp(prefix=f"isa-conf-{args.pass_name}-")).resolve()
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
        "NS_M18_DISK_CLASSIC=1",
        f"NS_M18_DISK_CLASSIC_IMAGE={exchange_disk}",
        "NS_M18_DISK_CLASSIC_DELAY=2",
        "NS_UI_AUTH=1",
        f"NS_UI_DUMP_DIR={ui_dir}",
        "NS_UI_FOREGROUND_SNAPSHOT=1",
    ]
    if args.interp_range:
        env_vars.append(f"NS_JIT_INTERP_RANGE={args.interp_range}")
    if args.use_jit is not None:
        env_vars.append(f"NS_USE_JIT={args.use_jit}")
        if args.use_jit == "0":
            env_vars.append("NS_M18_GUEST_VM_OFF=1")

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
    console_env: dict[str, str] = {}
    session.apply_console_transport_env(console_env)
    for k, v in console_env.items():
        env_vars.append(f"{k}={v}")
    for kv in env_vars:
        cmd += ["--env", kv]
    cmd += ["--", "--testbench", "--testbench-nonce", nonce]
    if native.trailing:
        cmd += ["--", *native.trailing]
    cmd = mark_test_boot(cmd)

    print(f"[{args.pass_name}] launching: {' '.join(cmd)}", flush=True)
    print(f"[{args.pass_name}] artifacts: {artifacts}", flush=True)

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
            time.sleep(10.0)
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
                snapshot_transport=FilePollSnapshotTransport(ui_dir, qualified=True),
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
                    "IsaConformancePef",
                    folder_path=("TestOut",),
                    window_title="IsaConformancePef",
                    timeout=60.0,
                )
            except LifecycleLeaseExited:
                pass
            except Exception as exc:
                if proc.poll() is None:
                    failures.append(f"failed to launch IsaConformancePef: {exc}")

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
    except LifecycleLeaseExited:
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

    expected_off = "NS_USE_JIT=0 fallback" if args.use_jit == "0" else None
    if text:
        fast_path.receipts(text, runner="isa-conformance", expected_off=expected_off)
    if rc != 0:
        failures.append(f"boot wrapper exited {rc} (expected 0 on authenticated testbench pass)")
    tb_pat = re.compile(rf"^\[TESTBENCH\] rc=0 nonce={re.escape(nonce)}$", re.MULTILINE)
    if not tb_pat.search(text):
        failures.append(f"missing authenticated '[TESTBENCH] rc=0 nonce={nonce}' in boot.log")

    if args.interp_range:
        for item in args.interp_range.split(","):
            range_lo, range_hi = item.split("-", 1)
            range_banner = f"[JIT] NS_JIT_INTERP_RANGE: [{range_lo.lower()}..{range_hi.lower()}) forced to interpreter"
            if range_banner not in text:
                failures.append(f"missing NS_JIT_INTERP_RANGE admission banner in boot.log: {range_banner}")

    journal = ""
    try:
        journal = read_testout_journal(exchange_disk, artifacts)
        (artifacts / "isa_conformance.txt").write_text(journal)
        ok, parsed, j_errors = tb_io.verify_pixel_witness_journal(
            journal, required_receipts=REQUIRED_CAPSULES,
        )
        if not ok:
            failures.extend(j_errors)
        print(
            f"[{args.pass_name}] journal passed={len(parsed.passed_tags)} "
            f"failed={len(parsed.failed_tags)} interrupted={len(parsed.interrupted_tags)}",
            flush=True,
        )
    except Exception as exc:
        failures.append(f"could not read/parse TestOut:isa_conformance.txt: {exc}")

    result_payload = {
        "pass_name": args.pass_name,
        "artifacts": str(artifacts),
        "rc": rc,
        "failures": failures,
        "journal": journal,
        "boot_verdict": next(
            (ln for ln in text.splitlines() if "BOOT-VERDICT" in ln or "[TESTBENCH]" in ln),
            "",
        ),
    }
    if args.result_json:
        args.result_json.write_text(json.dumps(result_payload, indent=2) + "\n")

    for f in failures:
        print(f"FAIL [{args.pass_name}]: {f}")
    return 0 if not failures else 1


def _invoke_child_pass(
    args: argparse.Namespace,
    *,
    pass_name: str,
    interp_range: str | None = None,
    use_jit: str | None = None,
    result_json: Path,
) -> tuple[int, dict]:
    cmd = [
        sys.executable, str(Path(__file__).resolve()),
        "--single-pass",
        "--pass-name", pass_name,
        "--system", str(args.system),
        "--profile", args.profile,
        "--app-bin", str(args.app_bin),
        "--native-nvram", args.native_nvram,
        "--result-json", str(result_json),
    ]
    if interp_range:
        cmd += ["--interp-range", interp_range]
    if use_jit is not None:
        cmd += ["--use-jit", use_jit]
    proc = subprocess.run(cmd, check=False)
    payload = json.loads(result_json.read_text()) if result_json.is_file() else {}
    return proc.returncode, payload


def resolve_default_system(explicit: Path | None) -> Path:
    if explicit is not None:
        return explicit
    if DEFAULT_SYSTEM.exists():
        return DEFAULT_SYSTEM
    if FALLBACK_SYSTEM.exists():
        return FALLBACK_SYSTEM
    return DEFAULT_SYSTEM


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--system", type=Path, default=None)
    ap.add_argument("--profile", default=PROFILE)
    ap.add_argument("--app-bin", type=Path, default=DEFAULT_APP_BIN)
    ap.add_argument("--inject-mismatch", action="store_true",
                    help="red-first negative control: mutate one Pass B capsule digest and assert non-zero failure")
    ap.add_argument("--single-pass", action="store_true", help=argparse.SUPPRESS)
    ap.add_argument("--pass-name", default="passA", help=argparse.SUPPRESS)
    ap.add_argument("--interp-range", default=None, help=argparse.SUPPRESS)
    ap.add_argument("--use-jit", default=None, help=argparse.SUPPRESS)
    ap.add_argument("--result-json", type=Path, default=None, help=argparse.SUPPRESS)
    native_nvram.add_argument(ap, default="auto", allow_auto=True)
    args = ap.parse_args()
    args.system = resolve_default_system(args.system)

    if not args.system.exists():
        print(f"INCONCLUSIVE: system disk not found: {args.system}")
        return 4

    if args.single_pass:
        return run_single_boot_pass(args)

    with tempfile.TemporaryDirectory(prefix="isa-conformance-driver-") as td:
        tmp = Path(td)
        res_a_path = tmp / "passA.json"
        res_b_path = tmp / "passB.json"

        rc_a, pay_a = _invoke_child_pass(args, pass_name="passA-jit", result_json=res_a_path)
        if rc_a != 0:
            print(f"FAIL: Pass A (JIT) exited {rc_a}")
            return rc_a

        journal_a = pay_a.get("journal", "")
        bounds_a = parse_code_bounds(journal_a)
        print(
            f"PASS-A-CODE-RANGE lo=0x{bounds_a.lo:08x} hi=0x{bounds_a.hi:08x} "
            f"min_pc=0x{bounds_a.min_pc:08x} max_pc=0x{bounds_a.max_pc:08x}",
            flush=True,
        )

        # Pass B: target exact loaded PEF capsule code range via NS_JIT_INTERP_RANGE.
        # Retry up to 4 comma-separated ranges (JIT_INTERP_RANGE_MAX) if PEF placement
        # shifts slightly across boots before falling back to NS_USE_JIT=0.
        candidate_ranges = [bounds_a]
        range_verified = False
        journal_b = ""
        for attempt in range(4):
            range_spec = ",".join(r.range_arg for r in candidate_ranges)
            res_b_path = tmp / f"passB-{attempt}.json"
            rc_b, pay_b = _invoke_child_pass(
                args,
                pass_name="passB-interp-range",
                interp_range=range_spec,
                result_json=res_b_path,
            )
            if rc_b != 0:
                print(f"FAIL: Pass B (NS_JIT_INTERP_RANGE={range_spec}) exited {rc_b}")
                return rc_b
            journal_b = pay_b.get("journal", "")
            bounds_b = parse_code_bounds(journal_b)
            if any(r.contains_pcs(bounds_b) for r in candidate_ranges):
                print(
                    f"INTERP-RANGE-VERIFIED range={range_spec} "
                    f"loaded_min=0x{bounds_b.min_pc:08x} loaded_max=0x{bounds_b.max_pc:08x}",
                    flush=True,
                )
                range_verified = True
                break
            print(
                f"WARN: Pass B PEF loaded at {bounds_b.range_arg} outside {range_spec}; "
                "widening NS_JIT_INTERP_RANGE",
                flush=True,
            )
            candidate_ranges.append(bounds_b)

        if not range_verified:
            print(
                "WARN: Pass B PEF drifted beyond 4 ranges; falling back to NS_USE_JIT=0",
                flush=True,
            )
            res_fb_path = tmp / "passB-fallback.json"
            rc_b, pay_b = _invoke_child_pass(
                args,
                pass_name="passB-interp-fallback",
                use_jit="0",
                result_json=res_fb_path,
            )
            if rc_b != 0:
                print(f"FAIL: Pass B fallback (NS_USE_JIT=0) exited {rc_b}")
                return rc_b
            journal_b = pay_b.get("journal", "")

    if args.inject_mismatch:
        journal_b = mutate_journal_digest(journal_b, tag="CAP_GPR")

    ok, errors, digests_a, _ = compare_conformance_journals(journal_a, journal_b)
    for tag in REQUIRED_CAPSULES:
        d = digests_a.get(tag)
        if d:
            print(f"CAPSULE {tag} digest={d.digest} cases={d.cases} aux={d.aux}")
    for err in errors:
        print(f"FAIL: {err}")
    print("PASS" if ok else f"FAILED ({len(errors)} check(s))")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
