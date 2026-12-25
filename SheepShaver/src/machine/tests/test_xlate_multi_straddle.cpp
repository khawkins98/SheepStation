/*
 *  test_xlate_multi_straddle.cpp - Round 3 Track 3.4 unit tests for:
 *    - guest_xlate_probe_ram_nopte_mutate() (strictly non-mutating 2-page RAM probe)
 *    - ns_xlate_multi_straddle_exec() (2-page mapped-RAM lmw/stmw straddle helper)
 *
 *  Exercises real guest_data_mmu_live.cpp + guest_tlb.cpp + paged_mmu.cpp +
 *  mmio_bus.cpp against synthetic guest RAM, HTAB PTEs, and MMIO/apertures.
 *  Includes the Required-RED mutant check verifying that dropping the Page-2
 *  write check fails the Page-1 PTE C-bit atomicity assertion.
 */
#include "guest_xlate.h"
#include "ns_xlate_multi_straddle.h"
#include "../../kpx_cpu/guest_data_mmu_live_platform.h"
#include "mmio_bus.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

using namespace newsheep::nkdr::internal;

static unsigned n_pass = 0;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); abort(); } ++n_pass; } while (0)

static const uint32_t kRamSize = 0x100000u; /* 1 MiB synthetic guest RAM */
static const uint32_t kRomBase = 0x50000000u;
static const uint32_t kSdr1 = 0x00010000u;    /* HTABORG 0x10000, HTABMASK 0 (64 KiB) */
static const uint32_t kMsrDr = 0x10u;

alignas(8) static uint8_t ram[kRamSize];
alignas(8) static uint8_t rom[0x1000];

static GuestDataMmuCpuSnapshot cpu;

/* Stub globals referenced by guest_xlate.h / ns_xlate_multi_straddle.h */
extern "C" {
ns_xlate_jit_tlb_tables_t ns_xlate_jit_tlb;
uint16_t ns_xlate_jit_tlb_seg_mask = 0;
ns_xlate_jit_tlb_meta_t ns_xlate_jit_tlb_meta = {};
uint32_t ns_edp_redirect_live_edp = 0;
uint32_t ns_kdp_inforec_alias_live_kdp = 0;
uint32_t ns_irp_redirect_live_irp = 0;
}

namespace newsheep {
namespace nkdr {
namespace internal {
bool guest_data_mmu_live_capture_cpu_snapshot(GuestDataMmuCpuSnapshot *out)
{
	if (!out)
		return false;
	*out = cpu;
	return true;
}
} // namespace internal
} // namespace nkdr
} // namespace newsheep

struct FakeRstate {
	uint8_t bytes[1312];

	uint32_t &gpr(uint32_t idx)
	{
		return *reinterpret_cast<uint32_t *>(bytes + NS_XLATE_PPCR_GPR_OFFSET + idx * 4u);
	}
	uint32_t gpr(uint32_t idx) const
	{
		return *reinterpret_cast<const uint32_t *>(bytes + NS_XLATE_PPCR_GPR_OFFSET + idx * 4u);
	}
	uint32_t &msr()
	{
		return *reinterpret_cast<uint32_t *>(bytes + NS_XLATE_PPCR_MSR_OFFSET);
	}
};

static uint32_t make_desc(uint32_t start_reg, bool is_store)
{
	return (start_reg & 0x1fu) | (is_store ? 0x20u : 0u);
}

static void be32_put(uint32_t pa, uint32_t v)
{
	ram[pa] = (uint8_t)(v >> 24);
	ram[pa + 1] = (uint8_t)(v >> 16);
	ram[pa + 2] = (uint8_t)(v >> 8);
	ram[pa + 3] = (uint8_t)v;
}

static uint32_t be32_get(uint32_t pa)
{
	return ((uint32_t)ram[pa] << 24) | ((uint32_t)ram[pa + 1] << 16) |
	       ((uint32_t)ram[pa + 2] << 8) | ram[pa + 3];
}

static uint32_t pteg_base(uint32_t vsid, uint32_t page_index)
{
	const uint32_t hash = (vsid ^ page_index) & 0x7ffffu;
	return (kSdr1 & 0xffff0000u) | ((hash & 0x3ffu) << 6);
}

