#!/usr/bin/env python3
"""End-to-end qualification for SheepStation PDF Printer (Issue #13).

Arm: Mac OS 9.2.2 (v02.28, newworld-native-product-v0228, Coherent Memory,
default VM policy, Internet NAT slirp) on a private clone of disk-apps-922,
with the locally built SheepStation Guest Tools disc attached via ATAPI.

Modes:
  --mode on     (default) PDF printer on + gs on PATH: runs Guest Tools
                "Setup Printer" -> "Print Test Page", asserts 1 [PRINTER]
                line with format=pdf status=ok, 1 PDF (1 page, US Letter,
                selectable text containing SHEEPSTATION-PDF-TEST-OK), clean
                shutdown, clean DSErr, user's real prints folder untouched.
  --mode off    Positive control: printer off. Runs Setup Printer -> Print
                Test Page, asserts 0 [PRINTER] lines, 0 files written, guest
                reports printer unreachable instead of hanging, clean shutdown.
  --mode no-gs  Live no-gs fallback: printer on with PATH=/usr/bin:/bin (hiding
                gs). Asserts 1 [PRINTER] line with format=ps status=no-converter
                and 1 PostScript (.ps) file written in printer_dir.
"""
from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import time
from contextlib import suppress
from pathlib import Path

TOOLS_DIR = Path(__file__).resolve().parents[1] / "tools"
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))
from sheeplib import assets as sheep_assets  # noqa: E402

import run_net_fetch_922 as nf  # noqa: E402
from sse2e import (  # noqa: E402
    drive,
    fast_path,
    finder as finder_mod,
    guards,
    native_nvram,
    uidump,
    vm_policy,
    waits,
)
from sse2e.driver import UiDriver  # noqa: E402
from sse2e.session import (  # noqa: E402
    BootAdmissionError,
    FilePollSnapshotTransport,
    LeaseBoundClient,
    LifecycleLeaseError,
    SlotRunner,
    classify_lease_refusal,
    file_sha256,
    wait_for_port,
)
from sse2e.vnc import Vnc  # noqa: E402
from sse2e import session  # noqa: E402

HERE = Path(__file__).resolve().parent
SHEEPSHAVER_DIR = HERE.parent
PROFILE = "newworld-native-product-v0228"
DISK_ASSET = "disk-apps-922"
BOOT_TIMEOUT_S = 360
TEST_TOKEN = "SHEEPSTATION-PDF-TEST-OK"
TEST_HEADING = "SheepStation PDF Printer Test Page"
DEFAULT_GT_IMG = SHEEPSHAVER_DIR / "build" / "guest-tools" / "sheepstation-guest-tools.img"
PRINTER_LINE_RE = re.compile(r"^\[PRINTER\]\s+(.*)$", re.MULTILINE)


def parse_printer_lines(log: str) -> list[dict[str, str]]:
    rows: list[dict[str, str]] = []
    for m in PRINTER_LINE_RE.finditer(log):
        body = m.group(1)
        fields: dict[str, str] = {"raw": m.group(0)}
        for key in ("job", "bytes", "format", "status"):
            km = re.search(rf"\b{key}=([^\s]+)", body)
            if km:
                fields[key] = km.group(1)
        tm = re.search(r"\btitle=(.*?)\s+out=", body)
        if tm:
            fields["title"] = tm.group(1)
        om = re.search(r"\bout=(.*?)\s+format=", body)
        if om:
            fields["out"] = om.group(1)
        rows.append(fields)
    return rows


def _printer_dialog(snap, button: str, *phrases: str) -> bool:
    win = snap.front_window()
    if not win or not win.active or not win.is_dialog or not snap.clickable(win):
        return False
    text = " ".join(it.text or "" for it in win.items).lower()
    if not any(phrase in text for phrase in phrases):
        return False
    try:
        uidump.find_item(win, type="button", text=button, actionable=True)
    except AssertionError:
        return False
    return True


def _click_printer_button(driver, button, *phrases, step, timeout=45.0):
    snap = driver.wait_for(
        lambda s: _printer_dialog(s, button, *phrases), step=step, timeout=timeout,
    )
    driver.click_item(snap=snap, type="button", text=button, actionable=True)
    return " ".join(it.text or "" for it in snap.front_window().items)


