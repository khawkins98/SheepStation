/*
 * test_usb_pointer_convergence.cpp - Unit tests for closed-loop USB pointer
 * convergence and bounded button-edge synchronization.
 */
#include "../../include/usb_pointer_convergence.h"
#include "../../include/usb_hid_mouse.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static int n_pass = 0;
#define CHECK(cond) do { assert(cond); n_pass++; } while (0)

static const uint64_t MS = UINT64_C(1000000);

static void test_zero_init_is_valid_reset_state(void)
{
	UsbPtrConvergence c;
	memset(&c, 0, sizeof(c));

	int tx = 0, ty = 0;
	usb_ptr_conv_active_target(&c, 120, 240, &tx, &ty);
	CHECK(tx == 120 && ty == 240);

	int dx = 0, dy = 0;
	uint8_t buttons = 99;
	bool emit_motion = false, emit_buttons = true, keep_awake = false;
	usb_ptr_conv_step(&c, true, 100, 240, 105, 240, 100 * MS,
	                  &dx, &dy, &emit_motion,
	                  &buttons, &emit_buttons, &keep_awake);
	CHECK(emit_motion);
	CHECK(dx == 4 && dy == 0);
	CHECK(!emit_buttons);
	CHECK(keep_awake);
}

static void test_trial_j_button_held_until_cursor_reaches_target(void)
{
	UsbPtrConvergence c;
	usb_ptr_conv_reset(&c, 0);

	/* Guest is at (100, 100); user clicks Down at (200, 150). */
	usb_ptr_conv_enqueue_button(&c, 200, 150, 1, 10 * MS);
	CHECK(c.count == 1);

	int dx = 0, dy = 0;
	uint8_t btn = 0;
	bool emit_motion = false, emit_buttons = false, keep_awake = false;

	/* Before guest arrives at (200, 150), Down MUST NOT be emitted. */
	usb_ptr_conv_step(&c, true, 100, 100, 200, 150, 11 * MS,
	                  &dx, &dy, &emit_motion, &btn, &emit_buttons, &keep_awake);
	CHECK(!emit_buttons);
	CHECK(emit_motion && dx > 0 && dy > 0);
	CHECK(keep_awake);
	CHECK(c.count == 1);

	/* Simulate report sent and guest almost arriving at (199, 150). */
	usb_ptr_conv_on_report_sent(&c, dx, dy, 12 * MS);
	usb_ptr_conv_step(&c, true, 199, 150, 200, 150, 20 * MS,
	                  &dx, &dy, &emit_motion, &btn, &emit_buttons, &keep_awake);
	CHECK(!emit_buttons);
	CHECK(emit_motion && dx == 1 && dy == 0);
	CHECK(keep_awake);
	CHECK(c.count == 1);

	/* Guest arrives at exact target (200, 150): Down pops now! */
	usb_ptr_conv_on_report_sent(&c, dx, dy, 21 * MS);
	usb_ptr_conv_step(&c, true, 200, 150, 200, 150, 30 * MS,
	                  &dx, &dy, &emit_motion, &btn, &emit_buttons, &keep_awake);
	CHECK(emit_buttons);
	CHECK(btn == 1);
	CHECK(!emit_motion);
	CHECK(c.count == 0);
	CHECK(c.reported_buttons == 1);
	CHECK(!keep_awake);
}

