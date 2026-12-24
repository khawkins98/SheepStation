#!/usr/bin/env python3
"""Boot an installed Mac OS 9.2.2 disk on its own, the way a user would, and judge it (#2642).

`make e2e-installed-target SYSTEM=<disk>`. This is the second half of "install from the ISO
onto a target disk, then boot the installed disk": `make e2e-newworld-native-install` (or
SheepStation) produces the disk; this check boots it through the product launcher.

WHY a separate check. Agents kept improvising the second half with rigs copied from
evidence folders, which boot the disk on `heavy-ata-aim-addbus` -- a 9.2.1-era recipe with
no NK-window split and no product VM policy. On 9.2.2 that hangs (#2642) or boots into the
failed-VM state (#1897), and the result is VOID. ss-slot-boot.sh now refuses that pairing;
this runner is the supported replacement.

What it does, headless (no --gui; nothing here captures the host screen):
  1. Boots a private APFS clone of DISK, never DISK itself, with `sheep boot --system`, so
     the profile is the product one `sheep` selects from the disk's own ROM
     (newworld-native-product-v0228 for 9.2.2) with the default guest VM policy (#3451:
     guest-controlled on that 256 MiB exact-v02.28 Coherent profile, hybrid elsewhere).
  2. Waits for `[READY] desktop settled`, settles, quits a first-boot Mac OS Setup Assistant
     if one appears (as the install journey does), then takes one UIDUMP snapshot.
  3. After the live boot checks pass, requests authentic guest shutdown (SIGUSR1 to this
     run's own lease-matched emulator PID) to collect the `[UI-AUTH]` exit block for `$AF0`.

PASS needs every one of:
  - `[SYSV] osVersion=0x0922` and `[READY] desktop settled`;
  - receipts that agree with the published `[VM-STATE] policy=` (sse2e/vm_policy.py, #3451):
    guest-controlled needs `state=guest-controlled`, no decline and a VM-shadow publication
    (the disk asked for VM and the guest started it); hybrid needs `state=hybrid` and
    `[VM-STATE] decision=declined`. Pass --vm-off-disk for a disk saved with VM off, which
    inverts the last witness. Never `state=forced-zero`;
  - DSErrCode `$AF0` status `clean` from a complete exit block (ss-screen-verdict.py's own
    reader). Live samples alone never certify clean, so they yield UNMEASURED, not PASS;
  - the UIDUMP front window is not a modal alert (sse2e.modal_alert);
  - the requested guest Shut Down exited with code 0 (#2957; sse2e.shutdown_wait). A timeout
    or a non-zero exit is FAIL, a load-confounded timeout is UNMEASURED, and a request that
    could not be sent (no lease-matched emulator PID) is UNMEASURED, never PASS; a launcher
    that exited on its own before the request is FAIL;
  - (report-only, #2967) the deferred JIT flush wake receipt at READY is recorded as
    `flush_wake` and printed as `flush_wake=clean|unmeasured|ANOMALY(pending=...)`; a latch still
    pending at READY is a near miss, never a verdict change (sse2e/flush_wake.py);
  - (report-only, #2959) the Cuda/ADB tail near-miss witness is recorded as `adb_tail` in the
    JSON and printed as `adb_tail=clean|unmeasured|ANOMALY(...)` on the verdict line; it never
    changes the verdict (sse2e/adb_tail.py);
  - with `--system-alert enforce` (the default), no Notification Manager alert still queued
    at the shutdown request, no unexpected dialog came frontmost after READY ([APP]) and none
    is on screen in the health snapshot (sse2e.system_alert). `report` records that finding
    without scoring it. The Notification Manager source is `--nm-reader`: `queue` (default,
    #3175) arms NS_NM_QUEUE, which reads the queue at the request and leaves the JIT dispatch
    fast path LIVE; `trace` arms the older NS_NM_TRACE, which holds dispatch observer bit
    NM_TRACE and so runs the whole boot on the slow C dispatcher (`[JIT-FASTPATH] state=OFF`,
    about twice the host instructions). Use `trace` only when a notification that was
    installed and removed again matters; a `trace` run is never a timing baseline.
  - (report-only, #3175) the boot log's `[JIT-FASTPATH] when=exit` line is recorded as
    `bootLogReceipts.jitFastPathLine`, and a run whose fast path was OFF says so on stderr.

  - (#3011) a Shut Down timeout that carries the guest Software Update signature (Mac OS 9's
    scheduled check was running; sse2e/guest_software_update.py) is
    UNMEASURED(guest-software-update-running), never PASS; every other timeout stays FAIL.
    Default `--guest-su-schedule off`: the PRIVATE clone's schedule weekday mask is cleared
    before boot and the verdict line says `su_schedule=disabled-on-clone(sha=...)`.
    WHY (technical): this check is the product gate other agents and gates run all day, and
    the journey-g1 disk fires every Sunday from 18:41; a gate that is UNMEASURED one evening a
    week gets worked around. The schedule is a separate, tracked product issue (#3013), not
    what this gate certifies (boot, VM policy, $AF0, the requested Shut Down). WHY (plain): the
    check must say whether the Mac boots and shuts down, every day. What it hides: Mac OS 9's
    scheduled Software Update; `--guest-su-schedule as-installed` boots the disk byte-for-byte
    as the user has it (verdict `su_schedule=as-installed`). `guest_su=` is added whenever a
    Software Update process was seen. With --keep-work the retained clone keeps the edit.

Exit: 0 PASS, 1 FAIL, 3 UNMEASURED (a required reading could not be taken), 2 usage.
Whenever the boot was judged, the verdict line carries `shutdown=... dserr=...` (before
`adb_tail=` and `evidence=`), so the top-level word is never quoted without the two phases a
report must also quote (#2927). Early exits (launcher refused, no launch, native creator
refused) print no phase tokens.
What it does NOT establish: the install itself, Restart, or any application workload.

--keep-work DIR (opt-in, #2681): instead of deleting the booted clone, move it to
DIR/target.dsk and copy the run's HOME (the slot rundir) to DIR/home, so a later relaunch can
reuse the same disk and per-VM files. DIR must not exist. Without the flag nothing changes:
the clone is deleted and only boot.log/launch/prefs/verdict are copied to --artifacts.

Native NVRAM (#2681): by default (`--native-nvram on`) the check boots the way a new
SheepStation 9.2.2 Mac does, with a fresh private native NVRAM device. It re-runs itself under
the shared creator (`silicon-sheep --nvram-exec`, via sse2e.native_nvram), adds that run's
typed handoff, and then needs the engine's `OWNER admitted` line in the boot log and a valid
selected bank in the stopped Store; without them a healthy boot is UNMEASURED, not PASS.
`--native-nvram off` keeps the previous wire-off launch byte-for-byte.

Explicit --env K=V overlays and trailing `-- --nvram-* ...` still transport a caller-owned
native-wire fixture (`make e2e-nvram`). Then the caller creates its typed intent and holds the
bundle lease, and this runner adds no device or witness of its own.
"""
from __future__ import annotations

