#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <vector>

#include "audio_awacs_dispatch.h"

namespace {

struct MockPage {
	std::vector<uint8_t> bytes;
	bool writable = true;
};

struct MockGuestMemory {
	bool paged_mmu_active = false;
	uint32_t ram_base = 0;
	uint32_t ram_size = 0x01000000u; // 16 MiB RAM in tests
	uint32_t rom_base = 0x50000000u;
	uint32_t rom_area_size = 0x00400000u;
	uint32_t sheepmem_base = 0x50500000u;
	uint32_t sheepmem_size = 0x00080000u;
	std::map<uint32_t, MockPage> pages;

	void map_page(uint32_t page_base, bool writable = true)
	{
		MockPage &p = pages[page_base & ~0xfffu];
		if (p.bytes.empty())
			p.bytes.assign(4096, 0);
		p.writable = writable;
	}

	void write_bytes(uint32_t addr, const void *data, size_t len)
	{
		const uint8_t *src = static_cast<const uint8_t *>(data);
		for (size_t i = 0; i < len; ++i) {
			const uint32_t cur = addr + uint32_t(i);
			const uint32_t page = cur & ~0xfffu;
			auto it = pages.find(page);
			if (it == pages.end()) {
				map_page(page, true);
				it = pages.find(page);
			}
			it->second.bytes[cur & 0xfffu] = src[i];
		}
	}

	void write_be16(uint32_t addr, uint16_t v)
	{
		uint8_t buf[2];
		audio_awacs_store_be16(buf, v);
		write_bytes(addr, buf, sizeof(buf));
	}

	void write_be32(uint32_t addr, uint32_t v)
	{
		uint8_t buf[4];
		audio_awacs_store_be32(buf, v);
		write_bytes(addr, buf, sizeof(buf));
	}

	static bool is_readable_cb(void *ctx, uint32_t addr, uint32_t len)
	{
		auto *self = static_cast<MockGuestMemory *>(ctx);
		const uint64_t end = uint64_t(addr) + uint64_t(len);
		if (end > ((uint64_t(addr) & ~UINT64_C(0xfff)) + 0x1000u))
			return false;
		return self->pages.find(addr & ~0xfffu) != self->pages.end();
	}

	static bool is_writable_cb(void *ctx, uint32_t addr, uint32_t len)
	{
		auto *self = static_cast<MockGuestMemory *>(ctx);
		const uint64_t end = uint64_t(addr) + uint64_t(len);
		if (end > ((uint64_t(addr) & ~UINT64_C(0xfff)) + 0x1000u))
			return false;
		auto it = self->pages.find(addr & ~0xfffu);
		return it != self->pages.end() && it->second.writable;
	}

	static bool read_bytes_cb(void *ctx, uint32_t addr, void *out, uint32_t len)
	{
		auto *self = static_cast<MockGuestMemory *>(ctx);
		if (!is_readable_cb(ctx, addr, len))
			return false;
		const auto &page = self->pages.at(addr & ~0xfffu);
		std::memcpy(out, page.bytes.data() + (addr & 0xfffu), len);
		return true;
	}

	static bool write_be32_cb(void *ctx, uint32_t addr, uint32_t value)
	{
		auto *self = static_cast<MockGuestMemory *>(ctx);
		if (!is_writable_cb(ctx, addr, 4))
			return false;
		self->write_be32(addr, value);
		return true;
	}

	AudioAwacsMemoryOps ops()
	{
		AudioAwacsMemoryOps o;
		o.paged_mmu_active = paged_mmu_active;
		o.min_valid_addr = 0x100u;
		o.ram_base = ram_base;
		o.ram_size = ram_size;
		o.rom_base = rom_base;
		o.rom_area_size = rom_area_size;
		o.sheepmem_base = sheepmem_base;
		o.sheepmem_size = sheepmem_size;
		o.ctx = this;
		o.is_readable_page = is_readable_cb;
		o.is_writable_page = is_writable_cb;
		o.read_bytes = read_bytes_cb;
		return o;
	}
};

struct EnqueueRecorder {
	std::vector<uint32_t> sound_datas;
	bool next_result = true;

	static bool cb(void *ctx, uint32_t sound_data)
	{
		auto *self = static_cast<EnqueueRecorder *>(ctx);
		self->sound_datas.push_back(sound_data);
		return self->next_result;
	}
};

#define CHECK(cond) do { \
	if (!(cond)) { \
		std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
		return false; \
	} \
} while (0)

