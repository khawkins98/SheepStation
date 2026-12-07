#!/usr/bin/env python3
"""Focused source/byte contract for the Rage128Ps exact VNC frame receipt."""

from pathlib import Path
import runpy
import tempfile


ROOT = Path(__file__).resolve().parents[1]
VNC_SERVER = (ROOT.parent / "shared/SDL/vnc_server.cpp").read_text()
VNC_CLIENT_PATH = ROOT / "e2e/sse2e/vnc.py"
VNC_CLIENT = VNC_CLIENT_PATH.read_text()
CENSUS = (ROOT / "tools/ss-rage128ps-game-census.py").read_text()
CENSUS_PATH = ROOT / "tools/ss-rage128ps-game-census.py"
GLUE = (ROOT / "src/kpx_cpu/sheepshaver_glue.cpp").read_text()
MAIN_UNIX = (ROOT / "src/Unix/main_unix.cpp").read_text()


def test_census_allows_long_busy_host_pacing_window():
    assert "FRAME_PACING_MAX_SECONDS = 30.0" in CENSUS


def test_training_gameplay_requires_exact_world_control_and_traced_input():
    assert "DEUS_EX_GAMEPLAY_READY_TIMEOUT_SECONDS = 180.0" in CENSUS
    assert '"--deus-ex-training-gameplay", action="store_true"' in CENSUS
    assert "--stage-deus-ex-retail-assets" in CENSUS
    assert "requires the authenticated frame lifecycle" in CENSUS
    assert "requires NS_VNC_INPUT_TRACE=1" in CENSUS
    helper = CENSUS[CENSUS.index("def capture_deus_ex_training_gameplay"):
                    CENSUS.index("def capture_deus_ex_menu_action")]
    assert "world = deus_ex_training_world_ready(" in helper
    assert "loading_blue = deus_ex_loading_label_blue(path)" in helper
    assert "DEUS_EX_GAMEPLAY_EXACT_ATTEMPTS = 3" in CENSUS
    assert "for attempt in range(1, DEUS_EX_GAMEPLAY_EXACT_ATTEMPTS + 1)" in helper
    assert "frame_receipt_unique_exact(candidate)" in helper
    assert 'vnc.key_down(key)' in helper
    assert 'vnc.key_up(key)' in helper
    assert 'f"[input] VNC key down sdl=0x{ord(key):x}"' in helper
    assert 'f"[input] VNC key up sdl=0x{ord(key):x}"' in helper
    assert "valid = deus_ex_gameplay_result_valid(" in helper
    assert "all_changed = all_changed and changed" in helper
    awaiter = CENSUS[CENSUS.index("def await_log_since"):
                     CENSUS.index("def prepare_deus_ex_exit_menu")]
    assert "any(marker in line for line in" in awaiter
    assert "emit_action_counter_delta(" in helper
    assert "DEUS_EX_GAMEPLAY_SEGMENT_SECONDS" in helper
    assert "RAGE128PS_GAMEPLAY" in helper


def test_training_gameplay_result_is_folded_into_census_verdict():
    assert "gameplay_receipts, gameplay_valid = capture_deus_ex_training_gameplay(" in CENSUS
    assert "and gameplay_valid and" in CENSUS
    assert "relaunch_valid)" in CENSUS


def test_training_gameplay_slot_timeout_covers_loading_and_segment():
    assert "DEUS_EX_GAMEPLAY_SLOT_TIMEOUT_SECONDS = 900" in CENSUS
    assert "if args.deus_ex_training_gameplay else 600)" in CENSUS


def test_first_desktop_parent_recovers_auto_opened_cd_window():
    helper = CENSUS[CENSUS.index("def open_selected("):
                    CENSUS.index("def open_selected(") + 4000]
    assert "except RuntimeError:" in helper
    assert "if parent_window_ptr is not None:\n                    raise" in helper


def test_finder_type_to_open_delivery_scales_with_control_timeout():
    helper = CENSUS[CENSUS.index("def open_selected"):
                    CENSUS.index("def await_log_since")]
    assert "time.sleep(2.0 * timeout_scale)" in helper
    assert "parent_timeout = 5.0 if parent_window_ptr is not None else 90.0" in helper
    assert "if expect_finder and parent_window_ptr is None:" in helper


def test_finder_navigation_authenticates_path_and_never_blindly_answers_modal():
    helpers = CENSUS[CENSUS.index("def await_finder_window_identity"):
                     CENSUS.index("def await_log_since")]
    assert "visible_dialogs" in helpers
    assert "snapshot_timeout = min(remaining, max(5.0, timeout / 3.0))" in helpers
    assert "if time.monotonic() >= deadline" in helpers
    assert "continue" in helpers
    assert "front.title == title" in helpers
    assert "refusing blind recovery input" in helpers
    assert 'vnc.key("return")' not in helpers
    assert "recover_finder_parent(" in helpers
    assert "for close_attempt in range(max_closes + 1)" in helpers
    assert "Finder closed wrong window {close_attempt + 1}" in helpers
    assert "await_finder_window_identity(" in helpers
    assert 'parent_title="E2E Games"' in CENSUS
    assert "parent_title=folder" in CENSUS
    assert "def close_sacrifice_optical_autowindow(" in CENSUS
    optical = CENSUS[CENSUS.index("def close_sacrifice_optical_autowindow("):
                     CENSUS.index("def await_log_since")]
    assert 'event.title == "Sacrifice"' in optical
    assert 'recover_finder_parent(' in optical
    assert 'dump_dir, "Desktop"' in optical
    assert 'vnc.key("return")' not in optical
    assert 'vnc.key("super-o")' not in optical


def test_qualification_can_close_the_pm4_launch_after_scoring():
    assert '"--close-game-before-shutdown", action="store_true"' in CENSUS
    assert "args.close_game_before_shutdown" in CENSUS
    assert "20.0 if args.close_game_before_shutdown" in CENSUS


def test_deus_ex_close_rejects_menu_action_that_leaves_exit_view():
    assert "args.close_game_before_shutdown and args.deus_ex_menu_action" in CENSUS
    assert ("--close-game-before-shutdown requires the menu-only "
            in CENSUS)


def test_census_forwards_scoped_jit_differential_to_isolated_child():
    assert '"NS_JIT_INTERP_RANGE",' in CENSUS


def test_census_forwards_interpreter_and_dynamic_watch_diagnostics():
    for name in ("NS_M18_DECODE_TRACE", "NS_M18_STEP_TRACE",
                 "NS_JIT_TRACE_RING", "NS_JIT_WATCH_ADDR",
                 "NS_JIT_WATCH_DUMPS"):
        assert f'"{name}",' in CENSUS


def test_census_forwards_nonperturbing_sfx_queue_latch():
    assert '"NS_JIT_SFX_QUEUE_PROBE",' in CENSUS


def test_census_forwards_audio_refill_treatment_to_isolated_child():
    assert '"NS_M18_AUDIO_REFILL",' in CENSUS
    assert '"SDL_AUDIODRIVER",' in CENSUS
    assert '"SDL_AUDIO_DISK_OUTPUT_FILE",' in CENSUS
    assert '"[AUDIO-AWACS-REFILL] wrappers=%u wrapped=%llu dropped=%llu "' in GLUE
    assert "M68K_EMUL_OP_AUDIO_DISPATCH" in GLUE
    refill_gate = GLUE[GLUE.index("static bool audio_awacs_refill_enabled"):
                       GLUE.index("static void audio_awacs_put_be32")]
    assert 'strcmp(value, "0") != 0' in refill_gate
    assert "MachineProfileIsNewWorld()" in refill_gate


def test_audio_refill_wrapper_is_visible_in_heavy_68k_address_space():
    assert "ns_m18_natmem_emu_topup(base, base + size) != size" in MAIN_UNIX
    assert "SheepMem NATMEM_EMU top-up incomplete" in MAIN_UNIX


def test_deus_ex_exit_observation_horizon_is_explicit_and_bounded():
    assert '"--deus-ex-exit-observation-seconds", type=float' in CENSUS
    assert "DEUS_EX_EXIT_OBSERVATION_MIN_SECONDS = 5.0" in CENSUS
    assert "DEUS_EX_EXIT_OBSERVATION_MAX_SECONDS = 90.0" in CENSUS
    assert "RAGE128PS_DEUS_EX_EXIT_OBSERVATION" in CENSUS
    assert "timeout=args.deus_ex_exit_observation_seconds" in CENSUS
    assert "args.deus_ex_exit_observation_seconds)" in CENSUS


