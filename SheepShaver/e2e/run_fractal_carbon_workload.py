"""Layer-4 AltiVec Fractal Carbon + CarbonLib 1.6 + RPC workload on v02.28.

Exercises genuine application-code AltiVec on ``newworld-e2e-v0228`` with live
CarbonLib 1.6, ``RPC_METHOD_UI_SNAPSHOT`` (``id=17``) options (``foreground-v1``,
``census-v1``, and ``dialogText`` static-text inspection), Wave 2c region OCR
under ``sse2e.ocr``'s confirm-never-refute policy (``OcrUnmeasured`` ->
``INCONCLUSIVE``), and `[ALTIVEC-CENSUS]` comparison across G4 NEON JIT,
``NS_JIT_SKIP_OPC=4`` C++ interpreter oracle, and ``NS_CPU_MODEL=g3`` scalar arms.
"""
from __future__ import annotations

import argparse
from dataclasses import dataclass
import fcntl
import hashlib
import importlib
import json
from pathlib import Path
import plistlib
import re
import shutil
import subprocess
import sys
import tempfile
from typing import Any, Callable

from PIL import Image

HERE = Path(__file__).resolve().parent
TOOLS_DIR = HERE.parent / "tools"
for _p in (str(HERE), str(TOOLS_DIR)):
    if _p not in sys.path:
        sys.path.insert(0, _p)

from sheeplib import software_stage  # noqa: E402
from sse2e import (  # noqa: E402
    altivec_census,
    app_runner,
    finder,
    guards,
    journey,
    menus,
    ocr,
    process_census,
    system_alert,
    uidump,
)

PROFILE = "newworld-e2e-v0228"
DEFAULT_DISK_ASSET = "disk-apps-922"
DEFAULT_FRACTAL_HQX = Path("/Users/Shared/macemu/altivecfractalcarbon.hqx")
DEFAULT_CARBONLIB_BIN = Path("/Users/Shared/macemu/CarbonLib_1.6_extension.bin")
CARBONLIB16_SHA256 = "839c4b7a1c0796caf87834e23f880a692ff64c4fcb01fc34f8dace6d407bd7d6"
HFSPLUS_MOUNT_LOCK = Path("/tmp/newsheep-native-hfsplus-build.lock")

APP_NAME = "AltiVec Fractal Carbon"
APP_SIGNATURE_HEX = "64645046"
VOLUME_NAME = "FractalCarbon"
CANVAS_CROP_BOX = (4, 42, 636, 440)
TITLE_OCR_BOX = (0, 20, 640, 42)
ABOUT_OCR_BOX = (110, 42, 520, 430)
ELAPSED_TITLE_RE = re.compile(
    r"Elapsed Time:\s*([0-9]+(?:\.[0-9]+)?)\s*seconds\s*-\s*Achieving\s*([0-9]+(?:\.[0-9]+)?)\s*MegaFlops"
)


@dataclass(frozen=True)
class FractalCarbonConfig:
    disk_asset: str = DEFAULT_DISK_ASSET
    disk_path: Path | None = None
    fractal_hqx: Path = DEFAULT_FRACTAL_HQX
    carbonlib_bin: Path = DEFAULT_CARBONLIB_BIN
    profile: str = PROFILE
    slot: int | None = None
    shared_slot: bool = False
    timeout: int = 420
    keep_workdir: bool = False
    cpu_model: str | None = None
    skip_opc4: bool = False
    launch_timeout: float = 45.0
    render_timeout: float = 180.0


def mode_label(cfg: FractalCarbonConfig) -> str:
    if cfg.skip_opc4:
        return "g4-interp-opc4"
    if cfg.cpu_model == "g3":
        return "g3-scalar"
    return "g4-neon-jit"


def parse_render_title(title: str) -> tuple[float, float] | None:
    """Return ``(elapsed_seconds, megaflops)`` if ``title`` matches Fractal Carbon completion."""
    m = ELAPSED_TITLE_RE.search(title or "")
    if m is None:
        return None
    return (float(m.group(1)), float(m.group(2)))


