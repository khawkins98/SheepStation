#!/usr/bin/env python3
"""Run one named packaged-WebView variation against an isolated Mac (#830)."""
from __future__ import annotations

import argparse
import contextlib
import hashlib
import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import time
import traceback
from dataclasses import dataclass
from pathlib import Path


HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent
SILICONSHEEP = REPO / "SheepStation"


class VariationError(RuntimeError):
    pass


class IsolationFailure(VariationError):
    """#3712: the run wrote into the real staged cache. A harness verdict, never a product one."""


@dataclass(frozen=True)
class Variation:
    summary: str
    needs_guest: bool = True
    needs_iso: bool = False
    needs_exchange: bool = False
    boot_log_timeout: float = 45.0
    coordinate_busy_host: bool = False
    qualifies_navigation: bool = True


# These are deliberately variations, not golden-path stages. Each has a stable command, but none
# silently enlarges `make e2e-golden-path` with extra guest boots or experimental configuration.
VARIATIONS: dict[str, Variation] = {
    "ati-resize": Variation("resize and interact through the native ATI Console", qualifies_navigation=False),
    "standard-resize": Variation("choose resolutions through the Standard Display Console", qualifies_navigation=False),
    "ati-settings": Variation("persist each packaged graphics choice", needs_guest=False),
    "host-3d-policy": Variation(
        "launch packaged Automatic and CPU-only host 3D policy",
        boot_log_timeout=1800.0,
        coordinate_busy_host=True,
    ),
    # Completion drives host controls; Finder navigation is unrelated and can be blocked by a
    # legitimate open window in an otherwise qualified source disk.
    "install-completion": Variation("eject the installer and automatically start the installed disk",
                                    needs_iso=True, qualifies_navigation=False),
    "launch-recovery": Variation("keep an asynchronous start failure durable and retryable"),
    # No guest navigation: the phase observes launcher admission, not the Finder.
    "admission-wait": Variation(
        "show, bound, cancel and refuse the app's boot-admission wait on private lock roots",
        qualifies_navigation=False),
    # #3013: needs an as-installed source (--guest-su-schedule as-installed) and the declared
    # NS_RTC_EPOCH clock diagnostic plus NS_SHUTDOWN_STALL_EXPECT=stall|healthy in the environment.
    "shutdown-stall": Variation(
        "show the stalled Shut Down notice (or none for a healthy Shut Down) and Force Stop it",
        qualifies_navigation=False),
    "console-optical": Variation("insert, use, and eject optical media through the Console", needs_iso=True),
    "console-exchange": Variation("observe a guest-authored Exchange Disk copy", needs_exchange=True),
    "console-routing": Variation("isolate two live Consoles and their input/window state"),
    "console-settings": Variation(
        "split settings by state against a live guest, and prove the drawer leaves it usable"),
    "console-performance": Variation("verify transport ownership and record diagnostic CPU samples"),
}

# Both aliases remain accepted by smoke.spec.ts for focused debugging. They do not own separate
# runners because the named owner executes the same test body plus stronger assertions.
SUPERSEDED_PHASES = {
    "console-close": "return",
    "console-live": "console-interaction",
}

