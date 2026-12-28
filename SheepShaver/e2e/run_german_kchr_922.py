#!/usr/bin/env python3
"""Live Mac OS 9.2.2 v02.28 German QWERTZ KCHR layout vs. key-hold timing runner.

Issue #205 Section 3 (closing #207's remaining live German QWERTZ gap).

Runs a clean-room Retro68 Classic PowerPC probe (`GermanKchrProbe`) against a
private APFS clone of an owned installed Mac OS 9.2.2 disk on
`newworld-native-product-v0228` (shared `/tmp/ns-boot-flock` lease,
`NS_RTC_EPOCH=3879103029`, `NS_UI_AUTH=1`, headless RPC `INPUT_KEY`, clean
`Special -> Shut Down`):

  1. Baseline US KCHR negative control (15 ms taps): sends 11 raw ADB keycodes
     covering Y/Z swap (`0x10`/`0x06`), shifted Y/Z, Shift+7 (`0x1A`), Shift+8
     (`0x1C`), German umlaut/sharp-s key slots (`0x27`/`0x29`/`0x21`/`0x1B`),
     and a trailing unmodified `'a'` (`0x00`). Verifies US KCHR delivers
     `yzYZ&*';[-a` (`797a595a262a273b5b2d61`).
  2. Live German QWERTZ KCHR activation: activates German QWERTZ KCHR inside
     the guest (using System `'KCHR'` ID 3 if present, otherwise installing a
     clean-room German QWERTZ KCHR table into Mac OS 9.2.2's real `smKCHRCache`
     with byte-for-byte backup/restore) and logs both direct `KeyTranslate` and
     the exact activation mechanism observed by `WaitNextEvent`.
  3. Live German QWERTZ tap-duration matrix at 5 ms, 15 ms, and 30 ms holds via
     RPC `INPUT_KEY`: verifies all three durations write identical exact
     MacRoman German QWERTZ bytes `zyZY/(äöüßa` (`7a795a592f288a9a9fa761`) to
     saved `TEXT` files on `TestOut`, with zero stuck modifiers and clean
     trailing unmodified `'a'` (`0x61`, `last_mod=0x0000`).
  4. Restore US KCHR control (15 ms taps): restores original US KCHR and proves
     live `WaitNextEvent` reverts cleanly back to US bytes before returning to
     Finder and `Special -> Shut Down`.
"""
from __future__ import annotations

import argparse
from contextlib import ExitStack
from dataclasses import asdict
import json
import os
from pathlib import Path
import secrets
import shutil
import subprocess
import time
from typing import Any

from run_ati_pixel_witness import build_testout_disk, read_testout_journal
from run_input_ux_922 import (
    CustodyError,
    MAC_KEY_SHIFT,
    PROFILE,
    RTC_EPOCH_PIN,
    Unavailable,
    _await_return_to_finder,
    _binary_build_id,
    _launch_app_from_testout,
    _shutdown_from_finder,
    _tap_key_hold,
    _wait_for_app_window,
)
from sse2e import (
    drive,
    failure_bundle,
    fast_path,
    journey,
    native_nvram,
    session,
)

DEFAULT_PROBE_DIR = Path(__file__).resolve().parents[1] / "build" / "guest-german-kchr-probe"
DEFAULT_PROBE = DEFAULT_PROBE_DIR / "GermanKchrProbe.bin"
APP_NAME = "GermanKchrProbe"

MAC_KEY_1 = 0x12
MAC_KEY_2 = 0x13
MAC_KEY_Q = 0x0C
MAC_KEY_RETURN = 0x24
MAC_KEY_TAB = 0x30

REQUIRED_DE_DURATIONS_MS: tuple[int, ...] = (5, 15, 30)

