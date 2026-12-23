#!/usr/bin/env python3
"""The golden path: New World ROM + Mac OS 9.2 through the SheepStation Console (#830).

This is the configuration a real user gets -- created through the wizard, installed, reopened,
driven through the Console with USB input and the hardware cursor, restarted authentically. If it
passes, what people actually do works.

It is a LIST OF STAGES, not one test. Each stage runs on its own (`--stage console-live`) against an
existing library, or the whole chain runs in order (`--all`). That matters because the chain costs
several guest boots: when one stage fails you want to re-run that stage, not the twenty minutes
before it.

Every stage after `create` needs the library the earlier ones built, so running one alone means
passing `--library`. The runner says so rather than producing a confusing failure inside wdio.

Assets are not redistributable, so this cannot run everywhere. `sheep doctor` reports whether this
machine can; here we fail loudly and early rather than half-running.
"""
from __future__ import annotations

import argparse
import collections
from datetime import datetime, timezone
import json
import os
import shlex
import signal
import subprocess
import sys
import threading
import time
import uuid
from pathlib import Path
from typing import NamedTuple

from sse2e.library_manifest import read_manifest

# Bound on how much of a failing stage's output we retain for the raised error / golden-path.json
# -- large enough to carry a real diagnostic (a JourneyError message plus its immediate context),
# small enough that a chatty stage can't balloon memory or the JSON.
TAIL_LINES = 15

# Imported lazily inside main(): these pull in the e2e virtualenv (vncdotool, Pillow), and
# `--list` should answer "what stages exist" on a machine that has not set one up yet. That is
# precisely the question someone asks *before* installing anything.

HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent
SILICONSHEEP = REPO / "SheepStation"
HOST_LEASE = HERE.parent / "tools" / "ns-host-lease"


class GoldenPathError(RuntimeError):
    pass


class StageUnmeasured(RuntimeError):
    """A stage refused because a HOST condition made it unmeasurable (#2501).

    Distinct from GoldenPathError on purpose. A locked macOS desktop hides the SheepStation
    window, WebKit stops its animation clock, and the Console stage times out -- which used to
    print FAIL and read like a guest or product regression. Nothing about the guest was
    measured, so the verdict is UNMEASURED and the chain stops. Only a MEASURED lock reaches
    this class; an unknown lock state stays on the ordinary FAIL path (see run_stage).

    #2502 adds a second reason, `load-confounded-shutdown`: the install stage's progress-aware
    shutdown wait reached its hard cap while the guest was still making in-band progress on a
    host above the load threshold (see sse2e/shutdown_wait.py). It arrives the same way, as an
    in-band refusal file bound to this attempt's nonce, never inferred from an exit code.
    """

    def __init__(self, message: str, reason: str = "host-desktop-locked") -> None:
        super().__init__(message)
        self.reason = reason


# Exit status for a direct `python run_golden_path.py` that stopped UNMEASURED. make folds
# every recipe failure into status 2, so tools/gates.sh keys on the final `GOLDEN-PATH:`
# verdict line instead; this code only distinguishes the outcome for direct callers.
UNMEASURED_EXIT = 3
VERDICT_PREFIX = "GOLDEN-PATH:"
HOST_LOCK_REASON = "host-desktop-locked"

# The WebView spec writes this file only when its Console stayed hidden AND the shared lock
# probe measured the current-user console as locked. The driver mints a fresh path and nonce per
# stage attempt, so a refusal left behind by an earlier run or stage cannot classify this one.
REFUSAL_FILE_ENV = "NS_GOLDEN_HOST_REFUSAL_FILE"
REFUSAL_NONCE_ENV = "NS_GOLDEN_HOST_REFUSAL_NONCE"


class Stage:
    """One independently runnable step of the golden path."""

    def __init__(self, name: str, summary: str, kind: str, phase: str = "",
                 resumable_in_place: bool = True) -> None:
        self.name = name
        self.summary = summary
        self.kind = kind          # "webview" (a wdio phase) or the name of a helper script
        self.phase = phase or name
        # WebView stages drive the packaged app's own window through WebDriver; a locked
        # desktop hides it. The helper-script stages observe the guest through its UI dump and
        # VNC, which do not depend on the host window being on screen, so they are not gated on
        # the lock (a lock during a 25-minute install must not void a measured install).
        self.needs_host_desktop = kind == "webview"
        # False when the stage rewrites the library state it requires on entry, so re-running it
        # against its own output cannot work. Only the resume hint reads this.
        self.resumable_in_place = resumable_in_place


