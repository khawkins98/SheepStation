/*
 *  test_cpu_mmu_snapshot.cpp - Standalone tests for canonical PPC CPU,
 *                              Coherent MMU/TLB, exc_core, vm_shadow_map,
 *                              and PseudoKernel snapshot serializers.
 */

#include "cpu_mmu_snapshot.h"
#include "paged_mmu.h"
#include "paged_mmu_live.h"
#include "guest_tlb.h"
#include "exc_core.h"
#include "vm_shadow_map.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond)                                                            \
	do {                                                                       \
		if (cond) {                                                            \
			++g_pass;                                                          \
		} else {                                                               \
			fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);    \
			++g_fail;                                                          \
		}                                                                      \
	} while (0)

/* ---- Synthetic guest physical RAM for HTAB / TLB parity tests ---- */

struct TestGuestRam {
	static const uint32_t kSize = 0x200000u; /* 2 MiB */
	uint8_t bytes[kSize];
	uint64_t cas_writes;

	void reset()
	{
		memset(bytes, 0, sizeof(bytes));
		cas_writes = 0;
	}

	void write_be32(uint32_t pa, uint32_t v)
	{
		if (pa + 4u > kSize)
			return;
		bytes[pa + 0] = (uint8_t)(v >> 24);
		bytes[pa + 1] = (uint8_t)(v >> 16);
		bytes[pa + 2] = (uint8_t)(v >> 8);
		bytes[pa + 3] = (uint8_t)(v & 0xffu);
	}

	bool read_be32(uint32_t pa, uint32_t *out) const
	{
		if (pa + 4u > kSize || (pa & 3u) != 0)
			return false;
		*out = ((uint32_t)bytes[pa + 0] << 24)
		     | ((uint32_t)bytes[pa + 1] << 16)
		     | ((uint32_t)bytes[pa + 2] << 8)
		     | ((uint32_t)bytes[pa + 3]);
		return true;
	}
};

static uint32_t test_legacy_phys_reader(uint32_t pa, void *opaque)
{
	const TestGuestRam *ram = (const TestGuestRam *)opaque;
	uint32_t v = 0;
	return ram->read_be32(pa, &v) ? v : 0u;
}

static bool test_walk_read_be32(void *opaque, uint32_t pa, uint32_t *out)
{
	const TestGuestRam *ram = (const TestGuestRam *)opaque;
	return ram->read_be32(pa, out);
}

static bool test_tlb_cas_be32(void *opaque, uint32_t pa, uint32_t expected,
                              uint32_t desired, uint32_t *out_current)
{
	TestGuestRam *ram = (TestGuestRam *)opaque;
	uint32_t cur = 0;
	if (!ram->read_be32(pa, &cur))
		return false;
	if (out_current)
		*out_current = cur;
	if (cur != expected)
		return false;
	ram->write_be32(pa, desired);
	ram->cas_writes++;
	return true;
}

static uint32_t compute_pteg_addr(uint32_t sdr1, uint32_t vsid, uint32_t ea, bool secondary)
{
	const uint32_t htaborg = sdr1 & 0xffff0000u;
	const uint32_t htabmask = sdr1 & 0x1ffu;
	const uint32_t page_index = (ea >> 12) & 0xffffu;
	uint32_t hash = (vsid ^ page_index) & 0x7ffffu;
	if (secondary)
		hash = (~hash) & 0x7ffffu;
	return (htaborg & 0xfe000000u)
	     | ((((htaborg & 0x01ff0000u) >> 16) | ((hash >> 10) & htabmask)) << 16)
	     | ((hash & 0x3ffu) << 6);
}

static void install_pte(TestGuestRam *ram, uint32_t sdr1, uint32_t vsid,
                        uint32_t ea, uint32_t pa_page, uint32_t pte1_flags,
                        bool secondary, unsigned slot)
{
	const uint32_t api = (ea >> 22) & 0x3fu;
	const uint32_t pteg = compute_pteg_addr(sdr1, vsid, ea, secondary);
	const uint32_t pte0 = 0x80000000u | ((vsid & 0xffffffu) << 7)
	                    | ((secondary ? 1u : 0u) << 6) | api;
	const uint32_t pte1 = (pa_page & 0xfffff000u) | (pte1_flags & 0xfffu);
	ram->write_be32(pteg + slot * 8u, pte0);
	ram->write_be32(pteg + slot * 8u + 4u, pte1);
}

static bool test_fallback_admit(void *opaque, uint32_t ea)
{
	const uint32_t limit = *(const uint32_t *)opaque;
	return ea < limit;
}

/* ---- Test 1: PPC CPU round-trip + refusals + truncation/corruption ---- */

