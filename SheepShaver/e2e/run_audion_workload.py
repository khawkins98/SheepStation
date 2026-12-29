#!/usr/bin/env python3
"""#3536: Panic Audion 3.0.2 Classic MP3 encode & AltiVec census workload.

Reference Layer-4 ``sse2e.app_runner`` workload: drives Panic Audion 3.0.2 on
Mac OS 9.2.2 (v02.28, Coherent Memory, default guest-controlled VM) via
``app_runner.run_app_workload``, ``app_ui``, ``menus``, ``finder``, and
``file_dialog``, then verifies encoded MP3/WAV output and ``[ALTIVEC-CENSUS]`` /
``[AUDIO-OUT]`` receipts.
"""
from __future__ import annotations

import argparse
from contextlib import suppress
from dataclasses import dataclass
from pathlib import Path
import sys
from typing import Any, Callable

HERE = Path(__file__).resolve().parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

from sse2e import (  # noqa: E402
    altivec_census,
    app_runner,
    app_ui,
    audio_receipt,
    drive,
    file_dialog,
    guards,
    hfs_extract,
    journey,
    menus,
    modal_alert,
    session as session_mod,
    system_alert,
    uidump,
    waits,
)
from sse2e.driver import UiDriver  # noqa: E402

PROFILE = "newworld-e2e-v0228"
DEFAULT_DISC_ASSET = "disc-audion-302"
DEFAULT_DISC_IMAGE = Path("/Users/Shared/macemu/workloads/audion/audion-302-disc.img")
DEFAULT_DISK_ASSET = "disk-ref-922"


def _resolve_default_disc_image() -> Path:
    try:
        return app_runner.resolve_disk_asset(DEFAULT_DISC_ASSET)
    except Exception:
        return DEFAULT_DISC_IMAGE
ENCODERS = ("default", "pmlame")
CPU_MODELS = ("g4", "g3")
CPU_MODEL_RECEIPT_PREFIX = {
    "g4": "[CPU-MODEL] model=g4 pvr=0x000c0000 of_node=/cpus/PowerPC,G4@0",
    "g3": "[CPU-MODEL] model=g3 pvr=0x00080000 of_node=/cpus/PowerPC,750@0",
}
AUDION_MODAL_RULES = (
    modal_alert.KnownModal("internet-mp3-helper", "Cancel", ("Internet MP3 links",)),
)
AUDION_SYSTEM_ALERT_ALLOW = (
    *system_alert.ALLOWLIST,
    system_alert.Allowed("Audion 3", "", "Audion helper/trial/file dialogs emit [APP] modal=1"),
    system_alert.Allowed("Audion 3", "Select File to Encode", "Audion Encode Item file dialog emits [APP] modal=1"),
    system_alert.Allowed("Audion 3", "Open Audio File or Playlist", "Audion Open file dialog emits [APP] modal=1"),
)

# Backwards-compatible re-exports for existing callers and unit tests.
MissingWorkloadAsset = app_runner.MissingWorkloadAsset
hfsplus = hfs_extract.hfsplus
parse_altivec_census = altivec_census.parse_altivec_census
_wav_nonzero_frames = audio_receipt.wav_nonzero_frames
verify_mp3_audio = audio_receipt.verify_encoded_audio


def score_playback_audio(
    log_text: str,
    pcm_path: Path,
    play_start_line: int | None,
    play_end_line: int | None,
) -> dict[str, Any]:
    """Score Audion playback between ``play_start_line`` and ``play_end_line``."""
    return audio_receipt.score_playback_window(
        log_text, pcm_path, play_start_line, play_end_line
    )


def extract_saved_mp3(
    image: Path, out_mp3: Path, *, target_name: str = "AudionOut.mp3"
) -> dict[str, Any]:
    """Read the encoded MP3 from a stopped private clone using HFS+ inspection."""
    return hfs_extract.extract_to_path(
        image,
        out_mp3,
        target_name=target_name,
        candidate_suffix=".mp3",
        allow_hdiutil_fallback=True,
    )


def audion_guard_pipeline() -> guards.GuardPipeline:
    """Default guard pipeline allowing historical Audion 3 untitled dialog log lines."""
    return guards.default_pipeline(allow=AUDION_SYSTEM_ALERT_ALLOW)


