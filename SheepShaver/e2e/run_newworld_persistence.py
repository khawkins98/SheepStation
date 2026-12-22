#!/usr/bin/env python3
"""NewWorld #381 durability gate: guest save -> shutdown -> same-disk reboot -> reopen."""
from __future__ import annotations

import argparse
import datetime as dt
import hashlib
import json
import os
import shutil
import signal
import subprocess
import sys
import time
import traceback
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
from sheeplib import baseline as baseline_mod  # noqa: E402
from sheeplib import media as media_mod  # noqa: E402
import apm as apm_mod  # noqa: E402

from sse2e.harness_boot import TEST_BOOT_ARG, mark_test_boot  # noqa: E402,F401
from sse2e import fast_path, guest_clock, newworld, persistence, shutdown_wait, uidump  # noqa: E402
from sse2e.vnc import Vnc
from sse2e import session as session_mod  # noqa: E402

import run_newworld  # noqa: E402


HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent
SHEEP = HERE.parent / "tools" / "sheep"
PROFILE = "newworld-e2e"
TOKEN = "NSPersist381"
DATA_VOLUME = "NSPersistData"
SEED_CONTENT = "NewSheep persistence seed"
CONTENT = "newsheep-persist-381"


class PersistenceFailure(RuntimeError):
    """Established controls ran, but the guest durability contract failed."""


def write_json(path: Path, payload: dict[str, object]) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(payload, indent=2, sort_keys=True) + "\n")


def qualify_phase_clock(text: str) -> guest_clock.Qualification:
    """Apply the production NewWorld clock contract to one persistence phase."""
    return guest_clock.qualify(
        text, require_guest_owner=True, require_timescale_one=True,
    )


def wait_snapshot(dump_dir: Path, predicate, timeout: float = 20.0):
    deadline = time.monotonic() + timeout
    last = None
    while time.monotonic() < deadline:
        try:
            last = uidump.snapshot(dump_dir, timeout=3.0)
        except Exception:
            time.sleep(0.4)
            continue
        if predicate(last):
            return last
        time.sleep(0.4)
    detail = last.render() if last is not None else "no UI snapshot completed"
    raise RuntimeError(f"guest UI did not reach the expected state:\n{detail}")


def finder_open_volume(vnc: Vnc, dump_dir: Path, volume: str) -> None:
    """Open the secondary HFS volume and converge on its window, so the document open that
    follows types into the right folder instead of racing a fixed settle."""
    uidump.finder_open_and_wait(vnc, dump_dir, volume, timeout=20.0)


def finder_open_document(vnc: Vnc, dump_dir: Path, volume: str, token: str) -> None:
    """Open the seeded document inside `volume`, converging on the editor window.

    The document is copied onto the volume as `token` with type TEXT/creator ttxt, so
    SimpleText titles its window with that filename -- match on `title_contains` because
    the editor may decorate it. Converging here means a dropped type-to-select is RETRIED
    rather than surfacing 30s later as a generic "did not reach the expected state".
    """
    uidump.finder_open_and_wait(vnc, dump_dir, token, title_contains=token,
                                timeout=20.0, close_stale_front=True,
                                parent_title=volume)


def finder_focus_desktop(vnc: Vnc) -> None:
    # A click on Finder's desktop does not deactivate its front document window in Mac OS 9.
    # Close the two baseline Finder windows individually. Avoid the Option-Command-W chord here:
    # one live run retained its modifier state and turned subsequent filename text into commands.
    for _ in range(2):
        vnc.key("super-w")
        time.sleep(0.8)


def drive_create(vnc: Vnc, dump_dir: Path, volume: str, token: str) -> dict[str, object]:
    # The 9.2.1 boot HFS must stay hardware-locked. Open the seeded SimpleText document on
    # the writable secondary HFS volume, then modify and save that real guest-visible file.
    finder_focus_desktop(vnc)
    finder_open_volume(vnc, dump_dir, volume)
    finder_open_document(vnc, dump_dir, volume, token)
    opened = wait_snapshot(
        dump_dir, lambda snap: any(token in window.title for window in snap.windows), timeout=30.0)
    vnc.key("super-a")
    vnc.type_text(CONTENT, delay=0.15)
    vnc.key("super-s")
    time.sleep(2.0)
    saved = wait_snapshot(
        dump_dir, lambda snap: any(token in window.title for window in snap.windows), timeout=30.0)
    return {
        "opened_window": next(window.title for window in opened.windows if token in window.title),
        "saved_window": next(window.title for window in saved.windows if token in window.title),
    }