static uint32_t install_pte(uint32_t ea, uint32_t rpn, uint32_t attrs)
{
	const uint32_t vsid = cpu.state.sr[ea >> 28] & 0x00ffffffu;
	const uint32_t page_index = (ea >> 12) & 0xffffu;
	const uint32_t pte0 = 0x80000000u | (vsid << 7) | ((page_index >> 10) & 0x3fu);
	uint32_t base = pteg_base(vsid, page_index);
	unsigned slot = 0;
	while (slot < 8 && (be32_get(base) & 0x80000000u) && be32_get(base) != pte0) {
		base += 8;
		++slot;
	}
	assert(slot < 8);
	be32_put(base, pte0);
	be32_put(base + 4, (rpn << 12) | (attrs & 0x3ffu));
	return base + 4;
}

static uint64_t mmio_dummy_read(void *, uint32_t, unsigned) { return 0; }
static void mmio_dummy_write(void *, uint32_t, unsigned, uint64_t) {}

static void init_rstate_pattern(FakeRstate &rs, uint32_t msr_val)
{
	memset(&rs, 0xa5, sizeof(rs));
	for (uint32_t i = 0; i < 32u; ++i)
		rs.gpr(i) = 0x11000000u + (i << 16) + (i * 0x0101u);
	rs.msr() = msr_val;
}

static uint32_t s_low_note_calls = 0;
static uint32_t s_low_note_eas[4] = {};
static uint32_t s_low_note_pas[4] = {};

static void test_low_note(uint32_t ea, uint32_t pa, const char *)
{
	if (s_low_note_calls < 4u) {
		s_low_note_eas[s_low_note_calls] = ea;
		s_low_note_pas[s_low_note_calls] = pa;
	}
	++s_low_note_calls;
}