bool test_memory_bounds_vm_off_and_vm_on()
{
	MockGuestMemory mem;
	mem.paged_mmu_active = false;
	mem.map_page(0x00001000u, true);
	mem.map_page(0x50000000u, false); // ROM
	mem.map_page(0x50500000u, true);  // SheepMem
	mem.map_page(0x102d5000u, true);  // Above RAMSize (unmapped for !paged_mmu)
	mem.write_be32(0x00001000u, 0x12345678u);
	mem.write_be32(0x102d5000u, 0xdeadbeefu);

	const AudioAwacsMemoryOps off_ops = mem.ops();
	CHECK(!audio_awacs_span_ok(0, 4, false, off_ops));
	CHECK(!audio_awacs_span_ok(0x80u, 4, false, off_ops));
	CHECK(!audio_awacs_span_ok(0xfffffffeu, 4, false, off_ops));
	CHECK(!audio_awacs_span_ok(0x4e560000u, 8, false, off_ops));
	CHECK(!audio_awacs_span_ok(0x102d5000u, 4, false, off_ops));
	CHECK(audio_awacs_span_ok(0x00001000u, 4, false, off_ops));
	CHECK(audio_awacs_span_ok(0x00001000u, 4, true, off_ops));
	CHECK(audio_awacs_span_ok(0x50000000u, 4, false, off_ops));
	CHECK(!audio_awacs_span_ok(0x50000000u, 4, true, off_ops));
	CHECK(audio_awacs_span_ok(0x50500000u, 60, true, off_ops));

	// Under VM-on, valid logical addresses >= RAMSize and discontiguous
	// page-crossing structs succeed, while unmapped second pages fail closed.
	mem.paged_mmu_active = true;
	mem.map_page(0x102dffe0u, true);
	mem.map_page(0x102e0000u, true);
	mem.write_be32(0x102dfffcu, 0xcafebabeu);
	mem.write_be32(0x102e0000u, 0xfeedfaceu);
	const AudioAwacsMemoryOps on_ops = mem.ops();

	CHECK(audio_awacs_span_ok(0x102d5000u, 4, false, on_ops));
	CHECK(audio_awacs_span_ok(0x102dffe0u, AUDIO_AWACS_PB_MIN_BYTES, false, on_ops));
	uint32_t val = 0;
	CHECK(audio_awacs_read_be32(0x102dfffcu, &val, on_ops) && val == 0xcafebabeu);
	CHECK(audio_awacs_read_be32(0x102dfffdu, &val, on_ops) && val == 0xfebabefeu);
	CHECK(audio_awacs_read_be32(0x102dfffeu, &val, on_ops) && val == 0xbabefeedu);

	// Unmapped second page causes multi-page read/span to fail closed.
	CHECK(!audio_awacs_span_ok(0x102e0fe0u, AUDIO_AWACS_PB_MIN_BYTES, false, on_ops));
	uint8_t buf[AUDIO_AWACS_PB_MIN_BYTES];
	CHECK(!audio_awacs_read_bytes(0x102e0fe0u, buf, sizeof(buf), on_ops));
	return true;
}

