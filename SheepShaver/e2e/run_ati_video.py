#!/usr/bin/env python3
"""ATI Rage 128 native display regression gate (#331, #681).

Boots a 9.2.2 system disk through the native ATI path -- the real ATY,Rage128Ps
NDRV driving 32-bit scanout, PM4 command streams and the hardware cursor -- drives
a VNC pointer sweep across the screen, and reports what the display path did.

WHY THIS EXISTS: the ATI frontier was reproduced by hand for months from a
six-variable --env string copied out of a planning document. That is how you end
up measuring a different configuration than the one you meant to, and it is why
Round 30-32 of the investigation each had to restate its own gates. This gate,
plus the newworld-ati-cursor-v0228 boot profile it drives, makes the reproduction one
command.

WHAT IT ASSERTS (failures):
  * the owned run emits settled Finder readiness and flushes diagnostic dumps
  * exact 1002:5046 / ATY,Rage128Ps identity is authored
  * the guest-installed Mac OS 9.2.2 ATI software drives it without host NDRV injection
  * the guest actually drives the card: PM4 command streams launch
  * the card model does not fault the driver: no GART failures, no malformed
    packets, no PPC `tw` trap
  * the guest authors hardware-cursor position writes at all

WHAT IT ONLY RECORDS (does not fail):
  * where the hardware cursor actually went, as a fraction of the screen

That split is deliberate and is expected to move. The cursor range is the live
question on #681, so the gate states it as a measured number every run rather
than asserting a threshold nobody has yet earned the right to pick. Promote it to
an assertion when the pointer demonstrably tracks -- and when you do, say in the
commit what run justified the number.

The system argument is a source, never the writable guest image. Each invocation
retains a private copy, wrapper output, and its exact slot identity. This remains
a timeout-ended display diagnostic, not an authentic guest-shutdown gate; a
dump-complete exit does not establish that the guest unmounted its volumes.

Run from SheepShaver/e2e/:
    .venv/bin/python run_ati_video.py --system /path/to/macos922-installed.dsk
"""
import argparse
import json
import os
import re
import signal
import stat
import subprocess
import sys
import tempfile
import time
from pathlib import Path

from sse2e.harness_boot import TEST_BOOT_ARG, mark_test_boot  # noqa: E402,F401
from sse2e import fast_path, native_nvram, vm_policy
from sse2e.disk import copy_pristine
from run_newworld import (LifecycleLeaseError, LifecycleLeaseExited, LifecycleLeaseGuard,
                          stop_unbound_relay, wait_for_lifecycle_lease)

from sheeplib import profiles

HERE = Path(__file__).parent
SHEEPSHAVER = HERE.parent
REPO = SHEEPSHAVER.parent
SHEEP = SHEEPSHAVER / "tools" / "sheep"

# The default system disk is Mac OS 9.2.2, so the gate boots it with the v02.28
# ROM that 9.2.2 media carries -- the supported product pairing (#2503). The
# v02.27 arm stays reachable as `--profile newworld-ati-cursor`.
PROFILE = "newworld-ati-cursor-v0228"
DEFAULT_SYSTEM = Path("/Users/Shared/macemu/macos922-games-installed.dsk")

# Generous because this path boots a full 9.2.2 desktop with the native driver,
# not the trimmed diagnostic config -- and a gate that flakes on a slow host
# teaches agents to ignore it.
BOOT_TIMEOUT = 240.0
SETTLE_SECONDS = 15.0
SLOT_TIMEOUT = 300
# Reserve bounded relay/diagnostic teardown inside the six-minute host limit;
# none of this allowance extends the original Finder readiness predicate.
RUN_TIMEOUT = 330.0


def qualify_vm(text, profile, system, failures, unproven):
    # Only a completed display observation can become PASS. Keep earlier
    # crash, display and device evidence as the terminal verdict.
    if failures or unproven:
        return
    pin = profile.env_map.get("NS_M18_GUEST_VM_OFF",
                              os.environ.get("NS_M18_GUEST_VM_OFF"))
    expect = None
    if pin:
        expect = vm_policy.GUEST_CONTROLLED if pin.startswith("0") else vm_policy.HYBRID
    # The games fixture's saved request was witnessed in the Rage128Ps oracle
    # matrix (#2682). A caller-selected system can have either Memory setting.
    known_request = True if system.resolve() == DEFAULT_SYSTEM.resolve() else None
    failures.extend(vm_policy.policy_failures(text, expect=expect, disk_asks_for_vm=known_request))
    if known_request is None and vm_policy.read(text).state is None:
        failures.append("missing [VM-STATE] state= receipt after Finder desktop")


