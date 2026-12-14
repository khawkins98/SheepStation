/*
 *  audio_awacs_dispatch.h - Pure planning, classification, and wrapper helpers
 *  for NewWorld native AWACS PlaySourceBuffer callbacks (#992, #3573).
 *
 *  Standalone-testable (no cpu_emulation.h or sysdeps.h dependency); tested
 *  offline via `make -C SheepShaver audio-awacs-dispatch-test`.
 */

#ifndef AUDIO_AWACS_DISPATCH_H
#define AUDIO_AWACS_DISPATCH_H

#include <cstddef>
#include <cstdint>

enum {
	AUDIO_AWACS_SCD_FORMAT = 4,
	AUDIO_AWACS_SCD_NUM_CHANNELS = 8,
	AUDIO_AWACS_SCD_SAMPLE_SIZE = 10,
	AUDIO_AWACS_SCD_SAMPLE_RATE = 12,
	AUDIO_AWACS_SCD_SAMPLE_COUNT = 16,
	AUDIO_AWACS_SCD_BUFFER = 20,

	AUDIO_AWACS_PB_SCD_OFFSET = 4,
	AUDIO_AWACS_PB_MORE_RTN_OFFSET = 48,
	AUDIO_AWACS_PB_COMPLETION_RTN_OFFSET = 52,
	AUDIO_AWACS_PB_REFCON_OFFSET = 56,
	AUDIO_AWACS_PB_RESULT_OFFSET = 60,
	AUDIO_AWACS_PB_MIN_BYTES = 62,

	AUDIO_AWACS_REFILL_WRAPPER_MAX = 64,
	AUDIO_AWACS_68K_WRAPPER_BYTES = 60,
	AUDIO_AWACS_PPC_WRAPPER_WORDS = 23,
};

static constexpr uint32_t AUDIO_AWACS_REFILL_EMUL_TAG = 0x4e534152u;     // 'NSAR'
static constexpr uint32_t AUDIO_AWACS_REFILL_EMPTY_TAG = 0x4e534145u;    // 'NSAE'
static constexpr uint32_t AUDIO_AWACS_COMPLETION_EMUL_TAG = 0x4e534143u; // 'NSAC'
static constexpr uint32_t AUDIO_AWACS_COMPLETION_EMPTY_TAG = 0x4e534144u; // 'NSAD'

static inline void audio_awacs_store_be16(uint8_t *p, uint16_t value)
{
	p[0] = uint8_t(value >> 8);
	p[1] = uint8_t(value);
}

static inline void audio_awacs_store_be32(uint8_t *p, uint32_t value)
{
	p[0] = uint8_t(value >> 24);
	p[1] = uint8_t(value >> 16);
	p[2] = uint8_t(value >> 8);
	p[3] = uint8_t(value);
}

static inline uint16_t audio_awacs_get_be16(const uint8_t *p)
{
	return (uint16_t(p[0]) << 8) | uint16_t(p[1]);
}

static inline uint32_t audio_awacs_get_be32(const uint8_t *p)
{
	return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) |
	       (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}

struct AudioAwacsMemoryOps {
	bool paged_mmu_active = false;
	uint32_t min_valid_addr = 0x100u;
	uint32_t ram_base = 0;
	uint32_t ram_size = 0;
	uint32_t rom_base = 0;
	uint32_t rom_area_size = 0;
	uint32_t sheepmem_base = 0;
	uint32_t sheepmem_size = 0;
	void *ctx = nullptr;
	bool (*is_readable_page)(void *ctx, uint32_t addr, uint32_t len) = nullptr;
	bool (*is_writable_page)(void *ctx, uint32_t addr, uint32_t len) = nullptr;
	bool (*read_bytes)(void *ctx, uint32_t addr, void *out, uint32_t len) = nullptr;
};

