#!/usr/bin/env python3
"""Native-NVRAM product regression lane; owned typed creation, no retained adapters.

All state lives under a new artifact directory. Guest writes come only from
Appearance UI; fault injection changes stopped private test Stores explicitly.
"""
from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import stat
import subprocess
import sys
import tempfile
import time
import uuid
from pathlib import Path

import run_hilite_persistence as hilite
import run_installed_target_check as health
import run_newworld
from sse2e.harness_boot import TEST_BOOT_ARG, mark_test_boot  # noqa: E402,F401
from sse2e import fast_path, guest_software_update as gsu, modal_alert, native_nvram
from sse2e.nvram_lane import Monitor, handoff
from sse2e import nvram_storage as storage

HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent
BINARY = HERE.parent / "src/Unix/SheepShaver"
STAGES = ("health", "green", "black", "crash", "one-bank", "both-banks",
          "missing-store", "host-corruption", "legacy-no-import", "wire-off", "reset")
REFUSALS = {"both-banks", "missing-store", "host-corruption"}
LAVENDER, GREEN, BLACK = "ccccccccffff", "ccccffff6666", "000000000000"
LEGACY_XPRAM_NAME = ".sheepshaver_nvram"
LEGACY_CONTRAST_COLORS = ("Azul", "Green")
LEGACY_CONTRAST_RGB = GREEN
LEGACY_RECEIPT_NAME = "legacy-contrast.json"
LEGACY_XPRAM_MAX_BYTES = 1024 * 1024


def write(path: Path, value):
    path.write_text(json.dumps(value, indent=2, default=str)+"\n")


def aggregate(outcomes: list[dict]) -> tuple[str, int]:
    """A later PASS cannot erase an earlier failed or unmeasured stage."""
    codes = [item["exit"] for item in outcomes]
    if any(code not in (0, 2, 3) for code in codes):
        return "FAIL", 1
    if not codes or any(code in (2, 3) for code in codes):
        return "UNMEASURED", 3
    return "PASS", 0


def fatal_guest(artifacts: Path) -> bool:
    """Positive errors in this stage's bound, retained logs stop independent boots."""
    pattern = re.compile(r"AF0-LIVE .*to=(?!0000|ffff)[0-9a-f]{4}|EXC-NK FATAL", re.I)
    return any(pattern.search(path.read_text(errors="replace"))
               for path in artifacts.glob("**/leases/[0-9]*/run/boot.log"))


def native_reading(reading: dict):
    service = reading.get("native_service") or {}
    value = service.get("valueHex", "")
    if service.get("status") != "readable" or len(value) != 8 or int(value, 16) == 0:
        raise hilite.HarnessRefusal("native service is not positively readable/nonzero")
    if reading.get("dserr") != "0000":
        raise hilite.GuestFailure("native stage needs an actual clean DSErrCode reading")


def health_driver(run, name: str):
    run.launch(name)
    reading = run.read(name)
    modal = modal_alert.classify(run.snapshot_cache).__dict__
    if name != "legacy-off":
        native_reading(reading)
    run.shutdown(name)
    text = run.finish_text()
    verdict, reasons = health.judge(text, dserr=health._screen_verdict().dserr_from_log(text),
                                    modal=modal)
    run.result.setdefault("health", []).append({"verdict": verdict, "reasons": reasons})
    if verdict != "PASS":
        raise hilite.GuestFailure("health judge: " + "; ".join(reasons))
    return reading