def verify_pdf(pdf_path: Path) -> dict:
    info_res = subprocess.run(
        ["pdfinfo", str(pdf_path)], capture_output=True, text=True, check=False
    )
    text_res = subprocess.run(
        ["pdftotext", str(pdf_path), "-"], capture_output=True, text=True, check=False
    )
    pages_m = re.search(r"^Pages:\s+(\d+)", info_res.stdout, re.MULTILINE)
    size_m = re.search(r"^Page size:\s+(.+)$", info_res.stdout, re.MULTILINE)
    pages = int(pages_m.group(1)) if pages_m else 0
    page_size = size_m.group(1).strip() if size_m else ""
    text = text_res.stdout
    return {
        "path": str(pdf_path),
        "bytes": pdf_path.stat().st_size,
        "pdfinfo_rc": info_res.returncode,
        "pdftotext_rc": text_res.returncode,
        "pages": pages,
        "page_size": page_size,
        "has_token": TEST_TOKEN in text,
        "has_heading": TEST_HEADING in text,
        "ok": (
            info_res.returncode == 0
            and text_res.returncode == 0
            and pages == 1
            and "612 x 792" in page_size
            and TEST_TOKEN in text
            and TEST_HEADING in text
        ),
    }


def list_tree(path: Path) -> list[str]:
    if not path.exists():
        return []
    return sorted(p.name for p in path.iterdir())


def open_printer_folder(runner, vnc, artifacts: Path, *, guards_pipeline=None) -> UiDriver:
    """Navigate Finder to Guest Tools -> SheepStation Printer (#69).

    Finder navigation runs on #68's foreground-qualified UIDUMP driver when the
    guest armed `NS_UI_FOREGROUND_SNAPSHOT=1` (and ordinary transport when
    unarmed), translating refused qualification into `nf.ObservationUnavailable`
    so callers report `UNMEASURED` rather than failing or silently reading a
    background process's snapshot.
    """
    finder_driver = nf.finder_navigation_driver(
        runner, vnc, artifacts, guards_pipeline=guards_pipeline
    )
    with nf.finder_navigation_unmeasured():
        finder_mod.close_to_desktop(finder_driver, step_timeout=25.0, timeout=60.0)
        finder_mod.open_path(
            finder_driver,
            ("SheepStation Guest Tools", "SheepStation Printer"),
            close_to_desktop_first=False,
        )
    return finder_driver