static inline bool audio_awacs_span_inside(uint32_t base, uint32_t size,
                                           uint32_t addr, uint32_t len)
{
	if (size == 0 || len == 0)
		return false;
	const uint64_t end = uint64_t(addr) + uint64_t(len);
	const uint64_t region_end = uint64_t(base) + uint64_t(size);
	return addr >= base && end <= region_end;
}

static inline bool audio_awacs_span_ok(uint32_t addr, uint32_t len, bool write,
                                       const AudioAwacsMemoryOps &ops)
{
	if (len == 0 || addr == 0)
		return false;
	const uint32_t min_valid = ops.min_valid_addr ? ops.min_valid_addr : 0x100u;
	if (addr < min_valid)
		return false;
	const uint64_t end = uint64_t(addr) + uint64_t(len);
	if (end > UINT64_C(0x100000000))
		return false;

	if (!ops.paged_mmu_active) {
		// Why: before paged MMU is active, vm_guest_buffer_host_access_ex() returns
		// VMGB_SERVED_FLAT_NO_MMU even for unbacked addresses (e.g. 68k opcode
		// words like 0x4e560000). Require explicit containment in RAM, ROM (read-only),
		// or SheepMem first so unmapped pointers fail closed instead of SIGSEGVing.
		const uint32_t ram_floor = ops.ram_base > min_valid ? ops.ram_base : min_valid;
		const bool in_ram = ops.ram_size > (ram_floor - ops.ram_base) &&
		    addr >= ram_floor && end <= uint64_t(ops.ram_base) + uint64_t(ops.ram_size);
		const bool in_rom = !write &&
		    audio_awacs_span_inside(ops.rom_base, ops.rom_area_size, addr, len);
		const bool in_sheepmem =
		    audio_awacs_span_inside(ops.sheepmem_base, ops.sheepmem_size, addr, len);
		if (!in_ram && !in_rom && !in_sheepmem)
			return false;
		if (!write && !ops.is_readable_page)
			return true;
		if (write && !ops.is_writable_page)
			return true;
	}

	// Why: under VM-on (paged MMU), valid logical addresses >= RAMBase + RAMSize
	// and multi-page SoundParamBlock/RoutineDescriptor spans crossing discontiguous
	// physical frames are valid in the guest MMU. Validate every 4 KiB page chunk
	// individually instead of rejecting >= RAMSize or assuming physical contiguity.
	uint64_t cur = addr;
	while (cur < end) {
		const uint64_t page_end = (cur & ~UINT64_C(0xfff)) + 0x1000u;
		const uint32_t chunk = uint32_t((page_end < end ? page_end : end) - cur);
		const bool ok = write
		    ? (ops.is_writable_page && ops.is_writable_page(ops.ctx, uint32_t(cur), chunk))
		    : (ops.is_readable_page && ops.is_readable_page(ops.ctx, uint32_t(cur), chunk));
		if (!ok)
			return false;
		cur = page_end;
	}
	return true;
}

static inline bool audio_awacs_read_bytes(uint32_t addr, void *out, uint32_t len,
                                          const AudioAwacsMemoryOps &ops)
{
	if (!out || !ops.read_bytes || !audio_awacs_span_ok(addr, len, false, ops))
		return false;
	uint8_t *dst = static_cast<uint8_t *>(out);
	uint64_t cur = addr;
	const uint64_t end = uint64_t(addr) + uint64_t(len);
	while (cur < end) {
		const uint64_t page_end = (cur & ~UINT64_C(0xfff)) + 0x1000u;
		const uint32_t chunk = uint32_t((page_end < end ? page_end : end) - cur);
		if (!ops.read_bytes(ops.ctx, uint32_t(cur), dst, chunk))
			return false;
		dst += chunk;
		cur = page_end;
	}
	return true;
}

static inline bool audio_awacs_read_be16(uint32_t addr, uint16_t *out,
                                         const AudioAwacsMemoryOps &ops)
{
	uint8_t buf[2];
	if (!out || !audio_awacs_read_bytes(addr, buf, sizeof(buf), ops))
		return false;
	*out = audio_awacs_get_be16(buf);
	return true;
}

