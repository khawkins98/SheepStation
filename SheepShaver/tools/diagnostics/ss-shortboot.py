#!/usr/bin/env python3
"""Bounded, lease-checked boot progress capture for #1164.

This is a controller for ss-slot-boot.sh, not another emulator launcher. The
wrapper owns the writable clone, slot lease, timeout and emulator teardown.
Observed times below are log-discovery times, not guest event timestamps.
"""

import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import re
import signal
import subprocess
import sys
import time

TOOLS = Path(__file__).resolve().parents[1]
SLOT_BOOT = TOOLS / "core/ss-slot-boot.sh"
LOADGATE = TOOLS / "diagnostics/ns-loadgate.sh"
VM_RECORD = TOOLS / "core/vm-pref-record.py"
LANDMARKS = (
    ("dr68k", re.compile(r"^\[DR68K\] first instruction:")),
    ("vm_shadow", re.compile(r"^\[NW-VM-SHADOW\] INSTALLED ")),
    ("mount", re.compile(r"^\[(?:ATA|ATAPI)-ACCEPT\] boot-vcb=PASS ")),
    ("sysv", re.compile(r"^\[SYSV\] osVersion=")),
    ("finder", re.compile(r"^\[APP\] frontApp='Finder' ")),
    ("ready", re.compile(r"^\[READY\] desktop settled ")),
)
# These are one-shot guest control-flow transitions from NS_BOOT_PHASES. They
# answer how far the guest got inside a censored window; counters and sampled
# PCs can increase while the guest repeats the same work.
PHASE_NAMES = (
    "machine_setup_complete", "jit_initialized", "trampoline_entry",
    "dr68k_first_instruction", "atadisk_getdevconfig_call",
    "startlib_primary_acceptance", "boot_volume_read_request",
    "boot_volume_mount_continuation", "sysv_identified",
    "finder_first_idle", "finder_settled",
)
PHASE_LINE = re.compile(r"^\[BOOT-PHASE\] name=([a-z0-9_]+) monotonic_ns=([0-9]+)$")
SCREEN_VERDICT = TOOLS / "core/ss-screen-verdict.py"


def record(path):
    """Read a wrapper lease or launch record; incomplete writes stay incomplete."""
    try:
        lines = path.read_text(encoding="utf-8", errors="replace").splitlines()
    except FileNotFoundError:
        return {}
    return dict(line.split("=", 1) for line in lines if "=" in line)


def live_lease(slots_root, wrapper_pid, label, earliest_start):
    """A PID alone can be reused. Match live lock, label, start and run identity."""
    for slot in range(8):
        directory = slots_root / f"slot{slot}"
        lease = record(directory / "lease")
        lock_owner = directory / "lock" / "wrapper_pid"
        try:
            owner = lock_owner.read_text().strip()
        except FileNotFoundError:
            continue
        if owner != str(wrapper_pid) or lease.get("wrapper_pid") != owner:
            continue
        if lease.get("label") != label or lease.get("slot") != str(slot):
            continue
        try:
            if int(lease.get("start", "0")) < earliest_start:
                continue
        except ValueError:
            continue
        rundir = Path(lease.get("rundir", ""))
        if not rundir.is_absolute() or not rundir.is_dir():
            continue
        if rundir.parent.parent != directory:
            continue
        launch = record(rundir / "launch")
        if launch.get("label") != label or launch.get("dry_run") != "0":
            continue
        if launch.get("binary") != lease.get("binary"):
            continue
        emu = lease.get("emu_pid", "")
        if not emu.isdecimal() or int(emu) < 1:
            continue
        try:
            os.kill(int(emu), 0)
        except (ProcessLookupError, PermissionError):
            # Do not inspect or sample a stale PID (or a process this run
            # cannot authenticate). The wrapper will still finish its own
            # bounded cleanup; this observer simply refuses the lease.
            continue
        return lease, launch
    return None