static void test_trial_j_stationary_5px_residual_nudge_to_zero(void)
{
	UsbPtrConvergence c;
	usb_ptr_conv_reset(&c, 0);

	/* Guest is at (105, 100), target is (100, 100): -5 px stationary residual. */
	int gx = 105, gy = 100;
	int dx = 0, dy = 0;
	uint8_t btn = 0;
	bool emit_motion = false, emit_buttons = false, keep_awake = false;

	/* Initial step at t = 100 ms: base near-target step is clamp(-5, -4, 4) = -4. */
	usb_ptr_conv_step(&c, true, gx, gy, 100, 100, 100 * MS,
	                  &dx, &dy, &emit_motion, &btn, &emit_buttons, &keep_awake);
	CHECK(emit_motion && dx == -4 && dy == 0 && keep_awake);
	usb_ptr_conv_on_report_sent(&c, dx, dy, 100 * MS);

	/* Within 27 ms poll-visibility wait (t = 115 ms), no duplicate step is emitted. */
	usb_ptr_conv_step(&c, true, gx, gy, 100, 100, 115 * MS,
	                  &dx, &dy, &emit_motion, &btn, &emit_buttons, &keep_awake);
	CHECK(!emit_motion && keep_awake);

	/* At t = 127 ms (27 ms elapsed, < 34 ms since last_guest_moved), step is -4. */
	usb_ptr_conv_step(&c, true, gx, gy, 100, 100, 127 * MS,
	                  &dx, &dy, &emit_motion, &btn, &emit_buttons, &keep_awake);
	CHECK(emit_motion && dx == -4 && dy == 0 && keep_awake);
	usb_ptr_conv_on_report_sent(&c, dx, dy, 127 * MS);

	/* At t = 154 ms (27 ms after second report, and 54 ms >= 34 ms idle): nudge!
	 * extra = min(7, 54 / 34) = 1 -> -(5 + 1) = -6! */
	usb_ptr_conv_step(&c, true, gx, gy, 100, 100, 154 * MS,
	                  &dx, &dy, &emit_motion, &btn, &emit_buttons, &keep_awake);
	CHECK(emit_motion && dx == -6 && dy == 0 && keep_awake);
	usb_ptr_conv_on_report_sent(&c, dx, dy, 154 * MS);

	/* Suppose still rounded to 0 until t = 181 ms (81 ms / 34 ms = 2 -> -7). */
	usb_ptr_conv_step(&c, true, gx, gy, 100, 100, 181 * MS,
	                  &dx, &dy, &emit_motion, &btn, &emit_buttons, &keep_awake);
	CHECK(emit_motion && dx == -7 && dy == 0 && keep_awake);

	/* Guest finally moves to (101, 100) (ex = -1). No +-1 px deadband! */
	gx = 101;
	usb_ptr_conv_step(&c, true, gx, gy, 100, 100, 185 * MS,
	                  &dx, &dy, &emit_motion, &btn, &emit_buttons, &keep_awake);
	CHECK(emit_motion && dx == -1 && dy == 0 && keep_awake);

	/* Guest reaches (100, 100): 0 px error, convergence complete. */
	gx = 100;
	usb_ptr_conv_step(&c, true, gx, gy, 100, 100, 190 * MS,
	                  &dx, &dy, &emit_motion, &btn, &emit_buttons, &keep_awake);
	CHECK(!emit_motion && dx == 0 && dy == 0 && !keep_awake);
}