static inline bool audio_awacs_read_be32(uint32_t addr, uint32_t *out,
                                         const AudioAwacsMemoryOps &ops)
{
	uint8_t buf[4];
	if (!out || !audio_awacs_read_bytes(addr, buf, sizeof(buf), ops))
		return false;
	*out = audio_awacs_get_be32(buf);
	return true;
}

enum class AudioAwacsCallbackKind {
	None = 0,
	Invalid,
	Raw68k,
	PpcTVector,
	MixedModeRD,
};

struct AudioAwacsCallbackInfo {
	AudioAwacsCallbackKind kind = AudioAwacsCallbackKind::Invalid;
	uint32_t head[2] = {0, 0};
	bool rd_has_simple_ppc_tvector = false;
	uint32_t tvector_addr = 0;
	uint32_t ppc_code = 0;
	uint32_t ppc_toc = 0;
};

static inline AudioAwacsCallbackKind audio_awacs_classify_callback(
    uint32_t addr, const AudioAwacsMemoryOps &ops, AudioAwacsCallbackInfo *out)
{
	AudioAwacsCallbackInfo info;
	if (addr == 0) {
		info.kind = AudioAwacsCallbackKind::None;
		if (out)
			*out = info;
		return info.kind;
	}
	if (!audio_awacs_read_be32(addr, &info.head[0], ops) ||
	    !audio_awacs_read_be32(addr + 4, &info.head[1], ops)) {
		info.kind = AudioAwacsCallbackKind::Invalid;
		if (out)
			*out = info;
		return info.kind;
	}

	const uint32_t w0 = info.head[0];
	const uint32_t w1 = info.head[1];

	// Mixed Mode RoutineDescriptor opens with the 0xAAFE A-trap word.
	if ((w0 >> 16) == 0xAAFEu) {
		info.kind = AudioAwacsCallbackKind::MixedModeRD;
		uint8_t rd[32];
		if (audio_awacs_read_bytes(addr, rd, sizeof(rd), ops)) {
			// RoutineDescriptor layout: routineCount@+10, ISA@+17 (1=PPC),
			// routineFlags@+18, procDescriptor@+20. Non-dispatched RDs encode
			// routineCount == 0 for one inline RoutineRecord.
			const uint16_t routine_count = audio_awacs_get_be16(rd + 10);
			const uint8_t isa = rd[17];
			const uint16_t routine_flags = audio_awacs_get_be16(rd + 18);
			const uint32_t proc_descriptor = audio_awacs_get_be32(rd + 20);
			if (routine_count == 0 && isa == 1 && (routine_flags & 0x03u) == 0 &&
			    proc_descriptor != 0) {
				uint32_t code = 0;
				uint32_t toc = 0;
				uint32_t insn0 = 0;
				if (audio_awacs_read_be32(proc_descriptor, &code, ops) &&
				    audio_awacs_read_be32(proc_descriptor + 4, &toc, ops) &&
				    (code & 3u) == 0 && (toc & 3u) == 0 && code >= 0x4000u &&
				    audio_awacs_read_be32(code, &insn0, ops) && insn0 != 0 &&
				    (toc == 0 || (toc >= 0x4000u && audio_awacs_span_ok(toc, 4, false, ops)))) {
					info.rd_has_simple_ppc_tvector = true;
					info.tvector_addr = proc_descriptor;
					info.ppc_code = code;
					info.ppc_toc = toc;
				}
			}
		}
		if (out)
			*out = info;
		return info.kind;
	}

	// Bare PowerPC TVector {code, toc} without a 0xAAFE wrapper. Reject known
	// 68k prologue/epilogue opcodes and require 4-byte aligned, readable target
	// instruction storage so raw 68k code is not misclassified as a TVector.
	const uint16_t hi16 = uint16_t(w0 >> 16);
	const bool looks_like_68k_prologue =
	    (hi16 == 0x4e56u || hi16 == 0x48e7u || hi16 == 0x4e75u || hi16 == 0x4e74u);
	if (!looks_like_68k_prologue && (w0 & 3u) == 0 && (w1 & 3u) == 0 && w0 >= 0x4000u) {
		uint32_t insn0 = 0;
		if (audio_awacs_read_be32(w0, &insn0, ops) && insn0 != 0 &&
		    (w1 == 0 || (w1 >= 0x4000u && audio_awacs_span_ok(w1, 4, false, ops)))) {
			info.kind = AudioAwacsCallbackKind::PpcTVector;
			info.tvector_addr = addr;
			info.ppc_code = w0;
			info.ppc_toc = w1;
			if (out)
				*out = info;
			return info.kind;
		}
	}

	info.kind = AudioAwacsCallbackKind::Raw68k;
	if (out)
		*out = info;
	return info.kind;
}

