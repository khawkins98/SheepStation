/*
 * Clean-room closed-loop USB pointer convergence, button-edge synchronization,
 * and Phase 2 Guest Tools CursorDeviceMoveTo suppression.
 *
 * Behavioral/contract inspiration (Tier 2, zero code copied): Ptolemy v1.0-gold
 * (dadanobel/ptolemy, commit 0f2112f4686204bd01d5a381d0adaee706b013ab,
 * GPL-2.0-or-later):
 *   - src/devices.c & src/input.c: bounded button-edge queue holding transitions
 *     until guest Mouse matches edge target with <= 1 s stall timeout, empirical
 *     gain16 scaling, 27 ms poll-visibility wait, 34 ms idle-axis nudge, 1 ms
 *     step cadence, and 100 ms direct-placement motion suppression window.
 *   - guest/tools-classic/agent.c (agent_pointer, agent_init, L777-816): 60 Hz
 *     CursorDeviceMoveTo placement pausing relative USB deltas while active and
 *     bypassing when cursor hidden (CrsrState/CrsrCouple).
 * Implemented independently over SheepStation's UsbHidMouse / OHCI region lock
 * and OP_DEBUG_STR (0xfe67), leaving F5 relative capture, ADB fallback, and
 * NS_NATIVE_POINTER_TRACE semantics intact.
 */

#ifndef USB_POINTER_CONVERGENCE_H
#define USB_POINTER_CONVERGENCE_H

#include <limits.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

#define USB_PTR_EDGE_QUEUE_CAP   16
#define USB_PTR_STALL_TIMEOUT_NS UINT64_C(1000000000)
#define USB_PTR_POLL_WAIT_NS     UINT64_C(27000000)
#define USB_PTR_IDLE_NUDGE_NS    UINT64_C(34000000)
#define USB_PTR_STEP_CADENCE_NS  UINT64_C(1000000)
#define USB_PTR_GAIN16_MIN       16
#define USB_PTR_GAIN16_MAX       256
#define USB_PTR_GAIN16_INIT      16
#define USB_PTR_CDM_SUPPRESS_NS  UINT64_C(100000000)

struct UsbPtrButtonEdge {
	int target_x;
	int target_y;
	uint8_t buttons;
	uint64_t queued_ns;
};

struct UsbPtrConvergence {
	UsbPtrButtonEdge queue[USB_PTR_EDGE_QUEUE_CAP];
	uint8_t head;
	uint8_t count;
	uint8_t reported_buttons;

	bool stall_armed;
	uint64_t stall_start_ns;
	int64_t best_dist_sq;

	bool awaiting_guest_echo;
	bool has_last_step_sent;
	uint64_t last_step_sent_ns;

	bool has_last_guest;
	int last_guest_x;
	int last_guest_y;
	uint64_t last_guest_moved_ns;

	int last_asked_dx;
	int last_asked_dy;

	int gain16_x;
	int gain16_y;

	bool live_target_valid;
	int live_target_x;
	int live_target_y;

	uint64_t last_reports_sent;

	bool cdm_placed_valid;
	uint64_t cdm_placed_ns;
};

static inline uint64_t usb_ptr_conv_now_ns(void)
{
	struct timespec ts;
	if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
		return 0;
	return (uint64_t)ts.tv_sec * UINT64_C(1000000000) + (uint64_t)ts.tv_nsec;
}

static inline int usb_ptr_conv_clamp_gain16(int g)
{
	if (g <= 0)
		return USB_PTR_GAIN16_INIT;
	if (g < USB_PTR_GAIN16_MIN)
		return USB_PTR_GAIN16_MIN;
	if (g > USB_PTR_GAIN16_MAX)
		return USB_PTR_GAIN16_MAX;
	return g;
}

static inline int64_t usb_ptr_conv_dist_sq(int dx, int dy)
{
	return (int64_t)dx * (int64_t)dx + (int64_t)dy * (int64_t)dy;
}

