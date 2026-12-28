/*
 * test_input_gesture.cpp - Offline C++ unit + mutant-kill suite for
 * SheepShaver/src/include/input_gesture.h (#228 / #205).
 *
 * Drives the real production UsbHidMouse + UsbPtrConvergence headers through
 * InputGestureOps with simulated Mac OS 9 low-memory (Mouse, RawMouse, MTemp,
 * Ticks, MBState) and OHCI polling (including injected polling gaps, VBL lag,
 * stalled polling, cancellation, disconnect, physical takeover, and Restart).
 */

#include "../../include/input_gesture.h"
#include "../../include/usb_hid_mouse.h"
#include "../../SDL/sdl3_restart_rel_mode.h"

#include <atomic>
#include <chrono>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

struct TraceEvent {
	int32_t x;
	int32_t y;
	uint8_t buttons;
	uint32_t ticks;
};

struct SimGuest {
	UsbHidMouse mouse;
	uint64_t now_ms = 1000;
	uint64_t next_vbl_ms = 1016;
	uint64_t next_poll_ms = 1008;

	int32_t raw_x = 100, raw_y = 100;
	int32_t mtemp_x = 100, mtemp_y = 100;
	int32_t mouse_x = 100, mouse_y = 100;
	uint32_t ticks = 100;
	bool mb_down = false;

	bool usb_configured = true;
	bool direct_pointer_active = false;
	uint64_t session_epoch = 1;
	uint64_t takeover_seq = 0;
	uint64_t cancel_seq = 0;
	std::atomic<uint64_t> *external_cancel_seq = nullptr;
	bool vm_sleeping = false;
	bool stop_requested = false;
	bool peer_disconnected = false;

	/* Fault injection knobs */
	uint64_t poll_gap_start_ms = 0;
	uint64_t poll_gap_end_ms = 0;
	bool stall_polls_after_down = false;
	bool freeze_ticks_after_down = false;
	bool vbl_lag_mouse = false;  /* delays Mouse [$0830] sync until next VBL */
	bool macos9_gain_curve = false;  /* mirrors measured 9.2.2 USB mouse curve: 1->0.5px, 2..4->1px */
	int32_t sub_x = 0, sub_y = 0;
	uint64_t trigger_cancel_at_ms = 0;
	uint64_t trigger_disconnect_at_ms = 0;
	uint64_t trigger_takeover_at_ms = 0;
	uint64_t trigger_restart_at_ms = 0;

	/* Counters for strict invariant checks */
	int move_calls = 0;
	int move_rel_calls = 0;
	int rel_mode_calls = 0;
	bool rel_mode = false;
	int button_calls = 0;
	int calls_after_restart = 0;
	bool restarted = false;
	/* Host capture state, and the relative mode it found and left at Restart.
	 * The USB route reset carries rel_mode over, so only the host can clear it. */
	std::atomic<bool> host_grabbed{false};
	bool rel_mode_at_restart = false;
	int press_while_mouse_stale = 0;
	int press_before_settle_tick = 0;
	uint32_t last_raw_change_tick = 0;
	std::vector<TraceEvent> trace;

	SimGuest() {
		usb_hid_mouse_reset(&mouse);
		mouse.configured = 1;
	}