def private_system_copy(source: Path) -> Path:
    """Retain one writable, non-aliasing input copy for this diagnostic."""
    root = Path(tempfile.mkdtemp(prefix="ati-video-media-")).resolve()
    # sheep boot --system is persistent, not a disposable-media launch. This
    # gate deliberately ends at the slot timeout, which can leave its disk dirty.
    # Never let that diagnostic write the reusable source (#2820). Copying does
    # not repair an already-dirty source or qualify its boot/readiness budget.
    private = copy_pristine(source.resolve(), root)
    if os.path.samefile(source, private):
        raise ValueError("ATI diagnostic copy aliases its source")
    if private.is_symlink() or private.parent.resolve() != root:
        raise ValueError("ATI diagnostic copy is outside its owned media directory")
    # Read-only recovered seeds are valid inputs; only this new inode may become
    # writable. Check for an alias before chmod so a bad copier cannot unlock it.
    private.chmod(private.stat().st_mode | stat.S_IWUSR)
    return private


def wait_for_desktop(guard: LifecycleLeaseGuard, timeout: float) -> bool:
    """Wait for the Finder.

    NO repair-dialog handling here. #840/#845 landed an IN-EMULATOR auto-confirm
    (`NS_AUTO_CONFIRM_REPAIR`, backed by the `autorepair` pref, default TRUE in
    prefs_unix.cpp), so the Disk First Aid alert is dismissed by the guest-side
    gate before it can block a boot.

    An earlier version of this file pressed Return over VNC on a timer. Two
    reasons it is gone:
      * it is redundant now, and worse, it would silently paper over a FAILURE of
        that gate -- `sse2e/repair.py` deliberately reports loudly when a
        host-side dismissal fires, precisely so the regression stays visible;
      * it opened a SECOND Vnc(), and vncdotool's twisted reactor cannot be
        restarted, so the pointer sweep that followed died with a TimeoutError
        and injected NOTHING. Two runs then printed a confident `MTemp FROZEN` on
        BOTH arms -- which reads as "the control is frozen too". One Vnc() per
        process.
    """
    # This is the same boot's settled-stage receipt, not authority over whatever
    # process later owns the UI. In particular it does not license Finder keys
    # or classify an empty background-context menu list as a healthy desktop.
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            if any(line.startswith("[READY] desktop settled frontApp='Finder' ")
                   and "modal=0" in line
                   for line in guard.read_text(guard.identity.run_dir / "boot.log").splitlines()):
                return True
        except FileNotFoundError:
            pass
        time.sleep(2.0)
    return False


def screen_size(guard: LifecycleLeaseGuard) -> tuple[int, int]:
    """Read the geometry from the run's OWN prefs, not from a constant here.

    A gate that hardcodes 640x480 silently reports a nonsense coverage fraction
    the day somebody changes the profile's screen line.
    """
    for line in guard.read_text(guard.identity.run_dir / "prefs").splitlines():
        m = re.match(r"\s*screen\s+\w+/(\d+)/(\d+)", line)
        if m:
            return int(m.group(1)), int(m.group(2))
    raise RuntimeError("no `screen` line in the run's prefs")


