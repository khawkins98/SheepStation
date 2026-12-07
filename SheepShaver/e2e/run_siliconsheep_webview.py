#!/usr/bin/env python3
"""First-user SheepStation WebView -> fresh 9.2.2 lifecycle (#528)."""
from __future__ import annotations

import argparse
import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path

from sse2e import ports
from sse2e.library_manifest import read_manifest

import run_native_atapi_install as native
import run_siliconsheep_install as installer


HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent
SILICONSHEEP = REPO / "SheepStation"


class JourneyError(RuntimeError):
    pass


def run(command: list[str], *, cwd: Path, env: dict[str, str] | None = None,
        shared_stage: str | None = None) -> None:
    if shared_stage is not None:
        command = [str(native.HOST_LEASE), "shared", "--purpose",
                   f"packaged WebView {shared_stage}", "--", *command]
    completed = subprocess.run(command, cwd=cwd, env=env)
    if completed.returncode != 0:
        raise JourneyError(f"command exited {completed.returncode}: {' '.join(command)}")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--work", type=Path)
    parser.add_argument("--iso", type=Path)
    parser.add_argument("--package-binary", type=Path, default=installer.PACKAGED_BINARY)
    parser.add_argument("--emulator", type=Path, default=installer.EMULATOR)
    args = parser.parse_args(argv)

    work = (args.work or Path(tempfile.mkdtemp(prefix="siliconsheep-webview-e2e-"))).resolve()
    library = work / "VMs"
    artifacts = work / "artifacts"
    library.mkdir(parents=True, exist_ok=True)
    artifacts.mkdir(exist_ok=True)
    iso = args.iso.resolve() if args.iso else native.resolve("iso-922")
    package_binary = args.package_binary.resolve()
    emulator = args.emulator.resolve()

    # #3683: one claimed embedded-WebDriver port for both wdio stages of this journey. A missing
    # port is a harness condition, reported as UNMEASURED rather than as a traceback.
    webview_base = {
        **os.environ,
        "NS_SILICONSHEEP_UI_TEST_BINARY": str(package_binary),
        "NS_SILICONSHEEP_UI_TEST_LIBRARY": str(library),
        "NS_SILICONSHEEP_UI_TEST_ISO": str(iso),
        "NS_SILICONSHEEP_UI_TEST_PHASE": "create",
        "NS_SLOT_BINARY": str(emulator),
    }
    try:
        webview_env = ports.with_webdriver_port(webview_base)
    except ports.PortUnavailable as exc:
        print(f"UNMEASURED: {exc}", file=sys.stderr)
        return 2
    run(
        ["pnpm", "exec", "wdio", "run", "test/webview/wdio.conf.ts"],
        cwd=SILICONSHEEP,
        env=webview_env,
        shared_stage="create",
    )

    manifest = read_manifest(library)
    if not isinstance(manifest, list) or len(manifest) != 1:
        raise JourneyError("WebView journey did not create exactly one VM")
    vm_id = manifest[0].get("id")
    if not isinstance(vm_id, str) or not vm_id:
        raise JourneyError("WebView-created VM has no stable id")

    native_work = work / "guest-lifecycle"
    # The existing-VM install takes shared admission and claims this VM.
    run(
        [
            sys.executable,
            str(HERE / "run_native_atapi_install.py"),
            "--existing-library", str(library),
            "--existing-vm-id", vm_id,
            "--iso", str(iso),
            "--work", str(native_work),
            "--package-binary", str(package_binary),
            "--emulator", str(emulator),
        ],
        cwd=HERE,
    )
    shared = work / "shared"
    shared.mkdir(exist_ok=True)
    return_env = {
        **webview_env,
        "NS_SILICONSHEEP_UI_TEST_PHASE": "return",
        "NS_SILICONSHEEP_UI_TEST_SHARED": str(shared),
    }
    run(
        ["pnpm", "exec", "wdio", "run", "test/webview/wdio.conf.ts"],
        cwd=SILICONSHEEP,
        env=return_env,
        shared_stage="return",
    )

    shared_work = work / "guest-shared-folder"
    run(
        [
            sys.executable,
            str(HERE / "run_siliconsheep_shared_folder.py"),
            "--existing-library", str(library),
            "--existing-vm-id", vm_id,
            "--shared", str(shared),
            "--work", str(shared_work),
            "--package-binary", str(package_binary),
            "--emulator", str(emulator),
        ],
        cwd=HERE,
        shared_stage="shared-folder",
    )
    result = {
        "verdict": "PASS",
        "reason": "packaged WebView create -> native install/recovery -> WebView return/shared-folder -> Finder byte round trip passed",
        "isolatedLibrary": str(library),
        "vmId": vm_id,
        "webview": "real packaged WKWebView; native file/folder-picker returns only mocked",
        "guestLifecycle": str(native_work / "artifacts" / "lifecycle.json"),
        "sharedFolderLifecycle": str(shared_work / "artifacts" / "lifecycle.json"),
    }
    (artifacts / "journey.json").write_text(json.dumps(result, indent=2) + "\n")
    print(f"PASS: {result['reason']}")
    print(f"evidence: {artifacts / 'journey.json'}")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (JourneyError, native.JourneyError, installer.siliconsheep.AcceptanceError) as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        raise SystemExit(3)