# Order matters: each stage assumes the state the previous one left behind.
#
# `console-live` is deliberately absent: `console-interaction` runs the same assertions and then
# more, so including both would buy nothing and cost a boot. It stays available as a phase for
# anyone debugging the transport alone.
DEFAULT_STAGES: tuple[Stage, ...] = (
    Stage("create", "create a 9.2.2 Mac through the real wizard", "webview"),
    # Not resumable in place: Mark as Installed rewrites the explicit native storage roles that
    # this stage checks on entry, so a second run against the same library fails its precondition.
    Stage("install", "run the Mac OS installer and prove the target boots",
          "run_native_atapi_install.py", resumable_in_place=False),
    Stage("return", "reopen the installed Mac and attach a shared folder", "webview"),
    Stage("shared-folder", "round-trip a file through the guest Finder", "run_siliconsheep_shared_folder.py"),
    Stage("console-interaction", "drive the live guest: input, resize, activity", "webview",
          phase="console-interaction"),
    Stage("console-lifecycle", "authentic guest Restart, and the same Console survives", "webview",
          phase="console-lifecycle"),
)

# Only an explicitly provisioned test Mac has the private Linux runtime.
# Keep the ordinary --all chain independent of optional installation media.
STAGES = DEFAULT_STAGES + (
    Stage("unclassic", "opt-in only, verify UnClassic volume (Software Center and Firefox) on an installed UnClassic Mac", "webview"),
)
STAGE_NAMES = tuple(stage.name for stage in STAGES)


# The real 9.2.2 file copy takes more than 3000 s on this emulator: the 2026-08-27 #1046 runs
# timed out at 95%+ with 3000 s and completed with these values (docs/planning/newsheep/
# 2026-08-27-1046-live-dialog-items-status.md attempts 8-9; #1154). The runner defaults
# (900 s copy, 1200 s boot) are right for the short inspection modes, but they make the
# golden path's install stage fail by construction (#2090: copy at ~27% when 900 s
# elapsed). Applied only where the caller has not set them, so a shorter or longer budget
# stays one environment variable away.
INSTALL_STAGE_BUDGETS = {
    "NS_E2E_INSTALLER_COPY_TIMEOUT": "4200",
    "NS_E2E_NATIVE_ATAPI_INSTALLER_BOOT_TIMEOUT": "5400",
    # The 9.2.2 Finder/installer handoff left an otherwise progressing guest
    # unable to service a UI dump for five seconds. The golden journey needs
    # this live-probe bound; short native inspection runs keep their default.
    "NS_E2E_NATIVE_ATAPI_SNAPSHOT_TIMEOUT": "60",
}


def webview_env(base: dict[str, str], phase: str, **extra: str) -> dict[str, str]:
    # #3683: every wdio stage of this run uses the one embedded-WebDriver port this process
    # claimed, so a parallel WebView run cannot attach to our app (or we to its app).
    from sse2e import ports  # noqa: PLC0415

    return ports.with_webdriver_port({**base, "NS_SILICONSHEEP_UI_TEST_PHASE": phase, **extra})


def run(command: list[str], *, cwd: Path, env: dict[str, str] | None = None) -> None:
    """Run `command`, streaming its output live while keeping a bounded tail.

    These stages run for many minutes, so the child's output must reach the terminal as it
    happens -- a silently-buffered 20-minute run is unacceptable. But the terminal is not the
    machine-readable record: golden-path.json and the raised error are, and until now neither
    carried anything past the exit code and the command line. Stage scripts raise a JourneyError
    with the precise cause; that message goes to stdout/stderr and was previously discarded by
    the caller. Merge stderr into stdout and drain on a thread (the same pattern
    sse2e/runner.py's Runner.start()/_drain() uses), print each line as it arrives, and retain
    only the last TAIL_LINES for the exception message.
    """
    tail: collections.deque[str] = collections.deque(maxlen=TAIL_LINES)
    proc = subprocess.Popen(
        command, cwd=cwd, env=env,
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        text=True, bufsize=1,
    )

    def _drain() -> None:
        assert proc.stdout is not None
        for line in proc.stdout:
            sys.stdout.write(line)
            sys.stdout.flush()
            tail.append(line)

    reader = threading.Thread(target=_drain, daemon=True)
    reader.start()
    returncode = proc.wait()
    reader.join()

    if returncode != 0:
        tail_text = "".join(tail).rstrip("\n")
        message = f"exited {returncode}: {' '.join(str(c) for c in command)}"
        if tail_text:
            message += f"\n--- last {len(tail)} line(s) of output ---\n{tail_text}"
        raise GoldenPathError(message)


def golden_profile(library: Path) -> dict:
    manifest_path = library / "vms.json"
    if not manifest_path.exists():
        raise GoldenPathError(
            f"{manifest_path} does not exist. Stages after `create` need the library an earlier "
            f"run built -- pass --library, or run --all.")
    try:
        manifest = read_manifest(library)
    except (OSError, ValueError) as error:
        raise GoldenPathError(f"invalid library manifest: {error}") from error
    if len(manifest) != 1:
        raise GoldenPathError(f"{manifest_path} does not hold exactly one Mac")
    if not manifest[0].get("id"):
        raise GoldenPathError("the Mac in this library has no stable id")
    return manifest[0]


