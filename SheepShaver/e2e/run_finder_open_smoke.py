#!/usr/bin/env python3
"""Live gate for `uidump.finder_open_and_wait` — the Finder open-by-name primitive.

Finder icons are not introspectable (docs/UI-INTROSPECTION.md §8.1), so opening a disk or
folder is the one navigation step that cannot be driven by clicking an element: it is
type-to-select + Command-O, an exchange that is asynchronous and lossy on the guest input
path. The primitive exists to CONVERGE on the resulting window instead of sleeping a fixed
settle, and that behaviour can only be proven against a real guest.

Two checks, both of which have to fail loudly rather than silently pass:

1. **A real open.** The volume window is CLOSED first, so convergence has actual work to do.
   Returning on a window that was already open would prove nothing — that is exactly the
   documented caveat on the primitive.
2. **The failure path.** Opening a name that cannot exist must raise `TimeoutError` naming
   what IS on screen, within roughly the attempt budget — not hang, and not pass.

Run from SheepShaver/e2e/:  .venv/bin/python run_finder_open_smoke.py   (or `make e2e-finder-open`)
Requires a logged-in macOS GUI session (SDL needs a live WindowServer) + ROM/ISO assets.
"""
import os
import tempfile
import time
from pathlib import Path

from sse2e import disk, fast_path, harness, runner, scenario, uidump
from sse2e.vnc import Vnc

HERE = Path(__file__).parent
EMULATOR = HERE.parent / "src" / "Unix" / "SheepShaver"
from sse2e import ports  # noqa: E402 -- per-run port (parallel e2e)
VNCPORT = ports.vnc_port(5951)


def _close_window(vnc, dump_dir: Path, title: str, attempts: int = 6) -> bool:
    """Close the named window, returning True once it is gone.

    Command-W closes the FRONT window, so the target is raised by its TITLE BAR first --
    clicking the desktop leaves the desktop frontmost and the keystroke goes nowhere.
    The title bar is used rather than the window centre so the click cannot land on an icon.
    """
    for _ in range(attempts):
        snap = uidump.snapshot(str(dump_dir), timeout=10.0)
        hits = snap.find(title=title)
        if not hits:
            uidump.wait_window_absent(dump_dir, title, timeout=10.0)
            return True
        sb = hits[0].struct_bounds
        vnc.click((sb.left + sb.right) // 2, sb.top + 8)
        try:
            focused = uidump.wait_for_window(dump_dir, title=title, require_front_window=True,
                                             timeout=3.0, poll=0.15)
        except TimeoutError:
            continue
        front = focused.front_window()
        if not front.active or not front._d.get("ptr") or front._d["ptr"] != hits[0]._d.get("ptr"):
            continue
        vnc.key("super-w")
        # A transient empty list cannot establish that the target closed.
        uidump.wait_window_absent(dump_dir, title, timeout=10.0)
        return True
    return False


def main() -> int:
    assets = harness.check_preconditions(need_iso=True)
    if assets is None:
        return 1

    work = Path(tempfile.mkdtemp(prefix="ss-finder-open-"))
    dump_dir = work / "uidump"
    dump_dir.mkdir()
    prefs = disk.render_prefs(
        HERE / "config" / "test.prefs.iso.template", work / "test.prefs",
        rom=assets.rom, cdrom=assets.iso, vncport=VNCPORT)

    problem = runner.preflight(assets.iso, read_only=True)
    if problem:
        print(f"FAIL: preflight — {problem}")
        return 1

    # Runner.start() inherits our environment, so this turns on the introspection service.
    os.environ["NS_UI_DUMP_DIR"] = str(dump_dir)

    emu = runner.Runner(argv=[str(EMULATOR), "--config", str(prefs)])
    failures: list[str] = []
    cleanup_failed = False
    try:
        emu.start()
        if scenario._await_boot_ready(emu, 120.0) is None:
            print("FAIL: boot timed out (no [BOOT] idle)")
            print(emu.log_text()[-2000:])
            return 1
        scenario._await_ready(emu, 45.0)
        time.sleep(3.0)          # let the Finder settle its restored windows

        snap = uidump.snapshot(str(dump_dir), timeout=15.0)
        print("boot windows:", [(w.title, w.window_class) for w in snap.windows])

        volume = next((w.title for w in snap.windows
                       if w.window_class == "document" and w.title and w.role != "desktop"),
                      None)
        if not volume:
            print("FAIL: no volume window at boot — nothing to exercise")
            return 1
        print(f"target: {volume!r}")

        vnc = runner.attach_runner_console(emu, legacy_port=VNCPORT, vnc_factory=Vnc)
        try:
            if not _close_window(vnc, dump_dir, volume):
                print(f"FAIL: could not close {volume!r}; a re-open would prove nothing")
                return 1
            print(f"closed {volume!r}")

            # --- check 1: a real open must converge ---
            started = time.monotonic()
            got = uidump.finder_open_and_wait(vnc, str(dump_dir), volume, timeout=20.0)
            elapsed = time.monotonic() - started
            if got.find(title=volume):
                print(f"  [gate] converged on {volume!r} in {elapsed:.1f}s")
            else:
                print("FAIL: finder_open_and_wait returned without the window present")
                return 1

            # --- check 2: the failure path must raise, naming the screen ---
            started = time.monotonic()
            try:
                uidump.finder_open_and_wait(vnc, str(dump_dir), "NoSuchItemZZZ",
                                            attempts=1, timeout=6.0)
                failures.append("opening a nonexistent item did not raise")
            except TimeoutError as exc:
                message = str(exc)
                if volume in message or "on screen" in message:
                    print(f"  [gate] nonexistent item raised in "
                          f"{time.monotonic() - started:.1f}s, naming the screen")
                else:
                    failures.append(f"failure message does not name the screen: {message}")
        finally:
            try:
                vnc.close(shutdown_reactor=False)
            except Exception as exc:
                cleanup_failed = True
                print(f"WARNING: Finder VNC teardown failed: {exc}", flush=True)

        # Both convergence checks must pass before starting the separate shutdown phase.
        if not failures and not cleanup_failed:
            if not emu.is_running():
                failures.append("emulator exited before the shutdown request")
            else:
                emu.request_shutdown()
                code = emu.wait(timeout=60.0)
                if code != 0:
                    failures.append(f"emulator did not exit cleanly (exit={code})")
    finally:
        # A failed owned stop must leave the journey exception and boot evidence available.
        try:
            emu.terminate()
        except Exception as exc:
            cleanup_failed = True
            print(f"WARNING: Finder process teardown failed: {exc}", flush=True)
        log_text = None
        try:
            log_text = emu.log_text()
            fast_path.receipts(log_text, runner="finder-open-smoke")
        except Exception as exc:
            cleanup_failed = True
            print(f"WARNING: Finder boot log evidence unavailable: {exc}", flush=True)
        if cleanup_failed and log_text is not None:
            try:
                log_path = work / "boot.log"
                runner.write_bounded_log(log_text, log_path)
                print(f"Finder teardown evidence -> {log_path}", flush=True)
            except OSError as exc:
                print(f"WARNING: Finder boot log retention failed: {exc}", flush=True)

    if failures:
        print("FAIL: " + "; ".join(failures))
        return 1
    if cleanup_failed:
        return 1
    print("PASS: finder_open_and_wait converges on a real open and fails loudly otherwise")
    return 0


if __name__ == "__main__":
    harness.hard_exit(main())
