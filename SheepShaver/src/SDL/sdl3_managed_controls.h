/*
 * sdl3_managed_controls.h - Pure managed-mode policy helpers for SDL3 console.
 *
 * Shared between shared/SDL/video_sdl3.cpp and offline unit tests so the
 * NS_CONSOLE_MANAGED / NS_SILICONSHEEP_CONSOLE precedence and Ctrl+Esc
 * gating contract cannot drift from their tests.
 */
#ifndef NS_SDL3_MANAGED_CONTROLS_H
#define NS_SDL3_MANAGED_CONTROLS_H

#include <cctype>
#include <cstring>
#include <string>

inline bool ns_console_is_managed_env(const char *managed, const char *legacy) {
	if (managed && *managed != '\0')
		return std::strcmp(managed, "1") == 0;
	return legacy && *legacy != '\0' && std::strcmp(legacy, "0") != 0;
}

// Strict native SDL3 console check: returns true ONLY when NS_CONSOLE_MANAGED=1,
// never falling back to legacy NS_SILICONSHEEP_CONSOLE=1 (hidden Novnc mode).
inline bool ns_console_is_native_sdl3_env(const char *managed) {
	return managed && *managed != '\0' && std::strcmp(managed, "1") == 0;
}

inline bool ns_should_trigger_emerg_quit(bool managed) {
	return !managed;
}

inline bool ns_should_emit_resize_request(bool managed, bool resolution_locked) {
	return !(managed && resolution_locked);
}

// Extent a window made by init_sdl_video() should have: the guest extent magnified
// by mag_rate, or in fullscreen the display's own extent, which SDL uses whatever
// size was requested. Comparing an existing window with the unscaled guest size
// recreated every magnified window on each mode switch.
inline int ns_window_extent_for_guest(int extent, float mag_rate, bool fullscreen) {
	return fullscreen ? extent : static_cast<int>(mag_rate * extent);
}

// Return true when init_sdl_video() must tear down and recreate the existing
// SDL window before reinitializing surfaces and logical presentation.
// Managed SDL3 Console manual size picks ("Choose another size") preserve the
// user's host window frame across non-fullscreen guest mode switches so SDL
// logical presentation scales the new guest mode inside it.
// Bound: managed SDL3 chrome with an active manual-choice ticket
// (keep_host_window == true) and matching monitored flags; fullscreen flag
// transitions, nearest-fit resizes, and standalone windows still recreate.
inline bool ns_should_recreate_sdl_window(int old_width, int old_height,
                                          int new_width, int new_height,
                                          unsigned old_monitored_flags,
                                          unsigned new_monitored_flags,
                                          bool keep_host_window) {
	if (old_monitored_flags != new_monitored_flags)
		return true;
	if (keep_host_window)
		return false;
	return old_width != new_width || old_height != new_height;
}

namespace ns_chrome_json_detail {

inline void skip_ws(const char *&p) {
	while (*p && std::isspace(static_cast<unsigned char>(*p)))
		++p;
}

inline bool parse_string(const char *&p, std::string &out) {
	skip_ws(p);
	if (*p != '"')
		return false;
	++p;
	out.clear();
	while (*p) {
		const char c = *p++;
		if (c == '"')
			return true;
		if (c == '\\') {
			if (!*p)
				return false;
			const char esc = *p++;
			switch (esc) {
			case '"':
			case '\\':
			case '/':
				out.push_back(esc);
				break;
			case 'b':
				out.push_back('\b');
				break;
			case 'f':
				out.push_back('\f');
				break;
			case 'n':
				out.push_back('\n');
				break;
			case 'r':
				out.push_back('\r');
				break;
			case 't':
				out.push_back('\t');
				break;
			default:
				out.push_back(esc);
				break;
			}
			continue;
		}
		out.push_back(c);
	}
	return false;
}

inline bool skip_value(const char *&p) {
	skip_ws(p);
	if (!*p)
		return false;
	if (*p == '"') {
		std::string unused;
		return parse_string(p, unused);
	}
	if (*p == '{' || *p == '[') {
		const char open = *p++;
		const char close = (open == '{') ? '}' : ']';
		int depth = 1;
		while (*p && depth > 0) {
			if (*p == '"') {
				std::string unused;
				if (!parse_string(p, unused))
					return false;
				continue;
			}
			if (*p == open)
				++depth;
			else if (*p == close)
				--depth;
			++p;
		}
		return depth == 0;
	}
	while (*p && *p != ',' && *p != '}' && *p != ']' && !std::isspace(static_cast<unsigned char>(*p)))
		++p;
	return true;
}

}  // namespace ns_chrome_json_detail

// Parse top-level `"resolution_locked": true|false` from a chrome sync JSON
// payload without being fooled by escaped string values or nested objects.
inline bool ns_parse_chrome_resolution_locked(const char *json, bool *out_locked) {
	if (!json || !out_locked)
		return false;
	const char *p = json;
	ns_chrome_json_detail::skip_ws(p);
	if (*p != '{')
		return false;
	++p;
	std::string key;
	while (*p) {
		ns_chrome_json_detail::skip_ws(p);
		if (*p == '}')
			return false;
		if (*p == ',') {
			++p;
			continue;
		}
		if (!ns_chrome_json_detail::parse_string(p, key))
			return false;
		ns_chrome_json_detail::skip_ws(p);
		if (*p != ':')
			return false;
		++p;
		ns_chrome_json_detail::skip_ws(p);
		if (key == "resolution_locked") {
			if (std::strncmp(p, "true", 4) == 0 &&
			    (p[4] == '\0' || p[4] == ',' || p[4] == '}' || std::isspace(static_cast<unsigned char>(p[4])))) {
				*out_locked = true;
				return true;
			}
			if (std::strncmp(p, "false", 5) == 0 &&
			    (p[5] == '\0' || p[5] == ',' || p[5] == '}' || std::isspace(static_cast<unsigned char>(p[5])))) {
				*out_locked = false;
				return true;
			}
			return false;
		}
		if (!ns_chrome_json_detail::skip_value(p))
			return false;
	}
	return false;
}

#endif /* NS_SDL3_MANAGED_CONTROLS_H */