def drive_verify(vnc: Vnc, dump_dir: Path, volume: str, token: str) -> dict[str, object]:
    finder_focus_desktop(vnc)
    finder_open_volume(vnc, dump_dir, volume)
    finder_open_document(vnc, dump_dir, volume, token)
    reopened = wait_snapshot(
        dump_dir, lambda snap: any(token in window.title for window in snap.windows), timeout=30.0)
    return {"reopened_window": next(window.title for window in reopened.windows
                                     if token in window.title)}


def run_phase(args: argparse.Namespace) -> int:
    artifact_dir = args.artifact_dir.resolve()
    artifact_dir.mkdir(parents=True, exist_ok=True)
    dump_dir = artifact_dir / "ui"
    dump_dir.mkdir(exist_ok=True)
    disk = args.disk.expanduser().resolve()
    binary = args.binary.expanduser().resolve()
    result: dict[str, object] = {
        "schema_version": 1,
        "phase": args.phase,
        "token": args.token,
        "verdict": "INCONCLUSIVE",
    }
    # #3672: a functional lane, so the shared rule turns NS_E2E_HIDE_WINDOW=1 into the
    # NS_SDL_HIDE_WINDOW=1 overlay (recorded in the launch and boot.log) and the emulator
    # child never sees the consumed request.
    hide_overlay = session_mod.hide_window_overlay(measured=False, owned=None)
    env = {**session_mod.without_hide_window_request(), "NS_SLOT_BINARY": str(binary)}
    cmd = [
        str(SHEEP), "boot", "--profile", PROFILE, "--timeout", "240",
        "--env", f"NS_M18_ATA_IMAGE={disk}",
        "--env", f"NS_UI_DUMP_DIR={dump_dir}",
        "--env", "NS_GUEST_CLOCK_TRACE=1",
    ]
    console_env: dict[str, str] = {}
    session_mod.apply_console_transport_env(console_env)
    for k, v in console_env.items():
        cmd += ["--env", f"{k}={v}"]
    if hide_overlay is not None:
        cmd += ["--env", hide_overlay]
        result["window"] = f"hidden ({hide_overlay})"
    proc = subprocess.Popen(
        mark_test_boot(cmd), cwd=REPO, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        text=True, bufsize=1, env=env)
    reader = run_newworld.OutputReader(proc)
    run_dir: Path | None = None
    vnc = None

    def finish(verdict: str, reason: str, code: int) -> int:
        if run_dir is not None:
            result["run_dir"] = str(run_dir)
            result["boot_log"] = str(run_dir / "boot.log")
            launch = newworld.key_value_file(run_dir / "launch")
            result["git_head"] = launch.get("git_head")
            result["boot_sig"] = launch.get("boot_sig")
            for name in ("boot.log", "prefs", "launch"):
                source = run_dir / name
                if source.exists():
                    shutil.copy2(source, artifact_dir / name)
            boot_log = run_dir / "boot.log"
            if boot_log.exists():
                log_text = boot_log.read_text(errors="replace")
                result["bootLogReceipts"] = fast_path.receipts(
                    log_text, runner=f"newworld-persistence ({args.phase})")
                clock = qualify_phase_clock(log_text)
                result["guest_clock"] = clock.to_dict()
                if verdict == "PASS" and not clock.valid:
                    verdict = "FAIL"
                    reason = f"persistence-phase clock qualification failed: {clock.reason}"
                    code = 3
        result["verdict"] = verdict
        result["reason"] = reason
        write_json(artifact_dir / "phase.json", result)
        print(f"{verdict}: {reason}", flush=True)
        return code

    try:
        boot_log = run_newworld.wait_for_launch(reader, proc, timeout=20.0)
        if boot_log is None:
            return finish("INCONCLUSIVE", "slot wrapper did not publish a boot log", 4)
        run_dir = boot_log.parent
        boot_text, ready_mono = run_newworld.wait_for_text(
            boot_log, "[READY] desktop settled", 120.0, proc)
        if ready_mono is None or "[SYSV] osVersion=0x0921" not in boot_text:
            return finish("FAIL", "persistence-artifact boot did not reach the 9.2.1 Finder", 3)
        legacy = None
        if session_mod.resolve_console_transport() == "vnc":
            prefs = run_dir / "prefs"
            port_text = newworld.pref_value(prefs, "vncport")
            port = int(port_text) if port_text and port_text.isdigit() else 0
            if port <= 0 or not run_newworld.wait_for_socket(port, 15.0):
                return finish("FAIL", "Finder was ready without its VNC listener", 3)
            legacy = port
        vnc = session_mod.open_console_for_log(boot_log, legacy_port=legacy)
        try:
            if args.phase == "create":
                result["guest"] = drive_create(vnc, dump_dir, args.volume, args.token)
            else:
                result["guest"] = drive_verify(vnc, dump_dir, args.volume, args.token)
        except Exception as exc:
            # This path is WORSE than a bare INCONCLUSIVE: it returns exit 3, which the
            # parent maps to PersistenceFailure -- a product claim ("the guest lost the
            # file") that is exempt from the parent's traceback branch. So a harness bug
            # in drive_create/drive_verify (e.g. an API change under uidump) would be
            # recorded as a durability failure with no stack anywhere. Keep the stack; the
            # verdict is left alone deliberately, since deciding "harness bug" vs "guest
            # really failed" from the exception type would be guesswork.
            result["exception"] = repr(exc)
            result["traceback"] = traceback.format_exc()
            print(result["traceback"], file=sys.stderr, flush=True)
            return finish("FAIL", f"guest {args.phase} action failed: {exc}", 3)
        vnc.capture(str(artifact_dir / f"{args.phase}.png"))
        vnc.close()
        vnc = None

        # A cached boot can finish the UI action before the required ten-second
        # post-handoff interval exists. Wait boundedly for the real observable;
        # final-log qualification in finish() remains the fail-closed gate.
        clock_wait_start = time.monotonic()
        pre_shutdown_clock, _clock_ready_mono = run_newworld.wait_for_qualified_guest_clock(
            boot_log, proc,
        )
        result["pre_shutdown_guest_clock"] = pre_shutdown_clock.to_dict()
        result["clock_wait_seconds"] = round(time.monotonic() - clock_wait_start, 3)
        if proc.poll() is not None:
            return finish("FAIL", "emulator exited while waiting for guest-clock evidence", 3)

        lease = newworld.key_value_file(run_dir.parents[1] / "lease")
        pid_text = lease.get("emu_pid")
        if not pid_text or not pid_text.isdigit():
            return finish("INCONCLUSIVE", "slot lease did not publish the emulator PID", 4)
        # #2502: progress-aware wait on the same 90 s base (sse2e/shutdown_wait.py).
        shutdown_tail = shutdown_wait.LogTail(boot_log)
        os.kill(int(pid_text), signal.SIGUSR1)
        waited = shutdown_wait.wait_for_shutdown(
            poll=shutdown_wait.popen_poll(proc), read_log=shutdown_tail.read,
            policy=shutdown_wait.WaitPolicy.for_base(90.0))
        result["shutdown_wait"] = waited.to_dict()
        if waited.timed_out:
            if waited.unmeasured:
                return finish("INCONCLUSIVE", waited.error_text(), 4)
            return finish("FAIL", waited.error_text(), 3)
        wrapper_code = waited.exit_code
        reader.thread.join(timeout=2.0)
        final_log = boot_log.read_text(errors="replace")
        required = (
            "[CUDA] authentic guest POWERDOWN acknowledged; Shutdown complete.",
            "[DUMP-DONE] atexit dumps complete",
        )
        missing = [marker for marker in required if marker not in final_log]
        if wrapper_code != 0 or missing or "BOOT-VERDICT: PASS" not in reader.text():
            result["wrapper_exit"] = wrapper_code
            result["missing_markers"] = missing
            return finish("FAIL", "guest action succeeded but lifecycle teardown failed", 3)
        result["wrapper_exit"] = wrapper_code
        return finish("PASS", f"{args.phase} phase completed with authentic shutdown", 0)
    except Exception as exc:
        # Keep the traceback. Reporting only repr(exc) is how this suite stayed opaque
        # through two rounds of API rot (#871): "a bytes-like object is required, not
        # 'tuple'" names neither the file nor the call that raised it.
        result["exception"] = repr(exc)
        result["traceback"] = traceback.format_exc()
        print(result["traceback"], file=sys.stderr, flush=True)
        return finish("INCONCLUSIVE", f"persistence harness error: {exc}", 4)
    finally:
        if vnc is not None:
            try:
                vnc.close()
            except Exception:
                pass
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=15.0)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=5.0)