def compute_canvas_digest(screenshot_path: Path) -> dict[str, Any]:
    """Compute SHA-256 over the raw RGB fractal canvas inside ``CANVAS_CROP_BOX``."""
    with Image.open(screenshot_path) as opened:
        rgb = opened.convert("RGB")
        width, height = rgb.size
        box = (
            max(0, min(CANVAS_CROP_BOX[0], width)),
            max(0, min(CANVAS_CROP_BOX[1], height)),
            max(0, min(CANVAS_CROP_BOX[2], width)),
            max(0, min(CANVAS_CROP_BOX[3], height)),
        )
        crop = rgb.crop(box)
        return {
            "cropBox": list(box),
            "size": list(crop.size),
            "sha256": hashlib.sha256(crop.tobytes()).hexdigest(),
        }


def prepare_carbonlib16_disk(
    source_disk: Path,
    cl16_bin: Path,
    dest_disk: Path,
    *,
    run_fn: Callable[..., subprocess.CompletedProcess[Any]] = subprocess.run,
    lock_path: Path = HFSPLUS_MOUNT_LOCK,
    verify_hfs: bool = True,
) -> dict[str, Any]:
    """Clone ``source_disk`` and upgrade ``System Folder/Extensions/CarbonLib`` to 1.6."""
    if not source_disk.is_file():
        raise app_runner.MissingWorkloadAsset(f"missing system disk: {source_disk}")
    if not cl16_bin.is_file():
        raise app_runner.MissingWorkloadAsset(f"missing CarbonLib 1.6 MacBinary: {cl16_bin}")

    dest_disk.parent.mkdir(parents=True, exist_ok=True)
    run_fn(["cp", "-c", str(source_disk), str(dest_disk)], check=True)

    with tempfile.TemporaryDirectory(prefix="ns-cl16-") as td_s:
        td = Path(td_s)
        run_fn(["unar", "-q", "-o", str(td), str(cl16_bin)], check=True)
        matches = list(td.rglob("CarbonLib"))
        if not matches:
            raise RuntimeError(f"unar did not extract CarbonLib from {cl16_bin}")
        cl_src = matches[0]
        mountpoint = td / "mnt"
        mountpoint.mkdir()
        lock_path.parent.mkdir(parents=True, exist_ok=True)
        lock_path.touch(exist_ok=True)
        with lock_path.open("r+") as lock_file:
            fcntl.flock(lock_file.fileno(), fcntl.LOCK_EX)
            try:
                att = run_fn(
                    [
                        "/usr/bin/hdiutil",
                        "attach",
                        "-imagekey",
                        "diskimage-class=CRawDiskImage",
                        "-readwrite",
                        "-nobrowse",
                        "-noverify",
                        "-owners",
                        "on",
                        "-mountpoint",
                        str(mountpoint),
                        "-plist",
                        str(dest_disk),
                    ],
                    check=True,
                    capture_output=True,
                )
                plist_data = plistlib.loads(att.stdout)
                devs = [
                    ent["dev-entry"]
                    for ent in plist_data.get("system-entities", [])
                    if ent.get("dev-entry")
                ]
                try:
                    dst_ext = mountpoint / "System Folder" / "Extensions" / "CarbonLib"
                    dst_ext.unlink(missing_ok=True)
                    run_fn(
                        ["/usr/bin/ditto", "--rsrc", "--extattr", str(cl_src), str(dst_ext)],
                        check=True,
                    )
                finally:
                    if devs:
                        run_fn(["/usr/bin/hdiutil", "detach", devs[0]], check=True)
            finally:
                fcntl.flock(lock_file.fileno(), fcntl.LOCK_UN)

    receipt: dict[str, Any] = {
        "version": "1.6.0",
        "sourceBin": str(cl16_bin),
        "installedDisk": str(dest_disk),
    }
    if verify_hfs:
        hfsplus = importlib.import_module("ns_hfs_disk_receipt")
        reader = hfsplus.Reader(dest_disk)
        try:
            _, vol, _ = hfsplus.select_volume(reader, hfsplus.parse_apm(reader))
            info = next(
                (
                    item
                    for item in vol.catalog_inventory()
                    if item.get("path") == "/System Folder/Extensions/CarbonLib"
                ),
                None,
            )
            if info is None:
                raise RuntimeError("CarbonLib missing on upgraded clone")
            df = info["dataFork"]
            fork = hfsplus.Fork(
                df["size"],
                df["totalBlocks"],
                [hfsplus.Extent(a, c) for a, c in df["extents"]],
            )
            sha256 = hashlib.sha256(vol.read_fork(fork, "CarbonLib")).hexdigest()
            if sha256 != CARBONLIB16_SHA256:
                raise RuntimeError(
                    f"unexpected CarbonLib sha256 {sha256} (expected {CARBONLIB16_SHA256})"
                )
            receipt.update(
                {
                    "dataSize": int(df["size"]),
                    "rsrcSize": int(info["resourceFork"]["size"]),
                    "sha256": sha256,
                }
            )
        finally:
            reader.close()
    return receipt


