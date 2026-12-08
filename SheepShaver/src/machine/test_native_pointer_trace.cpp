#include "../../../shared/include/native_pointer_trace.h"
#include <assert.h>
#include <stdio.h>
#include <initializer_list>
#include <pthread.h>

static NsNativePointerToken native(uint64_t sequence)
{
	NsNativePointerToken token = { sequence, sequence * 1000, 7, 9, true };
	return token;
}

static void *other_thread_token(void *opaque)
{
	NsNativePointerToken token = {};
	*static_cast<bool *>(opaque) = ns_native_pointer_take(&token);
	return NULL;
}

int main()
{
	assert(ns_native_pointer_trace_enabled("1"));
	assert(!ns_native_pointer_trace_enabled(NULL));
	for (const char *off : { "", "0", "true", "01", "1extra" })
		assert(!ns_native_pointer_trace_enabled(off));
	NsNativePointerToken token = {};
	assert(!ns_native_pointer_take(&token));
	{
		NsNativePointerScope scope(native(42));
		bool other_thread_valid = true;
		pthread_t other;
		assert(pthread_create(&other, NULL, other_thread_token, &other_thread_valid) == 0);
		assert(pthread_join(other, NULL) == 0 && !other_thread_valid);
		assert(ns_native_pointer_take(&token) && token.sequence == 42);
		assert(!ns_native_pointer_take(&token)); // consumed once, not a global last-event join
	}
	assert(!ns_native_pointer_take(&token));
	static NsPointerTrace trace = {};
	token = native(1);
	ns_pointer_trace_target(&trace, &token, 45, 88, false, 2);
	assert(trace.used == 0 && trace.targets == 0); // boot traffic does not exhaust it
	ns_pointer_trace_target(NULL, &token, 45, 88, true, 3);
	ns_pointer_trace_target(&trace, &token, 45, 88, true, 100);
	ns_pointer_trace_sample(&trace, true, 42, 81, 1, 3, 100);
	const uint8_t bytes[3] = { 0, 1, 3 };
	ns_pointer_trace_commit(&trace, bytes, 3, 12, 1, 3, 0, 0, 100);
	const unsigned before = trace.used;
	ns_pointer_trace_sample(&trace, true, 42, 81, 0, 0, 100);
	assert(trace.used == before + 1);
	assert(trace.rows[before].post_commit && trace.rows[before].report == 12);
	assert(trace.rows[before].observation > trace.rows[1].observation);
	assert(trace.rows[before].raw_valid && trace.rows[before].raw_x == 42);
	// Button-only reports are commits, but never a new motion-bearing report.
	const uint8_t button_only[3] = { 1, 0, 0 };
	ns_pointer_trace_commit(&trace, button_only, 3, 13, 0, 0, 0, 0, 101);
	assert(trace.committed_report == 13 && trace.last_motion_report == 12);
	ns_pointer_trace_sample(&trace, false, 0, 0, 0, 0, 101);
	assert(!trace.rows[trace.used - 1].raw_valid && trace.rows[trace.used - 1].post_commit);
	token = native(2);
	ns_pointer_trace_target(&trace, &token, 45, 88, true, 110);
	assert(trace.targets == 1 && trace.start_frame == 100 && trace.duplicates == 1);
	ns_pointer_trace_target(&trace, NULL, 45, 88, true, 111);
	assert(!trace.active && trace.rows[trace.used - 1].reason == NS_PTR_UNTAGGED);
	// Unrelated zero/button-only reports and their samples cannot spend the
	// reserved motion or post-motion evidence budgets.
	static NsPointerTrace zero_traffic = {};
	token = native(90);
	ns_pointer_trace_target(&zero_traffic, &token, 45, 88, true, 200);
	for (unsigned report = 1; report <= 100; ++report) {
		ns_pointer_trace_commit(&zero_traffic, button_only, 3, report, 0, 0, 0, 0, 200);
		ns_pointer_trace_sample(&zero_traffic, true, 42, 81, 0, 0, 200);
	}
	assert(zero_traffic.commits == 0 && zero_traffic.other_commits == NS_PTR_OTHER_COMMITS);
	assert(zero_traffic.dropped_other > 0);
	ns_pointer_trace_commit(&zero_traffic, bytes, 3, 101, 1, 3, 0, 0, 201);
	// A button packet in the same frame does not erase the pending motion sample.
	ns_pointer_trace_commit(&zero_traffic, button_only, 3, 102, 0, 0, 0, 0, 201);
	ns_pointer_trace_sample(&zero_traffic, true, 42, 81, 0, 0, 201);
	const NsPointerTraceRecord &motion_post = zero_traffic.rows[zero_traffic.used - 1];
	assert(zero_traffic.commits == 1 && zero_traffic.post == 1);
	assert(motion_post.post_motion && motion_post.report == 102 && motion_post.motion_report == 101);
	// Architectural frame wrap is not a reset; real reset explicitly invalidates.
	token = native(3);
	ns_pointer_trace_target(&trace, &token, 400, 200, true, 65530);
	ns_pointer_trace_sample(&trace, true, 400, 200, 0, 0, 3);
	assert(trace.active && trace.rows[trace.used - 1].elapsed == 9);
	ns_pointer_trace_invalidate(&trace, NS_PTR_RESET, 3);
	assert(!trace.active && trace.generation == 1);
	// A fresh target has independent report/sample reservations. Flood every lane:
	// its final/truncation row remains available even when commit capture is full.
	static NsPointerTrace saturated = {};
	for (unsigned target = 0; target < NS_PTR_TARGETS; ++target) {
		token = native(10 + target);
		ns_pointer_trace_target(&saturated, &token, target * 20, target * 30, true, 1000);
		for (unsigned frame = 1000; frame <= 1501; ++frame) {
			ns_pointer_trace_commit(&saturated, bytes, 3, frame, 177, 0, 50, 0, frame);
			ns_pointer_trace_sample(&saturated, true, frame, frame, 0, 0, frame);
		}
		assert(!saturated.active);
		const NsPointerTraceRecord &last = saturated.rows[saturated.used - 1];
		assert(last.kind == NS_PTR_FINAL && last.reason == NS_PTR_WINDOW);
		assert(last.dropped_commits > 0 && last.dropped_samples > 0);
	}
	assert(saturated.used <= NS_PTR_ROWS);
	token = native(99);
	ns_pointer_trace_target(&saturated, &token, 999, 999, true, 2000);
	assert(!saturated.active && saturated.dropped_targets == 1);
	puts("native_pointer_trace: PASS");
	return 0;
}