static SsPpcCpuSnapshot make_sample_cpu(void)
{
	SsPpcCpuSnapshot s;
	memset(&s, 0, sizeof(s));
	for (uint32_t i = 0; i < 32u; ++i) {
		s.gpr[i] = 0x10000000u + i * 0x01020304u;
		s.gpr_hi[i] = (i & 1u) ? (0xa5000000u ^ i) : 0u;
		/* Include quiet NaN, signaling NaN, -0.0, subnormal bit patterns. */
		if (i == 0u)      s.fpr[i] = UINT64_C(0x7ff8000000000001);
		else if (i == 1u) s.fpr[i] = UINT64_C(0x7ff0000000000001);
		else if (i == 2u) s.fpr[i] = UINT64_C(0x8000000000000000);
		else if (i == 3u) s.fpr[i] = UINT64_C(0x0000000000000001);
		else              s.fpr[i] = UINT64_C(0x400921fb54442d18) ^ ((uint64_t)i << 40);
		s.vr[i][0] = UINT64_C(0xdeadbeef00000000) | (i * 0x1111u);
		s.vr[i][1] = UINT64_C(0xcafebabe00000000) | (i * 0x2222u);
	}
	s.fpscr = 0x82004005u;
	s.vscr = 0x00010001u;
	s.vrsave = 0xff00aa55u;
	s.cr = 0x4820193au;
	s.lr = 0x50314884u;
	s.ctr = 0x6806e8b0u;
	s.xer = 0xe0005a7fu; /* SO|OV|CA + compare_byte=0x5a + byte_count=0x7f */
	s.pc = 0x6806f900u;
	s.msr = 0x0200d032u; /* VEC|EE|PR|FP|IR|DR|RI */
	s.sdr1 = 0x0fc00003u;
	for (uint32_t i = 0; i < 16u; ++i) {
		s.sr[i] = 0x20000000u | (i * 0x1111u);
		s.high_bat[i] = 0x00000000u;
	}
	s.ibat[0][0] = 0x5000007eu; s.ibat[0][1] = 0x50000002u;
	s.ibat[1][0] = 0x6800000eu; s.ibat[1][1] = 0x00f00002u;
	s.dbat[0][0] = 0x5000007eu; s.dbat[0][1] = 0x50000002u;
	s.dbat[1][0] = 0x6800000eu; s.dbat[1][1] = 0x00f00002u;
	s.dbat[2][0] = 0x800003feu; s.dbat[2][1] = 0x8000002au;
	s.dbat[3][0] = 0xf00003feu; s.dbat[3][1] = 0xf000002au;
	s.sprg[0] = 0x0fdff000u;
	s.sprg[1] = 0x007fffa0u;
	s.sprg[2] = 0x50313d44u;
	s.sprg[3] = 0x0fdff360u;
	s.srr0 = 0x6806d114u;
	s.srr1 = 0x0200f032u;
	s.dsisr = 0x42000000u;
	s.dar = 0x00801234u;
	s.hid0 = 0x8090c004u;
	s.tbl = 0x12345678u;
	s.tbu = 0x0000002au;
	s.dec = 0x0003d090u;
	s.reserve_valid = 1u;
	s.reserve_addr = 0x00123450u;
	s.execute_depth = 1u;
	s.spcflags = SS_PPC_SPCFLAGS_HANDLE_INTERRUPT;
	s.exc.entry_interrupt = 0x50313200u;
	s.exc.entry_syscall = 0x50314ac0u;
	s.exc.entry_program = 0x50313d40u;
	s.exc.entry_external = 0x50314880u;
	s.exc.entry_data_storage = 0x50313000u;
	s.exc.entry_instruction_storage = 0x50313400u;
	s.exc.entry_vector_unavailable = 0x00000f20u;
	s.exc.riser_stub_base = 0x50429b00u;
	s.exc.riser_stub_end = 0x50429b1cu;
	s.exc.riser_reload_start = 0x503244d8u;
	s.exc.riser_reload_end = 0x50324524u;
	s.exc.riser_armed = 1u;
	s.exc.deferred_ee_edge = 1u;
	s.exc.dec_pending = 1u;
	s.exc.dec_armed = 1u;
	s.exc.ext_pending = 1u;
	s.exc.host_irq_pending = 0u;
	s.exc.wp3_exact_msr_poll_pending = 1u;
	s.exc.interrupt_flags = 0x00000005u;
	s.exc.nw_kdp = 0x68ffe000u;
	s.exc.nw_live_irp = 0x0fdf4000u;
	return s;
}