DEFAULT_STAGE_CACHE_DIR = Path.home() / "Library" / "Application Support" / "SheepStation" / "staged"


def stage_fractal_disc(
    hqx_path: Path,
    dest_img: Path,
    *,
    cache_dir: Path = DEFAULT_STAGE_CACHE_DIR,
    stage_fn: Callable[..., tuple[Path, bool]] = software_stage.stage,
    run_fn: Callable[..., subprocess.CompletedProcess[Any]] = subprocess.run,
) -> dict[str, Any]:
    """Stage ``altivecfractalcarbon.hqx`` into a whitespace-free APFS-cloned ``.img``."""
    if not hqx_path.is_file():
        raise app_runner.MissingWorkloadAsset(f"missing AltiVec Fractal Carbon archive: {hqx_path}")
    staged_src, cache_hit = stage_fn(hqx_path, cache_dir=cache_dir, volume_name=VOLUME_NAME)
    dest_img.parent.mkdir(parents=True, exist_ok=True)
    run_fn(["cp", "-c", str(staged_src), str(dest_img)], check=True)
    return {
        "sourceArchive": str(hqx_path),
        "stagedSource": str(staged_src),
        "cacheHit": bool(cache_hit),
        "atapiImage": str(dest_img),
        "volumeName": VOLUME_NAME,
    }


def _find_render_window(snap: uidump.Snapshot) -> tuple[uidump.Window, tuple[float, float]] | None:
    for win in snap.windows:
        parsed = parse_render_title(win.title)
        if parsed is not None:
            return (win, parsed)
    return None


def _menu_item_enabled(snap: uidump.Snapshot, menu_title: str, item_text: str) -> bool | None:
    if snap.menu_bar is None:
        return None
    menu = snap.menu_bar.menu(menu_title)
    if menu is None:
        return None
    for item in menu.items:
        if item.text == item_text:
            return bool(item.enabled)
    return None


