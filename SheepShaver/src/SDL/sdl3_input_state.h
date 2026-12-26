/*
 *  sdl3_input_state.h - Pure SDL3 input-hold state transitions for focus loss,
 *                       hotkey modifier sync, and same-PID warm restart.
 *
 *  Header-only and free of emulator globals or runtime SDL_*() calls so unit tests
 *  can include it directly alongside input_lockout.h, adb_keycodes.h, edge_release.h,
 *  and motion_accumulator.h.
 */

#ifndef MACEMU_SDL3_INPUT_STATE_H
#define MACEMU_SDL3_INPUT_STATE_H

#include "adb_keycodes.h"
#include "edge_release.h"
#include "input_lockout.h"

#include <atomic>
#include <cstdint>

static inline void sdl3_sync_hotkey_modifiers(
	const SDLInputHolds<128> &keys,
	std::atomic<bool> &ctrl_down,
	std::atomic<bool> &opt_down,
	std::atomic<bool> &cmd_down)
{
	ctrl_down.store(keys.held(ADBModifierKeycode(ADB_MODIFIER_CONTROL_LEFT)) ||
	                keys.held(ADBModifierKeycode(ADB_MODIFIER_CONTROL_RIGHT)),
	                std::memory_order_release);
	opt_down.store(keys.held(ADBModifierKeycode(ADB_MODIFIER_OPTION_LEFT)) ||
	               keys.held(ADBModifierKeycode(ADB_MODIFIER_OPTION_RIGHT)),
	               std::memory_order_release);
	cmd_down.store(keys.held(ADBModifierKeycode(ADB_MODIFIER_COMMAND)),
	               std::memory_order_release);
}

// Consumer-thread focus-loss release: emits one release per host-only held key or
// button while preserving VNC-held state. Any subsequent KEY_UP/BUTTON_UP (e.g.
// synthesized by SDL_ResetKeyboard) is deduplicated by SDLInputHolds.
template <typename KeyUpFn, typename MouseUpFn>
static inline void sdl3_release_host_holds_on_focus_lost(
	SDLInputHolds<128> &keys,
	SDLInputHolds<3> &buttons,
	std::atomic<bool> &ctrl_down,
	std::atomic<bool> &opt_down,
	std::atomic<bool> &cmd_down,
	KeyUpFn key_up,
	MouseUpFn mouse_up)
{
	keys.release_host(key_up);
	buttons.release_host(mouse_up);
	sdl3_sync_hotkey_modifiers(keys, ctrl_down, opt_down, cmd_down);
}

// Same-PID warm restart clears both host and VNC hold bits so Gen-2 matches
// ADBResetForRestart(), preventing stale Gen-1 holds from swallowing Gen-2 edges.
static inline void sdl3_reset_input_holds_for_restart(
	SDLInputHolds<128> &keys,
	SDLInputHolds<3> &buttons,
	std::atomic<bool> &ctrl_down,
	std::atomic<bool> &opt_down,
	std::atomic<bool> &cmd_down,
	std::atomic<bool> &suppress_capture_click_release,
	std::atomic<bool> &suppress_hotkey_f5_release,
	std::atomic<uint32_t> &sleep_swallow_scancode,
	std::atomic<uint32_t> &sleep_swallow_mouse_button)
{
	keys.clear();
	buttons.clear();
	sdl3_sync_hotkey_modifiers(keys, ctrl_down, opt_down, cmd_down);
	suppress_capture_click_release.store(false, std::memory_order_release);
	suppress_hotkey_f5_release.store(false, std::memory_order_release);
	sleep_swallow_scancode.store(0, std::memory_order_release);
	sleep_swallow_mouse_button.store(0, std::memory_order_release);
}

// Leaf-mutex-scoped edge-release mask reset for same-PID warm restart.
static inline void sdl3_reset_edge_release_buttons(
	unsigned &edge_buttons,
	unsigned &edge_vnc_buttons,
	bool &edge_pending,
	EdgeReleaseTracker &edge_tracker)
{
	edge_buttons = 0;
	edge_vnc_buttons = 0;
	edge_pending = false;
	edge_tracker.set_buttons_down(false);
}

#endif /* MACEMU_SDL3_INPUT_STATE_H */