import argparse
import importlib.util
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time
import uuid
from pathlib import Path

from sse2e.harness_boot import TEST_BOOT_ARG, mark_test_boot  # noqa: E402,F401
from sse2e import (adb_tail, fast_path, flush_wake, modal_alert, native_nvram, newworld,
                   session, shutdown_wait, system_alert, vm_policy)
from sse2e.vnc import Vnc
from sse2e import guest_software_update as gsu

import run_newworld
import run_siliconsheep_install as installer

HERE = Path(__file__).resolve().parent
SHEEPSHAVER = HERE.parent
REPO = SHEEPSHAVER.parent
SHEEP = SHEEPSHAVER / "tools" / "sheep"
SCREEN_VERDICT = SHEEPSHAVER / "tools" / "ss-screen-verdict.py"

SYSV_922 = "[SYSV] osVersion=0x0922"
READY = "[READY] desktop settled"
VM_HYBRID = vm_policy.STATE_PREFIX + vm_policy.HYBRID
VM_DECLINED = vm_policy.DECLINED
VM_FORCED_ZERO = vm_policy.STATE_PREFIX + "forced-zero"
# A complete hybrid policy receipt (#3451), for callers and tests that build a hybrid log.
VM_POLICY_HYBRID = (vm_policy.POLICY_PREFIX + "hybrid source=" + vm_policy.PIN_HYBRID_ASSIGNMENT
                    + " (#1897, #3451)")
# shutdown record outcome when the launcher exited before the Shut Down request was sent.
EXITED_UNPROMPTED = "exited-before-request"
# Same, but the slot wrapper's own --timeout (rc 124) ended the run: the harness cap, not the
# emulator stopping on its own (#2958 review of #2962).
WRAPPER_TIMEOUT = "wrapper-timeout-before-request"
WRAPPER_TIMEOUT_RC = 124


def _unprompted_exit(code: int | None) -> dict:
    """Shutdown record for a launcher that ended before the request was sent. rc 124 is the
    slot wrapper's own --timeout, which is labelled as such rather than as the emulator
    exiting by itself. ``code`` None = the launcher had not reported a status yet."""
    outcome = WRAPPER_TIMEOUT if code == WRAPPER_TIMEOUT_RC else EXITED_UNPROMPTED
    return {"schema": "unprompted-exit/1", "outcome": outcome, "exitCode": code}


def _screen_verdict():
    spec = importlib.util.spec_from_file_location("ss_screen_verdict", SCREEN_VERDICT)
    module = importlib.util.module_from_spec(spec)
    assert spec.loader is not None
    spec.loader.exec_module(module)
    return module


def vm_policy_failures(log_text: str, *, require_decline: bool = True) -> list[str]:
    """The product VM-policy FAIL reasons for one boot log (shared with the native install
    runner's target boot, #2642). Empty means the receipts agree with the published policy.

    #3451: the product default is guest-controlled on exact v02.28 / Coherent / 256 MiB, so
    either policy is accepted, each only with its own witness. ``require_decline`` keeps its
    name for callers; it means "the disk asks for VM": hybrid must decline and
    guest-controlled must start VM. False (--vm-off-disk) inverts both.
    """
    fail = vm_policy.policy_failures(log_text, disk_asks_for_vm=require_decline)
    if require_decline:
        fail = [f"{r} (use --vm-off-disk if the disk saved VM off)" if "disk asks for VM" in r
                else r for r in fail]
    return fail


def product_boot_command(disk: Path, profile: str, label: str, timeout: int,
                         ui_dir: Path, *, nm_trace: bool = False,
                         nm_queue: bool = False, sheepssl_off: bool = True) -> list[str]:
    """The one product boot command both this check and the native install runner use.

    ``nm_queue`` / ``nm_trace`` add the read-only Notification Manager reader the system-alert
    judge reads (sse2e/system_alert.py); the native install runner asks for neither. Only
    ``nm_trace`` arms a dispatch observer (and so turns the JIT fast path off). ``sheepssl_off``
    pins ``NS_SHEEPSSL=0`` by default so diagnostic target/NVRAM/installer boots do not bring
    up the bridge (#3757)."""
    command = [str(SHEEP), "boot", "--system", str(disk), "--profile", profile, "--label", label,
               "--timeout", str(timeout),
               "--env", "NS_UI_AUTH=1", "--env", f"NS_UI_DUMP_DIR={ui_dir}",
               "--env", "NS_UI_FOREGROUND_SNAPSHOT=1", "--env", "NS_INPUT_LOCKOUT=1"]
    if sheepssl_off:
        command += ["--env", "NS_SHEEPSSL=0"]
    if nm_queue:
        command += ["--env", system_alert.NM_QUEUE_ENV]
    if nm_trace:
        command += ["--env", system_alert.NM_TRACE_ENV]
    return command


