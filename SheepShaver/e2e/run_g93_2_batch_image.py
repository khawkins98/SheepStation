#!/usr/bin/env python3
"""Live G93-2 unified Upgrade Disc + SheepBatchImage qualification (9.2.2 v02.28).

Exercises the end-to-end #362 / #333 / #324 contract without mounting any guest
disk image on the host:
  1. Builds and signs a unified forward-only SheepStation Upgrade Disc
     (`sheepstation-upgrade-disc/1`) carrying pinned `SheepBatchImage` (`SbI1`/`APPL`)
     and a Guest Tools v14 catalog hook (leaving `guest-apps.lock.json` untouched),
     with an ephemeral P-256 test keypair; verifies 9.2.2 -> 9.3 admission,
     9.3 -> 9.2.2 OS downgrade refusal, same-version refusal, tampered-disc
     rejection, revoked/wrong-key/wrong-context rejection, faithful-profile
     refusal, occupied-drive refusal, and zero implicit host permissions.
  2. Exercises write-ahead journal fault injection (`prepared`, `committing`,
     `commit-rename`, `receipt`) for Upgrade Disc installation on a private
     clone, verifying idempotent convergence and zero orphan staging files.
  3. Installs the Upgrade Disc cleanly onto a private `macos922-import-source.dsk`
     clone, seeds deterministic 24-bit BMP inputs + collision sentinel + user file,
     boots Mac OS 9.2.2 v02.28 WITHOUT install media (`newworld-native-product-v0228`,
     `NS_MACHINE_CAPABILITY=enhanced`, Coherent VM-on), launches `SheepBatchImage`,
     converts BMPs, quits cleanly, and performs authentic `POWERDOWN`.
  4. Verifies `SheepBatchImage` forks + Finder metadata and converted output BMPs
     offline without mounting against an independent C11 reference oracle, plus
     preserved sentinel & user file.
  5. Exercises journal-boundary fault injection for app removal, refuses OS
     package removal (no in-place OS downgrade), cleanly removes `SheepBatchImage`
     preserving user files & converted outputs & unmodified original disk, and
     completes a final clean post-removal guest boot + authentic `POWERDOWN`.
"""
from __future__ import annotations

import argparse
from contextlib import ExitStack
from dataclasses import asdict
import hashlib
import json
import os
from pathlib import Path
import secrets
import shutil
import struct
import subprocess
import sys
import time
from typing import Any

HERE = Path(__file__).resolve().parent
SHEEPSHAVER = HERE.parent
REPO = SHEEPSHAVER.parent
TOOLS = SHEEPSHAVER / "tools"
for _p in (HERE, TOOLS, TOOLS / "core", TOOLS / "diagnostics"):
    if str(_p) not in sys.path:
        sys.path.insert(0, str(_p))

from sheeplib.dumps import dumps_root  # noqa: E402
from sse2e import (  # noqa: E402
    drive,
    failure_bundle,
    fast_path,
    finder as finder_ui,
    hilite,
    journey,
    native_nvram,
    session,
    shutdown_wait,
    waits,
)
from sse2e.driver import UiDriver  # noqa: E402

PROFILE = "newworld-native-product-v0228"
RTC_EPOCH_PIN = "3879103029"  # Thu 2026-12-03 00:37:09 (avoids Sat 18:07 SU stall)
DEFAULT_SYSTEM = Path("/Users/Shared/macemu/macos922-import-source.dsk")
DEFAULT_ARTIFACTS = dumps_root() / "os93-beta1-20261230" / "g93-2-batch-image"
DEFAULT_APP_BIN = DEFAULT_ARTIFACTS / "app-build" / "SheepBatchImage.bin"
POWERDOWN = "[CUDA] authentic guest POWERDOWN acknowledged"
PINNED_PEF_SHA256 = "6d62fd93f1874f48a6202788b304273960203fe52c7b7ff9f6e7df54151da2f9"
PINNED_RESOURCE_SHA256 = "fb42566898c00f61d6d623558935bf839076e7307f051251a755852298e3e955"
COLLIDE_SENTINEL = b"KEEP_EXISTING_OUTPUT_SENTINEL_G93_2\r"

