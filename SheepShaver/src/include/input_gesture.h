/*
 * input_gesture.h - Bounded guest-timed native pointer gesture scheduler (#228).
 *
 * Executes a validated, bounded sequence of absolute pointer targets, button
 * transitions, and guest-tick dwells through the normal emulated input route
 * (HostMouseMoved / HostMouseDown / HostMouseUp).
 *
 * Design invariants (#228 / #205):
 *   - Zero guest software, zero AppleBridge, zero Guest Agent, zero guest writes.
 *   - Physical USB mouse behavior (`usb_hid_mouse.h`) stays 100% unchanged:
 *     click-after-burst settling (`Mouse [$0830] == RawMouse [$082C] == MTemp [$0828]`
 *     plus `settle_ticks` guest VBL/Ticks dwell) lives strictly in this layer.
 *   - Invalid or oversized plans are rejected BEFORE any pointer motion or press.
 *   - Abort on cancel, peer disconnect, physical user takeover, warm Restart, or
 *     stall timeout. Never inject compensating events into a new Restart session,
 *     and never claim release succeeded when the guest did not confirm it.
 *
 * Concept inspired by Pit Forster's AppleBridge virtual mouse experiment:
 *   https://td5.390er.de/applebridge/virtual-mouse-power-mac-g4-illustrator-8/
 */

#ifndef INPUT_GESTURE_H
#define INPUT_GESTURE_H

#include <ctype.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <cmath>
#include <string>
#include <vector>

#define INPUT_GESTURE_MAX_JSON_BYTES        65536u
#define INPUT_GESTURE_MAX_STEPS             128
#define INPUT_GESTURE_MAX_COORD             4096
#define INPUT_GESTURE_MAX_STEP_DWELL_TICKS  600
#define INPUT_GESTURE_MAX_TOTAL_DWELL_TICKS 1800
#define INPUT_GESTURE_DEFAULT_TOLERANCE_PX  0
#define INPUT_GESTURE_MAX_TOLERANCE_PX      16
#define INPUT_GESTURE_DEFAULT_SETTLE_TICKS  1
#define INPUT_GESTURE_MAX_SETTLE_TICKS      10
#define INPUT_GESTURE_DEFAULT_STALL_MS      1500
#define INPUT_GESTURE_MIN_STALL_MS          50
#define INPUT_GESTURE_MAX_STALL_MS          10000
#define INPUT_GESTURE_DEFAULT_WALL_MS       15000
#define INPUT_GESTURE_MIN_WALL_MS           100
#define INPUT_GESTURE_MAX_WALL_MS           30000
#define INPUT_GESTURE_RELEASE_CONFIRM_MS    500
#define INPUT_GESTURE_POLL_SLICE_MS         2

enum InputGestureAction {
	INPUT_GESTURE_ACTION_RUN = 0,
	INPUT_GESTURE_ACTION_CANCEL = 1,
	INPUT_GESTURE_ACTION_CAPABILITIES = 2,
};

enum InputGesturePathMode {
	INPUT_GESTURE_PATH_LINEAR = 0,
	INPUT_GESTURE_PATH_DIRECT = 1,
};

struct InputGestureStep {
	int32_t x = 0;
	int32_t y = 0;
	uint8_t buttons = 0;      /* bit0=left, bit1=right, bit2=middle */
	int32_t dwell_ticks = 0;  /* guest 60 Hz Ticks [$016A] after step settles */
};

struct InputGesturePlan {
	InputGestureAction action = INPUT_GESTURE_ACTION_RUN;
	InputGesturePathMode path_mode = INPUT_GESTURE_PATH_LINEAR;
	std::vector<InputGestureStep> steps;
	int32_t tolerance_px = INPUT_GESTURE_DEFAULT_TOLERANCE_PX;
	int32_t settle_ticks = INPUT_GESTURE_DEFAULT_SETTLE_TICKS;
	int32_t stall_timeout_ms = INPUT_GESTURE_DEFAULT_STALL_MS;
	int32_t wall_timeout_ms = INPUT_GESTURE_DEFAULT_WALL_MS;
	bool allow_held_end = false;
	/* Optional monotonic cancel baseline captured atomically at gesture start
	 * so a cancel arriving before worker entry is never missed. */
	bool has_baseline_cancel_seq = false;
	uint64_t baseline_cancel_seq = 0;
};

struct InputGestureGuestObs {
	bool guest_readable = false;
	int32_t mouse_x = 0;
	int32_t mouse_y = 0;
	int32_t raw_mouse_x = 0;
	int32_t raw_mouse_y = 0;
	int32_t mtemp_x = 0;
	int32_t mtemp_y = 0;
	uint32_t guest_ticks = 0;
	bool mb_readable = false;
	bool mb_down = false;              /* true iff bit 7 of MBState [$0172] == 0 */
	bool usb_configured = false;
	uint64_t usb_reports_sent = 0;
	bool usb_has_pending = false;
	bool direct_pointer_active = false;
	uint64_t session_epoch = 0;
	uint64_t takeover_seq = 0;
	uint64_t cancel_seq = 0;
	bool vm_sleeping = false;
	bool stop_requested = false;
	bool peer_disconnected = false;
};

struct InputGestureOps {
	void *opaque = nullptr;
	uint64_t (*now_ms)(void *opaque) = nullptr;
	void (*sleep_ms)(void *opaque, uint32_t ms) = nullptr;
	bool (*read_obs)(void *opaque, InputGestureGuestObs *out) = nullptr;
	void (*move_pointer)(void *opaque, int32_t x, int32_t y) = nullptr;
	void (*set_button)(void *opaque, int32_t button, bool down) = nullptr;
	/* Optional: relative USB 1-pixel Bresenham stepping for exact pixel repeatability. */
	void (*set_rel_mode)(void *opaque, bool relative) = nullptr;
	void (*move_rel)(void *opaque, int32_t dx, int32_t dy) = nullptr;
};

struct InputGestureResult {
	bool ok = false;
	std::string status;         /* completed | rejected | cancelled | stalled | busy | unsupported */
	std::string reason;         /* machine-readable detail */
	int32_t steps_requested = 0;
	int32_t steps_completed = 0;
	uint32_t start_ticks = 0;
	uint32_t end_ticks = 0;
	uint32_t elapsed_ticks = 0;
	uint64_t elapsed_ms = 0;
	int64_t release_latency_ms = -1;
	bool final_cursor_valid = false;
	int32_t final_cursor_x = 0;
	int32_t final_cursor_y = 0;
	uint8_t final_buttons_mask = 0;
	bool guest_mbstate_readable = false;
	bool guest_mbstate_down = false;
	bool release_confirmed = true;
	bool unconfirmed_release = false;
	bool direct_pointer_active = false;
	bool usb_configured = false;
	uint64_t usb_reports_delta = 0;
	uint64_t session_epoch = 0;
	bool supported = true;
};