	void step_time(uint32_t ms) {
		for (uint32_t dt = 0; dt < ms; ++dt) {
			now_ms++;
			if (trigger_cancel_at_ms && now_ms == trigger_cancel_at_ms)
				cancel_seq++;
			if (trigger_disconnect_at_ms && now_ms == trigger_disconnect_at_ms)
				peer_disconnected = true;
			if (trigger_takeover_at_ms && now_ms == trigger_takeover_at_ms)
				takeover_seq++;
			if (trigger_restart_at_ms && now_ms == trigger_restart_at_ms) {
				session_epoch++;
				restarted = true;
				usb_hid_mouse_reset(&mouse);
				mouse.configured = 1;
				mb_down = false;
				rel_mode_at_restart = rel_mode;
				sdl3_sync_rel_mode_for_restart(host_grabbed,
				                               [this](bool relative) { rel_mode = relative; });
			}

			/* Converge step at 1 ms cadence (mirrors usb_frame_prepare; absolute mode only) */
			if (usb_configured && !rel_mode && mouse.conv.live_target_valid) {
				int dx = 0, dy = 0;
				uint8_t btn = 0;
				bool emit_mot = false, emit_btn = false, keep = false;
				usb_ptr_conv_step_ex(&mouse.conv, true, raw_x, raw_y,
				                     mouse.conv.live_target_x, mouse.conv.live_target_y,
				                     direct_pointer_active, now_ms * UINT64_C(1000000),
				                     &dx, &dy, &emit_mot, &btn, &emit_btn, &keep);
				if (emit_btn) {
					usb_hid_mouse_buttons(&mouse, btn);
					if (mouse.dx != 0 || mouse.dy != 0)
						usb_hid_mouse_replace_motion(&mouse, 0, 0);
				} else if (emit_mot && !mouse_button_queue_pending(&mouse.button_queue, mouse.last_buttons)) {
					usb_hid_mouse_replace_motion(&mouse, dx, dy);
				}
			}

			/* OHCI interrupt IN poll every 8 ms unless stalled/gapped/sleeping */
			if (now_ms >= next_poll_ms) {
				next_poll_ms = now_ms + 8;
				const bool in_gap = (poll_gap_start_ms && now_ms >= poll_gap_start_ms && now_ms < poll_gap_end_ms);
				const bool stalled = stall_polls_after_down && mb_down;
				if (!vm_sleeping && !in_gap && !stalled && usb_configured) {
					uint8_t rep[UHM_WIDE_REPORT_LEN] = {};
					if (usb_hid_mouse_report(&mouse, rep, sizeof(rep)) == usb_hid_mouse_report_length(&mouse)) {
						const int dx = mouse.last_report_dx;
						const int dy = mouse.last_report_dy;
						usb_ptr_conv_on_report_sent(&mouse.conv, dx, dy, now_ms * UINT64_C(1000000));
						if (dx != 0 || dy != 0) {
							int32_t px_dx = dx;
							int32_t px_dy = dy;
							if (macos9_gain_curve) {
								auto apply_axis = [](int d, int32_t &sub) -> int32_t {
									int32_t ad = d < 0 ? -d : d;
									int32_t s = d < 0 ? -1 : 1;
									if (ad == 0) return 0;
									if (ad == 1) {
										sub += s;
										if (sub >= 2) { sub -= 2; return 1; }
										if (sub <= -2) { sub += 2; return -1; }
										return 0;
									}
									if (ad <= 4) {
										sub = 0;
										return s;
									}
									sub = 0;
									return (d * 3) / 4;
								};
								px_dx = apply_axis(dx, sub_x);
								px_dy = apply_axis(dy, sub_y);
							}
							if (px_dx != 0 || px_dy != 0) {
								raw_x += px_dx;
								raw_y += px_dy;
								mtemp_x = raw_x;
								mtemp_y = raw_y;
								last_raw_change_tick = ticks;
								if (!vbl_lag_mouse) {
									mouse_x = raw_x;
									mouse_y = raw_y;
								}
							}
						}
						const bool next_down = (rep[0] & 1u) != 0;
						if (next_down && !mb_down) {
							if (mouse_x != raw_x || mouse_y != raw_y)
								press_while_mouse_stale++;
							if (ticks <= last_raw_change_tick)
								press_before_settle_tick++;
						}
						mb_down = next_down;
						trace.push_back({mouse_x, mouse_y, rep[0], ticks});
					}
				}
			}

			/* 60 Hz VBL tick (~16 ms): increments Ticks [$016A] and syncs Mouse [$0830] */
			if (now_ms >= next_vbl_ms) {
				next_vbl_ms = now_ms + 16;
				if (!vm_sleeping && !(freeze_ticks_after_down && mb_down)) {
					ticks++;
					const bool synced = (mouse_x != raw_x || mouse_y != raw_y);
					mouse_x = raw_x;
					mouse_y = raw_y;
					if (direct_pointer_active && mouse.conv.live_target_valid) {
						raw_x = mtemp_x = mouse_x = mouse.conv.live_target_x;
						raw_y = mtemp_y = mouse_y = mouse.conv.live_target_y;
					}
					if (synced)
						trace.push_back({mouse_x, mouse_y, (uint8_t)(mb_down ? 1u : 0u), ticks});
				}
			}
		}
	}
};