def crash_driver(run, monitor, state: Path, identity: str, root: Path):
    run.launch("boot")
    initial = run.read("initial")
    native_reading(initial)
    run.open_appearance()
    for color in ("Azul", "Green"):
        selected = run.select_color(color)
        if not selected["converged"]:
            raise hilite.GuestFailure(f"crash colour {color} did not converge")
    run.close_appearance()
    reading = run.read("before-crash")
    native_reading(reading)
    if reading["hiliteRGB"] != GREEN:
        raise hilite.GuestFailure("crash milestone was not actual guest Green")
    before = state.read_bytes()
    (root / "before-crash.v1").write_bytes(before)
    monitor.kill(run.guard)
    code = run.proc.wait(timeout=60)
    run.reader.thread.join(timeout=5)
    text = run.boot_log.read_text(errors="replace")
    if code == 0 or hilite.POWERDOWN_ACK in text or hilite.RESET_ACK in text:
        raise hilite.GuestFailure("intentional SIGKILL was not an unclean guest exit")
    after = state.read_bytes()
    (root / "after-crash.v1").write_bytes(after)
    decoded = storage.decode(after, identity)
    if decoded["hiliteRGB"] not in (storage.decode(before, identity)["hiliteRGB"], GREEN):
        raise hilite.GuestFailure("crash Store is neither old nor complete Green")
    recovered = health_driver(run, "crash-recovery")
    if recovered["hiliteRGB"] not in (initial["hiliteRGB"], GREEN):
        raise hilite.GuestFailure("crash guest readback is neither old nor new")
    run.result["crash"] = {"exit": code, "store": decoded, "recovery": recovered}


def authenticate_legacy_store(home: Path) -> dict:
    """Read and hash one bounded regular legacy XPRAM file without following symlinks."""
    path = home / LEGACY_XPRAM_NAME
    fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_CLOEXEC | os.O_NONBLOCK)
    with os.fdopen(fd, "rb") as stream:
        meta = os.fstat(stream.fileno())
        if (not stat.S_ISREG(meta.st_mode) or meta.st_nlink != 1
                or meta.st_size <= 0 or meta.st_size > LEGACY_XPRAM_MAX_BYTES):
            raise ValueError("legacy XPRAM witness needs one bounded non-empty regular file")
        raw = stream.read(LEGACY_XPRAM_MAX_BYTES + 1)
    if len(raw) != meta.st_size:
        raise ValueError("legacy XPRAM changed while reading")
    return {"path": str(path), "size": len(raw), "sha256": storage.sha(raw)}


def legacy_contrast_driver(run) -> dict:
    """Establish a contrasting non-lavender highlight via genuine guest Appearance UI."""
    run.launch("boot")
    initial = run.read("legacy-initial")
    if hilite.dserr_error(initial.get("dserr")):
        raise hilite.GuestFailure(f"legacy initial DSErrCode {initial.get('dserr')}")
    run.open_appearance()
    for color in LEGACY_CONTRAST_COLORS:
        selected = run.select_color(color)
        if not selected.get("converged"):
            raise hilite.GuestFailure(f"legacy contrast colour {color} did not converge")
    run.close_appearance()
    reading = run.read("legacy-selected")
    modal = modal_alert.classify(run.snapshot_cache).__dict__
    if hilite.dserr_error(reading.get("dserr")):
        raise hilite.GuestFailure(f"legacy selected DSErrCode {reading.get('dserr')}")
    rgb = reading.get("hiliteRGB")
    if not rgb or rgb == LAVENDER:
        raise hilite.GuestFailure(
            f"legacy phase did not establish a contrasting non-lavender highlight: {rgb!r}"
        )
    if rgb != LEGACY_CONTRAST_RGB:
        raise hilite.GuestFailure(
            f"legacy phase readback {rgb!r} did not match selected Green ({LEGACY_CONTRAST_RGB})"
        )
    run.shutdown("legacy-off")
    text = run.finish_text()
    verdict, reasons = health.judge(
        text,
        dserr=health._screen_verdict().dserr_from_log(text),
        modal=modal,
    )
    run.result.setdefault("health", []).append({"verdict": verdict, "reasons": reasons})
    if verdict != "PASS":
        raise hilite.GuestFailure("health judge: " + "; ".join(reasons))
    wire = native_nvram.witness(text, "off")
    run.result["wire_witness"] = wire
    if not wire["ok"]:
        raise hilite.GuestFailure(f"legacy phase wire witness failed: {wire['reason']}")
    try:
        legacy_store = authenticate_legacy_store(run.home)
    except (OSError, ValueError) as exc:
        raise hilite.GuestFailure(
            f"legacy phase did not produce an authenticated {LEGACY_XPRAM_NAME}: {exc}"
        ) from exc
    record = {
        "initial_hiliteRGB": initial.get("hiliteRGB"),
        "hiliteRGB": rgb,
        "expected_contrast_hiliteRGB": LEGACY_CONTRAST_RGB,
        "contrasts_with_lavender": True,
        "reading": reading,
        "legacy_store": legacy_store,
    }
    run.result["legacy"] = record
    return record


