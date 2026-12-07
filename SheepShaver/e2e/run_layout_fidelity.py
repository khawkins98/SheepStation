#!/usr/bin/env python3
"""Prove a physical key position survives the RFB wire (#789).

The bug this guards is a *double* translation. RFB KeyEvent carries an X11
keysym — a character the client already interpreted through the host layout —
while ADB carries a key position the guest interprets through its own KCHR. On
a non-US host the two layouts disagree and the guest writes the wrong letter.

Reproducing that needs a client whose keysym and scancode disagree, which is
what a German layout produces: pressing the key at the US-`y` place emits the
keysym `z`. No ordinary VNC client API can express that disagreement, so this
scenario drives the RFB socket directly.

Producer-level by construction. The claim is about which key *position* reaches
the ADB bus, read from the emulator's own `[input] VNC key down ... mac=0x..`
trace — the seam where the double translation used to happen. What the guest
then prints is its KCHR's business and is unchanged by this work.

Both arms run against one boot:
  fixed   — QEMU extended key event, keysym `z` + the US-`y` position -> ADB y
  control — classic KeyEvent, keysym `z` alone -> ADB z (the bug, still there
            for clients that never negotiate the encoding, which is the
            documented fallback rather than a regression)
"""
from __future__ import annotations

import json
import os
import re
import sys
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

from sse2e import config, disk, drive, fast_path  # noqa: E402
from sse2e.qemu_key_client import QemuKeyClient  # noqa: E402
from sse2e.runner import Runner                # noqa: E402

EMULATOR = HERE.parent / "src" / "Unix" / "SheepShaver"
from sse2e import ports  # noqa: E402 -- per-run port (parallel e2e)
VNCPORT = ports.vnc_port(5953)

# Apple Extended Keyboard II raw codes for the two positions this turns on.
ADB_Y = 0x10
ADB_Z = 0x06

KEYSYM_Z = ord("z")

TRACE = re.compile(r"VNC key (down|up) .*?mac=0x([0-9a-fA-F]{2})")


def observed_codes(text: str) -> list[str]:
    return [code.lower() for kind, code in TRACE.findall(text) if kind == "down"]


def main() -> int:
    assets = config.resolve_assets()
    config.require_asset(assets.rom, "rom")
    medium = assets.finderdisk if (assets.finderdisk and Path(assets.finderdisk).exists()) \
        else assets.disk
    if not medium or not Path(medium).exists():
        print("SKIP: no bootable disk configured")
        return 0

    work = Path(tempfile.mkdtemp(prefix="ss-layout-"))
    run_disk = disk.copy_pristine(Path(medium), work)
    prefs = disk.render_prefs(
        HERE / "config" / "test.prefs.template",
        work / "test.prefs",
        rom=assets.rom,
        disk=str(run_disk),
        appsdisk_line="",
        vncport=VNCPORT,
    )

    os.environ["NS_VNC_INPUT_TRACE"] = "1"      # this scenario reads nothing else
    artifacts = HERE / "artifacts"
    artifacts.mkdir(exist_ok=True)

    emulator = Runner(argv=[str(EMULATOR), "--config", str(prefs)])
    emulator.start()
    report: dict[str, object] = {"schema_version": 1}
    verdict = 1
    try:
        # The trace lives in the host input path, so it does not need a settled
        # Finder — only a running emulator with its VNC endpoint up.
        if drive._await_boot_ready(emulator, 180.0) is None:
            print("FAIL: boot timed out (no [BOOT] idle)")
            return 1

        client = QemuKeyClient(port=VNCPORT)
        try:
            if not client.qemu_encoding_offered:
                client.request_qemu_extension()

            mark = len(emulator.log_text())
            client.tap_position("KeyY", KEYSYM_Z)
            time.sleep(0.6)
            fixed = observed_codes(emulator.log_text()[mark:])

            mark = len(emulator.log_text())
            client.tap_keysym(KEYSYM_Z)
            time.sleep(0.6)
            control = observed_codes(emulator.log_text()[mark:])
        finally:
            client.close()

        report["fixed_arm"] = {"sent": "QEMU ext key: keysym z, position KeyY",
                               "expected": f"0x{ADB_Y:02x}", "observed": fixed}
        report["control_arm"] = {"sent": "classic KeyEvent: keysym z",
                                 "expected": f"0x{ADB_Z:02x}", "observed": control}

        # Fail closed: an empty trace is not a passing run, it is a run that
        # measured nothing. Either arm silent means the harness, not the fix,
        # is what is being observed.
        if not fixed or not control:
            print("INCONCLUSIVE: the emulator emitted no VNC key trace, so neither "
                  "arm measured anything (is NS_VNC_INPUT_TRACE=1 honoured?)")
            report["verdict"] = "INCONCLUSIVE"
        elif fixed[0] != f"{ADB_Y:02x}":
            print(f"FAIL: the US-`y` position with a German `z` keysym reached the "
                  f"guest as 0x{fixed[0]} — expected 0x{ADB_Y:02x}. The scancode is "
                  f"being ignored, so the host layout still decides the position.")
            report["verdict"] = "FAIL"
        elif control[0] != f"{ADB_Z:02x}":
            print(f"FAIL: the keysym-only fallback reached the guest as 0x{control[0]} "
                  f"— expected 0x{ADB_Z:02x}. The classic path must keep working "
                  f"unchanged for clients that never negotiate the encoding.")
            report["verdict"] = "FAIL"
        else:
            print(f"PASS: position survived the wire — keysym z + US-`y` position "
                  f"delivered ADB 0x{fixed[0]} (y), while the keysym-only fallback "
                  f"still delivered ADB 0x{control[0]} (z) as documented.")
            report["verdict"] = "PASS"
            verdict = 0
    finally:
        emulator.terminate()
        report["bootLogReceipts"] = fast_path.receipts(
            emulator.log_text(), runner="layout-fidelity")
        (artifacts / "layout-fidelity.json").write_text(
            json.dumps(report, indent=2) + "\n")
        print(f"evidence: {artifacts / 'layout-fidelity.json'}")
    return verdict


if __name__ == "__main__":
    raise SystemExit(main())