bool test_callback_classification()
{
	MockGuestMemory mem;
	mem.paged_mmu_active = true;
	mem.map_page(0x00999000u, true);
	mem.map_page(0x102d5000u, true);
	mem.map_page(0x102d6000u, true);
	mem.map_page(0x102e0000u, true);
	mem.map_page(0x102e1000u, true);

	const AudioAwacsMemoryOps ops = mem.ops();
	AudioAwacsCallbackInfo info;

	// None & Invalid
	CHECK(audio_awacs_classify_callback(0, ops, &info) == AudioAwacsCallbackKind::None);
	CHECK(audio_awacs_classify_callback(0x20000000u, ops, &info) == AudioAwacsCallbackKind::Invalid);

	// Audion raw 68k completionRtn head: 4e560000,48e70338
	mem.write_be32(0x009990eau, 0x4e560000u);
	mem.write_be32(0x009990eeu, 0x48e70338u);
	CHECK(audio_awacs_classify_callback(0x009990eau, ops, &info) == AudioAwacsCallbackKind::Raw68k);
	CHECK(info.head[0] == 0x4e560000u && info.head[1] == 0x48e70338u);

	// Other raw 68k forms: MOVEM.L, MOVEA.L 4(SP),A0, RTS, RTD #4
	mem.write_be32(0x00999100u, 0x48e7c0c0u);
	mem.write_be32(0x00999104u, 0x302f0010u);
	CHECK(audio_awacs_classify_callback(0x00999100u, ops, &info) == AudioAwacsCallbackKind::Raw68k);

	mem.write_be32(0x00999120u, 0x206f0004u);
	mem.write_be32(0x00999124u, 0x4e750000u);
	CHECK(audio_awacs_classify_callback(0x00999120u, ops, &info) == AudioAwacsCallbackKind::Raw68k);

	mem.write_be32(0x00999140u, 0x4e750000u);
	mem.write_be32(0x00999144u, 0x00000000u);
	CHECK(audio_awacs_classify_callback(0x00999140u, ops, &info) == AudioAwacsCallbackKind::Raw68k);

	// Bare PPC TVector {code, toc} above RAMSize
	mem.write_be32(0x102d5000u, 0x7c0802a6u); // mflr r0 at PPC code entry
	mem.write_be32(0x102d6000u, 0x11223344u); // TOC data
	mem.write_be32(0x102e0100u, 0x102d5000u);
	mem.write_be32(0x102e0104u, 0x102d6000u);
	CHECK(audio_awacs_classify_callback(0x102e0100u, ops, &info) == AudioAwacsCallbackKind::PpcTVector);
	CHECK(info.ppc_code == 0x102d5000u && info.ppc_toc == 0x102d6000u && info.tvector_addr == 0x102e0100u);

	// Bare PPC TVector with toc == 0
	mem.write_be32(0x102e0120u, 0x102d5000u);
	mem.write_be32(0x102e0124u, 0x00000000u);
	CHECK(audio_awacs_classify_callback(0x102e0120u, ops, &info) == AudioAwacsCallbackKind::PpcTVector);
	CHECK(info.ppc_code == 0x102d5000u && info.ppc_toc == 0u);

	// Mixed Mode RD (0xAAFE), simple PPC TVector, crossing a page boundary!
	const uint32_t rd_ppc = 0x102e0ff0u; // spans 0x102e0ff0..0x102e100f
	mem.write_be16(rd_ppc + 0, 0xAAFEu);
	mem.write_be16(rd_ppc + 2, 0x0700u);
	mem.write_be32(rd_ppc + 8, 0x00000000u);  // routineCount = 0
	mem.write_be32(rd_ppc + 12, 0x000000b1u); // procInfo
	mem.write_be32(rd_ppc + 16, 0x00010004u); // ISA=1 (PPC), flags=4
	mem.write_be32(rd_ppc + 20, 0x102e0100u); // procDescriptor -> PPC TVector
	CHECK(audio_awacs_classify_callback(rd_ppc, ops, &info) == AudioAwacsCallbackKind::MixedModeRD);
	CHECK(info.rd_has_simple_ppc_tvector);
	CHECK(info.tvector_addr == 0x102e0100u);
	CHECK(info.ppc_code == 0x102d5000u && info.ppc_toc == 0x102d6000u);

	// Mixed Mode RD (0xAAFE), 68k ISA (ISA == 0)
	const uint32_t rd_68k = 0x102e0200u;
	mem.write_be16(rd_68k + 0, 0xAAFEu);
	mem.write_be16(rd_68k + 2, 0x0700u);
	mem.write_be32(rd_68k + 8, 0x00000000u);
	mem.write_be32(rd_68k + 16, 0x00000000u); // ISA=0 (68k)
	mem.write_be32(rd_68k + 20, 0x009990eau);
	CHECK(audio_awacs_classify_callback(rd_68k, ops, &info) == AudioAwacsCallbackKind::MixedModeRD);
	CHECK(!info.rd_has_simple_ppc_tvector);

	// Mixed Mode RD (0xAAFE), dispatched (routineCount > 0)
	const uint32_t rd_disp = 0x102e0240u;
	mem.write_be16(rd_disp + 0, 0xAAFEu);
	mem.write_be16(rd_disp + 2, 0x0700u);
	mem.write_be32(rd_disp + 8, 0x00000002u); // routineCount = 2
	mem.write_be32(rd_disp + 16, 0x00010004u);
	mem.write_be32(rd_disp + 20, 0x102e0100u);
	CHECK(audio_awacs_classify_callback(rd_disp, ops, &info) == AudioAwacsCallbackKind::MixedModeRD);
	CHECK(!info.rd_has_simple_ppc_tvector);

	return true;
}