def load_legacy_receipt(receipt_path: Path | None, legacy_home: Path | None) -> tuple[dict, dict]:
    """Authenticate the contrasting legacy receipt and preserved legacy XPRAM bytes."""
    if legacy_home is None:
        raise hilite.HarnessRefusal("native legacy-no-import phase requires --legacy-home")
    legacy_home = legacy_home.resolve()
    if receipt_path is None or not receipt_path.is_file():
        raise hilite.HarnessRefusal(
            "native legacy-no-import phase requires an authenticated --legacy-receipt"
        )
    try:
        receipt = json.loads(receipt_path.read_text())
    except (OSError, ValueError) as exc:
        raise hilite.HarnessRefusal(f"unreadable legacy contrast receipt: {exc}") from exc
    if not isinstance(receipt, dict):
        raise hilite.HarnessRefusal("legacy contrast receipt must be a JSON object")
    schema = receipt.get("schema")
    legacy_rgb = receipt.get("hiliteRGB")
    expected_sha = receipt.get("legacy_sha256")
    expected_size = receipt.get("legacy_size")
    if (type(schema) is not int or schema != 1
            or not isinstance(legacy_rgb, str) or not re.fullmatch(r"[0-9a-f]{12}", legacy_rgb)
            or not isinstance(expected_sha, str) or not re.fullmatch(r"[0-9a-f]{64}", expected_sha)
            or type(expected_size) is not int or expected_size <= 0):
        raise hilite.HarnessRefusal("legacy contrast receipt is incomplete or malformed")
    if legacy_rgb == LAVENDER:
        raise hilite.GuestFailure(
            f"legacy contrast receipt is factory lavender ({legacy_rgb}); cannot prove non-import"
        )
    try:
        legacy_store = authenticate_legacy_store(legacy_home)
    except (OSError, ValueError) as exc:
        raise hilite.HarnessRefusal(
            f"retained legacy {LEGACY_XPRAM_NAME} unavailable: {exc}"
        ) from exc
    if legacy_store["sha256"] != expected_sha or legacy_store["size"] != expected_size:
        raise hilite.GuestFailure(
            "retained legacy XPRAM bytes changed across legacy->native transition"
        )
    return receipt, legacy_store


def native_no_import_driver(run, legacy_home: Path | None, legacy_receipt: Path | None) -> dict:
    """Boot first native device with preserved legacy HOME and prove non-import."""
    resolved_home = legacy_home.resolve() if legacy_home is not None else None
    receipt, before_store = load_legacy_receipt(legacy_receipt, resolved_home)
    legacy_rgb = receipt["hiliteRGB"]
    run.home = resolved_home
    run.result["home"] = str(run.home)
    after = health_driver(run, "first-native")
    wire = native_nvram.witness(run.finish_text(), "on")
    run.result["wire_witness"] = wire
    if not wire["ok"]:
        if "refused" in (wire.get("reason") or ""):
            raise hilite.GuestFailure(f"native phase wire witness failed: {wire['reason']}")
        raise hilite.HarnessRefusal(f"native phase wire witness failed: {wire['reason']}")
    try:
        after_store = authenticate_legacy_store(run.home)
    except (OSError, ValueError) as exc:
        raise hilite.GuestFailure(
            f"legacy XPRAM store unreadable after native boot: {exc}"
        ) from exc
    if after_store["sha256"] != before_store["sha256"] or after_store["size"] != before_store["size"]:
        raise hilite.GuestFailure("new native device modified legacy XPRAM bytes")
    native_rgb = after.get("hiliteRGB")
    if native_rgb == legacy_rgb:
        raise hilite.GuestFailure(
            f"new native device imported legacy highlight {legacy_rgb} instead of factory lavender"
        )
    if native_rgb != LAVENDER:
        raise hilite.GuestFailure(
            f"new native device did not start at factory lavender ({LAVENDER}); got {native_rgb!r}"
        )
    record = {
        "legacy_hiliteRGB": legacy_rgb,
        "native_hiliteRGB": native_rgb,
        "contrasted": True,
        "legacy_sha256": before_store["sha256"],
        "legacy_size": before_store["size"],
        "legacy_bytes_unchanged": True,
        "wire_witness": wire,
        "after": after,
    }
    run.result["legacy_no_import"] = record
    return record