def command_path(name: str) -> str:
    path = shutil.which(name)
    if path is None:
        raise RuntimeError(f"{name} is required to seed the HFS evidence volume; install hfsutils")
    return path


def run_hfsutils(args: list[str], env: dict[str, str]) -> None:
    completed = subprocess.run(args, env=env, text=True, capture_output=True)
    if completed.returncode != 0:
        detail = (completed.stderr or completed.stdout).strip()
        raise RuntimeError(f"{' '.join(args)} failed: {detail}")


BOOT_PARTITION_IDX = 6


def combine_boot_and_data(boot_bytes: bytes, data_bytes: bytes) -> tuple[bytes, int, int]:
    """Graft the seeded data volume onto the locked boot artifact as a writable partition.

    Pure (bytes in, bytes out) so CI can exercise it without hfsutils, a GUI session, or
    proprietary media -- the rest of build_persistence_disk needs all three, which is how
    two API-arity bugs reached this path unnoticed (#871).

    Returns `(combined image, boot partition index, data partition index)`. Both indices
    come from the graft rather than being re-derived: `graft_hfs` returns the new entry's
    map index precisely because a reused Apple_Free slot need not be the trailing one.
    """
    combined, data_idx = apm_mod.graft_hfs(
        boot_bytes, data_bytes, writable=True, name=DATA_VOLUME, reuse_free=True)
    _, parts = apm_mod.parse(combined[:16 * 512])
    boot = next((part for part in parts
                 if part.idx == BOOT_PARTITION_IDX and part.type == "Apple_HFS"), None)
    # Locate by the returned index; the name is kept as a cross-check, not as the key.
    data = next((part for part in parts if part.idx == data_idx
                 and part.type == "Apple_HFS" and part.name == DATA_VOLUME), None)
    if boot is None or boot.writable:
        raise RuntimeError("combined artifact does not preserve locked boot partition 6")
    if data is None or not data.writable:
        raise RuntimeError("combined artifact lacks the writable persistence HFS partition")
    return combined, boot.idx, data.idx