C11_ORACLE_SRC = r"""
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { MAX_DIM = 2048u, BMP_HDR = 54u, MAX_IMG = 16u * 1024u * 1024u };

static uint16_t rd16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}
static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static void wr16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}
static void wr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

int main(int argc, char **argv) {
    if (argc != 3) return 2;
    FILE *fi = fopen(argv[1], "rb");
    if (!fi) return 3;
    fseek(fi, 0, SEEK_END);
    long sz = ftell(fi);
    fseek(fi, 0, SEEK_SET);
    if (sz <= (long)BMP_HDR || sz > (long)MAX_IMG) { fclose(fi); return 4; }
    uint8_t *in_buf = (uint8_t *)malloc((size_t)sz);
    if (!in_buf) { fclose(fi); return 5; }
    if (fread(in_buf, 1, (size_t)sz, fi) != (size_t)sz) { free(in_buf); fclose(fi); return 6; }
    fclose(fi);

    if (in_buf[0] != 'B' || in_buf[1] != 'M') { free(in_buf); return 7; }
    uint32_t px_off = rd32(in_buf + 10);
    int32_t raw_w = (int32_t)rd32(in_buf + 18);
    int32_t raw_h = (int32_t)rd32(in_buf + 22);
    if (raw_w <= 0 || raw_h == 0 || rd16(in_buf + 26) != 1u || rd16(in_buf + 28) != 24u || rd32(in_buf + 30) != 0u) {
        free(in_buf);
        return 8;
    }
    uint32_t w = (uint32_t)raw_w;
    uint8_t td = (raw_h < 0) ? 1u : 0u;
    uint32_t h = (raw_h < 0) ? (uint32_t)(-(int64_t)raw_h) : (uint32_t)raw_h;
    if (w > MAX_DIM || h > MAX_DIM) { free(in_buf); return 9; }
    uint32_t stride = (w * 3u + 3u) & ~3u;
    uint32_t px_bytes = stride * h;
    if (px_off + px_bytes > (uint32_t)sz) { free(in_buf); return 10; }

    uint32_t out_sz = BMP_HDR + px_bytes;
    uint8_t *out_buf = (uint8_t *)calloc(1u, out_sz);
    if (!out_buf) { free(in_buf); return 11; }
    out_buf[0] = 'B';
    out_buf[1] = 'M';
    wr32(out_buf + 2, out_sz);
    wr32(out_buf + 10, BMP_HDR);
    wr32(out_buf + 14, 40u);
    wr32(out_buf + 18, w);
    wr32(out_buf + 22, (uint32_t)(td ? -(int32_t)h : (int32_t)h));
    wr16(out_buf + 26, 1u);
    wr16(out_buf + 28, 24u);
    wr32(out_buf + 34, px_bytes);
    wr32(out_buf + 38, 2835u);
    wr32(out_buf + 42, 2835u);

    const uint8_t *src = in_buf + px_off;
    uint8_t *dst = out_buf + BMP_HDR;
    for (uint32_t y = 0u; y < h; ++y) {
        const uint8_t *srow = src + (size_t)y * (size_t)stride;
        uint8_t *drow = dst + (size_t)y * (size_t)stride;
        for (uint32_t x = 0u; x < w; ++x) {
            uint32_t xp = (x > 0u) ? (x - 1u) : 0u;
            uint32_t xn = (x + 1u < w) ? (x + 1u) : (w - 1u);
            size_t p0 = (size_t)xp * 3u;
            size_t p1 = (size_t)x * 3u;
            size_t p2 = (size_t)xn * 3u;
            uint32_t b = ((uint32_t)srow[p0] + 6u * (uint32_t)srow[p1] + (uint32_t)srow[p2] + 4u) >> 3;
            uint32_t g = ((uint32_t)srow[p0 + 1] + 6u * (uint32_t)srow[p1 + 1] + (uint32_t)srow[p2 + 1] + 4u) >> 3;
            uint32_t r = ((uint32_t)srow[p0 + 2] + 6u * (uint32_t)srow[p1 + 2] + (uint32_t)srow[p2 + 2] + 4u) >> 3;

            uint32_t r_out = (r * 196u + g * 118u + b * 48u + 128u) >> 8;
            uint32_t g_out = (r * 84u + g * 168u + b * 42u + 128u) >> 8;
            uint32_t b_out = (r * 52u + g * 98u + b * 112u + 128u) >> 8;
            drow[p1] = (uint8_t)(b_out > 255u ? 255u : b_out);
            drow[p1 + 1] = (uint8_t)(g_out > 255u ? 255u : g_out);
            drow[p1 + 2] = (uint8_t)(r_out > 255u ? 255u : r_out);
        }
    }

    FILE *fo = fopen(argv[2], "wb");
    if (!fo) { free(in_buf); free(out_buf); return 12; }
    if (fwrite(out_buf, 1, out_sz, fo) != out_sz) { fclose(fo); free(in_buf); free(out_buf); return 13; }
    fclose(fo);
    free(in_buf);
    free(out_buf);
    return 0;
}
"""


def _sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as fp:
        while chunk := fp.read(256 * 1024):
            h.update(chunk)
    return h.hexdigest()


def _discover_app_bin(explicit: Path | None) -> Path:
    if explicit is not None:
        return explicit.resolve(strict=True)
    env_bin = os.environ.get("NS_SHEEPBATCHIMAGE_BIN")
    if env_bin:
        return Path(env_bin).expanduser().resolve(strict=True)
    if DEFAULT_APP_BIN.is_file():
        return DEFAULT_APP_BIN.resolve(strict=True)
    raise FileNotFoundError(
        "SheepBatchImage.bin not found; pass --app-bin PATH or set NS_SHEEPBATCHIMAGE_BIN"
    )


_TRIAL_BIN_BUILT: Path | None = None


def _trial_binary() -> Path:
    global _TRIAL_BIN_BUILT
    if _TRIAL_BIN_BUILT is not None and _TRIAL_BIN_BUILT.is_file():
        return _TRIAL_BIN_BUILT
    cand = (
        REPO
        / "SheepStation"
        / "src-tauri"
        / "target"
        / "debug"
        / "examples"
        / "sheeppkg_v2_trial"
    )
    wrapper = REPO / "SheepStation" / "tools" / "with-sccache.sh"
    base_cmd = [str(wrapper)] if wrapper.is_file() else []
    build_args = [
        "cargo",
        "build",
        "--quiet",
        "-p",
        "sheepstation-core",
        "--features",
        "test-support",
        "--example",
        "sheeppkg_v2_trial",
    ]
    offline_proc = subprocess.run(
        [*base_cmd, build_args[0], build_args[1], "--offline", *build_args[2:]],
        cwd=REPO / "SheepStation" / "src-tauri",
        capture_output=True,
        text=True,
    )
    if offline_proc.returncode != 0:
        subprocess.run(
            [*base_cmd, *build_args],
            cwd=REPO / "SheepStation" / "src-tauri",
            check=True,
        )
    _TRIAL_BIN_BUILT = cand
    return cand