static void test_trials_m_p_drag_sequence_commits_down_held_motion_then_up(void)
{
	UsbHidMouse m;
	usb_hid_mouse_reset(&m);
	m.configured = 1;

	/* Scenario 1: Guest at (50, 50); host queues Down(100, 100), Move(289, 199), Up(289, 199). */
	int gx = 50, gy = 50;
	int live_x = 100, live_y = 100;
	uint64_t t = 10 * MS;

	usb_ptr_conv_enqueue_button(&m.conv, 100, 100, 1, t);
	live_x = 289; live_y = 199;
	usb_ptr_conv_enqueue_button(&m.conv, 289, 199, 0, t + 1 * MS);

	bool saw_down_at_start = false;
	bool saw_held_motion_toward_end = false;
	bool saw_up_at_end = false;
	int down_gx = -1, down_gy = -1;
	int up_gx = -1, up_gy = -1;

	for (int iter = 0; iter < 100; iter++) {
		t += 10 * MS;
		int tx = 0, ty = 0;
		usb_ptr_conv_active_target(&m.conv, live_x, live_y, &tx, &ty);
		if (!saw_down_at_start)
			CHECK(tx == 100 && ty == 100);

		int dx = 0, dy = 0;
		uint8_t btn = 0;
		bool emit_motion = false, emit_buttons = false, keep_awake = false;
		usb_ptr_conv_step(&m.conv, true, gx, gy, live_x, live_y, t,
		                  &dx, &dy, &emit_motion, &btn, &emit_buttons, &keep_awake);
		if (emit_buttons)
			usb_hid_mouse_buttons(&m, btn);
		if (emit_motion)
			usb_hid_mouse_replace_motion(&m, dx, dy);

		uint8_t rep[UHM_REPORT_LEN] = {};
		if (usb_hid_mouse_report(&m, rep, sizeof(rep)) == UHM_REPORT_LEN) {
			const int8_t rdx = (int8_t)rep[1];
			const int8_t rdy = (int8_t)rep[2];
			usb_ptr_conv_on_report_sent(&m.conv, rdx, rdy, t);
			usb_hid_mouse_replace_motion(&m, 0, 0);

			if (rep[0] == 1 && !saw_down_at_start) {
				CHECK(rdx == 0 && rdy == 0);
				saw_down_at_start = true;
				down_gx = gx;
				down_gy = gy;
			}
			if (rep[0] == 1 && (rdx != 0 || rdy != 0))
				saw_held_motion_toward_end = true;
			if (saw_down_at_start && rep[0] == 0 && !saw_up_at_end) {
				saw_up_at_end = true;
				up_gx = gx;
				up_gy = gy;
			}

			/* Simulate 1:1 guest cursor response to the USB delta. */
			gx += rdx;
			gy += rdy;
		}
		if (saw_up_at_end && m.conv.count == 0 && !usb_hid_mouse_has_pending(&m))
			break;
	}

	CHECK(saw_down_at_start && down_gx == 100 && down_gy == 100);
	CHECK(saw_held_motion_toward_end);
	CHECK(saw_up_at_end && up_gx == 289 && up_gy == 199);
	CHECK(m.conv.count == 0 && !usb_hid_mouse_has_pending(&m));

	/* Scenario 2: Guest is ALREADY at (100, 100) when Down(100,100) & Up(200,150) arrive. */
	usb_ptr_conv_reset(&m.conv, 0);
	usb_hid_mouse_reset(&m);
	m.configured = 1;
	gx = 100; gy = 100;
	t = 100 * MS;
	usb_ptr_conv_enqueue_button(&m.conv, 100, 100, 1, t);
	usb_ptr_conv_enqueue_button(&m.conv, 200, 150, 0, t + 1 * MS);

	int dx = 0, dy = 0;
	uint8_t btn = 0;
	bool emit_motion = false, emit_buttons = false, keep_awake = false;
	usb_ptr_conv_step(&m.conv, true, gx, gy, 200, 150, t + 2 * MS,
	                  &dx, &dy, &emit_motion, &btn, &emit_buttons, &keep_awake);
	CHECK(emit_buttons && btn == 1);
	CHECK(m.conv.count == 1); /* Up stays queued at (200, 150) */
	CHECK(!emit_motion && dx == 0 && dy == 0);
	CHECK(keep_awake);

	/* Next step after button-only report is sent emits held-button motion. */
	usb_ptr_conv_on_report_sent(&m.conv, 0, 0, t + 2 * MS);
	usb_ptr_conv_step(&m.conv, true, gx, gy, 200, 150, t + 3 * MS,
	                  &dx, &dy, &emit_motion, &btn, &emit_buttons, &keep_awake);
	CHECK(!emit_buttons);
	CHECK(emit_motion && dx > 0 && dy > 0);
	CHECK(keep_awake);

	/* Scenario 3: 1 ms frame cadence with 10 ms OHCI polls (must not mix pending
	 * button transition in button_queue with newly staged motion). */
	usb_hid_mouse_reset(&m);
	m.configured = 1;
	gx = 50; gy = 50;
	live_x = 100; live_y = 100;
	t = 200 * MS;
	usb_ptr_conv_enqueue_button(&m.conv, 100, 100, 1, t);
	live_x = 289; live_y = 199;
	usb_ptr_conv_enqueue_button(&m.conv, 289, 199, 0, t + 1 * MS);

	saw_down_at_start = false;
	saw_held_motion_toward_end = false;
	saw_up_at_end = false;
	down_gx = down_gy = up_gx = up_gy = -1;

	for (int tick = 0; tick < 500; tick++) {
		t += 1 * MS;
		int step_dx = 0, step_dy = 0;
		uint8_t step_btn = 0;
		bool step_motion = false, step_buttons = false, step_awake = false;
		usb_ptr_conv_step(&m.conv, true, gx, gy, live_x, live_y, t,
		                  &step_dx, &step_dy, &step_motion,
		                  &step_btn, &step_buttons, &step_awake);
		if (step_buttons)
			usb_hid_mouse_buttons(&m, step_btn);
		const bool btn_pending =
			mouse_button_queue_pending(&m.button_queue, m.last_buttons);
		if (step_motion && !step_buttons && !btn_pending) {
			usb_hid_mouse_replace_motion(&m, step_dx, step_dy);
		} else if (m.dx != 0 || m.dy != 0) {
			usb_hid_mouse_replace_motion(&m, 0, 0);
		}

		if ((tick % 10) == 9) {
			uint8_t rep[UHM_REPORT_LEN] = {};
			if (usb_hid_mouse_report(&m, rep, sizeof(rep)) == UHM_REPORT_LEN) {
				const int8_t rdx = (int8_t)rep[1];
				const int8_t rdy = (int8_t)rep[2];
				usb_ptr_conv_on_report_sent(&m.conv, rdx, rdy, t);
				usb_hid_mouse_replace_motion(&m, 0, 0);

				if (rep[0] == 1 && !saw_down_at_start) {
					CHECK(rdx == 0 && rdy == 0);
					saw_down_at_start = true;
					down_gx = gx;
					down_gy = gy;
				}
				if (rep[0] == 1 && (rdx != 0 || rdy != 0))
					saw_held_motion_toward_end = true;
				if (saw_down_at_start && rep[0] == 0 && !saw_up_at_end) {
					CHECK(rdx == 0 && rdy == 0);
					saw_up_at_end = true;
					up_gx = gx;
					up_gy = gy;
				}
				gx += rdx;
				gy += rdy;
			}
		}
		if (saw_up_at_end && m.conv.count == 0 && !usb_hid_mouse_has_pending(&m))
			break;
	}
	CHECK(saw_down_at_start && down_gx == 100 && down_gy == 100);
	CHECK(saw_held_motion_toward_end);
	CHECK(saw_up_at_end && up_gx == 289 && up_gy == 199);
	CHECK(m.conv.count == 0 && !usb_hid_mouse_has_pending(&m));
}