static uint64_t sim_now_ms(void *op) { return ((SimGuest *)op)->now_ms; }
static void sim_sleep_ms(void *op, uint32_t ms) { ((SimGuest *)op)->step_time(ms); }
static bool sim_read_obs(void *op, InputGestureGuestObs *out) {
	SimGuest *g = (SimGuest *)op;
	*out = InputGestureGuestObs{};
	out->guest_readable = true;
	out->mouse_x = g->mouse_x;
	out->mouse_y = g->mouse_y;
	out->raw_mouse_x = g->raw_x;
	out->raw_mouse_y = g->raw_y;
	out->mtemp_x = g->mtemp_x;
	out->mtemp_y = g->mtemp_y;
	out->guest_ticks = g->ticks;
	out->mb_readable = true;
	out->mb_down = g->mb_down;
	out->usb_configured = g->usb_configured;
	out->usb_reports_sent = g->mouse.reports_sent;
	out->usb_has_pending = usb_hid_mouse_has_pending(&g->mouse) || g->mouse.conv.count > 0;
	out->direct_pointer_active = g->direct_pointer_active;
	out->session_epoch = g->session_epoch;
	out->takeover_seq = g->takeover_seq;
	out->cancel_seq = g->external_cancel_seq
		? g->external_cancel_seq->load(std::memory_order_acquire)
		: g->cancel_seq;
	out->vm_sleeping = g->vm_sleeping;
	out->stop_requested = g->stop_requested;
	out->peer_disconnected = g->peer_disconnected;
	return true;
}
static void sim_move_pointer(void *op, int32_t x, int32_t y) {
	SimGuest *g = (SimGuest *)op;
	g->move_calls++;
	if (g->restarted) g->calls_after_restart++;
	g->mouse.conv.live_target_x = x;
	g->mouse.conv.live_target_y = y;
	g->mouse.conv.live_target_valid = true;
}
static void sim_set_button(void *op, int32_t button, bool down) {
	SimGuest *g = (SimGuest *)op;
	g->button_calls++;
	if (g->restarted) g->calls_after_restart++;
	uint8_t cur = g->mouse.buttons;
	if (down) cur |= (uint8_t)(1u << button);
	else      cur &= (uint8_t)~(1u << button);
	if (g->rel_mode) {
		usb_hid_mouse_buttons(&g->mouse, cur);
		g->mouse.conv.reported_buttons = cur;
		return;
	}
	const int tx = g->mouse.conv.live_target_valid ? g->mouse.conv.live_target_x : g->raw_x;
	const int ty = g->mouse.conv.live_target_valid ? g->mouse.conv.live_target_y : g->raw_y;
	usb_ptr_conv_enqueue_button(&g->mouse.conv, tx, ty, cur, g->now_ms * UINT64_C(1000000));
}
static void sim_set_rel_mode(void *op, bool relative) {
	SimGuest *g = (SimGuest *)op;
	g->rel_mode_calls++;
	if (g->restarted) g->calls_after_restart++;
	g->rel_mode = relative;
	g->mouse.conv.live_target_valid = false;
	usb_ptr_conv_reset(&g->mouse.conv, 0);
	usb_hid_mouse_replace_motion(&g->mouse, 0, 0);
}
static void sim_move_rel(void *op, int32_t dx, int32_t dy) {
	SimGuest *g = (SimGuest *)op;
	g->move_rel_calls++;
	if (g->restarted) g->calls_after_restart++;
	usb_hid_mouse_motion(&g->mouse, dx, dy);
}

static InputGestureOps make_ops(SimGuest &g, bool with_linear = false) {
	InputGestureOps ops{};
	ops.opaque = &g;
	ops.now_ms = sim_now_ms;
	ops.sleep_ms = sim_sleep_ms;
	ops.read_obs = sim_read_obs;
	ops.move_pointer = sim_move_pointer;
	ops.set_button = sim_set_button;
	if (with_linear) {
		ops.set_rel_mode = sim_set_rel_mode;
		ops.move_rel = sim_move_rel;
	}
	return ops;
}

static InputGesturePlan make_five_point_plan() {
	InputGesturePlan plan;
	plan.steps = {
		{150, 210, 1, 6},
		{225, 275, 1, 4},
		{300, 200, 1, 4},
		{375, 275, 1, 4},
		{450, 210, 1, 6},
		{450, 210, 0, 0},
	};
	plan.tolerance_px = 0;
	plan.settle_ticks = 1;
	plan.stall_timeout_ms = 800;
	plan.wall_timeout_ms = 10000;
	return plan;
}