// Encode a 60-byte 68k Pascal SoundParamProcPtr wrapper (aligned with NOP pad).
// Why clr.w -(sp) + tst.w d0 + bne.s +6: Classic 68k Pascal Boolean returns use
// a 2-byte stack slot where the callee may write only the high byte (move.b) or
// the full word (move.w). Clearing both bytes first makes tst.w d0 exact for
// both conventions and lets false returns branch to tag_false ('NSAE') instead
// of double-enqueueing stale fields in a reused SoundParamBlock.
static inline void audio_awacs_encode_68k_wrapper(
    uint8_t out[AUDIO_AWACS_68K_WRAPPER_BYTES],
    uint32_t original,
    uint32_t tag_true,
    uint32_t tag_false,
    uint16_t emul_op)
{
	const uint8_t tmpl[AUDIO_AWACS_68K_WRAPPER_BYTES] = {
		0x4e, 0x56, 0xff, 0xf8,                 // +0:  link.w a6,#-8 (raw-68k head)
		0x48, 0xe7, 0x00, 0x18,                 // +4:  movem.l a3-a4,-(sp)
		0x42, 0x67,                             // +8:  clr.w -(sp) (clean Boolean slot)
		0x2f, 0x2e, 0x00, 0x08,                 // +10: move.l 8(a6),-(sp) (PB**)
		0x4e, 0xb9, 0x00, 0x00, 0x00, 0x00,     // +14: jsr original (+16)
		0x30, 0x1f,                             // +20: move.w (sp)+,d0
		0x3d, 0x40, 0x00, 0x0c,                 // +22: move.w d0,12(a6) (caller result)
		0x26, 0x7c, 0x00, 0x00, 0x00, 0x00,     // +26: movea.l #tag_true,a3 (+28)
		0x4a, 0x40,                             // +32: tst.w d0
		0x66, 0x06,                             // +34: bne.s +6 (skip tag_false)
		0x26, 0x7c, 0x00, 0x00, 0x00, 0x00,     // +36: movea.l #tag_false,a3 (+38)
		0x28, 0x6e, 0x00, 0x08,                 // +42: movea.l 8(a6),a4 (PB**)
		uint8_t(emul_op >> 8), uint8_t(emul_op),// +46: M68K_EMUL_OP_AUDIO_DISPATCH
		0x4c, 0xdf, 0x18, 0x00,                 // +48: movem.l (sp)+,a3-a4
		0x4e, 0x5e,                             // +52: unlk a6
		0x4e, 0x74, 0x00, 0x04,                 // +54: rtd #4
		0x4e, 0x71                              // +58: nop (4-byte alignment pad)
	};
	for (size_t i = 0; i < AUDIO_AWACS_68K_WRAPPER_BYTES; ++i)
		out[i] = tmpl[i];
	audio_awacs_store_be32(out + 16, original);
	audio_awacs_store_be32(out + 28, tag_true);
	audio_awacs_store_be32(out + 38, tag_false);
}