class BootAdmission:
    """Delegate admission/reclaim to the helper; retain it through wrapper exit."""

    def __init__(self, purpose, wait_s, log):
        self.proc = None
        self.ready = False
        self.purpose, self.wait_s, self.log = purpose, wait_s, log

    def acquire(self):
        # The helper owns the directory, not the controller PID. Its payload
        # waits for pipe EOF, and the slot wrapper inherits the writer. Thus a
        # killed controller cannot make a live wrapper's lock look DEAD. This
        # is conservative retention, not guaranteed SIGKILL cleanup: killing
        # the keeper itself or every process in its session defeats it.
        payload = "import sys; print('ADMITTED', flush=True); sys.stdin.buffer.read()"
        self.proc = subprocess.Popen(
            [str(TOOLS / "core/ns-boot-lock.sh"), "exclusive", "--purpose", self.purpose,
             "--wait", str(self.wait_s), "--", sys.executable, "-c", payload],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=self.log,
            start_new_session=True)
        if self.proc.stdout.readline() != b"ADMITTED\n":
            rc = self.proc.wait()
            raise RuntimeError(f"exclusive boot admission refused (helper rc={rc}); see admission.log")
        self.ready = True

    def launch_options(self):
        if not self.ready:
            raise RuntimeError("wrapper launch requires completed exclusive admission")
        # The wrapper is a sibling of the helper, so explicitly carry the
        # helper's completed admission to avoid waiting on our own lock.
        return {"pass_fds": (self.proc.stdin.fileno(),),
                "env": {**os.environ, "NS_BOOT_ADMITTED": "exclusive"}}

    def release(self):
        if self.proc is None:
            return
        self.proc.stdin.close()
        if not self.ready and self.proc.poll() is None:
            # No wrapper has been started. Cancel only our queued helper;
            # its existing trap retires any claim won during this race.
            self.proc.terminate()
        self.proc.wait()
        self.proc.stdout.close()


def interrupted(signum, frame):
    raise KeyboardInterrupt(f"signal {signum}")


def sha256(path):
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for chunk in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def vm_record_matches(expected, vm_record):
    if expected == "default-on":
        # A missing 'vm  ' resource is a guest default, not an authored ON
        # preference. Only a live VM-shadow publication can confirm this arm.
        return (vm_record.get("vm_record") is None and
                vm_record.get("vm_on") is None and
                vm_record.get("verdict", "").startswith("NO RECORD"))
    return vm_record.get("vm_on") is (expected == "on")


def scan_log(path, offset, seen, observations, elapsed, phases=None):
    if not path.is_file():
        return offset, False
    # A truncated/replaced log is a new stream, not a continuation of the arm.
    if path.stat().st_size < offset:
        raise RuntimeError(f"boot log shrank: {path}")
    published = False
    with path.open("rb") as source:
        source.seek(offset)
        while raw := source.readline():
            if not raw.endswith(b"\n"):
                source.seek(-len(raw), os.SEEK_CUR)
                break
            line = raw.decode("utf-8", errors="replace").rstrip("\r\n")
            for name, pattern in LANDMARKS:
                if pattern.match(line):
                    if name not in seen:
                        seen[name] = {"observed_s": round(elapsed, 3), "line": line}
                    observations.append({"name": name, "observed_s": round(elapsed, 3), "line": line})
                    published |= name == "vm_shadow"
            if phases is not None and line.startswith("[BOOT-PHASE]"):
                match = PHASE_LINE.fullmatch(line)
                if not match or match[1] not in PHASE_NAMES:
                    phases["errors"].append(f"unrecognized phase line: {line}")
                    continue
                name, stamp = match[1], int(match[2])
                if name in phases["seen"] or (phases["events"] and
                                              stamp <= phases["events"][-1]["monotonic_ns"]):
                    phases["errors"].append(f"duplicate or unordered phase: {line}")
                    continue
                phases["seen"].add(name)
                phases["events"].append({"name": name, "monotonic_ns": stamp,
                                         "observed_s": round(elapsed, 3), "line": line})
        offset = source.tell()
    return offset, published


def current_run_dserr(result):
    """Apply the screen verdict's $AF0 rule only to this recorded slot run.

    The short boot has no pixel capture. A clean or missing $AF0 sample cannot
    certify a healthy screen, but an error sample can veto a censored phase.
    Never borrow a stale slot log by label or by directory recency.
    """
    unknown = {"status": "unmeasured", "transitions": [], "code": None,
               "onset_s": None}
    if result.get("status") != "RECORDED":
        return unknown
    lease = result.get("lease", {})
    final = result.get("lease_final", {})
    rundir = result.get("run_directory")
    exact_keys = ("slot", "wrapper_pid", "emu_pid", "start", "rundir",
                  "ata_clone_path")
    if (not rundir or lease.get("rundir") != rundir or
            any(not lease.get(key) or lease.get(key) != final.get(key)
                for key in exact_keys) or
            final.get("label") != result.get("arm", {}).get("label")):
        return unknown
    log = Path(rundir) / "boot.log"
    if not log.is_file() or log.is_symlink():
        return unknown
    try:
        text = log.read_text(encoding="utf-8", errors="replace")
    except OSError:
        return unknown
    # Reuse the already reviewed #1969 parser. Its readable-only rule, including
    # 0000/ffff initialization and transient errors, must stay identical to the
    # visual verdict rather than growing a second interpretation here.
    spec = importlib.util.spec_from_file_location("ss_screen_verdict", SCREEN_VERDICT)
    if spec is None or spec.loader is None:
        return unknown
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module.dserr_from_log(text)