def stage_judge(result, **_):
    if result.get("harness_errors"):
        errors = result["harness_errors"]
        # The shared driver retains the exception class. An observed product
        # contradiction is FAIL; absent/unauthenticated evidence stays unmeasured.
        return ("FAIL" if any(error.startswith("GuestFailure:") for error in errors)
                else "UNMEASURED"), errors
    if result.get("stage_complete"):
        return "PASS", []
    return "UNMEASURED", ["native stage did not complete"]


def worker(args) -> int:
    record = handoff()
    root = args.artifacts
    native_args = record["engine_args"]
    state = Path(record["bundle"]) / "nvram-state/state.v1"
    if args.stage == "legacy-no-import" and args.phase not in ("legacy", "native"):
        raise hilite.HarnessRefusal(
            f"legacy-no-import requires --phase legacy|native, got {args.phase!r}"
        )
    legacy_wire_off = args.stage == "wire-off" or (
        args.stage == "legacy-no-import" and args.phase == "legacy"
    )
    # #3011: every stage of this lane boots the SAME disk bytes (it tests NVRAM across boots of
    # one installed disk), and the hilite-runner stages boot their clone as installed. The
    # health consumer alone owns --guest-su-schedule: opt out of its default schedule-off
    # copy there. Hilite has no schedule-edit policy or matching flag; forwarding the flag
    # makes its parser refuse before launch. NVRAM-LANE records su_schedule=as-installed.
    common = ["--system", str(args.system), "--artifacts", str(root / "guest"),
              "--keep-work", str(root / "kept"), "--boot-timeout", "360",
              "--ready-timeout", "240",
              "--env", f"NS_NVRAM_NATIVE_WIRE={0 if legacy_wire_off else 1}"]
    if legacy_wire_off:
        native_args = []
    legacy_record: dict = {}
    with Monitor(root / "leases", BINARY) as monitor:
        if args.stage == "health":
            rc = health.main([*common, "--guest-su-schedule", "as-installed",
                              "--", *native_args], observer=monitor)
            result = json.loads((root / "guest/installed-target-check.json").read_text())
            if rc == 0:
                rgb = result.get("hiliteRGB")
                if rgb != [0xcccc, 0xcccc, 0xffff]:
                    raise hilite.GuestFailure(f"first native boot did not start lavender: {rgb}")
                native_reading({"native_service": result.get("native_service"), "dserr": "0000"})
        else:
            def drive(run):
                # Every passive read also retains its exact modal-classifier input.
                if args.stage == "legacy-no-import":
                    if args.phase == "legacy":
                        legacy_record.update(legacy_contrast_driver(run))
                    else:
                        native_no_import_driver(
                            run,
                            getattr(args, "legacy_home", None),
                            getattr(args, "legacy_receipt", None),
                        )
                elif args.stage == "one-bank":
                    health_driver(run, "one-bank")
                elif args.stage == "crash":
                    crash_driver(run, monitor, state, record["device"], root)
                else:
                    hilite.drive(run)
                    if args.stage != "wire-off":
                        for reading in run.result["readings"]:
                            native_reading(reading)
                run.result["stage_complete"] = True

            color = "Black" if args.stage == "black" else "Green"
            argv = [*common, "--colors", "Azul", color, "--persist-color", color]
            if args.stage == "wire-off":
                argv += ["--negative-control"]
            elif not legacy_wire_off:
                argv += ["--store-witness", "[NVRAM-NATIVE-WIRE] OWNER admitted"]
            rc = hilite.main([*argv, "--", *native_args], observer=monitor, driver=drive,
                             result_judge=stage_judge if args.stage in
                             ("crash", "one-bank", "legacy-no-import") else None)
    if monitor.errors:
        raise hilite.HarnessRefusal("; ".join(monitor.errors))
    if rc == 0 and args.stage == "legacy-no-import" and args.phase == "legacy":
        retained_home = root / "kept/home"
        try:
            retained_store = authenticate_legacy_store(retained_home)
        except (OSError, ValueError) as exc:
            raise hilite.GuestFailure(
                f"retained legacy {LEGACY_XPRAM_NAME} unavailable after keep-work: {exc}"
            ) from exc
        expected_store = legacy_record.get("legacy_store") or {}
        if (retained_store["sha256"] != expected_store.get("sha256")
                or retained_store["size"] != expected_store.get("size")):
            raise hilite.GuestFailure(
                "retained legacy XPRAM bytes disagree with authenticated legacy shutdown store"
            )
        write(root / LEGACY_RECEIPT_NAME, {
            "schema": 1,
            "hiliteRGB": legacy_record["hiliteRGB"],
            "initial_hiliteRGB": legacy_record.get("initial_hiliteRGB"),
            "legacy_sha256": retained_store["sha256"],
            "legacy_size": retained_store["size"],
            "legacy_home": str(retained_home),
        })
    if rc == 0 and native_args:
        decoded = storage.inspect(state, record["device"])
        if decoded["selected_bank"] is None or decoded["partition_error"]:
            raise hilite.GuestFailure("no independently readable valid selected native bank")
        expected = {
            "green": GREEN,
            "black": BLACK,
            "health": LAVENDER,
            "legacy-no-import": LAVENDER,
        }.get(args.stage)
        if expected and decoded["hiliteRGB"] != expected:
            raise hilite.GuestFailure(f"bank-content witness {decoded['hiliteRGB']} != {expected}")
        write(root / "storage-witness.json", decoded)
    return rc