def parse_cpu_identity(log_text: str) -> dict[str, Any]:
    """Extract `[CPU-MODEL]`, `[FORCE_AV]`, and `[EXC] PROGRAM delivered` receipts."""
    cpu_model_line: str | None = None
    force_av_line: str | None = None
    program_exc_lines: list[str] = []
    for raw_line in log_text.splitlines():
        line = raw_line.strip()
        if line.startswith("[CPU-MODEL] "):
            cpu_model_line = line
        elif line.startswith("[FORCE_AV] "):
            force_av_line = line
        elif line.startswith("[EXC] PROGRAM delivered") and len(program_exc_lines) < 16:
            program_exc_lines.append(line)
    return {
        "cpu_model_line": cpu_model_line,
        "force_av_line": force_av_line,
        "program_exc_lines": program_exc_lines,
    }


@dataclass(frozen=True)
class AudionConfig:
    """Typed workload configuration for one Panic Audion 3.0.2 Classic run."""

    encoder: str = "default"
    altivec: bool = True
    cpu_model: str | None = None
    skip_opc4: bool = False
    verify_playback: bool = False
    disc_image: Path = DEFAULT_DISC_IMAGE
    disk_asset: str = DEFAULT_DISK_ASSET
    fixture_name: str = "audion-fixture-30s.aiff"
    fixture_selection: str = "audion-f"
    volume_name: str = "Audion302"
    app_folder: str = "Audion 3.0.2"
    app_name: str = "Audion 3"
    output_name: str = "AudionOut.mp3"
    slot: int | None = None
    timeout: int = 360
    disk: Path | None = None
    json_out: Path | None = None
    keep_workdir: bool = False
    shared_slot: bool = False

    def __post_init__(self) -> None:
        if self.encoder not in ENCODERS:
            raise ValueError(f"unknown encoder {self.encoder!r}; expected {ENCODERS}")
        if self.cpu_model is not None and self.cpu_model not in CPU_MODELS:
            raise ValueError(f"unknown cpu_model {self.cpu_model!r}; expected {CPU_MODELS}")


def _is_unregistered_encoder_dialog(win: uidump.Window | None) -> bool:
    return win is not None and any("Encoder is unregistered" in (it.text or "") for it in win.items)


def _is_expected_post_encode_open_modal(
    snap: uidump.Snapshot, front_dlg: uidump.Window
) -> bool:
    """Allow only Save file dialogs or Audion's unregistered-encoder trial prompt."""
    return file_dialog.is_file_dialog(snap, mode="save") is not None or _is_unregistered_encoder_dialog(front_dlg)


def _pmlame_row_target(console_win: uidump.Window) -> tuple[int, int]:
    """Return guest coordinates for row 3 ('MP3 - PMLAME') inside Console -> Encoders."""
    name_btn = app_ui.find_item_opt(console_win, type="button", text="Name")
    if name_btn is not None:
        return (name_btn.rect.center[0], name_btn.rect.bottom + 44)
    cb = console_win.content_bounds
    return (cb.left + 50, cb.top + 94)