static void test_stall_timeout_releases_stuck_click_and_resets_on_progress(void)
{
	UsbPtrConvergence c;
	usb_ptr_conv_reset(&c, 0);

	usb_ptr_conv_enqueue_button(&c, 500, 500, 1, 0);

	int dx = 0, dy = 0;
	uint8_t btn = 0;
	bool emit_motion = false, emit_buttons = false, keep_awake = false;

	/* Arm stall timer at t = 0 with guest at (0, 0). */
	usb_ptr_conv_step(&c, true, 0, 0, 500, 500, 0,
	                  &dx, &dy, &emit_motion, &btn, &emit_buttons, &keep_awake);
	CHECK(!emit_buttons && keep_awake);

	/* At t = 500 ms, guest makes progress to (100, 100): stall timer resets! */
	usb_ptr_conv_step(&c, true, 100, 100, 500, 500, 500 * MS,
	                  &dx, &dy, &emit_motion, &btn, &emit_buttons, &keep_awake);
	CHECK(!emit_buttons);

	/* At t = 1000 ms (only 500 ms since progress), must NOT time out yet. */
	usb_ptr_conv_step(&c, true, 100, 100, 500, 500, 1000 * MS,
	                  &dx, &dy, &emit_motion, &btn, &emit_buttons, &keep_awake);
	CHECK(!emit_buttons && c.count == 1);

	/* At t = 1500 ms (1000 ms stationary since progress), stall timeout pops edge. */
	usb_ptr_conv_step(&c, true, 100, 100, 500, 500, 1500 * MS,
	                  &dx, &dy, &emit_motion, &btn, &emit_buttons, &keep_awake);
	CHECK(emit_buttons && btn == 1 && c.count == 0);

	/* Unobservable guest (!guest_valid) also releases after 1 s since queued_ns. */
	usb_ptr_conv_reset(&c, 0);
	usb_ptr_conv_enqueue_button(&c, 300, 300, 1, 2000 * MS);
	usb_ptr_conv_step(&c, false, 0, 0, 300, 300, 2500 * MS,
	                  &dx, &dy, &emit_motion, &btn, &emit_buttons, &keep_awake);
	CHECK(!emit_buttons && keep_awake && c.count == 1);
	usb_ptr_conv_step(&c, false, 0, 0, 300, 300, 3000 * MS,
	                  &dx, &dy, &emit_motion, &btn, &emit_buttons, &keep_awake);
	CHECK(emit_buttons && btn == 1 && c.count == 0);
}