static void test_pre_press_validation_rejects_invalid_plans() {
	const char *bad_payloads[] = {
		"",
		"[]",
		"{}",
		"{\"steps\":[]}",
		"{\"steps\":[{\"x\":-1,\"y\":10,\"buttons\":0}]}",
		"{\"steps\":[{\"x\":800,\"y\":10,\"buttons\":0}]}",
		"{\"steps\":[{\"x\":10,\"y\":600,\"buttons\":0}]}",
		"{\"steps\":[{\"x\":10.5,\"y\":10,\"buttons\":0}]}",
		"{\"steps\":[{\"x\":10,\"y\":10,\"buttons\":8}]}",
		"{\"steps\":[{\"x\":10,\"y\":10,\"buttons\":-1}]}",
		"{\"steps\":[{\"x\":10,\"y\":10,\"buttons\":0,\"dwell_ticks\":-1}]}",
		"{\"steps\":[{\"x\":10,\"y\":10,\"buttons\":0,\"dwell_ticks\":601}]}",
		"{\"steps\":[{\"x\":10,\"y\":10,\"buttons\":1}]}",  /* held end refused by default */
		"{\"steps\":[{\"x\":10,\"y\":10,\"buttons\":0}],\"unknown_key\":1}",
		"{\"steps\":[{\"x\":10,\"y\":10,\"buttons\":0,\"typo\":1}]}",
		"{\"steps\":[{\"x\":10,\"y\":10,\"buttons\":0}],\"tolerance_px\":17}",
		"{\"steps\":[{\"x\":10,\"y\":10,\"buttons\":0}],\"settle_ticks\":11}",
		"{\"steps\":[{\"x\":10,\"y\":10,\"buttons\":0}],\"stall_timeout_ms\":49}",
		"{\"steps\":[{\"x\":10,\"y\":10,\"buttons\":0}],\"wall_timeout_ms\":30001}",
		"{\"action\":\"bogus\"}",
		"{\"steps\":[{\"x\":10,\"y\":10,\"buttons\":0}]} trailing",
	};
	for (const char *raw : bad_payloads) {
		InputGesturePlan plan;
		std::string err;
		const bool ok = input_gesture_parse_json(raw, 800, 600, plan, err);
		assert(!ok && !err.empty());
	}

	/* Oversized step count (> 128) rejected before pressing */
	std::string over_steps = "{\"steps\":[";
	for (int i = 0; i < INPUT_GESTURE_MAX_STEPS + 1; ++i) {
		if (i) over_steps += ",";
		over_steps += "{\"x\":100,\"y\":100,\"buttons\":0}";
	}
	over_steps += "]}";
	InputGesturePlan plan;
	std::string err;
	assert(!input_gesture_parse_json(over_steps, 800, 600, plan, err));

	/* Oversized total dwell (> 1800) rejected before pressing */
	std::string over_dwell =
		"{\"steps\":["
		"{\"x\":100,\"y\":100,\"buttons\":1,\"dwell_ticks\":600},"
		"{\"x\":120,\"y\":100,\"buttons\":1,\"dwell_ticks\":600},"
		"{\"x\":140,\"y\":100,\"buttons\":1,\"dwell_ticks\":600},"
		"{\"x\":140,\"y\":100,\"buttons\":0,\"dwell_ticks\":1}]}";
	assert(!input_gesture_parse_json(over_dwell, 800, 600, plan, err));

	/* Valid JSON roundtrip */
	const std::string good =
		"{\"action\":\"run\",\"tolerance_px\":0,\"settle_ticks\":1,"
		"\"steps\":[{\"x\":150,\"y\":210,\"buttons\":1,\"dwell_ticks\":6},"
		"{\"x\":450,\"y\":210,\"buttons\":0,\"dwell_ticks\":0}]}";
	assert(input_gesture_parse_json(good, 800, 600, plan, err));
	assert(plan.steps.size() == 2 && plan.steps[0].x == 150 && plan.steps[1].buttons == 0);
	printf("[PASS] pre-press JSON & bounds validation (%zu bad cases rejected)\n",
	       sizeof(bad_payloads) / sizeof(bad_payloads[0]) + 2);
}

static void test_five_point_stroke_and_poll_gap_preservation() {
	const InputGesturePlan plan = make_five_point_plan();

	/* Uninterrupted run with VBL Mouse lag (proves Mouse==RawMouse==MTemp + 1-tick settle!) */
	{
		SimGuest g;
		g.vbl_lag_mouse = true;
		InputGestureResult res;
		input_gesture_execute(plan, make_ops(g), res);
		assert(res.ok && res.status == "completed");
		assert(res.steps_completed == 6);
		assert(res.final_cursor_x == 450 && res.final_cursor_y == 210);
		assert(res.final_buttons_mask == 0 && !res.guest_mbstate_down);
		assert(res.release_confirmed && !res.unconfirmed_release);
		assert(res.elapsed_ticks >= 24);
		assert(g.press_while_mouse_stale == 0);
		assert(g.press_before_settle_tick == 0);
	}

	/* 10 polling-gap runs (220 ms gap across different offsets) -> all 5 corners preserved! */
	for (int offset = 0; offset < 10; ++offset) {
		SimGuest g;
		g.vbl_lag_mouse = true;
		g.poll_gap_start_ms = 1120 + (uint64_t)offset * 35;
		g.poll_gap_end_ms = g.poll_gap_start_ms + 220;
		InputGestureResult res;
		input_gesture_execute(plan, make_ops(g), res);
		assert(res.ok && res.status == "completed");
		assert(res.steps_completed == 6);
		assert(res.final_cursor_x == 450 && res.final_cursor_y == 210);
		assert(!res.guest_mbstate_down && res.release_confirmed);
		assert(g.press_while_mouse_stale == 0);
		assert(g.press_before_settle_tick == 0);
		/* Verify every corner was observed in order with button held */
		const int32_t cx[5] = {150, 225, 300, 375, 450};
		const int32_t cy[5] = {210, 275, 200, 275, 210};
		int next_c = 0;
		for (const TraceEvent &ev : g.trace) {
			if (next_c < 5 && ev.x == cx[next_c] && ev.y == cy[next_c] && (ev.buttons & 1u))
				next_c++;
		}
		assert(next_c == 5);
	}
	printf("[PASS] 5-point stroke uninterrupted + 10/10 poll-gap runs preserved all corners & VBL settle\n");
}

