#ifndef NEWSHEEP_JIT_SFX_QUEUE_CAPSULE_STATE_H
#define NEWSHEEP_JIT_SFX_QUEUE_CAPSULE_STATE_H

#include <stddef.h>
#include <stdint.h>

enum JitSfxQueueCapsuleAction {
	JIT_SFX_QUEUE_CAPSULE_ARM = 1,
	JIT_SFX_QUEUE_CAPSULE_FREEZE = 2
};

enum JitSfxQueueCapsulePhase {
	JIT_SFX_QUEUE_CAPSULE_IDLE = 0,
	JIT_SFX_QUEUE_CAPSULE_ARMED,
	JIT_SFX_QUEUE_CAPSULE_FROZEN
};

enum JitSfxQueueCapsuleApplyResult {
	JIT_SFX_QUEUE_CAPSULE_APPLIED_ARM = 0,
	JIT_SFX_QUEUE_CAPSULE_APPLIED_FREEZE,
	JIT_SFX_QUEUE_CAPSULE_ERROR_INVALID_ACTION,
	JIT_SFX_QUEUE_CAPSULE_ERROR_INVALID_EPOCH,
	JIT_SFX_QUEUE_CAPSULE_ERROR_STALE_EPOCH,
	JIT_SFX_QUEUE_CAPSULE_ERROR_MISSING_ARM,
	JIT_SFX_QUEUE_CAPSULE_ERROR_ALREADY_ARMED
};

/* Requests cross a host/RPC-to-CPU boundary, so an epoch is consumed even when
 * its transition is rejected. Otherwise one malformed or out-of-order request
 * would be retried at every block boundary and could later look successful. */
struct JitSfxQueueCapsuleState {
	JitSfxQueueCapsulePhase phase;
	uint64_t observed_epoch;
	uint64_t arm_epoch;
	uint64_t freeze_epoch;

	JitSfxQueueCapsuleState()
		: phase(JIT_SFX_QUEUE_CAPSULE_IDLE), observed_epoch(0),
		  arm_epoch(0), freeze_epoch(0) {}

	JitSfxQueueCapsuleApplyResult apply(int action, uint64_t epoch)
	{
		if (epoch == 0)
			return JIT_SFX_QUEUE_CAPSULE_ERROR_INVALID_EPOCH;
		if (epoch <= observed_epoch)
			return JIT_SFX_QUEUE_CAPSULE_ERROR_STALE_EPOCH;
		observed_epoch = epoch;
		if (action == JIT_SFX_QUEUE_CAPSULE_ARM) {
			if (phase == JIT_SFX_QUEUE_CAPSULE_ARMED)
				return JIT_SFX_QUEUE_CAPSULE_ERROR_ALREADY_ARMED;
			phase = JIT_SFX_QUEUE_CAPSULE_ARMED;
			arm_epoch = epoch;
			freeze_epoch = 0;
			return JIT_SFX_QUEUE_CAPSULE_APPLIED_ARM;
		}
		if (action == JIT_SFX_QUEUE_CAPSULE_FREEZE) {
			if (phase != JIT_SFX_QUEUE_CAPSULE_ARMED)
				return JIT_SFX_QUEUE_CAPSULE_ERROR_MISSING_ARM;
			phase = JIT_SFX_QUEUE_CAPSULE_FROZEN;
			freeze_epoch = epoch;
			return JIT_SFX_QUEUE_CAPSULE_APPLIED_FREEZE;
		}
		return JIT_SFX_QUEUE_CAPSULE_ERROR_INVALID_ACTION;
	}
};

static inline bool jit_sfx_queue_capsule_result_ok(JitSfxQueueCapsuleApplyResult result)
{
	return result == JIT_SFX_QUEUE_CAPSULE_APPLIED_ARM ||
	       result == JIT_SFX_QUEUE_CAPSULE_APPLIED_FREEZE;
}

