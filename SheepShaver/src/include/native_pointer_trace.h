/* Native SDL provenance and bounded, capture-only USB pointer diagnostics.
 * No allocation, logging, clocks or guest reads here. Callers hold the OHCI
 * region lock for normal sink access; cold reset precedes consumer publication.
 * Only the native token is thread-local.
 * A token identifies synchronous delivery, not a cursor position/time guess.
 */
#ifndef NS_NATIVE_POINTER_TRACE_H
#define NS_NATIVE_POINTER_TRACE_H

#include <stdint.h>
#include <string.h>

static inline bool ns_native_pointer_trace_enabled(const char *value)
{
	return value && value[0] == '1' && value[1] == '\0';
}

struct NsNativePointerToken {
	uint64_t sequence, event_ns;
	uint32_t window, device;
	bool valid;
};

extern thread_local NsNativePointerToken ns_native_pointer_token;

struct NsNativePointerScope {
	NsNativePointerToken prior;
	explicit NsNativePointerScope(const NsNativePointerToken &token)
		: prior(ns_native_pointer_token) { ns_native_pointer_token = token; }
	~NsNativePointerScope() { ns_native_pointer_token = prior; }
};

static inline bool ns_native_pointer_take(NsNativePointerToken *token)
{
	*token = ns_native_pointer_token;
	ns_native_pointer_token.valid = false;
	return token->valid;
}

enum {
	NS_PTR_TARGETS = 8, NS_PTR_COMMITS = 16, NS_PTR_POST = 16,
	NS_PTR_OTHER_COMMITS = 4, NS_PTR_OTHER_POST = 4,
	NS_PTR_CHANGED = 16, NS_PTR_PERIODIC = 34, NS_PTR_UNKNOWN = 4, NS_PTR_NOTES = 4,
	NS_PTR_WINDOW_FRAMES = 500,
	NS_PTR_ROWS_PER_TARGET = 2 + NS_PTR_COMMITS + NS_PTR_POST + NS_PTR_OTHER_COMMITS + NS_PTR_OTHER_POST + NS_PTR_CHANGED +
	                         NS_PTR_PERIODIC + NS_PTR_UNKNOWN + NS_PTR_NOTES,
	NS_PTR_ROWS = NS_PTR_TARGETS * NS_PTR_ROWS_PER_TARGET
};

enum NsPointerTraceKind { NS_PTR_TARGET, NS_PTR_SAMPLE, NS_PTR_COMMIT, NS_PTR_DUPLICATE, NS_PTR_FINAL };
enum NsPointerTraceEnd { NS_PTR_WINDOW, NS_PTR_SUPERSEDED, NS_PTR_UNTAGGED,
	NS_PTR_MODE, NS_PTR_FALLBACK, NS_PTR_RESET, NS_PTR_PORT, NS_PTR_SHUTDOWN,
	NS_PTR_RESET_UNAVAILABLE };

struct NsPointerTraceRecord {
	uint64_t order, target_sequence, native_sequence, event_ns, observation, report, motion_report;
	uint32_t window, device, generation;
	uint16_t frame, elapsed;
	int32_t target_x, target_y, raw_x, raw_y, pending_x, pending_y;
	int32_t remaining_x, remaining_y;
	uint32_t dropped_commits, dropped_samples, duplicates, dropped_motion, dropped_other;
	uint8_t kind, reason, buttons, dx_byte, dy_byte, report_length, dx_hi, dy_hi;
	bool raw_valid, post_commit, post_motion;
};

struct NsPointerTrace {
	NsPointerTraceRecord rows[NS_PTR_ROWS];
	unsigned used, drained, targets, dropped_targets, generation;
	bool active, prior_native, raw_valid, awaiting_sample, awaiting_motion, unavailable;
	NsNativePointerToken origin, latest;
	uint16_t start_frame, last_periodic;
	int32_t target_x, target_y, raw_x, raw_y;
	uint64_t order, observations, committed_report, last_motion_report;
	unsigned commits, other_commits, post, other_post, changed, periodic, unknown, notes;
	unsigned dropped_commits, dropped_samples, duplicates, dropped_motion, dropped_other;
};