def build_audion_journey(cfg: AudionConfig) -> journey.JourneySpec:
    """Build the composable Layer-4 ``JourneySpec`` for Panic Audion 3.0.2."""
    non_modal = guards.GuardPipeline(
        [guards.DSErrGuard(), guards.DiskRepairGuard(), guards.SoftwareUpdateGuard()]
    )

    def _menu_wait(driver: Any, menu_title: str, item_text: str | None = None, timeout: float = 15.0) -> uidump.Snapshot:
        return menus.wait_for_menu_ready(
            driver,
            menu_title=menu_title,
            item_text=item_text,
            require_menus=("Tools",),
            forbidden_menus=("Special",),
            timeout=timeout,
            poll=0.25,
            step=f"wait_audion_menus:{menu_title}:{item_text or '*'}",
        )

    def step_open_folder(ctx: journey.JourneyContext) -> uidump.Snapshot:
        return ctx.finder.open_path((cfg.volume_name, cfg.app_folder), timeout=25.0)

    def step_launch(ctx: journey.JourneyContext) -> uidump.Snapshot:
        launch_dismissed: list[str] = []

        def _startup_modal_guard(gctx: guards.GuardContext) -> list[guards.GuardFinding]:
            if gctx.snapshot is None:
                return []
            matched = modal_alert.match_known(gctx.snapshot, AUDION_MODAL_RULES)
            if matched is not None:
                rule, win, _btn = matched
                ctx.driver.click_item(win, snap=gctx.snapshot, settle=0.5, type="button", text=rule.button)
                launch_dismissed.append(f"modal:{rule.name}->{rule.button}")
                return [guards.GuardFinding("modal_alert", "warning", "WARNING", "modal-known-dismissed", f"dismissed known modal {rule.name!r}")]
            return guards.check_modal_alert(gctx)

        launch_guards = guards.GuardPipeline([
            guards.DSErrGuard(),
            guards.DiskRepairGuard(),
            _startup_modal_guard,
            guards.SystemAlertGuard(allow=AUDION_SYSTEM_ALERT_ALLOW),
            guards.SoftwareUpdateGuard(),
        ])
        snap = ctx.finder.open_app(
            cfg.app_name, parent_title=cfg.app_folder,
            guards_pipeline=launch_guards, timeout=45.0,
        )
        ctx.state["dismissed_startup"] = list(launch_dismissed)
        return snap

    def step_dismiss_startup(ctx: journey.JourneyContext) -> list[str]:
        dismissed = app_ui.dismiss_startup_dialogs(
            ctx,
            modal_rules=AUDION_MODAL_RULES,
            window_dismissers=[("eList Signup", "Cancel")],
            ready_predicate=lambda s: (
                menus.menus_ready(s, menu_title="Tools", item_text="Encode Item...", forbidden_menus=("Special",))
                and menus.menus_ready(s, menu_title="File", item_text="Quit", require_menus=("Tools",))
            ),
            timeout=20.0,
            quiet_seconds=2.5,
            poll=0.25,
            step="audion_startup",
            guards_pipeline=non_modal,
            initial_dismissed=ctx.state.get("dismissed_startup", ()),
        )
        ctx.state["dismissed_startup"] = dismissed
        return dismissed

    def step_select_encoder(ctx: journey.JourneyContext) -> None:
        snap_main = _menu_wait(ctx.driver, "Tools", "Console", timeout=12.0)
        menus.select_submenu(ctx.driver, "Tools", "Console", "Encoders…", allow_shortcut=False, snapshot=snap_main)
        snap_enc = ctx.driver.wait_for(
            lambda s: s if any(w.visible and w.title == "Console" for w in s.windows) else None,
            step="wait_encoders_console", timeout=10.0,
        )
        console_win = next(w for w in snap_enc.windows if w.visible and w.title == "Console")
        ctx.driver.click(*_pmlame_row_target(console_win), settle=0.4, snapshot=snap_enc)
        snap_sel = ctx.driver.wait_for(
            lambda s: s if (cw := next((w for w in s.windows if w.visible and w.title == "Console"), None)) is not None
            and app_ui.find_item_opt(cw, type="button", text="Settings") is not None else None,
            step="wait_pmlame_selected", timeout=8.0,
        )
        enc_win = next(w for w in snap_sel.windows if w.visible and w.title == "Console")
        en_btn = app_ui.find_item_opt(enc_win, type="button", text="Enabled")
        if en_btn is not None and en_btn.value == 0:
            ctx.driver.click_item(enc_win, snap=snap_sel, settle=0.4, type="button", text="Enabled")
            ctx.driver.wait_for(
                lambda s: s if (cw := next((w for w in s.windows if w.visible and w.title == "Console"), None)) is not None
                and (eb := app_ui.find_item_opt(cw, type="button", text="Enabled")) is not None and eb.value != 0 else None,
                step="wait_pmlame_enabled", timeout=6.0,
            )
        snap_close = _menu_wait(ctx.driver, "File", "Close", timeout=8.0)
        menus.select_menu(ctx.driver, "File", "Close", allow_shortcut=False, snapshot=snap_close)
        ctx.driver.wait_for(
            lambda s: s if all(w.title != "Console" for w in s.windows) else None,
            step="wait_console_closed", timeout=8.0,
        )

    def step_encode_aiff(ctx: journey.JourneyContext) -> dict[str, Any]:
        snap_main = _menu_wait(ctx.driver, "Tools", "Encode Item...", timeout=15.0)
        snap_post = file_dialog.open_file(
            ctx.driver, cfg.fixture_name, path=(cfg.volume_name,), desktop=True,
            selection_text=cfg.fixture_selection,
            trigger=lambda: menus.select_menu(ctx.driver, "Tools", "Encode Item...", allow_shortcut=False, snapshot=snap_main),
            allow_submodal=_is_expected_post_encode_open_modal,
            key_delay=0.04, timeout=35.0, dismiss_timeout=20.0, clock=ctx.clock, sleep=ctx.sleep,
        )
        if (
            not _is_unregistered_encoder_dialog(snap_post.front_dialog())
            and file_dialog.is_file_dialog(snap_post, mode="save") is None
            and not any(w.visible and w.title == "Encoding Progress" for w in snap_post.windows)
        ):
            with suppress(waits.WaitTimeoutError):
                snap_post = ctx.driver.wait_for(
                    lambda s: s if (s.front_dialog() is not None or any(w.visible and w.title == "Encoding Progress" for w in s.windows)) else None,
                    step="wait_post_encode_open_transition", timeout=3.0, poll=0.25, enforce_guards=False,
                )
        ctx.driver.enforce_guards(step="post_encode_open", snapshot=snap_post, pipeline=non_modal)
        post_dlg = snap_post.front_dialog()
        if _is_unregistered_encoder_dialog(post_dlg):
            assert post_dlg is not None
            ctx.driver.click_item(post_dlg, snap=snap_post, settle=0.4, type="button", text="OK")
            snap_post = file_dialog.wait_dialog_dismissed(
                ctx.driver, post_dlg,
                allow_submodal=lambda s, _fd: file_dialog.is_file_dialog(s, mode="save") is not None,
                timeout=15.0, clock=ctx.clock, sleep=ctx.sleep,
            )
        saved_via_dialog = False
        encode_start_t, encode_start_ticks = ctx.clock(), snap_post.raw.get("ticks")
        if file_dialog.is_file_dialog(snap_post, mode="save") is not None:
            saved_via_dialog = True
            after_save = file_dialog.save_file(
                ctx.driver, cfg.output_name, path=("untitled",), desktop=True, replace=True,
                target_predicate=lambda s: bool(s.windows), key_delay=0.04,
                timeout=30.0, dismiss_timeout=20.0, clock=ctx.clock, sleep=ctx.sleep,
            )
            encode_start_t = ctx.clock()
            if after_save is not None:
                encode_start_ticks = after_save.raw.get("ticks")
        elif (post_dlg := snap_post.front_dialog()) is not None and not _is_unregistered_encoder_dialog(post_dlg):
            ctx.driver.enforce_guards(step="post_encode_unexpected_modal", snapshot=snap_post, pipeline=guards.GuardPipeline([guards.ModalAlertGuard()]))

        snap_done = app_ui.wait_progress_complete(
            ctx,
            progress_title="Encoding Progress",
            done_predicate=lambda s: (
                menus.menus_ready(s, menu_title="File", item_text="Open…", require_menus=("Tools",))
                and menus.menus_ready(s, menu_title="Tools", item_text="Encode Item...")
            ),
            expected_modals=(
                (lambda s, _fd: file_dialog.is_file_dialog(s, mode="replace") is not None, "Replace"),
                modal_alert.KnownModal("unregistered-encoder", "OK", ("Encoder is unregistered",)),
            ),
            settle_samples=2, timeout=180.0, poll=0.4,
            step="wait_audion_encode_complete", guards_pipeline=non_modal,
        )
        encode_end_t, encode_end_ticks = ctx.clock(), snap_done.raw.get("ticks")
        meta = {
            "saved_via_dialog": saved_via_dialog,
            "encode_wall_s": round(max(0.0, encode_end_t - encode_start_t), 3),
            "encode_ticks_delta": (encode_end_ticks - encode_start_ticks) if isinstance(encode_start_ticks, int) and isinstance(encode_end_ticks, int) else None,
        }
        ctx.state.update(meta)
        return meta

    def _play_and_stop(ctx: journey.JourneyContext, *, play_seconds: float, close_window: bool = False) -> None:
        snap_ctl = _menu_wait(ctx.driver, "Control", timeout=10.0)
        ctl = snap_ctl.menu_bar.menu("Control") if snap_ctl.menu_bar else None
        if ctl and (p := ctl.item("Play")) and p.enabled and ((st := ctl.item("Stop")) is None or not st.enabled):
            menus.select_menu(ctx.driver, "Control", "Play", allow_shortcut=False, snapshot=snap_ctl)
        end_play = ctx.clock() + play_seconds
        while ctx.clock() < end_play:
            ctx.driver.snapshot(timeout=8.0, enforce_guards=True)
            if (rem := end_play - ctx.clock()) > 0:
                ctx.sleep(min(1.0, rem))
        snap_play = _menu_wait(ctx.driver, "Control", timeout=10.0)
        ctl2 = snap_play.menu_bar.menu("Control") if snap_play.menu_bar else None
        if ctl2 and (st2 := ctl2.item("Stop")) and st2.enabled:
            menus.select_menu(ctx.driver, "Control", "Stop", allow_shortcut=False, snapshot=snap_play)
        # Wait past AUDIO_OUT_BURST_GAP_MS (250ms) + SDL buffer drain so the
        # completed [AUDIO-OUT] burst line lands inside this phase's log window.
        ctx.sleep(1.5)
        ctx.driver.snapshot(timeout=8.0, enforce_guards=True)
        if close_window:
            snap_close = _menu_wait(ctx.driver, "File", "Close", timeout=8.0)
            file_m = snap_close.menu_bar.menu("File") if snap_close.menu_bar else None
            if file_m and (cl := file_m.item("Close")) and cl.enabled:
                menus.select_menu(ctx.driver, "File", "Close", allow_shortcut=False, snapshot=snap_close)

    def step_verify_aiff_playback(ctx: journey.JourneyContext) -> dict[str, Any]:
        snap_for_open = _menu_wait(ctx.driver, "File", "Open…", timeout=10.0)
        ctx.state["aiff_play_start_line"] = ctx.log_cursor()
        file_dialog.open_file(
            ctx.driver, cfg.fixture_name, path=(cfg.volume_name,),
            desktop=True, selection_text=cfg.fixture_selection,
            trigger=lambda: menus.select_menu(ctx.driver, "File", "Open…", allow_shortcut=False, snapshot=snap_for_open),
            target_predicate=lambda s: menus.menus_ready(s, menu_title="Control"),
            key_delay=0.04, timeout=35.0, dismiss_timeout=20.0, clock=ctx.clock, sleep=ctx.sleep,
        )
        _play_and_stop(ctx, play_seconds=5.0, close_window=True)
        ctx.state["aiff_play_end_line"] = ctx.log_cursor()
        return {"target_name": cfg.fixture_name, "play_start_line": ctx.state["aiff_play_start_line"], "play_end_line": ctx.state["aiff_play_end_line"]}

    def step_verify_playback(ctx: journey.JourneyContext) -> dict[str, Any]:
        saved_via_dialog = bool(ctx.state.get("saved_via_dialog", False))
        target_name = cfg.output_name if saved_via_dialog else f"-{cfg.fixture_name}.mp3"
        snap_for_open = _menu_wait(ctx.driver, "File", "Open…", timeout=10.0)
        ctx.state["play_start_line"] = ctx.log_cursor()
        file_dialog.open_file(
            ctx.driver, target_name, path=("untitled",) if saved_via_dialog else (),
            desktop=True, desktop_climb_up=0 if saved_via_dialog else 2,
            selection_text="AudionOut" if saved_via_dialog else "-audion",
            trigger=lambda: menus.select_menu(ctx.driver, "File", "Open…", allow_shortcut=False, snapshot=snap_for_open),
            target_predicate=lambda s: menus.menus_ready(s, menu_title="Control"),
            key_delay=0.04, timeout=35.0, dismiss_timeout=20.0, clock=ctx.clock, sleep=ctx.sleep,
        )
        _play_and_stop(ctx, play_seconds=7.0, close_window=False)
        ctx.state["play_end_line"] = ctx.log_cursor()
        return {"target_name": target_name, "play_start_line": ctx.state["play_start_line"], "play_end_line": ctx.state["play_end_line"]}

    def step_quit(ctx: journey.JourneyContext) -> uidump.Snapshot:
        return ctx.finder.quit_to_finder(
            app_name=cfg.app_name,
            avoid_titles=("Control Window 1", "eList Signup", "Console", "Encoders"),
            modal_rules=AUDION_MODAL_RULES, save_policy="discard", timeout=30.0,
        )

    steps = [
        journey.JourneyStep("open_folder", step_open_folder, capture_after=True),
        journey.JourneyStep("launch", step_launch, capture_after=True),
        journey.JourneyStep("dismiss_startup", step_dismiss_startup, capture_after=True),
    ]
    if cfg.encoder == "pmlame":
        steps.append(journey.JourneyStep("select_encoder", step_select_encoder, capture_after=True))
    steps.append(journey.JourneyStep("encode_aiff", step_encode_aiff, capture_after=True))
    if cfg.verify_playback:
        # Audion 3.0.2's Encoding Progress dialog leaves qd.thePort dangling on
        # DisposeDialog (reproduced identically under QEMU mac99), so reopening an
        # MP3 in the same process crashes with Error Type 3 inside RGBForeColor.
        # Relaunch a clean Audion process before AIFF and MP3 playback checks.
        steps.append(journey.JourneyStep("quit_after_encode", step_quit, capture_after=True))
        steps.append(journey.JourneyStep("relaunch", step_launch, capture_after=True))
        steps.append(journey.JourneyStep("relaunch_dismiss", step_dismiss_startup, capture_after=True))
        steps.append(journey.JourneyStep("verify_aiff_playback", step_verify_aiff_playback, capture_after=True))
        steps.append(journey.JourneyStep("verify_playback", step_verify_playback, capture_after=True))
    steps.append(journey.JourneyStep("quit", step_quit, capture_after=True))
    return journey.JourneySpec(name=f"audion-{cfg.encoder}-{_mode_label(cfg)}", profile=PROFILE, steps=tuple(steps))