# Distinguishing raw ADB/Mac virtual keycode sequence sent identically under US
# and German QWERTZ KCHR across 5 ms, 15 ms, and 30 ms hold durations:
#   (label, mac_vk, shift, expected_us_macroman_byte, expected_de_macroman_byte)
KEY_SEQUENCE: tuple[tuple[str, int, bool, int, int], ...] = (
    ("y_slot", 0x10, False, 0x79, 0x7A),        # US 'y' vs DE 'z'
    ("z_slot", 0x06, False, 0x7A, 0x79),        # US 'z' vs DE 'y'
    ("shift_y_slot", 0x10, True, 0x59, 0x5A),   # US 'Y' vs DE 'Z'
    ("shift_z_slot", 0x06, True, 0x5A, 0x59),   # US 'Z' vs DE 'Y'
    ("shift_7", 0x1A, True, 0x26, 0x2F),        # US '&' vs DE '/'
    ("shift_8", 0x1C, True, 0x2A, 0x28),        # US '*' vs DE '('
    ("a_umlaut_slot", 0x27, False, 0x27, 0x8A), # US "'" vs DE MacRoman 'ä'
    ("o_umlaut_slot", 0x29, False, 0x3B, 0x9A), # US ';' vs DE MacRoman 'ö'
    ("u_umlaut_slot", 0x21, False, 0x5B, 0x9F), # US '[' vs DE MacRoman 'ü'
    ("sharp_s_slot", 0x1B, False, 0x2D, 0xA7),  # US '-' vs DE MacRoman 'ß'
    ("unmod_a", 0x00, False, 0x61, 0x61),       # clean unmodified follow-up 'a'
)

EXPECTED_US_BYTES = bytes(row[3] for row in KEY_SEQUENCE)
EXPECTED_DE_BYTES = bytes(row[4] for row in KEY_SEQUENCE)
EXPECTED_US_HEX = EXPECTED_US_BYTES.hex()
EXPECTED_DE_HEX = EXPECTED_DE_BYTES.hex()
EXPECTED_VKEYS = ",".join(f"{row[1]:02x}" for row in KEY_SEQUENCE)

# Ordered burst schedule for a live run: (burst_idx, tag, layout, hold_ms)
BURST_SCHEDULE: tuple[tuple[int, str, str, int], ...] = (
    (0, "us_baseline_15ms", "us", 15),
    (1, "de_hold_5ms", "de", 5),
    (2, "de_hold_15ms", "de", 15),
    (3, "de_hold_30ms", "de", 30),
    (4, "us_restored_15ms", "us", 15),
)


def _parse_kv_line(line: str) -> dict[str, str]:
    out: dict[str, str] = {}
    for tok in line.split():
        if "=" in tok:
            k, v = tok.split("=", 1)
            out[k] = v
    return out


def build_testout_with_probe(work: Path, probe: Path, nonce: str) -> Path:
    """Build writable TestOut HFS volume with GermanKchrProbe and :PlanData."""
    wrapped = build_testout_disk(work, probe, app_name=APP_NAME)
    bare = work / "testout.hfs"
    plan_file = work / "PlanData"
    plan_file.write_text(f"nonce={nonce}\n", encoding="ascii")
    hfs_home = work / "hfs-home"
    hfs_home.mkdir(exist_ok=True)
    env = {**os.environ, "HOME": str(hfs_home)}
    for cmd in (
        ["hmount", str(bare)],
        ["hcopy", "-t", str(plan_file), ":PlanData"],
        ["humount"],
    ):
        cp = subprocess.run(cmd, env=env, text=True, capture_output=True, timeout=60)
        if cp.returncode != 0:
            raise RuntimeError(f"{cmd[0]} failed: {cp.stdout}{cp.stderr}")
    if wrapped.exists():
        wrapped.unlink()
    wrap = subprocess.run(
        [str(session.TOOLS_DIR / "sheep"), "media", "wrap", str(bare), "--output", str(wrapped), "--writable"],
        text=True, capture_output=True, timeout=120,
    )
    if wrap.returncode != 0:
        raise RuntimeError(f"sheep media wrap failed: {wrap.stdout}{wrap.stderr}")
    return wrapped


def read_testout_binary_files(disk: Path, work: Path, filenames: list[str]) -> dict[str, bytes]:
    """Read raw binary files from wrapped TestOut HFS volume without UTF-8 decoding."""
    tools = {name: shutil.which(name) for name in ("hmount", "hcopy", "humount")}
    missing = [name for name, path in tools.items() if path is None]
    if missing:
        raise RuntimeError(f"missing hfsutils tools: {', '.join(missing)}")
    hfs_home = work / "hfs-read-bin"
    hfs_home.mkdir(exist_ok=True)
    env = {**os.environ, "HOME": str(hfs_home)}
    mnt = subprocess.run(
        [str(tools["hmount"]), str(disk), "1"], env=env, text=True, capture_output=True, timeout=60,
    )
    if mnt.returncode != 0:
        raise RuntimeError(f"hmount TestOut failed: {mnt.stdout}{mnt.stderr}")
    out: dict[str, bytes] = {}
    try:
        for name in filenames:
            dst = work / name
            cp = subprocess.run(
                [str(tools["hcopy"]), "-r", f":{name}", str(dst)],
                env=env, text=True, capture_output=True, timeout=60,
            )
            if cp.returncode != 0:
                raise RuntimeError(f"hcopy {name} failed: {cp.stdout}{cp.stderr}")
            out[name] = dst.read_bytes()
    finally:
        subprocess.run([str(tools["humount"])], env=env, text=True, capture_output=True, timeout=60)
    return out