def run(args) -> int:
    artifacts = args.artifact_dir.resolve()
    artifacts.mkdir(parents=True, exist_ok=False)
    printer_dir = artifacts / "prints"
    printer_dir.mkdir()
    work = artifacts / "work"
    work.mkdir()

    gt_img = args.guest_tools_img.resolve()
    if not gt_img.is_file():
        print(f"PRINTER-922-VERDICT: UNMEASURED missing guest tools image {gt_img}")
        return 2

    real_prints = Path.home() / "Documents" / "SheepStation Prints"
    real_prints_before = list_tree(real_prints)

    result: dict = {
        "mode": args.mode,
        "profile": PROFILE,
        "arm": "v02.28 x default VM policy (#3451) x private disk-apps-922 clone x slirp NAT",
        "guest_tools_img": str(gt_img),
        "printer_dir": str(printer_dir),
        "refusals": [],
        "verdict": "UNMEASURED",
    }
    runner = vnc = None
    try:
        result["admission"] = nf._shared_boot_admission()
        resolved = sheep_assets.resolve(DISK_ASSET)
        if not resolved.ok:
            raise FileNotFoundError(f"missing {DISK_ASSET}: {resolved.describe_remedy()}")
        source = resolved.path.resolve()
        result["source_sha256"] = file_sha256(source)
        media = work / "system.dsk"
        nf._clone_disk(source, media)
        nf._apply_su_schedule("off", source, media, result)

        # Scrub inherited printer env vars so --printer and --printer_dir prefs are exercised directly.
        os.environ.pop("NS_PRINTER", None)
        os.environ.pop("NS_PRINTER_DIR", None)
        os.environ.pop("NS_PRINTER_GS_DIR", None)

        env = {
            "NS_UI_AUTH": "1",
            "NS_INPUT_LOCKOUT": "1",
            "NS_M18_ATAPI_DEVICE": "1",
            "NS_M18_ATAPI_IMAGE": str(gt_img),
            "NS_UI_FOREGROUND_SNAPSHOT": "1",
        }
        if args.mode == "no-gs":
            # Hide system gs AND disable any host-installed managed converter.
            env["PATH"] = "/usr/bin:/bin"
            env["NS_PRINTER_GS_DIR"] = "off"
        elif args.managed_gs_dir is not None:
            # Hide system gs so the engine must convert via the managed converter fallback.
            env["PATH"] = "/usr/bin:/bin"
            env["NS_PRINTER_GS_DIR"] = str(args.managed_gs_dir.resolve())

        printer_flag = "off" if args.mode == "off" else "on"
        emulator_args = (
            "--mousebus", "adb",
            "--noclipboard", "true",
            "--printer", printer_flag,
            "--printer_dir", str(printer_dir),
        )
        runner = SlotRunner(
            media,
            artifacts / "ui",
            args.slot,
            profile=PROFILE,
            extra_env=env,
            emulator_args=emulator_args,
            timeout=BOOT_TIMEOUT_S,
            slot_exclusive=False,
            functional_admission=result["admission"].get("mode") == "exclusive",
            native=native_nvram.launch_inputs("off"),
        )
        runner.label = f"printer-e2e-{args.mode}"
        runner.start()
        _, provenance, launch = nf._validate_provenance(runner)
        result.update(provenance=provenance, launch=launch)
        if not drive._await_ready(runner, 150):
            raise RuntimeError("Finder READY not observed")
        waits.restore_settle(
            10.0,
            reason="post-READY Desktop settle",
            guards_pipeline=None,
            session=runner,
            capture_bundle_on_failure=False,
            clock=time.monotonic,
            sleep=time.sleep,
        )
        result["finder_answer_s"] = nf._await_finder_answers(runner, timeout=30)
        vnc = session.attach_slot_console(
            runner, wait_fn=lambda _p: True, vnc_factory=Vnc, guarded_factory=LeaseBoundClient,
        )
        pipeline = guards.GuardPipeline(
            [guards.DSErrGuard(), guards.DiskRepairGuard(), guards.SoftwareUpdateGuard()]
        )
        driver = UiDriver(
            session=runner,
            vnc=vnc,
            snapshot_transport=FilePollSnapshotTransport(runner.dump_dir),
            dump_dir=runner.dump_dir,
            artifacts_dir=artifacts,
            guard_pipeline=pipeline,
            clock=time.monotonic,
            sleep=time.sleep,
        )
        nf.capture_evidence(vnc, artifacts, "01-ready.png")

        finder_driver = open_printer_folder(runner, vnc, artifacts, guards_pipeline=pipeline)
        nf.capture_evidence(vnc, artifacts, "02-folder.png")
        with nf.finder_navigation_unmeasured():
            finder_mod.dispatch_open(
                finder_driver, "Setup", parent_title="SheepStation Printer",
                select_settle=0.5, clear=False,
            )
            vnc.key_up("super")

        # setup_printer.c deliberately makes Done the default to avoid printing
        # on Return. Identify the other button in the live front dialog.
        _click_printer_button(
            driver, "Print Test Page", "sheepstation pdf is ready", "done",
            step="Setup Printer ready",
        )
        nf.capture_evidence(vnc, artifacts, "03-print-requested.png")
        _click_printer_button(driver, "OK", "test page sent", step="Setup Printer sent")
        result["sent_alert_state"] = "sent"
        nf.capture_evidence(vnc, artifacts, "04-after-print.png")

        if args.mode in ("on", "no-gs"):
            # Wait for [PRINTER] log line and output file to appear
            deadline = time.monotonic() + 60.0
            while time.monotonic() < deadline:
                runner.verify(require_live=True)
                lines = parse_printer_lines(runner.log_text())
                suffix = ".pdf" if args.mode == "on" else ".ps"
                if lines and any(p.suffix.lower() == suffix for p in printer_dir.iterdir()):
                    break
                time.sleep(1.0)
        else:
            # Positive control (printer off): wait for Desktop PrintMonitor to report
            # the LPR printer unreachable ("could not be found" / "-8885") instead of hanging.
            result["off_unreachable_text"] = _click_printer_button(
                driver, "Cancel", "could not be found", "-8885", "could not be printed",
                step="Desktop PrintMonitor unreachable", timeout=35.0,
            )
            result["off_unreachable_observed"] = True
            nf.capture_evidence(vnc, artifacts, "05-off-post-wait.png")

        nf.capture_evidence(vnc, artifacts, "06-before-shutdown.png")
        runner.request_shutdown()
        code = runner.wait(60)
        log = runner.log_text()
        (artifacts / "emulator.log").write_text(log)
        result["exit_code"] = code
        result["clean_shutdown"] = (code == 0 and drive.clean_shutdown(code, log))
        if not result["clean_shutdown"]:
            result["refusals"].append(f"shutdown incomplete (exit={code})")
        result["dserr"] = nf._screen.dserr_from_log(log)
        if result["dserr"]["status"] != "clean":
            result["refusals"].append(f"DSErr {result['dserr']['status']}")
        result["vm"] = vm_policy.read(log).to_dict()
        for failure in nf.arm_witness_failures(log):
            result["refusals"].append(failure)
        if "[GMAC-NET] backend=slirp attached=1" not in log:
            result["refusals"].append("slirp GMAC witness missing")

        printer_lines = parse_printer_lines(log)
        result["printer_lines"] = printer_lines
        out_files = sorted(printer_dir.iterdir())
        result["output_files"] = [p.name for p in out_files]

        real_prints_after = list_tree(real_prints)
        if real_prints_after != real_prints_before:
            result["refusals"].append("real ~/Documents/SheepStation Prints changed")

        if args.mode == "on":
            if len(printer_lines) != 1:
                result["refusals"].append(f"expected 1 [PRINTER] line, got {len(printer_lines)}")
            else:
                row = printer_lines[0]
                if row.get("format") != "pdf" or row.get("status") != "ok":
                    result["refusals"].append(f"unexpected [PRINTER] row: {row}")
            pdfs = [p for p in out_files if p.suffix.lower() == ".pdf"]
            if len(out_files) != 1 or len(pdfs) != 1:
                result["refusals"].append(f"expected exactly 1 PDF, found {result['output_files']}")
            else:
                pdf_check = verify_pdf(pdfs[0])
                result["pdf_check"] = pdf_check
                if not pdf_check["ok"]:
                    result["refusals"].append(f"PDF verification failed: {pdf_check}")
        elif args.mode == "off":
            if len(printer_lines) != 0:
                result["refusals"].append(f"expected 0 [PRINTER] lines when off, got {len(printer_lines)}")
            if len(out_files) != 0:
                result["refusals"].append(f"expected 0 output files when off, got {result['output_files']}")
        elif args.mode == "no-gs":
            if len(printer_lines) != 1:
                result["refusals"].append(f"expected 1 [PRINTER] line, got {len(printer_lines)}")
            else:
                row = printer_lines[0]
                if row.get("format") != "ps" or row.get("status") != "no-converter":
                    result["refusals"].append(f"expected format=ps status=no-converter, got {row}")
            ps_files = [p for p in out_files if p.suffix.lower() == ".ps"]
            if len(out_files) != 1 or len(ps_files) != 1:
                result["refusals"].append(f"expected exactly 1 .ps file, found {result['output_files']}")
            else:
                head = ps_files[0].read_bytes()[:32]
                result["ps_header"] = head.decode("latin1", errors="replace")
                if not head.startswith(b"%!PS"):
                    result["refusals"].append(f"unexpected PS header: {head!r}")

        result["bootLogReceipts"] = fast_path.receipts(log, runner="printer-922")
        result["verdict"] = "PASS" if not result["refusals"] else "FAIL"
    except Exception as exc:
        result["error"] = f"{type(exc).__name__}: {exc}"
        result["refusals"].append(result["error"])
        if isinstance(exc, LifecycleLeaseError):
            result.update(classify_lease_refusal(runner, exc))
            result["verdict"] = "FATAL-HARNESS"
        elif isinstance(
            exc,
            (
                FileNotFoundError,
                native_nvram.Unavailable,
                BootAdmissionError,
                nf.ObservationUnavailable,
            ),
        ):
            result["verdict"] = "UNMEASURED"
        else:
            result["verdict"] = "FAIL"
        if vnc is not None:
            with suppress(Exception):
                nf.capture_evidence(vnc, artifacts, "99-error.png")
    finally:
        if vnc is not None:
            with suppress(Exception):
                vnc.close()
        if runner is not None:
            runner.terminate()
        shutil.rmtree(work, ignore_errors=True)
        # Do not leave captured guest PS/PDF files on disk; keep receipts only.
        shutil.rmtree(printer_dir, ignore_errors=True)
        (artifacts / "result.json").write_text(json.dumps(result, indent=2) + "\n")

    print(f"PRINTER-922-VERDICT: {result['verdict']} mode={args.mode} refusals={result['refusals']}")
    return 0 if result["verdict"] == "PASS" else 1


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--mode", choices=("on", "off", "no-gs"), default="on")
    ap.add_argument("--slot", type=int, default=2)
    ap.add_argument("--artifact-dir", type=Path, required=True)
    ap.add_argument("--guest-tools-img", type=Path, default=DEFAULT_GT_IMG)
    ap.add_argument(
        "--managed-gs-dir",
        type=Path,
        default=None,
        help="Hide system PATH gs and point NS_PRINTER_GS_DIR at this managed Ghostscript root",
    )
    args = ap.parse_args()
    rc = run(args)
    sys.stdout.flush()
    sys.stderr.flush()
    os._exit(rc)


if __name__ == "__main__":
    raise SystemExit(main())