def _mode_label(cfg: AudionConfig) -> str:
    """Return execution-lane label distinguishing NEON JIT, --skip-opc4, G3 scalar, and OldWorld --altivec off."""
    prefix = "g3-" if cfg.cpu_model == "g3" else ""
    if cfg.skip_opc4:
        return f"{prefix}interp-opc4"
    if cfg.cpu_model == "g3":
        return "g3-scalar"
    return "altivec" if cfg.altivec else "altivec-pref-off"


def _build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--encoder", choices=ENCODERS, default="default")
    parser.add_argument(
        "--cpu-model",
        choices=CPU_MODELS,
        default=None,
        help="Optional NS_CPU_MODEL arm ('g4' or 'g3'); use 'g3' for v02.28 G3 scalar fallback",
    )
    parser.add_argument(
        "--altivec", choices=("on", "off"), default="on",
        help="Pass --altivec true/false to SheepShaver (OldWorld 'ppcf' Gestalt pref only; "
             "v02.28 exposes G4 PVR natively — use --cpu-model g3 for scalar mode or --skip-opc4 for the AltiVec interpreter arm)",
    )
    parser.add_argument("--skip-opc4", action="store_true", help="Force opcode-4 (AltiVec) to C++ interpreter via NS_JIT_SKIP_OPC=4")
    parser.add_argument("--verify-playback", action="store_true")
    parser.add_argument("--disc", type=Path, default=None)
    return app_runner.add_common_args(parser, default_disk_asset=DEFAULT_DISK_ASSET, default_timeout=360)