bool test_wrapper_encoders()
{
	uint8_t m68k[AUDIO_AWACS_68K_WRAPPER_BYTES];
	audio_awacs_encode_68k_wrapper(
		m68k, 0x009990eau,
		AUDIO_AWACS_REFILL_EMUL_TAG, AUDIO_AWACS_REFILL_EMPTY_TAG, 0x712cu);
	CHECK(audio_awacs_get_be32(m68k + 0) == 0x4e56fff8u);  // link.w a6,#-8
	CHECK(audio_awacs_get_be32(m68k + 4) == 0x48e70018u);  // movem.l a3-a4,-(sp)
	CHECK(audio_awacs_get_be16(m68k + 8) == 0x4267u);      // clr.w -(sp)
	CHECK(audio_awacs_get_be32(m68k + 10) == 0x2f2e0008u); // move.l 8(a6),-(sp)
	CHECK(audio_awacs_get_be16(m68k + 14) == 0x4eb9u);     // jsr
	CHECK(audio_awacs_get_be32(m68k + 16) == 0x009990eau);
	CHECK(audio_awacs_get_be16(m68k + 20) == 0x301fu);     // move.w (sp)+,d0
	CHECK(audio_awacs_get_be32(m68k + 22) == 0x3d40000cu); // move.w d0,12(a6)
	CHECK(audio_awacs_get_be16(m68k + 26) == 0x267cu);     // movea.l #tag_true,a3
	CHECK(audio_awacs_get_be32(m68k + 28) == AUDIO_AWACS_REFILL_EMUL_TAG);
	CHECK(audio_awacs_get_be16(m68k + 32) == 0x4a40u);     // tst.w d0
	CHECK(audio_awacs_get_be16(m68k + 34) == 0x6606u);     // bne.s +6
	CHECK(audio_awacs_get_be16(m68k + 36) == 0x267cu);     // movea.l #tag_false,a3
	CHECK(audio_awacs_get_be32(m68k + 38) == AUDIO_AWACS_REFILL_EMPTY_TAG);
	CHECK(audio_awacs_get_be32(m68k + 42) == 0x286e0008u); // movea.l 8(a6),a4
	CHECK(audio_awacs_get_be16(m68k + 46) == 0x712cu);     // M68K_EMUL_OP_AUDIO_DISPATCH
	CHECK(audio_awacs_get_be32(m68k + 48) == 0x4cdf1800u); // movem.l (sp)+,a3-a4
	CHECK(audio_awacs_get_be16(m68k + 52) == 0x4e5eu);     // unlk a6
	CHECK(audio_awacs_get_be32(m68k + 54) == 0x4e740004u); // rtd #4
	CHECK(audio_awacs_get_be16(m68k + 58) == 0x4e71u);     // nop pad

	uint32_t ppc[AUDIO_AWACS_PPC_WRAPPER_WORDS];
	const uint32_t native_op = 0x18000000u | (44u << 6) | 2u;
	audio_awacs_encode_ppc_wrapper(
		ppc, 0x102d9abcu, 0x0080faceu, AUDIO_AWACS_COMPLETION_EMUL_TAG, native_op);
	CHECK(ppc[0] == 0x7c0802a6u);
	CHECK(ppc[1] == 0x90010008u);
	CHECK(ppc[2] == 0x9421ffc0u);
	CHECK(ppc[5] == 0x3d80102du);
	CHECK(ppc[6] == 0x618c9abcu);
	CHECK(ppc[7] == 0x3c400080u);
	CHECK(ppc[8] == 0x6042faceu);
	CHECK(ppc[9] == 0x7d8903a6u);
	CHECK(ppc[10] == 0x4e800421u);
	CHECK(ppc[11] == 0x90610024u);
	CHECK(ppc[12] == 0x3c604e53u);
	CHECK(ppc[13] == 0x60634143u);
	CHECK(ppc[14] == 0x80810020u);
	CHECK(ppc[15] == 0x80a10024u);
	CHECK(ppc[16] == native_op);
	CHECK(ppc[17] == 0x80610024u);
	CHECK(ppc[18] == 0x80410014u);
	CHECK(ppc[19] == 0x80010048u);
	CHECK(ppc[20] == 0x7c0803a6u);
	CHECK(ppc[21] == 0x38210040u);
	CHECK(ppc[22] == 0x4e800020u);
	return true;
}

