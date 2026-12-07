#include "jit_sfx_queue_capsule_state.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static void test_epoch_transitions()
{
	JitSfxQueueCapsuleState state;
	assert(state.phase == JIT_SFX_QUEUE_CAPSULE_IDLE && state.observed_epoch == 0);
	assert(state.apply(JIT_SFX_QUEUE_CAPSULE_ARM, 1) == JIT_SFX_QUEUE_CAPSULE_APPLIED_ARM);
	assert(state.phase == JIT_SFX_QUEUE_CAPSULE_ARMED);
	assert(state.observed_epoch == 1 && state.arm_epoch == 1 && state.freeze_epoch == 0);
	assert(state.apply(JIT_SFX_QUEUE_CAPSULE_FREEZE, 2) ==
	       JIT_SFX_QUEUE_CAPSULE_APPLIED_FREEZE);
	assert(state.phase == JIT_SFX_QUEUE_CAPSULE_FROZEN);
	assert(state.observed_epoch == 2 && state.arm_epoch == 1 && state.freeze_epoch == 2);
	assert(state.apply(JIT_SFX_QUEUE_CAPSULE_ARM, 3) == JIT_SFX_QUEUE_CAPSULE_APPLIED_ARM);
	assert(state.phase == JIT_SFX_QUEUE_CAPSULE_ARMED);
	assert(state.arm_epoch == 3 && state.freeze_epoch == 0);
}

static void test_fail_loud_requests()
{
	JitSfxQueueCapsuleState state;
	assert(state.apply(JIT_SFX_QUEUE_CAPSULE_FREEZE, 1) ==
	       JIT_SFX_QUEUE_CAPSULE_ERROR_MISSING_ARM);
	assert(state.phase == JIT_SFX_QUEUE_CAPSULE_IDLE && state.observed_epoch == 1);
	assert(strcmp(jit_sfx_queue_capsule_result_name(
	       JIT_SFX_QUEUE_CAPSULE_ERROR_MISSING_ARM), "missing-arm") == 0);
	/* A rejected request is consumed; it cannot silently apply after state changes. */
	assert(state.apply(JIT_SFX_QUEUE_CAPSULE_ARM, 1) ==
	       JIT_SFX_QUEUE_CAPSULE_ERROR_STALE_EPOCH);
	assert(state.apply(JIT_SFX_QUEUE_CAPSULE_ARM, 2) == JIT_SFX_QUEUE_CAPSULE_APPLIED_ARM);
	assert(state.apply(JIT_SFX_QUEUE_CAPSULE_ARM, 3) ==
	       JIT_SFX_QUEUE_CAPSULE_ERROR_ALREADY_ARMED);
	assert(state.observed_epoch == 3 && state.arm_epoch == 2);
	assert(state.apply(JIT_SFX_QUEUE_CAPSULE_FREEZE, 2) ==
	       JIT_SFX_QUEUE_CAPSULE_ERROR_STALE_EPOCH);

	JitSfxQueueCapsuleState malformed;
	assert(malformed.apply(JIT_SFX_QUEUE_CAPSULE_ARM, 0) ==
	       JIT_SFX_QUEUE_CAPSULE_ERROR_INVALID_EPOCH);
	assert(malformed.apply(99, 4) == JIT_SFX_QUEUE_CAPSULE_ERROR_INVALID_ACTION);
	assert(malformed.observed_epoch == 4);
	assert(!jit_sfx_queue_capsule_result_ok(JIT_SFX_QUEUE_CAPSULE_ERROR_INVALID_ACTION));
	assert(jit_sfx_queue_capsule_result_ok(JIT_SFX_QUEUE_CAPSULE_APPLIED_FREEZE));
}

static void test_bounded_queue_serialization()
{
	assert(JIT_SFX_QUEUE_CAPSULE_QUEUE_BYTES == 350 * 0x20);
	size_t offset = 0;
	assert(jit_sfx_queue_capsule_entry_offset(0, &offset) && offset == 0);
	assert(jit_sfx_queue_capsule_entry_offset(349, &offset) && offset == 0x2ba0);
	assert(!jit_sfx_queue_capsule_entry_offset(350, &offset));
	assert(!jit_sfx_queue_capsule_entry_offset(0, NULL));
	size_t entry = 0;
	assert(jit_sfx_queue_capsule_entry_for_offset(0x2ba0, &entry) && entry == 349);
	assert(!jit_sfx_queue_capsule_entry_for_offset(1, &entry));
	assert(!jit_sfx_queue_capsule_entry_for_offset(0x2bc0, &entry));
	uint32_t queue_base = 0;
	assert(jit_sfx_queue_capsule_queue_base(0x12341f68, 0x40, &queue_base));
	assert(queue_base == 0x12341f28);
	assert(!jit_sfx_queue_capsule_queue_base(0x12341f69, 0x41, &queue_base));
	assert(!jit_sfx_queue_capsule_queue_base(0x10, 0x20, &queue_base));

	uint8_t queue[JIT_SFX_QUEUE_CAPSULE_QUEUE_BYTES];
	char hex[JIT_SFX_QUEUE_CAPSULE_HEX_BYTES];
	for (size_t i = 0; i < sizeof(queue); i++) queue[i] = (uint8_t)i;
	assert(jit_sfx_queue_capsule_encode_hex(queue, sizeof(queue), hex, sizeof(hex)));
	assert(strlen(hex) == sizeof(queue) * 2);
	assert(strncmp(hex, "00010203", 8) == 0);
	assert(strcmp(hex + strlen(hex) - 8, "bcbdbebf") == 0);

	char short_out[JIT_SFX_QUEUE_CAPSULE_HEX_BYTES - 1];
	short_out[0] = 'x';
	assert(!jit_sfx_queue_capsule_encode_hex(queue, sizeof(queue), short_out, sizeof(short_out)));
	assert(short_out[0] == '\0');
	hex[0] = 'x';
	assert(!jit_sfx_queue_capsule_encode_hex(queue, sizeof(queue) - 1, hex, sizeof(hex)));
	assert(hex[0] == '\0');
}

int main()
{
	test_epoch_transitions();
	test_fail_loud_requests();
	test_bounded_queue_serialization();
	puts("jit-sfx-queue-capsule-state: PASS");
	return 0;
}