// Encode a 23-word PowerOpen/CFM PPC wrapper for a TVector {code, toc}.
// Saves LR/RTOC/r3 in a 64-byte frame, invokes code with r2=toc and r3=pb_cell,
// notifies native_op_word (FN=0) with r3=tag, r4=pb_cell, r5=ret_val, then
// restores the callback's return value into r3 and returns via blr.
static inline void audio_awacs_encode_ppc_wrapper(
    uint32_t out_words[AUDIO_AWACS_PPC_WRAPPER_WORDS],
    uint32_t code,
    uint32_t toc,
    uint32_t tag,
    uint32_t native_op_word)
{
	out_words[0]  = 0x7c0802a6u;                                // mflr r0
	out_words[1]  = 0x90010008u;                                // stw r0,8(r1)
	out_words[2]  = 0x9421ffc0u;                                // stwu r1,-64(r1)
	out_words[3]  = 0x90410014u;                                // stw r2,20(r1)
	out_words[4]  = 0x90610020u;                                // stw r3,32(r1)
	out_words[5]  = 0x3d800000u | (code >> 16);                 // lis r12,code@h
	out_words[6]  = 0x618c0000u | (code & 0xffffu);             // ori r12,r12,code@l
	out_words[7]  = 0x3c400000u | (toc >> 16);                  // lis r2,toc@h
	out_words[8]  = 0x60420000u | (toc & 0xffffu);              // ori r2,r2,toc@l
	out_words[9]  = 0x7d8903a6u;                                // mtctr r12
	out_words[10] = 0x4e800421u;                                // bctrl
	out_words[11] = 0x90610024u;                                // stw r3,36(r1)
	out_words[12] = 0x3c600000u | (tag >> 16);                  // lis r3,tag@h
	out_words[13] = 0x60630000u | (tag & 0xffffu);              // ori r3,r3,tag@l
	out_words[14] = 0x80810020u;                                // lwz r4,32(r1)
	out_words[15] = 0x80a10024u;                                // lwz r5,36(r1)
	out_words[16] = native_op_word;                             // NATIVE_AUDIO_REFILL (FN=0)
	out_words[17] = 0x80610024u;                                // lwz r3,36(r1)
	out_words[18] = 0x80410014u;                                // lwz r2,20(r1)
	out_words[19] = 0x80010048u;                                // lwz r0,72(r1)
	out_words[20] = 0x7c0803a6u;                                // mtlr r0
	out_words[21] = 0x38210040u;                                // addi r1,r1,64
	out_words[22] = 0x4e800020u;                                // blr
}

enum class AudioAwacsPlayDecision {
	DelegateHle = 0,
	PassthroughRaw,
	RejectInvalid,
	EnqueueOneShot,
	WrapAndResumeNative,
};

struct AudioAwacsPlayPlan {
	AudioAwacsPlayDecision decision = AudioAwacsPlayDecision::RejectInvalid;
	uint32_t frames = 0;
	uint32_t buffer = 0;
	uint32_t more_rtn = 0;
	uint32_t completion_rtn = 0;
	bool enqueue_initial = false;
	bool wrap_more = false;
	bool wrap_completion = false;
};

