#!/usr/bin/env python3
"""Right-hand modifier fidelity: producer AND consumer, in one boot.

SheepShaver advertises an Apple Extended Keyboard II, so the right-hand Shift, Option
and Control keys have their own raw ADB codes rather than sharing the left-hand ones.
This scenario proves both halves of that claim in a single run:

  PRODUCER  the emulator's own input trace shows right Shift arriving as mac=0x7b
            while left Shift arrives as mac=0x38 -- exact, not inferred.
  CONSUMER  Mac OS treats the right-hand code as Shift, shown by having the guest name
            three folders -- one typed with right Shift held, one with left Shift, one
            with no modifier -- and reading the names back off the stopped disk on the
            host afterwards.

The readback is deliberately structural rather than visual. An earlier draft compared
framebuffer snapshots and reported a confident PASS on a boot where the keystrokes
never reached the Finder at all, because the benchmark disk auto-launches Speedometer
and the "control" it measured was an unrelated control-strip icon. A folder name
cannot be produced by a blinking icon. See sse2e/modifier_fidelity.py.

Needs a WRITABLE medium; everything is created on a per-run pristine copy, never on
the master. Requires hfsutils (hmount/hls/humount) and a logged-in macOS GUI session.
"""
import json
import os
import shutil
import subprocess
import tempfile
import time
from pathlib import Path

from sse2e import config, disk, drive, fast_path, harness, modifier_fidelity, runner, uidump
from sse2e.vnc import Vnc
from sse2e.runner import Runner

HERE = Path(__file__).parent
EMULATOR = HERE.parent / "src" / "Unix" / "SheepShaver"
from sse2e import ports  # noqa: E402 -- per-run port (parallel e2e)
VNCPORT = ports.vnc_port(5952)

# SDL3 keycodes (scancode | SDLK_SCANCODE_MASK) -> the exact ADB code each must carry.
# This IS the producer contract: the folded mapping this change replaced would have
# delivered 0x38 for right Shift and 0x3a for right Option.
EXPECTED_PRODUCER = {
    "left Shift":  (0x400000E1, 0x38),
    "right Shift": (0x400000E5, 0x7B),
    "left Option":  (0x400000E2, 0x3A),
    "right Option": (0x400000E6, 0x7C),
}

HFS_TOOLS = ("hmount", "hls", "humount", "hcd")


# A low, central point on the 800x600 desktop, used only if the Finder is NOT already
# frontmost. Clicked at most once, so a stray landing inside an open window cannot turn
# into repeated clicking around the guest.
DESKTOP_POINT = (350, 450)

# Finder windows closed before the first folder is created, so Command-N targets the
# desktop rather than whichever folder happened to be open on the master image.
CLOSE_WINDOW_ATTEMPTS = 8

# Consecutive Finder snapshots required before typing. The idle hook emits spurious
# one-off frontApp='Finder' frames even while another app is genuinely frontmost, so a
# single positive frame is not evidence.
FINDER_DWELL = 3


def _finder_owns_the_menu_bar(snap) -> bool:
    """True when the Finder is the frontmost application.

    The menu bar is the discriminator rather than the window list, because the
    benchmark app stays running behind the Finder here -- so "no Speedometer window
    visible" is never true, and the noisy frontApp telemetry stream emits spurious
    one-off Finder frames. In Mac OS 9 only the Finder publishes a Special menu, and
    the menu bar belongs to whichever application is frontmost, so its presence is a
    positive statement about who owns the keyboard.
    """
    if snap.modal_active:
        return False
    bar = snap.menu_bar
    if bar is None:
        return False
    titles = {menu.title for menu in bar.menus}
    return "Special" in titles and "File" in titles


def _activate_finder(vnc: Vnc, dump_dir: str, timeout: float = 40.0) -> bool:
    """Bring the Finder forward by clicking the desktop, and prove it stuck.

    Quitting the auto-launched benchmark app is not needed and is fragile -- its
    teardown puts up a dialog whose default button never enables here. The Finder is
    always running, so activating it is enough, and it is what a user would do.
    """
    deadline = time.monotonic() + timeout
    stable = 0
    clicked = False
    while time.monotonic() < deadline:
        try:
            snap = uidump.snapshot(dump_dir, timeout=3.0)
        except TimeoutError:
            time.sleep(0.3)
            continue
        stable = stable + 1 if _finder_owns_the_menu_bar(snap) else 0
        if stable >= FINDER_DWELL:
            return True
        if stable == 0 and not clicked:
            # Only ever needed when something else launched at startup; on a
            # boots-to-Finder disk this never fires.
            clicked = True
            vnc.click_when_converged(*DESKTOP_POINT, settle=1.5)
        time.sleep(0.5)
    return False


