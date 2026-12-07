#ifndef JIT_SFX_QUEUE_PROBE_H
#define JIT_SFX_QUEUE_PROBE_H

#include <stdint.h>
#include <string.h>

static const uint32_t JIT_SFX_QUEUE_PROBE_OPCODE = 0x7c0628aeu;
static const uint32_t JIT_SFX_QUEUE_PROBE_PREV = 0x38a51f28u;
static const uint32_t JIT_SFX_QUEUE_PROBE_NEXT = 0x28000000u;
static const uint32_t JIT_SFX_QUEUE_PROBE_NEXT2 = 0x4182000cu;
static const uint32_t JIT_SFX_QUEUE_PEF_OFFSET = 0x00243b80u;
static const uint32_t JIT_SFX_QUEUE_BASE_OFFSET = 0x00041f28u;
static const uint32_t JIT_SFX_PROCESS_OPCODE = 0x38e00000u;
static const uint32_t JIT_SFX_PROCESS_NEXT = 0x7ce43b78u;
static const uint32_t JIT_SFX_PROCESS_NEXT2 = 0x3800015eu;
static const uint32_t JIT_SFX_PROCESS_NEXT3 = 0x7c0903a6u;
static const uint32_t JIT_SFX_PROCESS_PEF_OFFSET = 0x00243af0u;

static inline bool jit_sfx_queue_probe_env_enabled(const char *value)
{
	return value && strcmp(value, "1") == 0;
}

static inline bool jit_sfx_queue_probe_site_matches(uint32_t opcode,
	uint32_t prev, uint32_t next, uint32_t next2)
{
	return opcode == JIT_SFX_QUEUE_PROBE_OPCODE &&
		prev == JIT_SFX_QUEUE_PROBE_PREV &&
		next == JIT_SFX_QUEUE_PROBE_NEXT &&
		next2 == JIT_SFX_QUEUE_PROBE_NEXT2;
}

static inline bool jit_sfx_process_probe_site_matches(uint32_t opcode,
	uint32_t next, uint32_t next2, uint32_t next3)
{
	return opcode == JIT_SFX_PROCESS_OPCODE &&
		next == JIT_SFX_PROCESS_NEXT &&
		next2 == JIT_SFX_PROCESS_NEXT2 &&
		next3 == JIT_SFX_PROCESS_NEXT3;
}

static inline uint32_t jit_sfx_queue_probe_slot(uint32_t r4)
{
	return r4 >> 5;
}

static inline uint32_t jit_sfx_queue_probe_ea(uint32_t r4, uint32_t r6)
{
	return r6 + JIT_SFX_QUEUE_BASE_OFFSET + r4;
}

static inline uint32_t jit_sfx_queue_probe_r6(uint32_t r4, uint32_t ea)
{
	return ea - JIT_SFX_QUEUE_BASE_OFFSET - r4;
}

#endif