static inline AudioAwacsPlayPlan audio_awacs_plan_play_source_buffer(
    uint32_t candidate,
    bool refill_enabled,
    bool passthrough_enabled,
    bool full_hle_enabled,
    const AudioAwacsMemoryOps &ops)
{
	AudioAwacsPlayPlan plan;
	if (full_hle_enabled) {
		plan.decision = AudioAwacsPlayDecision::DelegateHle;
		return plan;
	}
	if (passthrough_enabled) {
		plan.decision = AudioAwacsPlayDecision::PassthroughRaw;
		return plan;
	}
	if (!audio_awacs_span_ok(candidate, AUDIO_AWACS_PB_MIN_BYTES, false, ops) ||
	    !audio_awacs_read_be32(candidate + AUDIO_AWACS_PB_SCD_OFFSET + AUDIO_AWACS_SCD_SAMPLE_COUNT,
	                           &plan.frames, ops) ||
	    !audio_awacs_read_be32(candidate + AUDIO_AWACS_PB_SCD_OFFSET + AUDIO_AWACS_SCD_BUFFER,
	                           &plan.buffer, ops) ||
	    !audio_awacs_read_be32(candidate + AUDIO_AWACS_PB_MORE_RTN_OFFSET,
	                           &plan.more_rtn, ops) ||
	    !audio_awacs_read_be32(candidate + AUDIO_AWACS_PB_COMPLETION_RTN_OFFSET,
	                           &plan.completion_rtn, ops)) {
		plan.decision = AudioAwacsPlayDecision::RejectInvalid;
		return plan;
	}

	if (!refill_enabled || (plan.more_rtn == 0 && plan.completion_rtn == 0)) {
		plan.decision = AudioAwacsPlayDecision::EnqueueOneShot;
		return plan;
	}

	// Any callback-bearing SoundParamBlock (empty moreRtn, pre-filled moreRtn,
	// or completionRtn-only) must stay with the native AWACS component so
	// callbacks execute at authentic Sound Manager cadence; pre-filled initial
	// PCM (frames > 0 && buffer != 0) is also mirrored to SDL once at submit.
	plan.decision = AudioAwacsPlayDecision::WrapAndResumeNative;
	plan.enqueue_initial = (plan.frames != 0 && plan.buffer != 0);
	plan.wrap_more = (plan.more_rtn != 0);
	plan.wrap_completion = (plan.completion_rtn != 0);
	return plan;
}

struct AudioAwacsCallbackStats {
	uint64_t refill_calls = 0;
	uint64_t yielded_calls = 0;
	uint64_t empty_calls = 0;
	uint64_t completion_calls = 0;
};

struct AudioAwacsCallbackRewrapOps {
	void *ctx = nullptr;
	uint32_t (*resolve_wrapper)(void *ctx, uint32_t original, bool is_refill) = nullptr;
	bool (*write_be32)(void *ctx, uint32_t addr, uint32_t value) = nullptr;
};

// Re-wrap SoundParamBlock callback fields after a refill callback returns true.
// Sound Manager's built-in SoundParamProcPtr completionRtn (e.g. 0x009ae5ea on
// 9.2.2) populates the next double buffer in-place or via *pb_cell and resets
// pb->completionRtn back to its unwrapped pointer; without re-wrapping, the
// first completion return silently disconnects every later buffer from SDL.
static inline void audio_awacs_rewrap_block_callbacks(
    uint32_t block,
    const AudioAwacsMemoryOps &ops,
    const AudioAwacsCallbackRewrapOps *rewrap)
{
	if (!rewrap || !rewrap->resolve_wrapper || !rewrap->write_be32 ||
	    !audio_awacs_span_ok(block, AUDIO_AWACS_PB_MIN_BYTES, false, ops))
		return;
	const struct {
		uint32_t offset;
		bool is_refill;
	} fields[] = {
		{AUDIO_AWACS_PB_MORE_RTN_OFFSET, true},
		{AUDIO_AWACS_PB_COMPLETION_RTN_OFFSET, false},
	};
	for (const auto &f : fields) {
		const uint32_t field_addr = block + f.offset;
		uint32_t current = 0;
		if (!audio_awacs_read_be32(field_addr, &current, ops) || current == 0)
			continue;
		const uint32_t wrapped = rewrap->resolve_wrapper(rewrap->ctx, current, f.is_refill);
		if (wrapped != 0 && wrapped != current &&
		    audio_awacs_span_ok(field_addr, 4, true, ops)) {
			(void)rewrap->write_be32(rewrap->ctx, field_addr, wrapped);
		}
	}
}