def test_deus_ex_exit_uses_clone_local_guest_binding_and_finder_authority():
    helper = CENSUS[CENSUS.index("def quit_deus_ex_from_menu"):
                    CENSUS.index("def release_deus_ex_mouse_capture")]
    assert "deus_ex_exit_control_present(final_frame)" in helper
    assert "Exit menu lost after its authenticated boundary" in helper
    assert 'vnc.move(20, 100, settle=DEUS_EX_EXIT_POINTER_SETTLE_SECONDS)' in helper
    assert 'vnc.key("up")' in helper
    assert "03-deus-ex-exit-selected.png" in helper
    assert "before_exit == after_exit" in helper
    assert 'vnc.key("enter")' in helper
    assert "03-deus-ex-exit-confirm.png" in helper
    assert "deus_ex_modal_bracket_present(confirm)" in helper
    assert "before_modal == after_modal" in helper
    arm = "sfx_capsule.CAPSULE_ARM"
    assert arm in helper
    assert helper.index(arm) < helper.index("since = drive._nlines(runner)")
    assert helper.index("since = drive._nlines(runner)") < helper.index(
        'vnc.key_down("enter")')
    assert 'vnc.key_up("enter")' in helper
    assert "03-deus-ex-exit-result.png" in helper
    assert "METHOD_MOUSE_GRAB" not in helper
    assert 'vnc.key("f12")' not in helper
    assert "return since, False" in helper


def test_deus_ex_exit_normalizes_and_authenticates_menu_before_profiles():
    prepare = CENSUS[CENSUS.index("def prepare_deus_ex_exit_menu"):
                     CENSUS.index("def quit_deus_ex_from_menu")]
    assert "deus_ex_modal_bracket_present(candidate)" in prepare
    assert 'vnc.key("esc")' in prepare
    assert "03-deus-ex-exit-ready.png" in prepare
    assert "deus_ex_exit_control_present(candidate)" in prepare
    assert "while not deus_ex_exit_control_present(candidate):" in prepare
    assert "RAGE128PS_DEUS_EX_EXIT_MENU" in prepare
    assert '"menu deadline; refusing blind quit input"' in prepare
    journey = CENSUS[CENSUS.index('if args.game == "deus-ex" and args.close_game_before_shutdown'):
                     CENSUS.index("since, deus_ex_capture = quit_deus_ex_from_menu")]
    assert journey.index("prepare_deus_ex_exit_menu(") < journey.index(
        "if args.profile_deus_ex_pre_exit:")
    assert "DEUS_EX_EXIT_MENU_TIMEOUT_SECONDS" in journey
    assert "args.control_timeout_scale" in journey


def test_packaged_exit_reports_application_exit_separately():
    journey = CENSUS[CENSUS.index("app_exit_route = \"none\""):
                     CENSUS.index("io_sampler.close()", CENSUS.index(
                         "app_exit_route = \"none\""))]
    assert 'app_exit_route = "application"' in journey
    assert 'f"exited={int(app_exited)} route={app_exit_route}"' in journey
    assert 'drive._await_front_app(' in journey


def test_sacrifice_lifecycle_is_an_explicit_fail_closed_gate():
    assert '"--require-sacrifice-lifecycle", action="store_true"' in CENSUS
    assert '--require-sacrifice-lifecycle requires game=sacrifice' in CENSUS
    assert 'args.require_sacrifice_lifecycle or' in CENSUS
    assert '45.0 if sacrifice_lifecycle_requested else' in CENSUS
    assert 'finder_required = (args.close_game_before_shutdown or' in CENSUS
    assert 'launch_authenticated=census_valid, finder_return=app_exited' in CENSUS
    assert '"--repair-readiness-seconds", type=float' in CENSUS
    assert '"--lifecycle-remaining-seconds", type=float' in CENSUS
    assert 'timeout=runner_timeout' in CENSUS
    assert 'runner, ready_timeout, vnc=vnc, artifacts=artifacts' in CENSUS
    assert 'verdict=INCONCLUSIVE narrative_status=UNMEASURED' in CENSUS
    assert 'stats=repair_stats' in CENSUS
    assert 'completed_alert_dismissed=' in CENSUS
    assert 'return lifecycle_readiness_exit_code(False, True)' in CENSUS
    assert '"NS_M18_DR_STACK_TRANSITIONS"' in CENSUS
    assert '"NS_M18_GSL_CENSUS"' in CENSUS
    assert '"NS_REPAIR_DEBUG"' in CENSUS


def test_sacrifice_fatal_frontier_is_semantic_pre3d_and_postmortem():
    assert '"--sacrifice-fatal-frontier", action="store_true"' in CENSUS
    assert '--sacrifice-fatal-frontier requires game=sacrifice' in CENSUS
    assert 'event.app == "Sacrifice" and event.modal' in CENSUS
    assert 'authenticate_sacrifice_fatal(' in CENSUS
    assert 'text_rgb_sha256=text_rgb_sha256' in CENSUS
    assert 'dismiss_sacrifice_fatal(' in CENSUS
    assert 'for attempt in range(1, max_attempts + 1)' in CENSUS
    assert 'drive._await_front_app(' in CENSUS[
        CENSUS.index('def dismiss_sacrifice_fatal('):
        CENSUS.index('def sacrifice_pre3d_terminal(')]
    assert 'runner, since, "Finder", "Sacrifice"' in CENSUS
    assert 'settled_finder=1 pass=1' in CENSUS
    assert 'method=authenticated-default-return' in CENSUS
    dismiss_source = CENSUS[
        CENSUS.index('def dismiss_sacrifice_fatal('):
        CENSUS.index('def sacrifice_pre3d_terminal(')]
    assert dismiss_source.index('authenticate_sacrifice_fatal(') < \
        dismiss_source.index('vnc.key("return")')
    assert 'current_text_rgb_sha256) = await_sacrifice_fatal_ui(' in dismiss_source
    assert 'uidump.click_item(' not in dismiss_source
    assert 'vnc.key("enter")' not in CENSUS[
        CENSUS.index('def dismiss_sacrifice_fatal('):
        CENSUS.index('def sacrifice_pre3d_terminal(')]
    assert '03-sacrifice-fatal-ui.json' in CENSUS
    assert '03-sacrifice-fatal.png' in CENSUS
    assert 'sacrifice_pre3d_terminal(log)' in CENSUS
    assert ('extract_sacrifice_fatal_files(\n'
            '                    media, artifacts, clean_guest_exit=clean)' in CENSUS)
    assert 'persist_sacrifice_catalog_diff(' in CENSUS
    assert 'sacrifice-catalog-before.json' in CENSUS
    assert 'sacrifice-catalog-diff.json' in CENSUS
    assert 'files_valid = diff_valid and files_valid' in CENSUS


def test_failed_deus_ex_exit_freezes_and_persists_coherent_capsule():
    journey = CENSUS[CENSUS.index("app_exit_route = \"none\""):
                     CENSUS.index("io_sampler.close()", CENSUS.index(
                         "app_exit_route = \"none\""))]
    success = journey.index("if app_exited:")
    failure = journey.index("elif args.game == \"deus-ex\"")
    # #1890 moved the freeze body into a helper (unchanged statements) so its
    # lease re-raise is testable; the journey must still call it only on the
    # failed-exit branch, and the helper must freeze before it persists.
    call = journey.index("freeze_deus_ex_sfx_postmortem(", failure)
    assert success < failure < call
    helper = CENSUS[CENSUS.index("def freeze_deus_ex_sfx_postmortem"):
                    CENSUS.index("def relaunch_game")]
    freeze = helper.index("sfx_capsule.CAPSULE_FREEZE")
    persist = helper.index('"deus-ex-sfx-postmortem.json"', freeze)
    assert freeze < persist
    assert "RAGE128PS_DEUS_EX_SFX_CAPSULE" in helper


def test_deus_ex_exit_profile_is_explicit_qualified_and_persisted():
    assert '"--profile-deus-ex-exit", action="store_true"' in CENSUS
    assert 'requires NS_JIT_PROFILE' in CENSUS
    assert 'phase_profile.PROFILE_START' in CENSUS
    assert 'phase_profile.PROFILE_STOP' in CENSUS
    assert '"deus-ex-exit-jit-phase.json"' in CENSUS
    assert 'cpu_qualified' in CENSUS
    assert 'generation_stable' in CENSUS


def test_deus_ex_pre_exit_profile_is_matched_input_free_and_fail_closed():
    assert '"--profile-deus-ex-pre-exit", action="store_true"' in CENSUS
    assert ('--profile-deus-ex-pre-exit requires --profile-deus-ex-exit'
            in CENSUS)
    control = CENSUS[CENSUS.index("def capture_deus_ex_pre_exit_profile"):
                     CENSUS.index("def release_deus_ex_mouse_capture")]
    assert 'phase_profile.PROFILE_START' in control
    assert '"pre-exit"' in control
    assert '"deus-ex-pre-exit-jit-phase.json"' in CENSUS
    assert 'input_sent=0 state=deus-ex-pre-quit-menu pass=1' in control
    journey = CENSUS[CENSUS.index("if args.profile_deus_ex_pre_exit"):
                     CENSUS.index("since, deus_ex_capture = quit_deus_ex_from_menu")]
    assert journey.index("capture_deus_ex_pre_exit_profile(") < journey.index(
        "if args.profile_deus_ex_exit:")
    assert "DEUS_EX_EXIT_POINTER_SETTLE_SECONDS" in journey
    assert "DEUS_EX_EXIT_SELECTION_SETTLE_SECONDS" in journey
    assert "DEUS_EX_EXIT_CONFIRM_SETTLE_SECONDS" in journey
    assert "DEUS_EX_EXIT_CLICK_HOLD_SECONDS" in journey
    assert "DEUS_EX_EXIT_RESULT_SETTLE_SECONDS" in journey
    assert "args.deus_ex_exit_observation_seconds" in journey
    persistence = CENSUS[CENSUS.index("def freeze_deus_ex_jit_profile"):
                         CENSUS.index("def capture_deus_ex_pre_exit_profile")]
    assert persistence.index("if qualified:") < persistence.index(
        "profile_path.write_text(")
    assert "start_generation and stop_generation" in persistence
    assert "file={profile_path.name if qualified else 'MISSING'}" in persistence