def _run_trial_tool(*args: str, expect_fail: bool = False) -> tuple[int, dict[str, Any] | str]:
    exe = _trial_binary()
    proc = subprocess.run(
        [str(exe), *args],
        cwd=REPO / "SheepStation" / "src-tauri",
        capture_output=True,
        text=True,
        check=False,
    )
    if expect_fail:
        if proc.returncode == 0:
            raise RuntimeError(f"Expected sheeppkg_v2_trial {' '.join(args)} to fail, but rc=0")
        return proc.returncode, proc.stderr.strip() or proc.stdout.strip()
    if proc.returncode != 0:
        raise RuntimeError(
            f"sheeppkg_v2_trial {' '.join(args)} failed (rc={proc.returncode}):\n"
            f"stdout={proc.stdout}\nstderr={proc.stderr}"
        )
    return proc.returncode, json.loads(proc.stdout)


def _make_bmp(width: int, height: int, *, top_down: bool = False, seed: int = 1) -> bytes:
    stride = (width * 3 + 3) & ~3
    px_bytes = stride * height
    file_size = 54 + px_bytes
    signed_h = -height if top_down else height
    hdr = bytearray(54)
    hdr[0:2] = b"BM"
    struct.pack_into("<I", hdr, 2, file_size)
    struct.pack_into("<I", hdr, 10, 54)
    struct.pack_into("<I", hdr, 14, 40)
    struct.pack_into("<i", hdr, 18, width)
    struct.pack_into("<i", hdr, 22, signed_h)
    struct.pack_into("<H", hdr, 26, 1)
    struct.pack_into("<H", hdr, 28, 24)
    struct.pack_into("<I", hdr, 30, 0)
    struct.pack_into("<I", hdr, 34, px_bytes)
    struct.pack_into("<I", hdr, 38, 2835)
    struct.pack_into("<I", hdr, 42, 2835)

    px = bytearray(px_bytes)
    for y in range(height):
        row_off = y * stride
        for x in range(width):
            v = x * 37 + y * 53 + seed * 19
            px[row_off + x * 3 + 0] = v & 0xFF
            px[row_off + x * 3 + 1] = (v * 3 + 11) & 0xFF
            px[row_off + x * 3 + 2] = (v * 7 ^ 0x5A) & 0xFF
    return bytes(hdr) + bytes(px)


def _build_c11_oracle(build_dir: Path) -> Path:
    build_dir.mkdir(parents=True, exist_ok=True)
    src = build_dir / "c11_oracle.c"
    exe = build_dir / "c11_oracle"
    src.write_text(C11_ORACLE_SRC, encoding="utf-8")
    subprocess.run(
        [os.environ.get("CC", "cc"), "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", str(src), "-o", str(exe)],
        check=True,
    )
    return exe


def _oracle_convert(exe: Path, tmp_dir: Path, name: str, raw_bmp: bytes) -> bytes:
    in_p = tmp_dir / f"{name}.in.bmp"
    out_p = tmp_dir / f"{name}.out.bmp"
    in_p.write_bytes(raw_bmp)
    subprocess.run([str(exe), str(in_p), str(out_p)], check=True)
    return out_p.read_bytes()


def _control_by_title(snap: Any, title: str) -> Any | None:
    win = snap.front_window()
    if win is None:
        return None
    for item in getattr(win, "items", ()):
        if getattr(item, "text", None) == title:
            return item
    return None


def _shutdown_from_finder(
    guest: session.GuestSession, console: Any
) -> tuple[str, dict[str, Any]]:
    runner = guest.runner
    snap = waits.wait_for_snapshot(
        guest.snapshot,
        hilite.finder_authenticated,
        step="authenticated Finder before Shut Down",
        timeout=60,
        snapshot_timeout=15.0,
        lease=runner,
        alive=runner.is_running,
        capture_bundle_on_failure=False,
    )
    y = hilite.special_item_y(snap, ("Shut Down", "Shut Down "))
    tail = shutdown_wait.LogTail(guest.boot_log)
    try:
        console.menu_select(230, 270, y)
    except session.LifecycleLeaseExited:
        pass
    progress = shutdown_wait.wait_for_shutdown(
        poll=shutdown_wait.popen_poll(runner.proc),
        read_log=tail.read,
        policy=shutdown_wait.WaitPolicy.for_base(60),
    )
    exit_code = runner.wait(60)
    if exit_code != 0:
        raise RuntimeError(f"guest Shut Down exited {exit_code}")
    final = runner.read_scored_boot_log()
    return final, {
        "exit_code": exit_code,
        "wait": progress.to_dict(),
        "slot_outcome": runner.slot_outcome(),
        "powerdown": POWERDOWN in final,
    }


def _run_screen_verdict(manifest_path: Path, boot_log_path: Path) -> tuple[bool, int, str, str]:
    sv = subprocess.run(
        [
            sys.executable,
            str(TOOLS / "core" / "ss-screen-verdict.py"),
            str(manifest_path),
            "--log",
            str(boot_log_path),
            "--profile",
            PROFILE,
            "--expect",
            "FINDER",
            "--json",
        ],
        capture_output=True,
        text=True,
        check=False,
    )
    sv_stdout = sv.stdout.strip()
    sv_stderr = sv.stderr.strip()
    sv_ok = (
        sv.returncode == 0
        and "SCREEN-VERDICT: FINDER" in sv_stdout
        and "SCREEN-VERDICT: UNMEASURED" not in sv_stdout
        and "SCREEN-VERDICT-DSERR: status=clean" in sv_stderr
    )
    return sv_ok, sv.returncode, sv_stdout, sv_stderr