/* ---- Strict minimal JSON parser (no external deps, rejects trailing/malformed tokens) ---- */
namespace input_gesture_detail {

struct JsonParser {
	const char *p = nullptr;
	const char *end = nullptr;
	std::string error;

	void skip_ws() {
		while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n'))
			++p;
	}

	bool consume(char ch) {
		skip_ws();
		if (p < end && *p == ch) {
			++p;
			return true;
		}
		return false;
	}

	bool parse_string(std::string &out) {
		skip_ws();
		if (p >= end || *p != '"') {
			error = "expected string";
			return false;
		}
		++p;
		out.clear();
		while (p < end) {
			const char c = *p++;
			if (c == '"')
				return true;
			if (static_cast<unsigned char>(c) < 0x20u) {
				error = "control character in string";
				return false;
			}
			if (c == '\\') {
				if (p >= end) {
					error = "truncated escape in string";
					return false;
				}
				const char esc = *p++;
				switch (esc) {
				case '"':  out.push_back('"'); break;
				case '\\': out.push_back('\\'); break;
				case '/':  out.push_back('/'); break;
				case 'b':  out.push_back('\b'); break;
				case 'f':  out.push_back('\f'); break;
				case 'n':  out.push_back('\n'); break;
				case 'r':  out.push_back('\r'); break;
				case 't':  out.push_back('\t'); break;
				default:
					error = "unsupported string escape";
					return false;
				}
			} else {
				out.push_back(c);
			}
		}
		error = "unterminated string";
		return false;
	}

	bool parse_int32(int32_t &out) {
		skip_ws();
		if (p >= end) {
			error = "expected integer";
			return false;
		}
		const char *start = p;
		bool neg = false;
		if (*p == '-') {
			neg = true;
			++p;
		}
		if (p >= end || !isdigit(static_cast<unsigned char>(*p))) {
			error = "invalid integer";
			return false;
		}
		if (*p == '0' && (p + 1) < end && isdigit(static_cast<unsigned char>(p[1]))) {
			error = "leading zero in integer";
			return false;
		}
		int64_t val = 0;
		while (p < end && isdigit(static_cast<unsigned char>(*p))) {
			val = val * 10 + (*p - '0');
			if (val > 2147483648LL) {
				error = "integer out of range";
				return false;
			}
			++p;
		}
		if (p < end && (*p == '.' || *p == 'e' || *p == 'E')) {
			error = "non-integer number not allowed";
			return false;
		}
		if (neg)
			val = -val;
		if (val < INT32_MIN || val > INT32_MAX || p == start) {
			error = "integer out of int32 range";
			return false;
		}
		out = static_cast<int32_t>(val);
		return true;
	}

	bool parse_bool(bool &out) {
		skip_ws();
		if ((end - p) >= 4 && memcmp(p, "true", 4) == 0 &&
		    (p + 4 == end || !isalnum(static_cast<unsigned char>(p[4])))) {
			p += 4;
			out = true;
			return true;
		}
		if ((end - p) >= 5 && memcmp(p, "false", 5) == 0 &&
		    (p + 5 == end || !isalnum(static_cast<unsigned char>(p[5])))) {
			p += 5;
			out = false;
			return true;
		}
		error = "expected boolean";
		return false;
	}

	bool parse_step(InputGestureStep &step) {
		if (!consume('{')) {
			error = "step must be an object";
			return false;
		}
		bool has_x = false, has_y = false, has_buttons = false, has_dwell = false;
		if (consume('}')) {
			error = "step missing required x, y, buttons";
			return false;
		}
		for (;;) {
			std::string key;
			if (!parse_string(key))
				return false;
			if (!consume(':')) {
				error = "expected ':' in step";
				return false;
			}
			if (key == "x") {
				if (has_x) { error = "duplicate step key 'x'"; return false; }
				if (!parse_int32(step.x)) return false;
				has_x = true;
			} else if (key == "y") {
				if (has_y) { error = "duplicate step key 'y'"; return false; }
				if (!parse_int32(step.y)) return false;
				has_y = true;
			} else if (key == "buttons") {
				if (has_buttons) { error = "duplicate step key 'buttons'"; return false; }
				int32_t b = -1;
				if (!parse_int32(b)) return false;
				if (b < 0 || b > 7) {
					error = "step 'buttons' out of range [0..7]";
					return false;
				}
				step.buttons = static_cast<uint8_t>(b);
				has_buttons = true;
			} else if (key == "dwell_ticks") {
				if (has_dwell) { error = "duplicate step key 'dwell_ticks'"; return false; }
				if (!parse_int32(step.dwell_ticks)) return false;
				has_dwell = true;
			} else {
				error = "unknown step key '" + key + "'";
				return false;
			}
			if (consume('}'))
				break;
			if (!consume(',')) {
				error = "expected ',' or '}' in step";
				return false;
			}
		}
		if (!has_x || !has_y || !has_buttons) {
			error = "step missing required x, y, or buttons";
			return false;
		}
		return true;
	}
};

static inline std::string json_escape(const std::string &s) {
	std::string out;
	out.reserve(s.size() + 8);
	for (unsigned char c : s) {
		switch (c) {
		case '"':  out += "\\\""; break;
		case '\\': out += "\\\\"; break;
		case '\n': out += "\\n"; break;
		case '\r': out += "\\r"; break;
		case '\t': out += "\\t"; break;
		default:
			if (c < 0x20u) {
				char buf[8];
				snprintf(buf, sizeof(buf), "\\u%04x", (unsigned)c);
				out += buf;
			} else {
				out.push_back(static_cast<char>(c));
			}
			break;
		}
	}
	return out;
}

static inline uint32_t i32_abs(int64_t v) {
	return static_cast<uint32_t>(v < 0 ? -v : v);
}

} /* namespace input_gesture_detail */