def refusal(args, bundle: Path, device: str) -> int:
    """Real product launcher/engine refusal before OF/READY; never start a guest CPU."""
    root = args.artifacts
    source = bundle / "nvram-state"
    before = {p.name: storage.sha(p.read_bytes()) for p in source.iterdir() if p.is_file()}
    label = "nvram-refusal-" + uuid.uuid4().hex
    clone = root / "target.dsk"
    health.clone_disk(args.system, clone)
    profile = health.selected_profile(clone)
    if not profile:
        raise hilite.HarnessRefusal("no product profile selected for refusal clone")
    record = handoff()
    (root / "ui").mkdir()
    command = health.product_boot_command(clone, profile, label, 360, root / "ui")
    command += ["--env", "NS_NVRAM_NATIVE_WIRE=1",
                "--", "--", *record["engine_args"]]
    command = mark_test_boot(command)
    started = int(time.time())
    proc = subprocess.Popen(command, cwd=REPO, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            text=True, pass_fds=hilite.nvram_pass_fds(record["engine_args"]))
    try:
        output, _ = proc.communicate(timeout=90)
    except subprocess.TimeoutExpired:
        proc.terminate()  # exact unreaped child, whose relay forwards termination
        output, _ = proc.communicate(timeout=60)
        raise hilite.HarnessRefusal("native refusal did not finish before the host bound")
    (root / "launcher.out").write_text(output)
    identities = []
    for path in Path(os.environ.get("NS_SLOTS_ROOT", "/tmp/ss-slots")).glob("slot*/lease"):
        try:
            identities.append(run_newworld.lifecycle_lease_identity(
                path, invocation_pid=proc.pid, invocation_start=started, expected_binary=BINARY,
                expected_label=label, processes=run_newworld._host_processes(), require_live=False))
        except run_newworld.LifecycleLeaseError:
            continue
    if len(identities) != 1:
        raise hilite.HarnessRefusal("refusal lacks one exact finished slot lease")
    identity = identities[0]
    shutil.copytree(identity.run_dir, root / "slot", symlinks=True,
                    ignore=shutil.ignore_patterns("*.dsk", "*.img", "ata-clone-*"))
    text = (root / "slot/boot.log").read_text(errors="replace")
    after = {p.name: storage.sha(p.read_bytes()) for p in source.iterdir() if p.is_file()}
    passed = (proc.returncode == 70 and "NVRAM-NATIVE-WIRE] REFUSED" in text
              and "[READY]" not in text and "[OFCI]" not in text and before == after)
    write(root / "refusal.json", {
        "passed": passed, "exit": proc.returncode,
        "identity": identity.to_dict(), "before": before, "after": after,
        "bootLogReceipts": fast_path.receipts(text, runner="nvram-refusal"),
    })
    return 0 if passed else 1