def shutdown_finding(record: dict | None,
                     software_update: "gsu.Excuse | None" = None) -> tuple[str, str] | None:
    """Score the requested guest Shut Down phase: None when it exited cleanly, else
    ("FAIL"|"UNMEASURED", reason). `record` is shutdown_wait.WaitResult.to_dict(), or None
    when the request was never sent.

    WHY (#2957): this check scores Shut Down as a separate phase. Until 2026-11-13 the wait's
    result was only stored in the JSON, so a guest wedged in its Shut Down dialog and
    force-quit by the host printed `INSTALLED-TARGET-CHECK: PASS` and was quoted as a healthy
    boot. A clean phase is the emulator process exiting with code 0 after the request.

    Limits, so a later edit does not widen them:
    * Not attempted (record None) is UNMEASURED, not FAIL: the launcher was still running but
      no lease-matched emulator PID could be read, so we cannot tell what the guest would do.
      A launcher that had already exited before the request (outcome EXITED_UNPROMPTED) is
      FAIL: the machine stopped without being asked, whatever its exit code.
    * A timeout the wait itself classified UNMEASURED (in-band progress at the cap on a loaded
      host, shutdown_wait.classify_expiry) stays UNMEASURED; every other timeout is FAIL.
    * Exit code 0 is the whole test. This does not re-read the POWERDOWN receipt the way
      drive.clean_shutdown does: that would change what the phase measures, which #2957 left
      out of scope. A launcher that exits 0 without an authentic POWERDOWN still scores clean.
    """
    if record is None:
        return "UNMEASURED", ("shutdown not attempted (launcher running but no lease-matched "
                              "emulator PID)")
    if record.get("outcome") == WRAPPER_TIMEOUT:
        return "FAIL", ("shutdown FAIL: the slot wrapper's own --timeout (rc=124) fired before "
                        "the Shut Down request; the guest never reached it inside the cap")
    if record.get("outcome") == EXITED_UNPROMPTED:
        return "FAIL", (f"shutdown FAIL: emulator exited on its own (rc={record.get('exitCode')}) "
                        "before the Shut Down request")
    if record.get("outcome") == "exited":
        code = record.get("exitCode")
        if code == 0:
            return None
        return "FAIL", f"shutdown FAIL: emulator exited rc={code} after the request"
    if software_update is not None and software_update.granted and record.get("outcome") == "timeout":
        # #3011/#3012: the shared predicate (gsu.stall_excuse) granted the excuse: a timeout
        # with no crash, $AF0 clear and the Software Update signature, judged on the log read
        # at the timeout. Never a PASS; anything else stays FAIL below.
        return "UNMEASURED", f"shutdown {gsu.OUTCOME} ({software_update.reason})"
    reason = record.get("reason") or "no reason recorded"
    elapsed = record.get("elapsedS")
    after = f" after {elapsed} s" if elapsed is not None else ""
    if record.get("verdict") == "UNMEASURED":
        return "UNMEASURED", f"shutdown UNMEASURED: timeout{after} ({reason})"
    return "FAIL", f"shutdown FAIL: timeout{after} ({reason})"


def phase_summary(result: dict) -> str:
    """`shutdown=... dserr=...` for the verdict line, or "" when the boot was never judged.

    Printed whatever the verdict, so the line a reader quotes carries both phases (#2927)."""
    if "dserr" not in result:
        return ""
    record = result.get("shutdown")
    if record is None:
        shut = "not-attempted"
    elif record.get("outcome") == WRAPPER_TIMEOUT:
        shut = "FAIL(wrapper-timeout-before-request rc=124)"
    elif record.get("outcome") == EXITED_UNPROMPTED:
        shut = f"FAIL(exited-before-request rc={record.get('exitCode')})"
    elif record.get("outcome") == "exited":
        shut = "exited" if record.get("exitCode") == 0 else f"FAIL(rc={record.get('exitCode')})"
    elif (result.get("guest_su_excuse") or {}).get("granted"):
        shut = "UNMEASURED(guest-software-update-running)"
    else:
        shut = f"{'UNMEASURED' if record.get('verdict') == 'UNMEASURED' else 'FAIL'}(timeout)"
    dserr = result.get("dserr") or {}
    status = dserr.get("status") or "unread"
    if status == "error":
        status = f"error({dserr.get('code')})"
    tokens = f"shutdown={shut} dserr={status}"
    seen = result.get("guest_su")
    if seen and (seen.get("engine_before_request") or seen.get("engine_after_request")
                 or seen.get("scheduler_seen") or seen.get("ui_before_request")):
        tokens += " " + gsu.Report(**{k: v for k, v in seen.items() if k != "signature"}).token()
    if result.get("su_schedule_edit") is not None:
        tokens += " " + gsu.summary_token(result["su_schedule_edit"])
    elif result.get("guest_su_schedule") == "as-installed":
        tokens += " " + gsu.summary_token(None)
    return tokens