def test_keyboard_transport_trace_is_forwarded_explicitly():
    assert '"NS_ADB_KEY_TRACE",' in CENSUS


def test_exit_observer_keeps_keyboard_postevent_boundary_capture_only():
    source = (ROOT / "src" / "kpx_cpu" / "src" / "cpu" / "ppc" /
              "ppc-cpu.cpp").read_text(encoding="utf-8")
    observer = source[source.index("static inline void ns_m18_exit_shell_check"):
                      source.index("/* NS_M18_R100_PIXMAP_HANDOFF")]
    assert "opcode == 0xa02fu" in observer
    assert "what == 3u || what == 4u || what == 5u" in observer
    assert "[KEY-POSTEVENT]" in observer
    assert "[EVENTQ]" in observer
    assert "[EVENTQ-DEPART]" in observer
    assert "deus_key_departures" in observer
    assert "[DEUS-EVENT-RETURN]" in observer
    assert "opcode == 0xa031u || opcode == 0xa860u" in observer
    assert "ns_m18_zone_rdword(0x14cu)" in observer
    assert "WriteMac" not in observer
    assert "Execute68kTrap" not in observer


def test_deus_ex_exit_binding_is_exact_and_clone_local():
    helper = CENSUS[CENSUS.index("def seed_deus_ex_rave"):
                    CENSUS.index("def stage_deus_ex_training_maps")]
    assert 'source_exit_key = "F12=ActivateAugmentation 9"' in helper
    assert 'seeded_exit_key = "F12=exit"' in helper
    assert 'user = run_root / "User.ini"' in helper
    assert 'user_lines.count(source_exit_key) == 1' in helper
    assert 'user_lines.count(seeded_exit_key) != 1' in helper


for token in (
        "NS_M18_RAGE128PS_FRAME_LIFECYCLE",
        "NS_M18_RAGE128PS_FRAME_RECEIPT_DIR",
        "NS_M18_RAGE128PS_FRAME_RUN_NONCE",
        "clientFramebufferUpdateRequestHook",
        "displayHook", "displayFinishedHook", "setXCutText",
        "NSATIFrameLifecycleLookup",
        "VNC_FRAME_RECEIPT_SLOTS 32", "vnc_published_refresh_generation",
        "vnc_frame_rgb_hash", "vnc_frame_pending_overwrite",
        "rectSwapIfLEAndClip() BEFORE this hook",
        "POSITIVE request-hook=1",
        "O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW",
        "O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW",
        "renameat(vnc_frame_receipt_dir_fd",
        "rfbMarkRectAsModified"):
    assert token in VNC_SERVER, token

assert VNC_SERVER.index("vnc_published_refresh_generation = refresh_generation") < \
       VNC_SERVER.index("rfbMarkRectAsModified", VNC_SERVER.index(
           "vnc_published_refresh_generation = refresh_generation"))
assert "state->refresh_generation = vnc_published_refresh_generation" in VNC_SERVER
assert "result == FALSE" in VNC_SERVER
assert "result <= 0" not in VNC_SERVER
request_hook = VNC_SERVER[VNC_SERVER.index("static void vnc_frame_update_request"):
                          VNC_SERVER.index("static void vnc_frame_display")]
assert "const int width = request->w;" in request_hook
assert "Swap16IfLE(request->" not in request_hook
worker = VNC_SERVER[VNC_SERVER.index("static int vnc_thread_func"):
                    VNC_SERVER.index("static void vnc_shutdown_server")]
snapshot_stage = worker.index("NS_ATI_FRAME_FULL_VNC_SNAPSHOT")
convert_stage = worker.index("vnc_convert_region", snapshot_stage)
framebuffer_stage = worker.index("NS_ATI_FRAME_FULL_VNC_FRAMEBUFFER", convert_stage)
publish_stage = worker.index("vnc_published_refresh_generation = refresh_generation",
                             framebuffer_stage)
assert snapshot_stage < convert_stage < framebuffer_stage < publish_stage

for token in (
        "class _NoCursorCaptureFactory", "nocursor = True",
        "NS-FRAME-CAPTURE/1", "incremental=False", "capture_joined",
        "frame_rgb_fnv1a64", "actual != expected", 'int(fields["result"]) == 0'):
    assert token in VNC_CLIENT, token
for token in (
        "RAGE128PS_FRAME_CONTROL", "capture_joined",
        "rfb_refresh_generation", "rfb_rgb_fnv1a64",
        "RAGE128PS_FRAME_CAUSAL_CONTROL", "unique_exact_nonvacuous",
        "RAGE128PS_FRAME_RECEIPT_STATUS", "RAGE128PS_FRAME_UNIQUE_EXACT"):
    assert token in CENSUS, token

# Load only the pure helpers; the e2e venv supplies vncdotool when this focused
# test is invoked through the repository's normal Python harness.
module = runpy.run_path(str(VNC_CLIENT_PATH))
hash_rgb = module["frame_rgb_fnv1a64"]
assert hash_rgb(0, 0, b"") == 0xA8C7F832281A39C5

with tempfile.TemporaryDirectory() as directory:
    receipt = Path(directory) / "receipt.txt"
    receipt.write_text(
        "version=2 run_nonce=0123456789abcdef capture_nonce=fedcba9876543210 "
        "request=7 result=-1 width=640 height=480 rgb_fnv1a64=2222 "
        "refresh_generation=9 lifecycle_lookup=1 lifecycle_status=1 "
        "lifecycle_stage_mask=f lifecycle_stage_flags=1 "
        "lifecycle_stage_points=f,f,f,f copy_serial=2 copy_packet_seq=3 "
        "target_packet_seq=2 target_generation=1 src_offset=1000 "
        "src_pitch_pixels=640 dst_offset=8000 dst_pitch_pixels=640 "
        "bytes_per_pixel=4 copy_width=640 copy_height=480 "
        "post_copy_hash=1111 scanout_hash=1111 "
        "full_stage_seen_mask=1f full_stage_valid_mask=1f full_stage_flags=1 "
        "full_stage_width=640,640,640,640,640 "
        "full_stage_height=480,480,480,480,480 "
        "full_stage_hash=2222,2222,2222,2222,2222\n")
    parsed = module["parse_frame_receipt"](receipt)
    assert parsed["capture_nonce"] == "fedcba9876543210"
    assert parsed["refresh_generation"] == "9"

# LibVNCServer 0.9.15's rfbproto.h defines TRUE as -1. Pin that successful
# receipt spelling so a later positive-integer assumption cannot regress it.
assert int(parsed["result"]) != 0
assert module["frame_receipt_unique_exact"](parsed)
for field, value in (
        ("lifecycle_stage_flags", "3"),
        ("lifecycle_stage_flags", "5"),
        ("lifecycle_stage_flags", "9"),
        ("lifecycle_stage_mask", "e"),
        ("lifecycle_stage_points", "f,f,e,f"),
        ("scanout_hash", "2222"),
        ("full_stage_seen_mask", "1e"),
        ("full_stage_valid_mask", "1e"),
        ("full_stage_flags", "3"),
        ("width", "639"),
        ("height", "479"),
        ("rgb_fnv1a64", "3333"),
        ("full_stage_hash", "2222,2222,3333,2222,2222")):
    assert not module["frame_receipt_unique_exact"](dict(parsed, **{field: value}))

with tempfile.TemporaryDirectory() as directory:
    malformed = Path(directory) / "malformed.txt"
    malformed.write_text("version=2 broken\n")
    try:
        module["parse_frame_receipt"](malformed)
        raise AssertionError("malformed receipt accepted")
    except RuntimeError:
        pass
    duplicate = Path(directory) / "duplicate.txt"
    duplicate.write_text("version=2 version=2\n")
    try:
        module["parse_frame_receipt"](duplicate)
        raise AssertionError("duplicate receipt field accepted")
    except RuntimeError:
        pass

census_module = runpy.run_path(str(CENSUS_PATH))
assert census_module["FRAME_RECEIPT_CAP"] == 32