def _close_finder_windows(vnc: Vnc) -> None:
    """Close whatever the master image left open, so Command-N targets the desktop."""
    for _ in range(CLOSE_WINDOW_ATTEMPTS):
        _hold_command(vnc, "w")


def _hold_command(vnc: Vnc, letter: str) -> None:
    """Command-<letter>, with Command explicitly held across the letter."""
    vnc.key_down("lmeta")
    time.sleep(0.15)
    vnc.key(letter)
    time.sleep(0.15)
    vnc.key_up("lmeta")
    time.sleep(0.5)


def _name_one_folder(vnc: Vnc, arm) -> None:
    """Create a folder and type its name with the arm's modifier held (or none).

    A new folder arrives with its name field already in edit mode and the placeholder
    selected, so the typed letters replace it outright.
    """
    _hold_command(vnc, "n")
    time.sleep(2.0)
    if arm.modifier:
        vnc.type_text_with_modifier(arm.typed, arm.modifier)
    else:
        vnc.type_text(arm.typed, delay=0.12)
    time.sleep(0.5)
    vnc.key("enter")          # commit the name
    time.sleep(1.2)


def hfs_names(image: Path, state_dir: Path) -> set[str]:
    """Every name in the stopped volume's root and its Desktop Folder.

    Only ever called after the guest has exited: mounting an image a running emulator
    owns would read a half-written volume.
    """
    tools = {name: shutil.which(name) for name in HFS_TOOLS}
    missing = [name for name, path in tools.items() if path is None]
    if missing:
        raise RuntimeError(
            f"modifier fidelity needs hfsutils ({', '.join(missing)} missing) — "
            "brew install hfsutils")
    shutil.rmtree(state_dir, ignore_errors=True)
    state_dir.mkdir(parents=True)
    env = {**os.environ, "HOME": str(state_dir)}
    # HFS stores names in MacRoman, so a volume with any accented or symbol character
    # in it -- and real Mac OS system folders have several -- is not valid UTF-8.
    text = dict(text=True, encoding="mac_roman", errors="replace")

    # A bare HFS volume has no partition map and must be mounted with no partition
    # argument, while an Apple Partition Map image needs the partition selected. Try
    # both rather than assuming a layout, so either kind of boot image works.
    attempts = []
    for args in ([str(image)], [str(image), "1"]):
        mounted = subprocess.run([tools["hmount"], *args], env=env,
                                 capture_output=True, **text)
        if mounted.returncode == 0:
            break
        attempts.append(f"{args[1] if len(args) > 1 else '(no partition)'}: "
                        f"{(mounted.stdout + mounted.stderr).strip()}")
    else:
        raise RuntimeError("could not mount the stopped disk — " + "; ".join(attempts))
    try:
        names: set[str] = set()
        for folder in (None, "Desktop Folder"):
            if folder is not None:
                cd = subprocess.run([tools["hcd"], f":{folder}:"], env=env,
                                    capture_output=True, **text)
                if cd.returncode != 0:
                    continue      # no Desktop Folder on this volume
            listed = subprocess.run([tools["hls"], "-1a"], env=env,
                                    capture_output=True, **text)
            if listed.returncode == 0:
                names |= {line.strip() for line in listed.stdout.splitlines()
                          if line.strip()}
        return names
    finally:
        subprocess.run([tools["humount"], str(image)], env=env,
                       capture_output=True, **text)