static void test_cancel_disconnect_takeover_stall_restart() {
	const InputGesturePlan plan = make_five_point_plan();

	/* 1. Cancel mid-gesture -> immediate cancel + confirmed release */
	{
		SimGuest g;
		g.trigger_cancel_at_ms = 1250;
		InputGestureResult res;
		input_gesture_execute(plan, make_ops(g), res);
		assert(!res.ok && res.status == "cancelled" && res.reason == "cancelled");
		assert(res.release_confirmed && !res.unconfirmed_release && !g.mb_down);
		assert(res.steps_completed < 6);
	}

	/* 2. Peer disconnect mid-gesture -> immediate cancel + confirmed release */
	{
		SimGuest g;
		g.trigger_disconnect_at_ms = 1260;
		InputGestureResult res;
		input_gesture_execute(plan, make_ops(g), res);
		assert(!res.ok && res.status == "cancelled" && res.reason == "disconnect");
		assert(res.release_confirmed && !res.unconfirmed_release && !g.mb_down);
	}

	/* 3. Physical user takeover mid-gesture -> immediate cancel + confirmed release */
	{
		SimGuest g;
		g.trigger_takeover_at_ms = 1270;
		InputGestureResult res;
		input_gesture_execute(plan, make_ops(g), res);
		assert(!res.ok && res.status == "cancelled" && res.reason == "user_takeover");
		assert(res.release_confirmed && !res.unconfirmed_release && !g.mb_down);
	}

	/* 4. Stalled guest OHCI polling after mouse-down -> explicit unconfirmed_release=true! */
	{
		SimGuest g;
		g.stall_polls_after_down = true;
		InputGesturePlan short_stall = plan;
		short_stall.stall_timeout_ms = 120;
		InputGestureResult res;
		input_gesture_execute(short_stall, make_ops(g), res);
		assert(!res.ok && res.status == "stalled");
		assert(!res.release_confirmed && res.unconfirmed_release);
		assert(res.guest_mbstate_down);
		const std::string js = input_gesture_result_to_json(res);
		assert(js.find("\"release_confirmed\":false") != std::string::npos);
		assert(js.find("\"unconfirmed_release\":true") != std::string::npos);
	}

	/* 5. Frozen guest Ticks [$016A] during dwell -> tick_stall + confirmed release (USB still polls) */
	{
		SimGuest g;
		g.freeze_ticks_after_down = true;
		InputGesturePlan short_stall = plan;
		short_stall.stall_timeout_ms = 120;
		InputGestureResult res;
		input_gesture_execute(short_stall, make_ops(g), res);
		assert(!res.ok && res.status == "stalled" && res.reason == "tick_stall");
		assert(res.release_confirmed && !res.unconfirmed_release && !g.mb_down);
	}

	/* 6. Warm Restart mid-gesture -> ZERO calls leaked into new session! */
	{
		SimGuest g;
		g.trigger_restart_at_ms = 1280;
		InputGestureResult res;
		input_gesture_execute(plan, make_ops(g), res);
		assert(!res.ok && res.status == "cancelled" && res.reason == "restart");
		assert(g.calls_after_restart == 0);
		assert(res.release_confirmed && !res.unconfirmed_release);
	}

	/* 7. Direct Pointer active is explicitly reported */
	{
		SimGuest g;
		g.direct_pointer_active = true;
		InputGestureResult res;
		input_gesture_execute(plan, make_ops(g), res);
		assert(res.ok && res.direct_pointer_active);
	}

	printf("[PASS] cancel, disconnect, takeover, stalled-poll (unconfirmed release), tick-stall, restart-isolation, direct-pointer\n");
}

static void test_mutant_kill_controls() {
	/* Mutant 1: skipping settle_ticks (settle_ticks=0) allows pressing on same tick as motion
	 * when USB polls faster than 60 Hz VBL, proving settle_ticks=1 genuinely enforces a tick boundary! */
	{
		SimGuest g;
		g.vbl_lag_mouse = false;
		g.next_vbl_ms = 1016;
		g.next_poll_ms = 1001;
		InputGesturePlan single_click;
		single_click.steps = { {102, 100, 1, 1}, {102, 100, 0, 0} };
		single_click.settle_ticks = 0;
		InputGestureResult res;
		input_gesture_execute(single_click, make_ops(g), res);
		assert(res.ok);
		assert(g.press_before_settle_tick > 0);
	}
	{
		SimGuest g;
		g.vbl_lag_mouse = false;
		g.next_vbl_ms = 1016;
		g.next_poll_ms = 1001;
		InputGesturePlan single_click;
		single_click.steps = { {102, 100, 1, 1}, {102, 100, 0, 0} };
		single_click.settle_ticks = 1;
		InputGestureResult res;
		input_gesture_execute(single_click, make_ops(g), res);
		assert(res.ok);
		assert(g.press_before_settle_tick == 0);
	}

	/* Mutant 2: cursor_agreed_at MUST reject Mouse != RawMouse */
	{
		InputGestureGuestObs obs{};
		obs.guest_readable = true;
		obs.raw_mouse_x = 150; obs.raw_mouse_y = 210;
		obs.mtemp_x = 150;     obs.mtemp_y = 210;
		obs.mouse_x = 148;     obs.mouse_y = 210;  /* stale VBL Mouse! */
		assert(!input_gesture_detail::cursor_agreed_at(obs, 150, 210, 4));
		obs.mouse_x = 150;
		assert(input_gesture_detail::cursor_agreed_at(obs, 150, 210, 0));
	}

	printf("[PASS] mutant-kill controls (settle_ticks enforcement & Mouse==RawMouse==MTemp guard)\n");
}