def _apm_hfs_fixture(path, *, attributes=0x0100, hfs=True,
                     malformed=False, mdb=True, block_size=512,
                     descriptor=True, inconsistent_count=False,
                     partition_out_of_bounds=False):
    image = bytearray(8 * block_size)
    image[:2] = b"ER" if descriptor else b"XX"
    image[2:4] = block_size.to_bytes(2, "big")
    for index in (1, 2):
        offset = index * block_size
        image[offset:offset + 2] = b"XX" if malformed and index == 2 else b"PM"
        count = 3 if inconsistent_count and index == 2 else 2
        image[offset + 4:offset + 8] = count.to_bytes(4, "big")
    image[block_size + 48:block_size + 48 + len(b"Apple_partition_map")] = \
        b"Apple_partition_map"
    part_start = 99 if partition_out_of_bounds else 4
    image[2 * block_size + 8:2 * block_size + 12] = part_start.to_bytes(4, "big")
    image[2 * block_size + 12:2 * block_size + 16] = (4).to_bytes(4, "big")
    part_type = b"Apple_HFS" if hfs else b"Apple_Free"
    image[2 * block_size + 48:2 * block_size + 48 + len(part_type)] = part_type
    if mdb and not partition_out_of_bounds:
        mdb_offset = part_start * block_size + 1024
        image[mdb_offset:mdb_offset + 2] = b"BD"
        image[mdb_offset + 10:mdb_offset + 12] = attributes.to_bytes(2, "big")
    path.write_bytes(image)


with tempfile.TemporaryDirectory() as directory:
    fixture = Path(directory) / "media.dsk"
    inspect_hfs = census_module["inspect_apm_hfs_clean_state"]
    _apm_hfs_fixture(fixture, attributes=0x0100)
    clean = inspect_hfs(fixture)
    assert clean["partition"] == 2
    assert clean["attributes"] == 0x0100
    assert clean["clean_unmounted"] is True
    assert clean["apm_block_size"] == 512
    _apm_hfs_fixture(fixture, attributes=0x0000)
    assert inspect_hfs(fixture)["clean_unmounted"] is False
    _apm_hfs_fixture(fixture, hfs=False)
    try:
        inspect_hfs(fixture)
        raise AssertionError("non-HFS APM was accepted")
    except ValueError as exc:
        assert "no Apple_HFS" in str(exc)
    _apm_hfs_fixture(fixture, malformed=True)
    try:
        inspect_hfs(fixture)
        raise AssertionError("malformed APM was accepted")
    except ValueError as exc:
        assert "malformed" in str(exc)
    _apm_hfs_fixture(fixture, mdb=False)
    try:
        inspect_hfs(fixture)
        raise AssertionError("Apple_HFS without MDB was accepted")
    except ValueError as exc:
        assert "classic HFS MDB" in str(exc)
    _apm_hfs_fixture(fixture, descriptor=False)
    try:
        inspect_hfs(fixture)
        raise AssertionError("malformed DDM was accepted")
    except ValueError as exc:
        assert "ER driver descriptor" in str(exc)
    bad_block_size = bytearray(512)
    bad_block_size[:2] = b"ER"
    bad_block_size[2:4] = (768).to_bytes(2, "big")
    fixture.write_bytes(bad_block_size)
    try:
        inspect_hfs(fixture)
        raise AssertionError("non-power-of-two DDM block size was accepted")
    except ValueError as exc:
        assert "sane power of two" in str(exc)
    _apm_hfs_fixture(fixture, block_size=2048, attributes=0x0100)
    large_blocks = inspect_hfs(fixture)
    assert large_blocks["apm_block_size"] == 2048
    assert large_blocks["clean_unmounted"] is True
    _apm_hfs_fixture(fixture, inconsistent_count=True)
    try:
        inspect_hfs(fixture)
        raise AssertionError("inconsistent APM map counts were accepted")
    except ValueError as exc:
        assert "inconsistent map count" in str(exc)
    _apm_hfs_fixture(fixture, partition_out_of_bounds=True)
    try:
        inspect_hfs(fixture)
        raise AssertionError("out-of-bounds Apple_HFS was accepted")
    except ValueError as exc:
        assert "out of bounds" in str(exc)

slot_timeout = census_module["lifecycle_slot_timeout"]
assert slot_timeout(1200.0, 1200.0) == 2460
assert slot_timeout(0.25, 0.25) == 61
for ready_budget, remaining_budget in ((1.0, 1.0), (360.1, 1200.2),
                                       (999.9, 2.3)):
    assert slot_timeout(ready_budget, remaining_budget) >= (
        census_module["SACRIFICE_STARTUP_ALLOWANCE_SECONDS"] +
        ready_budget + remaining_budget)

# Exercise the actual status helper in a child process so exit 4 is not merely
# a source-string assertion. Main returns through its common finally on this
# condition; the static assertions above pin that control-flow use site.
import subprocess
import sys
readiness_probe = (
    "import runpy,sys; m=runpy.run_path(sys.argv[1]); "
    "raise SystemExit(m['lifecycle_readiness_exit_code'](False, True))")
probe = subprocess.run(
    [sys.executable, "-c", readiness_probe, str(CENSUS_PATH)], check=False, timeout=120)
assert probe.returncode == 4
assert census_module["lifecycle_readiness_exit_code"](True, True) == 0
assert census_module["lifecycle_readiness_exit_code"](False, False) == 0

gameplay_result_valid = census_module["deus_ex_gameplay_result_valid"]
valid_gameplay = {
    "input_trace": True,
    "exact_scored": 2,
    "scored_frames": 6,
    "all_nonblank": True,
    "all_counter_delta": True,
    "all_changed": True,
    "distinct_hashes": 7,
}
assert gameplay_result_valid(**valid_gameplay)
for field, invalid_value in (
        ("input_trace", False),
        ("exact_scored", 1),
        ("scored_frames", 5),
        ("all_nonblank", False),
        ("all_counter_delta", False),
        ("all_changed", False),
        ("distinct_hashes", 1)):
    assert not gameplay_result_valid(
        **dict(valid_gameplay, **{field: invalid_value}))

world_ready = census_module["deus_ex_training_world_ready"]
assert world_ready(exact=True, nonblank=157305, loading_blue=0)
# G3D-E1 boot 6: the textured ION STORM loading screen (31,656 nonblank,
# 1,137 label-blue) must not start the movement segment.
assert not world_ready(exact=True, nonblank=31656, loading_blue=1137)
assert not world_ready(exact=True, nonblank=1660, loading_blue=1418)
assert not world_ready(exact=False, nonblank=157305, loading_blue=0)
assert not world_ready(exact=True, nonblank=9999, loading_blue=0)
from PIL import Image as _Image
with tempfile.TemporaryDirectory() as _tmp:
    _frame = _Image.new("RGB", (640, 480))
    for _x in range(250, 290):
        for _y in range(225, 250):
            _frame.putpixel((_x, _y), (0, 0, 255))
    _frame.putpixel((20, 20), (0, 0, 255))
    _path = Path(_tmp) / "loading.png"
    _frame.save(_path)
    assert census_module["deus_ex_loading_label_blue"](_path) == 40 * 25

journey_log = "\n".join((
    "[ATI-PRIM-SINK] host={requested:auto,platform:metal,resolved:metal,"
    "attempted:7,completed:7,inflight:0,handled:6,fallback:1,conserve:1}",
    "[input] VNC mouse down sdl=1 mac=1",
    "[input] VNC mouse up sdl=1 mac=1",
    "[AUDIO-AWACS-CENSUS] dispatches=9 play_accepted=2 play_rejected=0",
    "Shutdown complete.",
    "PPC-JIT-A64: session complete",
))
journey = census_module["print_packaged_journey"]
assert journey(journey_log, requested=True, launched=True, app_exited=True,
               frame_pacing_valid=True, unique_exact=2, exit_code=0)
assert not journey(journey_log.replace("play_accepted=2", "play_accepted=0"),
                   requested=True, launched=True, app_exited=True,
                   frame_pacing_valid=True, unique_exact=2, exit_code=0)
assert not journey(journey_log, requested=True, launched=True, app_exited=False,
                   frame_pacing_valid=True, unique_exact=2, exit_code=0)
assert not journey(journey_log, requested=True, launched=True, app_exited=True,
                   frame_pacing_valid=False, unique_exact=2, exit_code=0)
assert journey("", requested=False, launched=False, app_exited=False,
               frame_pacing_valid=False, unique_exact=0, exit_code=None)

sacrifice_lifecycle = census_module["print_sacrifice_lifecycle"]
assert sacrifice_lifecycle(
    journey_log, requested=True, launch_authenticated=True,
    finder_return=True, exit_code=0)
for field, invalid_value in (
        ("launch_authenticated", False),
        ("finder_return", False),
        ("exit_code", 1)):
    values = {
        "requested": True,
        "launch_authenticated": True,
        "finder_return": True,
        "exit_code": 0,
    }
    values[field] = invalid_value
    assert not sacrifice_lifecycle(journey_log, **values)