static void test_queue_overflow_preserves_prefix_and_final_state(void)
{
	UsbPtrConvergence c;
	usb_ptr_conv_reset(&c, 0);

	for (int i = 0; i < USB_PTR_EDGE_QUEUE_CAP + 4; i++) {
		const uint8_t b = (uint8_t)((i & 1) ? 0 : 1);
		usb_ptr_conv_enqueue_button(&c, 100 + i, 200 + i, b, (uint64_t)i * MS);
	}
	CHECK(c.count == USB_PTR_EDGE_QUEUE_CAP);

	/* Tail must reflect the final authoritative state and coordinates. */
	usb_ptr_conv_enqueue_button(&c, 777, 888, 0, 50 * MS);
	CHECK(c.count == USB_PTR_EDGE_QUEUE_CAP);
	const uint8_t tail_idx =
		(uint8_t)((c.head + c.count - 1) % USB_PTR_EDGE_QUEUE_CAP);
	CHECK(c.queue[tail_idx].target_x == 777);
	CHECK(c.queue[tail_idx].target_y == 888);
	CHECK(c.queue[tail_idx].buttons == 0);

	/* Head must still be the first queued edge (100, 200, 1). */
	int tx = 0, ty = 0;
	usb_ptr_conv_active_target(&c, 999, 999, &tx, &ty);
	CHECK(tx == 100 && ty == 200);
	CHECK(c.queue[c.head].buttons == 1);
}

static void test_empirical_gain16_scaling_and_axis_isolation(void)
{
	UsbPtrConvergence c;
	usb_ptr_conv_reset(&c, 0);

	int dx = 0, dy = 0;
	uint8_t btn = 0;
	bool emit_motion = false, emit_buttons = false, keep_awake = false;

	/* Far target on X (ex = 100), near on Y (ey = 5): Y must be zeroed to avoid diagonal overshoot. */
	usb_ptr_conv_step(&c, true, 100, 100, 200, 105, 10 * MS,
	                  &dx, &dy, &emit_motion, &btn, &emit_buttons, &keep_awake);
	CHECK(emit_motion);
	CHECK(dx == 64 && dy == 0);

	/* Report asked dx = 20; guest moved by 40 -> empirical gain16_x = 32 (2.0x). */
	usb_ptr_conv_on_report_sent(&c, 20, 0, 20 * MS);
	usb_ptr_conv_step(&c, true, 140, 100, 204, 100, 30 * MS,
	                  &dx, &dy, &emit_motion, &btn, &emit_buttons, &keep_awake);
	CHECK(c.gain16_x == 32);
	/* Remaining ex = 64; scaled by 16/32 = 32. */
	CHECK(emit_motion && dx == 32 && dy == 0);
}

static void test_reset_and_ohci_quiet_mode_return(void)
{
	UsbHidMouse m;
	usb_hid_mouse_reset(&m);
	m.configured = 1;
	usb_ptr_conv_enqueue_button(&m.conv, 100, 100, 1, 10 * MS);
	CHECK(m.conv.count == 1);

	/* OHCI reset / F5 relative toggle resets queue cleanly. */
	usb_hid_mouse_reset(&m);
	CHECK(m.conv.count == 0);
	CHECK(m.conv.reported_buttons == 0);
	CHECK(!usb_hid_mouse_has_pending(&m));

	int dx = 0, dy = 0;
	uint8_t btn = 0;
	bool emit_motion = false, emit_buttons = false, keep_awake = false;
	usb_ptr_conv_step(&m.conv, true, 100, 100, 100, 100, 20 * MS,
	                  &dx, &dy, &emit_motion, &btn, &emit_buttons, &keep_awake);
	CHECK(!emit_motion && !emit_buttons && !keep_awake);
	CHECK(!usb_hid_mouse_has_pending(&m));
}