static inline void ns_pointer_trace_increment(unsigned *value)
{
	if (*value != UINT32_MAX) ++*value;
}

static inline NsPointerTraceRecord *ns_pointer_trace_append(NsPointerTrace *t,
	NsPointerTraceKind kind, uint16_t frame)
{
	// Per-lane reservations leave one final row for every admitted target.
	if (t->used >= NS_PTR_ROWS) return NULL;
	NsPointerTraceRecord *r = &t->rows[t->used++];
	memset(r, 0, sizeof(*r));
	r->kind = (uint8_t)kind; r->order = ++t->order;
	r->target_sequence = t->origin.sequence; r->native_sequence = t->latest.sequence;
	r->event_ns = t->latest.event_ns; r->window = t->origin.window; r->device = t->origin.device;
	r->generation = t->generation; r->frame = frame;
	r->elapsed = (uint16_t)(frame - t->start_frame);
	r->target_x = t->target_x; r->target_y = t->target_y;
	r->raw_x = t->raw_x; r->raw_y = t->raw_y; r->raw_valid = t->raw_valid;
	r->observation = t->observations; r->report = t->committed_report; r->motion_report = t->last_motion_report;
	return r;
}

static inline void ns_pointer_trace_finish(NsPointerTrace *t, NsPointerTraceEnd reason,
	uint16_t frame)
{
	if (!t || !t->active) return;
	NsPointerTraceRecord *r = ns_pointer_trace_append(t, NS_PTR_FINAL, frame);
	if (r) {
		r->reason = (uint8_t)reason;
		r->dropped_commits = t->dropped_commits;
		r->dropped_samples = t->dropped_samples;
		r->duplicates = t->duplicates;
		r->dropped_motion = t->dropped_motion; r->dropped_other = t->dropped_other;
	}
	t->active = false; t->awaiting_sample = t->awaiting_motion = false;
}

static inline bool ns_pointer_trace_live(NsPointerTrace *t, uint16_t frame)
{
	if (!t || !t->active || t->unavailable) return false;
	// Modular subtraction handles the architectural 16-bit frame wrap. Reset
	// is a separate invalidation, not a guessed wrap or a renewed time window.
	if ((uint16_t)(frame - t->start_frame) > NS_PTR_WINDOW_FRAMES) {
		ns_pointer_trace_finish(t, NS_PTR_WINDOW, frame);
		return false;
	}
	return true;
}

static inline void ns_pointer_trace_invalidate(NsPointerTrace *t,
	NsPointerTraceEnd reason, uint16_t frame)
{
	if (!t) return;
	ns_pointer_trace_finish(t, reason, frame);
	t->prior_native = false; t->raw_valid = false;
	if (reason == NS_PTR_RESET || reason == NS_PTR_PORT || reason == NS_PTR_RESET_UNAVAILABLE) ns_pointer_trace_increment(&t->generation);
}

static inline void ns_pointer_trace_target(NsPointerTrace *t,
	const NsNativePointerToken *token, int x, int y, bool configured, uint16_t frame)
{
	if (!t || t->unavailable) return;
	if (!token || !token->valid) {
		ns_pointer_trace_invalidate(t, NS_PTR_UNTAGGED, frame);
		return;
	}
	if (!configured) return; // boot-time focus traffic consumes no target budget
	if (t->prior_native && t->target_x == x && t->target_y == y &&
	    t->origin.window == token->window && t->origin.device == token->device) {
		if (!t->active) return;
		t->latest = *token;
		ns_pointer_trace_increment(&t->duplicates);
		if (ns_pointer_trace_live(t, frame) && t->notes < NS_PTR_NOTES) {
			++t->notes; ns_pointer_trace_append(t, NS_PTR_DUPLICATE, frame);
		}
		return; // identical native targets annotate; never restart the elapsed window
	}
	ns_pointer_trace_finish(t, NS_PTR_SUPERSEDED, frame);
	if (t->targets >= NS_PTR_TARGETS) {
		ns_pointer_trace_increment(&t->dropped_targets);
		return;
	}
	++t->targets; t->active = true; t->prior_native = true;
	t->origin = t->latest = *token; t->target_x = x; t->target_y = y;
	t->start_frame = t->last_periodic = frame; t->raw_valid = false; t->awaiting_sample = t->awaiting_motion = false;
	t->commits = t->other_commits = t->post = t->other_post = t->changed = t->periodic = t->unknown = t->notes = 0;
	t->dropped_commits = t->dropped_samples = t->duplicates = t->dropped_motion = t->dropped_other = 0;
	t->committed_report = t->last_motion_report = 0;
	ns_pointer_trace_append(t, NS_PTR_TARGET, frame);
}