def judge(log_text: str, *, dserr: dict, modal: dict | None,
          require_decline: bool = True,
          alert: "system_alert.AlertReport | None" = None,
          alert_mode: str = system_alert.DEFAULT_MODE,
          require_dserr_clean: bool = True,
          score_shutdown: bool = False,
          shutdown: dict | None = None,
          software_update: "gsu.Excuse | None" = None) -> tuple[str, list[str]]:
    """Pure verdict: ("PASS"|"FAIL"|"UNMEASURED", reasons). FAIL outranks UNMEASURED.

    ``score_shutdown`` (this check's own main) adds the Shut Down phase via
    shutdown_finding(``shutdown``). It defaults off because run_nvram.py reuses this judge
    after shutting the guest down with its own driver, which already fails on a bad exit.
    """
    fail: list[str] = []
    unmeasured: list[str] = []
    for marker in (SYSV_922, READY):
        if marker not in log_text:
            fail.append(f"missing {marker}")
    fail.extend(vm_policy_failures(log_text, require_decline=require_decline))
    status = dserr.get("status")
    if status == "error":
        fail.append(f"$AF0 error code {dserr.get('code')}")
    elif require_dserr_clean and status != "clean":
        unmeasured.append(f"$AF0 {status or 'unread'} (needs a complete [UI-AUTH] exit block)")
    if modal is None:
        unmeasured.append("no UIDUMP snapshot")
    elif modal.get("awaiting_input"):
        fail.append(f"modal alert on screen: {modal.get('title')!r} {modal.get('text')!r}")
    if alert is not None:
        forced = system_alert.scored(alert, alert_mode)
        if forced == "FAIL":
            fail.append(f"system alert: {alert.reason}")
        elif forced == "UNMEASURED":
            unmeasured.append(f"system-alert witness: {alert.reason}")
    if score_shutdown:
        finding = shutdown_finding(shutdown, software_update)
        if finding is not None:
            (fail if finding[0] == "FAIL" else unmeasured).append(finding[1])
    if fail:
        return "FAIL", fail + unmeasured
    if unmeasured:
        return "UNMEASURED", unmeasured
    return "PASS", []


def live_boot_verdict(text: str, *, ready: bool, result: dict, modal: dict | None,
                      health_snapshot, dserr: dict, args, native) -> tuple[str, list[str]]:
    # AF0-LIVE can reject a known guest error. The clean AF0 exit block and the NM queue
    # at the request can only be scored after shutdown, so their absence does not block it.
    alert = None
    if args.system_alert == "enforce":
        alert = system_alert.combine(system_alert.scan_log(text),
                                     system_alert.scan_snapshot(health_snapshot))
    if modal and modal.get("reason", "").startswith("snapshot-timeout:"):
        modal = None
    verdict, reasons = judge(text, dserr=dserr, modal=modal,
                             require_decline=not args.vm_off_disk, alert=alert,
                             alert_mode=args.system_alert, require_dserr_clean=False)
    if not ready and READY in text:
        return "FAIL", [f"did not reach {READY} within the readiness wait", *reasons]
    if verdict == "PASS" and result.get("assistant_error"):
        return "UNMEASURED", [f"Setup Assistant handoff: {result['assistant_error']}"]
    if verdict == "PASS" and native is not None:
        witness = native_nvram.witness(text, native.mode)
        if not witness["ok"]:
            return "UNMEASURED", [witness["reason"]]
    return verdict, reasons


def lease_emulator_pid(boot_log: Path) -> int | None:
    """This run's emulator PID, only when the slot lease's rundir= is this boot.log's dir."""
    lease = boot_log.parent.parent.parent / "lease"
    fields = newworld.key_value_file(lease) if lease.exists() else {}
    try:
        same = Path(fields.get("rundir", "")).resolve() == boot_log.parent.resolve()
    except OSError:
        same = False
    pid = fields.get("emu_pid", "")
    if same and "end" not in fields and pid.isascii() and pid.isdecimal() and int(pid) > 1:
        return int(pid)
    return None


def stop_owned_launcher(proc: subprocess.Popen) -> str:
    """TERM the child so the slot wrapper can release its own lease and flush diagnostics."""
    try:
        proc.terminate()
        return f"owned launcher stopped (rc={proc.wait(timeout=60)})"
    except (OSError, subprocess.TimeoutExpired) as exc:
        return f"owned launcher teardown: {exc}"


def vnc_port(boot_log: Path) -> int:
    for line in (boot_log.parent / "prefs").read_text(errors="replace").splitlines():
        if line.startswith("vncport "):
            return int(line.split()[1])
    raise RuntimeError("slot prefs name no VNC port")


def selected_profile(disk: Path) -> str | None:
    """The profile `sheep boot --system` itself selects for `disk`, from its own ROM.

    `sheep` refuses --env on an ordinary media boot without an explicit --profile, and the
    check needs NS_UI_AUTH/NS_UI_DUMP_DIR. Asking sheep (dry run, nothing launched) and then
    naming its answer keeps the selection sheep's, not a second copy of its table here.
    """
    # The ordinary-media query owns its engine and refuses NS_SLOT_BINARY. The
    # explicit-profile launch still inherits the caller's pin; remove it only
    # from this discovery child. Other authority selectors must still refuse.
    query_env = os.environ.copy()
    removed_engine_pin = query_env.pop("NS_SLOT_BINARY", None)
    command = [str(SHEEP), "boot", "--system", str(disk), "--dry-run"]
    proc = subprocess.run(command, cwd=REPO, capture_output=True, text=True, env=query_env)
    matches = re.findall(r"^sheep boot — profile (\S+)", proc.stdout + proc.stderr, re.M)
    if proc.returncode == 0 and len(matches) == 1:
        return matches[0]
    # Return None so callers retain their existing clone-cleanup paths. A query
    # refusal is not evidence of bad media; retain its actual reason in stage.log.
    try:
        print("PROFILE-DISCOVERY: " + json.dumps({
            "command": command, "cwd": str(REPO), "returncode": proc.returncode,
            "stdout": proc.stdout, "stderr": proc.stderr,
            "query_removed_engine_pin": removed_engine_pin,
        }), file=sys.stderr)
    except OSError:
        # Evidence I/O cannot turn refusal into an exception before clone cleanup.
        pass
    return None