def extract_cpu_and_altivec_receipts(log_text: str) -> dict[str, Any]:
    """Parse ``[ALTIVEC-CENSUS]`` and G3/G4 PVR/OFCI/Gestalt receipts from ``boot.log``."""
    census = altivec_census.parse_altivec_census(log_text)
    app_pcs: list[dict[str, Any]] = []
    nk_lvewx_forms: list[dict[str, Any]] = []
    for entry in census["top_forms"]:
        pc_val = int(entry["first_pc"], 16)
        if 0x01000000 <= pc_val < 0x40000000:
            app_pcs.append(entry)
        if entry["form"] == "lvewx" or entry["first_pc"].endswith("113dc"):
            nk_lvewx_forms.append(entry)

    pvr_lines: list[str] = []
    for line in log_text.splitlines():
        if any(
            tag in line
            for tag in (
                "NS_CPU_MODEL",
                "PVR=",
                "/cpus/PowerPC,",
                "PowerPC,750",
                "Gestalt('ppcf')",
                "ppcf=",
                "[CPU-MODEL]",
                "[FORCE_AV]",
            )
        ):
            pvr_lines.append(line.strip())

    return {
        "armed": census["armed"],
        "unknownOp4": census["unknown_op4"],
        "ready": census["ready"],
        "shutdown": census["shutdown"],
        "deltaReadyToShutdown": census["delta_ready_to_shutdown"],
        "appPcForms": app_pcs,
        "nkLvewxForms": nk_lvewx_forms,
        "topForms": census["top_forms"],
        "uniqueFirstPcs": census["unique_first_pcs"],
        "cpuIdentityLines": pvr_lines[:20],
    }


def _confirm_ocr_region_non_refuting(
    image_path: Path,
    region: tuple[int, int, int, int],
    expected: str,
    *,
    crop_out: Path,
    psm: int | None = None,
    confirm_fn: Callable[..., ocr.RegionConfirmResult] = ocr.confirm_region_text,
) -> dict[str, Any]:
    """Confirm OCR text cleanly under confirm-never-refute semantics.

    ``ocr.OcrUnmeasured`` is explicitly preserved so ``app_runner`` scores
    missing/unreadable OCR as ``INCONCLUSIVE`` (exit 4), never ``FAIL``.
    """
    try:
        res = confirm_fn(
            image_path,
            region,
            expected,
            grayscale=True,
            psm=psm,
            save_crop_path=crop_out,
        )
    except ocr.OcrUnmeasured:
        raise
    return {
        "confirmed": res.confirmed,
        "expected": res.expected,
        "text": res.result.text,
        "region": list(res.result.region),
        "reason": res.reason,
        "cropPath": str(crop_out),
    }