assert not sacrifice_lifecycle(
    journey_log.replace("Shutdown complete.", "shutdown absent"),
    requested=True, launch_authenticated=True, finder_return=True, exit_code=0)
assert not sacrifice_lifecycle(
    journey_log.replace("PPC-JIT-A64: session complete", "session absent"),
    requested=True, launch_authenticated=True, finder_return=True, exit_code=0)
assert sacrifice_lifecycle(
    "", requested=False, launch_authenticated=False,
    finder_return=False, exit_code=None)

# The fatal frontier is semantic same-run evidence, not OCR.  Preserve the
# retail typo and comma-period exactly, and reject plausible normalized text or
# a background/disabled/default-less lookalike.
uidump_module = census_module["uidump"]


def _fatal_snapshot(*, text=None, button="Sorry!", modal=True, active=True,
                    enabled=True, default=True, front=0, suspect=False,
                    text_rect=None):
    lines = (census_module["SACRIFICE_FATAL_TEXT"] if text is None else text)
    left, top, right, bottom = (
        census_module["SACRIFICE_FATAL_TEXT_RECT"]
        if text_rect is None else text_rect)
    items = [{"index": 1, "type": "staticText",
              "rect": {"left": left, "top": top,
                       "right": right, "bottom": bottom},
              "text": "\n".join(lines)}]
    items.append({
        "index": 3, "type": "button",
        "rect": {"left": 220, "top": 80, "right": 280, "bottom": 105},
        "text": button, "enabled": enabled, "default": default,
    })
    return uidump_module.Snapshot({
        "backend": "A", "nonce": "same-run", "modalActive": modal,
        "frontWindowIndex": front,
        "windows": [{
            "index": 0, "title": "", "windowClass": "dialog",
            "isDialog": True, "active": active, "visible": True,
            "collapsed": False, "suspect": suspect,
            "contentBounds": {"left": 0, "top": 0, "right": 320, "bottom": 120},
            "structBounds": {"left": 0, "top": 0, "right": 320, "bottom": 120},
            "items": items,
        }],
    })


authenticate_fatal = census_module["authenticate_sacrifice_fatal"]
fatal_rgb = census_module["SACRIFICE_FATAL_TEXT_RGB_SHA256"]
dialog, button = authenticate_fatal(
    _fatal_snapshot(), text_rgb_sha256=fatal_rgb)
assert dialog.active and button.text == "Sorry!"
for bad in (
        _fatal_snapshot(text=("A Fatal Error has occurred.",
                              "Please report this to MacPlay.")),
        _fatal_snapshot(text=("A Fatal Error has occured,.",
                              "Please report this to macplay.")),
        _fatal_snapshot(button="Sorry"),
        _fatal_snapshot(active=False),
        _fatal_snapshot(enabled=False),
        _fatal_snapshot(default=False),
        _fatal_snapshot(front=-1),
        _fatal_snapshot(suspect=True),
        _fatal_snapshot(text_rect=(0, 0, 1, 1)),
):
    try:
        authenticate_fatal(bad, text_rgb_sha256=fatal_rgb)
        raise AssertionError("fatal lookalike was accepted")
    except ValueError:
        pass

# Backend A leaves the parameterised staticText blank and labels the app-owned
# alert modeless. Only the exact same-run RGB crop may stand in for those bytes.
blank_text = _fatal_snapshot(text=(), modal=False)
authenticate_fatal(
    blank_text,
    text_rgb_sha256=fatal_rgb)
try:
    authenticate_fatal(blank_text, text_rgb_sha256="0" * 64)
    raise AssertionError("blank fatal text accepted with the wrong RGB receipt")
except ValueError:
    pass
try:
    authenticate_fatal(_fatal_snapshot(), text_rgb_sha256="0" * 64)
    raise AssertionError("semantic fatal text accepted with wrong RGB receipt")
except ValueError:
    pass

# Delivery is not consumption: exercise two failed authenticated default
# activations, two fresh reacquisitions, and a third whose Finder settles.
dismiss_fatal = census_module["dismiss_sacrifice_fatal"]
dismiss_globals = dismiss_fatal.__globals__
drive_module = dismiss_globals["drive"]
original_nlines = drive_module._nlines
original_await_front = drive_module._await_front_app
original_await_ui = dismiss_globals["await_sacrifice_fatal_ui"]
outcomes = iter((None, None, 0.5))


class _ReturnRecorder:
    def __init__(self):
        self.keys = []

    def key(self, value):
        self.keys.append(value)


returns = _ReturnRecorder()
drive_module._nlines = lambda _runner: 17
drive_module._await_front_app = lambda *_args, **_kwargs: next(outcomes)
dismiss_globals["await_sacrifice_fatal_ui"] = (
    lambda *_args, **_kwargs: (
        blank_text, blank_text.front_dialog(), fatal_rgb))
assert dismiss_fatal(
    object(), returns, Path("dump"), Path("artifacts"),
    blank_text, blank_text.front_dialog(), fatal_rgb, 1.0) == 17
assert returns.keys == ["return", "return", "return"]
# Reacquisition is observable through the two extra classifier calls implied
# by three attempts; pin the source ordering as well as the behavioral count.
assert CENSUS.index("vnc.key(\"return\")", CENSUS.index("def dismiss_sacrifice_fatal")) < \
    CENSUS.index("drive._await_front_app(", CENSUS.index("def dismiss_sacrifice_fatal"))

# A wrong dialog never authorizes Return.
returns = _ReturnRecorder()
wrong_dialog = _fatal_snapshot(text=("Not the MacPlay fatal",))
try:
    dismiss_fatal(
        object(), returns, Path("dump"), Path("artifacts"),
        wrong_dialog, wrong_dialog.front_dialog(), fatal_rgb, 1.0)
    raise AssertionError("wrong dialog authorized default Return")
except ValueError:
    pass
assert returns.keys == []

# Failed reacquisition stops before a second Return.
returns = _ReturnRecorder()
drive_module._await_front_app = lambda *_args, **_kwargs: None
dismiss_globals["await_sacrifice_fatal_ui"] = (
    lambda *_args, **_kwargs: (_ for _ in ()).throw(
        RuntimeError("fresh fatal receipt unavailable")))
try:
    dismiss_fatal(
        object(), returns, Path("dump"), Path("artifacts"),
        blank_text, blank_text.front_dialog(), fatal_rgb, 1.0)
    raise AssertionError("failed reacquisition retried Return")
except RuntimeError as exc:
    assert "fresh fatal receipt unavailable" in str(exc)
assert returns.keys == ["return"]

drive_module._nlines = original_nlines
drive_module._await_front_app = original_await_front
dismiss_globals["await_sacrifice_fatal_ui"] = original_await_ui


class _StaticAppRunner:
    def __init__(self, apps):
        self.apps = apps

    def log_text(self):
        return "\n".join(
            f"[APP] frontApp='{app}' modal={int(modal)} "
            f"win=0x{index + 1:x} title='' ticks={index + 1}"
            for index, (app, modal) in enumerate(self.apps))

    def is_running(self):
        return True


# One Finder sample surrounded by Sacrifice modal samples is the measured
# false positive. Four recent Finder-away samples are the real dismissal.
assert drive_module._await_front_app(
    _StaticAppRunner((("Sacrifice", True), ("Finder", False),
                      ("Sacrifice", True))),
    0, "Finder", "Sacrifice", timeout=0.01) is None
assert drive_module._await_front_app(
    _StaticAppRunner((("Finder", False),) * 4),
    0, "Finder", "Sacrifice", timeout=0.01) is not None


def _finder_snapshot(title, *, dialog=False, modal=False, ptr="0x1000"):
    return uidump_module.Snapshot({
        "backend": "A", "nonce": "fresh", "modalActive": modal,
        "frontWindowIndex": 0,
        "windows": [{
            "index": 0, "title": title, "windowClass": (
                "dialog" if dialog else "document"),
            "ptr": ptr,
            "isDialog": dialog, "active": True, "visible": True,
            "collapsed": False, "suspect": False,
            "contentBounds": {"left": 0, "top": 20, "right": 640, "bottom": 480},
            "structBounds": {"left": 0, "top": 20, "right": 640, "bottom": 480},
            "items": [],
        }],
    })


finder_identity = census_module["await_finder_window_identity"]
identity_uidump = finder_identity.__globals__["uidump"]
original_identity_snapshot = identity_uidump.snapshot
identity_timeouts = []


def _slow_then_fresh(_dump_dir, *, timeout):
    identity_timeouts.append(timeout)
    if len(identity_timeouts) == 1:
        raise TimeoutError("first nonce was slow")
    return _finder_snapshot("Desktop")


identity_uidump.snapshot = _slow_then_fresh
assert finder_identity(Path("dump"), "Desktop", 30.0).front_window().title == "Desktop"
assert len(identity_timeouts) == 2
assert 9.0 <= identity_timeouts[0] <= 10.0
assert 9.0 <= identity_timeouts[1] <= 10.0
identity_uidump.snapshot = original_identity_snapshot