static inline bool input_gesture_validate_plan(const InputGesturePlan &plan,
                                               int32_t display_w,
                                               int32_t display_h,
                                               std::string &out_error) {
	if (plan.action == INPUT_GESTURE_ACTION_CANCEL ||
	    plan.action == INPUT_GESTURE_ACTION_CAPABILITIES) {
		return true;
	}
	if (plan.steps.empty()) {
		out_error = "plan 'steps' must be non-empty";
		return false;
	}
	if (plan.steps.size() > static_cast<size_t>(INPUT_GESTURE_MAX_STEPS)) {
		out_error = "plan exceeds max_steps (" + std::to_string(INPUT_GESTURE_MAX_STEPS) + ")";
		return false;
	}
	if (plan.tolerance_px < 0 || plan.tolerance_px > INPUT_GESTURE_MAX_TOLERANCE_PX) {
		out_error = "tolerance_px out of range [0..16]";
		return false;
	}
	if (plan.settle_ticks < 0 || plan.settle_ticks > INPUT_GESTURE_MAX_SETTLE_TICKS) {
		out_error = "settle_ticks out of range [0..10]";
		return false;
	}
	if (plan.stall_timeout_ms < INPUT_GESTURE_MIN_STALL_MS ||
	    plan.stall_timeout_ms > INPUT_GESTURE_MAX_STALL_MS) {
		out_error = "stall_timeout_ms out of range [50..10000]";
		return false;
	}
	if (plan.wall_timeout_ms < INPUT_GESTURE_MIN_WALL_MS ||
	    plan.wall_timeout_ms > INPUT_GESTURE_MAX_WALL_MS) {
		out_error = "wall_timeout_ms out of range [100..30000]";
		return false;
	}

	const int32_t max_x = (display_w > 0 && display_w - 1 < INPUT_GESTURE_MAX_COORD)
		? (display_w - 1) : INPUT_GESTURE_MAX_COORD;
	const int32_t max_y = (display_h > 0 && display_h - 1 < INPUT_GESTURE_MAX_COORD)
		? (display_h - 1) : INPUT_GESTURE_MAX_COORD;

	int64_t total_dwell = 0;
	for (size_t i = 0; i < plan.steps.size(); ++i) {
		const InputGestureStep &s = plan.steps[i];
		if (s.x < 0 || s.x > max_x || s.y < 0 || s.y > max_y) {
			out_error = "step " + std::to_string(i) + " coordinates (" +
			            std::to_string(s.x) + "," + std::to_string(s.y) +
			            ") out of bounds [0.." + std::to_string(max_x) + "]x[0.." +
			            std::to_string(max_y) + "]";
			return false;
		}
		if (s.buttons > 7u) {
			out_error = "step " + std::to_string(i) + " buttons out of range [0..7]";
			return false;
		}
		if (s.dwell_ticks < 0 || s.dwell_ticks > INPUT_GESTURE_MAX_STEP_DWELL_TICKS) {
			out_error = "step " + std::to_string(i) + " dwell_ticks out of range [0.." +
			            std::to_string(INPUT_GESTURE_MAX_STEP_DWELL_TICKS) + "]";
			return false;
		}
		total_dwell += s.dwell_ticks;
		if (total_dwell > INPUT_GESTURE_MAX_TOTAL_DWELL_TICKS) {
			out_error = "total dwell_ticks exceeds max (" +
			            std::to_string(INPUT_GESTURE_MAX_TOTAL_DWELL_TICKS) + ")";
			return false;
		}
	}
	if (!plan.allow_held_end && plan.steps.back().buttons != 0u) {
		out_error = "final step must release all buttons (buttons=0) unless allow_held_end=true";
		return false;
	}
	return true;
}

static inline bool input_gesture_parse_json(const std::string &json,
                                            int32_t display_w,
                                            int32_t display_h,
                                            InputGesturePlan &out_plan,
                                            std::string &out_error) {
	out_plan = InputGesturePlan{};
	out_error.clear();
	if (json.empty() || json.size() > INPUT_GESTURE_MAX_JSON_BYTES) {
		out_error = "gesture JSON empty or exceeds max size";
		return false;
	}
	input_gesture_detail::JsonParser p;
	p.p = json.data();
	p.end = json.data() + json.size();
	if (!p.consume('{')) {
		out_error = "gesture payload must be a JSON object";
		return false;
	}
	bool has_action = false;
	bool has_path = false;
	bool has_steps = false;
	bool has_tol = false;
	bool has_settle = false;
	bool has_stall = false;
	bool has_wall = false;
	bool has_allow_held = false;
	if (!p.consume('}')) {
		for (;;) {
			std::string key;
			if (!p.parse_string(key)) {
				out_error = p.error;
				return false;
			}
			if (!p.consume(':')) {
				out_error = "expected ':' after key '" + key + "'";
				return false;
			}
			if (key == "action") {
				if (has_action) { out_error = "duplicate key 'action'"; return false; }
				std::string act;
				if (!p.parse_string(act)) { out_error = p.error; return false; }
				if (act == "run") out_plan.action = INPUT_GESTURE_ACTION_RUN;
				else if (act == "cancel") out_plan.action = INPUT_GESTURE_ACTION_CANCEL;
				else if (act == "capabilities") out_plan.action = INPUT_GESTURE_ACTION_CAPABILITIES;
				else {
					out_error = "unknown action '" + act + "'";
					return false;
				}
				has_action = true;
			} else if (key == "path") {
				if (has_path) { out_error = "duplicate key 'path'"; return false; }
				std::string pm;
				if (!p.parse_string(pm)) { out_error = p.error; return false; }
				if (pm == "linear") out_plan.path_mode = INPUT_GESTURE_PATH_LINEAR;
				else if (pm == "direct") out_plan.path_mode = INPUT_GESTURE_PATH_DIRECT;
				else {
					out_error = "unknown path mode '" + pm + "' (expected 'linear' or 'direct')";
					return false;
				}
				has_path = true;
			} else if (key == "steps") {
				if (has_steps) { out_error = "duplicate key 'steps'"; return false; }
				if (!p.consume('[')) { out_error = "'steps' must be an array"; return false; }
				if (!p.consume(']')) {
					for (;;) {
						if (out_plan.steps.size() >= static_cast<size_t>(INPUT_GESTURE_MAX_STEPS)) {
							out_error = "plan exceeds max_steps (" +
							            std::to_string(INPUT_GESTURE_MAX_STEPS) + ")";
							return false;
						}
						InputGestureStep step;
						if (!p.parse_step(step)) {
							out_error = p.error;
							return false;
						}
						out_plan.steps.push_back(step);
						if (p.consume(']'))
							break;
						if (!p.consume(',')) {
							out_error = "expected ',' or ']' in steps";
							return false;
						}
					}
				}
				has_steps = true;
			} else if (key == "tolerance_px") {
				if (has_tol) { out_error = "duplicate key 'tolerance_px'"; return false; }
				if (!p.parse_int32(out_plan.tolerance_px)) { out_error = p.error; return false; }
				has_tol = true;
			} else if (key == "settle_ticks") {
				if (has_settle) { out_error = "duplicate key 'settle_ticks'"; return false; }
				if (!p.parse_int32(out_plan.settle_ticks)) { out_error = p.error; return false; }
				has_settle = true;
			} else if (key == "stall_timeout_ms") {
				if (has_stall) { out_error = "duplicate key 'stall_timeout_ms'"; return false; }
				if (!p.parse_int32(out_plan.stall_timeout_ms)) { out_error = p.error; return false; }
				has_stall = true;
			} else if (key == "wall_timeout_ms") {
				if (has_wall) { out_error = "duplicate key 'wall_timeout_ms'"; return false; }
				if (!p.parse_int32(out_plan.wall_timeout_ms)) { out_error = p.error; return false; }
				has_wall = true;
			} else if (key == "allow_held_end") {
				if (has_allow_held) { out_error = "duplicate key 'allow_held_end'"; return false; }
				if (!p.parse_bool(out_plan.allow_held_end)) { out_error = p.error; return false; }
				has_allow_held = true;
			} else {
				out_error = "unknown key '" + key + "'";
				return false;
			}
			if (p.consume('}'))
				break;
			if (!p.consume(',')) {
				out_error = "expected ',' or '}' in gesture object";
				return false;
			}
		}
	}
	p.skip_ws();
	if (p.p != p.end) {
		out_error = "trailing characters after JSON object";
		return false;
	}
	if (out_plan.action == INPUT_GESTURE_ACTION_RUN && !has_steps) {
		out_error = "missing required 'steps' array";
		return false;
	}
	return input_gesture_validate_plan(out_plan, display_w, display_h, out_error);
}