static inline int usb_ptr_conv_axis_step(int err, bool near_both, int gain16,
                                         bool nudge_active, int nudge_extra)
{
	if (err == 0)
		return 0;
	const int abs_e = (err < 0) ? -err : err;
	const int sign = (err < 0) ? -1 : 1;
	if (near_both) {
		if (nudge_active) {
			int mag = abs_e + nudge_extra;
			if (mag > 64)
				mag = 64;
			return sign * mag;
		}
		int mag = abs_e;
		if (mag > 4)
			mag = 4;
		return sign * mag;
	}
	/* Keep minor axis quiet while major axis is > 8 px to prevent diagonal overshoot. */
	if (abs_e <= 8)
		return 0;
	const int g = usb_ptr_conv_clamp_gain16(gain16);
	int mag = (int)(((int64_t)abs_e * 16) / g);
	if (mag < 1)
		mag = 1;
	if (nudge_active)
		mag += nudge_extra;
	if (mag > 64)
		mag = 64;
	return sign * mag;
}

static inline void usb_ptr_conv_reset(UsbPtrConvergence *c, uint8_t initial_buttons = 0)
{
	if (!c)
		return;
	memset(c, 0, sizeof(*c));
	c->reported_buttons = (uint8_t)(initial_buttons & 7u);
	c->gain16_x = USB_PTR_GAIN16_INIT;
	c->gain16_y = USB_PTR_GAIN16_INIT;
}

static inline void usb_ptr_conv_enqueue_button(UsbPtrConvergence *c,
                                               int target_x, int target_y,
                                               uint8_t new_buttons,
                                               uint64_t now_ns)
{
	if (!c)
		return;
	const uint8_t masked = (uint8_t)(new_buttons & 7u);
	if (c->count >= USB_PTR_EDGE_QUEUE_CAP) {
		const uint8_t tail =
			(uint8_t)((c->head + c->count - 1) % USB_PTR_EDGE_QUEUE_CAP);
		c->queue[tail].target_x = target_x;
		c->queue[tail].target_y = target_y;
		c->queue[tail].buttons = masked;
		c->queue[tail].queued_ns = now_ns;
		return;
	}
	const uint8_t write_idx =
		(uint8_t)((c->head + c->count) % USB_PTR_EDGE_QUEUE_CAP);
	c->queue[write_idx].target_x = target_x;
	c->queue[write_idx].target_y = target_y;
	c->queue[write_idx].buttons = masked;
	c->queue[write_idx].queued_ns = now_ns;
	c->count++;
}

static inline void usb_ptr_conv_active_target(const UsbPtrConvergence *c,
                                              int live_target_x, int live_target_y,
                                              int *out_x, int *out_y)
{
	int tx = live_target_x;
	int ty = live_target_y;
	if (c && c->count > 0) {
		tx = c->queue[c->head].target_x;
		ty = c->queue[c->head].target_y;
	}
	if (out_x) *out_x = tx;
	if (out_y) *out_y = ty;
}

static inline void usb_ptr_conv_on_report_sent(UsbPtrConvergence *c,
                                                 int sent_dx, int sent_dy,
                                                 uint64_t now_ns)
{
	if (!c)
		return;
	c->has_last_step_sent = true;
	c->last_step_sent_ns = now_ns;
	c->awaiting_guest_echo = (sent_dx != 0 || sent_dy != 0);
	c->last_asked_dx = sent_dx;
	c->last_asked_dy = sent_dy;
}

static inline void usb_ptr_conv_note_cdm_placed(UsbPtrConvergence *c, uint64_t now_ns)
{
	if (!c)
		return;
	c->cdm_placed_valid = true;
	c->cdm_placed_ns = now_ns;
}

static inline void usb_ptr_conv_clear_cdm_placed(UsbPtrConvergence *c)
{
	if (!c)
		return;
	c->cdm_placed_valid = false;
	c->cdm_placed_ns = 0;
}

static inline bool usb_ptr_conv_cdm_window_active(const UsbPtrConvergence *c,
                                                  uint64_t now_ns)
{
	if (!c || !c->cdm_placed_valid)
		return false;
	if (now_ns < c->cdm_placed_ns)
		return false;
	return (now_ns - c->cdm_placed_ns) < USB_PTR_CDM_SUPPRESS_NS;
}

static inline bool usb_ptr_conv_guest_cursor_visible(uint32_t word_08d0,
                                                     uint32_t word_08cc)
{
	if (word_08d0 == 0xffffffffu || word_08cc == 0xffffffffu)
		return false;
	const int16_t crsr_state = (int16_t)(word_08d0 >> 16);
	const uint8_t crsr_couple = (uint8_t)(word_08cc & 0xffu);
	return crsr_state == 0 && crsr_couple == 0xffu;
}