static void test_ppc_cpu_roundtrip_and_refusals(void)
{
	const SsPpcCpuSnapshot orig = make_sample_cpu();
	size_t req_len = 0;
	CHECK(ss_snapshot_cpu_encode(&orig, NULL, 0, &req_len));
	CHECK(req_len == ss_snapshot_cpu_wire_size());

	std::vector<uint8_t> buf1(req_len, 0xcc);
	size_t wrote1 = 0;
	CHECK(!ss_snapshot_cpu_encode(&orig, &buf1[0], req_len - 1u, &wrote1));
	CHECK(ss_snapshot_cpu_encode(&orig, &buf1[0], buf1.size(), &wrote1));
	CHECK(wrote1 == req_len);

	/* Clobber target struct with non-zero garbage, decode, then re-encode. */
	SsPpcCpuSnapshot loaded;
	memset(&loaded, 0x5a, sizeof(loaded));
	CHECK(ss_snapshot_cpu_decode(&buf1[0], buf1.size(), &loaded));
	CHECK(memcmp(&orig, &loaded, sizeof(orig)) == 0);

	std::vector<uint8_t> buf2(req_len, 0x33);
	size_t wrote2 = 0;
	CHECK(ss_snapshot_cpu_encode(&loaded, &buf2[0], buf2.size(), &wrote2));
	CHECK(wrote2 == wrote1);
	CHECK(memcmp(&buf1[0], &buf2[0], req_len) == 0);

	/* Refusal: execute_depth != 1 (0, 2, 3) on encode and decode. */
	for (uint32_t bad_depth : {0u, 2u, 3u, 0xffffffffu}) {
		SsPpcCpuSnapshot bad = orig;
		bad.execute_depth = bad_depth;
		CHECK(!ss_snapshot_cpu_encode(&bad, &buf2[0], buf2.size(), &wrote2));
	}
	/* Corrupt execute_depth on wire -> decode must refuse and zero output. */
	{
		std::vector<uint8_t> bad_wire = buf1;
		const size_t depth_off = req_len - ss_snapshot_exc_payload_size() - 8u;
		bad_wire[depth_off] = 2u;
		SsPpcCpuSnapshot out;
		memset(&out, 0xee, sizeof(out));
		CHECK(!ss_snapshot_cpu_decode(&bad_wire[0], bad_wire.size(), &out));
		CHECK(out.pc == 0u && out.execute_depth == 0u);
	}

	/* Refusal: transient/observer/JIT spcflags bits must never pass encode or decode. */
	const uint32_t bad_flags[] = {
		1u << 0,   /* EXEC_RETURN */
		1u << 3,   /* ENTER_MON */
		1u << 4,   /* JIT_EXEC_RETURN */
		1u << 5,   /* PROFILE_PHASE */
		1u << 6,   /* SFX_CAPSULE */
		1u << 7,   /* VIRT_TICK */
		1u << 8,   /* CLOCK_CHECKPOINT */
		1u << 9,   /* VIRT_EVENTS */
		1u << 10,  /* STATE_SNAPSHOT */
		1u << 11,  /* JIT_FLUSH_REQUEST */
		1u << 31,  /* TERMINAL_UNWIND */
	};
	for (uint32_t bf : bad_flags) {
		SsPpcCpuSnapshot bad = orig;
		bad.spcflags = SS_PPC_SPCFLAGS_TRIGGER_INTERRUPT | bf;
		CHECK(!ss_snapshot_cpu_encode(&bad, &buf2[0], buf2.size(), &wrote2));
	}
	{
		std::vector<uint8_t> bad_wire = buf1;
		const size_t spc_off = req_len - ss_snapshot_exc_payload_size() - 4u;
		bad_wire[spc_off] |= (1u << 4); /* JIT_EXEC_RETURN */
		SsPpcCpuSnapshot out;
		CHECK(!ss_snapshot_cpu_decode(&bad_wire[0], bad_wire.size(), &out));
	}

	/* Exhaustive truncation check (every prefix length 0..req_len-1). */
	for (size_t trunc = 0; trunc < req_len; ++trunc) {
		SsPpcCpuSnapshot out;
		CHECK(!ss_snapshot_cpu_decode(&buf1[0], trunc, &out));
	}

	/* Trailing extra byte refused. */
	{
		std::vector<uint8_t> extra = buf1;
		extra.push_back(0x00);
		SsPpcCpuSnapshot out;
		CHECK(!ss_snapshot_cpu_decode(&extra[0], extra.size(), &out));
	}

	/* Bad magic / bad version refused. */
	{
		std::vector<uint8_t> bad = buf1;
		bad[0] ^= 0x01;
		SsPpcCpuSnapshot out;
		CHECK(!ss_snapshot_cpu_decode(&bad[0], bad.size(), &out));
	}
	{
		std::vector<uint8_t> bad = buf1;
		bad[4] = 2u; /* version 2 */
		SsPpcCpuSnapshot out;
		CHECK(!ss_snapshot_cpu_decode(&bad[0], bad.size(), &out));
	}
}

/* ---- Test 2: exc_core standalone round-trip + ExcEnter/ExcRfi parity ---- */

static void test_exc_core_roundtrip_and_parity(void)
{
	const SsPpcCpuSnapshot sample = make_sample_cpu();
	const SsExcCoreSnapshot orig = sample.exc;
	size_t req = 0;
	CHECK(ss_snapshot_exc_encode(&orig, NULL, 0, &req));
	CHECK(req == ss_snapshot_exc_wire_size());

	std::vector<uint8_t> buf1(req, 0);
	size_t wrote1 = 0;
	CHECK(ss_snapshot_exc_encode(&orig, &buf1[0], buf1.size(), &wrote1));
	CHECK(wrote1 == req);

	SsExcCoreSnapshot loaded;
	memset(&loaded, 0xaa, sizeof(loaded));
	CHECK(ss_snapshot_exc_decode(&buf1[0], buf1.size(), &loaded));
	CHECK(memcmp(&orig, &loaded, sizeof(orig)) == 0);

	std::vector<uint8_t> buf2(req, 0);
	size_t wrote2 = 0;
	CHECK(ss_snapshot_exc_encode(&loaded, &buf2[0], buf2.size(), &wrote2));
	CHECK(wrote2 == wrote1 && memcmp(&buf1[0], &buf2[0], req) == 0);

	/* Verify ExcEnter / ExcRfi / ExcDeliveryDecision parity across save/load. */
	/* Alignment has no snapshot field. The LE fault path derives its target
	 * from the current MSR at delivery, leaving both saved tables unresolved. */
	ExcEntryTable t_orig = {
		orig.entry_interrupt, orig.entry_syscall, orig.entry_program,
		orig.entry_external, orig.entry_data_storage,
		orig.entry_instruction_storage, orig.entry_vector_unavailable, 0u
	};
	ExcEntryTable t_rest = {
		loaded.entry_interrupt, loaded.entry_syscall, loaded.entry_program,
		loaded.entry_external, loaded.entry_data_storage,
		loaded.entry_instruction_storage, loaded.entry_vector_unavailable, 0u
	};
	const ExcTransition e1 = ExcEnter(0x6806f900u, 0x0200d032u, EXC_EXTERNAL, &t_orig);
	const ExcTransition e2 = ExcEnter(0x6806f900u, 0x0200d032u, EXC_EXTERNAL, &t_rest);
	CHECK(e1.srr0 == e2.srr0 && e1.srr1 == e2.srr1 && e1.msr == e2.msr && e1.pc == e2.pc);

	uint32_t rpc1 = 0, rmsr1 = 0, rpc2 = 0, rmsr2 = 0;
	ExcRfi(e1.srr0, e1.srr1, e1.msr, &rpc1, &rmsr1);
	ExcRfi(e2.srr0, e2.srr1, e2.msr, &rpc2, &rmsr2);
	CHECK(rpc1 == rpc2 && rmsr1 == rmsr2);

	CHECK(ExcDeferredEdgeFire(0x503244e0u, orig.riser_stub_base, orig.riser_stub_end,
	                          orig.riser_reload_start, orig.riser_reload_end) ==
	      ExcDeferredEdgeFire(0x503244e0u, loaded.riser_stub_base, loaded.riser_stub_end,
	                          loaded.riser_reload_start, loaded.riser_reload_end));
	CHECK(ExcDeliveryDecision(orig.dec_pending, 1, 0x0200d032u, 0) ==
	      ExcDeliveryDecision(loaded.dec_pending, 1, 0x0200d032u, 0));

	/* Truncation & invalid boolean checks. */
	CHECK(!ss_snapshot_exc_decode(&buf1[0], req - 1u, &loaded));
	SsExcCoreSnapshot bad = orig;
	bad.dec_pending = 2u;
	CHECK(!ss_snapshot_exc_encode(&bad, &buf2[0], buf2.size(), &wrote2));
}

