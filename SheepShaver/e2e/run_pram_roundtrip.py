#!/usr/bin/env python3
"""PRAM round-trip acceptance: do settings actually SURVIVE a shutdown and reboot?

The smoke test asserts that a save FIRED at shutdown. That is not the same claim as "the
value comes back", and the difference matters: a build that saved diligently but never
LOADED would pass the smoke test while silently resetting the user's settings on every
boot. This runner closes that gap by booting twice and comparing what persisted.

Why it needs its own runner rather than an assertion in run_smoke:

  ISOLATED NVRAM HOME. SheepShaver writes XPRAM to $HOME/.sheepshaver_nvram, so a naive
  test would read and overwrite the developer's REAL PRAM. This points HOME at a
  throwaway directory for the whole run -- the emulator inherits it through Popen -- so
  the user's own settings are never touched. That constraint is the reason this is a
  separate scenario, not a line in the smoke path.

What it proves, and what it does not:
  PROVES  - a clean shutdown writes an XPRAM file of the right size;
          - a second boot with the same HOME LOADS it and writes it back, rather than
            starting from zeros and clobbering it (the actual data-loss mode).
  DOES NOT PROVE - that a specific user-visible setting (e.g. Mouse Tracking) survives.
            That needs a guest-side change, and no medium we boot in CI ships the Mouse
            control panel -- the installer System carries only AppleTalk and Startup Disk.
            Stated here so the gap is visible instead of implied.

Requires a logged-in macOS GUI session, like the other emulator-driving runners.
"""
import os
import sys
import tempfile
from pathlib import Path

from sse2e import disk, fast_path, harness, runner, scenario

HERE = Path(__file__).parent
EMULATOR = HERE.parent / "src" / "Unix" / "SheepShaver"
from sse2e import ports  # noqa: E402 -- per-run port (parallel e2e)
VNCPORT = ports.vnc_port(5953)                  # distinct from run_smoke's 5950 so both can exist
NVRAM_NAME = ".sheepshaver_nvram"
XPRAM_SIZE = 8192


def nvram_bytes(home: Path) -> bytes | None:
    f = home / NVRAM_NAME
    return f.read_bytes() if f.is_file() else None


def one_boot(prefs: Path, label: str) -> tuple[bool, str]:
    res = scenario.run_lifecycle(
        emulator=str(EMULATOR),
        prefs=str(prefs),
        vncport=VNCPORT,
    )
    fast_path.receipts(res.log, runner=f"pram-roundtrip ({label})")
    # Match run_smoke's shared save marker: OldWorld XPRAMExit says "persisted",
    # so requiring "saved" rejects a real teardown save. Lifecycle/file checks remain separate.
    saved = "[NVRAM]" in res.log and "PRAM settings preserved" in res.log
    print(f"  [{label}] lifecycle: {'ok' if res.ok else 'FAILED — ' + res.reason}"
          f" | save marker: {'present' if saved else 'MISSING'}")
    return (res.ok and saved), res.reason


def main() -> int:
    assets = harness.check_preconditions(need_iso=True)
    if assets is None:
        return 1

    work = Path(tempfile.mkdtemp(prefix="ss-pram-"))
    home = work / "home"
    home.mkdir()
    # Isolate PRAM for this run. Set before any emulator launch; Popen inherits it.
    os.environ["HOME"] = str(home)
    print(f"  [pram] isolated NVRAM home: {home}")

    prefs = disk.render_prefs(
        HERE / "config" / "test.prefs.iso.template",
        work / "test.prefs",
        rom=assets.rom,
        cdrom=assets.iso,
        vncport=VNCPORT,
    )

    problem = runner.preflight(assets.iso, read_only=True)
    if problem:
        print(f"FAIL: preflight — {problem}")
        return 1

    # Boot 1: establishes the file.
    ok, reason = one_boot(prefs, "boot 1")
    if not ok:
        print(f"FAIL: first boot did not complete cleanly — {reason}")
        return 1
    first = nvram_bytes(home)
    if first is None:
        print(f"FAIL: no {NVRAM_NAME} written after a clean shutdown — PRAM is not "
              f"persisting at all")
        return 1
    if len(first) != XPRAM_SIZE:
        print(f"FAIL: {NVRAM_NAME} is {len(first)} bytes, expected {XPRAM_SIZE}")
        return 1
    if not any(first):
        print(f"FAIL: {NVRAM_NAME} is all zeros — saved, but with no content, so nothing "
              f"could survive")
        return 1
    print(f"  [pram] boot 1 wrote {len(first)} bytes, {sum(1 for b in first if b)} non-zero")

    # Boot 2: must LOAD what boot 1 wrote and write it back, not start from zeros.
    ok, reason = one_boot(prefs, "boot 2")
    if not ok:
        print(f"FAIL: second boot did not complete cleanly — {reason}")
        return 1
    second = nvram_bytes(home)
    if second is None or len(second) != XPRAM_SIZE:
        print(f"FAIL: {NVRAM_NAME} missing or wrong size after the second boot")
        return 1

    diffs = [i for i in range(XPRAM_SIZE) if first[i] != second[i]]
    print(f"  [pram] boot 2 differs from boot 1 in {len(diffs)} of {XPRAM_SIZE} bytes")
    if diffs:
        # Report WHERE, so a volatile byte can be identified rather than the failure being
        # vague. Some drift may be legitimate (the guest owns parts of PRAM), but it must be
        # looked at rather than tolerated by default -- a test that accepts arbitrary drift
        # cannot detect "loaded nothing and rewrote zeros".
        shown = ", ".join(f"0x{i:04x}:{first[i]:02x}->{second[i]:02x}" for i in diffs[:12])
        print(f"  [pram] differing offsets: {shown}"
              + (" …" if len(diffs) > 12 else ""))
    if not any(second):
        print("FAIL: second boot left PRAM all zeros — it did not load the saved image")
        return 1
    if len(diffs) > XPRAM_SIZE // 8:
        print(f"FAIL: {len(diffs)} bytes changed across an idle boot/shutdown cycle; that is "
              f"too much to be guest-owned drift and suggests PRAM was not loaded")
        return 1

    print("PASS: PRAM round trip — a clean shutdown persists XPRAM, and the next boot "
          "loads it back instead of starting from zeros")
    return 0


if __name__ == "__main__":
    sys.exit(main())