def score_german_kchr_results(
    journal: str,
    saved_files: dict[str, bytes],
    *,
    burst_schedule: tuple[tuple[int, str, str, int], ...] = BURST_SCHEDULE,
    required_de_durations_ms: tuple[int, ...] = REQUIRED_DE_DURATIONS_MS,
) -> dict[str, Any]:
    """Verify live German QWERTZ KCHR journal and saved raw TEXT byte files.

    Enforces:
      - Zero guest FAIL/ERROR receipts and exact SUMMARY bursts count.
      - Successful German KCHR activation (`PASS ACTIVATE_DE`) and US restore
        (`PASS RESTORE_US`).
      - All required German hold durations (5, 15, 30 ms) present and producing
        exact `EXPECTED_DE_BYTES` (`7a795a592f288a9a9fa761`) in both journal
        and saved guest files.
      - Explicit negative control: live US baseline burst (`layout=us`) equals
        `EXPECTED_US_BYTES` (`797a595a262a273b5b2d61`) and differs from German
        on Y/Z (`0x10`/`0x06`) and shifted/umlaut slots.
      - Zero stuck modifiers (`last_mod=0x0000`, `stuck_mods=0`, `keys_down=0`)
        and clean trailing unmodified `'a'` (`0x61`) on every burst.
    """
    lines = [ln.strip() for ln in journal.splitlines() if ln.strip()]
    bad = [ln for ln in lines if ln.startswith(("FAIL ", "ERROR "))]
    if bad:
        raise RuntimeError(f"GermanKchrProbe reported failure: {bad}")

    ready_lines = [ln for ln in lines if ln.startswith("READY mode=german-kchr-207 ")]
    if len(ready_lines) != 1:
        raise RuntimeError(f"expected 1 READY mode=german-kchr-207 line, got {len(ready_lines)}")

    inv_lines = [ln for ln in lines if ln.startswith("KCHR_INVENTORY ")]
    if len(inv_lines) != 1:
        raise RuntimeError(f"expected 1 KCHR_INVENTORY line, got {len(inv_lines)}")
    inventory = _parse_kv_line(inv_lines[0])

    act_lines = [ln for ln in lines if ln.startswith("PASS ACTIVATE_DE ")]
    if len(act_lines) != 1:
        raise RuntimeError(f"expected 1 PASS ACTIVATE_DE line, got {len(act_lines)}")
    activation = _parse_kv_line(act_lines[0])
    if activation.get("kt_vk10") != "0x7a" or activation.get("kt_vk06") != "0x79":
        raise RuntimeError(f"German KCHR KeyTranslate check failed: {activation}")

    restore_lines = [ln for ln in lines if ln.startswith("PASS RESTORE_US ")]
    if len(restore_lines) != 1:
        raise RuntimeError(f"expected 1 PASS RESTORE_US line, got {len(restore_lines)}")
    restore = _parse_kv_line(restore_lines[0])
    if restore.get("kt_vk10") != "0x79" or restore.get("kt_vk06") != "0x7a":
        raise RuntimeError(f"US KCHR restore KeyTranslate check failed: {restore}")

    expected_burst_count = len(burst_schedule)
    summary_expect = f"SUMMARY mode=german-kchr-207 bursts={expected_burst_count} done=1"
    if summary_expect not in lines:
        raise RuntimeError(f"missing expected summary line {summary_expect!r}")

    burst_lines = [_parse_kv_line(ln) for ln in lines if ln.startswith("PASS LIVE_BURST ")]
    if len(burst_lines) != expected_burst_count:
        raise RuntimeError(
            f"expected {expected_burst_count} PASS LIVE_BURST lines, got {len(burst_lines)}"
        )

    bursts_by_idx: dict[int, dict[str, str]] = {}
    for row in burst_lines:
        idx = int(row.get("idx", "-1"))
        bursts_by_idx[idx] = row

    observed_de_durations: set[int] = set()
    us_baseline_bytes: bytes | None = None
    de_bytes_by_duration: dict[int, bytes] = {}
    scored_bursts: list[dict[str, Any]] = []

    for idx, tag, expected_layout, hold_ms in burst_schedule:
        if idx not in bursts_by_idx:
            raise RuntimeError(f"missing PASS LIVE_BURST idx={idx} ({tag}, hold_ms={hold_ms})")
        row = bursts_by_idx[idx]
        if row.get("layout") != expected_layout:
            raise RuntimeError(
                f"burst {tag}: expected layout={expected_layout!r}, got {row.get('layout')!r}"
            )
        if row.get("vkeys") != EXPECTED_VKEYS:
            raise RuntimeError(
                f"burst {tag}: virtual keycodes mismatch: expected {EXPECTED_VKEYS!r}, "
                f"got {row.get('vkeys')!r}"
            )
        if row.get("saved") != "1":
            raise RuntimeError(f"burst {tag}: guest failed to save raw byte file: {row}")
        fname = row.get("file", "")
        if fname not in saved_files:
            raise RuntimeError(f"burst {tag}: missing saved file {fname!r} in TestOut")
        raw_bytes = saved_files[fname]
        journal_hex = row.get("hex", "").lower()
        if raw_bytes.hex() != journal_hex:
            raise RuntimeError(
                f"burst {tag}: saved file bytes {raw_bytes.hex()} != journal hex {journal_hex}"
            )

        expected_bytes = EXPECTED_DE_BYTES if expected_layout == "de" else EXPECTED_US_BYTES
        if raw_bytes != expected_bytes:
            raise RuntimeError(
                f"burst {tag} ({expected_layout}, {hold_ms}ms): saved bytes mismatch: "
                f"expected {expected_bytes.hex()}, got {raw_bytes.hex()}"
            )

        if row.get("last_vk") != "0x00" or row.get("last_byte") != "0x61":
            raise RuntimeError(
                f"burst {tag}: trailing unmodified 'a' corrupted: "
                f"last_vk={row.get('last_vk')} last_byte={row.get('last_byte')}"
            )
        if row.get("last_mod") != "0x0000":
            raise RuntimeError(
                f"burst {tag}: stuck modifier on trailing unmodified 'a': last_mod={row.get('last_mod')}"
            )
        if row.get("stuck_mods") != "0" or row.get("keys_down") != "0":
            raise RuntimeError(
                f"burst {tag}: stuck modifier or key in GetKeys after burst: "
                f"stuck_mods={row.get('stuck_mods')} keys_down={row.get('keys_down')}"
            )

        if tag == "us_baseline_15ms":
            us_baseline_bytes = raw_bytes
        elif expected_layout == "de":
            observed_de_durations.add(hold_ms)
            de_bytes_by_duration[hold_ms] = raw_bytes

        scored_bursts.append(
            {
                "idx": idx,
                "tag": tag,
                "layout": expected_layout,
                "hold_ms": hold_ms,
                "mechanism": row.get("mechanism"),
                "kchr_id": row.get("kchr_id"),
                "file": fname,
                "hex": raw_bytes.hex(),
                "last_mod": row.get("last_mod"),
                "stuck_mods": int(row.get("stuck_mods", "1")),
                "keys_down": int(row.get("keys_down", "1")),
            }
        )

    missing_durations = [d for d in required_de_durations_ms if d not in observed_de_durations]
    if missing_durations:
        raise RuntimeError(
            f"missing required German KCHR hold durations (ms): {missing_durations}"
        )

    if us_baseline_bytes is None:
        raise RuntimeError("missing US KCHR baseline negative control burst")

    # Explicit live negative control: US vs German must genuinely diverge on Y/Z
    # (positions 0..3: yzYZ vs zyZY) and shifted symbols (positions 4..5: &* vs /().
    for hold_ms, de_bytes in de_bytes_by_duration.items():
        if us_baseline_bytes[:4] == de_bytes[:4]:
            raise RuntimeError(
                f"US vs German Y/Z did not diverge at {hold_ms}ms "
                f"(both {us_baseline_bytes[:4].hex()})"
            )
        if us_baseline_bytes[4:10] == de_bytes[4:10]:
            raise RuntimeError(
                f"US vs German shifted/umlaut bytes did not diverge at {hold_ms}ms"
            )

    return {
        "inventory": inventory,
        "activation": activation,
        "restore": restore,
        "us_vs_de_diverged": True,
        "de_durations_ms_verified": sorted(observed_de_durations),
        "expected_us_hex": EXPECTED_US_HEX,
        "expected_de_hex": EXPECTED_DE_HEX,
        "bursts": scored_bursts,
    }


