#!/usr/bin/env python3
"""P1 smoke entry point.

Boots SheepShaver in the repo-tracked isolated config, waits for the deterministic
[BOOT] idle signal, drives Special > Shut Down over VNC, and asserts a clean exit.

Requires a logged-in macOS GUI session (SDL needs a live WindowServer). Asset paths
(ROM/disk) come from NS_E2E_ROM / NS_E2E_DISK or local-dev defaults (see sse2e/config.py).
"""
import os
import tempfile
from pathlib import Path

from sse2e import disk, fast_path, harness, hle_span, runner, scenario

HERE = Path(__file__).parent
EMULATOR = HERE.parent / "src" / "Unix" / "SheepShaver"
from sse2e import ports  # noqa: E402 -- per-run port (parallel e2e)
VNCPORT = ports.vnc_port(5950)


def main() -> int:
    medium = os.environ.get("NS_E2E_MEDIUM", "iso")  # "iso" (read-only, default) or "disk"
    # Build info + fail-fast preflight (build / GUI session / required assets), with actionable
    # messages instead of a cryptic late failure.
    assets = harness.check_preconditions(need_iso=(medium != "disk"), need_disk=(medium == "disk"))
    if assets is None:
        return 1
    boot_image = assets.disk if medium == "disk" else assets.iso
    work = Path(tempfile.mkdtemp(prefix="ss-e2e-"))
    if medium == "disk":
        # Writable disk boot: copy the pristine master per run (instant APFS clonefile) so the
        # master is never dirtied. Used for the benchmark medium (Mac OS 9 + Speedometer).
        run_disk = disk.copy_pristine(Path(assets.disk), work)
        apps_line = ""
        if assets.appsdisk:
            apps_copy = disk.copy_pristine(Path(assets.appsdisk), work)
            apps_line = disk.appsdisk_line(str(apps_copy))
        prefs = disk.render_prefs(
            HERE / "config" / "test.prefs.template",
            work / "test.prefs",
            rom=assets.rom,
            disk=str(run_disk),
            appsdisk_line=apps_line,
            vncport=VNCPORT,
        )
    else:
        # Read-only ISO boot (default): no pristine-copy — the ISO can't be dirtied, so it's
        # stable and reproducible.
        prefs = disk.render_prefs(
            HERE / "config" / "test.prefs.iso.template",
            work / "test.prefs",
            rom=assets.rom,
            cdrom=assets.iso,
            vncport=VNCPORT,
        )
    # Pre-flight: confirm the boot image is free, so we never spin up a session that boots to the
    # "?" no-boot-disk icon because a stray instance still owns the disk.
    #
    # It neither kills nor reaps anything. `runner.preflight()` runs `lsof` on the media this
    # caller named and returns a refusal string if anyone else holds it open; clearing the way is
    # the operator's job. Killing SheepShaver by name is forbidden here and the function's own
    # docstring says so -- another checkout, slot, benchmark, or interactive user session may own
    # those processes, and a name-based kill would take them down with ours. See
    # `sse2e/runner.py:preflight` and `SheepShaver/tools/README-slots.md`.
    problem = runner.preflight(boot_image, read_only=(medium != "disk"))
    if problem:
        print(f"FAIL: preflight — {problem}")
        return 1
    artifacts = HERE / "artifacts"
    artifacts.mkdir(exist_ok=True)
    # #1938: this run's log is retained as emulator.log whatever the verdict.  Remove the
    # previous run's first, so a run that dies before writing one cannot leave a stale log
    # that reads as its own.
    retained_log = artifacts / "emulator.log"
    retained_log.unlink(missing_ok=True)
    res = scenario.run_lifecycle(
        emulator=str(EMULATOR),
        prefs=str(prefs),
        vncport=VNCPORT,
        artifact_dir=artifacts,
    )
    # PRAM durability guard (#416 follow-up). XPRAM had only two save points: clean
    # teardown, and a watchdog that polls every 60s and writes only on change. A user who
    # changed a setting -- mouse tracking is what surfaced this -- and restarted inside
    # that minute lost it silently. A save is now issued at the authentic guest lifecycle
    # event, and this asserts that it actually fires, because the failure mode is
    # invisible: nothing errors, the setting is just gone next boot.
    #
    # Scope, stated honestly: this proves the SAVE happened at shutdown. It is not a full
    # round trip (change a value -> reboot -> value survives), which needs a guest-side
    # change and an isolated NVRAM home; the smoke run must not write the user's real
    # ~/.sheepshaver_nvram, so that belongs in a dedicated scenario rather than here.
    # Key on the stable "[NVRAM] ... PRAM settings preserved" marker, present on BOTH save
    # paths -- the real Cuda-POWERDOWN save (main_unix.cpp, NewWorld) and the atexit XPRAM save
    # (shared/xpram.cpp, the ONLY save signal on the OldWorld 8.6 path). The watchdog save is
    # silent, so this substring means "persisted at the shutdown/teardown event", not a timer
    # save. (An earlier check keyed on the atexit line's literal "saved at guest POWERDOWN",
    # which #1126's crash-legibility fix reworded to stop it falsely claiming a powerdown on a
    # crashing teardown -- that reword silently broke this 8.6 smoke until this line followed it.)
    kept = runner.write_bounded_log(res.log, retained_log)
    fast_path.receipts(res.log, runner="smoke")
    print(f"  [log] retained {kept['path']} ({kept['bytes_kept']} of {kept['bytes_total']} "
          f"bytes{', TRUNCATED head+tail' if kept['truncated'] else ', whole'})")
    pram_saved = "[NVRAM]" in res.log and "PRAM settings preserved" in res.log
    print(f"  [pram] save-at-shutdown: {'present' if pram_saved else 'MISSING'}")
    if res.ok and not pram_saved:
        print("FAIL: clean lifecycle, but PRAM was not saved at the shutdown event "
              "(settings changed in the last 60s would be lost)")
        return 1
    # #2017: this is a VM-off OldWorld arm with no paged MMU, where the HLE guest-buffer
    # translation must serve exactly what the pre-#1934 flat path served. Its witness lines
    # are budgeted; the exit REPORT is not, so a refusal anywhere in the boot shows here.
    # An ABSENT report fails too -- it means the check did not run, not that it found 0.
    print(f"  [hle-span] {hle_span.parse(res.log).summary()}")
    span_error = hle_span.refusal_error(res.log)
    if res.ok and span_error:
        print(f"FAIL: clean lifecycle, but {span_error}")
        (artifacts / "fail.log").write_text(res.log)
        return 1
    print(f"{'PASS' if res.ok else 'FAIL'}: {res.reason}")
    if not res.ok:
        (artifacts / "fail.log").write_text(res.log)
    return 0 if res.ok else 1


if __name__ == "__main__":
    harness.hard_exit(main())   # os._exit so a stuck vncdotool reactor can't hang the process