def build_workload_spec(
    cfg: FractalCarbonConfig,
    *,
    disc_img: Path,
    prep_receipts: dict[str, Any],
    finder_factory: Callable[..., finder.Finder] = finder.Finder,
    confirm_ocr_fn: Callable[..., ocr.RegionConfirmResult] = ocr.confirm_region_text,
    select_menu_fn: Callable[..., Any] = menus.select_menu,
    validate_dialog_text_fn: Callable[..., list[str]] = uidump.qualified_dialog_text,
) -> app_runner.AppWorkloadSpec:
    """Build the Layer-4 ``AppWorkloadSpec`` for AltiVec Fractal Carbon on ``v02.28``."""
    label = f"fractal-carbon-{mode_label(cfg)}"
    extra_env: dict[str, str] = {
        "NS_M18_ATAPI_IMAGE": str(disc_img),
        "NS_M18_ATAPI_DEVICE": "1",
        "NS_ALTIVEC_FALLBACK_CENSUS": "1",
        "NS_UI_PROCESS_CENSUS": "1",
        "NS_UI_PROCESS_CENSUS_GUEST_FULL": "1",
        "NS_UI_DIALOG_TEXT": "1",
        "NS_UI_FOREGROUND_SNAPSHOT": "1",
    }
    if cfg.skip_opc4:
        extra_env["NS_JIT_SKIP_OPC"] = "4"
    if cfg.cpu_model:
        extra_env["NS_CPU_MODEL"] = cfg.cpu_model

    rpc_holder: dict[str, Any] = {"client": None}

    def _build_journey() -> journey.JourneySpec:
        def _attach_rpc(ctx: journey.JourneyContext) -> str:
            # Reuse the console's client: attach_rpc() closes it, and with it all guest input.
            client = (getattr(ctx.driver.session, "_rpc_client", None)
                      or ctx.driver.session.attach_rpc())
            ctx.driver.use_rpc_snapshots(client)
            rpc_holder["client"] = client
            return "rpc-attached"

        def _open_volume(ctx: journey.JourneyContext) -> str:
            fndr = finder_factory(ctx.driver)
            # open_path closes the Finder windows saved open on the disk; open_volume waits for
            # an empty desktop and times out behind them.
            fndr.open_path([VOLUME_NAME], timeout=30.0)
            return VOLUME_NAME

        def _launch_app(ctx: journey.JourneyContext) -> str:
            fndr = finder_factory(ctx.driver)
            ctx.state["launchStartedAt"] = ctx.clock()
            snap_app = fndr.open_app(
                APP_NAME,
                parent_title=VOLUME_NAME,
                app_process_name=APP_NAME,
                timeout=cfg.launch_timeout,
            )
            owner = snap_app.foreground_process
            if owner is None or not (owner.named(APP_NAME) or owner.signature_hex == APP_SIGNATURE_HEX):
                raise RuntimeError(f"unexpected foreground owner after launch: {owner!r}")
            ctx.state["useAltiVecEnabledAtLaunch"] = _menu_item_enabled(
                snap_app, "File", "Use AltiVec"
            )
            ctx.driver.capture_screen(ctx.artifacts_dir / "01-launched.png")
            return APP_NAME

        def _await_render(ctx: journey.JourneyContext) -> str:
            def _render_done(snap: uidump.Snapshot) -> bool:
                return _find_render_window(snap) is not None

            snap_done = ctx.driver.wait_for(
                _render_done,
                step="fractal_render_complete",
                timeout=cfg.render_timeout,
                poll=0.5,
            )
            found = _find_render_window(snap_done)
            assert found is not None
            win, (elapsed_s, megaflops) = found
            render_wall_s = max(0.0, ctx.clock() - float(ctx.state["launchStartedAt"]))
            render_png = ctx.artifacts_dir / "02-render-complete.png"
            ctx.driver.capture_screen(render_png)
            digest = compute_canvas_digest(render_png)
            ctx.state["render"] = {
                "windowTitle": win.title,
                "guestElapsedSeconds": elapsed_s,
                "guestMegaFlops": megaflops,
                "renderWallS": round(render_wall_s, 3),
                "useAltiVecEnabled": _menu_item_enabled(snap_done, "File", "Use AltiVec"),
                "canvas": digest,
                "screenshotPath": str(render_png),
            }
            return f"{elapsed_s:.1f}s/{megaflops:.1f}MF"

        def _verify_census(ctx: journey.JourneyContext) -> str:
            client = rpc_holder["client"]
            nonce = "fc-census-1"
            raw = client.ui_snapshot(nonce=nonce, processes="census-v1")
            (ctx.artifacts_dir / "rpc-census.json").write_text(
                json.dumps(raw, indent=2), encoding="utf-8"
            )
            parsed = process_census.Census.parse(raw, nonce)
            has_app = any(
                p.named(APP_NAME) or p.signature_hex == APP_SIGNATURE_HEX
                for p in parsed.processes
            )
            has_finder = any(p.named("Finder") for p in parsed.processes)
            if not has_app or not has_finder:
                raise RuntimeError(
                    f"census missing expected processes (has_app={has_app}, has_finder={has_finder})"
                )
            ctx.state["rpcCensus"] = {
                "nonce": nonce,
                "processCount": len(parsed.processes),
                "signatures": [p.signature_hex for p in parsed.processes],
                "appSignatureHex": APP_SIGNATURE_HEX,
            }
            return f"count={len(parsed.processes)}"

        def _verify_about_dialog(ctx: journey.JourneyContext) -> str:
            s_now = ctx.driver.snapshot(enforce_guards=False)
            apple_menu = s_now.menu_bar.menu("Apple") if s_now.menu_bar else None
            if apple_menu is None or not apple_menu.items:
                raise RuntimeError("Apple menu missing before About verification")
            about_label = apple_menu.items[0].text
            select_menu_fn(
                ctx.driver,
                "Apple",
                about_label,
                allow_shortcut=True,
                snapshot=s_now,
            )
            with uidump.foreground_snapshots(), uidump.dialog_text_snapshots():
                snap_about = ctx.driver.wait_for(
                    lambda s: (
                        s.front_window() is not None
                        and s.front_window().is_dialog
                        and s.raw.get("dialogText", {}).get("status") == "COMPLETE"
                    ),
                    step="fractal_about_dialog_text",
                    timeout=20.0,
                    poll=0.25,
                    enforce_guards=False,
                )
            about_dlg = snap_about.front_window()
            assert about_dlg is not None
            texts = validate_dialog_text_fn(snap_about, about_dlg)
            joined = " ".join(texts)
            if "Parallel Fractal Code Demonstration" not in joined:
                raise RuntimeError(f"unexpected About dialogText items: {texts!r}")
            about_png = ctx.artifacts_dir / "03-about-dialog.png"
            ctx.driver.capture_screen(about_png)
            (ctx.artifacts_dir / "rpc-about-dialog.json").write_text(
                json.dumps(snap_about.raw, indent=2), encoding="utf-8"
            )
            ctx.state["aboutDialogText"] = {
                "nonce": snap_about.nonce,
                "windowPtr": about_dlg._d.get("ptr"),
                "items": texts,
                "screenshotPath": str(about_png),
            }
            ctx.driver.key("return")
            ctx.driver.wait_for(
                lambda s: not s.modal_active and _find_render_window(s) is not None,
                step="fractal_about_dismiss",
                timeout=15.0,
                poll=0.25,
            )
            return f"items={len(texts)}"

        def _quit_app(ctx: journey.JourneyContext) -> str:
            fndr = finder_factory(ctx.driver)
            fndr.quit_to_finder(app_name=APP_NAME, save_policy="discard", timeout=30.0)
            ctx.driver.capture_screen(ctx.artifacts_dir / "04-quit-finder.png")
            return "finder"

        return journey.JourneySpec(
            name=label,
            profile=cfg.profile,
            steps=(
                journey.JourneyStep("attach_rpc", _attach_rpc),
                journey.JourneyStep("open_volume", _open_volume),
                journey.JourneyStep("launch_app", _launch_app),
                journey.JourneyStep("await_render", _await_render),
                journey.JourneyStep("verify_census", _verify_census),
                journey.JourneyStep("verify_about_dialog", _verify_about_dialog),
                journey.JourneyStep("quit_to_finder", _quit_app),
            ),
        )

    def _post_verify(pctx: app_runner.PostRunContext) -> dict[str, Any]:
        failures: list[str] = []
        sh = pctx.shutdown_info or {}
        if sh.get("exit_code") != 0 or sh.get("powerdown") is not True:
            failures.append(f"shutdown_unclean:{sh.get('exit_code')}:{sh.get('powerdown')}")

        render_png = Path(pctx.state["render"]["screenshotPath"])
        about_png = Path(pctx.state["aboutDialogText"]["screenshotPath"])
        ocr_receipts = {
            "renderTitle": _confirm_ocr_region_non_refuting(
                render_png,
                TITLE_OCR_BOX,
                "Elapsed Time:",
                crop_out=pctx.artifacts / "ocr-crop-title.png",
                confirm_fn=confirm_ocr_fn,
            ),
            "aboutDialog": _confirm_ocr_region_non_refuting(
                about_png,
                ABOUT_OCR_BOX,
                "Parallel Fractal Code Demonstration",
                crop_out=pctx.artifacts / "ocr-crop-about.png",
                psm=6,
                confirm_fn=confirm_ocr_fn,
            ),
        }

        av_receipts = extract_cpu_and_altivec_receipts(pctx.log_text)
        if not av_receipts["armed"]:
            failures.append("altivec_census_unarmed")
        if av_receipts["unknownOp4"] not in (0, None):
            failures.append(f"unknown_op4={av_receipts['unknownOp4']}")
        delta = av_receipts["deltaReadyToShutdown"] or {}
        av_delta = int(delta.get("altivec_total") or 0)
        if cfg.cpu_model == "g3":
            if av_delta != 0:
                failures.append(f"g3_expected_zero_altivec_delta_got_{av_delta}")
        else:
            if av_delta <= 0:
                failures.append(f"expected_positive_altivec_delta_got_{av_delta}")
            if cfg.skip_opc4 and not av_receipts["appPcForms"]:
                failures.append("skip_opc4_missing_app_pc_altivec_hits")

        return {
            "fields": {
                "workloadMode": mode_label(cfg),
                "carbonLib16": prep_receipts["carbonLib16"],
                "stagedMedia": prep_receipts["stagedMedia"],
                "render": pctx.state["render"],
                "rpcCensus": pctx.state["rpcCensus"],
                "aboutDialogText": pctx.state["aboutDialogText"],
                "ocrConfirmations": ocr_receipts,
                "altivecCensus": av_receipts,
            },
            "failures": failures,
        }

    about_allowed = (
        system_alert.Allowed(
            APP_NAME, "", "requested About Parallel Fractal Demo dialog"
        ),
    )
    return app_runner.AppWorkloadSpec(
        name=label,
        profile=cfg.profile,
        runner_name="fractal_carbon_workload",
        journey_builder=_build_journey,
        post_run_verifier=_post_verify,
        disk_asset=cfg.disk_asset,
        foreground_qualified=True,
        # Match the interpreter oracle and JIT census arms.
        finder_shadow=False,
        extra_env=extra_env,
        restore_settle_s=0.0,
        allow_exclusive_admission=True,
        guard_pipeline_factory=lambda: guards.default_pipeline(
            allow=system_alert.ALLOWLIST + about_allowed,
            expected_dialogs=about_allowed,
        ),
    )