def sweep_pointer(port: int, width: int, height: int,
                  guard: LifecycleLeaseGuard, passes: int = 4,
                  *, boot_log: Path | None = None) -> dict:
    """Drive the pointer corner to corner and back, and report what WE sent.

    The sender's own range is half the measurement: without it, a guest cursor
    that covered a tenth of the screen is indistinguishable from one that
    faithfully followed a pointer we only ever moved a tenth of the screen.
    """
    from sse2e import session, vnc as vnc_mod

    margin = 8
    if boot_log is not None:
        v = guard.action(lambda: session.open_console_for_log(
            boot_log,
            expected_peer_pid=guard.identity.emulator_pid,
            legacy_port=port,
        ))
    else:
        v = guard.action(lambda: vnc_mod.Vnc(port=port))
    sent_x, sent_y = [], []
    down = False
    transitions = 0

    def safe_zone(x: int, y: int) -> bool:
        """Where holding the button cannot do damage.

        The button is toggled DURING motion so a single Talk report can carry a
        button transition and motion together -- that both-in-one report is the
        whole point of the measurement (#681). But a held button during a sweep
        is a DRAG, and this desktop has disk icons down the right edge and the
        Trash at the bottom right: a drag that grabs a volume and drops it on the
        Trash unmounts the boot disk. So the button is only ever held in the left
        half, below the menu bar and above the Trash row -- empty desktop.
        """
        return x < width // 2 and height // 5 < y < (height * 4) // 5

    def _button(want: bool) -> None:
        fn = getattr(v, "mouse_down" if want else "mouse_up", None)
        if callable(fn):
            fn(1)
        else:
            # Legacy VNC stubs that predate mouse_down/mouse_up expose _client directly.
            (v._client.mouseDown if want else v._client.mouseUp)(1)

    def set_button(x: int, y: int) -> None:
        nonlocal down, transitions
        want = safe_zone(x, y)
        if want != down:
            guard.action(lambda: _button(want))
            down = want
            transitions += 1

    try:
        for _ in range(passes):
            for i in range(41):
                t = i / 40.0
                x = int(margin + t * (width - 1 - 2 * margin))
                y = int(margin + t * (height - 1 - 2 * margin))
                guard.action(lambda: v.move(x, y, settle=0.05))
                set_button(x, y)
                sent_x.append(x); sent_y.append(y)
            for i in range(41):
                t = i / 40.0
                x = int(width - 1 - margin - t * (width - 1 - 2 * margin))
                y = int(margin + t * (height - 1 - 2 * margin))
                guard.action(lambda: v.move(x, y, settle=0.05))
                set_button(x, y)
                sent_x.append(x); sent_y.append(y)
    finally:
        if down:
            try:
                guard.action(lambda: _button(False))
                transitions += 1
            except Exception:
                pass
        v.close()
    return {"events": len(sent_x), "button_transitions": transitions,
            "x": (min(sent_x), max(sent_x)), "y": (min(sent_y), max(sent_y))}