def build_persistence_disk(source: Path, artifact_dir: Path, disk: Path,
                           token: str) -> dict[str, object]:
    """Create one ATA artifact with locked boot p6 and writable data p7."""
    boot_disk = artifact_dir / "locked-boot-ata.dsk"
    data_disk = artifact_dir / "persistence-data.hfs"
    seed = artifact_dir / "seed.txt"
    hfs_home = artifact_dir / "hfsutils-home"
    hfs_home.mkdir(exist_ok=True)
    media_mod.wrap(source, boot_disk, writable=False)
    media_mod.create_blank(data_disk, size=16 * 1024 * 1024)
    seed.write_text(SEED_CONTENT)
    hfs_env = {**os.environ, "HOME": str(hfs_home)}
    run_hfsutils(
        [command_path("hformat"), "-f", "-l", DATA_VOLUME, str(data_disk)], hfs_env)
    run_hfsutils([command_path("hmount"), str(data_disk)], hfs_env)
    try:
        run_hfsutils([command_path("hcopy"), "-r", str(seed), f":{token}"], hfs_env)
        run_hfsutils(
            [command_path("hattrib"), "-t", "TEXT", "-c", "ttxt", f":{token}"], hfs_env)
    finally:
        run_hfsutils([command_path("humount")], hfs_env)

    seeded = persistence.read_persisted_file(data_disk, token)
    if seeded.volume != DATA_VOLUME or seeded.data != SEED_CONTENT.encode():
        raise RuntimeError("seeded HFS volume did not reproduce the expected file and content")
    boot_info = media_mod.inspect(boot_disk)
    if not boot_info.profile_ready or boot_info.partition_locked is not True:
        raise RuntimeError("derived ATA artifact does not preserve locked boot partition 6")
    combined, boot_idx, data_idx = combine_boot_and_data(
        boot_disk.read_bytes(), data_disk.read_bytes())
    disk.write_bytes(combined)
    combined_seed = persistence.read_persisted_file(disk, token)
    if combined_seed.volume != DATA_VOLUME or combined_seed.data != SEED_CONTENT.encode():
        raise RuntimeError("combined ATA artifact did not preserve the seeded data volume")
    boot_disk.unlink()
    data_disk.unlink()
    seed.unlink()
    return {
        "boot_partition": boot_idx,
        "boot_partition_locked": True,
        "data_partition": data_idx,
        "data_partition_writable": True,
        "data_volume": DATA_VOLUME,
        "seed_content_sha256": hashlib.sha256(SEED_CONTENT.encode()).hexdigest(),
    }