// Handle a wrapped moreRtn or completionRtn EmulOp/NativeOp notification.
// Both callbacks in SoundParamBlock share SoundParamProcPtr semantics:
// returning false ('NSAE'/'NSAD' or bool_result=false) signals end-of-stream
// and must never double-enqueue the stale buffer; returning true ('NSAR'/'NSAC')
// indicates *pb_cell holds refilled PCM to mirror to SDL and whose callback
// pointers may have been reset and must be re-wrapped.
static inline bool audio_awacs_dispatch_callback_op(
    uint32_t tag,
    uint32_t pb_cell,
    bool bool_result_known,
    bool bool_result,
    const AudioAwacsMemoryOps &ops,
    bool (*enqueue_fn)(void *ctx, uint32_t sound_data),
    void *enqueue_ctx,
    AudioAwacsCallbackStats *stats,
    const AudioAwacsCallbackRewrapOps *rewrap = nullptr)
{
	if (tag == AUDIO_AWACS_COMPLETION_EMPTY_TAG) {
		if (stats)
			++stats->completion_calls;
		return true;
	}
	if (tag == AUDIO_AWACS_REFILL_EMPTY_TAG) {
		if (stats) {
			++stats->refill_calls;
			++stats->empty_calls;
		}
		return true;
	}
	const bool is_completion = (tag == AUDIO_AWACS_COMPLETION_EMUL_TAG);
	if (!is_completion && tag != AUDIO_AWACS_REFILL_EMUL_TAG)
		return false;

	if (stats) {
		if (is_completion)
			++stats->completion_calls;
		else
			++stats->refill_calls;
	}
	if (bool_result_known && !bool_result) {
		if (stats && !is_completion)
			++stats->empty_calls;
		return true;
	}
	uint32_t block = 0;
	if (!audio_awacs_read_be32(pb_cell, &block, ops) || block == 0) {
		if (stats && !is_completion)
			++stats->empty_calls;
		return true;
	}
	audio_awacs_rewrap_block_callbacks(block, ops, rewrap);
	const uint32_t sound_data = block + AUDIO_AWACS_PB_SCD_OFFSET;
	uint32_t frames = 0;
	uint32_t buffer = 0;
	if (!audio_awacs_span_ok(sound_data, AUDIO_AWACS_SCD_BUFFER + 4, false, ops) ||
	    !audio_awacs_read_be32(sound_data + AUDIO_AWACS_SCD_SAMPLE_COUNT, &frames, ops) ||
	    !audio_awacs_read_be32(sound_data + AUDIO_AWACS_SCD_BUFFER, &buffer, ops) ||
	    frames == 0 || buffer == 0 ||
	    !enqueue_fn || !enqueue_fn(enqueue_ctx, sound_data)) {
		if (stats && !is_completion)
			++stats->empty_calls;
		return true;
	}
	if (stats)
		++stats->yielded_calls;
	return true;
}

// AWACS / Screamer MacRISC codec control and status bitfield constants.
// Provenance: cross-checked against linux/sound/ppc/awacs.h (speaker mute bit 7 = 0x080,
// headphone mute bit 9 = 0x200; bit 8 = 0x100 reserved) and mamedev/mame
// src/mame/apple/awacs_macrisc.cpp (BSD-3-Clause, copyright R. Belmont,
// commit 55d4cd5fd1, which used 0x100 for REGISTER_1_MUTE; status/reg6/reg7 shifts match).
// These pure constants and encode/decode helpers provide offline bitfield verification
// without altering runtime MMIO dispatch.
static constexpr uint32_t AUDIO_AWACS_REGISTER_1_SPEAKER_MUTE = (1u << 7);
static constexpr uint32_t AUDIO_AWACS_REGISTER_1_HEADPHONE_MUTE = (1u << 9);
static constexpr uint32_t AUDIO_AWACS_REGISTER_1_MUTE_MASK =
    (AUDIO_AWACS_REGISTER_1_SPEAKER_MUTE | AUDIO_AWACS_REGISTER_1_HEADPHONE_MUTE);