# A zero WDIO status is not sufficient: Mocha deliberately exits zero when every test is skipped.
# Each owned phase must publish evidence from inside its selected body so a selector/config drift
# cannot turn an all-skipped invocation into a variation PASS.
PHASE_EVIDENCE = {
    "ati-settings": "ati-settings.json",
    "ati-resize": "console-interaction.json",
    "standard-resize": "console-interaction.json",
    "host-3d-policy": "host-3d-policy.json",
    "install-completion": "install-completion.json",
    "launch-recovery": "launch-recovery.json",
    "admission-wait": "admission-wait.json",
    "shutdown-stall": "shutdown-stall.json",
    "console-optical": "console-optical.json",
    "console-exchange": "console-exchange-activity.json",
    "console-routing": "console-routing-window-scoping.json",
    "console-settings": "console-settings.json",
    "console-performance": "console-performance.json",
}


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for chunk in iter(lambda: source.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def write_ui_fixture(library: Path) -> None:
    """Create the smallest real profile that can exercise Configuration persistence."""
    vm_id = "webview-variation.sheepvm"
    vm_home = library / vm_id
    vm_home.mkdir(parents=True)
    (library / "vms.json").write_text(json.dumps([{
        "id": vm_id,
        "name": "WebView Variation",
        "rom_path": "",
        "ram_mb": 256,
        "disk_paths": [],
        "cd_path": "",
        "screen": "win/800/600",
        "machine_target": "newworld",
        "ati_graphics": False,
        "r100_graphics": False,
    }], indent=2) + "\n")
    (vm_home / "prefs").write_text(
        "machine newworld\nramsize 268435456\nscreen win/800/600\n"
        # Native ATI and Follow Window Size are deliberately incompatible product choices. This
        # fixture isolates adapter persistence, so pin resize off instead of asking the command to
        # reject the very transition the phase is meant to exercise.
        "hardcursor true\ndynamic_resize false\nvideo_mode_list full\n"
    )


def prepare_guest_fixture(
    work: Path,
    source: Path,
    package_binary: Path,
    emulator: Path,
    variation: Variation,
) -> tuple[Path, str]:
    # Import through the production acceptance boundary instead of pointing a WebDriver run at a
    # maintainer's master disk. SheepStation owns the resulting managed copy, so every phase may
    # write, duplicate, restart, or fail without changing the source fixture.
    from sse2e import siliconsheep  # noqa: PLC0415 -- `--list` needs no e2e virtualenv
    import run_siliconsheep_exchange_disk as exchange  # noqa: PLC0415
    import run_siliconsheep_import as imported  # noqa: PLC0415
    import run_siliconsheep_install as installer  # noqa: PLC0415
    import run_siliconsheep_optical as optical  # noqa: PLC0415

    library = work / "VMs"
    adapter = siliconsheep.PackagedAcceptance(package_binary, library, emulator=emulator)
    plan = adapter.import_plan(source)["plan"]
    if not plan.get("canCompleteSafely") or plan.get("logicalBytes") != source.stat().st_size:
        raise VariationError("packaged capacity plan did not authorize the exact installed source")
    request = work / "create.json"
    imported.create_request(request, source)
    created = adapter.create(request)["profile"]
    vm_id = str(created["id"])
    # Pin WebView variations off so SheepSSL default-on stays scoped to golden path & SheepSSL lanes (#3757).
    adapter.set_sheepssl(vm_id, "off")
    vm_home = library / vm_id
    ui = work / "qualification-ui"
    ui.mkdir()

    # A managed import deliberately begins as target-pending: SheepStation promotes it only after a
    # real Finder READY. Do that qualification through the existing packaged lifecycle instead of
    # forging `newworld_boot_role=installed` in JSON. The selected WebDriver phase then starts from
    # the same verified state a returning user has, and owns only its own observable.
    declared_vnc_port = optical.isolate_vnc_port(vm_home)
    try:
        exchange.qualify_imported_vm(
            adapter, vm_id, vm_home, ui, declared_vnc_port,
            # This two-boot functional phase accepts a busy host, but it must still queue behind
            # a timing batch that owns the coordinator. The slot wrapper waits up to 30 minutes;
            # give its authoritative boot-log link the same bound instead of reporting a false
            # setup failure after 45 seconds while the wrapper is correctly waiting.
            boot_log_timeout=variation.boot_log_timeout,
            focus_desktop=variation.qualifies_navigation,
        )
    finally:
        installer.cleanup_active_launches()
    if variation.needs_exchange:
        adapter.create_exchange(vm_id)
        seed = work / "ns570-exchange-activity.bin"
        seed.write_bytes((b"NewSheep WebView Exchange activity proof\r" * 4096))
        adapter.import_exchange(vm_id, seed)
    return library, vm_id


def su_import_source(source: Path, work: Path, mode: str) -> tuple[Path, dict | None]:
    """The disk this run imports: the source itself, or a per-run clone with Software Update off.

    WHY (technical, #3011): the import-source disk schedules Mac OS 9's weekly Software Update
    check (Saturday from 18:07 local); while its Engine runs the guest abandons Shut Down and the
    first-boot assistant probe misreads the desktop. Importing a per-run APFS clone whose 'scpp'
    weekday mask is cleared (sse2e/guest_software_update.py) keeps the real date and every other
    byte. WHY (plain): the lane failed every Saturday evening for a Mac OS feature.
    The source is never written; its sha256 is still compared after the run.
    """
    if mode != "off":
        return source, None
    from sse2e import guest_software_update as gsu  # noqa: PLC0415

    clone = work / "import-source-su-off.dsk"
    # APFS clone only, like the apps lane: a full 2 GiB copy fallback filled the disk this week,
    # so a volume without clonefile refuses instead. The caller deletes the clone after import.
    if subprocess.run(["cp", "-c", str(source), str(clone)], capture_output=True).returncode != 0:
        clone.unlink(missing_ok=True)
        raise VariationError("--guest-su-schedule off needs an APFS clone (cp -c) of the source "
                             "next to the work directory; refusing a full copy")
    try:
        return clone, gsu.apply_off(clone, source=source)
    except gsu.ScheduleError as exc:
        clone.unlink(missing_ok=True)
        raise VariationError(f"--guest-su-schedule off could not be applied: {exc}") from None


def su_schedule_token(mode: str, edit: dict | None) -> str:
    from sse2e import guest_software_update as gsu  # noqa: PLC0415

    if mode == "off" and edit is None:
        return "su_schedule=off-not-applied"
    return gsu.summary_token(edit)


def private_admission_env(work: Path) -> dict[str, str]:
    """Boot-admission roots for the admission-wait phase (#2979), all inside `work`.

    WHY (technical): the phase must fill the token cap and hold it to make the app wait, time out
    and cancel. Doing that on the host's real /tmp roots would queue or refuse every other agent's
    boot (#2953/#2968). Plain terms: the test's pretend "other Mac" must live in its own sandbox.
    NS_BOOT_SHARED_MAX=2 lets one fixture process fill the cap with two tokens and still leaves a
    free slot beside a dead token for the crashed-Mac scenario. NS_BOOT_ADMITTED is cleared
    (empty) because `make` runs this runner under a real shared token, which the app's boots
    would otherwise inherit and pass straight through without consulting these roots. The
    phase therefore occupies exactly that one real token, one guest at a time. What this does
    NOT establish: behaviour against the real roots or other accounts' tokens.
    """
    roots = work / "admission-roots"
    roots.mkdir(parents=True, exist_ok=True)
    return {
        "NS_BOOT_LOCK_ROOT": str(roots / "lock"),
        "NS_BOOT_SHARED_ROOT": str(roots / "shared"),
        "NS_BOOT_LOCK_RECLAIMS": str(roots / "reclaims"),
        "NS_BOOT_SHARED_MAX": "2",
        "NS_BOOT_ADMITTED": "",
    }


def pass_line(phase: str, elapsed: float, needs_guest: bool, mode: str, edit: dict | None) -> str:
    """The one PASS line this runner prints; it always names the Software Update step."""
    token = su_schedule_token(mode, edit) if needs_guest else "su_schedule=no-guest"
    return f"PASS: WebView variation {phase} ({elapsed:.1f}s) {token}"


def run_wdio(env: dict[str, str]) -> None:
    # #3683: claim this run's own embedded-WebDriver port (held until this process exits) so a
    # parallel WebView run cannot hand its session to our app, or ours to its app.
    from sse2e import ports  # noqa: PLC0415

    try:
        wdio_env = ports.with_webdriver_port(env)
    except ports.PortUnavailable as exc:
        raise VariationError(str(exc)) from None
    completed = subprocess.run(
        ["pnpm", "exec", "wdio", "run", "test/webview/wdio.conf.ts"],
        cwd=SILICONSHEEP,
        env=wdio_env,
    )
    if completed.returncode != 0:
        raise VariationError(f"WebDriver phase exited {completed.returncode}")


def _validate_shutdown_stall_env() -> str | None:
    """Validate shutdown-stall clock/expectation env vars before any coordinator or boot work."""
    stall_expect = os.environ.get("NS_SHUTDOWN_STALL_EXPECT", "")
    rtc_epoch = os.environ.get("NS_RTC_EPOCH", "")
    problems: list[str] = []
    if stall_expect not in ("stall", "healthy"):
        problems.append(
            f"NS_SHUTDOWN_STALL_EXPECT must be 'stall' or 'healthy' (got {stall_expect!r})"
        )
    if not (
        rtc_epoch.isascii()
        and rtc_epoch.isdigit()
        and str(int(rtc_epoch)) == rtc_epoch
        and 0 <= int(rtc_epoch) <= 0xFFFFFFFF
    ):
        problems.append(
            f"NS_RTC_EPOCH must be a decimal Mac-seconds integer in [0, 4294967295] (got {rtc_epoch!r})"
        )
    if not problems:
        return None
    return (
        "UNMEASURED: WebView variation shutdown-stall requires "
        "NS_SHUTDOWN_STALL_EXPECT=stall|healthy and numeric NS_RTC_EPOCH "
        f"({'; '.join(problems)})"
    )


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--list", action="store_true", help="list named variations and exit")
    parser.add_argument("--phase", choices=tuple(VARIATIONS))
    parser.add_argument("--work", type=Path)
    parser.add_argument("--source", type=Path)
    parser.add_argument("--iso", type=Path)
    parser.add_argument("--package-binary", type=Path)
    parser.add_argument("--emulator", type=Path)
    parser.add_argument("--attempt-child", action="store_true", help=argparse.SUPPRESS)
    parser.add_argument("--guest-su-schedule", choices=("off", "as-installed"), default="off",
                        help="#3011: 'off' (default) imports a per-run clone of the source whose "
                             "scheduled Software Update is cleared; 'as-installed' imports the "
                             "source unedited")
    args = parser.parse_args(argv)

    if args.list:
        for name, variation in VARIATIONS.items():
            kind = "assets-free" if not variation.needs_guest else "installed 9.2.2 Mac"
            print(f"{name:<22} {kind:<20} {variation.summary}")
        return 0
    if not args.phase:
        parser.error("--phase is required (see --list)")
    if args.phase == "shutdown-stall":
        if args.guest_su_schedule != "as-installed":
            # The phase needs the guest's own schedule; a cleared copy cannot show the stall (#3013).
            parser.error("--phase shutdown-stall requires --guest-su-schedule as-installed")
        env_problem = _validate_shutdown_stall_env()
        if env_problem is not None:
            print(env_problem, flush=True)
            return 4

    # The assets-free representative phase runs through the shared attempt envelope. Its real
    # WebDriver product evidence is authored inside the attempt-private roots; the parent only
    # indexes that one attempt and therefore cannot donate an older phase file to a retry.
    if args.phase == "ati-settings" and not args.attempt_child:
        from sse2e.phase_attempt import run_phase  # noqa: PLC0415

        run_root = (args.work or Path(tempfile.mkdtemp(
            prefix="webview-ati-settings-parent-")) / "run").resolve()
        command = [sys.executable, str(Path(__file__).resolve()), "--phase", args.phase,
                   "--attempt-child"]
        if args.package_binary:
            command += ["--package-binary", str(args.package_binary)]
        if args.emulator:
            command += ["--emulator", str(args.emulator)]
        summary = run_phase(run_root, "webview-ati-settings", command,
                            timeout=180.0, output=sys.stdout)
        selected = summary["attempts"][-1]
        print(f"attempt evidence: {run_root / 'attempt-index.json'}", flush=True)
        return 0 if selected["verdict"] == "PASS" else 1

    # Import lazily so `--list` and the ownership unit test work before the e2e environment exists.
    import run_siliconsheep_import as imported  # noqa: PLC0415
    import run_siliconsheep_install as installer  # noqa: PLC0415
    import run_golden_path as golden  # noqa: PLC0415

    variation = VARIATIONS[args.phase]
    attempt_child = args.attempt_child
    work = (Path(os.environ["NS_PHASE_APP_DATA"]) if attempt_child else
            (args.work or Path(tempfile.mkdtemp(prefix=f"webview-{args.phase}-")))).resolve()
    work.mkdir(parents=True, exist_ok=True)
    started = time.monotonic()
    print(f"variation work: {work}", flush=True)
    artifacts = (Path(os.environ["NS_PHASE_ARTIFACT_ROOT"])
                 if attempt_child else work / "artifacts")
    artifacts.mkdir(exist_ok=True)
    package_binary = (args.package_binary or installer.PACKAGED_BINARY).resolve()
    emulator = (args.emulator or installer.EMULATOR).resolve()
    source = (args.source or Path(os.environ.get(
        "NS_E2E_NEWWORLD_IMPORT", imported.DEFAULT_SOURCE,
    ))).expanduser().resolve()

    if variation.coordinate_busy_host:
        from run_newworld import HostExclusiveLease  # noqa: PLC0415

        # This is a functional multi-boot assertion, not a timing comparison. Own the same
        # coordinator as timing batches so no foreign emulator can enter between qualification
        # and the two policy launches, but deliberately admit unrelated CPU load. Requiring a
        # quiet window here would let a busy build host starve correctness coverage indefinitely.
        coordinator = HostExclusiveLease(
            idle_seconds=0.0,
            max_other_cpu=100.0,
            wait_seconds=variation.boot_log_timeout,
            admit_busy=True,
        )
    else:
        coordinator = contextlib.nullcontext()

    source_before = ""
    # #3712: listing of the real SheepStation folders, taken right around the WebDriver run.
    from sse2e import app_data_isolation  # noqa: PLC0415

    real_paths = app_data_isolation.real_app_paths()
    su_edit = None
    try:
        with coordinator:
            if variation.needs_guest:
                if not source.is_file():
                    raise VariationError(
                        f"installed 9.2.2 source is absent: {source}; set NS_E2E_NEWWORLD_IMPORT"
                    )
                source_before = sha256(source)
                import_source, su_edit = su_import_source(source, work, args.guest_su_schedule)
                # The firing-time pin belongs to the scored WebView launch. The
                # preliminary import qualification must be able to shut down normally.
                qualification_pin = (os.environ.pop("NS_RTC_EPOCH", None)
                                     if args.phase == "shutdown-stall" else None)
                try:
                    library, vm_id = prepare_guest_fixture(
                        work, import_source, package_binary, emulator, variation,
                    )
                finally:
                    if qualification_pin is not None:
                        os.environ["NS_RTC_EPOCH"] = qualification_pin
                    # The managed library holds its own copy once imported; never keep ours.
                    if import_source != source:
                        import_source.unlink(missing_ok=True)
            else:
                library = work / "VMs"
                library.mkdir()
                write_ui_fixture(library)
                vm_id = "webview-variation.sheepvm"

            if variation.needs_iso:
                iso = (args.iso or installer.resolve_asset("iso-922")).expanduser().resolve()
                if not iso.is_file():
                    raise VariationError(f"optical fixture is absent: {iso}")
            else:
                # wdio.conf requires one path for every phase; a no-optical phase receives an isolated
                # directory, making accidental media use fail rather than inheriting a private shell value.
                iso = library

            env = {
                **os.environ,
                "NS_SILICONSHEEP_UI_TEST_BINARY": str(package_binary),
                "NS_SILICONSHEEP_UI_TEST_LIBRARY": str(library),
                "NS_SILICONSHEEP_UI_TEST_ISO": str(iso),
                "NS_SILICONSHEEP_UI_TEST_PHASE": args.phase,
                "NS_SLOT_BINARY": str(emulator),
                "NS_SHEEPSSL_DIR": os.environ.get("NS_SHEEPSSL_DIR") or str(work / "sheepssl"),
            }
            if args.phase == "admission-wait":
                env.update(private_admission_env(work))
            expected_evidence = artifacts / PHASE_EVIDENCE[args.phase]
            # `--work` intentionally supports a retained diagnostic directory. Remove an older verdict so
            # a retry whose selected test is skipped cannot inherit success from the previous invocation.
            expected_evidence.unlink(missing_ok=True)
            try:
                listener = None
                if attempt_child:
                    # Hold the attempt's declared listener for the whole changed phase. This turns
                    # port ownership into an observed resource, rather than a number reserved during
                    # preflight and silently released before the orchestrator uses it.
                    listener = socket.socket(fileno=int(os.environ["NS_PHASE_LISTENER_FD"]))
                    if listener.getsockname() != ("127.0.0.1", int(os.environ["NS_PHASE_PORT"])):
                        raise VariationError("attempt listener identity changed during handoff")
                    listener.listen(1)
                os.environ["NS_PHASE_CHANGED_STARTED"] = "1"
                # Immediately before WebDriver, not before the lease wait or the fixture boot: the
                # check is about what the app does, and a long window only collects other runs.
                real_before = app_data_isolation.snapshot(real_paths)
                isolation = app_data_isolation.IsolationReport()
                try:
                    run_wdio(env)
                finally:
                    # Runs whether WebDriver passed or failed. The staged ISO copy (~600 MB) and
                    # the app home are per-run and never reused.
                    for refusal in app_data_isolation.cleanup_run_data(work)[1]:
                        print(refusal, flush=True)
                    isolation = app_data_isolation.compare(
                        real_before, app_data_isolation.snapshot(real_paths))
                    for line in isolation.lines():
                        print(line, flush=True)
                if isolation.hard:
                    raise IsolationFailure("\n".join(isolation.lines()))
                if not expected_evidence.is_file():
                    raise VariationError(
                        f"WebDriver exited zero without phase evidence: {expected_evidence} (all tests may be skipped)"
                    )
            except BaseException:
                # Scope cleanup to this isolated library. The shared helper first requests authentic guest
                # shutdown and never searches/kills emulators globally. BaseException is intentional:
                # Ctrl-C during a multi-minute phase must not abandon a live guest on its disposable disk.
                golden.reap_stage_leftovers(library)
                raise
            finally:
                if listener is not None:
                    listener.close()
    except Exception as error:
        if isinstance(error, IsolationFailure):
            # Already printed with its paths; exit as a harness verdict, like admission refusals.
            return 4
        if type(error).__name__ == "BootAdmissionTimeout":
            print(
                f"FATAL-HARNESS: UNMEASURED(boot-admission-timeout): WebView variation "
                f"{args.phase}: {error}",
                flush=True,
            )
            return 4
        raise

    if variation.needs_guest and sha256(source) != source_before:
        raise VariationError("the WebView variation changed its installed source disk")
    elapsed = round(time.monotonic() - started, 1)
    evidence = {
        "verdict": "PASS",
        "verdictScope": "functional",
        "phase": args.phase,
        "tier": "variation",
        "totalSeconds": elapsed,
        "library": str(library),
        "vmId": vm_id,
        "source": {
            "path": str(source),
            "sha256": source_before,
            "unchanged": True,
        } if variation.needs_guest else None,
        "guestSoftwareUpdate": {"mode": args.guest_su_schedule, "edit": su_edit}
        if variation.needs_guest else None,
        "timing": {
            "qualified": False,
            "reason": "no whole-host exclusive lease; CPU samples are diagnostic only",
        } if args.phase == "console-performance" else None,
    }
    evidence_path = artifacts / "webview-variation.json"
    evidence_path.write_text(json.dumps(evidence, indent=2) + "\n")
    if attempt_child:
        Path(os.environ["NS_PHASE_RESULT"]).write_text(json.dumps({
            "schema": 1,
            "attempt_id": os.environ["NS_PHASE_ATTEMPT_ID"],
            "failure_class": "product",
            "changed_phase_started": True,
            "detail": "packaged ati-settings evidence passed inside private attempt roots",
        }) + "\n")
    print(pass_line(args.phase, elapsed, variation.needs_guest, args.guest_su_schedule, su_edit))
    print(f"evidence: {evidence_path}")
    return 0


if __name__ == "__main__":
    try:
        exit_code = main()
    except VariationError as error:
        print(f"webview variation: {error}", file=os.sys.stderr)
        exit_code = 1
    except KeyboardInterrupt:
        print("webview variation: interrupted", file=os.sys.stderr)
        exit_code = 130
    except Exception as error:
        if type(error).__name__ == "GuestSoftwareUpdateStall":
            # #3011: a Shut Down stall with the guest Software Update signature is a non-scored
            # outcome, never PASS. Matched by class name so `--list` keeps working without the
            # e2e virtualenv (run_siliconsheep_install is imported lazily).
            print(f"UNMEASURED(guest-software-update-running): WebView variation: {error}")
            exit_code = 3
        elif type(error).__name__ == "BootAdmissionTimeout":
            print(
                f"FATAL-HARNESS: UNMEASURED(boot-admission-timeout): WebView variation: {error}"
            )
            exit_code = 4
        else:
            # Unexpected setup failures must retain their traceback, but they still need the same
            # hard exit as an acceptance failure because importing vncdotool may have started its
            # reactor.
            traceback.print_exc()
            exit_code = 1
    if "--attempt-child" in sys.argv and os.environ.get("NS_PHASE_RESULT"):
        result_path = Path(os.environ["NS_PHASE_RESULT"])
        if not result_path.exists():
            changed = os.environ.get("NS_PHASE_CHANGED_STARTED") == "1"
            result_path.write_text(json.dumps({
                "schema": 1,
                "attempt_id": os.environ["NS_PHASE_ATTEMPT_ID"],
                "failure_class": "product" if changed else "inconclusive",
                "changed_phase_started": changed,
                "detail": ("packaged ati-settings phase failed after its product boundary"
                           if changed else "packaged ati-settings setup failed before product"),
            }) + "\n")
    # vncdotool starts a non-daemon Twisted reactor even on some failed connects. The shared hard
    # exit is mandatory for e2e entry points; normal SystemExit can print a verdict and then hang.
    from sse2e import harness
    harness.hard_exit(exit_code)