def _exercise_install_faults(
    *,
    work: Path,
    orig_copy: Path,
    orig_sha: str,
    disc_dir: Path,
) -> list[dict[str, Any]]:
    results: list[dict[str, Any]] = []
    fault_lib = work / "fault-install-lib"
    vm_id = "fault-install-vm"
    vm_dir = fault_lib / vm_id
    vm_dir.mkdir(parents=True, exist_ok=True)
    fault_clone = work / "fault-install-seed.dsk"

    cases = [
        ("journal-prepared-rename", False, "9.2.2"),
        ("journal-committing-write", False, "9.2.2"),
        ("journal-committing-rename", False, "9.2.2"),
        ("journal-committing-dir-sync", True, "9.3"),
        ("commit-rename", True, "9.3"),
        ("receipt-write", True, "9.3"),
    ]
    for fault, expect_installed, expect_os in cases:
        shutil.rmtree(vm_dir, ignore_errors=True)
        vm_dir.mkdir(parents=True, exist_ok=True)
        if fault_clone.exists():
            fault_clone.unlink()
        session.clone_disk(orig_copy, fault_clone)

        _, err_msg = _run_trial_tool(
            "install-upgrade-disc",
            str(fault_lib),
            vm_id,
            str(fault_clone),
            str(orig_copy),
            str(disc_dir),
            "--fault",
            fault,
            expect_fail=True,
        )
        _, rec = _run_trial_tool("recover", str(fault_lib), vm_id)
        assert isinstance(rec, dict)
        _, insp_app = _run_trial_tool(
            "inspect-file",
            str(vm_dir / "system.dsk"),
            "/Applications (Mac OS 9)/SheepBatchImage",
        )
        _, insp_user = _run_trial_tool(
            "inspect-file",
            str(vm_dir / "system.dsk"),
            "/Applications (Mac OS 9)/UserKeep.txt",
        )
        assert isinstance(insp_app, dict) and isinstance(insp_user, dict)
        orig_ok = _sha256_file(orig_copy) == orig_sha
        ok = (
            rec.get("recovered") is True
            and rec.get("os_version") == expect_os
            and rec.get("orphan_stage_files") == []
            and insp_app.get("present") is expect_installed
            and insp_user.get("present") is True
            and orig_ok
        )
        results.append(
            {
                "fault": fault,
                "error": err_msg,
                "expected_installed": expect_installed,
                "actual_installed": insp_app.get("present"),
                "expected_os": expect_os,
                "actual_os": rec.get("os_version"),
                "orphan_stage_files": rec.get("orphan_stage_files"),
                "user_preserved": insp_user.get("present"),
                "original_untouched": orig_ok,
                "pass": ok,
            }
        )
        if not ok:
            raise RuntimeError(f"Install fault injection failed at {fault}: {results[-1]}")
    shutil.rmtree(fault_lib, ignore_errors=True)
    if fault_clone.exists():
        fault_clone.unlink()
    return results


def _exercise_remove_faults(
    *,
    work: Path,
    orig_copy: Path,
    orig_sha: str,
    installed_vm_dir: Path,
) -> list[dict[str, Any]]:
    results: list[dict[str, Any]] = []
    fault_lib = work / "fault-remove-lib"
    vm_id = "g93-2-batch-vm"
    fault_vm_dir = fault_lib / vm_id

    cases = [
        ("journal-prepared-rename", False),
        ("journal-committing-write", False),
        ("journal-committing-rename", False),
        ("journal-committing-dir-sync", True),
        ("commit-rename", True),
        ("receipt-retire", True),
    ]
    for fault, expect_removed in cases:
        shutil.rmtree(fault_lib, ignore_errors=True)
        fault_vm_dir.mkdir(parents=True, exist_ok=True)
        # Clone system.dsk via APFS clonefile + copy host receipts (excluding journal).
        session.clone_disk(installed_vm_dir / "system.dsk", fault_vm_dir / "system.dsk")
        shutil.copytree(
            installed_vm_dir / "sheeppkg-v2-installed",
            fault_vm_dir / "sheeppkg-v2-installed",
        )
        # Write a matching profile in fault_lib/vms.json pointing at fault_vm_dir/system.dsk.
        src_vms = json.loads((installed_vm_dir.parent / "vms.json").read_text(encoding="utf-8"))
        for entry in src_vms.get("profiles", []):
            if entry.get("id") == vm_id:
                p_str = str(fault_vm_dir / "system.dsk")
                entry["disk_paths"] = [p_str]
                entry["system_disk"] = p_str
        (fault_lib / "vms.json").write_text(json.dumps(src_vms, indent=2), encoding="utf-8")

        _, err_msg = _run_trial_tool(
            "remove-package",
            str(fault_lib),
            vm_id,
            str(orig_copy),
            "org.sheepstation.sheepbatchimage",
            "--fault",
            fault,
            expect_fail=True,
        )
        _, rec = _run_trial_tool("recover", str(fault_lib), vm_id)
        assert isinstance(rec, dict)
        _, insp_app = _run_trial_tool(
            "inspect-file",
            str(fault_vm_dir / "system.dsk"),
            "/Applications (Mac OS 9)/SheepBatchImage",
        )
        _, insp_user = _run_trial_tool(
            "inspect-file",
            str(fault_vm_dir / "system.dsk"),
            "/Applications (Mac OS 9)/UserKeep.txt",
        )
        assert isinstance(insp_app, dict) and isinstance(insp_user, dict)
        orig_ok = _sha256_file(orig_copy) == orig_sha
        actual_removed = insp_app.get("present") is False
        ok = (
            rec.get("recovered") is True
            and rec.get("os_version") == "9.3"
            and rec.get("orphan_stage_files") == []
            and actual_removed == expect_removed
            and insp_user.get("present") is True
            and orig_ok
        )
        results.append(
            {
                "fault": fault,
                "error": err_msg,
                "expected_removed": expect_removed,
                "actual_removed": actual_removed,
                "os_version": rec.get("os_version"),
                "orphan_stage_files": rec.get("orphan_stage_files"),
                "user_preserved": insp_user.get("present"),
                "original_untouched": orig_ok,
                "pass": ok,
            }
        )
        if not ok:
            raise RuntimeError(f"Remove fault injection failed at {fault}: {results[-1]}")
    shutil.rmtree(fault_lib, ignore_errors=True)
    return results