typedef void (*InputGestureConvertPointFn)(void *opaque, int32_t *x, int32_t *y);

/*
 * Parse raw host-canvas gesture JSON, validate step coordinates against the
 * published host staging extent (host_w x host_h when > 0, else guest_w x guest_h)
 * BEFORE clamping, convert each step from host-canvas space to guest space once
 * pre-execution, and validate the resulting guest coordinates against guest_w x guest_h
 * (guest CrsrPin [$0838]). Any failure returns false with out_error before any press.
 */
static inline bool input_gesture_prepare_guest_plan(
    const std::string &raw_json,
    int32_t host_w,
    int32_t host_h,
    int32_t guest_w,
    int32_t guest_h,
    InputGestureConvertPointFn convert_host_to_guest,
    void *convert_opaque,
    InputGesturePlan &out_guest_plan,
    std::string &out_error) {
	const bool have_host_extent = (host_w > 0 && host_h > 0);
	const int32_t raw_w = have_host_extent ? host_w : guest_w;
	const int32_t raw_h = have_host_extent ? host_h : guest_h;
	if (!input_gesture_parse_json(raw_json, raw_w, raw_h, out_guest_plan, out_error))
		return false;
	if (out_guest_plan.action != INPUT_GESTURE_ACTION_RUN)
		return true;
	if (convert_host_to_guest) {
		for (InputGestureStep &step : out_guest_plan.steps) {
			convert_host_to_guest(convert_opaque, &step.x, &step.y);
		}
	}
	return input_gesture_validate_plan(out_guest_plan, guest_w, guest_h, out_error);
}

static inline std::string input_gesture_capabilities_json(bool supported) {
	char buf[512];
	snprintf(buf, sizeof(buf),
	         "{\"supported\":%s,\"max_steps\":%d,\"max_coord\":%d,"
	         "\"max_step_dwell_ticks\":%d,\"max_total_dwell_ticks\":%d,"
	         "\"default_tolerance_px\":%d,\"max_tolerance_px\":%d,"
	         "\"default_settle_ticks\":%d,\"max_settle_ticks\":%d,"
	         "\"min_stall_timeout_ms\":%d,\"max_stall_timeout_ms\":%d,"
	         "\"max_wall_timeout_ms\":%d,"
	         "\"clock\":\"guest_ticks_0x016a\","
	         "\"convergence\":\"mouse_rawmouse_mtemp_vbl\"}",
	         supported ? "true" : "false",
	         INPUT_GESTURE_MAX_STEPS,
	         INPUT_GESTURE_MAX_COORD,
	         INPUT_GESTURE_MAX_STEP_DWELL_TICKS,
	         INPUT_GESTURE_MAX_TOTAL_DWELL_TICKS,
	         INPUT_GESTURE_DEFAULT_TOLERANCE_PX,
	         INPUT_GESTURE_MAX_TOLERANCE_PX,
	         INPUT_GESTURE_DEFAULT_SETTLE_TICKS,
	         INPUT_GESTURE_MAX_SETTLE_TICKS,
	         INPUT_GESTURE_MIN_STALL_MS,
	         INPUT_GESTURE_MAX_STALL_MS,
	         INPUT_GESTURE_MAX_WALL_MS);
	return std::string(buf);
}

static inline std::string input_gesture_result_to_json(const InputGestureResult &r) {
	std::string out = "{\"ok\":";
	out += r.ok ? "true" : "false";
	out += ",\"status\":\"" + input_gesture_detail::json_escape(r.status) + "\"";
	out += ",\"reason\":\"" + input_gesture_detail::json_escape(r.reason) + "\"";
	out += ",\"steps_requested\":" + std::to_string(r.steps_requested);
	out += ",\"steps_completed\":" + std::to_string(r.steps_completed);
	out += ",\"start_ticks\":" + std::to_string(r.start_ticks);
	out += ",\"end_ticks\":" + std::to_string(r.end_ticks);
	out += ",\"elapsed_ticks\":" + std::to_string(r.elapsed_ticks);
	out += ",\"elapsed_ms\":" + std::to_string(r.elapsed_ms);
	out += ",\"release_latency_ms\":" + std::to_string(r.release_latency_ms);
	if (r.final_cursor_valid) {
		out += ",\"final_cursor\":{\"x\":" + std::to_string(r.final_cursor_x) +
		       ",\"y\":" + std::to_string(r.final_cursor_y) + "}";
	} else {
		out += ",\"final_cursor\":null";
	}
	out += ",\"final_buttons_mask\":" + std::to_string((unsigned)r.final_buttons_mask);
	out += ",\"guest_mbstate_readable\":";
	out += r.guest_mbstate_readable ? "true" : "false";
	out += ",\"guest_mbstate_down\":";
	out += r.guest_mbstate_down ? "true" : "false";
	out += ",\"release_confirmed\":";
	out += r.release_confirmed ? "true" : "false";
	out += ",\"unconfirmed_release\":";
	out += r.unconfirmed_release ? "true" : "false";
	out += ",\"direct_pointer_active\":";
	out += r.direct_pointer_active ? "true" : "false";
	out += ",\"usb_configured\":";
	out += r.usb_configured ? "true" : "false";
	out += ",\"usb_reports_delta\":" + std::to_string(r.usb_reports_delta);
	out += ",\"session_epoch\":" + std::to_string(r.session_epoch);
	out += ",\"capabilities\":" + input_gesture_capabilities_json(r.supported);
	out.push_back('}');
	return out;
}