def vm_id_from(library: Path) -> str:
    return golden_profile(library)["id"]


def resume_machine_type(library: Path, requested: str | None) -> str:
    profile = golden_profile(library)
    if (profile.get("machine_target") == "newworld"
            and profile.get("system_architecture") != "newclassic"):
        saved = profile.get("machine_type") or "desktop"
    else:
        saved = "desktop"
    if saved not in ("auto", "desktop", "laptop"):
        raise GoldenPathError("the Mac in this library has an invalid machine type")
    if requested is not None and saved != requested:
        raise GoldenPathError(
            f"the Mac in this library is configured as {saved}, but the journey requested {requested}")
    return saved


def desktop_lock_state() -> tuple[str, str]:
    """The shared IORegistry lock reading (sheeplib.golden_path), imported lazily.

    Lazy for the same reason as the stage helpers below: `--list` must work anywhere.
    """
    tools = str(REPO / "SheepShaver" / "tools")
    if tools not in sys.path:
        sys.path.insert(0, tools)
    from sheeplib import golden_path  # noqa: PLC0415
    return golden_path.desktop_lock_state()


def require_host_desktop(stage: Stage) -> None:
    """Re-check the desktop immediately before a GUI stage (#2501).

    `sheep doctor --require golden` checks once, before a journey that can run for half an
    hour; a lock that arrives in between was invisible until the Console timed out. Only a
    MEASURED lock refuses. An unknown state proceeds, because the spec still requires real
    Console visibility before scoring anything and reports a hidden Console as FAIL.
    """
    if not stage.needs_host_desktop:
        return
    state, detail = desktop_lock_state()
    if state == "locked":
        raise StageUnmeasured(f"host desktop locked (current-user console) before stage "
                              f"`{stage.name}`: {detail}")
    if state != "unlocked":
        print(f"note: {detail}; continuing -- the stage still requires a visible Console",
              flush=True)


def host_refusal(path: Path, nonce: str) -> str | None:
    """Return the spec's measured-lock refusal detail for THIS attempt, else None.

    Anything other than an exact nonce match with state `locked` (missing file, bad JSON, an
    `unknown` or `unlocked` reading) returns None, so the failure stays a FAIL.
    """
    try:
        record = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return None
    if (not isinstance(record, dict) or record.get("nonce") != nonce
            or record.get("state") != "locked"):
        return None
    return str(record.get("detail") or "current-user console is locked")


LOAD_REFUSAL_STATE = "load-confounded-shutdown"


def load_refusal(path: Path, nonce: str) -> str | None:
    """The install stage's load-confounded-shutdown refusal for THIS attempt, else None (#2502).

    Exact nonce and state `load-confounded-shutdown` only; anything else (missing file, bad
    JSON, another state) returns None, so the stage failure stays a FAIL.
    """
    try:
        record = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return None
    if (not isinstance(record, dict) or record.get("nonce") != nonce
            or record.get("state") != LOAD_REFUSAL_STATE):
        return None
    return str(record.get("detail") or LOAD_REFUSAL_STATE)