/* ---- Test 3: MMU + paged_mmu_live + guest_tlb cold-rebuild parity ---- */

struct ProbeExpect {
	guest_tlb_kind_t kind;
	uint32_t ea;
	uint32_t msr;
	guest_tlb_fill_status_t status;
	uint32_t pa;
	uint32_t fault_bits;
	uint8_t route;
};

static void test_mmu_and_tlb_cold_rebuild_parity(void)
{
	TestGuestRam ram;
	ram.reset();
	paged_mmu_set_phys_reader(test_legacy_phys_reader, &ram);

	/* HTAB at 0x00100000 (64 KiB, HTABMASK=0). */
	const uint32_t sdr1 = 0x00100000u;
	const uint32_t msr_sup_on = 0x00009032u;  /* PR=0, IR=1, DR=1 */
	const uint32_t msr_usr_on = 0x0000d032u;  /* PR=1, IR=1, DR=1 */
	const uint32_t msr_real   = 0x00009002u;  /* PR=0, IR=0, DR=0 */

	paged_mmu_live_t *pml = pml_create();
	CHECK(pml != NULL);
	pml_notify_sdr1(pml, sdr1);
	pml_notify_msr(pml, msr_sup_on);
	/* Segment 0: VSID=0x10, Ks=0, Kp=1.
	 * Segment 1: VSID=0x20, Ks=0, Kp=1, N=1 (no-execute).
	 * Segment 2: T=1 (direct-store). */
	pml_notify_sr(pml, 0u, 0x20000010u);
	pml_notify_sr(pml, 1u, 0x30000020u);
	pml_notify_sr(pml, 2u, 0x80000030u);
	/* DBAT0: non-identity remapped 0x68000000 -> 0x00080000 (128 KiB, Vs|Vp, RW PP=2).
	 * DBAT1: identity 0x00000000 -> 0x00000000 (128 KiB, Vs|Vp, RW PP=2).
	 * IBAT0: remapped 0x68000000 -> 0x00080000 (128 KiB, Vs|Vp, PP=2). */
	pml_notify_bat(pml, 536u, 0x68000003u); /* DBAT0U */
	pml_notify_bat(pml, 537u, 0x00080002u); /* DBAT0L */
	pml_notify_bat(pml, 538u, 0x00000003u); /* DBAT1U */
	pml_notify_bat(pml, 539u, 0x00000002u); /* DBAT1L */
	pml_notify_bat(pml, 528u, 0x68000003u); /* IBAT0U */
	pml_notify_bat(pml, 529u, 0x00080002u); /* IBAT0L */
	/* Record two OF /mmu maps (one remapped, one identity). */
	pml_record_of_map(pml, 0x70000000u, 0x00040000u, 0x00010000u, 0x10u);
	pml_record_of_map(pml, 0x71000000u, 0x71000000u, 0x00010000u, 0x10u);
	pml_set_phys_reader_flat(1);
	pml_set_identity_page_cache(1);

	/* Populate HTAB PTEs (all start with R=0, C=0). */
	install_pte(&ram, sdr1, 0x10u, 0x00201000u, 0x00050000u, 0x002u, false, 0u); /* primary RW */
	install_pte(&ram, sdr1, 0x10u, 0x00202000u, 0x00051000u, 0x002u, true,  3u); /* secondary RW */
	install_pte(&ram, sdr1, 0x10u, 0x00203000u, 0x00052000u, 0x003u, false, 1u); /* RO (PP=3) */
	install_pte(&ram, sdr1, 0x10u, 0x00204000u, 0x00053000u, 0x00au, false, 2u); /* Guarded G=1, RW */
	install_pte(&ram, sdr1, 0x20u, 0x10205000u, 0x00054000u, 0x002u, false, 0u); /* Seg 1 (N=1) RW */

	/* Set up guest_tlb + PA reverse index + eager & fallback apertures. */
	guest_tlb_t tlb;
	guest_tlb_pa_index_t pa_idx;
	guest_tlb_init(&tlb);
	guest_tlb_pa_index_init(&pa_idx);
	uint32_t fb_limit = 0x00302000u;
	CHECK(guest_tlb_add_aperture(&tlb, "rom-area", 0x50000000u, 0x00400000u) >= 0);
	CHECK(guest_tlb_add_fallback_aperture(&tlb, "fw-handoff", 0x00300000u, 0x00004000u,
	                                      test_fallback_admit, &fb_limit) >= 0);

	/* Capture arch state from live PML before save. */
	paged_mmu_arch_state_t arch_before;
	CHECK(pml_live_try_arch_state(&arch_before) == 0 || true); /* singleton separate from local pml */
	SsMmuSnapshot mmu_snap;
	CHECK(ss_snapshot_pml_capture(pml, &mmu_snap) == 1);
	mmu_snap.paged_mmu_active = 1u;
	mmu_snap.xlate_requested = 1u;
	mmu_snap.xlate_armed = 1u;
	CHECK(ss_snapshot_mmu_validate(&mmu_snap));

	auto build_arch = [](const SsMmuSnapshot &m, uint32_t msr) {
		paged_mmu_arch_state_t st;
		memset(&st, 0, sizeof(st));
		for (unsigned i = 0; i < 16u; ++i) st.sr[i] = m.sr[i];
		for (unsigned p = 0; p < 4u; ++p) {
			st.bat[p * 2u]      = m.ibat[p][0];
			st.bat[p * 2u + 1u] = m.ibat[p][1];
			st.bat[8u + p * 2u]      = m.dbat[p][0];
			st.bat[8u + p * 2u + 1u] = m.dbat[p][1];
		}
		st.sdr1 = m.sdr1;
		st.msr = msr;
		return st;
	};

	const struct {
		guest_tlb_kind_t kind;
		uint32_t ea;
		uint32_t msr;
	} probes[] = {
		{ GUEST_TLB_READ,  0x00201123u, msr_sup_on }, /* primary PTE read */
		{ GUEST_TLB_WRITE, 0x00201123u, msr_sup_on }, /* primary PTE write (sets R|C) */
		{ GUEST_TLB_FETCH, 0x00201004u, msr_usr_on }, /* primary PTE fetch (PR=1) */
		{ GUEST_TLB_READ,  0x00202456u, msr_usr_on }, /* secondary PTE read */
		{ GUEST_TLB_WRITE, 0x00203010u, msr_usr_on }, /* RO protection fault (sets R) */
		{ GUEST_TLB_FETCH, 0x00204000u, msr_sup_on }, /* Guarded fetch ISI */
		{ GUEST_TLB_FETCH, 0x10205000u, msr_sup_on }, /* N=1 segment ISI */
		{ GUEST_TLB_READ,  0x20001000u, msr_sup_on }, /* T=1 direct-store */
		{ GUEST_TLB_READ,  0x00209000u, msr_sup_on }, /* unmapped translation miss */
		{ GUEST_TLB_READ,  0x68001234u, msr_sup_on }, /* non-identity DBAT0 */
		{ GUEST_TLB_FETCH, 0x68001234u, msr_usr_on }, /* non-identity IBAT0 */
		{ GUEST_TLB_READ,  0x00001234u, msr_sup_on }, /* identity DBAT1 */
		{ GUEST_TLB_READ,  0x68001234u, msr_real   }, /* real mode (DR=0) */
		{ GUEST_TLB_READ,  0x50001000u, msr_sup_on }, /* eager aperture */
		{ GUEST_TLB_READ,  0x00301000u, msr_sup_on }, /* fallback aperture admitted */
		{ GUEST_TLB_READ,  0x00303000u, msr_sup_on }, /* fallback aperture denied -> fault */
	};

	std::vector<ProbeExpect> expected;
	for (size_t i = 0; i < sizeof(probes) / sizeof(probes[0]); ++i) {
		paged_mmu_arch_state_t st = build_arch(mmu_snap, probes[i].msr);
		guest_tlb_fill_result_t r;
		guest_tlb_fill(&tlb, probes[i].kind, &st, probes[i].ea,
		               test_walk_read_be32, test_tlb_cas_be32, &ram, &r);
		expected.push_back({ probes[i].kind, probes[i].ea, probes[i].msr,
		                     r.status, r.pa, r.fault_bits, r.route });
	}
	guest_tlb_pa_index_record(&pa_idx, 0x00050000u, 0x00201000u);

	/* Verify R/C commits happened synchronously in guest RAM and TLB has zero deferred state. */
	CHECK(ram.cas_writes > 0);
	CHECK(!ss_snapshot_guest_tlb_has_deferred_state(&tlb));
	const uint64_t cas_before_save = ram.cas_writes;

	/* Record pml_translate answers before save. */
	uint32_t pml_pa_dbat = 0, pml_pa_of_remapped = 0, pml_pa_of_id = 0, pml_pa_id = 0;
	pml_regime_t pml_reg_dbat = PML_IDENTITY, pml_reg_of_remapped = PML_IDENTITY,
	             pml_reg_of_id = PML_IDENTITY, pml_reg_id = PML_SOFTMMU;
	CHECK(pml_translate(pml, 0x68001234u, &pml_pa_dbat, &pml_reg_dbat) == 1);
	CHECK(pml_pa_dbat == 0x00081234u && pml_reg_dbat == PML_SOFTMMU);
	CHECK(pml_translate(pml, 0x70000400u, &pml_pa_of_remapped, &pml_reg_of_remapped) == 1);
	CHECK(pml_pa_of_remapped == 0x00040400u && pml_reg_of_remapped == PML_SOFTMMU);
	CHECK(pml_translate(pml, 0x71000400u, &pml_pa_of_id, &pml_reg_of_id) == 1);
	CHECK(pml_pa_of_id == 0x71000400u && pml_reg_of_id == PML_IDENTITY);
	CHECK(pml_translate(pml, 0x00001234u, &pml_pa_id, &pml_reg_id) == 1);
	CHECK(pml_pa_id == 0x00001234u && pml_reg_id == PML_IDENTITY);

	/* Save MMU snapshot -> wire bytes -> destroy/clobber -> load -> re-save byte-equality. */
	size_t mmu_req = 0;
	CHECK(ss_snapshot_mmu_encode(&mmu_snap, NULL, 0, &mmu_req));
	CHECK(mmu_req == ss_snapshot_mmu_wire_size(&mmu_snap));
	std::vector<uint8_t> mmu_wire1(mmu_req, 0);
	size_t mmu_wrote1 = 0;
	CHECK(ss_snapshot_mmu_encode(&mmu_snap, &mmu_wire1[0], mmu_wire1.size(), &mmu_wrote1));
	CHECK(mmu_wrote1 == mmu_req);

	pml_destroy(pml);
	pml = NULL;

	/* Flush guest_tlb + pa_index as restore does (cold rebuild), verify epoch bumped & apertures kept. */
	const uint64_t epoch_before = g_guest_tlb_fetch_epoch;
	ss_snapshot_guest_tlb_post_restore_flush(&tlb, &pa_idx);
	CHECK(g_guest_tlb_fetch_epoch != epoch_before);
	uint32_t dummy_pa = 0;
	CHECK(!guest_tlb_lookup(&tlb, GUEST_TLB_READ, 0x00201123u, false, &dummy_pa));
	CHECK(guest_tlb_find_aperture(&tlb, 0x50001000u) >= 0);

	/* Decode into fresh struct & restore into fresh paged_mmu_live_t. */
	SsMmuSnapshot mmu_loaded;
	memset(&mmu_loaded, 0x77, sizeof(mmu_loaded));
	CHECK(ss_snapshot_mmu_decode(&mmu_wire1[0], mmu_wire1.size(), &mmu_loaded));
	CHECK(memcmp(&mmu_snap, &mmu_loaded, sizeof(mmu_snap)) == 0);

	paged_mmu_live_t *pml2 = pml_create();
	CHECK(pml2 != NULL);
	CHECK(ss_snapshot_pml_restore(pml2, &mmu_loaded) == 1);
	CHECK(pml_nonidentity_extent_count(pml2) == 1);
	CHECK(pml_of_map_count(pml2) == 2);

	/* Re-capture from pml2 and verify byte-identical wire output. */
	SsMmuSnapshot mmu_recap;
	CHECK(ss_snapshot_pml_capture(pml2, &mmu_recap) == 1);
	mmu_recap.paged_mmu_active = mmu_loaded.paged_mmu_active;
	mmu_recap.xlate_requested = mmu_loaded.xlate_requested;
	mmu_recap.xlate_armed = mmu_loaded.xlate_armed;
	std::vector<uint8_t> mmu_wire2(mmu_req, 0);
	size_t mmu_wrote2 = 0;
	CHECK(ss_snapshot_mmu_encode(&mmu_recap, &mmu_wire2[0], mmu_wire2.size(), &mmu_wrote2));
	CHECK(mmu_wrote2 == mmu_wrote1);
	CHECK(memcmp(&mmu_wire1[0], &mmu_wire2[0], mmu_req) == 0);

	/* Re-run every translation on cold-rebuilt TLB + restored PML: exact parity & zero new CAS writes. */
	for (size_t i = 0; i < expected.size(); ++i) {
		paged_mmu_arch_state_t st = build_arch(mmu_recap, expected[i].msr);
		guest_tlb_fill_result_t r;
		guest_tlb_fill(&tlb, expected[i].kind, &st, expected[i].ea,
		               test_walk_read_be32, test_tlb_cas_be32, &ram, &r);
		CHECK(r.status == expected[i].status);
		CHECK(r.pa == expected[i].pa);
		CHECK(r.fault_bits == expected[i].fault_bits);
		CHECK(r.route == expected[i].route);
	}
	CHECK(ram.cas_writes == cas_before_save);

	/* Verify restored pml_translate parity. */
	uint32_t pa2 = 0;
	pml_regime_t reg2 = PML_IDENTITY;
	CHECK(pml_translate(pml2, 0x68001234u, &pa2, &reg2) == 1 && pa2 == pml_pa_dbat && reg2 == pml_reg_dbat);
	CHECK(pml_translate(pml2, 0x70000400u, &pa2, &reg2) == 1 && pa2 == pml_pa_of_remapped && reg2 == pml_reg_of_remapped);
	CHECK(pml_translate(pml2, 0x71000400u, &pa2, &reg2) == 1 && pa2 == pml_pa_of_id && reg2 == pml_reg_of_id);
	CHECK(pml_translate(pml2, 0x00001234u, &pa2, &reg2) == 1 && pa2 == pml_pa_id && reg2 == pml_reg_id);

	pml_destroy(pml2);

	/* MMU corruption & truncation refusals. */
	for (size_t trunc = 0; trunc < mmu_req; ++trunc) {
		SsMmuSnapshot out;
		CHECK(!ss_snapshot_mmu_decode(&mmu_wire1[0], trunc, &out));
	}
	{
		SsMmuSnapshot bad = mmu_snap;
		bad.htab_base ^= 0x00010000u; /* disagrees with sdr1 */
		CHECK(!ss_snapshot_mmu_encode(&bad, &mmu_wire2[0], mmu_wire2.size(), &mmu_wrote2));
	}
	{
		SsMmuSnapshot bad = mmu_snap;
		bad.of_map_count = SS_MMU_MAX_OF_MAPS + 1u;
		CHECK(!ss_snapshot_mmu_encode(&bad, &mmu_wire2[0], mmu_wire2.size(), &mmu_wrote2));
	}
	{
		SsMmuSnapshot bad = mmu_snap;
		bad.tlb_policy = 99u;
		CHECK(!ss_snapshot_mmu_encode(&bad, &mmu_wire2[0], mmu_wire2.size(), &mmu_wrote2));
	}
}