namespace input_gesture_detail {

static inline bool cursor_agreed_at(const InputGestureGuestObs &obs,
                                    int32_t tx, int32_t ty,
                                    int32_t tol_px) {
	if (!obs.guest_readable || tol_px < 0)
		return false;
	/* Binding #228 rule: Mouse [$0830] == RawMouse [$082C] == MTemp [$0828] */
	if (obs.mouse_x != obs.raw_mouse_x || obs.mouse_y != obs.raw_mouse_y)
		return false;
	if (obs.mouse_x != obs.mtemp_x || obs.mouse_y != obs.mtemp_y)
		return false;
	return i32_abs(static_cast<int64_t>(obs.mouse_x) - static_cast<int64_t>(tx)) <=
	           static_cast<uint32_t>(tol_px) &&
	       i32_abs(static_cast<int64_t>(obs.mouse_y) - static_cast<int64_t>(ty)) <=
	           static_cast<uint32_t>(tol_px);
}

static inline bool check_abort_reason(const InputGestureGuestObs &obs,
                                      uint64_t start_epoch,
                                      uint64_t start_takeover,
                                      uint64_t start_cancel_seq,
                                      uint64_t start_ms,
                                      uint64_t now_ms,
                                      int32_t wall_timeout_ms,
                                      std::string &out_status,
                                      std::string &out_reason) {
	if (obs.session_epoch != start_epoch) {
		out_status = "cancelled";
		out_reason = "restart";
		return true;
	}
	if (obs.stop_requested) {
		out_status = "cancelled";
		out_reason = "server_shutdown";
		return true;
	}
	if (obs.takeover_seq != start_takeover) {
		out_status = "cancelled";
		out_reason = "user_takeover";
		return true;
	}
	if (obs.cancel_seq != start_cancel_seq) {
		out_status = "cancelled";
		out_reason = "cancelled";
		return true;
	}
	if (obs.peer_disconnected) {
		out_status = "cancelled";
		out_reason = "disconnect";
		return true;
	}
	if (obs.vm_sleeping) {
		out_status = "stalled";
		out_reason = "vm_sleeping";
		return true;
	}
	if (now_ms >= start_ms && (now_ms - start_ms) >= static_cast<uint64_t>(wall_timeout_ms)) {
		out_status = "stalled";
		out_reason = "wall_timeout";
		return true;
	}
	return false;
}

} /* namespace input_gesture_detail */

/* Execute a validated InputGesturePlan through `ops`.
 * Callers must validate the plan via input_gesture_parse_json /
 * input_gesture_validate_plan before invoking this function. */