bool test_play_source_buffer_planning()
{
	MockGuestMemory mem;
	mem.paged_mmu_active = true;
	mem.map_page(0x102dffe0u, true);
	mem.map_page(0x102e0000u, true);
	const uint32_t pb = 0x102dffe0u; // page-crossing SoundParamBlock >= RAMSize
	const AudioAwacsMemoryOps ops = mem.ops();

	// Unreadable / zero / passthrough / full-HLE
	auto p = audio_awacs_plan_play_source_buffer(0, true, false, false, ops);
	CHECK(p.decision == AudioAwacsPlayDecision::RejectInvalid);
	p = audio_awacs_plan_play_source_buffer(pb, true, true, false, ops);
	CHECK(p.decision == AudioAwacsPlayDecision::PassthroughRaw);
	p = audio_awacs_plan_play_source_buffer(pb, true, false, true, ops);
	CHECK(p.decision == AudioAwacsPlayDecision::DelegateHle);

	// 1-shot alert sound: frames > 0, buffer != 0, no callbacks -> EnqueueOneShot
	mem.write_be32(pb + AUDIO_AWACS_PB_SCD_OFFSET + AUDIO_AWACS_SCD_SAMPLE_COUNT, 1024);
	mem.write_be32(pb + AUDIO_AWACS_PB_SCD_OFFSET + AUDIO_AWACS_SCD_BUFFER, 0x102f0000u);
	mem.write_be32(pb + AUDIO_AWACS_PB_MORE_RTN_OFFSET, 0);
	mem.write_be32(pb + AUDIO_AWACS_PB_COMPLETION_RTN_OFFSET, 0);
	p = audio_awacs_plan_play_source_buffer(pb, true, false, false, ops);
	CHECK(p.decision == AudioAwacsPlayDecision::EnqueueOneShot);

	// Audion completionRtn: frames=1152, buffer!=0, moreRtn=0, completionRtn=0x009990ea
	mem.write_be32(pb + AUDIO_AWACS_PB_SCD_OFFSET + AUDIO_AWACS_SCD_SAMPLE_COUNT, 1152);
	mem.write_be32(pb + AUDIO_AWACS_PB_COMPLETION_RTN_OFFSET, 0x009990eau);
	p = audio_awacs_plan_play_source_buffer(pb, true, false, false, ops);
	CHECK(p.decision == AudioAwacsPlayDecision::WrapAndResumeNative);
	CHECK(p.enqueue_initial && !p.wrap_more && p.wrap_completion);
	CHECK(p.completion_rtn == 0x009990eau);

	// Opt-out (refill_enabled=false) falls back to EnqueueOneShot
	p = audio_awacs_plan_play_source_buffer(pb, false, false, false, ops);
	CHECK(p.decision == AudioAwacsPlayDecision::EnqueueOneShot);

	// Pre-filled moreRtn: frames > 0, buffer != 0, moreRtn != 0, completionRtn == 0
	mem.write_be32(pb + AUDIO_AWACS_PB_MORE_RTN_OFFSET, 0x00999100u);
	mem.write_be32(pb + AUDIO_AWACS_PB_COMPLETION_RTN_OFFSET, 0);
	p = audio_awacs_plan_play_source_buffer(pb, true, false, false, ops);
	CHECK(p.decision == AudioAwacsPlayDecision::WrapAndResumeNative);
	CHECK(p.enqueue_initial && p.wrap_more && !p.wrap_completion);

	// Empty moreRtn: frames == 0, buffer == 0, moreRtn != 0, completionRtn != 0
	mem.write_be32(pb + AUDIO_AWACS_PB_SCD_OFFSET + AUDIO_AWACS_SCD_SAMPLE_COUNT, 0);
	mem.write_be32(pb + AUDIO_AWACS_PB_SCD_OFFSET + AUDIO_AWACS_SCD_BUFFER, 0);
	mem.write_be32(pb + AUDIO_AWACS_PB_COMPLETION_RTN_OFFSET, 0x009990eau);
	p = audio_awacs_plan_play_source_buffer(pb, true, false, false, ops);
	CHECK(p.decision == AudioAwacsPlayDecision::WrapAndResumeNative);
	CHECK(!p.enqueue_initial && p.wrap_more && p.wrap_completion);
	return true;
}