def run_stage(stage: Stage, *, base_env: dict[str, str], library: Path, work: Path,
              iso: Path, package_binary: Path, emulator: Path) -> None:
    # The installer takes shared admission itself, along with its VM claim.
    shared_admission = [str(HOST_LEASE), "shared", "--purpose",
                        f"golden path {stage.name}", "--"]
    if stage.kind == "webview":
        from sse2e import ports  # noqa: PLC0415

        try:
            env = webview_env(base_env, stage.phase)
        except ports.PortUnavailable as exc:
            # A host condition (no WebDriver port), not a guest or product result (#3697).
            raise StageUnmeasured(str(exc), reason="webdriver-port-unavailable") from None
        if stage.phase == "return":
            shared = work / "shared"
            shared.mkdir(parents=True, exist_ok=True)
            env["NS_SILICONSHEEP_UI_TEST_SHARED"] = str(shared)
        refusal = work / f"host-refusal-{stage.name}.json"
        refusal.unlink(missing_ok=True)
        nonce = uuid.uuid4().hex
        env[REFUSAL_FILE_ENV] = str(refusal)
        env[REFUSAL_NONCE_ENV] = nonce
        env.setdefault("NS_SHEEP_TOOLS_DIR", str(REPO / "SheepShaver" / "tools"))
        native_artifacts = work / "artifacts"
        if stage.phase == "unclassic":
            # WDIO exits successfully even if the selected test was skipped.
            # Bind the post-shutdown witness to this attempt in a fresh directory.
            evidence = native_artifacts / f"unclassic-{nonce}"
            evidence.mkdir(parents=True)
            env["NS_PHASE_ARTIFACT_ROOT"] = str(evidence)
            env["NS_SILICONSHEEP_UI_TEST_UNCLASSIC"] = "on"
        if stage.phase == "console-lifecycle":
            # The UI's stored diagnostic allowlist drops unknown keys. Arm this
            # passive producer in the phase's actual app environment so Off can
            # measure zero instead of silently omitting the service field.
            env["NS_NVRAM_SERVICE_WITNESS"] = "1"
            native_artifacts.mkdir(parents=True, exist_ok=True)
            env["NS_PHASE_ARTIFACT_ROOT"] = str(native_artifacts)
            (native_artifacts / "native-nvram-lifecycle.json").unlink(missing_ok=True)
        gui_lease = [
            str(REPO / "SheepShaver" / "tools" / "ns-host-lease"),
            "gui",
            "--purpose",
            f"golden path {stage.name}",
            "--",
        ]
        try:
            # Acquire boot admission BEFORE /tmp/ns-gui-lock so desktop focus is
            # never held idle while queued behind other boots (#39).
            run([*shared_admission, *gui_lease, "pnpm", "exec", "wdio", "run", "test/webview/wdio.conf.ts"],
                cwd=SILICONSHEEP, env=env)
        except GoldenPathError as error:
            if stage.phase == "console-lifecycle":
                from sse2e.nvram_golden import read_json
                try:
                    packet = read_json(native_artifacts / "native-nvram-lifecycle.json")
                    samples = packet.get("samples")
                    if (packet.get("nonce") == nonce and isinstance(samples, list)
                            and any(isinstance(sample, dict) and sample.get("verdict") == "UNMEASURED"
                                    for sample in samples)):
                        raise StageUnmeasured("native NVRAM service snapshot was unavailable",
                                              reason="native-nvram-witness") from error
                except (OSError, ValueError):
                    pass
            # Reclassify ONLY on the spec's own in-band refusal for this attempt. A lock
            # observed after some other failure is not evidence the lock caused it.
            detail = host_refusal(refusal, nonce)
            if detail is None:
                raise
            raise StageUnmeasured(f"host desktop locked (current-user console) during stage "
                                  f"`{stage.name}`: {detail}") from error
        if stage.phase == "unclassic" and not (evidence / "unclassic-complete.json").is_file():
            raise GoldenPathError("missing UnClassic post-shutdown evidence")
        if stage.phase == "console-lifecycle":
            from sse2e.nvram_golden import verify, WitnessUnmeasured
            try:
                witness = verify(library, native_artifacts, nonce=nonce,
                                 expected_on=base_env.get("NS_SILICONSHEEP_UI_TEST_NATIVE_NVRAM") != "off")
                (native_artifacts / "native-nvram-durable.json").write_text(json.dumps(witness, indent=2)+"\n")
            except WitnessUnmeasured as exc:
                raise StageUnmeasured(str(exc), reason="native-nvram-witness") from exc
            except (OSError, ValueError) as exc:
                raise GoldenPathError(f"native NVRAM golden witness refused: {exc}") from exc
        return

    vm_id = vm_id_from(library)
    command = [sys.executable, str(HERE / stage.kind),
               "--existing-library", str(library), "--existing-vm-id", vm_id,
               "--work", str(work / stage.name),
               "--package-binary", str(package_binary), "--emulator", str(emulator)]
    env = base_env
    refusal: Path | None = None
    nonce = ""
    if stage.kind == "run_native_atapi_install.py":
        command += ["--iso", str(iso)]
        env = {**INSTALL_STAGE_BUDGETS, **base_env}
        refusal = work / f"load-refusal-{stage.name}.json"
        refusal.unlink(missing_ok=True)
        nonce = uuid.uuid4().hex
        env[REFUSAL_FILE_ENV] = str(refusal)
        env[REFUSAL_NONCE_ENV] = nonce
    else:
        command = [*shared_admission, *command, "--shared", str(work / "shared")]
    try:
        run(command, cwd=HERE, env=env)
    except GoldenPathError as error:
        detail = load_refusal(refusal, nonce) if refusal is not None else None
        if detail is None:
            raise
        raise StageUnmeasured(f"load-confounded shutdown during stage `{stage.name}`: {detail}",
                              reason=LOAD_REFUSAL_STATE) from error


def _slot_run_dir(args: str) -> Path | None:
    """Accept one explicit config argument, including a quoted path with spaces."""
    try:
        words = shlex.split(args)
    except ValueError:
        return None
    configs = [words[i + 1] for i, word in enumerate(words[:-1]) if word == "--config"]
    if (words.count("--config") != 1 or len(configs) != 1 or not Path(configs[0]).is_absolute()
            or Path(configs[0]).name != "prefs"):
        return None
    return Path(configs[0]).parent


class _StageGuest(NamedTuple):
    pid: int
    run_dir: Path
    wrapper_pid: int
    label: str
    start: int
    emu_start: int
    process_start: str