int main()
{
	GuestDataMmuPhysicalGeometry g;
	g.ram[0] = GuestDataMmuPhysicalExtent(0, kRamSize, reinterpret_cast<uintptr_t>(ram));
	g.ram_count = 1;
	g.rom = GuestDataMmuPhysicalExtent(kRomBase, sizeof(rom), reinterpret_cast<uintptr_t>(rom));
	CHECK(guest_data_mmu_live_register_geometry(g));
	CHECK(guest_xlate_add_aperture("test-eager-ap", 0x10080000u, 0x1000u) >= 0);
	CHECK(guest_xlate_arm());
	ns_xlate_armed = 1u;

	cpu.state.sdr1 = kSdr1;
	cpu.state.msr = kMsrDr;
	for (unsigned i = 0; i < 16; ++i)
		cpu.state.sr[i] = 0x200u + i;

	/* --------------------------------------------------------------------
	 * 1. Aligned 2-page non-contiguous PA straddle: stmw + lmw
	 *    EA 0x10003ff8 -> page0 (0x10003000 -> PA 0x50000) +
	 *                     page1 (0x10004000 -> PA 0x20000)
	 * ------------------------------------------------------------------ */
	{
		const uint32_t pte0 = install_pte(0x10003000u, 0x50u, 0x2u); /* RW, R=0, C=0 */
		const uint32_t pte1 = install_pte(0x10004000u, 0x20u, 0x2u); /* RW, R=0, C=0 */
		memset(ram + 0x50000u, 0xee, 0x1000u);
		memset(ram + 0x20000u, 0xdd, 0x1000u);

		uint32_t pa0 = 0, pa1 = 0;
		CHECK(guest_xlate_probe_ram_nopte_mutate(
			0x10003ff8u, 16u, true, kMsrDr, true, 0x3000u, &pa0, &pa1) == GUEST_XLATE_OK);
		CHECK(pa0 == 0x50ff8u && pa1 == 0x20000u);
		/* Strictly non-mutating: R and C must remain 0, TLB must remain empty. */
		CHECK((be32_get(pte0) & 0x180u) == 0u);
		CHECK((be32_get(pte1) & 0x180u) == 0u);
		CHECK(guest_xlate_served_host(0x10003ff8u, 8u, kMsrDr) == nullptr);
		CHECK(guest_xlate_served_host(0x10004000u, 8u, kMsrDr) == nullptr);

		FakeRstate rs;
		init_rstate_pattern(rs, kMsrDr);
		rs.gpr(28) = 0x01020304u;
		rs.gpr(29) = 0x11223344u;
		rs.gpr(30) = 0x55667788u;
		rs.gpr(31) = 0x99aabbccu;
		uintptr_t frame_unused = 0; (void)frame_unused;
		s_low_note_calls = 0;
		CHECK(ns_xlate_multi_straddle_exec<false>(
			0x10003ff8u, make_desc(28u, true), &rs, true, 0x3000u, test_low_note) == 0u);
		CHECK(s_low_note_calls == 2u &&
		      s_low_note_eas[0] == 0x10003ff8u && s_low_note_pas[0] == 0x50ff8u &&
		      s_low_note_eas[1] == 0x10004000u && s_low_note_pas[1] == 0x20000u);
		CHECK(be32_get(0x50ff8u) == 0x01020304u);
		CHECK(be32_get(0x50ffcu) == 0x11223344u);
		CHECK(be32_get(0x20000u) == 0x55667788u);
		CHECK(be32_get(0x20004u) == 0x99aabbccu);
		/* Both PTEs updated R/C; single-page entries populated; straddle stays uncached. */
		CHECK((be32_get(pte0) & 0x180u) == 0x180u);
		CHECK((be32_get(pte1) & 0x180u) == 0x180u);
		CHECK(guest_xlate_served_host(0x10003ff8u, 8u, kMsrDr) == ram + 0x50ff8u);
		CHECK(guest_xlate_served_host(0x10004000u, 8u, kMsrDr) == ram + 0x20000u);
		CHECK(guest_xlate_data(0x10003ff8u, 16u, false, kMsrDr, nullptr, nullptr, nullptr) ==
		      GUEST_XLATE_STRADDLE);

		/* Stat-neutral s_xlate_tlb hit fast-path: now both pages reside in
		 * s_xlate_tlb (READ & WRITE). Probing must succeed with ZERO change to
		 * guest_xlate_counts_t or guest_tlb_stats_t (including hits/misses)! */
		{
			guest_xlate_counts_t c0, c1;
			guest_tlb_stats_t t0, t1;
			guest_xlate_get_counts(&c0);
			guest_xlate_get_tlb_stats(&t0);
			pa0 = pa1 = 0;
			CHECK(guest_xlate_probe_ram_nopte_mutate(
				0x10003ff8u, 16u, true, kMsrDr, true, 0x3000u, &pa0, &pa1) == GUEST_XLATE_OK);
			CHECK(pa0 == 0x50ff8u && pa1 == 0x20000u);
			CHECK(guest_xlate_probe_ram_nopte_mutate(
				0x10003ff8u, 16u, false, kMsrDr, true, 0x3000u, &pa0, &pa1) == GUEST_XLATE_OK);
			CHECK(pa0 == 0x50ff8u && pa1 == 0x20000u);
			guest_xlate_get_counts(&c1);
			guest_xlate_get_tlb_stats(&t1);
			CHECK(memcmp(&c0, &c1, sizeof(c0)) == 0);
			CHECK(memcmp(&t0, &t1, sizeof(t0)) == 0);
		}

		/* Now lmw r28 from distinct non-contiguous pages (0x60000 / 0x30000). */
		guest_xlate_flush_all("other");
		install_pte(0x10005000u, 0x60u, 0x2u);
		install_pte(0x10006000u, 0x30u, 0x2u);
		be32_put(0x60ff8u, 0xdeadbeefu);
		be32_put(0x60ffcu, 0xcafebabeu);
		be32_put(0x30000u, 0x13579bdfu);
		be32_put(0x30004u, 0x2468ace0u);

		FakeRstate rs_ld;
		init_rstate_pattern(rs_ld, kMsrDr);
		const FakeRstate rs_ld_orig = rs_ld;
		CHECK(ns_xlate_multi_straddle_exec<false>(
			0x10005ff8u, make_desc(28u, false), &rs_ld, true, 0x3000u) == 0u);
		CHECK(rs_ld.gpr(28) == 0xdeadbeefu);
		CHECK(rs_ld.gpr(29) == 0xcafebabeu);
		CHECK(rs_ld.gpr(30) == 0x13579bdfu);
		CHECK(rs_ld.gpr(31) == 0x2468ace0u);
		for (uint32_t r = 0; r < 28u; ++r)
			CHECK(rs_ld.gpr(r) == rs_ld_orig.gpr(r));
	}

	/* --------------------------------------------------------------------
	 * 2. Unaligned (ea & 3 != 0) 2-page non-contiguous straddles: stmw + lmw
	 *    Tests offsets 0xffd (3+1 split word), 0xffe (2+2), 0xfff (1+3), 0xff9 (4+3+1)
	 * ------------------------------------------------------------------ */
	{
		const uint32_t offsets[] = { 0xffdu, 0xffeu, 0xfffu, 0xff9u };
		for (size_t oi = 0; oi < sizeof(offsets) / sizeof(offsets[0]); ++oi) {
			const uint32_t off = offsets[oi];
			const uint32_t ea = 0x10005000u + off;
			memset(ram + 0x60000u, 0x55, 0x1000u);
			memset(ram + 0x30000u, 0x66, 0x1000u);

			FakeRstate rs_st;
			init_rstate_pattern(rs_st, kMsrDr);
			rs_st.gpr(29) = 0x12345678u + (uint32_t)oi;
			rs_st.gpr(30) = 0x9abcdef0u ^ (uint32_t)(oi * 0x1111u);
			rs_st.gpr(31) = 0x0fedcba9u + (uint32_t)(oi * 7u);
			CHECK(ns_xlate_multi_straddle_exec<false>(
				ea, make_desc(29u, true), &rs_st, true, 0x3000u) == 0u);

			/* Verify exact big-endian bytes across page0 and page1 */
			const uint32_t len0 = 0x1000u - off;
			for (uint32_t w = 0; w < 3u; ++w) {
				const uint32_t val = rs_st.gpr(29u + w);
				for (uint32_t b = 0; b < 4u; ++b) {
					const uint32_t idx = w * 4u + b;
					const uint8_t got = (idx < len0)
						? ram[0x60000u + off + idx]
						: ram[0x30000u + (idx - len0)];
					const uint8_t exp = (uint8_t)(val >> (24u - b * 8u));
					CHECK(got == exp);
				}
			}

			/* Round-trip back via lmw */
			FakeRstate rs_ld;
			init_rstate_pattern(rs_ld, kMsrDr);
			const FakeRstate rs_ld_orig = rs_ld;
			CHECK(ns_xlate_multi_straddle_exec<false>(
				ea, make_desc(29u, false), &rs_ld, true, 0x3000u) == 0u);
			CHECK(rs_ld.gpr(29) == rs_st.gpr(29));
			CHECK(rs_ld.gpr(30) == rs_st.gpr(30));
			CHECK(rs_ld.gpr(31) == rs_st.gpr(31));
			for (uint32_t r = 0; r < 29u; ++r)
				CHECK(rs_ld.gpr(r) == rs_ld_orig.gpr(r));
		}
	}

	/* --------------------------------------------------------------------
	 * 3. Page-1 RW / Page-2 RO stmw fault:
	 *    Must return 1u, ZERO Page-1 PTE C/R mutation, ZERO Page-1 RAM
	 *    mutation, ZERO RSTATE mutation, ZERO TLB insertion!
	 * ------------------------------------------------------------------ */
	{
		guest_xlate_flush_all("other");
		const uint32_t pte0 = install_pte(0x10010000u, 0x70u, 0x2u); /* RW, R=0, C=0 */
		const uint32_t pte1 = install_pte(0x10011000u, 0x71u, 0x3u); /* RO, R=0, C=0 */
		const uint32_t pte0_before = be32_get(pte0);
		const uint32_t pte1_before = be32_get(pte1);
		CHECK((pte0_before & 0x180u) == 0u);
		CHECK((pte1_before & 0x180u) == 0u);

		memset(ram + 0x70000u, 0x3c, 0x1000u);
		memset(ram + 0x71000u, 0x4d, 0x1000u);
		uint8_t page0_snapshot[0x1000];
		uint8_t page1_snapshot[0x1000];
		memcpy(page0_snapshot, ram + 0x70000u, 0x1000u);
		memcpy(page1_snapshot, ram + 0x71000u, 0x1000u);

		FakeRstate rs;
		init_rstate_pattern(rs, kMsrDr);
		const FakeRstate rs_orig = rs;

		guest_xlate_counts_t c0, c1;
		guest_tlb_stats_t t0, t1;
		guest_xlate_get_counts(&c0);
		guest_xlate_get_tlb_stats(&t0);
		CHECK(ns_xlate_multi_straddle_exec<false>(
			0x10010ff8u, make_desc(28u, true), &rs, true, 0x3000u) == 1u);
		guest_xlate_get_counts(&c1);
		guest_xlate_get_tlb_stats(&t1);
		CHECK(memcmp(&c0, &c1, sizeof(c0)) == 0);
		CHECK(memcmp(&t0, &t1, sizeof(t0)) == 0);
		CHECK(be32_get(pte0) == pte0_before);
		CHECK(be32_get(pte1) == pte1_before);
		CHECK(memcmp(ram + 0x70000u, page0_snapshot, 0x1000u) == 0);
		CHECK(memcmp(ram + 0x71000u, page1_snapshot, 0x1000u) == 0);
		CHECK(memcmp(&rs, &rs_orig, sizeof(rs)) == 0);
		CHECK(guest_xlate_served_host(0x10010ff8u, 8u, kMsrDr) == nullptr);
		CHECK(guest_xlate_served_host(0x10011000u, 8u, kMsrDr) == nullptr);

		/* Also verify when Page 1 is already in GUEST_TLB_READ (e.g. from a prior
		 * read, C=0), a Page-1 RW / Page-2 RO stmw still hits GUEST_TLB_WRITE miss,
		 * walks Page 2 RO, and returns 1u with ZERO Page-1 PTE C mutation and ZERO
		 * stats mutation! */
		{
			uint8_t *tmp_host = nullptr;
			CHECK(guest_xlate_data(0x10010000u, 4u, false, kMsrDr, &tmp_host, nullptr, nullptr) ==
			      GUEST_XLATE_OK);
			const uint32_t pte0_after_read = be32_get(pte0);
			CHECK((pte0_after_read & 0x180u) == 0x100u); /* R=1, C=0 */
			guest_xlate_get_counts(&c0);
			guest_xlate_get_tlb_stats(&t0);
			CHECK(ns_xlate_multi_straddle_exec<false>(
				0x10010ff8u, make_desc(28u, true), &rs, true, 0x3000u) == 1u);
			guest_xlate_get_counts(&c1);
			guest_xlate_get_tlb_stats(&t1);
			CHECK(memcmp(&c0, &c1, sizeof(c0)) == 0);
			CHECK(memcmp(&t0, &t1, sizeof(t0)) == 0);
			CHECK(be32_get(pte0) == pte0_after_read);
			CHECK(be32_get(pte1) == pte1_before);
			CHECK(memcmp(ram + 0x70000u, page0_snapshot, 0x1000u) == 0);
		}

		/* Required-RED mutant check: dropping Page-2 write check causes
		 * guest_xlate_data on Page 1 to mutate Page-1 PTE R/C before Page 2 fails! */
		CHECK(ns_xlate_multi_straddle_exec<true>(
			0x10010ff8u, make_desc(28u, true), &rs, true, 0x3000u) == 1u);
		CHECK((be32_get(pte0) & 0x180u) == 0x180u); /* mutant broke Page-1 C/R atomicity! */
	}

	/* --------------------------------------------------------------------
	 * 4. Page-1 RW / Page-2 unmapped lmw fault:
	 *    Must return 1u, ZERO Page-1 PTE R/C mutation, ZERO RSTATE mutation!
	 * ------------------------------------------------------------------ */
	{
		guest_xlate_flush_all("other");
		const uint32_t pte0 = install_pte(0x10012000u, 0x72u, 0x2u); /* RW, R=0, C=0 */
		const uint32_t pte0_before = be32_get(pte0);
		/* 0x10013000 has NO PTE installed */
		FakeRstate rs;
		init_rstate_pattern(rs, kMsrDr);
		const FakeRstate rs_orig = rs;

		CHECK(ns_xlate_multi_straddle_exec<false>(
			0x10012ff8u, make_desc(28u, false), &rs, true, 0x3000u) == 1u);
		CHECK(be32_get(pte0) == pte0_before);
		CHECK(memcmp(&rs, &rs_orig, sizeof(rs)) == 0);
		CHECK(guest_xlate_served_host(0x10012ff8u, 8u, kMsrDr) == nullptr);
	}

	/* --------------------------------------------------------------------
	 * 5. Boundary, LE, MMIO, aperture, EDP/KDP/IRP, and S1a rejections
	 * ------------------------------------------------------------------ */
	{
		FakeRstate rs;
		init_rstate_pattern(rs, kMsrDr);

		/* NULL rstate */
		CHECK(ns_xlate_multi_straddle_exec<false>(
			0x10003ff8u, make_desc(28u, false), nullptr, true, 0x3000u) == 1u);

		/* start_reg > 30 (r31) */
		CHECK(ns_xlate_multi_straddle_exec<false>(
			0x10003ffcu, make_desc(31u, false), &rs, true, 0x3000u) == 1u);

		/* 32-bit EA wrap */
		CHECK(ns_xlate_multi_straddle_exec<false>(
			0xfffffffcu, make_desc(30u, false), &rs, true, 0x3000u) == 1u);

		/* MSR[DR]=0 */
		rs.msr() = 0u;
		CHECK(ns_xlate_multi_straddle_exec<false>(
			0x10003ff8u, make_desc(28u, false), &rs, true, 0x3000u) == 1u);

		/* Little-endian mode MSR[LE]=1 (0x1u) */
		rs.msr() = kMsrDr | 1u;
		CHECK(ns_xlate_multi_straddle_exec<false>(
			0x10003ff8u, make_desc(28u, false), &rs, true, 0x3000u) == 1u);
		rs.msr() = kMsrDr;

		/* ns_xlate_armed == 0 */
		ns_xlate_armed = 0u;
		CHECK(ns_xlate_multi_straddle_exec<false>(
			0x10003ff8u, make_desc(28u, false), &rs, true, 0x3000u) == 1u);
		ns_xlate_armed = 1u;

		/* Eager aperture straddle (0x1007fff8 -> 0x10080000 which is eager aperture) */
		guest_xlate_flush_all("other");
		const uint32_t pte_pre_ap = install_pte(0x1007f000u, 0x73u, 0x2u);
		const uint32_t pte_pre_ap_before = be32_get(pte_pre_ap);
		CHECK(ns_xlate_multi_straddle_exec<false>(
			0x1007fff8u, make_desc(28u, true), &rs, true, 0x3000u) == 1u);
		CHECK(be32_get(pte_pre_ap) == pte_pre_ap_before);

		/* MMIOBusSpanIntersects on page1 */
		const uint32_t pte_m0 = install_pte(0x10020000u, 0x74u, 0x2u);
		install_pte(0x10021000u, 0x75u, 0x2u);
		static const MMIODevice dummy_dev = { "test-mmio", nullptr, mmio_dummy_read, mmio_dummy_write, nullptr };
		CHECK(MMIOBusRegister(0x10021000u, 0x1000u, MMIO_TRAPPED, &dummy_dev));
		MMIOBusActivate();
		CHECK(ns_xlate_multi_straddle_exec<false>(
			0x10020ff8u, make_desc(28u, true), &rs, true, 0x3000u) == 1u);
		CHECK((be32_get(pte_m0) & 0x180u) == 0u);
		mmio_bus_active = false;
		MMIOBusReset();

		/* EDP / KDP / IRP redirect range rejections */
		ns_edp_redirect_live_edp = 0x00080000u;
		CHECK(ns_xlate_multi_straddle_exec<false>(
			0x68ffeff8u, make_desc(28u, false), &rs, true, 0x3000u) == 1u);
		ns_edp_redirect_live_edp = 0u;

		ns_kdp_inforec_alias_live_kdp = 0x00081000u;
		CHECK(ns_xlate_multi_straddle_exec<false>(
			0x68ff3ff8u, make_desc(28u, false), &rs, true, 0x3000u) == 1u);
		ns_kdp_inforec_alias_live_kdp = 0u;

		ns_irp_redirect_live_irp = 0x00082000u;
		CHECK(ns_xlate_multi_straddle_exec<false>(
			0x68ff4ff8u, make_desc(28u, false), &rs, true, 0x3000u) == 1u);
		ns_irp_redirect_live_irp = 0u;

		/* S1a low-memory consistency: s1_low_armed=false with PA != EA rejected;
		 * s1_low_armed=true with static_low_end=0x3000 accepts EA >= 0x3000 */
		install_pte(0x00020000u, 0x80u, 0x2u);
		install_pte(0x00021000u, 0x81u, 0x2u);
		CHECK(guest_xlate_probe_ram_nopte_mutate(
			0x00020ff8u, 16u, false, kMsrDr, false, 0x00bfc000u, nullptr, nullptr) ==
		      GUEST_XLATE_UNSERVED);
		CHECK(guest_xlate_probe_ram_nopte_mutate(
			0x00020ff8u, 16u, false, kMsrDr, true, 0x3000u, nullptr, nullptr) ==
		      GUEST_XLATE_OK);
	}

	guest_xlate_reset_boot();
	guest_data_mmu_live_reset_geometry();
	printf("test_xlate_multi_straddle: %u checks passed\n", n_pass);
	return 0;
}