static inline const char *jit_sfx_queue_capsule_result_name(
	JitSfxQueueCapsuleApplyResult result)
{
	switch (result) {
	case JIT_SFX_QUEUE_CAPSULE_APPLIED_ARM: return "armed";
	case JIT_SFX_QUEUE_CAPSULE_APPLIED_FREEZE: return "frozen";
	case JIT_SFX_QUEUE_CAPSULE_ERROR_INVALID_ACTION: return "invalid-action";
	case JIT_SFX_QUEUE_CAPSULE_ERROR_INVALID_EPOCH: return "invalid-epoch";
	case JIT_SFX_QUEUE_CAPSULE_ERROR_STALE_EPOCH: return "stale-epoch";
	case JIT_SFX_QUEUE_CAPSULE_ERROR_MISSING_ARM: return "missing-arm";
	case JIT_SFX_QUEUE_CAPSULE_ERROR_ALREADY_ARMED: return "already-armed";
	}
	return "unknown";
}

enum {
	JIT_SFX_QUEUE_CAPSULE_ENTRY_COUNT = 350,
	JIT_SFX_QUEUE_CAPSULE_ENTRY_STRIDE = 0x20,
	JIT_SFX_QUEUE_CAPSULE_QUEUE_BYTES =
		JIT_SFX_QUEUE_CAPSULE_ENTRY_COUNT * JIT_SFX_QUEUE_CAPSULE_ENTRY_STRIDE,
	JIT_SFX_QUEUE_CAPSULE_HEX_BYTES = JIT_SFX_QUEUE_CAPSULE_QUEUE_BYTES * 2 + 1
};

static inline bool jit_sfx_queue_capsule_entry_offset(size_t entry, size_t *out)
{
	if (!out || entry >= JIT_SFX_QUEUE_CAPSULE_ENTRY_COUNT)
		return false;
	*out = entry * JIT_SFX_QUEUE_CAPSULE_ENTRY_STRIDE;
	return true;
}

static inline bool jit_sfx_queue_capsule_entry_for_offset(size_t offset, size_t *out)
{
	if (!out || offset >= JIT_SFX_QUEUE_CAPSULE_QUEUE_BYTES ||
	    offset % JIT_SFX_QUEUE_CAPSULE_ENTRY_STRIDE != 0)
		return false;
	*out = offset / JIT_SFX_QUEUE_CAPSULE_ENTRY_STRIDE;
	return true;
}

/* The inline latch reports the selected opcode byte EA and r4's byte offset.
 * Recover the first opcode cell, not r6/the owning object: subtracting the
 * object's 0x41f28 field offset again would serialize unrelated owner bytes. */
static inline bool jit_sfx_queue_capsule_queue_base(uint32_t ea, uint32_t r4,
	uint32_t *out)
{
	size_t entry;
	if (!out || !jit_sfx_queue_capsule_entry_for_offset(r4, &entry) || ea < r4)
		return false;
	*out = ea - r4;
	return true;
}

/* Encode only a complete queue. Accepting a short source or destination would
 * make a truncated postmortem artifact indistinguishable from 350 captured
 * entries, which is exactly the stale/missing evidence this capsule prevents. */
static inline bool jit_sfx_queue_capsule_encode_hex(const uint8_t *queue,
	size_t queue_size, char *out, size_t out_size)
{
	static const char digits[] = "0123456789abcdef";
	if (!queue || !out || queue_size != JIT_SFX_QUEUE_CAPSULE_QUEUE_BYTES ||
	    out_size < JIT_SFX_QUEUE_CAPSULE_HEX_BYTES) {
		if (out && out_size != 0)
			out[0] = '\0';
		return false;
	}
	for (size_t i = 0; i < queue_size; i++) {
		out[i * 2] = digits[queue[i] >> 4];
		out[i * 2 + 1] = digits[queue[i] & 0x0f];
	}
	out[queue_size * 2] = '\0';
	return true;
}

#endif