bool test_callback_op_dispatch()
{
	MockGuestMemory mem;
	mem.paged_mmu_active = true;
	mem.map_page(0x102dffe0u, true); // page 1
	mem.map_page(0x102e0000u, true); // page 2
	const uint32_t pb_cell = 0x102dfffcu; // crosses page boundary? Wait: 0x102dfffe crosses!
	const uint32_t pb = 0x102e0010u;
	mem.write_be32(pb_cell, pb);
	mem.write_be32(pb + AUDIO_AWACS_PB_SCD_OFFSET + AUDIO_AWACS_SCD_SAMPLE_COUNT, 1152);
	mem.write_be32(pb + AUDIO_AWACS_PB_SCD_OFFSET + AUDIO_AWACS_SCD_BUFFER, 0x102f0000u);

	const AudioAwacsMemoryOps ops = mem.ops();
	EnqueueRecorder rec;
	AudioAwacsCallbackStats stats;

	// Unknown tag (ordinary AudioDispatch) -> returns false, no state change
	CHECK(!audio_awacs_dispatch_callback_op(
		0x11223344u, pb_cell, false, false, ops, EnqueueRecorder::cb, &rec, &stats));
	CHECK(rec.sound_datas.empty());
	CHECK(stats.refill_calls == 0 && stats.completion_calls == 0);

	// 68k 'NSAR' -> enqueues pb + 4
	CHECK(audio_awacs_dispatch_callback_op(
		AUDIO_AWACS_REFILL_EMUL_TAG, pb_cell, false, false, ops, EnqueueRecorder::cb, &rec, &stats));
	CHECK(rec.sound_datas.size() == 1 && rec.sound_datas[0] == pb + 4);
	CHECK(stats.refill_calls == 1 && stats.yielded_calls == 1 && stats.empty_calls == 0);

	// 68k 'NSAE' (moreRtn returned false on pre-filled/reused block) -> NO double-enqueue
	CHECK(audio_awacs_dispatch_callback_op(
		AUDIO_AWACS_REFILL_EMPTY_TAG, pb_cell, false, false, ops, EnqueueRecorder::cb, &rec, &stats));
	CHECK(rec.sound_datas.size() == 1);
	CHECK(stats.refill_calls == 2 && stats.yielded_calls == 1 && stats.empty_calls == 1);

	// PPC NATIVE_AUDIO_REFILL 'NSAR' with bool_result=false -> NO double-enqueue
	CHECK(audio_awacs_dispatch_callback_op(
		AUDIO_AWACS_REFILL_EMUL_TAG, pb_cell, true, false, ops, EnqueueRecorder::cb, &rec, &stats));
	CHECK(rec.sound_datas.size() == 1);
	CHECK(stats.refill_calls == 3 && stats.yielded_calls == 1 && stats.empty_calls == 2);

	// PPC NATIVE_AUDIO_REFILL 'NSAR' with bool_result=true -> enqueues pb + 4
	CHECK(audio_awacs_dispatch_callback_op(
		AUDIO_AWACS_REFILL_EMUL_TAG, pb_cell, true, true, ops, EnqueueRecorder::cb, &rec, &stats));
	CHECK(rec.sound_datas.size() == 2 && rec.sound_datas[1] == pb + 4);
	CHECK(stats.refill_calls == 4 && stats.yielded_calls == 2 && stats.empty_calls == 2);

	// 'NSAD' completionRtn empty witness -> NEVER double-enqueues even when frames/buffer != 0
	CHECK(audio_awacs_dispatch_callback_op(
		AUDIO_AWACS_COMPLETION_EMPTY_TAG, pb_cell, false, false, ops, EnqueueRecorder::cb, &rec, &stats));
	CHECK(rec.sound_datas.size() == 2);
	CHECK(stats.completion_calls == 1 && stats.yielded_calls == 2);

	// PPC 'NSAC' completionRtn with bool_result=false -> NEVER double-enqueues
	CHECK(audio_awacs_dispatch_callback_op(
		AUDIO_AWACS_COMPLETION_EMUL_TAG, pb_cell, true, false, ops, EnqueueRecorder::cb, &rec, &stats));
	CHECK(rec.sound_datas.size() == 2);
	CHECK(stats.completion_calls == 2 && stats.yielded_calls == 2);

	// PPC 'NSAC' completionRtn with bool_result=true -> enqueues refilled pb + 4
	CHECK(audio_awacs_dispatch_callback_op(
		AUDIO_AWACS_COMPLETION_EMUL_TAG, pb_cell, true, true, ops, EnqueueRecorder::cb, &rec, &stats));
	CHECK(rec.sound_datas.size() == 3 && rec.sound_datas[2] == pb + 4);
	CHECK(stats.completion_calls == 3 && stats.yielded_calls == 3);

	// 68k 'NSAC' completionRtn (wrapper already confirmed tst.w d0 != 0) -> enqueues and re-wraps
	const uint32_t orig_comp = 0x009ae5eau;
	const uint32_t wrap_comp = 0x505100ecu;
	const uint32_t orig_more = 0x00999100u;
	const uint32_t wrap_more = 0x50510040u;
	mem.write_be32(pb + AUDIO_AWACS_PB_COMPLETION_RTN_OFFSET, orig_comp);
	mem.write_be32(pb + AUDIO_AWACS_PB_MORE_RTN_OFFSET, orig_more);
	struct MockRewrap {
		MockGuestMemory *mem;
		uint32_t orig_comp, wrap_comp, orig_more, wrap_more;
		int calls = 0;
		static uint32_t resolve(void *ctx, uint32_t original, bool is_refill)
		{
			auto *self = static_cast<MockRewrap *>(ctx);
			++self->calls;
			if (is_refill && (original == self->orig_more || original == self->wrap_more))
				return self->wrap_more;
			if (!is_refill && (original == self->orig_comp || original == self->wrap_comp))
				return self->wrap_comp;
			return 0;
		}
		static bool write_be32(void *ctx, uint32_t addr, uint32_t value)
		{
			auto *self = static_cast<MockRewrap *>(ctx);
			return MockGuestMemory::write_be32_cb(self->mem, addr, value);
		}
	} mock_rewrap{&mem, orig_comp, wrap_comp, orig_more, wrap_more};
	const AudioAwacsCallbackRewrapOps rewrap_ops{
		&mock_rewrap, MockRewrap::resolve, MockRewrap::write_be32
	};
	CHECK(audio_awacs_dispatch_callback_op(
		AUDIO_AWACS_COMPLETION_EMUL_TAG, pb_cell, false, false, ops,
		EnqueueRecorder::cb, &rec, &stats, &rewrap_ops));
	CHECK(rec.sound_datas.size() == 4 && rec.sound_datas[3] == pb + 4);
	CHECK(stats.completion_calls == 4 && stats.yielded_calls == 4);
	uint32_t got_comp = 0, got_more = 0;
	CHECK(audio_awacs_read_be32(pb + AUDIO_AWACS_PB_COMPLETION_RTN_OFFSET, &got_comp, ops));
	CHECK(audio_awacs_read_be32(pb + AUDIO_AWACS_PB_MORE_RTN_OFFSET, &got_more, ops));
	CHECK(got_comp == wrap_comp && got_more == wrap_more);
	CHECK(mock_rewrap.calls == 2);

	// Read-only SoundParamBlock still safely enqueues without failing or writing read-only page
	mem.map_page(pb & ~0xfffu, false);
	mem.pages[pb & ~0xfffu].bytes[AUDIO_AWACS_PB_COMPLETION_RTN_OFFSET + (pb & 0xfffu)] = 0x00;
	CHECK(audio_awacs_dispatch_callback_op(
		AUDIO_AWACS_COMPLETION_EMUL_TAG, pb_cell, false, false, ops,
		EnqueueRecorder::cb, &rec, &stats, &rewrap_ops));
	CHECK(rec.sound_datas.size() == 5);
	CHECK(stats.completion_calls == 5 && stats.yielded_calls == 5);
	mem.map_page(pb & ~0xfffu, true);

	// Enqueue failure or zero frames -> empty_calls increments
	rec.next_result = false;
	CHECK(audio_awacs_dispatch_callback_op(
		AUDIO_AWACS_REFILL_EMUL_TAG, pb_cell, false, false, ops, EnqueueRecorder::cb, &rec, &stats));
	CHECK(stats.refill_calls == 5 && stats.empty_calls == 3);

	rec.next_result = true;
	mem.write_be32(pb + AUDIO_AWACS_PB_SCD_OFFSET + AUDIO_AWACS_SCD_SAMPLE_COUNT, 0);
	CHECK(audio_awacs_dispatch_callback_op(
		AUDIO_AWACS_REFILL_EMUL_TAG, pb_cell, false, false, ops, EnqueueRecorder::cb, &rec, &stats));
	CHECK(stats.refill_calls == 6 && stats.empty_calls == 4);

	return true;
}