static void test_linear_bresenham_mode_and_restart_isolation() {
	InputGesturePlan plan = make_five_point_plan();
	plan.path_mode = INPUT_GESTURE_PATH_LINEAR;
	plan.wall_timeout_ms = 25000;

	/* 1. Uninterrupted linear stroke -> identical pixel trace across runs & rel_mode restored */
	SimGuest g1, g2;
	g1.vbl_lag_mouse = true;
	g2.vbl_lag_mouse = true;
	g2.poll_gap_start_ms = 1400;
	g2.poll_gap_end_ms = 1600;
	InputGestureResult r1, r2;
	input_gesture_execute(plan, make_ops(g1, true), r1);
	input_gesture_execute(plan, make_ops(g2, true), r2);
	assert(r1.ok && r2.ok);
	assert(!g1.rel_mode && !g2.rel_mode);
	assert(g1.move_rel_calls > 0 && g1.move_rel_calls == g2.move_rel_calls);
	assert(g1.press_while_mouse_stale == 0 && g2.press_while_mouse_stale == 0);
	assert(g1.press_before_settle_tick == 0 && g2.press_before_settle_tick == 0);
	/* Extract exact held-button pixel sequence: MUST be 100% identical despite 200ms poll gap! */
	std::vector<std::pair<int32_t, int32_t>> p1, p2;
	for (const TraceEvent &ev : g1.trace) {
		if (ev.buttons & 1u) {
			if (p1.empty() || p1.back().first != ev.x || p1.back().second != ev.y)
				p1.push_back({ev.x, ev.y});
		}
	}
	for (const TraceEvent &ev : g2.trace) {
		if (ev.buttons & 1u) {
			if (p2.empty() || p2.back().first != ev.x || p2.back().second != ev.y)
				p2.push_back({ev.x, ev.y});
		}
	}
	assert(p1.size() >= 5 && p1 == p2);
	assert(p1.front().first == 150 && p1.front().second == 210);
	assert(p1.back().first == 450 && p1.back().second == 210);

	/* 2. Warm Restart mid-linear-stroke -> ZERO calls leaked into Gen-2 (not even set_rel_mode!) */
	SimGuest gr;
	gr.trigger_restart_at_ms = 1220;
	InputGestureResult rr;
	input_gesture_execute(plan, make_ops(gr, true), rr);
	assert(!rr.ok && rr.status == "cancelled" && rr.reason == "restart");
	assert(gr.calls_after_restart == 0);
	/* The gesture left relative mode on and may not clear it; the host does, so the
	 * new boot gets the pointer mode the window is really in. */
	assert(gr.rel_mode_at_restart && !gr.rel_mode);

	/* 2b. The same Restart with the pointer captured keeps relative mode. */
	SimGuest gg;
	gg.host_grabbed = true;
	gg.trigger_restart_at_ms = 1220;
	InputGestureResult rg;
	input_gesture_execute(plan, make_ops(gg, true), rg);
	assert(rg.reason == "restart" && gg.calls_after_restart == 0);
	assert(gg.rel_mode_at_restart && gg.rel_mode);

	/* 2c. A capture change that lands while Restart applies the old state wins. */
	std::atomic<bool> grabbed{false};
	bool applied = false;
	int applies = 0;
	sdl3_sync_rel_mode_for_restart(grabbed, [&](bool relative) {
		if (++applies == 1)
			grabbed = true;
		applied = relative;
	});
	assert(applies == 2 && applied);

	/* 3. Cancel mid-linear-stroke -> rel_mode restored to false and release confirmed! */
	SimGuest gc;
	gc.trigger_cancel_at_ms = 1220;
	InputGestureResult rc;
	input_gesture_execute(plan, make_ops(gc, true), rc);
	assert(!rc.ok && rc.status == "cancelled" && rc.reason == "cancelled");
	assert(!gc.rel_mode && rc.release_confirmed && !gc.mb_down);

	/* 4. Measured Mac OS 9 0.5x sub-pixel / 2..4 flat-plateau curve -> auto-calibrates
	 *    unit_counts to 2 and produces the EXACT SAME held-button pixel trace as 1:1! */
	SimGuest gm1, gm2;
	gm1.vbl_lag_mouse = true;
	gm1.macos9_gain_curve = true;
	gm2.vbl_lag_mouse = true;
	gm2.macos9_gain_curve = true;
	gm2.poll_gap_start_ms = 1400;
	gm2.poll_gap_end_ms = 1650;
	InputGestureResult rm1, rm2;
	input_gesture_execute(plan, make_ops(gm1, true), rm1);
	input_gesture_execute(plan, make_ops(gm2, true), rm2);
	assert(rm1.ok && rm2.ok);
	assert(!gm1.rel_mode && !gm2.rel_mode);
	std::vector<std::pair<int32_t, int32_t>> pm1, pm2;
	for (const TraceEvent &ev : gm1.trace) {
		if (ev.buttons & 1u) {
			if (pm1.empty() || pm1.back().first != ev.x || pm1.back().second != ev.y)
				pm1.push_back({ev.x, ev.y});
		}
	}
	for (const TraceEvent &ev : gm2.trace) {
		if (ev.buttons & 1u) {
			if (pm2.empty() || pm2.back().first != ev.x || pm2.back().second != ev.y)
				pm2.push_back({ev.x, ev.y});
		}
	}
	assert(pm1.size() >= 5 && pm1 == pm2);
	assert(pm1.front().first == 150 && pm1.front().second == 210);
	assert(pm1.back().first == 450 && pm1.back().second == 210);
	/* Verify all 5 exact corners are visited in order on Mac OS 9 gain curve too. */
	const std::pair<int32_t, int32_t> corners[5] = {
		{150, 210}, {225, 275}, {300, 200}, {375, 275}, {450, 210}
	};
	size_t ci = 0;
	for (const auto &pt : pm1) {
		if (ci < 5 && pt == corners[ci]) ci++;
	}
	assert(ci == 5);

	printf("[PASS] linear guest-tick-paced vector mode (bit-identical trace across 1:1 & Mac OS 9 gain curve, poll gap, cancel, restart isolation)\n");
}