def finalize_phase_progress(progress, run_status, exit_status, elapsed, dserr=None):
    if run_status != "RECORDED":
        progress["status"] = "UNMEASURED_RUN_IDENTITY"
    elif dserr and dserr["status"] == "error":
        # A sampled system error outranks a later phase marker. The observed
        # transition says the guest raised an error, not that an alert finished
        # drawing or that this sample names the faulting instruction.
        progress["status"] = "BOMB"
    elif progress["errors"] or not progress["events"]:
        # A zero without an in-lane witness is a non-measurement. The early
        # phase printer proves the launch gate actually ran.
        progress["status"] = "UNMEASURED_PHASE_WITNESS"
    elif any(event["name"] == "finder_settled" for event in progress["events"]):
        progress["status"] = "REACHED_FINDER_SETTLED"
    elif "timed out" in exit_status:
        progress["status"] = "CENSORED_AT_DEADLINE"
    else:
        progress["status"] = "STOPPED_BEFORE_FINDER"
    progress["last"] = progress["events"][-1]["name"] if progress["events"] else None
    progress["censored_at_s"] = elapsed if progress["status"] == "CENSORED_AT_DEADLINE" else None


def load_command(*args):
    return subprocess.run([str(LOADGATE), *args], capture_output=True, text=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, required=True, help="fresh emulator binary")
    parser.add_argument("--ata-image", type=Path, required=True, help="immutable source; wrapper clones it")
    parser.add_argument("--out", type=Path, required=True, help="new evidence directory")
    parser.add_argument("--profile", default="heavy-finder-v0227-vmon")
    parser.add_argument("--expected-vm", choices=("on", "off", "default-on"), required=True,
                        help="authored VM record, or absent record confirmed by live publication")
    parser.add_argument("--timeout", type=int, default=120)
    parser.add_argument("--label", required=True)
    parser.add_argument("--boot-wait", type=int, default=7200,
                        help="exclusive admission wait in seconds (default: 7200)")
    parser.add_argument("--env", action="append", default=[], metavar="KEY=VALUE")
    parser.add_argument("--sample-seconds", type=int, default=0,
                        help="one /usr/bin/sample window after shadow publication")
    parser.add_argument("--boot-phases", action="store_true",
                        help="arm one-shot guest semantic phases for censored progress")
    parser.add_argument("--dry-run", action="store_true", help="wrapper validation, no lease or boot")
    args = parser.parse_args()
    binary, ata = args.binary.resolve(), args.ata_image.resolve()
    if not binary.is_file() or not os.access(binary, os.X_OK):
        parser.error("--binary must name an executable built in this tree")
    if not ata.is_file():
        parser.error("--ata-image must name an existing source image")
    if args.timeout < 1 or args.timeout > 360:
        parser.error("--timeout must be 1..360 seconds")
    if args.boot_wait < 0:
        parser.error("--boot-wait must be nonnegative")
    if args.sample_seconds < 0 or args.sample_seconds > 30:
        parser.error("--sample-seconds must be 0..30")
    if any(not re.fullmatch(r"[A-Za-z_][A-Za-z_0-9]*=.*", value) for value in args.env):
        parser.error("each --env must be one KEY=VALUE")
    if any(value.startswith(("NS_M18_ATA_IMAGE=", "NS_M18_GUEST_VM_OFF=", "NS_TIME_SCALE=",
                             "NS_BOOT_PHASES="))
           for value in args.env):
        parser.error("ATA source, guest VM state, time scale and phase gate are runner-owned")
    vm_check = subprocess.run([sys.executable, str(VM_RECORD), str(ata), "--json"],
                              capture_output=True, text=True)
    try:
        vm_record = json.loads(vm_check.stdout)
    except json.JSONDecodeError:
        parser.error(f"guest VM record unreadable: {vm_check.stderr or vm_check.stdout}")
    valid_vm_exit = (vm_check.returncode == 0 or
                     (args.expected_vm == "default-on" and vm_check.returncode == 3))
    if not valid_vm_exit or not vm_record_matches(args.expected_vm, vm_record):
        parser.error(f"guest VM record does not attest {args.expected_vm}: {vm_record.get('verdict')}")
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    runner_log = out / "wrapper.log"
    command = [str(SLOT_BOOT), "--profile", args.profile, "--binary", str(binary),
               "--setenv", f"NS_M18_ATA_IMAGE={ata}", "--env", "NS_M18_GUEST_VM_OFF=0",
               "--clone-ata", "--exclusive", "--timeout", str(args.timeout),
               "--label", args.label,
               # #3741: a diagnostic boot, not a hands-on one; clipboard sharing off.
               "--test-boot"]
    for value in args.env:
        command += ["--setenv", value]
    if args.boot_phases:
        command += ["--setenv", "NS_BOOT_PHASES=1"]
    if args.dry_run:
        command = [str(SLOT_BOOT), f"--dry-run={out / 'dry-run'}", *command[1:]]
        command.remove("--exclusive")
        completed = subprocess.run(command, capture_output=True, text=True)
        runner_log.write_text(completed.stdout + completed.stderr)
        print(f"DRY-RUN={completed.returncode} LAUNCH={out / 'dry-run' / 'launch'}")
        return completed.returncode

    slots_root = Path(os.environ.get("NS_SLOTS_ROOT", "/tmp/ss-slots"))
    start = time.time()
    result = {"schema": 1, "status": "UNMEASURED", "arm": {
        "profile": args.profile, "ata_source": str(ata),
        "vm_state": ("guest-default-on-pending-publication" if args.expected_vm == "default-on"
                     else f"guest-authored-{args.expected_vm}"), "vm_record": vm_record,
        "timeout_s": args.timeout, "label": args.label, "binary": str(binary),
        "binary_sha256": sha256(binary), "env_overlays": args.env,
    }, "landmarks": {}, "observations": [], "sample": None,
       "phase_progress": {"armed": args.boot_phases, "status": "UNMEASURED_NOT_ARMED",
                          "events": [], "errors": []}}
    phases = {"seen": set(), "events": result["phase_progress"]["events"],
              "errors": result["phase_progress"]["errors"]} if args.boot_phases else None
    proc = None
    monitor = None
    admission_log = (out / "admission.log").open("w")
    admission = BootAdmission(f"ss-shortboot {args.label}", args.boot_wait, admission_log)
    old_handlers = {sig: signal.signal(sig, interrupted) for sig in (signal.SIGINT, signal.SIGTERM)}
    try:
        admission.acquire()
        result["admission"] = {"mode": "exclusive", "wait_s": args.boot_wait,
                               "helper_pid": admission.proc.pid}
        # Queue time is admission latency, not guest progress. Keep lease start
        # authentication and log-discovery elapsed times tied to the admitted arm.
        start = time.time()
        pre = load_command("sample", "--phase", "pre", "--log", str(out / "load.log"))
        result["load_pre_rc"] = pre.returncode
        with runner_log.open("w") as log:
            proc = subprocess.Popen(command, stdout=log, stderr=subprocess.STDOUT,
                                    **admission.launch_options())
            monitor = subprocess.Popen([str(LOADGATE), "monitor", "--log", str(out / "load.log"),
                                        "--interval", "5", "--duration", str(args.timeout + 30)],
                                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            offset = 0
            sampled = False
            while proc.poll() is None:
                identity = live_lease(slots_root, proc.pid, args.label, int(start))
                if identity:
                    lease, launch = identity
                    result["lease"] = {key: lease.get(key) for key in
                                       ("slot", "wrapper_pid", "emu_pid", "start", "rundir",
                                        "ata_clone_source", "ata_clone_path", "ata_clone_method")}
                    result["launch"] = {key: launch.get(key) for key in
                                        ("git_head", "git_dirty", "binary_build_id", "binary",
                                         "rom_md5", "ata_identity", "profile", "env_hash")}
                    offset, published = scan_log(Path(lease["rundir"]) / "boot.log", offset,
                                                 result["landmarks"], result["observations"],
                                                 time.time() - start, phases)
                    if published and args.sample_seconds and not sampled:
                        sampled = True
                        emu = lease.get("emu_pid", "")
                        # Re-read immediately: sampling a stale/reused PID could attach to
                        # another agent's process. Refuse unless this exact lease still owns it.
                        again = live_lease(slots_root, proc.pid, args.label, int(start))
                        lease_identity = ("slot", "wrapper_pid", "emu_pid", "start", "rundir", "binary")
                        if (proc.poll() is None and again and
                                all(again[0].get(key) == lease.get(key) for key in lease_identity)):
                            sample_path = out / "sample.txt"
                            sampled_run = subprocess.run(
                                ["/usr/bin/sample", emu, str(args.sample_seconds),
                                 "-file", str(sample_path)], capture_output=True, text=True)
                            result["sample"] = {"pid": int(emu), "rc": sampled_run.returncode,
                                                "path": str(sample_path)}
                        else:
                            result["sample"] = {"status": "REFUSED_NO_LIVE_LEASE"}
                time.sleep(0.25)
            result["wrapper_rc"] = proc.wait()
            monitor.terminate()
            monitor.wait(timeout=5)
            if result.get("lease"):
                rundir = Path(result["lease"]["rundir"])
                offset, _ = scan_log(rundir / "boot.log", offset, result["landmarks"],
                                     result["observations"], time.time() - start, phases)
                result["lease_final"] = record(slots_root / f"slot{result['lease']['slot']}" / "lease")
                result["run_directory"] = str(rundir)
                clone = result["lease"].get("ata_clone_path")
                valid = (result["launch"].get("binary") == str(binary)
                         and result["lease"].get("ata_clone_source") == str(ata)
                         and clone and Path(clone).is_file()
                         and result["lease_final"].get("wrapper_pid") == str(proc.pid)
                         and result["lease_final"].get("rundir") == str(rundir)
                         and result["lease_final"].get("exit_status") is not None)
                if args.expected_vm == "default-on" and "vm_shadow" not in result["landmarks"]:
                    valid = False
                    result["error"] = "guest-default VM-on unconfirmed: no VM-shadow publication"
                result["status"] = "RECORDED" if valid else "UNMEASURED"
                if valid and args.expected_vm == "default-on":
                    result["arm"]["vm_state"] = "guest-default-on-published"
        report = load_command("report", "--phase", "during", "--log", str(out / "load.log"))
        (out / "load-report.txt").write_text(report.stdout + report.stderr)
        result["load_report_rc"] = report.returncode
    except KeyboardInterrupt as error:
        result["error"] = f"controller interrupted: {error}"
    except Exception as error:
        result["error"] = repr(error)
    finally:
        # Repeated terminal signals must not skip the wrapper-owned bounded
        # drain and release admission while the run is still live.
        for sig in old_handlers:
            signal.signal(sig, signal.SIG_IGN)
        if proc is not None and proc.poll() is None:
            # The slot wrapper owns termination. Keep our boot lock until it exits;
            # never signal an unverified PID or free the lock under a live boot.
            proc.wait()
        if monitor is not None and monitor.poll() is None:
            monitor.terminate()
            monitor.wait()
        admission.release()
        admission_log.close()
        for sig, handler in old_handlers.items():
            signal.signal(sig, handler)
        result["elapsed_s"] = round(time.time() - start, 3)
        result["binary_sha256_end"] = sha256(binary)
        if result["binary_sha256_end"] != result["arm"]["binary_sha256"]:
            result["status"] = "UNMEASURED"
            result["error"] = "binary changed during the arm"
        unique = list(result["landmarks"].items())
        result["first_landmark"] = ({"name": unique[0][0], **unique[0][1]}
                                    if unique else None)
        result["last_landmark"] = ({"name": unique[-1][0], **unique[-1][1]}
                                   if unique else None)
        result["publication_observed_s"] = result["landmarks"].get("vm_shadow", {}).get("observed_s")
        dserr = current_run_dserr(result)
        result["guest_verdict"] = {
            "status": "BOMB" if dserr["status"] == "error" else "UNMEASURED_NO_SCREEN",
            "source": "UI_AUTH_AF0" if dserr["status"] == "error" else None,
            "dserr": dserr,
        }
        if args.boot_phases:
            finalize_phase_progress(result["phase_progress"], result["status"],
                                    result.get("lease_final", {}).get("exit_status", ""),
                                    result["elapsed_s"], dserr)
        (out / "shortboot.json").write_text(json.dumps(result, indent=2) + "\n")
    print(json.dumps({"status": result["status"], "run_directory": result.get("run_directory"),
                      "landmarks": list(result["landmarks"]), "error": result.get("error"),
                      "guest_verdict": result["guest_verdict"]["status"]},
                     sort_keys=True))
    return 0 if result["status"] == "RECORDED" else 3


if __name__ == "__main__":
    sys.exit(main())