bool test_awacs_macrisc_register_constants()
{
	// Cross-checked against linux/sound/ppc/awacs.h and mamedev/mame awacs_macrisc.cpp (BSD-3-Clause).
	CHECK(AUDIO_AWACS_REGISTER_1_SPEAKER_MUTE == 0x080u);
	CHECK(AUDIO_AWACS_REGISTER_1_HEADPHONE_MUTE == 0x200u);
	CHECK(AUDIO_AWACS_REGISTER_1_MUTE_MASK == (0x080u | 0x200u));
	CHECK(AUDIO_AWACS_STATUS_CODEC_READY == (1u << 22));
	CHECK(AUDIO_AWACS_STATUS_REVISION_SHIFT == 12u);
	CHECK(AUDIO_AWACS_REVISION_AWACS == 2u);
	CHECK(AUDIO_AWACS_REVISION_SCREAMER == 3u);
	CHECK(AUDIO_AWACS_STATUS_MFG_SHIFT == 8u);
	CHECK(AUDIO_AWACS_REGISTER_6_DOZE == (1u << 0));
	CHECK(AUDIO_AWACS_REGISTER_6_IDLE == (1u << 1));
	CHECK(AUDIO_AWACS_REGISTER_7_READBACK == (1u << 0));
	CHECK(AUDIO_AWACS_REGISTER_7_ADDRESS_SHIFT == 1u);
	CHECK(AUDIO_AWACS_STATUS_READBACK_SHIFT == 4u);

	const uint32_t screamer_status = audio_awacs_encode_codec_status(
		true, AUDIO_AWACS_REVISION_SCREAMER, 0x1u, 0xau);
	CHECK(screamer_status == ((1u << 22) | (3u << 12) | (0x1u << 8) | (0xau << 4)));
	const AudioAwacsCodecStatus decoded = audio_awacs_decode_codec_status(screamer_status);
	CHECK(decoded.codec_ready);
	CHECK(decoded.revision == AUDIO_AWACS_REVISION_SCREAMER);
	CHECK(decoded.manufacturer == 0x1u);
	CHECK(decoded.readback_data == 0xau);

	const uint32_t awacs_masked = audio_awacs_encode_codec_status(
		false, AUDIO_AWACS_REVISION_AWACS, 0xffu, 0x15u);
	const AudioAwacsCodecStatus decoded_masked = audio_awacs_decode_codec_status(awacs_masked);
	CHECK(!decoded_masked.codec_ready);
	CHECK(decoded_masked.revision == AUDIO_AWACS_REVISION_AWACS);
	CHECK(decoded_masked.manufacturer == 0x0fu);
	CHECK(decoded_masked.readback_data == 0x05u);

	const uint32_t reg7_read = audio_awacs_encode_reg7_readback(5u, true);
	CHECK(reg7_read == ((5u << 1) | 1u));
	CHECK((reg7_read & AUDIO_AWACS_REGISTER_7_READBACK) != 0);
	CHECK(audio_awacs_decode_reg7_address(reg7_read) == 5u);
	CHECK(audio_awacs_encode_reg7_readback(0x13u, false) == (3u << 1));

	CHECK(audio_awacs_reg1_is_muted(AUDIO_AWACS_REGISTER_1_SPEAKER_MUTE));
	CHECK(audio_awacs_reg1_is_muted(AUDIO_AWACS_REGISTER_1_HEADPHONE_MUTE));
	CHECK(!audio_awacs_reg1_is_muted(0x100u)); // Reserved bit 8 is not mute in HW.
	CHECK(!audio_awacs_reg1_is_muted(0x07fu));
	CHECK(!audio_awacs_reg6_is_low_power(0u));
	CHECK(audio_awacs_reg6_is_low_power(AUDIO_AWACS_REGISTER_6_DOZE));
	CHECK(audio_awacs_reg6_is_low_power(AUDIO_AWACS_REGISTER_6_IDLE));
	return true;
}

} // namespace

int main()
{
	bool ok = true;
	ok &= test_memory_bounds_vm_off_and_vm_on();
	ok &= test_callback_classification();
	ok &= test_wrapper_encoders();
	ok &= test_play_source_buffer_planning();
	ok &= test_callback_op_dispatch();
	ok &= test_awacs_macrisc_register_constants();
	if (!ok)
		return 1;
	std::puts("audio awacs dispatch: PASS");
	return 0;
}