static inline void ns_pointer_trace_sample(NsPointerTrace *t, bool valid, int x, int y,
	int32_t pending_x, int32_t pending_y, uint16_t frame)
{
	if (!ns_pointer_trace_live(t, frame)) return;
	++t->observations;
	const bool changed = valid && (!t->raw_valid || t->raw_x != x || t->raw_y != y);
	const bool post = t->awaiting_sample;
	const bool post_motion = post && t->awaiting_motion;
	const bool periodic = t->periodic == 0 || (uint16_t)(frame - t->last_periodic) >= 16;
	bool capture = false;
	if (post) t->awaiting_sample = t->awaiting_motion = false;
	if (post_motion && t->post < NS_PTR_POST) {
		++t->post; capture = true;
	} else if (post && !post_motion && t->other_post < NS_PTR_OTHER_POST) {
		++t->other_post; capture = true;
	} else if (!valid && t->unknown < NS_PTR_UNKNOWN) {
		++t->unknown; capture = true;
	} else if (changed && t->changed < NS_PTR_CHANGED) {
		++t->changed; capture = true;
	} else if (valid && periodic && t->periodic < NS_PTR_PERIODIC) {
		++t->periodic; capture = true; t->last_periodic = frame;
	} else if (!post && valid && !changed && !periodic) return;
	t->raw_valid = valid;
	if (valid) { t->raw_x = x; t->raw_y = y; }
	if (!capture) { ns_pointer_trace_increment(&t->dropped_samples); return; }
	NsPointerTraceRecord *r = ns_pointer_trace_append(t, NS_PTR_SAMPLE, frame);
	if (r) { r->pending_x = pending_x; r->pending_y = pending_y; r->post_commit = post; r->post_motion = post_motion; }
}

/* ONLY the OHCI caller after successful report-buffer DMA may call this. A
 * generated/staged report, NAK or partial failed DMA is not a committed packet. */
static inline void ns_pointer_trace_commit(NsPointerTrace *t, const uint8_t *bytes,
	unsigned length, uint64_t report, int32_t pending_x, int32_t pending_y,
	int32_t remaining_x, int32_t remaining_y, uint16_t frame)
{
	if (!ns_pointer_trace_live(t, frame) || (length != 3 && length != 5)) return;
	t->committed_report = report; t->awaiting_sample = true;
	const bool motion = bytes[1] || bytes[2] || (length == 5 && (bytes[3] || bytes[4]));
	if (motion) { t->last_motion_report = report; t->awaiting_motion = true; }
	// Zero/button-only traffic cannot spend the motion or post-motion reserves.
	unsigned *count = motion ? &t->commits : &t->other_commits;
	const unsigned cap = motion ? NS_PTR_COMMITS : NS_PTR_OTHER_COMMITS;
	if (*count >= cap) {
		ns_pointer_trace_increment(&t->dropped_commits);
		ns_pointer_trace_increment(motion ? &t->dropped_motion : &t->dropped_other);
		return;
	}
	++*count;
	NsPointerTraceRecord *r = ns_pointer_trace_append(t, NS_PTR_COMMIT, frame);
	if (r) {
		r->buttons = bytes[0]; r->dx_byte = bytes[1]; r->dy_byte = bytes[length == 5 ? 3 : 2];
		if (length == 5) { r->dx_hi = bytes[2]; r->dy_hi = bytes[4]; }
		r->report_length = (uint8_t)length;
		r->pending_x = pending_x; r->pending_y = pending_y;
		r->remaining_x = remaining_x; r->remaining_y = remaining_y;
	}
}

#endif
