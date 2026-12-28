/*
 *  sdl3_restart_rel_mode.h - Host pointer mode across a same-PID guest Restart.
 *
 *  Header-only and free of SDL so unit tests can include it without SDL3 installed.
 */

#ifndef MACEMU_SDL3_RESTART_REL_MODE_H
#define MACEMU_SDL3_RESTART_REL_MODE_H

#include <atomic>

// Restart keeps the pointer mode, because window capture outlives the guest. A linear
// input gesture also turns relative mode on, and once Restart cancels it the gesture
// may not touch the new boot, so nothing else would turn it off. Apply the window's
// real capture state instead. The main thread can change capture at the same moment;
// repeat until the state applied is the current one, or a stale value could overwrite
// its call and leave the pointer frozen (#1128).
template <typename SetRelModeFn>
static inline void sdl3_sync_rel_mode_for_restart(
	const std::atomic<bool> &grabbed, SetRelModeFn set_rel_mode)
{
	bool relative;
	do {
		relative = grabbed.load(std::memory_order_acquire);
		set_rel_mode(relative);
	} while (grabbed.load(std::memory_order_acquire) != relative);
}

#endif /* MACEMU_SDL3_RESTART_REL_MODE_H */