static inline bool usb_ptr_conv_cdm_active(const UsbPtrConvergence *c,
                                           bool relative,
                                           bool cursor_visible,
                                           uint64_t now_ns)
{
	if (relative || !cursor_visible)
		return false;
	return usb_ptr_conv_cdm_window_active(c, now_ns);
}

static inline void usb_ptr_conv_step_ex(UsbPtrConvergence *c,
                                        bool guest_valid, int guest_x, int guest_y,
                                        int live_target_x, int live_target_y,
                                        bool cdm_active,
                                        uint64_t now_ns,
                                        int *out_dx, int *out_dy, bool *out_emit_motion,
                                        uint8_t *out_buttons, bool *out_emit_buttons,
                                        bool *out_keep_awake)
{
	int dx = 0;
	int dy = 0;
	bool emit_motion = false;
	uint8_t buttons = c ? c->reported_buttons : 0;
	bool emit_buttons = false;
	bool keep_awake = false;

	if (!c) {
		if (out_dx) *out_dx = 0;
		if (out_dy) *out_dy = 0;
		if (out_emit_motion) *out_emit_motion = false;
		if (out_buttons) *out_buttons = 0;
		if (out_emit_buttons) *out_emit_buttons = false;
		if (out_keep_awake) *out_keep_awake = false;
		return;
	}

	if (c->gain16_x <= 0) c->gain16_x = USB_PTR_GAIN16_INIT;
	if (c->gain16_y <= 0) c->gain16_y = USB_PTR_GAIN16_INIT;

	if (guest_valid) {
		if (!c->has_last_guest ||
		    guest_x != c->last_guest_x || guest_y != c->last_guest_y) {
			if (c->has_last_guest && c->awaiting_guest_echo) {
				const int moved_x = guest_x - c->last_guest_x;
				const int moved_y = guest_y - c->last_guest_y;
				const int abs_ax = (c->last_asked_dx < 0) ? -c->last_asked_dx : c->last_asked_dx;
				const int abs_ay = (c->last_asked_dy < 0) ? -c->last_asked_dy : c->last_asked_dy;
				if (abs_ax > 1 &&
				    ((c->last_asked_dx > 0 && moved_x > 0) ||
				     (c->last_asked_dx < 0 && moved_x < 0))) {
					const int measured_x = (int)(((int64_t)moved_x * 16) / c->last_asked_dx);
					c->gain16_x = usb_ptr_conv_clamp_gain16(measured_x);
				}
				if (abs_ay > 1 &&
				    ((c->last_asked_dy > 0 && moved_y > 0) ||
				     (c->last_asked_dy < 0 && moved_y < 0))) {
					const int measured_y = (int)(((int64_t)moved_y * 16) / c->last_asked_dy);
					c->gain16_y = usb_ptr_conv_clamp_gain16(measured_y);
				}
			}
			c->awaiting_guest_echo = false;
			c->last_guest_moved_ns = now_ns;
			c->last_guest_x = guest_x;
			c->last_guest_y = guest_y;
			c->has_last_guest = true;

			if (c->count > 0) {
				const UsbPtrButtonEdge &head_edge = c->queue[c->head];
				const int64_t d2 = usb_ptr_conv_dist_sq(
					head_edge.target_x - guest_x, head_edge.target_y - guest_y);
				if (!c->stall_armed || d2 < c->best_dist_sq) {
					c->best_dist_sq = d2;
					c->stall_start_ns = now_ns;
					c->stall_armed = true;
				}
			}
		}
	}

	if (c->count > 0) {
		const UsbPtrButtonEdge &head_edge = c->queue[c->head];
		bool pop_head = false;
		if (!guest_valid) {
			if (now_ns >= head_edge.queued_ns &&
			    (now_ns - head_edge.queued_ns) >= USB_PTR_STALL_TIMEOUT_NS) {
				pop_head = true;
			}
		} else {
			const int64_t d2 = usb_ptr_conv_dist_sq(
				head_edge.target_x - guest_x, head_edge.target_y - guest_y);
			if (!c->stall_armed) {
				c->best_dist_sq = d2;
				c->stall_start_ns = now_ns;
				c->stall_armed = true;
			}
			const bool matched = (guest_x == head_edge.target_x &&
			                      guest_y == head_edge.target_y);
			const bool stalled = (now_ns >= c->stall_start_ns &&
			                      (now_ns - c->stall_start_ns) >= USB_PTR_STALL_TIMEOUT_NS);
			if (matched || stalled)
				pop_head = true;
		}
		if (pop_head) {
			buttons = head_edge.buttons;
			emit_buttons = true;
			c->reported_buttons = buttons;
			c->head = (uint8_t)((c->head + 1) % USB_PTR_EDGE_QUEUE_CAP);
			c->count--;
			c->stall_armed = false;
			c->best_dist_sq = 0;
			if (c->count > 0 && guest_valid) {
				const UsbPtrButtonEdge &next_edge = c->queue[c->head];
				c->best_dist_sq = usb_ptr_conv_dist_sq(
					next_edge.target_x - guest_x, next_edge.target_y - guest_y);
				c->stall_start_ns = now_ns;
				c->stall_armed = true;
			}
		}
	}

	if (cdm_active) {
		/* Phase 2 Guest Tools CursorDeviceMoveTo owns pointer positioning while
		 * active; suppress relative USB HID deltas and only hold keep_awake
		 * while queued WA-1 button edges await RawMouse target arrival. */
		c->awaiting_guest_echo = false;
		if (c->count > 0)
			keep_awake = true;
	} else {
		if (c->count > 0 || c->awaiting_guest_echo)
			keep_awake = true;

		if (guest_valid) {
			int tx = live_target_x;
			int ty = live_target_y;
			usb_ptr_conv_active_target(c, live_target_x, live_target_y, &tx, &ty);
			const int ex = tx - guest_x;
			const int ey = ty - guest_y;
			if (ex != 0 || ey != 0) {
				keep_awake = true;
				/* Never mix a newly popped button edge with motion in the same step/report. */
				if (!emit_buttons) {
					bool cadence_ok = true;
					if (c->awaiting_guest_echo && c->has_last_step_sent) {
						if (now_ns < c->last_step_sent_ns ||
						    (now_ns - c->last_step_sent_ns) < USB_PTR_POLL_WAIT_NS) {
							cadence_ok = false;
						}
					} else if (!c->awaiting_guest_echo && c->has_last_step_sent) {
						if (now_ns < c->last_step_sent_ns ||
						    (now_ns - c->last_step_sent_ns) < USB_PTR_STEP_CADENCE_NS) {
							cadence_ok = false;
						}
					}
					if (cadence_ok) {
						const int abs_ex = (ex < 0) ? -ex : ex;
						const int abs_ey = (ey < 0) ? -ey : ey;
						const bool near_both = (abs_ex <= 8 && abs_ey <= 8);
						bool nudge_active = false;
						int nudge_extra = 0;
						if (c->has_last_guest && now_ns >= c->last_guest_moved_ns &&
						    (now_ns - c->last_guest_moved_ns) >= USB_PTR_IDLE_NUDGE_NS) {
							nudge_active = true;
							nudge_extra = (int)((now_ns - c->last_guest_moved_ns) / USB_PTR_IDLE_NUDGE_NS);
							if (nudge_extra > 7)
								nudge_extra = 7;
						}
						dx = usb_ptr_conv_axis_step(ex, near_both, c->gain16_x, nudge_active, nudge_extra);
						dy = usb_ptr_conv_axis_step(ey, near_both, c->gain16_y, nudge_active, nudge_extra);
						emit_motion = (dx != 0 || dy != 0);
					}
				}
			}
		}
	}

	if (out_dx) *out_dx = dx;
	if (out_dy) *out_dy = dy;
	if (out_emit_motion) *out_emit_motion = emit_motion;
	if (out_buttons) *out_buttons = buttons;
	if (out_emit_buttons) *out_emit_buttons = emit_buttons;
	if (out_keep_awake) *out_keep_awake = keep_awake;
}

static inline void usb_ptr_conv_step(UsbPtrConvergence *c,
                                     bool guest_valid, int guest_x, int guest_y,
                                     int live_target_x, int live_target_y,
                                     uint64_t now_ns,
                                     int *out_dx, int *out_dy, bool *out_emit_motion,
                                     uint8_t *out_buttons, bool *out_emit_buttons,
                                     bool *out_keep_awake)
{
	usb_ptr_conv_step_ex(c, guest_valid, guest_x, guest_y,
	                     live_target_x, live_target_y, false, now_ns,
	                     out_dx, out_dy, out_emit_motion,
	                     out_buttons, out_emit_buttons, out_keep_awake);
}

#endif /* USB_POINTER_CONVERGENCE_H */