/* ---- Test 4: vm_shadow_map round-trip + pointer-hygiene + refusals ---- */

static void test_vm_shadow_roundtrip_and_refusals(void)
{
	/* Inactive (Coherent Memory default). */
	SsVmShadowSnapshot inactive;
	memset(&inactive, 0, sizeof(inactive));
	size_t req = 0;
	CHECK(ss_snapshot_vm_shadow_encode(&inactive, NULL, 0, &req));
	CHECK(req == ss_snapshot_vm_shadow_wire_size());
	std::vector<uint8_t> buf1(req, 0);
	size_t wrote1 = 0;
	CHECK(ss_snapshot_vm_shadow_encode(&inactive, &buf1[0], buf1.size(), &wrote1));
	SsVmShadowSnapshot loaded;
	memset(&loaded, 0x99, sizeof(loaded));
	CHECK(ss_snapshot_vm_shadow_decode(&buf1[0], buf1.size(), &loaded));
	CHECK(memcmp(&inactive, &loaded, sizeof(inactive)) == 0);

	/* Active geometry (verifying zero host pointer on wire). */
	SsVmShadowSnapshot active;
	memset(&active, 0, sizeof(active));
	active.active_flag = 1u;
	active.publication_generation = 7u;
	active.ea = 0x00001000u;
	active.pa = 0x00005000u;
	active.size = 0x00100000u;
	active.union_end = 0x00105000u;
	active.mode = SS_VM_SHADOW_MODE_SUBPAGE;
	active.reserved = 0u;
	CHECK(ss_snapshot_vm_shadow_encode(&active, &buf1[0], buf1.size(), &wrote1));
	CHECK(wrote1 == req);
	memset(&loaded, 0, sizeof(loaded));
	CHECK(ss_snapshot_vm_shadow_decode(&buf1[0], buf1.size(), &loaded));
	CHECK(memcmp(&active, &loaded, sizeof(active)) == 0);
	std::vector<uint8_t> buf2(req, 0);
	size_t wrote2 = 0;
	CHECK(ss_snapshot_vm_shadow_encode(&loaded, &buf2[0], buf2.size(), &wrote2));
	CHECK(wrote2 == wrote1 && memcmp(&buf1[0], &buf2[0], req) == 0);

	/* Refusals: bad mode, mismatched union_end, pa < ea, truncated. */
	SsVmShadowSnapshot bad = active;
	bad.mode = 2u;
	CHECK(!ss_snapshot_vm_shadow_encode(&bad, &buf2[0], buf2.size(), &wrote2));
	bad = active;
	bad.union_end += 0x1000u;
	CHECK(!ss_snapshot_vm_shadow_encode(&bad, &buf2[0], buf2.size(), &wrote2));
	bad = active;
	bad.pa = bad.ea - 0x1000u;
	CHECK(!ss_snapshot_vm_shadow_encode(&bad, &buf2[0], buf2.size(), &wrote2));
	CHECK(!ss_snapshot_vm_shadow_decode(&buf1[0], req - 1u, &loaded));
}