# A mounted installer can publish another Finder window with the same title as
# the installed game folder. Window identity, not title alone, owns the path.
identity_snapshots = iter((_finder_snapshot("Sacrifice", ptr="0x2000"),
                           _finder_snapshot("Sacrifice", ptr="0x3000")))
identity_uidump.snapshot = lambda *_args, **_kwargs: next(identity_snapshots)
assert finder_identity(
    Path("dump"), "Sacrifice", 1.0,
    expected_ptr="0x3000").front_window()._d["ptr"] == "0x3000"
identity_uidump.snapshot = original_identity_snapshot

open_selected = census_module["open_selected"]
open_globals = open_selected.__globals__
original_open_identity = open_globals["await_finder_window_identity"]
original_open_sleep = open_globals["time"].sleep
original_open_nlines = open_globals["drive"]._nlines


class _OpenRecorder:
    def __init__(self):
        self.keys = []
        self.typed = []

    def type_text(self, value, delay=0):
        self.typed.append(value)

    def key(self, value):
        self.keys.append(value)

    def key_up(self, value):
        self.keys.append(f"up:{value}")


identity_calls = 0


def _installer_race(_dump_dir, title, timeout, expected_ptr=None):
    global identity_calls
    identity_calls += 1
    if identity_calls == 1:
        assert title == "Sacrifice" and expected_ptr == "0x2000"
        return _finder_snapshot("Sacrifice", ptr="0x2000")
    raise RuntimeError("same title but optical installer ptr 0x3000")


open_globals["await_finder_window_identity"] = _installer_race
open_globals["time"].sleep = lambda _seconds: None
open_globals["drive"]._nlines = lambda _runner: 0
open_keys = _OpenRecorder()
try:
    open_selected(object(), open_keys, Path("dump"), "Sacrifice",
                  expect_finder=False, parent_title="Sacrifice",
                  parent_window_ptr="0x2000")
    raise AssertionError("optical same-title parent was allowed to launch")
except RuntimeError as exc:
    assert "optical installer" in str(exc)
assert open_keys.typed == ["Sacrifice"]
assert "super-o" not in open_keys.keys
open_globals["await_finder_window_identity"] = original_open_identity
open_globals["time"].sleep = original_open_sleep
open_globals["drive"]._nlines = original_open_nlines


recover_parent = census_module["recover_finder_parent"]
recover_globals = recover_parent.__globals__
recover_drive = recover_globals["drive"]
recover_uidump = recover_globals["uidump"]
original_recover_snapshot = recover_uidump.snapshot
original_recover_nlines = recover_drive._nlines
original_recover_await = recover_drive._await_since
original_identity = recover_globals["await_finder_window_identity"]


class _KeyRecorder:
    def __init__(self):
        self.keys = []

    def key(self, value):
        self.keys.append(value)

    def key_up(self, value):
        self.keys.append(f"up:{value}")


# A post-READY FBC sample must be followed by a fresh Finder APP event before
# recovery sends even the otherwise harmless selection-cancel Escape.
ownership_order = []


class _TransientRunner:
    def __init__(self):
        self.lines = [
            "[APP] frontApp='Finder' modal=0 win=0x1000 title='Desktop' ticks=1",
            "[APP] frontApp='FBC Indexing Scheduler' modal=0 "
            "win=0x2000 title='indexing' ticks=2",
        ]

    def log_text(self):
        return "\n".join(self.lines)


class _OrderedKeys(_KeyRecorder):
    def key(self, value):
        ownership_order.append(f"key:{value}")
        super().key(value)


transient_runner = _TransientRunner()
recover_uidump.snapshot = lambda *_args, **_kwargs: _finder_snapshot("E2E Games")
recover_drive._nlines = lambda runner: len(runner.lines)


def _finder_returns(runner, since, predicate, *_args, **_kwargs):
    assert since == 2
    ownership_order.append("await-finder")
    runner.lines.append(
        "[APP] frontApp='Finder' modal=0 win=0x1000 title='E2E Games' ticks=3")
    event = recover_globals["observe"].parse_app(runner.lines[-1])
    assert predicate(event)
    return 0.1


recover_drive._await_since = _finder_returns
recover_globals["await_finder_window_identity"] = lambda *_args, **_kwargs: (
    _finder_snapshot("E2E Games"))
ordered_keys = _OrderedKeys()
recover_parent(transient_runner, ordered_keys, Path("dump"), "E2E Games", 1.0)
assert ownership_order == ["await-finder", "key:esc"]


keys = _KeyRecorder()
recover_snapshots = iter((_finder_snapshot("Sacrifice"),
                          _finder_snapshot("E2E Games")))
recover_uidump.snapshot = lambda *_args, **_kwargs: next(recover_snapshots)
recover_drive._nlines = lambda _runner: 9
recover_drive._await_since = lambda *_args, **_kwargs: 0.1
recover_globals["await_finder_window_identity"] = lambda *_args, **_kwargs: (
    _finder_snapshot("E2E Games"))
recover_parent(object(), keys, Path("dump"), "E2E Games", 1.0)
assert keys.keys == ["super-w", "up:meta", "esc"]

# Two same-title Finder windows are two distinct stack entries. Closing one
# must not let its identical-title predecessor masquerade as the parent.
keys = _KeyRecorder()
recover_snapshots = iter((_finder_snapshot("Sacrifice"),
                          _finder_snapshot("Sacrifice"),
                          _finder_snapshot("E2E Games")))
recover_uidump.snapshot = lambda *_args, **_kwargs: next(recover_snapshots)
recover_parent(object(), keys, Path("dump"), "E2E Games", 1.0)
assert keys.keys == ["super-w", "up:meta", "super-w", "up:meta", "esc"]

# A wrong-window dialog such as the installer EULA is not recoverable by a
# guessed Return; the helper must stop before sending any key.
keys = _KeyRecorder()
recover_uidump.snapshot = lambda *_args, **_kwargs: _finder_snapshot(
    "", dialog=True, modal=True)
try:
    recover_parent(object(), keys, Path("dump"), "E2E Games", 1.0)
    raise AssertionError("Finder dialog accepted as a navigation parent")
except RuntimeError as exc:
    assert "refusing blind recovery input" in str(exc)
assert keys.keys == []

recover_uidump.snapshot = original_recover_snapshot
recover_drive._nlines = original_recover_nlines
recover_drive._await_since = original_recover_await
recover_globals["await_finder_window_identity"] = original_identity

pre3d = census_module["sacrifice_pre3d_terminal"]
fatal_pm4 = (
    "[ATI-PM4] generation=1 launches=4572 gart_fail=0 "
    "type3={25:0,94:172,other:2575} target3d=0/00000000/0 "
    "tri3d=0/0/0 prim3d={accepted:0,rejected:0,sink:0} "
    "prim3d_storage={overflow:0,dropped:0,alloc:0} malformed=0\n")
assert pre3d(fatal_pm4)
for changed in (
        fatal_pm4.replace("launches=4572", "launches=0"),
        fatal_pm4.replace("25:0", "25:1"),
        fatal_pm4.replace("target3d=0/00000000/0", "target3d=1/00001000/3"),
        fatal_pm4.replace("tri3d=0/0/0", "tri3d=1/1/1"),
        fatal_pm4.replace("accepted:0", "accepted:1"),
        fatal_pm4.replace("malformed=0", "malformed=1"),
):
    assert not pre3d(changed)

vm_decision = census_module["sacrifice_vm_decision_terminal"]
vm_summary = (
    "[SACRIFICE-VM-DECISION] liveness=1 base=187a4810 "
    "file_mapping_calls=1 consumers=1 result=0 false=1 reason_hash=12345678 "
    "reason=vm-prerequisite jit=4 interp=0 events=4 ambiguous=0 overflow=0 "
    "order_bad=0 signature_bad=0 integrity=PASS\n")
assert vm_decision(vm_summary, requested=True)
assert vm_decision("", requested=False)
for changed in (
        vm_summary + vm_summary,
        vm_summary.replace("result=0", "result=1"),
        vm_summary.replace("reason=vm-prerequisite", "reason=other-app-text"),
        vm_summary.replace("events=4", "events=3"),
        vm_summary.replace("order_bad=0", "order_bad=1"),
        vm_summary.replace("integrity=PASS", "integrity=INCONCLUSIVE")):
    assert not vm_decision(changed, requested=True)