static inline void input_gesture_execute(const InputGesturePlan &plan,
                                         const InputGestureOps &ops,
                                         InputGestureResult &res) {
	res = InputGestureResult{};
	res.steps_requested = static_cast<int32_t>(plan.steps.size());
	if (!ops.now_ms || !ops.sleep_ms || !ops.read_obs || !ops.move_pointer || !ops.set_button) {
		res.ok = false;
		res.supported = false;
		res.status = "unsupported";
		res.reason = "input_gesture_ops_unavailable";
		return;
	}

	InputGestureGuestObs init_obs{};
	if (!ops.read_obs(ops.opaque, &init_obs) || !init_obs.guest_readable) {
		res.ok = false;
		res.status = "unsupported";
		res.reason = "guest_cursor_state_unreadable";
		res.session_epoch = init_obs.session_epoch;
		return;
	}
	if (init_obs.vm_sleeping) {
		res.ok = false;
		res.status = "rejected";
		res.reason = "vm_sleeping";
		res.session_epoch = init_obs.session_epoch;
		return;
	}

	const uint64_t start_ms = ops.now_ms(ops.opaque);
	const uint64_t start_epoch = init_obs.session_epoch;
	const uint64_t start_takeover = init_obs.takeover_seq;
	const uint64_t start_cancel_seq = plan.has_baseline_cancel_seq
		? plan.baseline_cancel_seq
		: init_obs.cancel_seq;
	const uint64_t start_reports = init_obs.usb_reports_sent;
	res.start_ticks = init_obs.guest_ticks;
	res.session_epoch = start_epoch;
	res.usb_configured = init_obs.usb_configured;
	if (init_obs.direct_pointer_active)
		res.direct_pointer_active = true;

	uint8_t held_buttons = 0;
	bool ever_pressed = false;
	bool release_pending_confirm = false;
	uint64_t release_reports_before = 0;
	bool in_rel_mode = false;
	bool aborted = false;
	std::string abort_status;
	std::string abort_reason;
	InputGestureGuestObs last_obs = init_obs;

	auto update_obs = [&](InputGestureGuestObs &o) -> bool {
		if (!ops.read_obs(ops.opaque, &o))
			return false;
		last_obs = o;
		if (o.direct_pointer_active)
			res.direct_pointer_active = true;
		if (o.usb_configured)
			res.usb_configured = true;
		return true;
	};

	auto apply_button_mask = [&](uint8_t next_mask, uint64_t &reports_before) {
		InputGestureGuestObs cur{};
		if (update_obs(cur))
			reports_before = cur.usb_reports_sent;
		else
			reports_before = last_obs.usb_reports_sent;
		for (int b = 0; b < 3; ++b) {
			const uint8_t bit = static_cast<uint8_t>(1u << b);
			const bool was = (held_buttons & bit) != 0;
			const bool want = (next_mask & bit) != 0;
			if (was != want) {
				ops.set_button(ops.opaque, b, want);
				if (want)
					ever_pressed = true;
			}
		}
		held_buttons = next_mask;
	};

	auto wait_settle_ticks = [&](int32_t ticks_needed) -> bool {
		if (ticks_needed <= 0)
			return true;
		InputGestureGuestObs obs{};
		update_obs(obs);
		const uint32_t s0 = obs.guest_ticks;
		uint32_t prev_t = s0;
		uint64_t last_t_ms = ops.now_ms(ops.opaque);
		for (;;) {
			update_obs(obs);
			const uint64_t now_ms = ops.now_ms(ops.opaque);
			if (input_gesture_detail::check_abort_reason(
			        obs, start_epoch, start_takeover, start_cancel_seq, start_ms, now_ms,
			        plan.wall_timeout_ms, abort_status, abort_reason)) {
				aborted = true;
				return false;
			}
			if (obs.guest_readable && obs.guest_ticks != prev_t) {
				prev_t = obs.guest_ticks;
				last_t_ms = now_ms;
			}
			if (obs.guest_readable &&
			    static_cast<uint32_t>(obs.guest_ticks - s0) >= static_cast<uint32_t>(ticks_needed)) {
				return true;
			}
			if (now_ms >= last_t_ms &&
			    (now_ms - last_t_ms) >= static_cast<uint64_t>(plan.stall_timeout_ms)) {
				aborted = true;
				abort_status = "stalled";
				abort_reason = "settle_tick_stall";
				return false;
			}
			ops.sleep_ms(ops.opaque, INPUT_GESTURE_POLL_SLICE_MS);
		}
	};

	auto move_rel_one_report = [&](int32_t dx, int32_t dy,
	                               int32_t &out_moved_x, int32_t &out_moved_y,
	                               uint64_t &last_progress_ms) -> bool {
		InputGestureGuestObs obs{};
		update_obs(obs);
		const int32_t prev_rx = obs.raw_mouse_x;
		const int32_t prev_ry = obs.raw_mouse_y;
		const int32_t prev_mx = obs.mouse_x;
		const int32_t prev_my = obs.mouse_y;
		const uint64_t reports_before = obs.usb_reports_sent;
		bool report_sent_seen = false;
		uint32_t report_sent_ticks = obs.guest_ticks;
		ops.move_rel(ops.opaque, dx, dy);

		for (;;) {
			update_obs(obs);
			const uint64_t t_now = ops.now_ms(ops.opaque);
			if (input_gesture_detail::check_abort_reason(
			        obs, start_epoch, start_takeover, start_cancel_seq, start_ms, t_now,
			        plan.wall_timeout_ms, abort_status, abort_reason)) {
				aborted = true;
				return false;
			}
			if (obs.raw_mouse_x != prev_rx || obs.raw_mouse_y != prev_ry ||
			    obs.mouse_x != prev_mx || obs.mouse_y != prev_my) {
				last_progress_ms = t_now;
			}
			const bool report_sent = !obs.usb_configured ||
				(!obs.usb_has_pending && obs.usb_reports_sent > reports_before);
			if (report_sent && !report_sent_seen) {
				report_sent_seen = true;
				report_sent_ticks = obs.guest_ticks;
			}
			const bool synced = obs.guest_readable &&
				obs.mouse_x == obs.raw_mouse_x && obs.mouse_y == obs.raw_mouse_y &&
				obs.mouse_x == obs.mtemp_x && obs.mouse_y == obs.mtemp_y;
			const bool moved = obs.guest_readable &&
				(obs.mouse_x != prev_mx || obs.mouse_y != prev_my);
			const uint32_t ticks_since_sent = report_sent_seen && obs.guest_readable
				? static_cast<uint32_t>(obs.guest_ticks - report_sent_ticks)
				: 0u;
			/* Wait until the report's effect is actually visible in Mouse [$0830]
			 * (and synchronized with RawMouse/MTemp), or 2 full guest VBL ticks
			 * elapsed after OHCI DMA without movement (sub-pixel absorption).
			 * Prevents sending report k+1 before Mac OS 9's USB IRQ processes report k. */
			if (report_sent_seen && synced && (moved || ticks_since_sent >= 2u)) {
				out_moved_x = obs.mouse_x - prev_mx;
				out_moved_y = obs.mouse_y - prev_my;
				return true;
			}
			if (t_now >= last_progress_ms &&
			    (t_now - last_progress_ms) >= static_cast<uint64_t>(plan.stall_timeout_ms)) {
				aborted = true;
				abort_status = "stalled";
				abort_reason = "linear_move_stall";
				return false;
			}
			ops.sleep_ms(ops.opaque, INPUT_GESTURE_POLL_SLICE_MS);
		}
	};

	auto step_rel_vector_to = [&](int32_t tx, int32_t ty, int32_t tol_px) -> bool {
		InputGestureGuestObs obs{};
		update_obs(obs);
		const int32_t seg_x0 = obs.mouse_x;
		const int32_t seg_y0 = obs.mouse_y;
		const double seg_vx = static_cast<double>(tx - seg_x0);
		const double seg_vy = static_cast<double>(ty - seg_y0);
		const double seg_len = std::sqrt(seg_vx * seg_vx + seg_vy * seg_vy);
		uint64_t last_progress_ms = ops.now_ms(ops.opaque);
		int stuck_no_move = 0;
		for (int iter = 0; iter < 512; ++iter) {
			update_obs(obs);
			const uint64_t now_ms = ops.now_ms(ops.opaque);
			if (input_gesture_detail::check_abort_reason(
			        obs, start_epoch, start_takeover, start_cancel_seq, start_ms, now_ms,
			        plan.wall_timeout_ms, abort_status, abort_reason)) {
				aborted = true;
				return false;
			}
			if (input_gesture_detail::cursor_agreed_at(obs, tx, ty, tol_px) &&
			    (!obs.usb_configured || !obs.usb_has_pending)) {
				return true;
			}
			const int32_t ex = tx - obs.mouse_x;
			const int32_t ey = ty - obs.mouse_y;
			if (ex == 0 && ey == 0) {
				if (now_ms >= last_progress_ms &&
				    (now_ms - last_progress_ms) >= static_cast<uint64_t>(plan.stall_timeout_ms)) {
					aborted = true;
					abort_status = "stalled";
					abort_reason = "linear_vbl_sync_stall";
					return false;
				}
				ops.sleep_ms(ops.opaque, INPUT_GESTURE_POLL_SLICE_MS);
				continue;
			}

			/* Line-projected lookahead capped at hypot <= 14 counts:
			 * stays strictly below Mac OS 9's velocity-acceleration knee even at
			 * 60 Hz idle cadence (gain <= 0.60, zero corner overshoot) while pulling
			 * any 1-px rounding drift straight back onto the exact segment line. */
			const double rem_dist = std::sqrt(static_cast<double>(ex) * static_cast<double>(ex) +
			                                  static_cast<double>(ey) * static_cast<double>(ey));
			int32_t dx = ex;
			int32_t dy = ey;
			if (rem_dist > 14.0) {
				int32_t aim_x = tx;
				int32_t aim_y = ty;
				if (seg_len > 1.0) {
					double proj = ((static_cast<double>(obs.mouse_x - seg_x0) * seg_vx) +
					               (static_cast<double>(obs.mouse_y - seg_y0) * seg_vy)) / seg_len;
					if (proj < 0.0) proj = 0.0;
					if (proj > seg_len) proj = seg_len;
					double next_proj = proj + 14.0;
					if (next_proj > seg_len) next_proj = seg_len;
					const double t = next_proj / seg_len;
					aim_x = seg_x0 + static_cast<int32_t>(std::lround(seg_vx * t));
					aim_y = seg_y0 + static_cast<int32_t>(std::lround(seg_vy * t));
				}
				const int32_t ax = aim_x - obs.mouse_x;
				const int32_t ay = aim_y - obs.mouse_y;
				const double adist = std::sqrt(static_cast<double>(ax) * static_cast<double>(ax) +
				                               static_cast<double>(ay) * static_cast<double>(ay));
				if (adist > 14.0) {
					const double scale = 14.0 / adist;
					dx = static_cast<int32_t>(std::lround(static_cast<double>(ax) * scale));
					dy = static_cast<int32_t>(std::lround(static_cast<double>(ay) * scale));
				} else if (ax != 0 || ay != 0) {
					dx = ax;
					dy = ay;
				} else {
					const double scale = 14.0 / rem_dist;
					dx = static_cast<int32_t>(std::lround(static_cast<double>(ex) * scale));
					dy = static_cast<int32_t>(std::lround(static_cast<double>(ey) * scale));
				}
				if (dx == 0 && ex != 0) dx = (ex > 0) ? 1 : -1;
				if (dy == 0 && ey != 0) dy = (ey > 0) ? 1 : -1;
			} else if (stuck_no_move > 0) {
				/* Sub-pixel mouse curve absorbed a tiny (1..2 count) delta: step inside
				 * Mac OS 9's flat 1-px plateau (2 counts diagonal, 3 counts cardinal). */
				const int32_t sx = (ex > 0) ? 1 : ((ex < 0) ? -1 : 0);
				const int32_t sy = (ey > 0) ? 1 : ((ey < 0) ? -1 : 0);
				if (sx != 0 && sy != 0) {
					dx = sx * 2;
					dy = sy * 2;
				} else {
					dx = sx * 3;
					dy = sy * 3;
				}
			}

			int32_t mx = 0, my = 0;
			if (!move_rel_one_report(dx, dy, mx, my, last_progress_ms))
				return false;
			if (mx == 0 && my == 0)
				stuck_no_move++;
			else
				stuck_no_move = 0;
		}
		update_obs(obs);
		if (input_gesture_detail::cursor_agreed_at(obs, tx, ty, tol_px))
			return true;
		if (!aborted) {
			aborted = true;
			abort_status = "stalled";
			abort_reason = "linear_convergence_failed";
		}
		return false;
	};

	for (size_t i = 0; i < plan.steps.size(); ++i) {
		const InputGestureStep &step = plan.steps[i];
		const bool button_changes = (step.buttons != held_buttons);
		const int32_t req_settle_ticks = button_changes ? plan.settle_ticks : 0;

		/* --- Phase 1: Move & converge (Mouse == RawMouse == MTemp + optional settle ticks) --- */
		InputGestureGuestObs obs{};
		update_obs(obs);
		if (input_gesture_detail::check_abort_reason(
		        obs, start_epoch, start_takeover, start_cancel_seq, start_ms, ops.now_ms(ops.opaque),
		        plan.wall_timeout_ms, abort_status, abort_reason)) {
			aborted = true;
			break;
		}

		if (in_rel_mode) {
			/* Deterministic guest-tick-paced proportional relative stepping through
			 * normal USB HID reports: 1 report per VBL tick, zero coalescing, zero overshoot. */
			if (obs.mouse_x != step.x || obs.mouse_y != step.y) {
				if (!step_rel_vector_to(step.x, step.y, plan.tolerance_px))
					break;
			}
			if (!aborted && req_settle_ticks > 0) {
				if (!wait_settle_ticks(req_settle_ticks))
					break;
			}
		} else {
			const bool enter_linear_now =
				(i == 0 && held_buttons == 0u &&
				 plan.path_mode == INPUT_GESTURE_PATH_LINEAR &&
				 plan.steps.size() > 1 && obs.usb_configured &&
				 ops.set_rel_mode && ops.move_rel);
			const int32_t abs_target_x = (enter_linear_now && step.buttons != 0u)
				? ((step.x > 0) ? (step.x - 1) : (step.x + 1))
				: step.x;
			const int32_t abs_target_y = (enter_linear_now && step.buttons != 0u)
				? ((step.y > 0) ? (step.y - 1) : (step.y + 1))
				: step.y;
			const int32_t abs_settle_ticks = (enter_linear_now && step.buttons != 0u)
				? 0
				: req_settle_ticks;
			const bool already_at_target =
				input_gesture_detail::cursor_agreed_at(obs, abs_target_x, abs_target_y, plan.tolerance_px) &&
				(!obs.usb_configured || !obs.usb_has_pending);
			if (!already_at_target) {
				ops.move_pointer(ops.opaque, abs_target_x, abs_target_y);
			}

			uint64_t last_progress_ms = ops.now_ms(ops.opaque);
			int32_t prev_mx = obs.mouse_x, prev_my = obs.mouse_y;
			int32_t prev_rx = obs.raw_mouse_x, prev_ry = obs.raw_mouse_y;
			uint64_t prev_rep = obs.usb_reports_sent;
			bool settled_armed = false;
			uint32_t settled_start_ticks = obs.guest_ticks;
			uint32_t last_ticks_seen = obs.guest_ticks;

			for (;;) {
				update_obs(obs);
				const uint64_t now_ms = ops.now_ms(ops.opaque);
				if (input_gesture_detail::check_abort_reason(
				        obs, start_epoch, start_takeover, start_cancel_seq, start_ms, now_ms,
				        plan.wall_timeout_ms, abort_status, abort_reason)) {
					aborted = true;
					break;
				}

				const bool moved = (obs.mouse_x != prev_mx || obs.mouse_y != prev_my ||
				                    obs.raw_mouse_x != prev_rx || obs.raw_mouse_y != prev_ry ||
				                    obs.usb_reports_sent != prev_rep);
				if (moved) {
					prev_mx = obs.mouse_x;
					prev_my = obs.mouse_y;
					prev_rx = obs.raw_mouse_x;
					prev_ry = obs.raw_mouse_y;
					prev_rep = obs.usb_reports_sent;
					last_progress_ms = now_ms;
				}
				if (obs.guest_readable && obs.guest_ticks != last_ticks_seen) {
					last_ticks_seen = obs.guest_ticks;
					if (settled_armed)
						last_progress_ms = now_ms;
				}

				const bool converged =
					input_gesture_detail::cursor_agreed_at(obs, abs_target_x, abs_target_y, plan.tolerance_px) &&
					(!obs.usb_configured || !obs.usb_has_pending);

				if (converged) {
					if (abs_settle_ticks <= 0) {
						break;
					}
					if (!settled_armed) {
						settled_armed = true;
						settled_start_ticks = obs.guest_ticks;
						last_progress_ms = now_ms;
					} else if (static_cast<uint32_t>(obs.guest_ticks - settled_start_ticks) >=
					           static_cast<uint32_t>(abs_settle_ticks)) {
						break;
					}
				} else {
					settled_armed = false;
				}

				if (now_ms >= last_progress_ms &&
				    (now_ms - last_progress_ms) >= static_cast<uint64_t>(plan.stall_timeout_ms)) {
					aborted = true;
					abort_status = "stalled";
					abort_reason = settled_armed ? "settle_tick_stall" : "move_stall";
					break;
				}
				ops.sleep_ms(ops.opaque, INPUT_GESTURE_POLL_SLICE_MS);
			}

			/* Switch to relative USB mode BEFORE the first button press (while
			 * held_buttons == 0, so HostMouseSetRelMode(true) never drops a held button),
			 * and align both axes cleanly onto the start coordinate. */
			if (!aborted && enter_linear_now) {
				ops.set_rel_mode(ops.opaque, true);
				in_rel_mode = true;
				if (step.buttons != 0u) {
					if (!step_rel_vector_to(step.x, abs_target_y, 0))
						break;
					if (!step_rel_vector_to(step.x, step.y, 0))
						break;
					if (!wait_settle_ticks(req_settle_ticks))
						break;
				}
			}
		}
		if (aborted)
			break;

		/* --- Phase 2: Button transition & guest confirmation --- */
		if (button_changes) {
			const bool is_final_release = (held_buttons != 0u && step.buttons == 0u);
			if (is_final_release)
				release_pending_confirm = true;
			const uint64_t release_start_ms = ops.now_ms(ops.opaque);
			uint64_t reports_before = 0;
			apply_button_mask(step.buttons, reports_before);
			if (is_final_release)
				release_reports_before = reports_before;

			const uint64_t btn_start_ms = ops.now_ms(ops.opaque);
			for (;;) {
				update_obs(obs);
				const uint64_t now_ms = ops.now_ms(ops.opaque);
				if (input_gesture_detail::check_abort_reason(
				        obs, start_epoch, start_takeover, start_cancel_seq, start_ms, now_ms,
				        plan.wall_timeout_ms, abort_status, abort_reason)) {
					aborted = true;
					break;
				}
				const bool usb_delivered = !obs.usb_configured ||
					(!obs.usb_has_pending && obs.usb_reports_sent > reports_before);
				const bool want_primary_down = (step.buttons & 1u) != 0;
				const bool mb_ok = !obs.mb_readable || (obs.mb_down == want_primary_down);
				if (usb_delivered && mb_ok) {
					if (is_final_release) {
						release_pending_confirm = false;
						res.release_latency_ms = static_cast<int64_t>(now_ms - release_start_ms);
						res.release_confirmed = true;
					}
					break;
				}
				if (now_ms >= btn_start_ms &&
				    (now_ms - btn_start_ms) >= static_cast<uint64_t>(plan.stall_timeout_ms)) {
					aborted = true;
					abort_status = "stalled";
					abort_reason = "button_stall";
					if (is_final_release) {
						release_pending_confirm = false;
						res.release_confirmed = false;
						res.unconfirmed_release = true;
					}
					break;
				}
				ops.sleep_ms(ops.opaque, INPUT_GESTURE_POLL_SLICE_MS);
			}
			if (aborted)
				break;
		}

		/* --- Phase 3: Guest-tick dwell (Ticks [$016A]) --- */
		if (step.dwell_ticks > 0) {
			update_obs(obs);
			const uint32_t dwell_start_ticks = obs.guest_ticks;
			uint32_t prev_ticks = dwell_start_ticks;
			uint64_t last_tick_ms = ops.now_ms(ops.opaque);

			for (;;) {
				update_obs(obs);
				const uint64_t now_ms = ops.now_ms(ops.opaque);
				if (input_gesture_detail::check_abort_reason(
				        obs, start_epoch, start_takeover, start_cancel_seq, start_ms, now_ms,
				        plan.wall_timeout_ms, abort_status, abort_reason)) {
					aborted = true;
					break;
				}
				if (obs.guest_readable && obs.guest_ticks != prev_ticks) {
					prev_ticks = obs.guest_ticks;
					last_tick_ms = now_ms;
				}
				if (obs.guest_readable &&
				    static_cast<uint32_t>(obs.guest_ticks - dwell_start_ticks) >=
				        static_cast<uint32_t>(step.dwell_ticks)) {
					break;
				}
				if (now_ms >= last_tick_ms &&
				    (now_ms - last_tick_ms) >= static_cast<uint64_t>(plan.stall_timeout_ms)) {
					aborted = true;
					abort_status = "stalled";
					abort_reason = "tick_stall";
					break;
				}
				ops.sleep_ms(ops.opaque, INPUT_GESTURE_POLL_SLICE_MS);
			}
			if (aborted)
				break;
		}

		res.steps_completed = static_cast<int32_t>(i + 1);
	}

	/* --- Safe release on abort (never inject into a new Restart generation!) --- */
	if (aborted && abort_reason != "restart" && (held_buttons != 0u || release_pending_confirm)) {
		const uint64_t rel_t0 = ops.now_ms(ops.opaque);
		bool did_release_here = false;
		uint64_t reports_before = release_reports_before;
		if (held_buttons != 0u) {
			apply_button_mask(0u, reports_before);
			did_release_here = true;
		}
		const bool need_new_report = did_release_here || release_pending_confirm;

		const uint64_t confirm_budget = static_cast<uint64_t>(
			plan.stall_timeout_ms < INPUT_GESTURE_RELEASE_CONFIRM_MS
				? plan.stall_timeout_ms
				: INPUT_GESTURE_RELEASE_CONFIRM_MS);
		bool confirmed = false;
		for (;;) {
			InputGestureGuestObs obs{};
			update_obs(obs);
			const uint64_t now_ms = ops.now_ms(ops.opaque);
			if (obs.session_epoch != start_epoch) {
				/* Restart cleared all guest input state cleanly. */
				confirmed = true;
				abort_status = "cancelled";
				abort_reason = "restart";
				break;
			}
			const bool usb_delivered = !obs.usb_configured ||
				(!obs.usb_has_pending && (!need_new_report || obs.usb_reports_sent > reports_before));
			const bool mb_up = !obs.mb_readable || !obs.mb_down;
			if (usb_delivered && mb_up) {
				confirmed = true;
				res.release_latency_ms = static_cast<int64_t>(now_ms - rel_t0);
				break;
			}
			if (now_ms >= rel_t0 && (now_ms - rel_t0) >= confirm_budget) {
				confirmed = false;
				break;
			}
			ops.sleep_ms(ops.opaque, INPUT_GESTURE_POLL_SLICE_MS);
		}
		release_pending_confirm = false;
		res.release_confirmed = confirmed;
		res.unconfirmed_release = !confirmed;
	} else if (aborted && abort_reason == "restart") {
		/* Restart wiped Gen-1 and started Gen-2 cleanly; zero buttons held, zero leaked input. */
		held_buttons = 0u;
		res.release_confirmed = true;
		res.unconfirmed_release = false;
	} else if (!aborted && ever_pressed && held_buttons == 0u) {
		/* Verify final observation confirms button up. */
		InputGestureGuestObs obs{};
		update_obs(obs);
		if ((obs.usb_configured && obs.usb_has_pending) || (obs.mb_readable && obs.mb_down)) {
			res.release_confirmed = false;
			res.unconfirmed_release = true;
		}
	}

	/* After a Restart the host owns this: VideoPlatformResetForRestart() applies the
	 * real capture state, and nothing here may reach the new boot. */
	if (in_rel_mode && abort_reason != "restart" && ops.set_rel_mode) {
		ops.set_rel_mode(ops.opaque, false);
		in_rel_mode = false;
	}

	InputGestureGuestObs final_obs = last_obs;
	(void)update_obs(final_obs);
	const uint64_t end_ms = ops.now_ms(ops.opaque);

	res.ok = !aborted && !res.unconfirmed_release;
	res.status = aborted ? abort_status : (res.unconfirmed_release ? "stalled" : "completed");
	res.reason = aborted ? abort_reason : (res.unconfirmed_release ? "unconfirmed_release" : "ok");
	res.end_ticks = final_obs.guest_ticks;
	res.elapsed_ticks = final_obs.guest_readable
		? static_cast<uint32_t>(final_obs.guest_ticks - res.start_ticks)
		: 0u;
	res.elapsed_ms = (end_ms >= start_ms) ? (end_ms - start_ms) : 0u;
	res.final_cursor_valid = final_obs.guest_readable;
	res.final_cursor_x = final_obs.mouse_x;
	res.final_cursor_y = final_obs.mouse_y;
	res.final_buttons_mask = held_buttons;
	res.guest_mbstate_readable = final_obs.mb_readable;
	res.guest_mbstate_down = final_obs.mb_down;
	res.usb_reports_delta = (final_obs.usb_reports_sent >= start_reports)
		? (final_obs.usb_reports_sent - start_reports)
		: 0u;
}

#endif /* INPUT_GESTURE_H */