def _send_key_burst(console, hold_ms: int) -> None:
    hold_s = hold_ms / 1000.0
    _tap_key_hold(console, MAC_KEY_TAB, 0.03)
    time.sleep(0.12)
    for _label, vk, shift, _us_b, _de_b in KEY_SEQUENCE:
        _tap_key_hold(console, vk, hold_s, shift=shift)
    time.sleep(0.12)
    _tap_key_hold(console, MAC_KEY_RETURN, 0.03)
    time.sleep(0.35)


def _run_german_kchr_live(guest, console, root: Path) -> dict[str, Any]:
    _launch_app_from_testout(guest, console, root, "GermanKchr", "launch-german-kchr")
    _wait_for_app_window(
        guest, console, expected_owner=APP_NAME, window_title_contains="GermanKchrProbe",
        expect_dialog=False, timeout=30.0,
    )
    time.sleep(0.35)

    # Burst 0: US baseline negative control (15 ms hold).
    _send_key_burst(console, 15)

    # Activate German QWERTZ KCHR inside Mac OS 9.2.2's real EventManager path.
    _tap_key_hold(console, MAC_KEY_1, 0.04)
    time.sleep(0.35)

    # Bursts 1..3: German QWERTZ at 5 ms, 15 ms, and 30 ms holds via RPC INPUT_KEY.
    for hold_ms in REQUIRED_DE_DURATIONS_MS:
        _send_key_burst(console, hold_ms)

    # Restore original US KCHR and verify clean reversion (Burst 4).
    _tap_key_hold(console, MAC_KEY_2, 0.04)
    time.sleep(0.35)
    _send_key_burst(console, 15)

    # Quit probe cleanly back to Finder.
    _tap_key_hold(console, MAC_KEY_Q, 0.04)
    return {
        "schedule": [
            {"idx": idx, "tag": tag, "layout": layout, "hold_ms": hold_ms}
            for idx, tag, layout, hold_ms in BURST_SCHEDULE
        ],
        "expected_us_hex": EXPECTED_US_HEX,
        "expected_de_hex": EXPECTED_DE_HEX,
        "expected_vkeys": EXPECTED_VKEYS,
    }