def main() -> int:
    assets = config.resolve_assets()
    # This scenario needs a disk that boots STRAIGHT TO THE FINDER. The default
    # benchmark disk auto-launches Speedometer, which keeps the menu bar and the
    # keyboard, so folder-naming keystrokes would never reach the Finder -- and a run
    # that types into the wrong application is exactly how the first draft of this
    # scenario fooled itself. Refuse rather than measure something else.
    if not assets.finderdisk or not Path(assets.finderdisk).exists():
        print("UNMEASURED: no boots-to-Finder disk configured. Point NS_E2E_FINDER_DISK at "
              "a writable image that reaches the Finder with no startup application, "
              "or link it as SheepShaver/e2e/assets/finder.dsk")
        return 4
    config.require_asset(assets.rom, "rom")

    work = Path(tempfile.mkdtemp(prefix="ss-modifier-"))
    run_disk = disk.copy_pristine(Path(assets.finderdisk), work)
    prefs = disk.render_prefs(
        HERE / "config" / "test.prefs.template",
        work / "test.prefs",
        rom=assets.rom,
        disk=str(run_disk),
        appsdisk_line="",
        vncport=VNCPORT,
    )
    problem = runner.preflight(str(run_disk))
    if problem:
        print(f"FAIL: preflight — {problem}")
        return 1

    artifacts = HERE / "artifacts"
    artifacts.mkdir(exist_ok=True)

    os.environ["NS_VNC_INPUT_TRACE"] = "1"      # the producer half is read from this
    dump_dir = tempfile.mkdtemp(prefix="ss-ui-")
    os.environ["NS_UI_DUMP_DIR"] = dump_dir

    emulator = Runner(argv=[str(EMULATOR), "--config", str(prefs)])
    emulator.start()
    report: dict[str, object] = {"schema_version": 1}
    ok = False
    try:
        if drive._await_boot_ready(emulator, 120.0) is None:
            print("FAIL: boot timed out (no [BOOT] idle)")
            return 1
        if not drive._await_ready(emulator, drive.READY_TIMEOUT):
            time.sleep(2.0)

        vnc = emulator.attach_console(legacy_port=VNCPORT)
        try:
            # The benchmark disk auto-launches Speedometer. Typing into it instead of
            # the Finder is exactly how the earlier pixel version fooled itself, so
            # reaching a settled Finder is a precondition, not a nicety.
            if not _activate_finder(vnc, dump_dir):
                print("INCONCLUSIVE: never reached a settled Finder, so no folder "
                      "could be named and the run proves nothing")
                report["reached_finder"] = False
                return 1
            report["reached_finder"] = True
            _close_finder_windows(vnc)

            for arm in modifier_fidelity.ARMS:
                print(f"  [arm] naming a folder {arm.typed!r} with "
                      f"{arm.modifier or 'no modifier'} held", flush=True)
                _name_one_folder(vnc, arm)
            vnc.capture(str(artifacts / "modifier-named-folders.png"))
        finally:
            vnc.close(shutdown_reactor=True)

        log = emulator.log_text()
        evidence = modifier_fidelity.ProducerEvidence()
        producer: dict[str, object] = {}
        producer_problems: list[str] = []
        for label, (sdl_keycode, want) in EXPECTED_PRODUCER.items():
            codes = modifier_fidelity.producer_codes(log, sdl_keycode=sdl_keycode)
            for code in codes:
                evidence.add(label, code)
            producer[label] = sorted({f"0x{c:02x}" for c in codes})
            if set(codes) != {want}:
                got = producer[label] or "nothing"
                producer_problems.append(f"{label} arrived as {got}, expected 0x{want:02x}")
            print(f"  [producer] {label} -> {producer[label] or 'nothing'} "
                  f"(want 0x{want:02x})", flush=True)
        # Distinctness is asserted separately from the exact codes: two keys could both
        # be wrong yet still differ, which is not the contract.
        for left, right in (("left Shift", "right Shift"),
                            ("left Option", "right Option")):
            if not evidence.distinct(left, right):
                producer_problems.append(f"{left} and {right} were not distinct")
        producer_ok = not producer_problems
        report["producer"] = {"codes": producer, "problems": producer_problems,
                              "ok": producer_ok}

        # The guest must be fully stopped before the host reads its filesystem.
        emulator.request_shutdown()
        code = emulator.wait(timeout=90.0)
        clean = code is not None and drive.clean_shutdown(code, emulator.log_text())
        report["clean_shutdown"] = clean
        if code is None:
            print("FAIL: guest did not exit, so its disk cannot be read safely")
            return 1

        names = hfs_names(run_disk, work / "hfs-state")
        consumer = modifier_fidelity.classify_consumer(names)
        report["consumer"] = {
            "verdict": consumer.verdict,
            "reason": consumer.reason,
            "observed": consumer.observed,
            "families": {f.family: {"verdict": f.verdict, "reason": f.reason}
                         for f in consumer.families},
        }
        for family in consumer.families:
            print(f"  [consumer] {family.verdict}: {family.reason}", flush=True)

        ok = producer_ok and consumer.ok and clean
        report["ok"] = ok
        if not producer_ok:
            print("FAIL: " + "; ".join(producer_problems))
        elif consumer.verdict == modifier_fidelity.VERDICT_INCONCLUSIVE:
            print(f"INCONCLUSIVE: {consumer.reason}")
        elif not consumer.ok:
            print(f"FAIL: {consumer.reason}")
        elif not clean:
            print(f"FAIL: modifier evidence collected, but the shutdown was unclean (code={code})")
        else:
            print("PASS: the right-hand Shift and Option keys are distinct on the bus "
                  "and honoured by the guest")
        return 0 if ok else 1
    finally:
        emulator.terminate()
        report["bootLogReceipts"] = fast_path.receipts(
            emulator.log_text(), runner="modifier-fidelity")
        report.setdefault("ok", ok)
        (artifacts / "modifier-fidelity.json").write_text(
            json.dumps(report, indent=2, sort_keys=True) + "\n")


if __name__ == "__main__":
    harness.hard_exit(main())