def run_once(
    cfg: FractalCarbonConfig,
    artifacts_dir: Path,
    *,
    disk_preparer: Callable[..., dict[str, Any]] = prepare_carbonlib16_disk,
    disc_stager: Callable[..., dict[str, Any]] = stage_fractal_disc,
    run_workload_fn: Callable[..., dict[str, Any]] = app_runner.run_app_workload,
    json_out: Path | None = None,
) -> dict[str, Any]:
    """Prepare isolated CarbonLib 1.6 clone + FractalCarbon disc, then execute ``run_app_workload``."""
    artifacts = Path(artifacts_dir)
    artifacts.mkdir(parents=True, exist_ok=True)
    source_disk = (
        cfg.disk_path.resolve()
        if cfg.disk_path is not None
        else app_runner.resolve_disk_asset(cfg.disk_asset)
    )
    prep_dir = Path(tempfile.mkdtemp(prefix="ns-fc-prep-"))
    try:
        prep_disk = prep_dir / "system-cl16.dsk"
        disc_img = prep_dir / "fractal-carbon.img"
        cl_receipt = disk_preparer(source_disk, cfg.carbonlib_bin, prep_disk)
        stage_receipt = disc_stager(cfg.fractal_hqx, disc_img)
        spec = build_workload_spec(
            cfg,
            disc_img=disc_img,
            prep_receipts={"carbonLib16": cl_receipt, "stagedMedia": stage_receipt},
        )
        res = run_workload_fn(
            spec,
            artifacts,
            source_disk=prep_disk,
            slot=cfg.slot,
            timeout=cfg.timeout,
            shared_slot=cfg.shared_slot,
            keep_workdir=cfg.keep_workdir,
            json_out=json_out,
        )
        if cfg.keep_workdir:
            res["prepWorkdir"] = str(prep_dir)
        return res
    finally:
        if not cfg.keep_workdir:
            shutil.rmtree(prep_dir, ignore_errors=True)