def _record(path: Path, authority: set[str]) -> dict[str, str]:
    # Duplicate authority fields are ambiguous, even if the last value looks owned.
    fields: dict[str, str] = {}
    for line in path.read_text().splitlines():
        key, separator, value = line.partition("=")
        if not separator:
            continue
        if key in fields and key in authority:
            raise ValueError(f"duplicate record field {key}")
        fields[key] = value
    return fields


def _launch_home(env: str) -> Path | None:
    from sse2e.session import _launch_home as _impl

    return _impl(env)


def _library_homes(library: Path) -> set[Path]:
    manifest = read_manifest(library)
    if not manifest:
        raise ValueError("library has no VM ownership manifest")
    homes: set[Path] = set()
    for vm in manifest:
        name = vm.get("id") if isinstance(vm, dict) else None
        if (not isinstance(name, str) or Path(name).name != name
                or not name.endswith(".sheepvm")):
            raise ValueError("library has an invalid VM id")
        home = (library / name).resolve()
        if home.parent != library or home in homes:
            raise ValueError("library has ambiguous VM ownership")
        homes.add(home)
    return homes


def _direct_vm_home(args: str, homes: set[Path]) -> tuple[Path, str] | None:
    """Match a direct-Rust `SheepShaver --config <vm_home>/prefs` command against owned VM homes."""
    if args.count(" --config ") != 1:
        return None
    before, _, after = args.partition(" --config ")
    if not before:
        return None
    first_token = before.split()[0]
    if Path(before).name != "SheepShaver" and Path(first_token).name != "SheepShaver":
        return None
    for home in homes:
        prefs = str(home / "prefs")
        if after == prefs or (after.startswith(prefs) and after[len(prefs)].isspace()):
            return home, before
    return None


def _ps_start_time(pid: int) -> tuple[str, float] | None:
    started = subprocess.run(
        ["ps", "-p", str(pid), "-o", "lstart="],
        capture_output=True, text=True, errors="replace", timeout=30,
    )
    process_start = started.stdout.strip()
    if started.returncode != 0 or not process_start:
        return None
    epoch = datetime.strptime(process_start, "%a %b %d %H:%M:%S %Y").timestamp()
    return process_start, epoch