struct ScaleExtent {
	int32_t host_w, host_h;
	int32_t guest_w, guest_h;
};

static void scale_host_to_guest(void *opaque, int32_t *x, int32_t *y) {
	const ScaleExtent *s = static_cast<const ScaleExtent *>(opaque);
	if (!s || s->host_w <= 0 || s->host_h <= 0)
		return;
	auto map_axis = [](int32_t coord, int32_t src, int32_t dst) -> int32_t {
		if (src <= 1 || dst <= 1) return 0;
		if (coord < 0) coord = 0;
		if (coord >= src) coord = src - 1;
		return static_cast<int32_t>((static_cast<int64_t>(coord) * (dst - 1) + (src - 1) / 2) / (src - 1));
	};
	*x = map_axis(*x, s->host_w, s->guest_w);
	*y = map_axis(*y, s->host_h, s->guest_h);
}

static void test_host_canvas_vs_guest_crsrpin_validation() {
	InputGesturePlan out{};
	std::string err;

	/* Direction 1: Host canvas > guest CrsrPin (800x600 host -> 640x480 guest).
	 * Valid mapped host edge (799, 599) MUST succeed and convert to (639, 479);
	 * out-of-range host (800, 300) MUST be rejected pre-press. */
	{
		ScaleExtent s{800, 600, 640, 480};
		assert(input_gesture_prepare_guest_plan(
		    "{\"steps\":[{\"x\":799,\"y\":599,\"buttons\":1},{\"x\":799,\"y\":599,\"buttons\":0}]}",
		    s.host_w, s.host_h, s.guest_w, s.guest_h, scale_host_to_guest, &s, out, err));
		assert(out.steps.size() == 2);
		assert(out.steps[0].x == 639 && out.steps[0].y == 479);
		assert(out.steps[1].x == 639 && out.steps[1].y == 479);

		assert(!input_gesture_prepare_guest_plan(
		    "{\"steps\":[{\"x\":800,\"y\":300,\"buttons\":0}]}",
		    s.host_w, s.host_h, s.guest_w, s.guest_h, scale_host_to_guest, &s, out, err));
		assert(!err.empty());
	}

	/* Direction 2: Host canvas < guest CrsrPin (640x480 host -> 800x600 guest).
	 * Valid host edge (639, 479) MUST succeed and convert to (799, 599);
	 * out-of-range host (700, 300) MUST be rejected pre-press instead of silently clamped! */
	{
		ScaleExtent s{640, 480, 800, 600};
		assert(input_gesture_prepare_guest_plan(
		    "{\"steps\":[{\"x\":639,\"y\":479,\"buttons\":1},{\"x\":639,\"y\":479,\"buttons\":0}]}",
		    s.host_w, s.host_h, s.guest_w, s.guest_h, scale_host_to_guest, &s, out, err));
		assert(out.steps.size() == 2);
		assert(out.steps[0].x == 799 && out.steps[0].y == 599);

		assert(!input_gesture_prepare_guest_plan(
		    "{\"steps\":[{\"x\":700,\"y\":300,\"buttons\":0}]}",
		    s.host_w, s.host_h, s.guest_w, s.guest_h, scale_host_to_guest, &s, out, err));
		assert(!err.empty());
	}

	/* Unpublished host extent (0x0): falls back to guest CrsrPin (640x480) directly. */
	{
		assert(input_gesture_prepare_guest_plan(
		    "{\"steps\":[{\"x\":639,\"y\":479,\"buttons\":0}]}",
		    0, 0, 640, 480, nullptr, nullptr, out, err));
		assert(out.steps[0].x == 639 && out.steps[0].y == 479);
		assert(!input_gesture_prepare_guest_plan(
		    "{\"steps\":[{\"x\":640,\"y\":200,\"buttons\":0}]}",
		    0, 0, 640, 480, nullptr, nullptr, out, err));
	}

	/* Post-conversion guest CrsrPin check: if converter outputs >= guest_w, reject pre-press. */
	{
		auto bad_conv = [](void *, int32_t *x, int32_t *) { *x = 700; };
		assert(!input_gesture_prepare_guest_plan(
		    "{\"steps\":[{\"x\":100,\"y\":100,\"buttons\":0}]}",
		    800, 600, 640, 480, bad_conv, nullptr, out, err));
		assert(!err.empty());
	}

	printf("[PASS] host-canvas vs guest CrsrPin scaled pre-press validation (host>guest, host<guest, unpublished, post-conv)\n");
}