def _build_parser() -> argparse.ArgumentParser:
    parser = app_runner.add_common_args(
        argparse.ArgumentParser(
            description="Run AltiVec Fractal Carbon + CarbonLib 1.6 + RPC workload on v02.28."
        ),
        default_disk_asset=DEFAULT_DISK_ASSET,
        default_timeout=420,
    )
    parser.add_argument(
        "--profile",
        default=PROFILE,
        help=f"Boot profile name (default: {PROFILE})",
    )
    parser.add_argument(
        "--fractal-hqx",
        type=Path,
        default=DEFAULT_FRACTAL_HQX,
        help=f"Path to AltiVec Fractal Carbon archive (default: {DEFAULT_FRACTAL_HQX})",
    )
    parser.add_argument(
        "--carbonlib-bin",
        type=Path,
        default=DEFAULT_CARBONLIB_BIN,
        help=f"Path to CarbonLib 1.6 MacBinary (default: {DEFAULT_CARBONLIB_BIN})",
    )
    parser.add_argument(
        "--cpu-model",
        choices=("g4", "g3"),
        default=None,
        help="Optional NS_CPU_MODEL arm ('g4' or 'g3')",
    )
    parser.add_argument(
        "--skip-opc4",
        action="store_true",
        help="Set NS_JIT_SKIP_OPC=4 to route opcode-4 instructions through the C++ interpreter oracle",
    )
    parser.add_argument(
        "--render-timeout",
        type=float,
        default=180.0,
        help="Seconds to wait for Elapsed Time / MegaFlops window title completion",
    )
    return parser