def _stage_guest(pid: int, args: str, homes: set[Path]) -> _StageGuest | None:
    run_dir = _slot_run_dir(args)
    if run_dir is not None and (run_dir / "launch").is_file():
        try:
            launch = _record(run_dir / "launch", {"env", "binary", "prefs"})
            if _launch_home(launch.get("env", "")) not in homes:
                return None
            # A media reference cannot confer ownership. Bind the current process to
            # its exact config and live slot lease; stale run records alone never do.
            if (launch.get("prefs") != str(run_dir / "prefs")
                    or not launch.get("binary")
                    or not args.startswith(launch["binary"] + " --config ")):
                return None
            lease = _record(run_dir.parents[1] / "lease",
                            {"emu_pid", "wrapper_pid", "label", "start", "emu_start", "rundir"})
            numeric = ("emu_pid", "wrapper_pid", "start", "emu_start")
            if any(not lease.get(key, "").isdigit() or int(lease[key]) <= 0 for key in numeric):
                return None
            if (int(lease["emu_pid"]) != pid or lease.get("rundir") != str(run_dir)
                    or not lease.get("label", "").strip()):
                return None
            ps_start = _ps_start_time(pid)
            if ps_start is None:
                return None
            process_start, epoch = ps_start
            # The wrapper publishes emu_start immediately after fork. Refuse missing
            # or inconsistent timestamps instead of accepting a reused PID by name.
            if abs(epoch - int(lease["emu_start"])) > 5:
                return None
            return _StageGuest(pid, run_dir, int(lease["wrapper_pid"]), lease["label"],
                               int(lease["start"]),
                               int(lease["emu_start"]), process_start)
        except (OSError, ValueError, KeyError, IndexError):
            return None

    direct = _direct_vm_home(args, homes)
    if direct is None:
        return None
    home, binary = direct
    try:
        ps_start = _ps_start_time(pid)
        if ps_start is None:
            return None
        process_start, epoch = ps_start
        receipt_path = home / "launch-receipt.json"
        if receipt_path.exists():
            if receipt_path.is_symlink():
                return None
            receipt = json.loads(receipt_path.read_text(encoding="utf-8"))
            if not isinstance(receipt, dict) or receipt.get("schema") != 1:
                return None
            if receipt.get("vmId") != home.name or receipt.get("emulatorPid") != pid:
                return None
            launcher_pid = receipt.get("launcherPid")
            emulator_path = receipt.get("emulatorPath")
            started_ms = receipt.get("startedUnixMs")
            if (type(launcher_pid) is not int or launcher_pid <= 0
                    or not isinstance(emulator_path, str) or not emulator_path
                    or binary != emulator_path
                    or type(started_ms) not in (int, float) or started_ms <= 0):
                return None
            start_s = int(started_ms // 1000)
            if abs(epoch - start_s) > 5:
                return None
            label = str(receipt.get("profile") or "direct-rust").strip() or "direct-rust"
            return _StageGuest(pid, home, launcher_pid, label, start_s, start_s, process_start)
        rom_path = home / "rom-source.json"
        if rom_path.exists():
            if rom_path.is_symlink():
                return None
            rom_receipt = json.loads(rom_path.read_text(encoding="utf-8"))
            if (not isinstance(rom_receipt, dict)
                    or rom_receipt.get("launcher_pid") != pid
                    or type(rom_receipt.get("launched_at_ms")) not in (int, float)
                    or abs(epoch - int(rom_receipt["launched_at_ms"] // 1000)) > 5):
                return None
        return _StageGuest(pid, home, 0, "direct-rust", int(epoch), int(epoch), process_start)
    except (OSError, ValueError, KeyError, IndexError):
        return None


def _stage_guests(library: Path) -> list[_StageGuest]:
    """Owned live slot identities; missing or ambiguous authority is refused."""
    try:
        homes = _library_homes(library.resolve())
    except (OSError, ValueError, TypeError):
        print("cleanup refused: library ownership manifest unavailable or ambiguous", flush=True)
        return []
    listing = subprocess.run(
        ["ps", "-Ao", "pid=,args="],
        capture_output=True, text=True, errors="replace", timeout=30,
    )
    if listing.returncode != 0:
        return []
    found: list[_StageGuest] = []
    for line in listing.stdout.splitlines():
        pid_text, _, args = line.strip().partition(" ")
        if not pid_text.isdigit():
            continue
        guest = _stage_guest(int(pid_text), args.lstrip(), homes)
        if guest is not None:
            found.append(guest)
    return found


def stage_leftovers(library: Path) -> list[int]:
    """PIDs bound to this library's VM HOME and exact live slot identity."""
    return [guest.pid for guest in _stage_guests(library)]


def _stage_guest_current(guest: _StageGuest, library: Path) -> bool:
    # Re-read authority immediately before EVERY signal, including the delayed
    # fallback. Slot turnover or PID reuse during the settle window is foreign.
    return guest in _stage_guests(library)


def process_is_alive(pid: int) -> bool:
    try:
        os.kill(pid, 0)
        return True
    except ProcessLookupError:
        return False
    except PermissionError:
        return True


def reap_stage_leftovers(library: Path, *, settle: float = 45.0) -> None:
    """Stop guests this run leaked, asking Classic Mac OS to shut down before killing it.

    SIGTERM leaves the guest volume dirty. Mac OS then runs a disk repair on the NEXT boot,
    which pushes time-to-desktop from ~50s out to ~94s and can park the boot on a confirmation
    dialog until someone accepts it. So a reap after a failure was quietly making the next run
    slower and less predictable -- the gate degrading its own precondition, one failure at a time.

    SIGUSR1 is the emulator's authentic guest-shutdown request, the same one `stop_authentically`
    uses. Ask first, wait, and only then insist. A guest wedged on a dialog will not honour it,
    which is exactly why the SIGTERM fallback stays.
    """
    guests = _stage_guests(library)
    if not guests:
        return
    for guest in guests:
        pid = guest.pid
        if not _stage_guest_current(guest, library):
            continue
        try:
            os.kill(pid, signal.SIGUSR1)
            print(f"asked leaked emulator pid={pid} to shut down cleanly "
                  f"(this run's library only)", flush=True)
        except (ProcessLookupError, PermissionError):
            pass

    deadline = time.monotonic() + settle
    while time.monotonic() < deadline:
        if not any(process_is_alive(guest.pid) for guest in guests):
            print("leaked guests shut down cleanly; next boot skips the disk repair", flush=True)
            return
        time.sleep(0.5)

    for guest in guests:
        pid = guest.pid
        if not _stage_guest_current(guest, library) or not process_is_alive(pid):
            continue
        try:
            os.kill(pid, signal.SIGTERM)
            print(f"pid={pid} did not shut down within {settle:.0f}s; terminated "
                  f"(its next boot will run a disk repair)", flush=True)
        except (ProcessLookupError, PermissionError):
            pass


def resume_hint(stage: Stage, library: Path, work: Path, machine_type: str = "desktop") -> str:
    """How to retry after `stage` failed — which is not always "run that stage again".

    `install` consumes a freshly created VM and, via Mark as Installed, rewrites the very storage
    roles it requires on entry. Re-running it against the library it already installed into dies
    in two seconds with "packaged create did not preserve explicit native storage roles". Printing
    that command as the way forward sends you to a failure that looks like a new bug and is only
    the hint being wrong.

    `--work` matters as much as `--library`. Some preconditions live in the work directory, not
    the VM: `return` attaches the shared folder as `<work>/shared` and writes that path into the
    VM's prefs, and `shared-folder` then requires the prefs to name ITS OWN run's path. A resume
    that lets the work directory default mints a new one and dies in zero seconds on "packaged
    setter did not persist one canonical ExtFS path" -- which reads as a broken setter and is
    only the resumed run looking at the previous run's folder.
    """
    if stage.name == "unclassic":
        return ("Retry the same --stage unclassic invocation with the original NS_UNCLASSIC_KIT, "
                "--package-binary built with ui-test and unclassic-dev, --library and --work. "
                "The standard make target rebuilds without the private integration.")
    make = f"make -C {Path(__file__).resolve().parent.parent} e2e-golden-path"
    machine_arg = " --machine-type laptop" if machine_type == "laptop" else ""
    if not stage.resumable_in_place:
        return (f"`{stage.name}` cannot re-run against a library it already changed — it needs a "
                f"freshly created Mac. Start the chain over:\n  {make} GOLDEN_ARGS=\"--all{machine_arg}\"\n"
                f"(the library it failed in is still at {library} if you want to inspect it)")
    return (f"re-run just this stage (make rebuilds the app first):\n"
            f'  {make} GOLDEN_ARGS="--stage {stage.name}{machine_arg} --library {library} --work {work}"')


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--list", action="store_true", help="print the stages and exit")
    parser.add_argument("--stage", action="append", default=[], metavar="NAME",
                        help="run one stage (repeatable); needs --library unless it is `create`")
    parser.add_argument("--all", action="store_true", help="run the standard stages in order")
    parser.add_argument("--library", type=Path, help="an existing VM library to work against")
    parser.add_argument("--work", type=Path)
    parser.add_argument("--iso", type=Path)
    parser.add_argument("--package-binary", type=Path)
    parser.add_argument("--emulator", type=Path)
    parser.add_argument("--machine-type", choices=("desktop", "laptop"),
                        help="machine profile to exercise (default: desktop for create; saved type on resume)")
    # #2681: "Remember PRAM settings" is ticked by default in the wizard. `off` makes the
    # create stage untick it, so the same journey can be run on both product states.
    parser.add_argument("--native-nvram", choices=("on", "off"), default="on",
                        help="Remember PRAM settings in the create wizard (default: on)")
    args = parser.parse_args(argv)

    if args.list:
        print("golden path stages, in order:\n")
        for stage in STAGES:
            print(f"  {stage.name:<20} {stage.summary}")
        print("\nrun one:  --stage NAME --library PATH        standard chain:  --all")
        return 0

    unknown = [name for name in args.stage if name not in STAGE_NAMES]
    if unknown:
        parser.error(f"unknown stage(s): {', '.join(unknown)}. Known: {', '.join(STAGE_NAMES)}")
    if not args.all and not args.stage:
        parser.error("choose --all, or --stage NAME (see --list)")

    if "unclassic" in args.stage and (args.all or len(args.stage) != 1 or not os.environ.get("NS_UNCLASSIC_KIT")):
        parser.error("--stage unclassic needs NS_UNCLASSIC_KIT and must run alone on a provisioned library")
    selected = DEFAULT_STAGES if args.all else tuple(s for s in STAGES if s.name in args.stage)
    if selected[0].name != "create" and args.library is None:
        parser.error(f"--stage {selected[0].name} needs --library: it runs against the Mac an "
                     f"earlier stage created")

    import run_native_atapi_install as native      # noqa: PLC0415 -- see the note by the imports
    import run_siliconsheep_install as installer    # noqa: PLC0415
    package_binary = (args.package_binary or installer.PACKAGED_BINARY).resolve()
    emulator = (args.emulator or installer.EMULATOR).resolve()

    work = (args.work or Path(f"/tmp/golden-path-{os.getpid()}")).resolve()
    library = (args.library or (work / "VMs")).resolve()
    machine_type = (args.machine_type or "desktop" if selected[0].name == "create"
                    else resume_machine_type(library, args.machine_type))
    library.mkdir(parents=True, exist_ok=True)
    artifacts = work / "artifacts"
    artifacts.mkdir(parents=True, exist_ok=True)

    iso = (args.iso or native.resolve("iso-922")).resolve()
    if not iso.exists():
        raise GoldenPathError(f"the 9.2.2 installer is not available at {iso}. "
                              f"Run `sheep doctor` to see which tiers this machine can run.")

    base_env = {
        **os.environ,
        "NS_SILICONSHEEP_UI_TEST_BINARY": str(package_binary),
        "NS_SILICONSHEEP_UI_TEST_LIBRARY": str(library),
        "NS_SILICONSHEEP_UI_TEST_ISO": str(iso),
        "NS_SLOT_BINARY": str(emulator),
        "NS_SILICONSHEEP_UI_TEST_NATIVE_NVRAM": args.native_nvram,
        "NS_SILICONSHEEP_UI_TEST_MACHINE_TYPE": machine_type,
        # Isolate default-on SheepSSL CA state per golden-path work dir (#3757).
        "NS_SHEEPSSL_DIR": os.environ.get("NS_SHEEPSSL_DIR") or str(work / "sheepssl"),
    }

    timings: list[dict[str, object]] = []
    receipt = {"library": str(library), "nativeNvram": args.native_nvram,
               "machineType": machine_type, "stages": timings}
    for stage in selected:
        print(f"\n=== {stage.name} — {stage.summary}", flush=True)
        started = time.monotonic()
        started_utc = datetime.now(timezone.utc).isoformat(timespec="seconds")
        try:
            require_host_desktop(stage)
            run_stage(stage, base_env=base_env, library=library, work=work, iso=iso,
                      package_binary=package_binary, emulator=emulator)
        except StageUnmeasured as refusal:
            elapsed = time.monotonic() - started
            reason = refusal.reason
            timings.append({"stage": stage.name, "seconds": round(elapsed, 1),
                            "startedUtc": started_utc,
                            "endedUtc": datetime.now(timezone.utc).isoformat(timespec="seconds"),
                            "verdict": "UNMEASURED", "reason": reason})
            # Not a FAIL: a measured host condition (a hidden window, or a shutdown still
            # progressing at its cap on a loaded host) means the guest was not measured. Say
            # so in the words a reader scans for, then stop the chain. Never a PASS.
            if reason == HOST_LOCK_REASON:
                print(f"\nUNMEASURED: host desktop locked (current-user console) -- unlock and "
                      f"rerun from stage `{stage.name}` ({refusal})", flush=True)
            elif reason == "native-nvram-witness":
                print(f"\nUNMEASURED: native NVRAM evidence unavailable: {refusal}", flush=True)
            elif reason == "webdriver-port-unavailable":
                print(f"\nUNMEASURED: {refusal}", flush=True)
            else:
                print(f"\nUNMEASURED: {refusal} -- rerun on a quieter host; the stage's "
                      f"shutdown receipts record load and progress", flush=True)
            reap_stage_leftovers(library)
            print(resume_hint(stage, library, work, machine_type), flush=True)
            (artifacts / "golden-path.json").write_text(
                json.dumps({**receipt, "verdict": "UNMEASURED", "reason": reason,
                            "unmeasuredStage": stage.name}, indent=2) + "\n")
            # Last verdict line; tools/gates.sh scores the gate UNMEASURED from it.
            print(f"{VERDICT_PREFIX} UNMEASURED {reason} stage={stage.name}",
                  flush=True)
            return UNMEASURED_EXIT
        except GoldenPathError as error:
            elapsed = time.monotonic() - started
            timings.append({"stage": stage.name, "seconds": round(elapsed, 1),
                            "startedUtc": started_utc,
                            "endedUtc": datetime.now(timezone.utc).isoformat(timespec="seconds"),
                            "verdict": "FAIL"})
            # Name the stage AND how to resume from it: the value of stages is not having to
            # repeat the twenty minutes that already passed.
            print(f"\nFAIL at stage `{stage.name}` after {elapsed:.0f}s: {error}", flush=True)
            # Only on failure. Stages hand a running guest to the next one, so reaping after a
            # PASS would kill a Mac the chain still needs; after a failure the chain stops here
            # anyway, and what is left behind would otherwise occupy a slot for the next attempt.
            reap_stage_leftovers(library)
            # Route the resume through make, not through this script directly. The make target
            # rebuilds the SheepStation bundle first; calling the script by hand skips that and
            # silently tests the previous build, which cost a full debugging round when a UI fix
            # "did not work" because the binary under test predated it.
            print(resume_hint(stage, library, work, machine_type), flush=True)
            (artifacts / "golden-path.json").write_text(
                json.dumps({**receipt, "verdict": "FAIL", "failedStage": stage.name}, indent=2) + "\n")
            print(f"{VERDICT_PREFIX} FAIL stage={stage.name}", flush=True)
            return 1
        elapsed = time.monotonic() - started
        timings.append({"stage": stage.name, "seconds": round(elapsed, 1),
                        "startedUtc": started_utc,
                        "endedUtc": datetime.now(timezone.utc).isoformat(timespec="seconds"),
                        "verdict": "PASS"})
        print(f"--- {stage.name} passed in {elapsed:.0f}s", flush=True)

    total = sum(float(t["seconds"]) for t in timings)
    (artifacts / "golden-path.json").write_text(
        json.dumps({**receipt, "verdict": "PASS", "totalSeconds": round(total, 1)}, indent=2) + "\n")
    print(f"\nPASS — {len(selected)} stage(s) in {total/60:.1f} min")
    print(f"evidence: {artifacts / 'golden-path.json'}")
    print(f"{VERDICT_PREFIX} PASS", flush=True)
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except GoldenPathError as error:
        print(f"golden path: {error}", file=sys.stderr)
        raise SystemExit(1)