def prepare_su_system(source: Path, work: Path, mode: str) -> tuple[Path, dict | None]:
    """Return the system disk image for all stages: source as-installed, or one schedule-off clone.

    WHY (technical, #3011/#3012): every stage of run_nvram boots the same disk bytes, and
    macos922-import-source.dsk carries Mac OS 9.2.2's weekly Saturday-evening Software Update
    schedule ('scpp' 1756 mask 0x0020). Default mode stays ``as-installed`` so existing
    contract tests and imported-Mac consent boundaries (#3029) are unchanged. Opt-in
    ``--guest-su-schedule off`` creates one private APFS clone (refusing a full 2 GiB copy),
    clears only the 2-byte weekday mask via sse2e/guest_software_update.py, and lets the
    caller unlink the clone in ``finally`` while checking that ``source`` is byte-unchanged.
    """
    if mode not in ("as-installed", "off"):
        raise ValueError(f"unknown --guest-su-schedule mode {mode!r}")
    if mode != "off":
        return source, None
    clone = work / "system-su-off.dsk"
    if subprocess.run(["cp", "-c", str(source), str(clone)], capture_output=True).returncode != 0:
        clone.unlink(missing_ok=True)
        raise hilite.HarnessRefusal(
            "--guest-su-schedule off needs an APFS clone (cp -c) of --system inside artifacts; "
            "refusing a full copy"
        )
    try:
        return clone, gsu.apply_off(clone, source=source)
    except gsu.ScheduleError as exc:
        clone.unlink(missing_ok=True)
        raise hilite.HarnessRefusal(f"--guest-su-schedule off could not be applied: {exc}") from None


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--system", type=Path, required=True)
    parser.add_argument("--app", type=Path,
                        default=REPO / "SheepStation/src-tauri/target/release/silicon-sheep")
    parser.add_argument("--engine", type=Path,
                        help="app backend engine override, e.g. the release bundle's engine")
    parser.add_argument("--artifacts", type=Path)
    parser.add_argument("--stages", nargs="+", choices=STAGES, default=list(STAGES))
    parser.add_argument("--backend", choices=("sheep", "app"), default="sheep",
                        help="production launcher: sheep CLI or SheepStation backend")
    parser.add_argument("--guest-su-schedule", choices=("as-installed", "off"), default="as-installed",
                        help="guest Software Update schedule: as-installed (default) or off on one private APFS clone")
    parser.add_argument("--admission-mode", action="store_true", help=argparse.SUPPRESS)
    parser.add_argument("--stage", choices=STAGES, help=argparse.SUPPRESS)
    parser.add_argument("--reset-arm", choices=("persisted-green", "clean-preferences"), help=argparse.SUPPRESS)
    parser.add_argument("--device", help=argparse.SUPPRESS)
    parser.add_argument("--phase", choices=("legacy", "native"), help=argparse.SUPPRESS)
    parser.add_argument("--legacy-home", type=Path, help=argparse.SUPPRESS)
    parser.add_argument("--legacy-receipt", type=Path, help=argparse.SUPPRESS)
    args = parser.parse_args(argv)
    if args.engine is not None and args.backend != "app":
        parser.error("--engine requires --backend app")
    args.engine = (args.engine or BINARY).resolve()
    if args.admission_mode:
        # App prefs retain their creation-time VNC port. A later launch in an
        # isolated library can collide with another library's active port, so
        # this backend needs serialized host admission, even for outcome tests.
        print("exclusive" if args.backend == "app" or "reset" in args.stages or args.stage == "reset" else "shared")
        return 0
    args.system, args.app = args.system.resolve(), args.app.resolve()
    if args.stage:
        try:
            if args.backend == "app" or args.stage == "reset":
                from sse2e.nvram_app import worker as app_worker
                # Importing the module is side-effect free; both backends reuse
                # these same health/crash verdicts and storage witness helpers.
                import run_nvram as lane
                return app_worker(args, lane)
            return refusal(args, Path(handoff()["bundle"]), args.device) if args.stage in REFUSALS else worker(args)
        except hilite.GuestFailure as exc:
            write(args.artifacts / "error.json", {"verdict": "FAIL", "error": repr(exc)})
            print(f"NVRAM-STAGE: FAIL {args.stage}: {exc}", flush=True)
            return 1
        except Exception as exc:
            write(args.artifacts / "error.json", {"verdict": "UNMEASURED", "error": repr(exc)})
            print(f"NVRAM-STAGE: UNMEASURED {args.stage}: {exc}", flush=True)
            return 3
    if not args.system.is_file() or not args.app.is_file() or not args.engine.is_file():
        parser.error("--system, --app and --engine must name existing files")
    root = (args.artifacts or Path(tempfile.gettempdir()) / ("nvram-lane-" + uuid.uuid4().hex)).resolve()
    root.mkdir(parents=True, exist_ok=False)
    if subprocess.check_output(["git", "status", "--porcelain"], cwd=REPO, text=True):
        parser.error("commit the lane before a live run; the measured checkout must be clean")
    fresh = subprocess.run([str(HERE.parent / "tools/check-build-fresh.sh")],
                           cwd=REPO, capture_output=True, text=True)
    if fresh.returncode:
        write(root / "result.json", {"verdict": "UNMEASURED", "reason": fresh.stdout+fresh.stderr})
        print(f"NVRAM-LANE: UNMEASURED stale build; evidence={root}", flush=True)
        return 3
    original_source = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=REPO, text=True).strip()
    original_binary = storage.sha(args.engine.read_bytes())
    original_system = storage.file_sha(args.system)
    original_app = storage.file_sha(args.app)
    try:
        effective_system, su_edit = prepare_su_system(args.system, root, args.guest_su_schedule)
    except hilite.HarnessRefusal as exc:
        write(root / "result.json", {"verdict": "UNMEASURED", "reason": str(exc),
                                     "guest_su_schedule": args.guest_su_schedule})
        print(f"NVRAM-LANE: UNMEASURED {exc}; evidence={root}", flush=True)
        return 3
    su_token = gsu.summary_token(su_edit)
    write(root / "plan.json", {"stages": args.stages, "backend": args.backend,
        "guest_su_schedule": args.guest_su_schedule, "guest_su_edit": su_edit,
        "system": args.system, "app": args.app, "engine": args.engine,
        "source": original_source, "binary_sha256": original_binary,
        "system_sha256": original_system, "app_sha256": original_app,
        "load5": os.getloadavg()[1],
        "limits": "sequential; 360 seconds per boot; no unique disk/NVRAM reader attribution"})
    outcomes, baseline = [], None
    try:
        for stage in args.stages:
            folder = root / stage
            folder.mkdir()
            if args.backend == "app" or stage == "reset":
                command = [sys.executable, "-u", str(Path(__file__).resolve()), "--backend", "app",
                           "--stage", stage, "--system", str(effective_system), "--app", str(args.app),
                           "--engine", str(args.engine),
                           "--artifacts", str(folder)]
                with (folder / "stage.log").open("x") as output:
                    code = subprocess.run(command, cwd=REPO, stdout=output, stderr=subprocess.STDOUT).returncode
                outcomes.append({"stage": stage, "exit": code, "backend": "app", "artifacts": str(folder)})
                write(root / "result.json", {"stages": outcomes,
                    "verdict": aggregate(outcomes)[0]})
                print(f"NVRAM-STAGE: app/{stage} exit={code} artifacts={folder}", flush=True)
                if fatal_guest(folder):
                    outcomes[-1].update(exit=1, fatal_guest_error=True)
                    break
                continue
            bundle = folder / "vm.sheepvm"
            selection = ["--create"]
            if stage in REFUSALS or stage == "one-bank":
                if baseline is None:
                    outcomes.append({"stage": stage, "exit": 3, "reason": "preceding health unmeasured"})
                    write(root / "result.json", {"stages": outcomes, "verdict": aggregate(outcomes)[0]})
                    continue
                shutil.copytree(baseline, bundle)
                device = json.loads((bundle / "nvram-state/identity.json").read_text())["id"]
                state = bundle / "nvram-state/state.v1"
                before = state.read_bytes()
                (folder / "before-injection.v1").write_bytes(before)
                if stage == "missing-store":
                    state.unlink()
                else:
                    state.write_bytes(storage.corrupt_for_test(before, device, stage))
                selection = ["--device", device]
            else:
                bundle.mkdir(mode=0o700)
                if stage == "wire-off":
                    selection = ["--legacy"]
            if stage == "legacy-no-import":
                # A real legacy namespace first: no native metadata exists until
                # AFTER this clean shutdown. Appearance selection writes Green into
                # Mac OS Preferences (coln 20394) on legacy/kept/target.dsk, which
                # Mac OS 9.2.2 can reapply on first-native boot regardless of NVRAM;
                # boot the clean-preferences effective_system disk with the preserved
                # legacy HOME so factory lavender isolates legacy XPRAM non-import.
                legacy = folder / "legacy"
                legacy.mkdir()
                command = [str(args.app), "--nvram-exec", "--bundle", str(bundle), "--legacy", "--",
                    sys.executable, "-u", str(Path(__file__).resolve()), "--stage", stage,
                    "--phase", "legacy", "--system", str(effective_system), "--app", str(args.app),
                    "--artifacts", str(legacy)]
                with (legacy / "stage.log").open("x") as output:
                    code = subprocess.run(command, cwd=REPO, stdout=output, stderr=subprocess.STDOUT).returncode
                if code or (bundle / "nvram-state").exists():
                    outcomes.append({"stage": stage, "exit": code or 1, "artifacts": str(legacy)})
                    write(root / "result.json", {"verdict": aggregate(outcomes)[0], "stages": outcomes})
                    if fatal_guest(legacy):
                        outcomes[-1].update(exit=1, fatal_guest_error=True)
                        break
                    continue
                native = folder / "native"
                native.mkdir()
                stage_system = effective_system
                stage_extra = ["--phase", "native", "--legacy-home", str(legacy / "kept/home"),
                               "--legacy-receipt", str(legacy / LEGACY_RECEIPT_NAME)]
                stage_folder = native
            else:
                stage_system, stage_extra, stage_folder = effective_system, [], folder
            command = [str(args.app), "--nvram-exec", "--bundle", str(bundle), *selection, "--",
                       sys.executable, "-u", str(Path(__file__).resolve()), "--stage", stage,
                       "--system", str(stage_system), "--app", str(args.app),
                       "--artifacts", str(stage_folder), *stage_extra]
            with (folder / "stage.log").open("x") as output:
                code = subprocess.run(command, cwd=REPO, stdout=output, stderr=subprocess.STDOUT).returncode
            outcomes.append({"stage": stage, "exit": code, "artifacts": str(folder)})
            write(root / "result.json", {"stages": outcomes,
                "verdict": aggregate(outcomes)[0]})
            print(f"NVRAM-STAGE: {stage} exit={code} artifacts={folder}", flush=True)
            if fatal_guest(folder):
                outcomes[-1].update(exit=1, fatal_guest_error=True)
                print("NVRAM-LANE: stopping on a positive guest error", flush=True)
                break
            if stage == "health" and code == 0:
                baseline = bundle
    finally:
        if effective_system != args.system:
            effective_system.unlink(missing_ok=True)
    if (subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=REPO, text=True).strip() != original_source
            or subprocess.check_output(["git", "status", "--porcelain"], cwd=REPO, text=True)
            or storage.sha(args.engine.read_bytes()) != original_binary
            or storage.file_sha(args.system) != original_system
            or storage.file_sha(args.app) != original_app):
        write(root / "result.json", {"verdict": "UNMEASURED", "reason": "source/binary/input changed",
                                      "stages": outcomes})
        print("NVRAM-LANE: UNMEASURED source/binary/input changed", flush=True)
        return 3
    verdict, code = aggregate(outcomes)
    write(root / "result.json", {"verdict": verdict, "stages": outcomes,
                                 "requested_stages": args.stages,
                                 "guest_su_schedule": args.guest_su_schedule,
                                 "guest_su_edit": su_edit})
    print(f"NVRAM-LANE: {verdict} stages={len(outcomes)} {su_token} "
          f"evidence={root}", flush=True)
    return code


if __name__ == "__main__":
    sys.exit(main())