def _launch_and_convert_batch_image(
    guest: session.GuestSession,
    console: Any,
    artifacts: Path,
) -> dict[str, Any]:
    driver = UiDriver(
        session=guest,
        console=console,
        artifacts_dir=artifacts,
        clock=time.monotonic,
        sleep=time.sleep,
    )
    root_vol = "untitled"

    snap_app = finder_ui.open_app(
        driver,
        "SheepBatchImage",
        folder_path=(root_vol, "Applications (Mac OS 9)"),
        title_contains="SheepBatchImage",
        timeout=60.0,
    )
    front = snap_app.front_window()
    if front is None or "sheepbatchimage" not in (front.title or "").lower():
        raise RuntimeError(f"Expected SheepBatchImage front window, got {front!r}")

    before_png = artifacts / "01_batch_before.png"
    console.capture(before_png)
    before_sha = _sha256_file(before_png)
    (artifacts / "01_batch_before_ui.txt").write_text(snap_app.render() + "\n", encoding="utf-8")

    # Wait until Convert is actionable, then trigger Convert (Cmd+R).
    waits.wait_for_snapshot(
        guest.snapshot,
        lambda s: (
            _control_by_title(s, "Convert") is not None
            and _control_by_title(s, "Convert").actionable
        ),
        step="SheepBatchImage Convert actionable",
        timeout=20.0,
        snapshot_timeout=10.0,
        lease=guest.runner,
        alive=guest.runner.is_running,
        capture_bundle_on_failure=False,
    )
    console.key("super-r")

    snap_done = waits.wait_for_snapshot(
        guest.snapshot,
        lambda s: (
            _control_by_title(s, "Cancel") is not None
            and not _control_by_title(s, "Cancel").actionable
            and _control_by_title(s, "Retry") is not None
            and _control_by_title(s, "Retry").actionable
        ),
        step="SheepBatchImage conversion completed",
        timeout=120.0,
        snapshot_timeout=15.0,
        lease=guest.runner,
        alive=guest.runner.is_running,
        capture_bundle_on_failure=False,
    )
    after_png = artifacts / "02_batch_after.png"
    console.capture(after_png)
    after_sha = _sha256_file(after_png)
    (artifacts / "02_batch_after_ui.txt").write_text(snap_done.render() + "\n", encoding="utf-8")

    if before_sha == after_sha:
        raise RuntimeError("SheepBatchImage window did not visually update after Convert")

    snap_finder = finder_ui.quit_to_finder(
        driver, app_name="SheepBatchImage", timeout=45.0, qualified=True
    )
    finder_frames: list[dict[str, str]] = []
    for idx in range(3):
        fpath = artifacts / f"finder_settled_{idx}.png"
        console.capture(fpath)
        finder_frames.append({"file": fpath.name, "sha256": _sha256_file(fpath)})
        if idx < 2:
            time.sleep(0.35)
    manifest_frames = [
        {"file": before_png.name, "sha256": before_sha},
        {"file": after_png.name, "sha256": after_sha},
        *finder_frames,
    ]
    manifest_path = artifacts / "screen_manifest.json"
    manifest_path.write_text(
        json.dumps({"frames": manifest_frames}, indent=2) + "\n",
        encoding="utf-8",
    )

    fg = snap_finder.foreground_process
    fg_name = ""
    if fg is not None and getattr(fg, "name_hex", None):
        try:
            fg_name = bytes.fromhex(fg.name_hex).decode("mac_roman", errors="replace")
        except ValueError:
            fg_name = ""

    return {
        "startup_volume": root_vol,
        "window_title": front.title,
        "before_png": str(before_png),
        "before_png_sha256": before_sha,
        "after_png": str(after_png),
        "after_png_sha256": after_sha,
        "screen_manifest": str(manifest_path),
        "pixels_changed": before_sha != after_sha,
        "finder_front_after_quit": fg_name,
    }