def config_from_namespace(ns: argparse.Namespace) -> FractalCarbonConfig:
    base = app_runner.AppRunnerConfig.from_namespace(ns)
    return FractalCarbonConfig(
        disk_asset=base.disk_asset,
        disk_path=base.disk,
        fractal_hqx=ns.fractal_hqx,
        carbonlib_bin=ns.carbonlib_bin,
        profile=str(getattr(ns, "profile", PROFILE) or PROFILE),
        slot=base.slot,
        shared_slot=base.shared_slot,
        timeout=base.timeout,
        keep_workdir=base.keep_workdir,
        cpu_model=ns.cpu_model,
        skip_opc4=bool(ns.skip_opc4),
        render_timeout=float(ns.render_timeout),
    )


def main(argv: list[str] | None = None) -> int:
    """CLI entrypoint returning 0 on PASS, 1 on FAIL, and 4 on UNMEASURED/INCONCLUSIVE."""
    def _spec_stub(ns: argparse.Namespace, _art: Path) -> app_runner.AppWorkloadSpec:
        cfg = config_from_namespace(ns)
        name = f"fractal-carbon-{mode_label(cfg)}"
        return app_runner.AppWorkloadSpec(name=name, profile=cfg.profile, runner_name=name)

    def _run_ns(ns: argparse.Namespace, artifacts: Path) -> dict[str, Any]:
        cfg = config_from_namespace(ns)
        return run_once(cfg, artifacts, json_out=ns.json_out)

    def _status(ns: argparse.Namespace, res: dict[str, Any]) -> str:
        cfg = config_from_namespace(ns)
        render = res.get("render") or {}
        metric = ""
        if "guestElapsedSeconds" in render and "guestMegaFlops" in render:
            metric = (
                f" elapsed={render['guestElapsedSeconds']}s"
                f" megaflops={render['guestMegaFlops']}"
                f" sha={str(render.get('canvas', {}).get('sha256', ''))[:12]}"
            )
        err = f": {res.get('error')}" if res.get("error") else ""
        return f"{res['verdict']}: fractal-carbon-{mode_label(cfg)}{metric} (exit={res['exit_code']}){err}"

    return app_runner.run_app_cli(
        _spec_stub,
        _build_parser(),
        argv,
        run_fn=_run_ns,
        artifacts_root=HERE / "artifacts",
        status_line_fn=_status,
    )


if __name__ == "__main__":
    raise SystemExit(main())