FULL_COPY_HEADROOM = 8 << 30


class CloneRefused(RuntimeError):
    """The full-copy fallback would leave less than FULL_COPY_HEADROOM free."""


def clone_disk(source: Path, dest: Path) -> None:
    """APFS clone (cp -c) so the caller's disk is never booted writable; else a full copy.

    The full copy is kept for non-APFS hosts (other callers rely on it), but bounded (#3012
    review): it refuses unless the destination volume keeps image size + 8 GiB free, because
    full copies filled the shared disk twice in one week; and a failed copy is removed. The
    caller's work directory is removed by its own finally/early-return paths.
    """
    if subprocess.run(["cp", "-c", str(source), str(dest)], capture_output=True).returncode == 0:
        return
    dest.unlink(missing_ok=True)
    free = shutil.disk_usage(dest.parent).free
    need = source.stat().st_size + FULL_COPY_HEADROOM
    if free < need:
        raise CloneRefused(f"no APFS clone possible and a full copy needs {need >> 30} GiB free "
                           f"(image + 8 GiB) on {dest.parent}; {free >> 30} GiB free")
    try:
        shutil.copyfile(source, dest)
    except BaseException:
        dest.unlink(missing_ok=True)
        raise


def retain_work(work: Path, clone: Path, rundir: Path | None, keep: Path | None) -> dict | None:
    """Dispose of the run's scratch: delete it (default) or retain it under `keep` (#2681).

    Retention exists so an acceptance test can relaunch the SAME guest: the clone carries
    every guest disk write, and the rundir is the emulator's HOME (ss-slot-boot.sh exports
    HOME=$RUNDIR; this runner never overrides it), which is where per-VM host files land --
    the legacy XPRAM file `.sheepshaver_nvram`, and an `nvram-state/` bundle only if a caller
    passes `sheep`'s explicit --nvram-store-dir handoff (this runner passes none). This only
    moves and copies files the run produced; it creates, seeds or edits no guest state.

    The clone is MOVED (it is ours, in `work`). The rundir is COPIED, not moved: it belongs to
    the slot machinery, whose lease records it, and the slot recycles it on its own schedule.
    Does not establish that a relaunch will accept the retained files.
    """
    if keep is None:
        shutil.rmtree(work, ignore_errors=True)
        return None
    keep.mkdir(parents=True)  # must-not-exist was checked before boot; a race fails loudly
    kept: dict[str, str] = {}
    if clone.exists():
        shutil.move(str(clone), str(keep / "target.dsk"))  # cross-volume falls back to a copy
        kept["clone"] = str(keep / "target.dsk")
    if rundir is not None and rundir.is_dir():
        shutil.copytree(rundir, keep / "home", symlinks=True)
        kept["home"] = str(keep / "home")
    shutil.rmtree(work, ignore_errors=True)
    (keep / "kept-work.json").write_text(json.dumps(kept, indent=2) + "\n")
    print(f"INSTALLED-TARGET-KEEP: clone={kept.get('clone', 'none')} "
          f"home={kept.get('home', 'none')}", flush=True)
    return kept


def launch_overlays(values: list[str], trailing: list[str]) -> tuple[list[str], tuple[int, ...]]:
    """Transport explicit caller inputs; the launcher/engine still admit native ownership."""
    seen: set[str] = set()
    for value in values:
        key, sep, _ = value.partition("=")
        if not sep or not key or key == "HOME" or key in seen:
            raise argparse.ArgumentTypeError("--env needs a unique KEY=VALUE; HOME is runner-owned")
        seen.add(key)
    indices = [i for i, token in enumerate(trailing) if token == "--nvram-transition-fd"]
    if not indices:
        return values, ()
    i = indices[0]
    if len(indices) != 1 or i + 1 == len(trailing) or not trailing[i + 1].isdigit():
        raise argparse.ArgumentTypeError("one explicit --nvram-transition-fd needs a numeric FD>=64")
    fd = int(trailing[i + 1])
    if not 64 <= fd <= 2147483647:
        raise argparse.ArgumentTypeError("--nvram-transition-fd needs a dedicated FD>=64")
    # #84: parent runner keeps FD_CLOEXEC set; only explicit pass_fds= forwards it.
    try:
        os.set_inheritable(fd, False)
    except OSError:
        pass
    # pass_fds alone does not attest the lease: sheep and LaunchOwner verify it.
    # No environment value may cause an unrelated descriptor to be inherited.
    return values, (fd,)