# Postmortem extraction distinguishes absent from a present zero-byte data fork
# and rejects a uniquely named file outside the exact :Sacrifice: path.
extract_fatal = census_module["extract_sacrifice_fatal_files"]
persisted_type = census_module["persistence"].PersistedFile
original_reader = census_module["persistence"].read_persisted_file
original_inspector = census_module["inspect_apm_hfs_clean_state"]
extract_globals = extract_fatal.__globals__
with tempfile.TemporaryDirectory() as directory:
    root = Path(directory)
    media = root / "clone.dsk"
    media.write_bytes(b"clone")
    artifacts = root / "artifacts"
    artifacts.mkdir()

    def fake_reader(_media, name):
        if name == "error.err":
            return persisted_type("Games", ("Games", "Sacrifice", name), 41, b"")
        if name == "gllog.txt":
            return persisted_type("Games", ("Games", "Sacrifice", name), 42,
                                  b"MacPlay log\r")
        raise ValueError(f"expected exactly one HFS file named {name!r}, found 0")

    census_module["persistence"].read_persisted_file = fake_reader
    extract_globals["inspect_apm_hfs_clean_state"] = lambda _media: {
        "clean_unmounted": False}
    assert extract_fatal(media, artifacts, clean_guest_exit=True)
    manifest = __import__("json").loads(
        (artifacts / "sacrifice-fatal-files.json").read_text())
    assert manifest["files"]["error.err"]["status"] == "present"
    assert manifest["files"]["error.err"]["bytes"] == 0
    assert manifest["files"]["Sacrifice Prefs"]["status"] == "absent"
    assert (artifacts / "sacrifice-gllog.txt").read_bytes() == b"MacPlay log\r"
    assert manifest["guest_clean_shutdown"] is True
    assert manifest["primary_mdb_unmounted_bit"] is False

    # A wrapper bit can never substitute for the authenticated same-run exit.
    extract_globals["inspect_apm_hfs_clean_state"] = lambda _media: {
        "clean_unmounted": True}
    unclean = root / "unclean"
    unclean.mkdir()
    assert not extract_fatal(media, unclean, clean_guest_exit=False)
    unclean_manifest = __import__("json").loads(
        (unclean / "sacrifice-fatal-files.json").read_text())
    assert unclean_manifest["error"] == "unclean-guest-exit"
    assert unclean_manifest["files"] == {}

    def wrong_path(_media, name):
        return persisted_type("Games", ("Games", "Other", name), 99, b"decoy")

    census_module["persistence"].read_persisted_file = wrong_path
    other = root / "wrong"
    other.mkdir()
    assert not extract_fatal(media, other, clean_guest_exit=True)

    # An unreadable clone is an explicit error manifest, never three invented
    # absences and never an uncaught cleanup-time exception.
    extract_globals["inspect_apm_hfs_clean_state"] = lambda _media: (
        (_ for _ in ()).throw(ValueError("bad MDB")))
    broken = root / "broken"
    broken.mkdir()
    assert not extract_fatal(media, broken, clean_guest_exit=True)
    broken_manifest = __import__("json").loads(
        (broken / "sacrifice-fatal-files.json").read_text())
    assert broken_manifest["pass"] is False
    assert broken_manifest["error"] == "ValueError: bad MDB"

census_module["persistence"].read_persisted_file = original_reader
extract_globals["inspect_apm_hfs_clean_state"] = original_inspector

persist_diff = census_module["persist_sacrifice_catalog_diff"]
diff_globals = persist_diff.__globals__
original_snapshot = diff_globals["sacrifice_catalog_snapshot"]
with tempfile.TemporaryDirectory() as directory:
    root = Path(directory)
    media = root / "clone.dsk"
    media.write_bytes(b"clone")
    artifacts = root / "artifacts"
    artifacts.mkdir()
    before = {
        "Games:Sacrifice:unchanged": {
            "cnid": 1, "bytes": 4, "sha256": "same", "data": b"same"},
        "Games:Sacrifice:changed": {
            "cnid": 2, "bytes": 3, "sha256": "old", "data": b"old"},
        "Games:removed-root": {
            "cnid": 3, "bytes": 3, "sha256": "gone", "data": b"bye"},
    }
    after = {
        "Games:Sacrifice:unchanged": {
            "cnid": 1, "bytes": 4, "sha256": "same", "data": b"same"},
        "Games:Sacrifice:changed": {
            "cnid": 2, "bytes": 3, "sha256": "new", "data": b"new"},
        "Games:new-root": {
            "cnid": 4, "bytes": 0,
            "sha256": __import__("hashlib").sha256(b"").hexdigest(), "data": b""},
    }
    diff_globals["sacrifice_catalog_snapshot"] = lambda _media: after
    assert persist_diff(before, media, artifacts)
    diff_manifest = __import__("json").loads(
        (artifacts / "sacrifice-catalog-diff.json").read_text())
    assert {row["colon_path"]: row["status"]
            for row in diff_manifest["new_or_changed"]} == {
                "Games:new-root": "new",
                "Games:Sacrifice:changed": "changed",
            }
    assert diff_manifest["removed"] == ["Games:removed-root"]
    for row in diff_manifest["new_or_changed"]:
        assert (artifacts / row["artifact"]).is_file()
diff_globals["sacrifice_catalog_snapshot"] = original_snapshot

# A frozen framebuffer may retain one lifecycle generation after the producer
# stops. Require a distinct live-counter ABI at the exact RFB publication cut.
_root = __import__("pathlib").Path(__file__).resolve().parents[1]
_main_h = (_root / "src/include/main.h").read_text()
_main_unix = (_root / "src/Unix/main_unix.cpp").read_text()
_vnc_server = (_root.parent / "shared/SDL/vnc_server.cpp").read_text()
assert "NS_ATI_RAGE128PS_SINK_REASONS = 14" in _main_h.upper()
assert "NSATIRage128PsCountersSnapshot" in _main_h
assert "Rage128Ps live counter reason ABI changed" in _main_unix
assert "counter_reasons=" in _vnc_server
assert _vnc_server.index("NSATIRage128PsCountersSnapshot") < \
    _vnc_server.index("NSATIFrameLifecycleLookup", _vnc_server.index("static void vnc_frame_display"))
assert census_module["RAGE128PS_SINK_REASON_NAMES"] == (
    "precondition", "context", "topology", "scissor", "dst-format",
    "vc-format", "vertex-shape", "dst-surface", "z-state", "blend-state",
    "texture-state", "texture-mode", "vertex-85", "vertex-87",
)
assert census_module["FRAME_COVERAGE_MAX_ATTEMPTS"] == 18
assert census_module["FRAME_COVERAGE_INTERVAL_SECONDS"] == 0.075
assert census_module["frame_coverage_budget"](0) == 18
assert census_module["frame_coverage_budget"](13) == 18
assert census_module["frame_coverage_budget"](30) == 1
assert census_module["frame_coverage_budget"](31) == 0
nojoin = dict(parsed, lifecycle_status="2", png_file="nojoin.png")
ambiguous = dict(parsed, lifecycle_status="3", png_file="ambiguous.png")
missing = dict(parsed, lifecycle_status="0", png_file="missing.png")
unknown = dict(parsed, lifecycle_status="9", png_file="unknown.png")
unique = dict(parsed, png_file="game-frame.png")
lines = census_module["frame_receipt_audit_lines"](
    [missing, unique, nojoin, ambiguous, unknown])
assert lines == [
    "RAGE128PS_FRAME_RECEIPT_STATUS game_receipts=5 missing=1 "
    "unique_exact=1 nojoin=1 ambiguous=1 unknown=1",
    "RAGE128PS_FRAME_UNIQUE_EXACT artifact=game-frame.png "
    "refresh_generation=9 copy_serial=2 copy_packet_seq=3 "
    "target_packet_seq=2 target_generation=1",
]

rfb = ("[RAGE128PS-FRAME-RFB] requests=2 display=2 finished=2 receipts=2 "
       "cut=2/2 request-hook=2 shape=2/0 pending-overwrite=0 duplicate=0 "
       "bad-control=0 send-failed=0 storage-overwritten=0 storage-failed=0 "
       "lookup=0/1/1/0\n")
valid_lifecycle = "[ATI-FRAME-LIFECYCLE] SUMMARY conserve=1 verdict=VALID\n"
assert census_module["frame_global_controls"](rfb + valid_lifecycle) == (True, True)
assert census_module["frame_global_controls"](
    rfb + valid_lifecycle.replace("VALID", "INVALID")) == (True, False)
assert census_module["frame_global_controls"](
    rfb.replace("send-failed=0", "send-failed=1") + valid_lifecycle) == (False, True)