static void test_monotonic_cancel_seq_race_regression() {
	/* Overflow-safe abs check (must be UBSan-clean for INT32_MIN). */
	assert(input_gesture_detail::i32_abs(INT32_MIN) == UINT32_C(2147483648));
	assert(input_gesture_detail::i32_abs(INT32_MAX) == UINT32_C(2147483647));
	assert(input_gesture_detail::i32_abs(0) == 0u);

	/* 1. Pre-entry handoff race: cancel_seq bumps between start-CAS snapshot and
	 *    worker entering input_gesture_execute(). Must cancel immediately before
	 *    any pointer move or button press. */
	{
		SimGuest g;
		g.cancel_seq = 42;
		InputGesturePlan plan = make_five_point_plan();
		plan.has_baseline_cancel_seq = true;
		plan.baseline_cancel_seq = g.cancel_seq;
		/* Concurrent action:"cancel" arrives before worker starts executing! */
		g.cancel_seq++;
		InputGestureResult res;
		input_gesture_execute(plan, make_ops(g), res);
		assert(!res.ok && res.status == "cancelled" && res.reason == "cancelled");
		assert(res.steps_completed == 0);
		assert(g.move_calls == 0 && g.button_calls == 0);
		assert(res.release_confirmed && !res.unconfirmed_release);

		/* 2. Follow-up gesture starting at the bumped monotonic cancel_seq (never
		 *    cleared/reset) completes cleanly without stale-cancel poisoning. */
		plan.baseline_cancel_seq = g.cancel_seq;
		InputGestureResult res2;
		input_gesture_execute(plan, make_ops(g), res2);
		assert(res2.ok && res2.status == "completed" && res2.steps_completed == 6);
		assert(res2.release_confirmed && !res2.unconfirmed_release);
	}

	/* 3. Concurrent start/cancel race across threads: a monotonic atomic cancel_seq
	 *    bumped while a gesture starts or runs is never cleared or lost. */
	{
		std::atomic<uint64_t> shared_cancel_seq{10};
		std::atomic<bool> stop_canceller{false};
		std::atomic<int> cancelled_count{0};
		std::atomic<int> completed_count{0};

		std::thread canceller([&]() {
			while (!stop_canceller.load(std::memory_order_acquire)) {
				shared_cancel_seq.fetch_add(1, std::memory_order_acq_rel);
				std::this_thread::yield();
			}
		});

		/* At least 64 rounds, then until one cancel lands: a loaded host may not
		 * schedule the canceller during 64 fast rounds. */
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
		for (int iter = 0; iter < 64 || (cancelled_count.load() == 0 &&
		         std::chrono::steady_clock::now() < deadline); ++iter) {
			SimGuest g;
			g.external_cancel_seq = &shared_cancel_seq;
			InputGesturePlan plan = make_five_point_plan();
			plan.has_baseline_cancel_seq = true;
			plan.baseline_cancel_seq = shared_cancel_seq.load(std::memory_order_acquire);
			InputGestureResult res;
			input_gesture_execute(plan, make_ops(g), res);
			const uint64_t seq_after = shared_cancel_seq.load(std::memory_order_acquire);
			/* Monotonicity: sequence must never decrease or be cleared. */
			assert(seq_after >= plan.baseline_cancel_seq);
			if (res.status == "cancelled" && res.reason == "cancelled") {
				assert(seq_after > plan.baseline_cancel_seq);
				assert(res.release_confirmed && !res.unconfirmed_release && !g.mb_down);
				cancelled_count.fetch_add(1, std::memory_order_relaxed);
			} else {
				assert(res.ok && res.status == "completed");
				completed_count.fetch_add(1, std::memory_order_relaxed);
			}
		}

		stop_canceller.store(true, std::memory_order_release);
		canceller.join();
		assert(cancelled_count.load() > 0);
	}

	printf("[PASS] monotonic cancel_seq start/cancel race regression & overflow-safe i32_abs\n");
}

int main() {
	test_pre_press_validation_rejects_invalid_plans();
	test_five_point_stroke_and_poll_gap_preservation();
	test_cancel_disconnect_takeover_stall_restart();
	test_mutant_kill_controls();
	test_linear_bresenham_mode_and_restart_isolation();
	test_host_canvas_vs_guest_crsrpin_validation();
	test_monotonic_cancel_seq_race_regression();
	printf("ALL test_input_gesture CHECKS PASSED\n");
	return 0;
}