static constexpr uint32_t AUDIO_AWACS_REGISTER_6_DOZE = (1u << 0);
static constexpr uint32_t AUDIO_AWACS_REGISTER_6_IDLE = (1u << 1);
static constexpr uint32_t AUDIO_AWACS_REGISTER_7_READBACK = (1u << 0);
static constexpr uint32_t AUDIO_AWACS_REGISTER_7_ADDRESS_SHIFT = 1u;

static constexpr uint32_t AUDIO_AWACS_STATUS_CODEC_READY = (1u << 22);
static constexpr uint32_t AUDIO_AWACS_STATUS_REVISION_SHIFT = 12u;
static constexpr uint32_t AUDIO_AWACS_STATUS_MFG_SHIFT = 8u;
static constexpr uint32_t AUDIO_AWACS_STATUS_READBACK_SHIFT = 4u;

static constexpr uint8_t AUDIO_AWACS_REVISION_AWACS = 2u;
static constexpr uint8_t AUDIO_AWACS_REVISION_SCREAMER = 3u;

struct AudioAwacsCodecStatus {
	bool codec_ready = false;
	uint8_t revision = 0;
	uint8_t manufacturer = 0;
	uint8_t readback_data = 0;
};

// Mask each 4-bit status nibble before shifting so out-of-range inputs cannot
// bleed into adjacent AWACS/Screamer status fields.
static inline uint32_t audio_awacs_encode_codec_status(
    bool codec_ready, uint8_t revision, uint8_t manufacturer, uint8_t readback_data)
{
	return (codec_ready ? AUDIO_AWACS_STATUS_CODEC_READY : 0u) |
	       (uint32_t(revision & 0x0fu) << AUDIO_AWACS_STATUS_REVISION_SHIFT) |
	       (uint32_t(manufacturer & 0x0fu) << AUDIO_AWACS_STATUS_MFG_SHIFT) |
	       (uint32_t(readback_data & 0x0fu) << AUDIO_AWACS_STATUS_READBACK_SHIFT);
}

static inline AudioAwacsCodecStatus audio_awacs_decode_codec_status(uint32_t status)
{
	AudioAwacsCodecStatus out;
	out.codec_ready = (status & AUDIO_AWACS_STATUS_CODEC_READY) != 0;
	out.revision = uint8_t((status >> AUDIO_AWACS_STATUS_REVISION_SHIFT) & 0x0fu);
	out.manufacturer = uint8_t((status >> AUDIO_AWACS_STATUS_MFG_SHIFT) & 0x0fu);
	out.readback_data = uint8_t((status >> AUDIO_AWACS_STATUS_READBACK_SHIFT) & 0x0fu);
	return out;
}

static inline uint32_t audio_awacs_encode_reg7_readback(uint8_t reg_addr, bool enable_readback)
{
	return (uint32_t(reg_addr & 0x07u) << AUDIO_AWACS_REGISTER_7_ADDRESS_SHIFT) |
	       (enable_readback ? AUDIO_AWACS_REGISTER_7_READBACK : 0u);
}

static inline uint8_t audio_awacs_decode_reg7_address(uint32_t reg7)
{
	return uint8_t((reg7 >> AUDIO_AWACS_REGISTER_7_ADDRESS_SHIFT) & 0x07u);
}

static inline bool audio_awacs_reg1_is_muted(uint32_t reg1)
{
	return (reg1 & AUDIO_AWACS_REGISTER_1_MUTE_MASK) != 0;
}

static inline bool audio_awacs_reg6_is_low_power(uint32_t reg6)
{
	return (reg6 & (AUDIO_AWACS_REGISTER_6_DOZE | AUDIO_AWACS_REGISTER_6_IDLE)) != 0;
}

#endif // AUDIO_AWACS_DISPATCH_H
