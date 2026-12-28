#!/usr/bin/env python3
"""Interleaved quiet CINEBENCH 2003 A/B benchmark across SheepStation binaries.

Must run under ``SheepShaver/tools/ns-boot-lock.sh exclusive --measurement`` on
an idle host (``load5 < 2.5`` by default). Compares:
  - Arm A: ``a8a2f4ea`` (``NS_UI_AUTH=0``)
  - Arm B: ``5722f765`` (``NS_UI_AUTH=0``)
  - Arm C: ``5722f765`` (``NS_UI_AUTH=1``)
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
import signal
import socket
import statistics
import subprocess
import sys
import tempfile
import time
import uuid
from pathlib import Path
from PIL import Image, ImageChops

E2E_DIR = Path(__file__).resolve().parent
REPO_ROOT = E2E_DIR.parents[1]
TOOLS_DIR = REPO_ROOT / "SheepShaver" / "tools"
sys.path.insert(0, str(E2E_DIR))
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))
from sse2e import vnc as vnc_mod

from sse2e import driver, fast_path, finder, ocr, session  # noqa: E402
from sse2e.harness_boot import TEST_BOOT_ARG, mark_test_boot  # noqa: E402

SLOT_BOOT = REPO_ROOT / "SheepShaver" / "tools" / "ss-slot-boot.sh"
SLOTS_ROOT = Path(os.environ.get("NS_SLOTS_ROOT", "/tmp/ss-slots"))

BENCH_MEDIA = Path("/Users/Shared/macemu/bench-media")
DEFAULT_DISK = Path("/Users/Shared/macemu/macos922-import-source.dsk")
DEFAULT_CD = BENCH_MEDIA / "classicbench-cinebench-2003.cdr"
DEFAULT_SIT = Path("/Users/Shared/macemu/cinebench_2003.sit")

CASTLE_CROP = (320, 145, 620, 450)
BTN_RENDER_1CPU = (78, 350)
SCORE_BOX = (135, 335, 235, 368)
PANEL_BOX = (0, 290, 260, 460)


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def lc_uuid(path: Path) -> str | None:
    out = subprocess.run(["otool", "-l", str(path)], capture_output=True, text=True)
    lines = out.stdout.splitlines()
    for i, ln in enumerate(lines):
        if "cmd LC_UUID" in ln:
            for sub in lines[i : i + 5]:
                if "uuid " in sub:
                    return sub.strip().split()[-1]
    return None


def build_cd_from_sit(sit_path: Path, out_cdr: Path) -> Path:
    """Create a 2048-byte-aligned APM HFS+ .cdr from cinebench_2003.sit."""
    if not sit_path.is_file():
        raise FileNotFoundError(f"Missing archive: {sit_path}")
    out_cdr.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="cb-cdr-") as td:
        stage = Path(td) / "stage"
        stage.mkdir()
        subprocess.run(["unar", "-q", "-o", str(stage), str(sit_path)], check=True)
        base = out_cdr.with_suffix("")
        subprocess.run(
            [
                "hdiutil", "create", "-fs", "HFS+", "-layout", "SPUD",
                "-volname", "ClassicBench", "-srcfolder", str(stage),
                "-format", "UDTO", "-ov", str(base),
            ],
            check=True,
        )
        size = out_cdr.stat().st_size
        rem = size % 2048
        if rem != 0:
            with out_cdr.open("ab") as f:
                f.write(b"\x00" * (2048 - rem))
    return out_cdr


def parse_kv(path: Path) -> dict[str, str]:
    return dict(
        line.split("=", 1)
        for line in path.read_text(errors="replace").splitlines()
        if "=" in line
    )


def find_slot_by_label(label: str, timeout: float = 45.0) -> tuple[Path, dict[str, str]]:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        for slot_dir in sorted(SLOTS_ROOT.glob("slot*")):
            lease_path = slot_dir / "lease"
            if not lease_path.is_file():
                continue
            try:
                data = parse_kv(lease_path)
            except OSError:
                continue
            if data.get("label") == label and data.get("emu_pid", "").isdigit():
                rundir = data.get("rundir", "")
                if rundir and Path(rundir).is_dir() and (Path(rundir) / "prefs").is_file():
                    return lease_path, data
        time.sleep(0.05)
    raise RuntimeError(f"Timed out waiting for slot lease with label={label!r}")


def vnc_port_from_prefs(prefs: Path) -> int:
    for line in prefs.read_text().splitlines():
        parts = line.split()
        if len(parts) == 2 and parts[0] == "vncport":
            return int(parts[1])
    raise RuntimeError(f"No vncport in {prefs}")


def proc_cpu_seconds(pid: int) -> float | None:
    out = subprocess.run(["ps", "-o", "cputime=", "-p", str(pid)], capture_output=True, text=True)
    s = out.stdout.strip()
    if not s:
        return None
    parts = s.split(":")
    try:
        if len(parts) == 2:
            return int(parts[0]) * 60.0 + float(parts[1])
        if len(parts) == 3:
            return int(parts[0]) * 3600.0 + int(parts[1]) * 60.0 + float(parts[2])
    except ValueError:
        return None
    return None


def ocr_text(img_path: Path, crop: tuple[int, int, int, int] | None = None, psm: int = 6) -> str:
    with Image.open(img_path) as im:
        if crop:
            im = im.crop(crop)
        im = im.resize((im.width * 2, im.height * 2), Image.Resampling.NEAREST)
        with tempfile.NamedTemporaryFile(suffix=".png", delete=False) as tf:
            tmp_path = Path(tf.name)
        try:
            im.save(tmp_path, format="PNG")
            return ocr.read(tmp_path, psm=psm).strip()
        finally:
            tmp_path.unlink(missing_ok=True)


def is_menubar_candidate(im: Image.Image) -> bool:
    rgb = im.convert("RGB")
    pts = [rgb.getpixel((x, 10)) for x in (350, 390, 430)]
    div = rgb.getpixel((390, 19))
    bg = rgb.getpixel((30, 440))
    menu_ok = all(min(p) >= 195 and (max(p) - min(p)) <= 20 for p in pts) and max(div) <= 70
    bg_ok = bg[2] >= bg[0] + 25 and bg[2] >= 120
    return menu_ok and bg_ok


def is_trash_drawn(im: Image.Image) -> bool:
    rgb = im.convert("RGB")
    bright = 0
    for x in range(572, 612, 4):
        for y in range(442, 456, 3):
            c = rgb.getpixel((x, y))
            if min(c) >= 180 and (max(c) - min(c)) <= 25:
                bright += 1
    return bright >= 6


def is_control_strip_drawn(im: Image.Image) -> bool:
    rgb = im.convert("RGB")
    for x in (10, 40, 80, 120):
        top = rgb.getpixel((x, 456))
        hi = rgb.getpixel((x, 457))
        if max(top) > 20 or min(hi) < 170 or (max(hi) - min(hi)) > 20:
            return False
    return True


def is_desktop_ready(im: Image.Image) -> bool:
    return is_menubar_candidate(im) and is_trash_drawn(im) and is_control_strip_drawn(im)


def extract_score_int(panel_ocr: str, score_ocr: str) -> int | None:
    for text in (panel_ocr, score_ocr):
        m = re.search(r"(\d{2,4})\s*CB[- ]?CPU", text, re.IGNORECASE)
        if m:
            return int(m.group(1))
    return None


def castle_digest_and_diff(png_path: Path, ref_crop_img: Image.Image | None) -> tuple[str, int | None, Image.Image]:
    with Image.open(png_path) as im:
        crop = im.convert("RGB").crop(CASTLE_CROP)
        digest = hashlib.sha256(crop.tobytes()).hexdigest()
        max_diff = None
        if ref_crop_img is not None:
            diff = ImageChops.difference(crop, ref_crop_img)
            extrema = diff.getextrema()
            max_diff = max(hi for _, hi in extrema)
        return digest, max_diff, crop


def extract_boot_witnesses(boot_log_path: Path) -> dict:
    txt = boot_log_path.read_text(errors="replace")
    lines = txt.splitlines()

    def last_match(pat: str) -> str | None:
        rx = re.compile(pat)
        hits = [ln for ln in lines if rx.search(ln)]
        return hits[-1] if hits else None

    af0_live = [ln for ln in lines if "[UI-AUTH] AF0-LIVE" in ln]
    nonzero_post_init = []
    boot_ready = False
    for ln in af0_live:
        if "from=ffff to=0000" in ln:
            boot_ready = True
        elif boot_ready and ("value=0000" not in ln and "to=0000" not in ln):
            nonzero_post_init.append(ln)

    fp_receipt = fast_path.receipts(txt, runner="run_cinebench_ab.py")
    return {
        "architecture": last_match(r"\[ARCHITECTURE\] architecture="),
        "vm_policy": last_match(r"\[VM-STATE\] policy="),
        "vm_state": last_match(r"\[VM-STATE\] state="),
        "sysv": last_match(r"\[SYSV\] osVersion="),
        **fp_receipt,
        "af0_live_count": len(af0_live),
        "nonzero_af0_post_init": nonzero_post_init,
        "ui_auth_begin": last_match(r"\[UI-AUTH\] BEGIN "),
        "ui_auth_service": last_match(r"\[UI-AUTH\] SERVICE "),
    }


def wait_for_quiet_load5(max_load5: float, wait_s: float) -> list[float]:
    deadline = time.monotonic() + wait_s
    while True:
        la = list(os.getloadavg())
        if la[1] < max_load5:
            return la
        if time.monotonic() >= deadline:
            raise RuntimeError(
                f"Host load5={la[1]:.2f} >= {max_load5:.2f} after {wait_s:.0f}s wait"
            )
        print(
            f"[wait-load5] load=({la[0]:.2f}, {la[1]:.2f}, {la[2]:.2f}) >= {max_load5:.2f}; sleeping 10s...",
            flush=True,
        )
        time.sleep(10.0)


def launch_cinebench(ui, run_dir: Path | None = None) -> None:
    """Authenticate setup before the render interval on both A/B arms."""
    finder.open_volume(ui, "ClassicBench", selection_name="classic",
                       key_delay=0.08, select_settle=0.4)
    if run_dir:
        ui.vnc.capture(str(run_dir / "02-cd-window.png"))
    finder.open_folder(ui, "CINEBENCH 2003", parent_title="ClassicBench",
                       key_delay=0.08, select_settle=0.5)
    if run_dir:
        ui.vnc.capture(str(run_dir / "03-cb-folder.png"))
    finder.dispatch_open(ui, "cine", parent_title="CINEBENCH 2003",
                         key_delay=0.08, select_settle=0.5, clear=False)


def run_one(
    out_root: Path,
    run_idx: int,
    arm_name: str,
    binary: Path,
    ui_auth: int,
    disk_img: Path,
    cd_img: Path,
    max_load5: float,
    wait_load5_s: float,
) -> dict:
    load_pre = wait_for_quiet_load5(max_load5, wait_load5_s)
    run_dir = out_root / f"run{run_idx:02d}-{arm_name}"
    if run_dir.exists():
        shutil.rmtree(run_dir)
    run_dir.mkdir(parents=True)
    label = f"cb-ab-r{run_idx}-{arm_name}-{uuid.uuid4().hex[:6]}"
    console_env: dict[str, str] = {}
    session.apply_console_transport_env(console_env)
    cmd = mark_test_boot([
        str(SLOT_BOOT),
        "--profile", "newworld-native-product-v0228",
        "--binary", str(binary),
        "--clone-ata",
        "--timeout", "600",
        "--label", label,
        "--env", "NS_M18_GUEST_VM_OFF=0",
        "--env", f"NS_M18_ATA_IMAGE={disk_img}",
        "--env", "NS_M18_ATAPI_DEVICE=1",
        "--env", f"NS_M18_ATAPI_IMAGE={cd_img}",
        "--env", "NS_SDL_HIDE_WINDOW=1",
        "--env", f"NS_UI_AUTH={ui_auth}",
        *[arg for k, v in console_env.items() for arg in ("--env", f"{k}={v}")],
    ])
    ui_dir = run_dir / "ui"
    ui_dir.mkdir()
    cmd.extend(["--env", f"NS_UI_DUMP_DIR={ui_dir.resolve()}"])
    wrap_log = (run_dir / "wrap.log").open("w")
    proc = subprocess.Popen(cmd, stdout=wrap_log, stderr=subprocess.STDOUT)
    vnc = None
    slot_rundir = None
    emu_pid = None

    try:
        _, lease = find_slot_by_label(label, timeout=45.0)
        t_emu0 = time.monotonic()
        slot_rundir = Path(lease["rundir"])
        emu_pid = int(lease["emu_pid"])
        vnc_port = vnc_port_from_prefs(slot_rundir / "prefs")

        vnc = session.open_console_for_log(
            slot_rundir / "boot.log",
            timeout=45.0,
            expected_peer_pid=emu_pid,
            legacy_port=vnc_port,
        )

        tmp = run_dir / "_poll.png"
        t_boot = time.monotonic()
        while time.monotonic() - t_boot < 150.0:
            vnc.capture(str(tmp))
            with Image.open(tmp) as im:
                if is_desktop_ready(im):
                    im.save(run_dir / "01-desktop.png")
                    break
            time.sleep(0.25)
        else:
            raise RuntimeError("SheepStation timed out waiting for desktop")
        boot_s = time.monotonic() - t_boot
        time.sleep(2.5)

        ui = driver.UiDriver(vnc=vnc, dump_dir=ui_dir, artifacts_dir=run_dir,
                             alive=lambda: proc.poll() is None)
        launch_cinebench(ui, run_dir)

        p_main = run_dir / "04-main.png"
        t_app = time.monotonic()
        while time.monotonic() - t_app < 45.0:
            vnc.capture(str(p_main))
            txt = ocr_text(p_main, psm=6).lower()
            if "rendering (1 cpu" in txt or "start all tests" in txt:
                break
            time.sleep(1.0)
        else:
            raise RuntimeError(
                f"Cinebench 2003 main window did not appear: {ocr_text(p_main, psm=6)[:200]!r}"
            )
        time.sleep(1.5)
        vnc.capture(str(p_main))

        t_start = time.monotonic()
        cpu0 = proc_cpu_seconds(emu_pid)
        vnc.click(*BTN_RENDER_1CPU)
        print(f"[{run_idx:02d}/{arm_name}] Started CINEBENCH 2003 1-CPU render (load5={load_pre[1]:.2f})", flush=True)

        p_cur = run_dir / "05-render-cur.png"
        deadline_r = t_start + 400.0
        score_text = ""
        t_done = None
        while time.monotonic() < deadline_r:
            time.sleep(1.0)
            vnc.capture(str(p_cur))
            now = time.monotonic()
            st = ocr_text(p_cur, crop=SCORE_BOX, psm=7).strip()
            if any(ch.isdigit() for ch in st) and "---" not in st:
                t_done = now
                score_text = st
                break
        if t_done is None:
            raise RuntimeError("Timed out waiting for Cinebench score")
        cpu1 = proc_cpu_seconds(emu_pid)
        time.sleep(1.5)
        p_done = run_dir / "06-render-done.png"
        vnc.capture(str(p_done))
        wall_s = round(t_done - t_start, 3)
        cpu_s = round(cpu1 - cpu0, 3) if (cpu0 is not None and cpu1 is not None) else None
        panel_ocr = ocr_text(p_done, crop=PANEL_BOX, psm=6).strip()
        load_post = list(os.getloadavg())

        try:
            vnc.key("super-q")
            time.sleep(1.5)
        except Exception:
            pass
        try:
            os.kill(emu_pid, signal.SIGUSR1)
        except ProcessLookupError:
            pass
        t_sd = time.monotonic()
        while time.monotonic() - t_sd < 25.0 and proc.poll() is None:
            time.sleep(0.5)
        if proc.poll() is None:
            try:
                os.kill(emu_pid, signal.SIGTERM)
            except ProcessLookupError:
                pass
            try:
                proc.wait(timeout=35)
            except subprocess.TimeoutExpired:
                try:
                    os.kill(emu_pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass
                proc.wait(timeout=10)
    finally:
        if vnc:
            try:
                vnc.close(shutdown_reactor=False)
            except Exception:
                pass
        if proc.poll() is None:
            if emu_pid:
                try:
                    os.kill(emu_pid, signal.SIGTERM)
                except ProcessLookupError:
                    pass
            try:
                proc.wait(timeout=35)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=10)
        wrap_log.close()

    if slot_rundir:
        for fn in ("boot.log", "prefs", "lease", "launch"):
            src = slot_rundir / fn
            if src.is_file():
                shutil.copy2(src, run_dir / fn)

    witnesses = extract_boot_witnesses(run_dir / "boot.log") if (run_dir / "boot.log").is_file() else {}
    score_val = extract_score_int(panel_ocr, score_text)
    res = {
        "run": run_idx,
        "arm": arm_name,
        "binary": str(binary),
        "ui_auth": ui_auth,
        "boot_s": round(boot_s, 3),
        "score_cb_cpu": score_val,
        "score_ocr": score_text,
        "panel_ocr": panel_ocr,
        "wall_s": wall_s,
        "cpu_s": cpu_s,
        "load_pre": [round(x, 2) for x in load_pre],
        "load_post": [round(x, 2) for x in load_post],
        "witnesses": witnesses,
        "done_png": str(p_done),
    }
    print(
        f"[{run_idx:02d}/{arm_name}] DONE score={score_val} ({score_text!r}) "
        f"wall={wall_s}s cpu={cpu_s}s load5={load_pre[1]:.2f}->{load_post[1]:.2f} "
        f"fastpath={witnesses.get('jitFastPathState')} af0_cnt={witnesses.get('af0_live_count')}",
        flush=True,
    )
    return res


def summarize_arms(runs: list[dict]) -> dict:
    by_arm: dict[str, list[dict]] = {}
    for r in runs:
        by_arm.setdefault(r["arm"], []).append(r)
    summary = {}
    for arm, items in by_arm.items():
        walls = [x["wall_s"] for x in items]
        cpus = [x["cpu_s"] for x in items if x["cpu_s"] is not None]
        scores = [x["score_cb_cpu"] for x in items if x["score_cb_cpu"] is not None]
        summary[arm] = {
            "n": len(items),
            "scores": scores,
            "score_mean": round(statistics.mean(scores), 2) if scores else None,
            "score_median": round(statistics.median(scores), 2) if scores else None,
            "wall_s": walls,
            "wall_mean": round(statistics.mean(walls), 3) if walls else None,
            "wall_median": round(statistics.median(walls), 3) if walls else None,
            "cpu_s": cpus,
            "cpu_mean": round(statistics.mean(cpus), 3) if cpus else None,
            "cpu_median": round(statistics.median(cpus), 3) if cpus else None,
        }
    return summary


def main() -> int:
    ap = argparse.ArgumentParser(description="Quiet interleaved CINEBENCH 2003 A/B runner")
    ap.add_argument("--bin-a", type=Path, required=True, help="Arm A binary (a8a2f4ea)")
    ap.add_argument("--bin-b", type=Path, required=True, help="Arm B/C binary (5722f765)")
    ap.add_argument("--disk", type=Path, default=DEFAULT_DISK, help="Source 9.2.2 disk image (cloned via cp -c)")
    ap.add_argument("--cd", type=Path, default=DEFAULT_CD, help="ClassicBench .cdr image")
    ap.add_argument("--sit", type=Path, default=DEFAULT_SIT, help="cinebench_2003.sit if building .cdr")
    ap.add_argument("--out", type=Path, required=True, help="Output artifact directory")
    ap.add_argument("--rounds", type=int, default=3, help="Interleaved A/B/C rounds (default 3)")
    ap.add_argument("--max-load5", type=float, default=2.5, help="Max allowed host load5 before each run")
    ap.add_argument("--wait-load5", type=float, default=300.0, help="Seconds to wait for load5 < max-load5")
    ap.add_argument("--dry-run", action="store_true", help="Print plan without booting")
    args = ap.parse_args()

    if not args.dry_run and os.environ.get("NS_BOOT_ADMITTED") != "exclusive":
        print("ERROR: must run under SheepShaver/tools/ns-boot-lock.sh exclusive --measurement", file=sys.stderr)
        return 2

    cd_img = args.cd
    if not cd_img.is_file():
        if args.dry_run:
            print(f"[dry-run] would build {cd_img} from {args.sit}")
        else:
            cd_img = build_cd_from_sit(args.sit, cd_img)

    if args.dry_run:
        la = os.getloadavg()
        print(
            json.dumps(
                {
                    "bin_a": str(args.bin_a),
                    "bin_b": str(args.bin_b),
                    "disk": str(args.disk),
                    "cd": str(cd_img),
                    "rounds": args.rounds,
                    "max_load5": args.max_load5,
                    "loadavg": [round(x, 2) for x in la],
                },
                indent=2,
            )
        )
        return 0

    for label, p in (("bin-a", args.bin_a), ("bin-b", args.bin_b), ("disk", args.disk), ("cd", cd_img)):
        if not p.is_file():
            raise SystemExit(f"ERROR: missing {label}: {p}")

    args.out.mkdir(parents=True, exist_ok=True)
    arms = [
        ("A_a8a2f4ea_ui0", args.bin_a, 0),
        ("B_5722f765_ui0", args.bin_b, 0),
        ("C_5722f765_ui1", args.bin_b, 1),
    ]
    schedule = []
    for _ in range(args.rounds):
        schedule.extend(arms)

    results = {
        "disk": str(args.disk),
        "disk_sha256": sha256_file(args.disk),
        "cd": str(cd_img),
        "cd_sha256": sha256_file(cd_img),
        "binaries": {
            "A_a8a2f4ea": {"path": str(args.bin_a), "sha256": sha256_file(args.bin_a), "lc_uuid": lc_uuid(args.bin_a)},
            "B_5722f765": {"path": str(args.bin_b), "sha256": sha256_file(args.bin_b), "lc_uuid": lc_uuid(args.bin_b)},
        },
        "rounds": args.rounds,
        "max_load5": args.max_load5,
        "runs": [],
    }

    ref_crop = None
    ref_sha = None
    try:
        for idx, (arm_name, binary, ui_auth) in enumerate(schedule, 1):
            res = run_one(
                args.out, idx, arm_name, binary, ui_auth,
                args.disk, cd_img, args.max_load5, args.wait_load5,
            )
            digest, max_diff, crop = castle_digest_and_diff(Path(res["done_png"]), ref_crop)
            if ref_crop is None:
                ref_crop = crop
                ref_sha = digest
                max_diff = 0
            else:
                crop.close()
            res["castle_crop_sha256"] = digest
            res["castle_crop_max_abs_diff"] = max_diff
            res["castle_crop_matches_ref"] = (digest == ref_sha and max_diff == 0)
            results["runs"].append(res)
            (args.out / "summary.partial.json").write_text(json.dumps(results, indent=2) + "\n")

        results["arm_summary"] = summarize_arms(results["runs"])
        (args.out / "summary.json").write_text(json.dumps(results, indent=2) + "\n")
        print("\n=== CINEBENCH 2003 QUIET A/B SUMMARY ===", flush=True)
        print(json.dumps(results["arm_summary"], indent=2), flush=True)
        return 0
    except ocr.OcrUnmeasured as exc:
        print(f"INCONCLUSIVE: {exc}", flush=True)
        return 4
    finally:
        if ref_crop is not None:
            ref_crop.close()
        vnc_mod.shutdown()


if __name__ == "__main__":
    raise SystemExit(main())