def main(argv: list[str] | None = None, *, observer=None) -> int:
    argv = list(sys.argv[1:] if argv is None else argv)
    trailing: list[str] = []
    if "--" in argv:
        separator = argv.index("--")
        argv, trailing = argv[:separator], argv[separator + 1:]
    ap = argparse.ArgumentParser(description=__doc__.split("\n", 1)[0])
    ap.add_argument("--system", type=Path, required=True, help="installed 9.2.2 disk image")
    ap.add_argument("--artifacts", type=Path, help="evidence directory (default: a new tmp dir)")
    ap.add_argument("--boot-timeout", type=int, default=300,
                    help="slot wrapper timeout, seconds (default 300, inside the 6-min cap)")
    ap.add_argument("--launch-timeout", type=float, default=900.0,
                    help="seconds to wait for the slot launch, including host-lease queueing")
    ap.add_argument("--ready-timeout", type=float, default=180.0)
    ap.add_argument("--settle", type=float, default=10.0,
                    help="seconds after READY before the UIDUMP snapshot, so a late alert shows")
    ap.add_argument("--assistant-wait", type=float, default=45.0,
                    help="seconds to wait for a first-boot Setup Assistant to appear before quitting it")
    ap.add_argument("--shutdown-timeout", type=float, default=90.0)
    ap.add_argument("--vm-off-disk", action="store_true",
                    help="the disk saved VM off: expect no decline (hybrid) and no VM start "
                         "(guest-controlled)")
    ap.add_argument("--keep-work", type=Path, metavar="DIR",
                    help="retain the booted clone (DIR/target.dsk) and a copy of the run's HOME "
                         "(DIR/home) instead of deleting them; DIR must not exist (#2681)")
    ap.add_argument("--env", action="append", default=[], metavar="K=V",
                    help="explicit emulator environment overlay (repeatable; HOME is owned)")
    native_nvram.add_argument(ap)
    system_alert.add_argument(ap)
    system_alert.add_reader_argument(ap)
    ap.add_argument("--guest-su-schedule", choices=("off", "as-installed"), default="off",
                    help="#3011: 'off' (default) clears the clone's scheduled Software Update "
                         "before boot; 'as-installed' boots the clone unedited")
    args = ap.parse_args(argv)
    try:
        overlays, pass_fds = launch_overlays(args.env, trailing)
    except argparse.ArgumentTypeError as exc:
        ap.error(str(exc))
    if not args.system.is_file():
        print(f"ERROR: --system {args.system} is not a file", file=sys.stderr)
        return 2
    keep = args.keep_work.resolve() if args.keep_work else None
    if keep is not None and (keep.exists() or keep.is_symlink()):
        # Refuse before booting: merging into an old directory would mix two runs' files.
        print(f"ERROR: --keep-work {keep} already exists", file=sys.stderr)
        return 2

    artifacts = (args.artifacts or Path(tempfile.mkdtemp(prefix="installed-target-check-"))).resolve()
    artifacts.mkdir(parents=True, exist_ok=True)
    # A caller-owned handoff (make e2e-nvram's health stage) keeps its exact old contract.
    native: native_nvram.LaunchInputs | None = None
    if not native_nvram.caller_owned(trailing):
        try:
            if args.native_nvram == "on" and not native_nvram.wrapped():
                # Re-run under the shared creator with the artifacts pinned, so the device
                # bundle and this run's evidence share one directory.
                rerun = [*argv, "--artifacts", str(artifacts)]
                if trailing:
                    rerun += ["--", *trailing]
                code = native_nvram.wrap(rerun, Path(__file__).resolve(), artifacts / "native-nvram")
                if native_nvram.refused(code):
                    print("INSTALLED-TARGET-CHECK: UNMEASURED native NVRAM creator refused "
                          f"evidence={artifacts}", flush=True)
                    return 3
                return code
            native = native_nvram.launch_inputs(args.native_nvram)
            combined_env = list(args.env)
            for item in native.env:
                if item not in combined_env:
                    combined_env.append(item)
            overlays, pass_fds = launch_overlays(combined_env,
                                                 [*trailing, *native.trailing])
            trailing = [*trailing, *native.trailing]
        except (native_nvram.Unavailable, argparse.ArgumentTypeError) as exc:
            print(f"INSTALLED-TARGET-CHECK: UNMEASURED {exc} evidence={artifacts}", flush=True)
            return 3
    else:
        overlays, pass_fds = launch_overlays(list(args.env), trailing)
    work = Path(tempfile.mkdtemp(prefix="installed-target-work-"))
    clone = work / "target.dsk"
    ui = artifacts / "ui"
    ui.mkdir(exist_ok=True)
    try:
        clone_disk(args.system.resolve(), clone)
    except BaseException as exc:
        shutil.rmtree(work, ignore_errors=True)
        if isinstance(exc, CloneRefused):
            print(f"INSTALLED-TARGET-CHECK: UNMEASURED {exc} evidence={artifacts}", flush=True)
            return 3
        raise
    su_edit = None
    if args.guest_su_schedule == "off":
        try:
            su_edit = gsu.apply_off(clone, source=args.system.resolve())
        except gsu.ScheduleError as exc:
            print(f"INSTALLED-TARGET-CHECK: UNMEASURED --guest-su-schedule off: {exc}", flush=True)
            shutil.rmtree(work, ignore_errors=True)
            return 3
    label = f"installed-target-check-{uuid.uuid4().hex[:8]}"
    # #2851 New Classic census (see run_appleworks_smoke.py): an explicitly named
    # profile replaces sheep's own selection; unset leaves the product selection unchanged.
    profile = os.environ.get("NS_E2E_CENSUS_PROFILE") or selected_profile(clone)
    if profile is None:
        shutil.rmtree(work, ignore_errors=True)  # nothing booted, so nothing worth keeping
        try:
            print("ERROR: `sheep boot --system` profile discovery refused or failed; see PROFILE-DISCOVERY diagnostic",
                  file=sys.stderr)
        except OSError:
            pass  # A broken diagnostic sink must preserve the refusal status too.
        return 2
    nm_env = system_alert.reader_env(args.system_alert, args.nm_reader)
    command = product_boot_command(clone, profile, label, args.boot_timeout, ui,
                                   nm_trace=system_alert.NM_TRACE_ENV in nm_env,
                                   nm_queue=system_alert.NM_QUEUE_ENV in nm_env)
    console_env: dict[str, str] = {}
    session.apply_console_transport_env(console_env)
    for k, v in console_env.items():
        command += ["--env", f"{k}={v}"]
    for overlay in overlays:
        command += ["--env", overlay]
    if trailing:
        command += ["--", "--", *trailing]
    command = mark_test_boot(command)
    print("running:", " ".join(command), flush=True)
    launch_start = int(time.time())
    launcher = observer.launch if observer else subprocess.Popen
    result: dict[str, object] = {"system": str(args.system), "clone": str(clone),
                                 "profile": profile,
                                 "label": label, "command": command,
                                 "guest_su_schedule": args.guest_su_schedule}
    if su_edit is not None:
        result["su_schedule_edit"] = su_edit
    modal: dict | None = None
    log_at_timeout: str | None = None
    health_snapshot = None
    boot_log: Path | None = None
    guard = None
    proc = None
    teardown_started = False
    try:
        proc = launcher(command, cwd=REPO, stdout=subprocess.PIPE,
                        stderr=subprocess.STDOUT, text=True, bufsize=1, pass_fds=pass_fds)
        reader = run_newworld.OutputReader(proc)
        # The wrapper queues behind another agent's machine-wide lease before it launches;
        # that wait is host contention, not a guest verdict, so it is bounded generously and
        # a launch that never starts is UNMEASURED. A launcher that EXITED without a boot
        # log refused the configuration, which is a FAIL.
        if observer:
            guard = observer.bind(proc, label, launch_start, timeout=args.launch_timeout)
            boot_log = guard.identity.run_dir / "boot.log"
        else:
            boot_log = run_newworld.wait_for_launch(reader, proc, args.launch_timeout)
        if boot_log is None:
            if proc.poll() is not None:
                result.update(verdict="FAIL",
                              reasons=[f"launcher refused (rc={proc.returncode}); see its output"])
                return _finish(result, artifacts, None, 1)
            stopped = run_newworld.stop_unbound_relay(proc, reader)
            teardown_started = True
            result.update(verdict="UNMEASURED",
                          reasons=[f"no launch within {args.launch_timeout:.0f}s ({stopped})"])
            return _finish(result, artifacts, None, 3)
        result["boot_log"] = str(boot_log)
        _, ready = run_newworld.wait_for_text(boot_log, READY, args.ready_timeout, proc, guard=guard)
        if ready is not None and proc.poll() is None:
            time.sleep(args.settle)
            # A fresh 9.2.2 install launches the Mac OS Setup Assistant at first boot. It owns
            # the foreground, so the Power-key request below would be starved of its Shut Down
            # dialog and $AF0's exit block would never print. Quit it the way the install
            # journey does (#2642 proof run hit exactly this); absent Assistant is not an error.
            try:
                legacy = vnc_port(boot_log) if session.resolve_console_transport() == "vnc" else None
                vnc = session.open_console_for_log(
                    boot_log,
                    expected_peer_pid=guard.identity.emulator_pid if guard else None,
                    legacy_port=legacy,
                    vnc_factory=Vnc,
                    wait_for_vnc=False,
                )
                if guard:
                    from sse2e.nvram_lane import GuardedVnc
                    vnc = GuardedVnc(vnc, guard)
                try:
                    installer.quit_first_boot_assistant(
                        vnc, ui, proc, boot_log, appearance_timeout=args.assistant_wait,
                        required=False)
                finally:
                    # One connection per run: stop vncdotool's non-daemon reactor thread here,
                    # or it keeps the process alive after the verdict is printed.
                    vnc.close(shutdown_reactor=True)
            except Exception as exc:  # an unauthenticated handoff blocks the shutdown request
                result["assistant_error"] = repr(exc)
            try:
                modal = modal_alert.detect_live(ui, timeout=10.0).__dict__
                from sse2e import uidump
                snap = (guard.action(lambda: uidump.snapshot(ui, timeout=10.0)) if guard
                        else uidump.snapshot(ui, timeout=10.0))
                health_snapshot = snap
                (artifacts / "health.uidump.json").write_text(json.dumps(snap.raw, indent=2)+"\n")
                if guard:
                    result["native_service"] = snap.raw.get("nvramService")
                    result["hiliteRGB"] = snap.hilite_rgb
            except Exception as exc:  # a missing snapshot is UNMEASURED, judged below
                result["uidump_error"] = repr(exc)
        read_dserr = _screen_verdict().dserr_from_log
        live_text = boot_log.read_text(errors="replace") if boot_log.exists() else ""
        live_verdict, live_reasons = live_boot_verdict(
            live_text, ready=ready is not None, result=result, modal=modal,
            health_snapshot=health_snapshot, dserr=read_dserr(live_text), args=args,
            native=native)
        result["preShutdown"] = {"verdict": live_verdict, "reasons": live_reasons}
        early = proc.poll()
        if early is not None:
            # The launcher ended before we asked the guest to shut down: an unprompted exit
            # (crash, wrapper timeout), not an unasked question. Recorded so it scores FAIL.
            result["shutdown"] = _unprompted_exit(early)
        pid = lease_emulator_pid(boot_log) if early is None and live_verdict == "PASS" else None
        if pid is not None:
            tail = shutdown_wait.LogTail(boot_log)
            if guard:
                guard.verify()
            try:
                os.kill(pid, signal.SIGUSR1)
            except ProcessLookupError:
                # The emulator exited between the liveness poll and the request (#2958): that is
                # an unprompted exit, and the verdict line must still print.
                try:
                    code = proc.wait(timeout=30)
                except subprocess.TimeoutExpired:
                    code = None
                result["shutdown"] = _unprompted_exit(code)
            else:
                waited = shutdown_wait.wait_for_shutdown(
                    poll=shutdown_wait.popen_poll(proc), read_log=tail.read,
                    policy=shutdown_wait.WaitPolicy.for_base(args.shutdown_timeout))
                result["shutdown"] = waited.to_dict()
                # #3012: the Software Update excuse is judged on the log as it stood AT the
                # timeout, before terminate() adds our own [HOST-QUIT] teardown lines.
                if result["shutdown"].get("outcome") == "timeout":
                    log_at_timeout = boot_log.read_text(errors="replace")
        if proc.poll() is None:
            teardown_started = True
            result["teardown"] = stop_owned_launcher(proc)
        reader.thread.join(timeout=5.0)
        text = boot_log.read_text(errors="replace") if boot_log.exists() else ""
        dserr = read_dserr(text)
        # A dialog left up after READY (the AppleTalk Notification Manager alert floats and has
        # no button, so modal_alert's "awaiting input" misses it): sse2e/system_alert.py.
        alert = None
        if args.system_alert != "off":
            alert = system_alert.combine(system_alert.scan_nm_for(args.nm_reader, text),
                                         system_alert.scan_log(text),
                                         system_alert.scan_snapshot(health_snapshot))
            result["system_alert"] = dict(alert.to_dict(), mode=args.system_alert,
                                          reader=args.nm_reader)
            print(f"SYSTEM-ALERT ({args.system_alert}, {args.nm_reader}): {alert.status}: "
                  f"{alert.reason}", flush=True)
        result["bootLogReceipts"] = fast_path.receipts(text, runner="installed-target")
        su_report = gsu.scan(text)
        result["guest_su"] = su_report.to_dict()
        record = result.get("shutdown") or {}
        su_excuse = gsu.stall_excuse(
            log_at_timeout if log_at_timeout is not None else text,
            timed_out=record.get("outcome") == "timeout", exit_code=record.get("exitCode"),
            dserr_status=(dserr or {}).get("status"))
        result["guest_su_excuse"] = {"granted": su_excuse.granted, "reason": su_excuse.reason}
        if early is None and live_verdict != "PASS":
            # Teardown can flush diagnostics of its own. Preserve the verdict that
            # prevented the request, without scoring the skipped shutdown as a timeout.
            verdict, reasons = live_verdict, live_reasons
        else:
            verdict, reasons = judge(text, dserr=dserr, modal=modal,
                                     require_decline=not args.vm_off_disk,
                                     alert=alert, alert_mode=args.system_alert,
                                     score_shutdown=True, shutdown=result.get("shutdown"),
                                     software_update=su_excuse)
        if native is not None:
            verdict, reasons = native_verdict(native, text, verdict, reasons, result)
        # #2959 near-miss witness: recorded and printed, never scored (sse2e/adb_tail.py).
        result["adb_tail"] = adb_tail.read(text)
        # #2967 wake receipt at READY: recorded and printed, never scored (sse2e/flush_wake.py).
        result["flush_wake"] = flush_wake.read(text)
        result.update(verdict=verdict, reasons=reasons, dserr=dserr, modal=modal,
                      vm_state=[l for l in text.splitlines() if l.startswith("[VM-STATE] state=")
                                or l.startswith("[VM-STATE] decision=")
                                or l.startswith(vm_policy.POLICY_PREFIX)][:4],
                      vm=vm_policy.read(text).to_dict())
        return _finish(result, artifacts, boot_log, {"PASS": 0, "FAIL": 1}.get(verdict, 3))
    except Exception as exc:
        result.setdefault("verdict", "FAIL")
        result.setdefault("reasons", [str(exc)])
        if proc is not None and proc.poll() is None and not teardown_started:
            teardown_started = True
            result["teardown"] = stop_owned_launcher(proc)
        try:
            _finish(result, artifacts, boot_log, 1)
        except OSError as evidence_error:
            print(f"WARNING: could not retain installed-target evidence: {evidence_error}",
                  file=sys.stderr, flush=True)
        raise
    finally:
        if proc is not None and proc.poll() is None and not teardown_started:
            stop_owned_launcher(proc)
        if proc is not None and proc.poll() is None:
            print(f"WARNING: launcher still running; private clone retained at {work}",
                  file=sys.stderr, flush=True)
        else:
            retain_work(work, clone, boot_log.parent if boot_log is not None else None, keep)