def run_trial(args: argparse.Namespace) -> int:
    artifacts = args.artifacts.resolve()
    artifacts.mkdir(parents=True, exist_ok=True)
    source = args.system.resolve(strict=True)
    app_bin = _discover_app_bin(args.app_bin)

    worktree_bin = SHEEPSHAVER / "src" / "Unix" / "SheepShaver"
    if "NS_SLOT_BINARY" not in os.environ and worktree_bin.is_file():
        os.environ["NS_SLOT_BINARY"] = str(worktree_bin)

    run_id = f"g93-2-batch-{secrets.token_hex(4)}"
    work = artifacts / f"run-{run_id}"
    work.mkdir(mode=0o700, parents=True, exist_ok=True)
    disc_dir = work / "upgrade-disc"
    lib_root = work / "library"
    orig_copy = work / "original.dsk"
    clone_copy = work / "clone.dsk"
    bmp_in_dir = work / "bmp-inputs"
    bmp_in_dir.mkdir(parents=True, exist_ok=True)
    oracle_tmp = work / "oracle"
    oracle_tmp.mkdir(parents=True, exist_ok=True)
    extracted_dir = artifacts / "offline-extracted"
    extracted_dir.mkdir(parents=True, exist_ok=True)

    summary: dict[str, Any] = {
        "verdict": "UNMEASURED",
        "profile": PROFILE,
        "rtc_epoch": RTC_EPOCH_PIN,
        "source_system": str(source),
        "app_bin": str(app_bin),
        "app_bin_sha256": _sha256_file(app_bin),
        "pinned_pef_sha256": PINNED_PEF_SHA256,
        "pinned_resource_sha256": PINNED_RESOURCE_SHA256,
        "artifacts": str(artifacts),
    }

    try:
        # 1. Prepare & sign unified Upgrade Disc and run admission controls.
        _, admission_report = _run_trial_tool(
            "prepare-upgrade-disc", str(app_bin), str(disc_dir), "--target-os", "9.3"
        )
        assert isinstance(admission_report, dict)
        summary["admission_controls"] = admission_report
        (artifacts / "admission_controls.json").write_text(
            json.dumps(admission_report, indent=2) + "\n", encoding="utf-8"
        )
        if not all(admission_report["controls"].values()):
            raise RuntimeError(f"Admission controls failed: {admission_report['controls']}")
        pinned_app = admission_report["pinned_app"]
        if (
            pinned_app["data_fork_sha256"] != PINNED_PEF_SHA256
            or pinned_app["resource_fork_sha256"] != PINNED_RESOURCE_SHA256
        ):
            raise RuntimeError(f"Pinned SheepBatchImage hashes mismatched: {pinned_app}")

        # 2. Retain unmodified original copy and clone private writable copy.
        session.clone_disk(source, orig_copy)
        orig_sha_before = _sha256_file(orig_copy)
        session.clone_disk(orig_copy, clone_copy)
        summary["original_sha256_before"] = orig_sha_before

        # 3. Install fault-injection matrix across journal boundaries.
        summary["install_fault_injection"] = _exercise_install_faults(
            work=work, orig_copy=orig_copy, orig_sha=orig_sha_before, disc_dir=disc_dir
        )

        # 4. Clean unified Upgrade Disc install onto main clone.
        _, install_receipt = _run_trial_tool(
            "install-upgrade-disc",
            str(lib_root),
            "g93-2-batch-vm",
            str(clone_copy),
            str(orig_copy),
            str(disc_dir),
        )
        assert isinstance(install_receipt, dict)
        summary["install_receipt"] = install_receipt

        vm_dir = lib_root / "g93-2-batch-vm"
        installed_disk = vm_dir / "system.dsk"
        _, os_detected = _run_trial_tool("detect-os", str(lib_root), "g93-2-batch-vm")
        summary["os_detected_after_install"] = os_detected

        _, offline_app_pre = _run_trial_tool(
            "inspect-file", str(installed_disk), "/Applications (Mac OS 9)/SheepBatchImage"
        )
        _, offline_user_pre = _run_trial_tool(
            "inspect-file", str(installed_disk), "/Applications (Mac OS 9)/UserKeep.txt"
        )
        summary["offline_pre_boot_inspect"] = {
            "sheepbatchimage": offline_app_pre,
            "user_keep": offline_user_pre,
        }
        assert isinstance(offline_app_pre, dict) and isinstance(offline_user_pre, dict)
        if not offline_app_pre.get("present") or not offline_user_pre.get("present"):
            raise RuntimeError("Offline pre-boot inspection failed")

        # 5. Build deterministic BMP test vectors & C11 oracle outputs and seed onto system.dsk.
        oracle_exe = _build_c11_oracle(oracle_tmp / "bin")
        test_specs = [
            ("img_01.bmp", 37, 29, False, 1),
            ("img_02.bmp", 65, 41, True, 7),
            ("img_03.bmp", 101, 73, False, 13),
            ("collide.bmp", 17, 19, False, 5),
        ]
        oracle_outputs: dict[str, bytes] = {}
        for fname, w, h, td, seed in test_specs:
            raw = _make_bmp(w, h, top_down=td, seed=seed)
            (bmp_in_dir / fname).write_bytes(raw)
            if fname != "collide.bmp":
                out_name = fname.replace(".bmp", "_out.bmp")
                oracle_outputs[out_name] = _oracle_convert(oracle_exe, oracle_tmp, fname, raw)

        sentinel_path = oracle_tmp / "collide_out.bmp"
        sentinel_path.write_bytes(COLLIDE_SENTINEL)
        _, seed_report = _run_trial_tool(
            "seed-batch-work",
            str(installed_disk),
            str(bmp_in_dir),
            "--sentinel",
            str(sentinel_path),
        )
        summary["seeded_inputs"] = seed_report

        # 6. Boot Mac OS 9.2.2 v02.28 WITHOUT install media attached.
        boot1_dir = artifacts / "boot1-convert"
        boot1_dir.mkdir(parents=True, exist_ok=True)
        with ExitStack() as stack:
            def make_runner(*params, **kwargs):
                runner = session.SlotRunner(*params, **kwargs)
                runner.scored_log_files = stack
                runner.label = f"g93-2-batch-{secrets.token_hex(4)}"
                return runner

            guest = session.GuestSession(
                installed_disk,
                work / "ui-boot1",
                profile=PROFILE,
                runner_factory=make_runner,
                extra_env={
                    "NS_MACHINE_CAPABILITY": "enhanced",
                    "NS_UI_AUTH": "1",
                    "NS_NVRAM_NATIVE_WIRE": "0",
                    "NS_RTC_EPOCH": RTC_EPOCH_PIN,
                    "NS_HYBRID": "0",
                    "NS_WEBVIEW": "0",
                    "NS_NW_GMAC": "0",
                },
                foreground_qualified=True,
                finder_shadow=False,
                native=native_nvram.launch_inputs("off"),
                timeout=360,
                emulator_args=(
                    "--fastappletalk",
                    "false",
                    "--noclipboard",
                    "true",
                    "--nonet",
                    "true",
                    "--hybrid",
                    "false",
                    "--webview",
                    "false",
                ),
            )
            stack.callback(guest.close)
            guest.start()
            summary["boot1_lease"] = guest.lease_identity.to_dict()
            _, provenance, _launch = journey.validate_provenance(guest)
            summary["boot1_provenance"] = provenance

            if not drive._await_ready(guest.runner, 300):
                raise RuntimeError("Boot 1 Finder READY missing")
            console = guest.attach_console()
            summary["sheepbatchimage_live"] = _launch_and_convert_batch_image(
                guest, console, boot1_dir
            )

            final_log, shutdown_info = _shutdown_from_finder(guest, console)
            dserr_v = failure_bundle.analyze_dserr(final_log)
            guest.runner.copy_artifacts(boot1_dir)
            summary["boot1_fastpath"] = fast_path.receipts(
                final_log, runner="g93-2-batch-image", best_effort_warning=True
            )
            summary["boot1_dserr"] = asdict(dserr_v)
            summary["boot1_shutdown"] = shutdown_info
            summary["boot1_vm_state_lines"] = [
                ln.strip() for ln in final_log.splitlines() if "[VM-STATE]" in ln
            ]

        sv_ok1, sv_rc1, sv_out1, sv_err1 = _run_screen_verdict(
            Path(summary["sheepbatchimage_live"]["screen_manifest"]),
            boot1_dir / "boot.log",
        )
        summary["boot1_screen_verdict"] = {
            "ok": sv_ok1,
            "rc": sv_rc1,
            "stdout": sv_out1,
            "stderr": sv_err1,
        }

        # 7. Offline HFS+ fork/metadata + output BMP C11/byte parity verification (no mount).
        _, offline_app_post = _run_trial_tool(
            "inspect-file", str(installed_disk), "/Applications (Mac OS 9)/SheepBatchImage"
        )
        assert isinstance(offline_app_post, dict)
        summary["offline_post_boot_app"] = offline_app_post

        bmp_parity: dict[str, Any] = {}
        bmp_all_match = True
        for out_name, expected_bytes in oracle_outputs.items():
            ext_path = extracted_dir / out_name
            _, insp_out = _run_trial_tool(
                "inspect-file",
                str(installed_disk),
                f"/Applications (Mac OS 9)/BatchOutput/{out_name}",
                "--extract-data",
                str(ext_path),
            )
            assert isinstance(insp_out, dict)
            actual_bytes = ext_path.read_bytes() if ext_path.is_file() else b""
            matched = insp_out.get("present") is True and actual_bytes == expected_bytes
            if not matched:
                bmp_all_match = False
            bmp_parity[out_name] = {
                "present": insp_out.get("present"),
                "bytes": len(actual_bytes),
                "expected_bytes": len(expected_bytes),
                "sha256": _sha256_bytes(actual_bytes),
                "expected_sha256": _sha256_bytes(expected_bytes),
                "byte_identical": matched,
            }

        sentinel_ext = extracted_dir / "collide_out.bmp"
        _, insp_sentinel = _run_trial_tool(
            "inspect-file",
            str(installed_disk),
            "/Applications (Mac OS 9)/BatchOutput/collide_out.bmp",
            "--extract-data",
            str(sentinel_ext),
        )
        sentinel_ok = (
            isinstance(insp_sentinel, dict)
            and insp_sentinel.get("present") is True
            and sentinel_ext.read_bytes() == COLLIDE_SENTINEL
        )
        summary["offline_bmp_parity"] = {
            "all_match": bmp_all_match,
            "outputs": bmp_parity,
            "collision_sentinel_preserved": sentinel_ok,
        }

        # 8. Removal fault-injection matrix + refusal of in-place OS downgrade + clean app removal.
        summary["remove_fault_injection"] = _exercise_remove_faults(
            work=work,
            orig_copy=orig_copy,
            orig_sha=orig_sha_before,
            installed_vm_dir=vm_dir,
        )

        _, os_remove_err = _run_trial_tool(
            "remove-package",
            str(lib_root),
            "g93-2-batch-vm",
            str(orig_copy),
            "org.sheepstation.os",
            expect_fail=True,
        )
        summary["os_downgrade_removal_refused"] = {
            "refused": True,
            "error": os_remove_err,
        }

        _, remove_report = _run_trial_tool(
            "remove-package",
            str(lib_root),
            "g93-2-batch-vm",
            str(orig_copy),
            "org.sheepstation.sheepbatchimage",
        )
        assert isinstance(remove_report, dict)
        summary["remove_report"] = remove_report

        # Verify converted outputs & sentinel & UserKeep survive app removal intact.
        outputs_preserved = True
        for out_name, expected_bytes in oracle_outputs.items():
            post_ext = extracted_dir / f"post_remove_{out_name}"
            _, insp_post = _run_trial_tool(
                "inspect-file",
                str(installed_disk),
                f"/Applications (Mac OS 9)/BatchOutput/{out_name}",
                "--extract-data",
                str(post_ext),
            )
            if not (isinstance(insp_post, dict) and insp_post.get("present") is True and post_ext.read_bytes() == expected_bytes):
                outputs_preserved = False
        summary["post_remove_outputs_preserved"] = outputs_preserved

        # 9. Clean post-removal guest boot + authentic POWERDOWN.
        boot2_dir = artifacts / "boot2-post-remove"
        boot2_dir.mkdir(parents=True, exist_ok=True)
        with ExitStack() as stack2:
            def make_runner2(*params, **kwargs):
                runner = session.SlotRunner(*params, **kwargs)
                runner.scored_log_files = stack2
                runner.label = f"g93-2-postrm-{secrets.token_hex(4)}"
                return runner

            guest2 = session.GuestSession(
                installed_disk,
                work / "ui-boot2",
                profile=PROFILE,
                runner_factory=make_runner2,
                extra_env={
                    "NS_MACHINE_CAPABILITY": "enhanced",
                    "NS_UI_AUTH": "1",
                    "NS_NVRAM_NATIVE_WIRE": "0",
                    "NS_RTC_EPOCH": RTC_EPOCH_PIN,
                    "NS_HYBRID": "0",
                    "NS_WEBVIEW": "0",
                    "NS_NW_GMAC": "0",
                },
                foreground_qualified=True,
                finder_shadow=False,
                native=native_nvram.launch_inputs("off"),
                timeout=360,
                emulator_args=(
                    "--fastappletalk",
                    "false",
                    "--noclipboard",
                    "true",
                    "--nonet",
                    "true",
                    "--hybrid",
                    "false",
                    "--webview",
                    "false",
                ),
            )
            stack2.callback(guest2.close)
            guest2.start()
            summary["boot2_lease"] = guest2.lease_identity.to_dict()
            _, provenance2, _launch2 = journey.validate_provenance(guest2)
            summary["boot2_provenance"] = provenance2

            if not drive._await_ready(guest2.runner, 300):
                raise RuntimeError("Boot 2 Finder READY missing")
            console2 = guest2.attach_console()
            b2_frames: list[dict[str, str]] = []
            for idx in range(3):
                fpath = boot2_dir / f"finder_settled_{idx}.png"
                console2.capture(fpath)
                b2_frames.append({"file": fpath.name, "sha256": _sha256_file(fpath)})
                if idx < 2:
                    time.sleep(0.35)
            b2_manifest = boot2_dir / "screen_manifest.json"
            b2_manifest.write_text(
                json.dumps({"frames": b2_frames}, indent=2) + "\n", encoding="utf-8"
            )

            final_log2, shutdown_info2 = _shutdown_from_finder(guest2, console2)
            dserr_v2 = failure_bundle.analyze_dserr(final_log2)
            guest2.runner.copy_artifacts(boot2_dir)
            summary["boot2_fastpath"] = fast_path.receipts(
                final_log2, runner="g93-2-post-remove", best_effort_warning=True
            )
            summary["boot2_dserr"] = asdict(dserr_v2)
            summary["boot2_shutdown"] = shutdown_info2
            summary["boot2_vm_state_lines"] = [
                ln.strip() for ln in final_log2.splitlines() if "[VM-STATE]" in ln
            ]

        sv_ok2, sv_rc2, sv_out2, sv_err2 = _run_screen_verdict(
            b2_manifest, boot2_dir / "boot.log"
        )
        summary["boot2_screen_verdict"] = {
            "ok": sv_ok2,
            "rc": sv_rc2,
            "stdout": sv_out2,
            "stderr": sv_err2,
        }

        orig_sha_after = _sha256_file(orig_copy)
        summary["original_sha256_after"] = orig_sha_after

        all_ok = (
            sv_ok1
            and sv_ok2
            and dserr_v.status == "clean"
            and dserr_v2.status == "clean"
            and shutdown_info["powerdown"]
            and shutdown_info2["powerdown"]
            and any("guest-controlled" in ln for ln in summary["boot1_vm_state_lines"])
            and any("guest-controlled" in ln for ln in summary["boot2_vm_state_lines"])
            and summary["sheepbatchimage_live"]["pixels_changed"]
            and offline_app_post.get("present") is True
            and offline_app_post.get("data_fork_sha256") == PINNED_PEF_SHA256
            and offline_app_post.get("resource_fork_sha256") == PINNED_RESOURCE_SHA256
            and offline_app_post.get("file_type") == "APPL"
            and offline_app_post.get("creator") == "SbI1"
            and bmp_all_match
            and sentinel_ok
            and outputs_preserved
            and remove_report.get("removed") is True
            and remove_report.get("app_gone") is True
            and remove_report.get("receipt_gone") is True
            and remove_report.get("os_version_after") == "9.3"
            and remove_report.get("user_file_preserved") is True
            and remove_report.get("original_byte_identical") is True
            and orig_sha_before == orig_sha_after
        )
        summary["verdict"] = "PASS" if all_ok else "FAIL"
    except Exception as exc:
        summary["verdict"] = "FAIL"
        summary["error"] = str(exc)

    out_json = artifacts / "g93_2_verdict.json"
    out_json.write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(summary, indent=2))
    # Clean up large temporary disk clones while retaining receipts, logs, and screenshots.
    shutil.rmtree(work, ignore_errors=True)
    return 0 if summary["verdict"] == "PASS" else 1


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--system", type=Path, default=DEFAULT_SYSTEM)
    parser.add_argument("--app-bin", type=Path, default=None)
    parser.add_argument("--artifacts", type=Path, default=DEFAULT_ARTIFACTS)
    args = parser.parse_args()
    return run_trial(args)


if __name__ == "__main__":
    raise SystemExit(main())