static void test_cdm_100ms_suppression_and_expiry_fallback_to_wa1(void)
{
	UsbPtrConvergence c;
	usb_ptr_conv_reset(&c, 0);

	CHECK(!usb_ptr_conv_cdm_active(&c, false, true, 100 * MS));

	usb_ptr_conv_note_cdm_placed(&c, 100 * MS);
	CHECK(usb_ptr_conv_cdm_active(&c, false, true, 100 * MS));
	CHECK(usb_ptr_conv_cdm_active(&c, false, true, 199 * MS));

	int dx = 0, dy = 0;
	uint8_t btn = 0;
	bool emit_motion = false, emit_buttons = false, keep_awake = false;

	/* Within 100 ms suppression window, relative USB motion MUST be suppressed. */
	usb_ptr_conv_step_ex(&c, true, 100, 100, 250, 200,
	                     usb_ptr_conv_cdm_active(&c, false, true, 150 * MS),
	                     150 * MS,
	                     &dx, &dy, &emit_motion, &btn, &emit_buttons, &keep_awake);
	CHECK(!emit_motion && dx == 0 && dy == 0);
	CHECK(!emit_buttons && !keep_awake);

	/* At exact 100 ms boundary (200 ms - 100 ms == 100 ms), suppression expires
	 * and falls back seamlessly to WA-1 relative convergence. */
	const bool active_at_expiry = usb_ptr_conv_cdm_active(&c, false, true, 200 * MS);
	CHECK(!active_at_expiry);
	usb_ptr_conv_step_ex(&c, true, 100, 100, 250, 200,
	                     active_at_expiry,
	                     200 * MS,
	                     &dx, &dy, &emit_motion, &btn, &emit_buttons, &keep_awake);
	CHECK(emit_motion && dx > 0 && dy > 0);
	CHECK(!emit_buttons && keep_awake);
}

static void test_cdm_hidden_cursor_and_relative_bypass(void)
{
	/* CrsrState (0x8d0 high 16) == 0 && CrsrCouple (0x8cf low 8) == 0xff. */
	CHECK(usb_ptr_conv_guest_cursor_visible(0x00000000u, 0x000000ffu));
	CHECK(usb_ptr_conv_guest_cursor_visible(0x0000ff00u, 0x010001ffu));
	CHECK(!usb_ptr_conv_guest_cursor_visible(0xffff0000u, 0x000000ffu)); /* CrsrState = -1 */
	CHECK(!usb_ptr_conv_guest_cursor_visible(0x00010000u, 0x000000ffu)); /* CrsrState = 1 */
	CHECK(!usb_ptr_conv_guest_cursor_visible(0x00000000u, 0x00000000u)); /* CrsrCouple = 0 */
	CHECK(!usb_ptr_conv_guest_cursor_visible(0xffffffffu, 0x000000ffu)); /* sentinel */
	CHECK(!usb_ptr_conv_guest_cursor_visible(0x00000000u, 0xffffffffu)); /* sentinel */

	UsbPtrConvergence c;
	usb_ptr_conv_reset(&c, 0);
	usb_ptr_conv_note_cdm_placed(&c, 50 * MS);

	/* Hidden cursor or relative capture bypasses CDM suppression immediately. */
	CHECK(usb_ptr_conv_cdm_active(&c, false, true, 80 * MS));
	CHECK(!usb_ptr_conv_cdm_active(&c, false, false, 80 * MS));
	CHECK(!usb_ptr_conv_cdm_active(&c, true, true, 80 * MS));

	usb_ptr_conv_clear_cdm_placed(&c);
	CHECK(!usb_ptr_conv_cdm_active(&c, false, true, 80 * MS));
}