def run_parent(args: argparse.Namespace) -> int:
    stamp = dt.datetime.now().strftime("%Y%m%d-%H%M%S")
    artifact_dir = (args.artifact_dir or HERE / "artifacts" / f"newworld-persistence-{stamp}").resolve()
    artifact_dir.mkdir(parents=True, exist_ok=True)
    result: dict[str, object] = {
        "schema_version": 1,
        "started_at": dt.datetime.now(dt.timezone.utc).isoformat(),
        "token": args.token,
        "content_sha256": hashlib.sha256(CONTENT.encode()).hexdigest(),
        "verdict": "INCONCLUSIVE",
        "reason": "persistence lifecycle did not complete",
    }
    # #3672: validate the hide request before any disk build or baseline work, so a malformed
    # value fails in seconds with a clear reason instead of raising inside a phase child after
    # the combined disk exists. The same rule decides the overlay each phase adds, so the
    # top-level verdict file records the window state too.
    try:
        hide_overlay = session_mod.hide_window_overlay(measured=False, owned=None)
    except RuntimeError as exc:
        result["reason"] = f"invalid hide-window request: {exc}"
        write_json(artifact_dir / "persistence.json", result)
        print(f"INCONCLUSIVE: {result['reason']}", flush=True)
        return 4
    result["window"] = f"hidden ({hide_overlay})" if hide_overlay else "default"
    disk = artifact_dir / "persistent-ata.dsk"
    binary = (args.binary or run_newworld.resolve_launch_binary()).expanduser().resolve()
    try:
        contract = baseline_mod.load_contract()
        source = run_newworld.resolve_asset(contract.source_media_asset)
        if source is None:
            raise RuntimeError(f"{contract.source_media_asset} did not resolve")
        source_sha_before = baseline_mod.sha256_file(source)
        # #3672 (PK-14 parity): the release baseline stays strict; only the hide request,
        # which run_phase consumes as a recorded overlay, is removed from its view.
        source_evidence = baseline_mod.generate_evidence(
            contract, binary_path=binary, source_media_path=source,
            ambient_env=session_mod.without_hide_window_request())
        baseline_mod.write_evidence(artifact_dir / "source-baseline-manifest.json", source_evidence)

        layout = build_persistence_disk(source, artifact_dir, disk, args.token)
        boot_info = media_mod.inspect(disk)
        if not boot_info.profile_ready:
            raise RuntimeError("combined persistence artifact is not profile-ready ATA media")
        seeded = persistence.read_persisted_file(disk, args.token)
        if seeded.volume != DATA_VOLUME or seeded.data != SEED_CONTENT.encode():
            raise RuntimeError("combined ATA artifact did not preserve the seeded volume")
        initial_sha = baseline_mod.sha256_file(disk)

        base_cmd = [
            sys.executable, str(Path(__file__).resolve()),
            "--disk", str(disk), "--binary", str(binary),
            "--volume", DATA_VOLUME, "--token", args.token,
        ]
        create_dir = artifact_dir / "01-create"
        create = subprocess.run(
            base_cmd + ["--phase", "create", "--artifact-dir", str(create_dir)], cwd=HERE)
        if create.returncode == 3:
            raise PersistenceFailure("guest create phase failed")
        if create.returncode != 0:
            raise RuntimeError(f"guest create phase was inconclusive (exit {create.returncode})")
        after_create_sha = baseline_mod.sha256_file(disk)
        if after_create_sha == initial_sha:
            raise PersistenceFailure("guest create phase did not change the durable ATA artifact")

        persisted = persistence.read_persisted_file(disk, args.token)
        if CONTENT.encode() not in persisted.data:
            raise PersistenceFailure("host-side HFS read did not find the guest-modified file content")
        if persisted.volume != DATA_VOLUME:
            raise PersistenceFailure("guest modified the file outside the expected data volume")

        verify_dir = artifact_dir / "02-reboot-verify"
        verify = subprocess.run(
            base_cmd + ["--phase", "verify", "--artifact-dir", str(verify_dir)], cwd=HERE)
        if verify.returncode == 3:
            raise PersistenceFailure("guest reboot verification phase failed")
        if verify.returncode != 0:
            raise RuntimeError(
                f"guest reboot verification was inconclusive (exit {verify.returncode})")
        after_reboot_sha = baseline_mod.sha256_file(disk)
        persisted_after = persistence.read_persisted_file(disk, args.token)
        if CONTENT.encode() not in persisted_after.data:
            raise PersistenceFailure("guest-written file disappeared after reboot and shutdown")
        source_sha_after = baseline_mod.sha256_file(source)
        if source_sha_after != source_sha_before:
            raise RuntimeError("pinned source media changed during persistence lifecycle")

        result.update({
            "verdict": "PASS",
            "reason": "guest-modified file survived authentic shutdown and same-artifact reboot",
            "baseline_id": contract.id,
            "contract_sha256": contract.sha256,
            "source_media": {
                "sha256_before": source_sha_before,
                "sha256_after": source_sha_after,
                "byte_identical": True,
            },
            "durable_media": {
                "artifact": disk.name,
                "initial_sha256": initial_sha,
                "after_create_sha256": after_create_sha,
                "after_reboot_sha256": after_reboot_sha,
                "same_artifact_for_both_boots": True,
                **layout,
            },
            "persisted_file": {
                "volume": persisted.volume,
                "path": list(persisted.path),
                "cnid_after_create": persisted.cnid,
                "cnid_after_reboot": persisted_after.cnid,
                "data_sha256_after_create": hashlib.sha256(persisted.data).hexdigest(),
                "data_sha256_after_reboot": hashlib.sha256(persisted_after.data).hexdigest(),
                "guest_reopened_after_reboot": True,
            },
            "phases": ["01-create/phase.json", "02-reboot-verify/phase.json"],
        })
        write_json(artifact_dir / "persistence.json", result)
        print(f"PASS: {result['reason']}", flush=True)
        print(f"evidence: {artifact_dir / 'persistence.json'}", flush=True)
        if not args.keep_disk:
            disk.unlink()
            result["durable_media"]["artifact_retained"] = False
            write_json(artifact_dir / "persistence.json", result)
        else:
            result["durable_media"]["artifact_retained"] = True
            write_json(artifact_dir / "persistence.json", result)
        return 0
    except Exception as exc:
        code = 3 if isinstance(exc, PersistenceFailure) else 4
        result["verdict"] = "FAIL" if code == 3 else "INCONCLUSIVE"
        result["reason"] = str(exc)
        result["exception"] = repr(exc)
        # An INCONCLUSIVE without a traceback is unactionable: a harness bug and a genuine
        # environment problem look identical. A PersistenceFailure is a real verdict and
        # carries its own explanation, so only unexpected exceptions get the stack.
        if not isinstance(exc, PersistenceFailure):
            result["traceback"] = traceback.format_exc()
            print(result["traceback"], file=sys.stderr, flush=True)
        write_json(artifact_dir / "persistence.json", result)
        print(f"{result['verdict']}: {exc}", flush=True)
        print(f"evidence: {artifact_dir / 'persistence.json'}", flush=True)
        return code


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--artifact-dir", type=Path)
    parser.add_argument("--binary", type=Path)
    parser.add_argument("--token", default=TOKEN)
    parser.add_argument("--keep-disk", action="store_true")
    parser.add_argument("--phase", choices=("create", "verify"), help=argparse.SUPPRESS)
    parser.add_argument("--disk", type=Path, help=argparse.SUPPRESS)
    parser.add_argument("--volume", help=argparse.SUPPRESS)
    args = parser.parse_args(argv)
    if args.phase:
        if args.disk is None or args.binary is None or not args.volume:
            parser.error("internal phase invocation needs --disk, --binary, and --volume")
        return run_phase(args)
    return run_parent(args)


if __name__ == "__main__":
    raise SystemExit(main())