# A well-formed measured window, then one negative fixture per clause. The
# predicate must reject on evidence, never trust `precursor_reason=0` alone.
GOOD_WINDOW = dict(
    parsed,
    bytes_per_pixel="2",
    precursor_reason="0", precursor_gap_free="1",
    precursor_target_in_window="1", precursor_decisions="16",
    precursor_first_seq="1", precursor_last_seq="2",
    precursor_raster="0,0,31,31", precursor_raster_bytes="2048",
    precursor_raster_hash_after="6d3ce6fcad8b69d4",
    precursor_copy_source_bounds_hash="6d3ce6fcad8b69d4",
    precursor_texture_none="0", precursor_texture_fragments="528",
    precursor_texture_mip_mask="40", precursor_texture_taps="528",
    precursor_texture_taps_nonzero="192",
    precursor_texture_addr_min="24323e", precursor_texture_addr_max="243e00",
    precursor_texture_source_bytes="3010",
    precursor_texture_hash="5c79ca3abad27016", precursor_texture_nonzero="342",
    precursor_texture_upload_joined="1", precursor_texture_upload_seq="17",
    precursor_texture_upload_hash="1122334455667788",
    precursor_texture_upload_range_hash="5c79ca3abad27016",
    precursor_texture_upload_range_nonzero="342",
    precursor_texture_upload_range_equal="1",
    precursor_texture_upload_source_nonzero="1024",
    precursor_texture_upload_source_words="4096",
    precursor_texture_upload_producer_kind="2",
    precursor_color_fragments="528",
)
# parsed carries copy_packet_seq=3 / target_packet_seq=2, so last_seq+1 == copy.
GOOD_WINDOW["precursor_decisions"] = "2"
assert census_module["frame_receipt_precursor_measured"](GOOD_WINDOW)
for field, value in (
        ("precursor_reason", "7"),
        ("precursor_gap_free", "0"),
        ("precursor_target_in_window", "0"),
        # Window no longer ends adjacent to the copy packet.
        ("precursor_last_seq", "1"),
        # Decision count inconsistent with the sequence range.
        ("precursor_decisions", "5"),
        # Wrote nothing, so proves nothing.
        ("precursor_raster_bytes", "0"),
        ("precursor_color_fragments", "0"),
        ("precursor_raster", "0,0,31"),
        ("precursor_raster", "0,0,30,31"),
        # Claims both textured and no-texture.
        ("precursor_texture_none", "1"),
        # Textured but incomplete or unlicensed measured storage.
        ("precursor_texture_source_bytes", "0"),
        ("precursor_texture_taps", "0"),
        ("precursor_texture_taps_nonzero", "529"),
        ("precursor_texture_mip_mask", "0"),
        ("precursor_texture_addr_max", "243dff"),
        ("precursor_texture_hash", "0"),
        ("precursor_texture_nonzero", "3011"),
        ("precursor_texture_upload_joined", "0"),
        ("precursor_texture_upload_seq", "0"),
        ("precursor_texture_upload_hash", "0"),
        ("precursor_texture_upload_range_hash", "0"),
        ("precursor_texture_upload_range_nonzero", "3011"),
        ("precursor_texture_upload_range_equal", "0"),
        ("precursor_texture_upload_source_nonzero", "4097"),
        ("precursor_texture_upload_source_words", "0"),
        ("precursor_texture_upload_producer_kind", "256"),
        # The no-mutation comparison itself.
        ("precursor_copy_source_bounds_hash", "0000000000000000"),
        ("precursor_raster_hash_after", "0000000000000000")):
    assert not census_module["frame_receipt_precursor_measured"](
        dict(GOOD_WINDOW, **{field: value})), field
# A dropped supporting field must not read as measured.
for field in ("precursor_raster_hash_after", "precursor_texture_none",
              "precursor_texture_upload_joined", "precursor_texture_taps",
              "precursor_texture_upload_range_equal",
              "precursor_texture_taps_nonzero",
              "precursor_texture_upload_source_words",
              "precursor_gap_free", "precursor_raster_bytes"):
    partial = dict(GOOD_WINDOW)
    del partial[field]
    assert not census_module["frame_receipt_precursor_measured"](partial), field

# An explicitly untextured primitive is coherent only when every texture and
# upload field is zero; it remains valid evidence for the raster span.
UNTEXTURED_WINDOW = dict(
    GOOD_WINDOW, precursor_texture_none="1", precursor_texture_fragments="0",
    precursor_texture_mip_mask="0", precursor_texture_taps="0",
    precursor_texture_taps_nonzero="0",
    precursor_texture_addr_min="0", precursor_texture_addr_max="0",
    precursor_texture_source_bytes="0", precursor_texture_hash="0",
    precursor_texture_nonzero="0", precursor_texture_upload_joined="0",
    precursor_texture_upload_seq="0", precursor_texture_upload_hash="0",
    precursor_texture_upload_range_hash="0",
    precursor_texture_upload_range_nonzero="0",
    precursor_texture_upload_range_equal="0",
    precursor_texture_upload_source_nonzero="0",
    precursor_texture_upload_source_words="0",
    precursor_texture_upload_producer_kind="0")
assert census_module["frame_receipt_precursor_measured"](UNTEXTURED_WINDOW)

PRECURSOR = (
    "[ATI-FRAME-PRECURSOR] SUMMARY windows=4 measured=3 conserve=1 "
    "prims-observed=91 decisions=16 reasons={measured=3,no-window=0,gap=0,"
    "target-absent=1,target-identity=0,sink-evidence=0,texture-unmeasured=0,"
    "target-mutated=0}\n")
assert census_module["frame_precursor_summary"](PRECURSOR)
# An absent summary is UNMEASURED, never a silently passing zero.
assert not census_module["frame_precursor_summary"]("")
# The named reasons must account for every window.
assert not census_module["frame_precursor_summary"](
    PRECURSOR.replace("target-absent=1", "target-absent=0"))
# The window total must match the lifecycle's published copies.
assert not census_module["frame_precursor_summary"](
    PRECURSOR.replace("conserve=1", "conserve=0"))
assert not census_module["frame_precursor_summary"](
    PRECURSOR.replace("windows=4 measured=3", "windows=4 measured=9"))

# The precursor must not be able to change the lifecycle verdict either way.
assert census_module["frame_global_controls"](
    rfb + valid_lifecycle + PRECURSOR) == (True, True)

for token in (
        "ATI_RAGE128_PRECURSOR_DECISIONS", "AtiRage128PrecursorTarget",
        "AtiRage128ProbeBindPM4PrecursorPrim"):
    assert token in (ROOT / "src/include/dev_ati_rage128_probe.h").read_text(), token
PROBE = (ROOT / "src/machine/dev_ati_rage128_probe.cpp").read_text()
for token in ("pm4_precursor_snapshot", "pm4_precursor_classify",
              "pm4_precursor_windows_targetless"):
    assert token in PROBE, token
MAIN_UNIX = (ROOT / "src/Unix/main_unix.cpp").read_text()
for token in (
        "ATI-FRAME-PRECURSOR", "ati_precursor_evaluate",
        "ATI_PRECURSOR_REASON_TARGET_MUTATED", "ati_precursor_raster_read",
        "ATI_PRECURSOR_TEXTURE_SPAN_MAX", "texture_source_hashed",
        "ati_precursor_raster_read", "AtiPrimCallStats",
        "texture_none"):
    assert token in MAIN_UNIX, token
# The precursor may only transfer to a refresh row inside the unique-exact join.
JOIN = MAIN_UNIX[
    MAIN_UNIX.index("refresh.status = NS_ATI_FRAME_LIFECYCLE_UNIQUE_EXACT"):]
assert JOIN.index("refresh.prim = copy.prim") < JOIN.index("copy.occupied = false")

RASTER = MAIN_UNIX[MAIN_UNIX.index("static bool ati_pm4_prim32("):
                   MAIN_UNIX.index("ati_precursor_prim_observe")]
for banned in ("ati_prim_color_fragments", "ati_prim_triangles_clipped",
               "ati_prim_triangles_rastered"):
    assert banned not in RASTER, banned
# The hashed span must come from the written extent, never the scissor rect.
assert "call_stats.raster_min_x" in MAIN_UNIX
assert "e->raster_min_y; y <= e->raster_max_y" in MAIN_UNIX
# Texture evidence must come from decoded tap addresses. The mip offsets are
# packed registers, so hashing a span at a raw register value would describe
# unrelated storage.
assert "call_stats.texture_addr_min = address" in MAIN_UNIX
assert "vram[stats.texture_addr_min + i]" in MAIN_UNIX
assert "precursor_texture_base" not in MAIN_UNIX
# The packet must carry no decoded texture base and no "selected" mip: those
# offsets are packed registers and the level is a per-fragment LOD result.
PROBE_H = (ROOT / "src/include/dev_ati_rage128_probe.h").read_text()
for banned in ("tex_licensed", "tex_selected_mip", "tex_source_base",
               "tex_upload_hash"):
    assert banned not in PROBE_H, banned
# A disabled diagnostic must not reach the rasterizer's statistics at all.
assert "static thread_local bool ati_prim_call_stats_active" in MAIN_UNIX
assert "const bool stats_on = ati_prim_call_stats_active;" in MAIN_UNIX
assert "if (stats_on) ++call_stats.triangles_rastered;" in MAIN_UNIX
# No-mutation must be an exact comparison, not 64-bit hash equality.
assert "memcmp(now.data(), evidence->raster_after.data(), now.size())" in MAIN_UNIX
# Upload provenance must join on a decoded sampled address.
assert "AtiRage128FindNewestCoveringUpload(ati_texture_upload_history," in MAIN_UNIX

print("PASS: Rage128Ps VNC receipt binds same-stream nonce to exact RGB generation")
print("PASS: Rage128Ps precursor window conserves and cannot gate the lifecycle")