def _config_from_namespace(args: argparse.Namespace) -> tuple[AudionConfig, Path | None]:
    common = app_runner.AppRunnerConfig.from_namespace(args)
    disc_image = args.disc if args.disc is not None else _resolve_default_disc_image()
    cfg = AudionConfig(
        encoder=args.encoder, altivec=(args.altivec == "on"), cpu_model=args.cpu_model,
        skip_opc4=bool(args.skip_opc4), verify_playback=bool(args.verify_playback),
        disc_image=disc_image, disk_asset=common.disk_asset, slot=common.slot,
        timeout=common.timeout, disk=common.disk, json_out=common.json_out,
        keep_workdir=common.keep_workdir, shared_slot=common.shared_slot,
    )
    return cfg, common.artifacts_dir


def parse_config(argv: list[str] | None = None) -> tuple[AudionConfig, Path | None]:
    """Parse CLI arguments into ``AudionConfig`` and optional ``artifacts_dir``."""
    return _config_from_namespace(_build_parser().parse_args(argv))


def run_once(
    cfg: AudionConfig,
    artifacts: Path,
    *,
    disk_resolver: Callable[[str], Path] = app_runner.resolve_disk_asset,
    session_factory: Callable[..., Any] = session_mod.GuestSession,
    driver_factory: Callable[..., Any] = UiDriver,
    await_boot_ready_fn: Callable[..., Any] = drive._await_boot_ready,
    await_ready_fn: Callable[..., bool] = drive._await_ready,
    restore_settle_fn: Callable[..., Any] = waits.restore_settle,
    extract_fn: Callable[..., dict[str, Any]] = extract_saved_mp3,
    verify_audio_fn: Callable[..., dict[str, Any]] = verify_mp3_audio,
) -> dict[str, Any]:
    """Execute one isolated Panic Audion 3.0.2 workload boot and return structured receipts."""
    if not cfg.disc_image.is_file():
        raise MissingWorkloadAsset(f"missing Audion CD image: {cfg.disc_image}")
    artifacts = Path(artifacts).resolve()
    pcm_path = artifacts / "audio.pcm"
    mode = _mode_label(cfg)
    extra_env = {
        "NS_M18_ATAPI_IMAGE": str(cfg.disc_image),
        "NS_M18_ATAPI_DEVICE": "1",
        "SDL_AUDIODRIVER": "disk",
        "SDL_AUDIO_DISK_OUTPUT_FILE": str(pcm_path),
        "NS_AUDIO_OUT_RECEIPT": "1",
        "NS_M18_AUDIO_CENSUS": "1",
        "NS_ALTIVEC_FALLBACK_CENSUS": "1",
    }
    if cfg.verify_playback:
        extra_env["NS_QUIET_SHUTDOWN"] = "0"
    if cfg.cpu_model:
        extra_env["NS_CPU_MODEL"] = cfg.cpu_model
    if cfg.skip_opc4:
        extra_env["NS_JIT_SKIP_OPC"] = "4"

    def _verify_post_run(pctx: app_runner.PostRunContext) -> dict[str, Any]:
        failures: list[str] = []
        fields: dict[str, Any] = {}
        expected_mp3 = cfg.output_name if pctx.state.get("saved_via_dialog") else f"-{cfg.fixture_name}.mp3"
        if pctx.clone_media.is_file():
            mp3_path = pctx.artifacts / expected_mp3
            wav_path = pctx.artifacts / (Path(expected_mp3).stem + ".wav")
            fields["mp3_extracted"] = extract_fn(pctx.clone_media, mp3_path, target_name=expected_mp3)
            fields["mp3_verified"] = verify_audio_fn(mp3_path, wav_path)
        if cfg.verify_playback:
            fields["aiff_audio_receipt"] = score_playback_audio(
                pctx.log_text, pcm_path, pctx.state.get("aiff_play_start_line"), pctx.state.get("aiff_play_end_line")
            )
            fields["audio_receipt"] = score_playback_audio(
                pctx.log_text, pcm_path, pctx.state.get("play_start_line"), pctx.state.get("play_end_line")
            )
        if cfg.cpu_model is not None:
            expected_prefix = CPU_MODEL_RECEIPT_PREFIX[cfg.cpu_model]
            if expected_prefix not in pctx.log_text:
                failures.append(f"missing [CPU-MODEL] receipt {expected_prefix!r}")
        ver = fields.get("mp3_verified")
        wav_nz = ver.get("wav_nonzero_frames") if isinstance(ver, dict) else None
        if not (
            isinstance(fields.get("mp3_extracted"), dict) and fields["mp3_extracted"].get("bytes", 0) > 0
            and isinstance(ver, dict) and ver.get("afinfo_rc") == 0 and ver.get("afconvert_rc") == 0
            and ver.get("wav_bytes", 0) > 44 and isinstance(wav_nz, int) and wav_nz > 0
        ):
            failures.append("encoded MP3/WAV verification failed")
        if cfg.verify_playback and not (
            isinstance(fields.get("aiff_audio_receipt"), dict) and fields["aiff_audio_receipt"].get("verdict") == "PASS"
            and isinstance(fields.get("audio_receipt"), dict) and fields["audio_receipt"].get("verdict") == "PASS"
        ):
            failures.append(
                f"aiff_playback={fields.get('aiff_audio_receipt')!r} mp3_playback={fields.get('audio_receipt')!r}"
            )
        return {"fields": fields, "failures": failures}

    spec = app_runner.AppWorkloadSpec(
        name=f"audion-{cfg.encoder}-{mode}",
        profile=PROFILE,
        runner_name=f"audion-{cfg.encoder}-{mode}",
        # Keep encode timing and AltiVec census runs comparable.
        finder_shadow=False,
        extra_env=extra_env,
        emulator_args=("--mousebus", "adb", "--noclipboard", "true", "--nosound", "false", "--nocdrom", "true", "--altivec", "true" if cfg.altivec else "false"),
        guard_pipeline_factory=audion_guard_pipeline,
        journey_builder=lambda: build_audion_journey(cfg),
        post_run_verifier=_verify_post_run,
        state_keys=("saved_via_dialog", "encode_wall_s", "encode_ticks_delta", "dismissed_startup", "aiff_play_start_line", "aiff_play_end_line", "play_start_line", "play_end_line"),
        disk_asset=cfg.disk_asset,
        config_summary={"encoder": cfg.encoder, "altivec": cfg.altivec, "cpu_model": cfg.cpu_model, "skip_opc4": cfg.skip_opc4, "verify_playback": cfg.verify_playback, "disc_image": str(cfg.disc_image), "disk_asset": cfg.disk_asset},
    )
    return app_runner.run_app_workload(
        spec, artifacts, source_disk=cfg.disk, disk_asset=cfg.disk_asset, disk_resolver=disk_resolver,
        session_factory=session_factory, driver_factory=driver_factory,
        await_boot_ready_fn=await_boot_ready_fn, await_ready_fn=await_ready_fn, restore_settle_fn=restore_settle_fn,
        log_evidence_fn=lambda text: {"altivec_census": parse_altivec_census(text), "cpu_identity": parse_cpu_identity(text)},
        state_finalizer=lambda st: {**st, "expected_mp3": cfg.output_name if st.get("saved_via_dialog") else f"-{cfg.fixture_name}.mp3"},
        slot=cfg.slot, timeout=cfg.timeout, shared_slot=cfg.shared_slot or None,
        keep_workdir=cfg.keep_workdir, json_out=cfg.json_out,
    )