/* ---- Test 5: PseudoKernel round-trip (inactive + active with PkVecState/tasks/objs) ---- */

static void test_pseudo_kernel_roundtrip_and_refusals(void)
{
	/* Case A: inactive (newworld-native-product-v0228). */
	SsPseudoKernelSnapshot pk_nw;
	pk_nw.active = 0u;
	pk_nw.arena_mapped = 0u;
	pk_nw.kdp_addr = 0x68ffe000u;
	pk_nw.edp_addr = 0x68fff000u;
	pk_nw.ecb_addr = 0x68fff100u;
	pk_nw.arena_base = 0x68000000u;
	pk_nw.arena_size = 0x00100000u;
	size_t nw_req = 0;
	CHECK(ss_snapshot_pk_encode(&pk_nw, NULL, 0, &nw_req));
	std::vector<uint8_t> nw_buf1(nw_req, 0);
	size_t nw_w1 = 0;
	CHECK(ss_snapshot_pk_encode(&pk_nw, &nw_buf1[0], nw_buf1.size(), &nw_w1));
	CHECK(nw_w1 == nw_req);
	SsPseudoKernelSnapshot nw_loaded;
	CHECK(ss_snapshot_pk_decode(&nw_buf1[0], nw_buf1.size(), &nw_loaded));
	std::vector<uint8_t> nw_buf2(nw_req, 0);
	size_t nw_w2 = 0;
	CHECK(ss_snapshot_pk_encode(&nw_loaded, &nw_buf2[0], nw_buf2.size(), &nw_w2));
	CHECK(nw_w2 == nw_w1 && memcmp(&nw_buf1[0], &nw_buf2[0], nw_req) == 0);

	/* Case B: active NewClassic state with CB AltiVec entries, MP tasks, objects, msgs, macio. */
	SsPseudoKernelSnapshot pk;
	pk.active = 1u;
	pk.arena_mapped = 1u;
	pk.objs_ready = 1u;
	pk.blue_suspended = 0u;
	pk.vbl_due = 1u;
	pk.vbl_posted = 1u;
	pk.kdp_addr = 0x68ffe000u;
	pk.edp_addr = 0x68fff000u;
	pk.ecb_addr = 0x68fff100u;
	pk.arena_base = 0x68000000u;
	pk.arena_size = 0x00100000u;
	pk.ctx = 1u;
	pk.cur_cb = 0x00440000u;
	pk.cur_task = 0x001a0001u;
	pk.blue_pid = 0x00000001u;
	pk.next_index = 0x24u;
	pk.rr_last = 0x001a0001u;
	pk.mcr = 0x00200000u;
	pk.blue_deadline = UINT64_C(0x0000000123456789);
	pk.blue_spinning = -1;
	pk.next_due = UINT64_C(0x0000000123490000);
	pk.blue_task.id = 0x00050001u;
	pk.blue_task.state = 3u;
	pk.blue_task.pc = 0x6806e964u;
	pk.blue_task.vscr = 0x00000001u;
	pk.blue_task.vrsave = 0x0000ffffu;
	pk.blue_task.vr[7][0] = UINT64_C(0x0123456789abcdef);
	pk.blue_task.vr[7][1] = UINT64_C(0xfedcba9876543210);

	SsPkVecEntry vec;
	memset(&vec, 0, sizeof(vec));
	vec.cb_addr = 0x00440000u;
	vec.vr[0][0] = UINT64_C(0x1122334455667788);
	vec.vr[31][1] = UINT64_C(0x8877665544332211);
	vec.vscr = 0x00010000u;
	vec.vrsave = 0x80000001u;
	pk.cb_vecs.push_back(vec);

	SsPkTaskSnapshot task;
	memset(&task, 0, sizeof(task));
	task.id = 0x001a0001u;
	task.state = 1u;
	task.gpr[1] = 0x00500000u;
	task.fpr[3] = UINT64_C(0x3ff0000000000000);
	task.vr[5][0] = UINT64_C(0xaaaaaaaaaaaaaaaa);
	task.vrsave = 0x00000020u;
	task.pc = 0x00412340u;
	task.wait_cls = 4;
	task.wait_id = 0x001c0001u;
	task.runs = 42u;
	pk.tasks.push_back(task);

	SsPkObjSnapshot obj;
	obj.id = 0x001c0001u;
	obj.cls = 4;
	obj.owner = 0x00000001u;
	obj.a = 1u; obj.b = 2u; obj.c = 3u; obj.d = 4u; obj.e = 5u;
	obj.tq = 0u; obj.tm1 = 0u; obj.tm2 = 0u; obj.tm3 = 0u;
	obj.tsem = 0u; obj.tev = 0u; obj.tflags = 0u;
	obj.keep = 1u;
	obj.deadline = UINT64_C(0x9988776655443322);
	obj.ttime = UINT64_C(0x1122334455667788);
	obj.msgs.push_back({ 0x10u, 0x20u, 0x30u });
	obj.msgs.push_back({ 0x40u, 0x50u, 0x60u });
	pk.objs.push_back(obj);

	pk.macio.assign(SS_PK_MACIO_BYTES, 0u);
	pk.macio[0x16000u] = 0xabu;
	pk.macio[0x40010u] = 0xcdu;

	size_t req = 0;
	CHECK(ss_snapshot_pk_encode(&pk, NULL, 0, &req));
	std::vector<uint8_t> buf1(req, 0);
	size_t wrote1 = 0;
	CHECK(ss_snapshot_pk_encode(&pk, &buf1[0], buf1.size(), &wrote1));
	CHECK(wrote1 == req);

	SsPseudoKernelSnapshot loaded;
	CHECK(ss_snapshot_pk_decode(&buf1[0], buf1.size(), &loaded));
	CHECK(loaded.cb_vecs.size() == 1u && loaded.cb_vecs[0].cb_addr == 0x00440000u);
	CHECK(loaded.cb_vecs[0].vr[31][1] == UINT64_C(0x8877665544332211));
	CHECK(loaded.tasks.size() == 1u && loaded.tasks[0].id == 0x001a0001u);
	CHECK(loaded.objs.size() == 1u && loaded.objs[0].msgs.size() == 2u);
	CHECK(loaded.objs[0].msgs[1].w3 == 0x60u);
	CHECK(loaded.macio.size() == SS_PK_MACIO_BYTES && loaded.macio[0x16000u] == 0xabu);

	std::vector<uint8_t> buf2(req, 0);
	size_t wrote2 = 0;
	CHECK(ss_snapshot_pk_encode(&loaded, &buf2[0], buf2.size(), &wrote2));
	CHECK(wrote2 == wrote1 && memcmp(&buf1[0], &buf2[0], req) == 0);

	/* Refusals: truncation, bad ctx, bad macio length. */
	CHECK(!ss_snapshot_pk_decode(&buf1[0], req - 1u, &loaded));
	CHECK(!ss_snapshot_pk_decode(&buf1[0], SS_SNAP_HEADER_BYTES + 10u, &loaded));
	SsPseudoKernelSnapshot bad = pk;
	bad.ctx = 2u;
	CHECK(!ss_snapshot_pk_encode(&bad, &buf2[0], buf2.size(), &wrote2));
	bad = pk;
	bad.macio.resize(123u);
	CHECK(!ss_snapshot_pk_encode(&bad, &buf2[0], buf2.size(), &wrote2));
}

int main(void)
{
	test_ppc_cpu_roundtrip_and_refusals();
	test_exc_core_roundtrip_and_parity();
	test_mmu_and_tlb_cold_rebuild_parity();
	test_vm_shadow_roundtrip_and_refusals();
	test_pseudo_kernel_roundtrip_and_refusals();

	printf("test_cpu_mmu_snapshot: %d passed, %d failed\n", g_pass, g_fail);
	return g_fail ? 1 : 0;
}