def prerequisites(system: Path | None, probe: Path) -> None:
    if system is None or not system.is_file():
        raise Unavailable("supply an owned installed Mac OS 9.2.2 image with --system")
    if not probe.is_file():
        raise Unavailable(f"missing {APP_NAME} binary ({probe})")
    try:
        session.resolve_sheep_asset("rom-newworld-922")
    except RuntimeError as exc:
        raise Unavailable(f"required v02.28 ROM unavailable: {exc}") from exc


def run(args: argparse.Namespace) -> int:
    root = args.artifact_dir.resolve()
    try:
        root.mkdir(mode=0o700, parents=True)
    except FileExistsError:
        print(f"E2E-GERMAN-KCHR-922: FATAL-HARNESS artifact dir exists ({root})")
        return 4

    source = args.system.resolve(strict=True)
    probe = args.probe.resolve(strict=True)
    nonce = secrets.token_hex(10)
    result: dict[str, Any] = {
        "verdict": "UNMEASURED",
        "mode": "german-kchr-207",
        "profile": PROFILE,
        "rtc_epoch": RTC_EPOCH_PIN,
        "source": str(source),
        "probe": str(probe),
        "probe_sha256": session.file_sha256(probe),
        "nonce": nonce,
    }

    try:
        with ExitStack() as stack:
            medium = session.clone_disk(source, root / "system.dsk").resolve()
            session.apply_su_schedule("off", source, medium, result)
            result["binary_sha256"] = session.file_sha256(session.EMULATOR)

            exchange = build_testout_with_probe(root, probe, nonce)

            def make_runner(*params, **kwargs):
                runner = session.SlotRunner(*params, **kwargs)
                runner.scored_log_files = stack
                runner.label = f"i205-german-kchr-{secrets.token_hex(6)}"
                return runner

            guest = session.GuestSession(
                medium,
                root / "ui",
                profile=PROFILE,
                runner_factory=make_runner,
                extra_env={
                    "NS_UI_AUTH": "1",
                    "NS_INPUT_LOCKOUT": "1",
                    "NS_NVRAM_NATIVE_WIRE": "0",
                    "NS_RTC_EPOCH": RTC_EPOCH_PIN,
                    "NS_M18_DISK_CLASSIC": "1",
                    "NS_M18_DISK_CLASSIC_DELAY": "2",
                    "NS_M18_DISK_CLASSIC_IMAGE": str(exchange),
                },
                foreground_qualified=True,
                # Preserve the keyboard-layout trial's physical input path.
                finder_shadow=False,
                native=native_nvram.launch_inputs("off"),
                timeout=args.boot_timeout or 600,
                emulator_args=("--fastappletalk", "false", "--noclipboard", "true"),
            )
            stack.callback(guest.close)
            try:
                guest.start()
            except (session.BootAdmissionError, session.LifecycleLeaseNotPublished) as exc:
                raise Unavailable(f"no owned guest slot admitted: {exc}") from exc

            result["lease"] = guest.lease_identity.to_dict()
            _, provenance, _launch = journey.validate_provenance(guest)
            result["provenance"] = provenance

            try:
                if not drive._await_ready(guest.runner, args.ready_timeout):
                    raise RuntimeError("initial Finder READY missing")
                console = guest.attach_console()

                live_obs = _run_german_kchr_live(guest, console, root)
                snap_done = _await_return_to_finder(guest, console, root, timeout=60.0)
                final_log, shutdown_info = _shutdown_from_finder(guest, console)
                dserr_v = failure_bundle.analyze_dserr(final_log, snapshot=snap_done)
                if dserr_v.status != "clean":
                    raise RuntimeError(f"guest DSErr not clean: {dserr_v.codes}")

                journal = read_testout_journal(
                    exchange, root, journal_name="german_kchr_journal.txt"
                )
                (root / "german_kchr_journal.txt").write_text(journal, encoding="utf-8")

                expected_files = [f"kchr_burst_{idx}.bin" for idx, *_ in BURST_SCHEDULE]
                saved_files = read_testout_binary_files(exchange, root, expected_files)
                scored = score_german_kchr_results(journal, saved_files)

                guest.runner.copy_artifacts(root)
                result["binary_build_id"] = _binary_build_id(session.EMULATOR, root / "launch")
                result["bootLogReceipts"] = fast_path.receipts(
                    final_log, runner="german-kchr-922", best_effort_warning=True,
                )
                result["live"] = live_obs
                result["contract"] = scored
                result["dserr"] = asdict(dserr_v)
                result["shutdown"] = shutdown_info
                result["verdict"] = "PASS"
                (root / "result.json").write_text(json.dumps(result, indent=2, default=str) + "\n")
            except Exception:
                try:
                    guest.runner.copy_artifacts(root)
                except (OSError, session.LifecycleLeaseError) as exc:
                    result["artifact_refusal"] = str(exc)
                raise
    except (session.LifecycleLeaseError, CustodyError) as exc:
        result.update(verdict="FATAL-HARNESS", reason=str(exc))
    except (Unavailable, FileNotFoundError, native_nvram.Unavailable, session.CloneRefused) as exc:
        result.update(verdict="UNMEASURED", reason=str(exc))
    except Exception as exc:
        result.update(verdict="FAIL", reason=f"{type(exc).__name__}: {exc}")
    finally:
        drive.reactor_shutdown()
        if result["verdict"] != "PASS":
            (root / "result.json").write_text(json.dumps(result, indent=2, default=str) + "\n")

    shutdown_str = (
        result.get("shutdown", {}).get("wait", {}).get("outcome")
        or result.get("shutdown", {}).get("slot_outcome")
        or "none"
    )
    dserr_str = result.get("dserr", {}).get("status", "unmeasured")
    print(
        f"E2E-GERMAN-KCHR-922: {result['verdict']} "
        f"shutdown={shutdown_str} dserr={dserr_str} {result.get('reason', '')} ({root})",
        flush=True,
    )
    return {"PASS": 0, "FAIL": 1, "UNMEASURED": 3, "FATAL-HARNESS": 4}[result["verdict"]]


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--system", type=Path, required=True)
    parser.add_argument("--probe", type=Path, default=DEFAULT_PROBE)
    parser.add_argument("--ready-timeout", type=int, default=480)
    parser.add_argument("--boot-timeout", type=int, default=0)
    parser.add_argument(
        "--artifact-dir",
        type=Path,
        default=session.E2E_DIR / "artifacts" / f"german-kchr-{time.strftime('%Y%m%d-%H%M%S')}-{secrets.token_hex(4)}",
    )
    args = parser.parse_args(argv)
    try:
        prerequisites(args.system, args.probe)
    except Unavailable as exc:
        print(f"E2E-GERMAN-KCHR-922: UNMEASURED {exc}")
        return 3
    return run(args)


if __name__ == "__main__":
    raise SystemExit(main())
