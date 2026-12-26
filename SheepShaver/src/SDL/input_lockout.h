/*
 *  input_lockout.h - SDL3 host-input lockout predicate and runtime state seam
 *
 *  When NS_INPUT_LOCKOUT is active (or toggled ON via RPC),
 *  physical host input events are dropped before entering SDL's event queue
 *  (via SDL_SetEventFilter) and again as defense-in-depth at dequeue time in
 *  handle_events() for events already queued prior to a dynamic toggle.
 *  VNC-synthetic events carry VNC_SYNTHETIC_INPUT_ID in their `which` field
 *  and pass through untouched, as do window, lifecycle, and custom user events
 *  (such as NS_INPUT_PHASE markers).
 */

#ifndef MACEMU_SDL_INPUT_LOCKOUT_H
#define MACEMU_SDL_INPUT_LOCKOUT_H

#ifndef SDL_MAJOR_VERSION
#include <SDL3/SDL.h>
#endif

#if SDL_VERSION_ATLEAST(3, 0, 0)

#include <atomic>

#ifndef VNC_SYNTHETIC_INPUT_ID
#define VNC_SYNTHETIC_INPUT_ID ((SDL_MouseID)0x564E4300u)
#endif

static inline bool ns_input_lockout_should_drop_event(const SDL_Event *event, bool lockout_enabled)
{
	if (!lockout_enabled || !event)
		return false;

	switch (event->type) {
		case SDL_EVENT_MOUSE_MOTION:
			return event->motion.which != VNC_SYNTHETIC_INPUT_ID;
		case SDL_EVENT_MOUSE_BUTTON_DOWN:
		case SDL_EVENT_MOUSE_BUTTON_UP:
			return event->button.which != VNC_SYNTHETIC_INPUT_ID;
		case SDL_EVENT_MOUSE_WHEEL:
			return event->wheel.which != VNC_SYNTHETIC_INPUT_ID;
		case SDL_EVENT_KEY_DOWN:
		case SDL_EVENT_KEY_UP:
			return event->key.which != (SDL_KeyboardID)VNC_SYNTHETIC_INPUT_ID;
		case SDL_EVENT_TEXT_INPUT:
		case SDL_EVENT_TEXT_EDITING:
		case SDL_EVENT_DROP_FILE:
		case SDL_EVENT_DROP_TEXT:
			return true;
		default:
			return false;
	}
}

// Thread-safe runtime state owned by shared/SDL/video_sdl3.cpp.
bool ns_input_lockout_enabled();
void ns_input_lockout_set(bool enabled);

class SDLInputLockout {
	enum : unsigned { Enabled = 1, ReleasePending = 2 };
	std::atomic<unsigned> state{0};

public:
	bool enabled() const { return (state.load() & Enabled) != 0; }

	// Keep the release pending even if RPC enables and disables lockout between
	// two redraw polls. Only the event consumer can order releases with delivery.
	bool set(bool enable)
	{
		if (enable)
			return !(state.fetch_or(Enabled | ReleasePending) & Enabled);
		state.fetch_and(~Enabled);
		return false;
	}

	bool take_release()
	{
		return (state.load() & ReleasePending) && (state.fetch_and(~ReleasePending) & ReleasePending);
	}
};

// Consumer-owned holds in guest coordinates. A shared guest key or button
// stays down until both sources release it, including when lockout clears host
// holds. Ignore unmatched releases, such as a host key-up after re-enabling input.
template <unsigned Size> class SDLInputHolds {
	unsigned char sources[Size]{};

public:
	bool held(unsigned code) const { return code < Size && sources[code] != 0; }

	bool update(unsigned code, bool vnc, bool down)
	{
		if (code >= Size)
			return false;
		const bool was_held = held(code);
		const unsigned source = vnc ? 2 : 1;
		if (down)
			sources[code] |= source;
		else
			sources[code] &= ~source;
		return was_held != held(code);
	}

	template <typename Release> void release_host(Release release)
	{
		for (unsigned code = 0; code < Size; ++code)
			if (update(code, false, false))
				release(code);
	}

	void clear()
	{
		for (unsigned code = 0; code < Size; ++code)
			sources[code] = 0;
	}
};

#endif /* SDL_VERSION_ATLEAST(3, 0, 0) */
#endif /* MACEMU_SDL_INPUT_LOCKOUT_H */