def parse_probe_stats(text: str) -> dict:
    """Pull the ATI probe's atexit summary fields we gate on."""
    out: dict[str, object] = {}
    m = re.search(r"launches=(\d+) gart_fail=(\d+)", text)
    if m:
        out["launches"] = int(m.group(1)); out["gart_fail"] = int(m.group(2))
    m = re.search(r"malformed=(\d+)", text)
    if m:
        out["malformed"] = int(m.group(1))
    m = re.search(r"cursor=\{w4@264:(\d+),w2@264:(\d+),w2@266:(\d+),other:(\d+)\}", text)
    if m:
        out["cursor_forms"] = {"w4@264": int(m.group(1)), "w2@264": int(m.group(2)),
                               "w2@266": int(m.group(3)), "other": int(m.group(4))}
    m = re.search(r"cursorpos=x\[(-?\d+)\.\.(-?\d+)\]/y\[(-?\d+)\.\.(-?\d+)\]", text)
    if m:
        out["cursor_x"] = (int(m.group(1)), int(m.group(2)))
        out["cursor_y"] = (int(m.group(3)), int(m.group(4)))
    elif "cursorpos=NO-WRITES" in text:
        out["cursor_x"] = out["cursor_y"] = None

    # The probe's own min/max spans every position the driver ever wrote, which
    # includes the offscreen park value it uses to hide the cursor -- so a range
    # of [0..2047] on a 640x480 screen is NOT evidence the pointer travelled.
    # [MOTION] is the honest instrument: it states the range we handed the guest
    # next to the range the guest's cursor actually reached, sampled together.
    m = re.search(r"\[MOTION\] absolute path: sent x=\[([\d.-]+)\.\.([\d.-]+)\] "
                  r"y=\[([\d.-]+)\.\.([\d.-]+)\] -> "
                  r"guest cursor reached x=\[(-?\d+)\.\.(-?\d+)\] y=\[(-?\d+)\.\.(-?\d+)\] "
                  r"over (\d+) valid samples", text)
    if m:
        out["motion"] = {
            "sent_x": (float(m.group(1)), float(m.group(2))),
            "sent_y": (float(m.group(3)), float(m.group(4))),
            "reached_x": (int(m.group(5)), int(m.group(6))),
            "reached_y": (int(m.group(7)), int(m.group(8))),
            "samples": int(m.group(9)),
        }
    elif "guest cursor NEVER OBSERVED" in text:
        out["motion"] = None
    return out


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--system", type=Path, default=DEFAULT_SYSTEM,
                    help="9.2.2 ATA source disk; a private writable copy is retained per run")
    ap.add_argument("--profile", default=PROFILE)
    # The ATI-off CONTROL arm is the same profile with the ATI gates overlaid to 0,
    # which keeps mousebus/hardcursor/disk/sweep identical across the A/B. Without
    # this the control has to be hand-driven, and a hand-driven sweep silently
    # no-opped twice on 2026-08-05 -- producing runs that looked like measurements
    # and contained no injected motion at all.
    ap.add_argument("--env", action="append", default=[], metavar="K=V",
                    help="extra emulator env overlaid on the profile (repeatable); "
                         "use to build the ATI-off control, e.g. --env NS_M18_DEV_ATI=0")
    native_nvram.add_argument(ap, default="auto", allow_auto=True)
    args = ap.parse_args()
    try:
        native_mode = native_nvram.resolve_for_profile(args.native_nvram, args.profile)
    except ValueError as exc:
        ap.error(str(exc))

    if not args.system.exists():
        print(f"INCONCLUSIVE: system disk not found: {args.system}")
        return 4

    # --env is REPEATED here (one flag per variable); ss-slot-boot.sh instead
    # takes one space-separated string. Copying the shell form silently booted a
    # wrong config, so reject it and name the right form.
    for kv in args.env:
        name, sep, value = kv.partition("=")
        if not sep or not name:
            print(f"INCONCLUSIVE: --env must be NAME=VALUE, got {kv!r}")
            return 4
        if any(char.isspace() for char in value):
            print(f"INCONCLUSIVE: --env value contains whitespace: {kv!r}. "
                  "Repeat the flag (--env A=1 --env B=2); only ss-slot-boot.sh "
                  "takes one space-separated string.")
            return 4

    # Native NVRAM (#2681): the product ATI path now boots with the Mac's own NVRAM
    # device, so this gate does too (auto: *-v0228 profiles). Its device bundle
    # lives in a fresh printed directory; the child then retains its separate
    # private-media/relay directory, including on a failed launch.
    try:
        if native_mode == "on" and not native_nvram.wrapped():
            root = Path(tempfile.mkdtemp(prefix="ati-video-native-nvram-")).resolve()
            code = native_nvram.wrap([*sys.argv[1:], "--native-nvram", "on"],
                                     Path(__file__).resolve(), root)
            return 4 if native_nvram.refused(code) else code
        native = native_nvram.launch_inputs(native_mode)
    except native_nvram.Unavailable as exc:
        print(f"INCONCLUSIVE: {exc}")
        return 4

    try:
        media = private_system_copy(args.system)
    except (OSError, ValueError) as exc:
        print(f"INCONCLUSIVE: could not prepare private ATI media: {exc}")
        return 4
    artifacts = media.parent
    label = artifacts.name
    cmd = [str(SHEEP), "boot", "--profile", args.profile, "--system", str(media),
           "--label", label, "--timeout", str(SLOT_TIMEOUT)]
    combined_env = list(args.env)
    for item in native.env:
        key = item.split("=", 1)[0]
        if not any(e.startswith(f"{key}=") for e in combined_env):
            combined_env.append(item)
    try:
        profile = profiles.resolve_profile(args.profile, extra_env=combined_env)
    except profiles.ProfileError as exc:
        print(f"INCONCLUSIVE: {exc}")
        return 4
    from sse2e import session as session_mod
    console_env: dict[str, str] = {}
    session_mod.apply_console_transport_env(console_env)
    for k, v in console_env.items():
        if not any(e.startswith(f"{k}=") for e in combined_env):
            combined_env.append(f"{k}={v}")
    for kv in combined_env:
        cmd += ["--env", kv]
    if native.trailing:
        cmd += ["--", "--", *native.trailing]
    cmd = mark_test_boot(cmd)
    print(f"launching: {' '.join(cmd)}", flush=True)
    print(f"retained ATI artifacts: {artifacts}", flush=True)
    # Wrapper stdout is diagnostic only. Redirect it instead of blocking on a
    # launch-line parser (or a full pipe); a real lease binds this invocation.
    relay_log = (artifacts / "wrapper.log").open("w")
    proc = guard = None
    failures: list[str] = []
    invocation_start = int(time.time())
    deadline = time.monotonic() + RUN_TIMEOUT
    expected_binary = Path(os.environ.get("NS_SLOT_BINARY") or
                           SHEEPSHAVER / "src/Unix/SheepShaver").expanduser().resolve()
    try:
        proc = subprocess.Popen(cmd, cwd=REPO, stdout=relay_log,
                                stderr=subprocess.STDOUT, text=True,
                                pass_fds=native.pass_fds,
                                env={**os.environ, "PYTHONUNBUFFERED": "1"})
        identity = wait_for_lifecycle_lease(
            proc, invocation_start=invocation_start, expected_binary=expected_binary,
            expected_label=label, timeout=30.0)
        guard = LifecycleLeaseGuard(identity, proc.pid, invocation_start,
                                    expected_binary, label)
        run_dir = identity.run_dir
        (artifacts / "identity.json").write_text(json.dumps({
            **identity.to_dict(), "invocation_pid": proc.pid,
            "invocation_start": invocation_start, "source": str(args.system.resolve()),
            "private_system": str(media),
        }, indent=2) + "\n")
        prefs = guard.read_text(run_dir / "prefs")
        ports = [line.split()[1] for line in prefs.splitlines()
                 if len(line.split()) == 2 and line.split()[0] == "vncport"]
        if len(ports) != 1 or not ports[0].isdigit() or not 0 < int(ports[0]) < 65536:
            raise LifecycleLeaseError("bound run lacks one valid VNC port")
        port = int(ports[0])
        width, height = screen_size(guard)
        print(f"run_dir={run_dir} vnc_port={port}", flush=True)

        if not wait_for_desktop(guard, BOOT_TIMEOUT):
            failures.append(f"no Finder desktop within {BOOT_TIMEOUT:.0f}s")
            sent = None
        else:
            print(f"desktop up; settling {SETTLE_SECONDS:.0f}s then sweeping", flush=True)
            time.sleep(SETTLE_SECONDS)
            sent = sweep_pointer(port, width, height, guard, boot_log=run_dir / "boot.log")
            print(f"sent pointer x={sent['x']} y={sent['y']} events={sent['events']} "
                  f"button_transitions={sent['button_transitions']}", flush=True)

        # Let the wrapper's own timeout end the run so the atexit dumps flush --
        # SIGKILLing here truncates exactly the summary this gate reads.
        rc = proc.wait(timeout=max(0.1, deadline - time.monotonic()))
        text = guard.read_text(run_dir / "boot.log", require_live=False)
        (artifacts / "boot.log").write_text(text)
    except LifecycleLeaseExited as exc:
        # A crashed/early-exiting owned guest must still fail the display gate;
        # do not turn its exit into an inconclusive identity refusal. Wait only
        # for our relay's bounded teardown, then revalidate the pinned evidence.
        try:
            rc = proc.wait(timeout=15)
            text = guard.read_text(run_dir / "boot.log", require_live=False)
        except (LifecycleLeaseError, subprocess.TimeoutExpired) as teardown:
            print(f"FATAL-HARNESS: exited ATI evidence unavailable: {teardown}")
            return 4
        (artifacts / "boot.log").write_text(text)
        failures.append(f"guest exited before ATI observation completed: {exc}")
    except LifecycleLeaseError as exc:
        print(f"FATAL-HARNESS: ATI run identity refused: {exc}")
        return 4
    finally:
        if proc is not None and proc.poll() is None:
            if guard is None:
                print(stop_unbound_relay(proc, None))
            else:
                try:
                    guard.action(lambda: os.kill(guard.identity.emulator_pid, signal.SIGTERM),
                                 allow_clean_exit=True)
                    proc.wait(timeout=15)
                except (LifecycleLeaseError, subprocess.TimeoutExpired) as exc:
                    print(f"ATI cleanup incomplete/refused: {exc}")
        relay_log.close()

    # 133 is the AppKit main-thread assertion this path has hit before (exit 133 /
    # Trace-BPT). Checking the code as well as the log text means a crash that
    # produced no recognisable log line still fails the gate.
    # This gate ends the run with the wrapper's timeout SIGTERM. With the wire off,
    # NS_TERM_DUMP's drain exits 0. With native NVRAM on, the engine's SIGTERM path drains the
    # device and then deliberately exits 143 (native_wire_handle_sigterm: a terminated
    # native run is never reported as a clean exit), which the wrapper normalises to 124.
    # Accept exactly that one code, and only on the native arm; [DUMP-DONE] and the Store
    # witness below are still required, and any other non-zero status still fails.
    timeout_exit = native.mode == "on" and rc == 124
    if timeout_exit:
        print("boot wrapper exited 124: native-wire timeout SIGTERM (accepted on this arm)")
    elif rc != 0:
        failures.append(f"boot wrapper exited {rc}")

    stats = parse_probe_stats(text)
    fast_path.receipts(text, runner="ati-video")

    # --- assertions -------------------------------------------------------
    ps_identity_only = (
        "[ATI-RAGE128PS-SPIKE] identity only: authored "
        "ATY,Rage128Ps" in text and "no user NDRV" in text
    )
    if not ps_identity_only:
        failures.append(
            "exact Rage128Ps identity-only product path was not authored "
            "without a host NDRV"
        )
    if "[DUMP-DONE]" not in text:
        failures.append("run ended without flushing atexit dumps (truncated evidence)")
    # Exclude the [NW-FE1F] setup line, which merely NAMES the trap vector it is
    # arming ("twi/tw trap-taken -> 0x700") and is present on EVERY boot,
    # including ones whose guest driver is perfectly healthy. Matching it made
    # this check fail on the known-good ATI-off control, which is worse than not
    # having the check at all: a gate that cries failure on healthy runs teaches
    # you to ignore it, and it went ignored for several runs before being read.
    trap_lines = [ln for ln in text.splitlines()
                  if re.search(r"\btw\b trap|SIGTRAP|Trace/BPT", ln)
                  and "[NW-FE1F]" not in ln]
    if trap_lines:
        failures.append(f"guest driver trapped (tw / SIGTRAP): {trap_lines[0][:120]}")
    if stats.get("launches", 0) <= 0:
        failures.append(f"no PM4 command streams launched (launches={stats.get('launches')})")
    if stats.get("gart_fail", 0):
        failures.append(f"GART failures: {stats['gart_fail']}")
    if stats.get("malformed", 0):
        failures.append(f"malformed PM4 packets: {stats['malformed']}")
    forms = stats.get("cursor_forms") or {}
    if sum(forms.values()) == 0:
        failures.append("guest never authored a hardware-cursor position write")

    # Register writes alone do not prove that the cursor reached the display:
    # the old implementation authored positions while its visible cursor stayed
    # frozen. Assert at the SDL edge, after ATI park filtering, so this gate
    # covers the user-visible contract without treating offscreen parks as
    # movement. Multiple points plus two-axis travel reject one-shot callbacks
    # and repeated writes of a single coordinate.
    sdl_positions = {
        (int(match.group(1)), int(match.group(2)))
        for match in re.finditer(
            r"\[SDL-CURSOR\].*?->\s*(-?\d+),(-?\d+)\s+delta=", text
        )
    }
    if len(sdl_positions) < 8:
        failures.append(
            f"SDL cursor edge observed only {len(sdl_positions)} distinct positions"
        )
    else:
        sdl_x = [position[0] for position in sdl_positions]
        sdl_y = [position[1] for position in sdl_positions]
        if max(sdl_x) - min(sdl_x) < width // 4:
            failures.append("SDL cursor did not traverse one quarter of screen width")
        if max(sdl_y) - min(sdl_y) < height // 4:
            failures.append("SDL cursor did not traverse one quarter of screen height")

    # --- recorded, not asserted -------------------------------------------
    print("\n--- ATI display path ---")
    print(f"PM4 launches      : {stats.get('launches')}")
    print(f"GART fail         : {stats.get('gart_fail')}   malformed: {stats.get('malformed')}")
    print(f"cursor write forms: {forms}")
    if sdl_positions:
        sdl_x = [position[0] for position in sdl_positions]
        sdl_y = [position[1] for position in sdl_positions]
        print(f"SDL cursor span   : x[{min(sdl_x)}..{max(sdl_x)}] "
              f"y[{min(sdl_y)}..{max(sdl_y)}] over "
              f"{len(sdl_positions)} distinct positions (ASSERTED)")
    else:
        print("SDL cursor span   : NO VISIBLE MOVES OBSERVED (ASSERTED)")
    if stats.get("cursor_x"):
        cx, cy = stats["cursor_x"], stats["cursor_y"]
        print(f"cursor writes span: x[{cx[0]}..{cx[1]}] y[{cy[0]}..{cy[1]}] "
              f"on a {width}x{height} screen")
        if cx[1] > width or cy[1] > height:
            print("  (includes the driver's offscreen park position -- an "
                  "out-of-screen maximum here is expected, not a decode fault)")
    else:
        print("cursor writes span: NO POSITION WRITES DECODED")

    motion = stats.get("motion")
    if motion:
        rx, ry = motion["reached_x"], motion["reached_y"]
        sx, sy = motion["sent_x"], motion["sent_y"]
        cov_x = (rx[1] - rx[0]) / max(1.0, sx[1] - sx[0])
        cov_y = (ry[1] - ry[0]) / max(1.0, sy[1] - sy[0])
        print(f"pointer sent      : x[{sx[0]:.0f}..{sx[1]:.0f}] y[{sy[0]:.0f}..{sy[1]:.0f}]")
        print(f"pointer reached   : x[{rx[0]}..{rx[1]}] y[{ry[0]}..{ry[1]}] "
              f"over {motion['samples']} samples")
        print(f"pointer coverage  : x={cov_x:.0%} y={cov_y:.0%} "
              f"(RECORDED, not asserted -- see the module docstring)")
    elif "motion" in stats:
        print("pointer reached   : guest cursor NEVER OBSERVED")
    else:
        print("pointer reached   : no [MOTION] report "
              "(is NS_INPUT_MOTION_TRACE set in the profile?)")

    # OS cursor layer (#681). RECORDED, never asserted: this states what Mac OS
    # itself believed about the pointer, which is the only way to tell "the guest
    # never moved the cursor" apart from "the guest moved it and our sensor is
    # stale". Both print a constant through the pointer figures above.
    #
    # Only the ADB arm produces this -- the sampler runs on the ADB Talk cadence --
    # so its absence on the USB arm is expected and is NOT a failure.
    clm = re.findall(r"^\[CURSOR-LM\] (samples=.*)$", text, re.M)
    if clm:
        print(f"os cursor layer   : {clm[-1]}")
    else:
        print("os cursor layer   : not sampled "
              "(expected on the USB arm; set NS_M18_CURSOR_LOWMEM_TRACE on the ADB arm)")

    # The arm is part of the claim: an unproven device is INCONCLUSIVE even when every
    # display check passed; a readable stopped Store with no valid bank is a failure.
    witness = native_nvram.witness(text, native.mode)
    print(f"native NVRAM      : {native.record()} witness={witness}")
    unproven = None if witness["ok"] else witness["reason"]
    if native.mode == "on" and unproven is None:
        store = native_nvram.store_witness(native)
        print(f"native NVRAM store: {store}")
        if not store["ok"]:
            if store["readable"]:
                failures.append(store["reason"])
            else:
                unproven = store["reason"]

    print()
    qualify_vm(text, profile, args.system, failures, unproven)
    for f in failures:
        print(f"FAIL: {f}")
    if not failures and unproven:
        print(f"INCONCLUSIVE: {unproven}")
        return 4
    print("PASS" if not failures else f"FAILED ({len(failures)} check(s))")
    return 0 if not failures else 1


if __name__ == "__main__":
    sys.exit(main())