static void test_cdm_active_still_gates_wa1_button_edges(void)
{
	UsbPtrConvergence c;
	usb_ptr_conv_reset(&c, 0);
	usb_ptr_conv_note_cdm_placed(&c, 100 * MS);

	/* Guest starts at (100, 100); host clicks Down at (200, 150) then Up at (300, 250). */
	usb_ptr_conv_enqueue_button(&c, 200, 150, 1, 101 * MS);
	usb_ptr_conv_enqueue_button(&c, 300, 250, 0, 102 * MS);

	int tx = 0, ty = 0;
	usb_ptr_conv_active_target(&c, 300, 250, &tx, &ty);
	CHECK(tx == 200 && ty == 150);

	int dx = 0, dy = 0;
	uint8_t btn = 0;
	bool emit_motion = false, emit_buttons = false, keep_awake = false;

	/* Before CursorDeviceMoveTo places cursor at (200, 150): Down held, motion suppressed,
	 * keep_awake stays true so OHCI detects RawMouse convergence at 1 ms cadence. */
	usb_ptr_conv_step_ex(&c, true, 100, 100, 300, 250, true, 105 * MS,
	                     &dx, &dy, &emit_motion, &btn, &emit_buttons, &keep_awake);
	CHECK(!emit_buttons && !emit_motion && dx == 0 && dy == 0);
	CHECK(keep_awake && c.count == 2);

	/* CursorDeviceMoveTo places cursor at (200, 150): Down pops! */
	usb_ptr_conv_step_ex(&c, true, 200, 150, 300, 250, true, 117 * MS,
	                     &dx, &dy, &emit_motion, &btn, &emit_buttons, &keep_awake);
	CHECK(emit_buttons && btn == 1);
	CHECK(!emit_motion && dx == 0 && dy == 0);
	CHECK(keep_awake && c.count == 1);

	usb_ptr_conv_active_target(&c, 300, 250, &tx, &ty);
	CHECK(tx == 300 && ty == 250);

	/* CursorDeviceMoveTo places cursor at (300, 250): Up pops! */
	usb_ptr_conv_step_ex(&c, true, 300, 250, 300, 250, true, 134 * MS,
	                     &dx, &dy, &emit_motion, &btn, &emit_buttons, &keep_awake);
	CHECK(emit_buttons && btn == 0);
	CHECK(!emit_motion && dx == 0 && dy == 0);
	CHECK(!keep_awake && c.count == 0);

	/* Stall timeout (1 s) still releases a stuck edge even while CDM is active. */
	usb_ptr_conv_enqueue_button(&c, 400, 400, 1, 200 * MS);
	usb_ptr_conv_step_ex(&c, true, 300, 250, 400, 400, true, 200 * MS,
	                     &dx, &dy, &emit_motion, &btn, &emit_buttons, &keep_awake);
	CHECK(!emit_buttons && !emit_motion && keep_awake);
	usb_ptr_conv_step_ex(&c, true, 300, 250, 400, 400, true, 1200 * MS,
	                     &dx, &dy, &emit_motion, &btn, &emit_buttons, &keep_awake);
	CHECK(emit_buttons && btn == 1 && !emit_motion && c.count == 0);
}

int main(void)
{
	// These fixtures model three-byte TDs and the legacy carry curve.
	setenv("NS_USB_HID_16BIT", "0", 1);
	test_zero_init_is_valid_reset_state();
	test_trial_j_button_held_until_cursor_reaches_target();
	test_trial_j_stationary_5px_residual_nudge_to_zero();
	test_trials_m_p_drag_sequence_commits_down_held_motion_then_up();
	test_stall_timeout_releases_stuck_click_and_resets_on_progress();
	test_queue_overflow_preserves_prefix_and_final_state();
	test_empirical_gain16_scaling_and_axis_isolation();
	test_reset_and_ohci_quiet_mode_return();
	test_cdm_100ms_suppression_and_expiry_fallback_to_wa1();
	test_cdm_hidden_cursor_and_relative_bypass();
	test_cdm_active_still_gates_wa1_button_edges();
	printf("test_usb_pointer_convergence: %d checks passed\n", n_pass);
	return 0;
}