def main(argv: list[str] | None = None) -> int:
    """CLI entrypoint returning 0 on PASS, 1 on FAIL, and 4 on UNMEASURED."""
    def _spec_stub(ns: argparse.Namespace, _art: Path) -> app_runner.AppWorkloadSpec:
        cfg, _ = _config_from_namespace(ns)
        name = f"audion-{cfg.encoder}-{_mode_label(cfg)}"
        return app_runner.AppWorkloadSpec(name=name, profile=PROFILE, runner_name=name)

    def _run_ns(ns: argparse.Namespace, artifacts: Path) -> dict[str, Any]:
        cfg, _ = _config_from_namespace(ns)
        return run_once(cfg, artifacts)

    def _status(ns: argparse.Namespace, res: dict[str, Any]) -> str:
        cfg, _ = _config_from_namespace(ns)
        err = f": {res.get('error')}" if res.get("error") else ""
        cpu = f" cpu_model={cfg.cpu_model}" if cfg.cpu_model else ""
        return f"{res['verdict']}: audion-{cfg.encoder}-{_mode_label(cfg)} altivec_pref={'on' if cfg.altivec else 'off'}{cpu} (exit={res['exit_code']}){err}"

    return app_runner.run_app_cli(
        _spec_stub, _build_parser(), argv,
        run_fn=_run_ns, artifacts_root=HERE / "artifacts", status_line_fn=_status,
    )


if __name__ == "__main__":
    raise SystemExit(main())