def native_verdict(native: native_nvram.LaunchInputs, text: str, verdict: str,
                   reasons: list[str], result: dict) -> tuple[str, list[str]]:
    """Apply the native NVRAM arm witnesses on top of the unchanged health judge.

    A healthy boot whose arm is unproven is UNMEASURED; a readable stopped Store with no
    valid bank after a clean wire-on boot is a product FAIL. Neither can turn a FAIL to PASS.
    """
    record = {**native.record(), "witness": native_nvram.witness(text, native.mode)}
    result["native_nvram"] = record
    if verdict == "PASS" and not record["witness"]["ok"]:
        return "UNMEASURED", [record["witness"]["reason"]]
    if verdict == "PASS" and native.mode == "on":
        record["store"] = native_nvram.store_witness(native)
        if not record["store"]["ok"]:
            return ("FAIL" if record["store"]["readable"] else "UNMEASURED"), [record["store"]["reason"]]
    return verdict, reasons


def _finish(result: dict, artifacts: Path, boot_log: Path | None, rc: int) -> int:
    # Slot rundirs are recycled within hours: keep the run's own records with the verdict.
    if boot_log is not None:
        for name in ("boot.log", "launch", "prefs", "verdict"):
            src = boot_log.parent / name
            if src.exists():
                shutil.copy2(src, artifacts / name)
    (artifacts / "installed-target-check.json").write_text(
        json.dumps(result, indent=2, default=str) + "\n")
    phases = phase_summary(result)
    tail = f"{adb_tail.summary(result['adb_tail'])} " if "adb_tail" in result else ""
    if "flush_wake" in result:
        tail += f"{flush_wake.summary(result['flush_wake'])} "
    if "vm" in result:
        tail += f"vm={result['vm'].get('label')} "
    print(f"INSTALLED-TARGET-CHECK: {result.get('verdict')} "
          f"{'; '.join(result.get('reasons') or [])} {phases + ' ' if phases else ''}{tail}"
          f"evidence={artifacts}", flush=True)
    return rc


if __name__ == "__main__":
    sys.exit(main())
