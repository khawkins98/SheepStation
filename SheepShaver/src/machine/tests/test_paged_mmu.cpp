/*
 *  test_paged_mmu.cpp - Unit tests for the PPC classic MMU translation core
 *  (NS_M18 S1 Task A2). Standalone: links only paged_mmu.cpp, no kpx_cpu.
 *
 *  Oracle honesty: the `oracle_translate` below is a SPEC-DERIVED reference
 *  written to be STRUCTURALLY INDEPENDENT of paged_mmu_translate() — a literal
 *  range-check BAT + step-by-step PTEG walk with a different code shape, so a
 *  real bug in either implementation produces a PA/fault diff rather than mutual
 *  self-agreement. It is, however, a SAME-AUTHOR differential-implementation
 *  test for the legacy PA-only route; the richer permission rows below use
 *  literal independent truth tables rather than calling implementation helpers.
 *
 *  Battery (every row asserts BOTH equal-PA AND equal resolve-vs-fault):
 *    (1) two-context — same EA under two SR programmings -> two distinct PAs
 *        (an identity-only translator FAILS this row by construction);
 *    (2) COARSE-BAT — a 256 MB-class DBAT block resolves to the BAT physical PA.
 *  No high-BAT rows: SPR 560-575 are dead code on the target machine (plan AD-2).
 */
#include "paged_mmu.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static int n_pass = 0;
#define CHECK(cond) do { assert(cond); n_pass++; } while (0)

// ---------------------------------------------------------------------------
// Synthetic guest physical memory backing the HTAB (plain uint32 words).
// ---------------------------------------------------------------------------
#define PMEM_BYTES 0x100000u
static uint32_t pmem[PMEM_BYTES / 4];

static uint32_t pmem_read(uint32_t pa, void *opaque)
{
	(void)opaque;
	if (pa + 4 > PMEM_BYTES)
		return 0;
	return pmem[pa / 4];
}

struct explicit_reader_ctx {
	bool fail_enabled;
	uint32_t fail_address;
	unsigned calls;
};

static bool pmem_read_be32(void *opaque, uint32_t pa, uint32_t *out_value)
{
	explicit_reader_ctx *ctx = (explicit_reader_ctx *)opaque;
	if (ctx)
		ctx->calls++;
	if (!out_value || pa > PMEM_BYTES - 4u ||
	    (ctx && ctx->fail_enabled && pa == ctx->fail_address))
		return false;
	*out_value = pmem[pa / 4];
	return true;
}

static void pmem_write(uint32_t pa, uint32_t val) { pmem[pa / 4] = val; }

// Compute the primary PTEG byte address for (vsid, page_index) given SDR1.
// (Shared test-setup helper; both translators then look it up independently.)
static uint32_t pteg_base(uint32_t vsid, uint32_t page_index, uint32_t sdr1, bool secondary)
{
	uint32_t htaborg  = sdr1 & 0xFFFF0000;
	uint32_t htabmask = sdr1 & 0x1FF;
	uint32_t hash = (vsid ^ page_index) & 0x7FFFF;
	if (secondary) hash = (~hash) & 0x7FFFF;
	return (htaborg & 0xFE000000)
	     | ((((htaborg & 0x01FF0000) >> 16) | ((hash >> 10) & htabmask)) << 16)
	     | ((hash & 0x3FF) << 6);
}

// Install a valid PTE (slot 0 of the PTEG) mapping (vsid, page_index) -> rpn.
static void install_pte(uint32_t vsid, uint32_t page_index, uint32_t rpn,
                        uint32_t sdr1, bool secondary)
{
	uint32_t api  = (page_index >> 10) & 0x3F;
	uint32_t base = pteg_base(vsid, page_index, sdr1, secondary);
	uint32_t pte0 = (1u << 31) | (vsid << 7) | ((secondary ? 1u : 0u) << 6) | api;
	uint32_t pte1 = (rpn & 0xFFFFF) << 12;
	pmem_write(base, pte0);
	pmem_write(base + 4, pte1);
}

static void install_pte_full(uint32_t vsid, uint32_t page_index, uint32_t rpn,
	                         uint32_t sdr1, bool secondary, uint32_t slot,
	                         uint32_t pte1_attributes)
{
	uint32_t api = (page_index >> 10) & 0x3f;
	uint32_t base = pteg_base(vsid, page_index, sdr1, secondary) + slot * 8u;
	pmem_write(base, 0x80000000u | (vsid << 7) |
	                 ((secondary ? 1u : 0u) << 6) | api);
	/* Preserve WIMG/R/C/PP so instruction-side Guarded and read-only behavior can
	 * be tested without a setup helper silently stripping the relevant bit. */
	pmem_write(base + 4, ((rpn & 0xfffffu) << 12) |
	                        (pte1_attributes & 0x3ffu));
}

static void init_arch_state(paged_mmu_arch_state_t *state, bool problem_state)
{
	memset(state, 0, sizeof(*state));
	state->msr = 0x10u | (problem_state ? 0x4000u : 0u); /* DR | optional PR */
}

static void init_instruction_arch_state(paged_mmu_arch_state_t *state,
	                                    bool problem_state)
{
	memset(state, 0, sizeof(*state));
	state->msr = 0x20u | (problem_state ? 0x4000u : 0u); /* IR | optional PR */
}

static paged_mmu_data_walk_t data_walk(const paged_mmu_arch_state_t *state,
	                                   uint32_t ea, bool write_access,
	                                   explicit_reader_ctx *reader)
{
	paged_mmu_data_walk_t walk;
	paged_mmu_data_walk_status_t status = paged_mmu_walk_data(
		state, ea, write_access, reader ? pmem_read_be32 : 0, reader, &walk);
	CHECK(status == walk.status);
	return walk;
}

static paged_mmu_instruction_walk_t instruction_walk(
	const paged_mmu_arch_state_t *state, uint32_t ea,
	explicit_reader_ctx *reader)
{
	paged_mmu_instruction_walk_t walk;
	paged_mmu_instruction_walk_status_t status = paged_mmu_walk_instruction(
		state, ea, reader ? pmem_read_be32 : 0, reader, &walk);
	CHECK(status == walk.status);
	return walk;
}

// ---------------------------------------------------------------------------
// Structurally-independent reference oracle (range-check BAT + explicit walk).
// ---------------------------------------------------------------------------
static bool oracle_translate(const uint32_t sr[16], const uint32_t bat[16],
                             uint32_t sdr1, uint32_t ea, uint32_t msr_dr,
                             uint32_t *out_pa)
{
	// Real addressing mode (MSR[DR]=0): translation OFF, BATs AND page table
	// bypassed, PA == EA (PEM §7.4.1). MUST precede the BAT scan. [paged_mmu
	// adversary Finding 1 — both impl and oracle previously had BAT-before-DR.]
	if (!msr_dr) { *out_pa = ea; return true; }

	// --- BAT: explicit block-range containment (vs the impl's mask compare) ---
	for (int p = 0; p < 4; p++) {
		uint32_t u = bat[8 + p * 2];
		uint32_t l = bat[8 + p * 2 + 1];
		bool valid = (u & 0x2) || (u & 0x1);            // Vs or Vp
		if (!valid) continue;
		uint32_t bl   = (u >> 2) & 0x7FF;
		uint64_t size = (uint64_t)(bl + 1) * 0x20000ull; // (BL+1) * 128 KB
		uint32_t bepi = u & 0xFFFE0000;
		uint32_t base = bepi & (uint32_t)~(size - 1);    // block-aligned start
		uint32_t brpn = (l & 0xFFFE0000) & (uint32_t)~(size - 1);
		if (ea >= base && (uint64_t)ea < (uint64_t)base + size) {
			*out_pa = brpn + (ea - base);
			return true;
		}
	}

	// --- Page walk: rebuild the VA fields step by step ---
	uint32_t seg = sr[ea >> 28];
	if (seg & 0x80000000u) return false;                 // T=1 not modelled
	uint32_t vsid   = seg & 0x00FFFFFFu;
	uint32_t pindex = (ea & 0x0FFFF000u) >> 12;          // EA bits 4-19
	uint32_t want_api = pindex >> 10;                    // top 6 bits

	for (int pass = 0; pass < 2; pass++) {
		bool secondary = (pass == 1);
		uint32_t base = pteg_base(vsid, pindex, sdr1, secondary);
		for (uint32_t slot = 0; slot < 8; slot++) {
			uint32_t w0 = pmem_read(base + slot * 8, 0);
			uint32_t w1 = pmem_read(base + slot * 8 + 4, 0);
			if ((w0 & 0x80000000u) == 0) continue;       // not valid
			uint32_t e_vsid = (w0 & 0x7FFFFF80u) >> 7;
			uint32_t e_h    = (w0 & 0x00000040u) >> 6;
			uint32_t e_api  =  w0 & 0x0000003Fu;
			if (e_vsid != vsid) continue;
			if (e_h != (secondary ? 1u : 0u)) continue;
			if (e_api != want_api) continue;
			uint32_t rpn = w1 >> 12;
			*out_pa = (rpn << 12) | (ea & 0xFFFu);
			return true;
		}
	}
	return false;
}

// One battery row: assert impl == oracle on BOTH outcome and PA.
static void check_row(const char *name, const uint32_t sr[16], const uint32_t bat[16],
                      uint32_t sdr1, uint32_t ea, uint32_t msr_dr, uint32_t expect_pa,
                      bool expect_resolve)
{
	uint32_t pa_i = 0xDEADBEEF, pa_o = 0xDEADBEEF;
	bool r_i = paged_mmu_translate(sr, bat, sdr1, ea, msr_dr, &pa_i);
	bool r_o = oracle_translate(sr, bat, sdr1, ea, msr_dr, &pa_o);

	CHECK(r_i == r_o);                       // impl agrees with oracle on resolve/fault
	CHECK(r_i == expect_resolve);            // ... and both match the row's intent
	if (expect_resolve) {
		CHECK(pa_i == pa_o);                 // impl PA == oracle PA
		CHECK(pa_i == expect_pa);            // ... and the spec-computed PA
	}
	printf("  [row] %-16s ea=%08x dr=%u -> %s pa=%08x (impl) / %08x (oracle)\n",
	       name, ea, msr_dr, r_i ? "RESOLVE" : "FAULT", pa_i, pa_o);
}

int main()
{
	uint32_t sr[16];
	uint32_t bat[16];

	paged_mmu_set_phys_reader(pmem_read, 0);

	// =====================================================================
	// (1) TWO-CONTEXT: same EA, two SR programmings -> two distinct PAs.
	//     Identity-only translation is impossible to satisfy here.
	// =====================================================================
	printf("Battery 1: two-context (HTAB)\n");
	memset(bat, 0, sizeof(bat));               // no BAT — force the page walk
	memset(pmem, 0, sizeof(pmem));

	const uint32_t SDR1 = 0x00080000u;         // HTABORG=0x80000, HTABMASK=0
	const uint32_t EA   = 0x10ABC123u;         // seg 1, pindex 0xABC, api 2, off 0x123
	const uint32_t PIDX = (EA & 0x0FFFF000u) >> 12;
	const uint32_t VSID_A = 0x00111111u;
	const uint32_t VSID_B = 0x00222222u;
	const uint32_t RPN_A  = 0x05000u;
	const uint32_t RPN_B  = 0x07000u;

	for (int i = 0; i < 16; i++) sr[i] = 0;

	// Context A
	memset(pmem, 0, sizeof(pmem));
	sr[1] = VSID_A;
	install_pte(VSID_A, PIDX, RPN_A, SDR1, /*secondary=*/false);
	check_row("ctxA-htab", sr, bat, SDR1, EA, /*dr=*/1,
	          (RPN_A << 12) | (EA & 0xFFF), true);

	// Context B — same EA, different segment programming -> different PA
	memset(pmem, 0, sizeof(pmem));
	sr[1] = VSID_B;
	install_pte(VSID_B, PIDX, RPN_B, SDR1, /*secondary=*/false);
	check_row("ctxB-htab", sr, bat, SDR1, EA, /*dr=*/1,
	          (RPN_B << 12) | (EA & 0xFFF), true);

	// The decisive distinctness assertion: identity-only MUST fail by construction.
	CHECK(((RPN_A << 12) | (EA & 0xFFF)) != ((RPN_B << 12) | (EA & 0xFFF)));
	CHECK(((RPN_A << 12) | (EA & 0xFFF)) != EA);   // and neither equals the EA

	// Secondary-PTEG path: install only in the secondary PTEG, must still resolve.
	memset(pmem, 0, sizeof(pmem));
	sr[1] = VSID_A;
	install_pte(VSID_A, PIDX, RPN_A, SDR1, /*secondary=*/true);
	check_row("ctxA-2ndary", sr, bat, SDR1, EA, /*dr=*/1,
	          (RPN_A << 12) | (EA & 0xFFF), true);

	// Page fault: nothing installed -> both must FAULT.
	memset(pmem, 0, sizeof(pmem));
	sr[1] = VSID_A;
	check_row("ctxA-fault", sr, bat, SDR1, EA, /*dr=*/1, 0, false);

	// =====================================================================
	// (2) COARSE-BAT: a 256 MB DBAT block resolves to the BAT physical PA,
	//     independent of MSR[DR] and with no PTE installed.
	// =====================================================================
	printf("Battery 2: coarse BAT (256 MB block)\n");
	for (int i = 0; i < 16; i++) sr[i] = 0;
	memset(bat, 0, sizeof(bat));
	memset(pmem, 0, sizeof(pmem));

	// DBAT0: map EA 0x90000000..0x9FFFFFFF (256 MB) -> phys 0x30000000.
	bat[8] = 0x90000000u | (0x7FFu << 2) | 0x2u;   // BEPI | BL=0x7FF | Vs
	bat[9] = 0x30000000u | 0x2u;                   // BRPN | PP

	const uint32_t BEA = 0x90001000u;
	check_row("dbat-mid", sr, bat, SDR1, BEA, /*dr=*/1, 0x30001000u, true);
	// Block low edge and high edge.
	check_row("dbat-low", sr, bat, SDR1, 0x90000000u, /*dr=*/1, 0x30000000u, true);
	check_row("dbat-high", sr, bat, SDR1, 0x9FFFF000u, /*dr=*/1, 0x3FFFF000u, true);
	// Real mode (DR=0): translation OFF — a DBAT that WOULD match an EA must NOT
	// translate; PA == EA identity. This row actively proves Finding-1's fix
	// (BEA=0x90001000 is inside DBAT0's block, yet under DR=0 must stay identity).
	check_row("dbat-dr0-identity", sr, bat, SDR1, BEA, /*dr=*/0, BEA, true);
	// Just outside the block -> also real-mode identity under DR=0.
	check_row("dbat-miss-rm", sr, bat, SDR1, 0xA0000000u, /*dr=*/0, 0xA0000000u, true);

	// =====================================================================
	// (3) SPLIT BAT DOMAINS: instruction fetch must use IBAT, never DBAT.
	// =====================================================================
	printf("Battery 3: instruction/data BAT separation\n");
	memset(bat, 0, sizeof(bat));
	bat[0] = 0x80000000u | 0x2u;  // IBAT0, 128 KB -> 0x20000000
	bat[1] = 0x20000000u | 0x2u;
	bat[8] = 0x80000000u | 0x2u;  // DBAT0, same EA -> 0x30000000
	bat[9] = 0x30000000u | 0x2u;
	uint32_t ipa = 0, dpa = 0;
	CHECK(paged_mmu_translate_instruction(sr, bat, SDR1, 0x80001234u, 1, &ipa));
	CHECK(paged_mmu_translate(sr, bat, SDR1, 0x80001234u, 1, &dpa));
	CHECK(ipa == 0x20001234u);
	CHECK(dpa == 0x30001234u);
	CHECK(ipa != dpa);
	CHECK(paged_mmu_translate_instruction(sr, bat, SDR1, 0x80001234u, 0, &ipa));
	CHECK(ipa == 0x80001234u);

	// =====================================================================
	// (4) RICH REAL/BAT: architectural privilege, order, and PP are explicit.
	// =====================================================================
	printf("Battery 4: rich data walk real/BAT privilege and protection\n");
	paged_mmu_arch_state_t state;
	memset(&state, 0, sizeof(state));
	state.mapping_generation = 0x1122334455667788ull;
	paged_mmu_data_walk_t walk = data_walk(&state, 0x81234567u,
	                                        /*write=*/true, 0);
	CHECK(walk.status == PAGED_MMU_DATA_RESOLVED_REAL);
	CHECK(walk.pa == 0x81234567u);
	CHECK(walk.bat_pair == 0xffu && walk.pte_slot == 0xffu);
	/* DR=0 bypasses even a matching BAT and an SR[T]=1 segment. This guards
	 * against moving either translated-mode classifier ahead of real mode. */
	state.sr[8] = 0x80000000u;
	state.bat[8] = 0x80000000u | 0x2u;
	state.bat[9] = 0x20000000u | 0x2u;
	walk = data_walk(&state, 0x80001234u, /*write=*/false, 0);
	CHECK(walk.status == PAGED_MMU_DATA_RESOLVED_REAL);
	CHECK(walk.pa == 0x80001234u && walk.bat_pair == 0xffu);

	// The same EA is owned by a supervisor-only first pair and a user-only
	// second pair. PR must select the corresponding mapping without consulting
	// the HTAB (the explicit reader is deliberately absent).
	init_arch_state(&state, /*problem=*/false);
	state.bat[8]  = 0x80000000u | 0x2u; // DBAT0 Vs
	state.bat[9]  = 0x20000000u | 0x2u; // PP=RW
	state.bat[10] = 0x80000000u | 0x1u; // DBAT1 Vp
	state.bat[11] = 0x30000000u | 0x2u;
	walk = data_walk(&state, 0x80001234u, /*write=*/true, 0);
	CHECK(walk.status == PAGED_MMU_DATA_RESOLVED_BAT);
	CHECK(walk.bat_pair == 0u && walk.pa == 0x20001234u);
	state.msr |= 0x4000u; // PR=1
	walk = data_walk(&state, 0x80001234u, /*write=*/true, 0);
	CHECK(walk.status == PAGED_MMU_DATA_RESOLVED_BAT);
	CHECK(walk.bat_pair == 1u && walk.pa == 0x30001234u);

	// A privilege-valid earlier BAT that denies the access is authoritative;
	// neither a later overlapping BAT nor the HTAB may rescue the store.
	init_arch_state(&state, /*problem=*/false);
	state.bat[8]  = 0x80000000u | 0x2u;
	state.bat[9]  = 0x20000000u | 0x0u; // PP=none
	state.bat[10] = 0x80000000u | 0x2u;
	state.bat[11] = 0x30000000u | 0x2u;
	walk = data_walk(&state, 0x80001234u, /*write=*/true, 0);
	CHECK(walk.status == PAGED_MMU_DATA_PROTECTION);
	CHECK(walk.bat_pair == 0u && walk.pp == 0u);
	CHECK(walk.pa == 0x20001234u);

	// Independent expected BAT PP table: 00 none, 01/11 read-only, 10 RW.
	static const bool bat_allow[4][2] = {
		{false, false}, {true, false}, {true, true}, {true, false}
	};
	for (uint32_t pp = 0; pp < 4; ++pp) {
		for (uint32_t wr = 0; wr < 2; ++wr) {
			init_arch_state(&state, /*problem=*/false);
			state.bat[8] = 0x90000000u | 0x2u;
			state.bat[9] = 0x10000000u | pp;
			walk = data_walk(&state, 0x90000040u, wr != 0, 0);
			CHECK(walk.status == (bat_allow[pp][wr]
			      ? PAGED_MMU_DATA_RESOLVED_BAT
			      : PAGED_MMU_DATA_PROTECTION));
			CHECK(walk.pp == pp);
		}
	}

	// =====================================================================
	// (5) RICH HTAB: T, primary/secondary identity, and backend failures.
	// =====================================================================
	printf("Battery 5: rich data walk HTAB evidence and failure classes\n");
	explicit_reader_ctx reader = {false, 0u, 0u};
	init_arch_state(&state, /*problem=*/false);
	state.sdr1 = SDR1;
	state.sr[1] = VSID_A;
	memset(pmem, 0, sizeof(pmem));
	install_pte_full(VSID_A, PIDX, RPN_A, SDR1, /*secondary=*/false,
	                 /*slot=*/3, /*pp=*/2);
	walk = data_walk(&state, EA, /*write=*/true, &reader);
	const uint32_t primary_slot3 = pteg_base(VSID_A, PIDX, SDR1, false) + 3u * 8u;
	CHECK(walk.status == PAGED_MMU_DATA_RESOLVED_PTE);
	CHECK(!walk.pte_secondary && walk.pte_slot == 3u);
	CHECK(walk.pte0_address == primary_slot3 && walk.pte1_address == primary_slot3 + 4u);
	CHECK(walk.pte0 == pmem[primary_slot3 / 4u]);
	CHECK(walk.pte1 == pmem[(primary_slot3 + 4u) / 4u]);
	CHECK(walk.pa == ((RPN_A << 12) | (EA & 0xfffu)));
	CHECK(walk.selected_key == 0u && walk.pp == 2u);

	memset(pmem, 0, sizeof(pmem));
	reader.calls = 0;
	install_pte_full(VSID_A, PIDX, RPN_B, SDR1, /*secondary=*/true,
	                 /*slot=*/5, /*pp=*/2);
	walk = data_walk(&state, EA, /*write=*/false, &reader);
	CHECK(walk.status == PAGED_MMU_DATA_RESOLVED_PTE);
	CHECK(walk.pte_secondary && walk.pte_slot == 5u);
	CHECK(walk.pa == ((RPN_B << 12) | (EA & 0xfffu)));
	CHECK(reader.calls > 8u); // primary PTEG was genuinely exhausted first

	// Primary owns precedence even when an independently valid secondary exists.
	memset(pmem, 0, sizeof(pmem));
	install_pte_full(VSID_A, PIDX, RPN_A, SDR1, false, 7, 2);
	install_pte_full(VSID_A, PIDX, RPN_B, SDR1, true, 0, 2);
	walk = data_walk(&state, EA, /*write=*/false, &reader);
	CHECK(walk.status == PAGED_MMU_DATA_RESOLVED_PTE);
	CHECK(!walk.pte_secondary && walk.pte_slot == 7u);
	CHECK(walk.pa == ((RPN_A << 12) | (EA & 0xfffu)));

	// A primary match whose PP denies the request is the selected PTE; a valid
	// secondary alias cannot turn that architectural protection fault into a hit.
	memset(pmem, 0, sizeof(pmem));
	state.sr[1] = 0x40000000u | VSID_A; // supervisor selects Ks=1
	install_pte_full(VSID_A, PIDX, RPN_A, SDR1, false, 0, 0); // key1/PP0 denied
	install_pte_full(VSID_A, PIDX, RPN_B, SDR1, true, 0, 2);  // would allow
	walk = data_walk(&state, EA, /*write=*/false, &reader);
	CHECK(walk.status == PAGED_MMU_DATA_PROTECTION);
	CHECK(!walk.pte_secondary && walk.pte_slot == 0u);
	CHECK(walk.pa == ((RPN_A << 12) | (EA & 0xfffu)));

	// Conversely, a matching DBAT that is invalid for current privilege does
	// not block the architecturally later HTAB lookup.
	memset(pmem, 0, sizeof(pmem));
	init_arch_state(&state, /*problem=*/true);
	state.sdr1 = SDR1;
	state.sr[1] = VSID_A;
	state.bat[8] = 0x10000000u | (0x7ffu << 2) | 0x2u; // same segment, supervisor-only
	state.bat[9] = 0x20000000u | 0x2u;
	install_pte_full(VSID_A, PIDX, RPN_A, SDR1, false, 0, 2);
	walk = data_walk(&state, EA, /*write=*/false, &reader);
	CHECK(walk.status == PAGED_MMU_DATA_RESOLVED_PTE);
	CHECK(walk.pa == ((RPN_A << 12) | (EA & 0xfffu)));

	// Direct-store is a distinct architectural class and performs no PTE read.
	memset(pmem, 0, sizeof(pmem));
	state.sr[1] = 0x80000000u | VSID_A;
	reader.calls = 0;
	walk = data_walk(&state, EA, /*write=*/false, &reader);
	CHECK(walk.status == PAGED_MMU_DATA_DIRECT_STORE);
	CHECK(walk.relevant_sr == (0x80000000u | VSID_A));
	CHECK(reader.calls == 0u);
	/* Under DR=1, a privilege-valid DBAT is still earlier than SR[T]. */
	state.bat[8] = 0x10000000u | (0x7ffu << 2) | 0x1u; /* user-valid */
	state.bat[9] = 0x20000000u | 0x2u;
	reader.calls = 0;
	walk = data_walk(&state, EA, /*write=*/false, &reader);
	CHECK(walk.status == PAGED_MMU_DATA_RESOLVED_BAT);
	CHECK(walk.bat_pair == 0u && walk.pa == 0x20abc123u);
	CHECK(reader.calls == 0u);
	state.bat[8] = state.bat[9] = 0u;

	// A missing explicit reader is not forged into a page miss; a failed read
	// likewise retains its backend-failure identity.
	state.sr[1] = VSID_A;
	walk = data_walk(&state, EA, /*write=*/false, 0);
	CHECK(walk.status == PAGED_MMU_DATA_BACKEND_FAILURE);
	reader.fail_enabled = true;
	reader.fail_address = pteg_base(VSID_A, PIDX, SDR1, false);
	reader.calls = 0;
	walk = data_walk(&state, EA, /*write=*/false, &reader);
	CHECK(walk.status == PAGED_MMU_DATA_BACKEND_FAILURE);
	CHECK(reader.calls == 1u);
	memset(pmem, 0, sizeof(pmem));
	install_pte_full(VSID_A, PIDX, RPN_A, SDR1, false, 0, 2);
	reader.fail_address = pteg_base(VSID_A, PIDX, SDR1, false) + 4u;
	reader.calls = 0;
	walk = data_walk(&state, EA, /*write=*/false, &reader);
	CHECK(walk.status == PAGED_MMU_DATA_BACKEND_FAILURE);
	CHECK(reader.calls == 2u); // matching PTE0 followed by a failed PTE1 read
	reader.fail_enabled = false;
	memset(pmem, 0, sizeof(pmem));

	// Empty groups are a measured translation miss; only PTE0 is needed for
	// each invalid slot, making the explicit transcript non-vacuous.
	reader.calls = 0;
	walk = data_walk(&state, EA, /*write=*/false, &reader);
	CHECK(walk.status == PAGED_MMU_DATA_TRANSLATION_MISS);
	CHECK(reader.calls == 16u);

	// =====================================================================
	// (6) PTE match fields and exhaustive segment-key/PP permissions.
	// =====================================================================
	printf("Battery 6: rich PTE identity and key/PP permissions\n");
	const uint32_t primary = pteg_base(VSID_A, PIDX, SDR1, false);
	const uint32_t api = (PIDX >> 10) & 0x3fu;
	const uint32_t good_pte0 = 0x80000000u | (VSID_A << 7) | api;
	const uint32_t good_pte1 = (RPN_A << 12) | 2u;
	const uint32_t bad_pte0[] = {
		good_pte0 & ~0x80000000u,                  // V=0
		0x80000000u | (VSID_B << 7) | api,        // wrong VSID
		good_pte0 | 0x40u,                         // H=1 in primary PTEG
		(good_pte0 & ~0x3fu) | ((api + 1u) & 0x3fu) // wrong API
	};
	for (unsigned i = 0; i < sizeof(bad_pte0) / sizeof(bad_pte0[0]); ++i) {
		memset(pmem, 0, sizeof(pmem));
		pmem_write(primary, bad_pte0[i]);
		pmem_write(primary + 4u, good_pte1);
		walk = data_walk(&state, EA, /*write=*/false, &reader);
		CHECK(walk.status == PAGED_MMU_DATA_TRANSLATION_MISS);
	}

	// Expected table is deliberately data, not a call back into the walker.
	static const bool pte_allow[2][4][2] = {
		{{true, true}, {true, true}, {true, true}, {true, false}},
		{{false, false}, {true, false}, {true, true}, {true, false}}
	};
	for (uint32_t pr = 0; pr < 2; ++pr) {
		for (uint32_t ks = 0; ks < 2; ++ks) {
			for (uint32_t kp = 0; kp < 2; ++kp) {
				for (uint32_t pp = 0; pp < 4; ++pp) {
					for (uint32_t wr = 0; wr < 2; ++wr) {
						init_arch_state(&state, pr != 0);
						state.sdr1 = SDR1;
						state.sr[1] = VSID_A |
						              (ks ? 0x40000000u : 0u) |
						              (kp ? 0x20000000u : 0u);
						memset(pmem, 0, sizeof(pmem));
						install_pte_full(VSID_A, PIDX, RPN_A, SDR1,
						                 false, 0, pp);
						walk = data_walk(&state, EA, wr != 0, &reader);
						const uint32_t key = pr ? kp : ks;
						CHECK(walk.selected_key == key);
						CHECK(walk.pp == pp);
						CHECK(walk.status == (pte_allow[key][pp][wr]
						      ? PAGED_MMU_DATA_RESOLVED_PTE
						      : PAGED_MMU_DATA_PROTECTION));
					}
				}
			}
		}
	}

	// Invalid public arguments fail closed and do not dereference caller state.
	paged_mmu_data_walk_t invalid;
	CHECK(paged_mmu_walk_data(0, EA, false, pmem_read_be32, &reader, &invalid)
	      == PAGED_MMU_DATA_INVALID_ARGUMENT);
	CHECK(invalid.status == PAGED_MMU_DATA_INVALID_ARGUMENT);
	CHECK(paged_mmu_walk_data(&state, EA, false, pmem_read_be32, &reader, 0)
	      == PAGED_MMU_DATA_INVALID_ARGUMENT);

	// =====================================================================
	// (7) RICH INSTRUCTION REAL/IBAT: IR, privilege, order, PP, and G.
	// =====================================================================
	printf("Battery 7: rich instruction walk real/IBAT evidence\n");
	paged_mmu_instruction_walk_t iwalk;
	memset(&state, 0, sizeof(state));
	state.mapping_generation = 0xaabbccddeeff0011ull;
	state.sr[8] = 0x90000000u | VSID_A; /* T and N must be bypassed by IR=0. */
	state.bat[0] = 0x80000000u | 0x2u;
	state.bat[1] = 0x20000000u | 0xau; /* matching guarded IBAT */
	iwalk = instruction_walk(&state, 0x80001234u, 0);
	CHECK(iwalk.status == PAGED_MMU_INSTRUCTION_RESOLVED_REAL);
	CHECK(iwalk.pa == 0x80001234u);
	CHECK(iwalk.bat_pair == 0xffu && iwalk.pte_slot == 0xffu);
	CHECK(!iwalk.protection_denied && !iwalk.guarded);

	/* Same address, distinct supervisor-only and problem-only pairs. Current PR
	 * chooses Vs or Vp for each pair; validity in the other privilege is not a
	 * weak match and cannot stop the ordered search. */
	init_instruction_arch_state(&state, /*problem=*/false);
	state.bat[0] = 0x80000000u | 0x2u; /* IBAT0 Vs */
	state.bat[1] = 0x20000000u | 0x2u;
	state.bat[2] = 0x80000000u | 0x1u; /* IBAT1 Vp */
	state.bat[3] = 0x30000000u | 0x2u;
	iwalk = instruction_walk(&state, 0x80001234u, 0);
	CHECK(iwalk.status == PAGED_MMU_INSTRUCTION_RESOLVED_BAT);
	CHECK(iwalk.bat_pair == 0u && iwalk.pa == 0x20001234u);
	CHECK(iwalk.bat_upper == state.bat[0] && iwalk.bat_lower == state.bat[1]);
	state.msr |= 0x4000u;
	iwalk = instruction_walk(&state, 0x80001234u, 0);
	CHECK(iwalk.status == PAGED_MMU_INSTRUCTION_RESOLVED_BAT);
	CHECK(iwalk.bat_pair == 1u && iwalk.pa == 0x30001234u);

	/* A current-privilege match owns the route even when it faults. A later
	 * permissive alias must not rescue it. */
	init_instruction_arch_state(&state, /*problem=*/false);
	state.bat[0] = 0x80000000u | 0x2u;
	state.bat[1] = 0x20000000u; /* PP=00 */
	state.bat[2] = 0x80000000u | 0x2u;
	state.bat[3] = 0x30000000u | 0x2u;
	iwalk = instruction_walk(&state, 0x80001234u, 0);
	CHECK(iwalk.status == PAGED_MMU_INSTRUCTION_PROTECTION);
	CHECK(iwalk.bat_pair == 0u && iwalk.pa == 0x20001234u);
	CHECK(iwalk.protection_denied && !iwalk.guarded);

	/* Independent instruction BAT truth table: PP=00 denies fetch; 01,10,11
	 * permit it. G classifies an otherwise permitted mapping as non-fetchable.
	 * The combined denied+G row deliberately pins protection precedence while
	 * retaining both attributes in the evidence. */
	static const bool instruction_bat_read_allow[4] =
		{false, true, true, true};
	for (uint32_t pp = 0; pp < 4; ++pp) {
		for (uint32_t guarded = 0; guarded < 2; ++guarded) {
			init_instruction_arch_state(&state, /*problem=*/false);
			state.bat[0] = 0x90000000u | 0x2u;
			state.bat[1] = 0x10000000u | pp | (guarded ? 0x8u : 0u);
			iwalk = instruction_walk(&state, 0x90000040u, 0);
			const paged_mmu_instruction_walk_status_t expected =
				!instruction_bat_read_allow[pp]
				? PAGED_MMU_INSTRUCTION_PROTECTION
				: guarded ? PAGED_MMU_INSTRUCTION_GUARDED
				          : PAGED_MMU_INSTRUCTION_RESOLVED_BAT;
			CHECK(iwalk.status == expected);
			CHECK(iwalk.pp == pp);
			CHECK(iwalk.protection_denied == !instruction_bat_read_allow[pp]);
			CHECK(iwalk.guarded == (guarded != 0));
		}
	}

	/* Rich instruction translation consults IBAT only. A matching DBAT cannot
	 * mask the segment's independently classified direct-store fault. */
	init_instruction_arch_state(&state, /*problem=*/false);
	state.bat[8] = 0x80000000u | 0x2u;
	state.bat[9] = 0x20000000u | 0x2u;
	state.sr[8] = 0x80000000u | VSID_A;
	iwalk = instruction_walk(&state, 0x80001234u, 0);
	CHECK(iwalk.status == PAGED_MMU_INSTRUCTION_DIRECT_STORE);
	CHECK(iwalk.bat_pair == 0xffu);

	// =====================================================================
	// (8) RICH INSTRUCTION SEGMENT: IBAT precedence and distinct T/N.
	// =====================================================================
	printf("Battery 8: rich instruction walk segment classifications\n");
	explicit_reader_ctx instruction_reader = {false, 0u, 0u};
	init_instruction_arch_state(&state, /*problem=*/false);
	state.sr[1] = 0x90000000u | VSID_A; /* both T and N */
	instruction_reader.calls = 0;
	iwalk = instruction_walk(&state, EA, &instruction_reader);
	CHECK(iwalk.status == PAGED_MMU_INSTRUCTION_DIRECT_STORE);
	CHECK(iwalk.relevant_sr == state.sr[1]);
	CHECK(instruction_reader.calls == 0u);
	state.sr[1] = 0x10000000u | VSID_A;
	iwalk = instruction_walk(&state, EA, &instruction_reader);
	CHECK(iwalk.status == PAGED_MMU_INSTRUCTION_NO_EXECUTE);
	CHECK(iwalk.relevant_sr == state.sr[1]);
	CHECK(instruction_reader.calls == 0u);

	/* A privilege-valid IBAT is earlier than both segment attributes. */
	state.sr[1] = 0x90000000u | VSID_A;
	state.bat[0] = 0x10000000u | (0x7ffu << 2) | 0x2u;
	state.bat[1] = 0x20000000u | 0x2u;
	iwalk = instruction_walk(&state, EA, &instruction_reader);
	CHECK(iwalk.status == PAGED_MMU_INSTRUCTION_RESOLVED_BAT);
	CHECK(iwalk.bat_pair == 0u && iwalk.pa == 0x20abc123u);
	CHECK(iwalk.relevant_sr == 0u);
	CHECK(instruction_reader.calls == 0u);

	// =====================================================================
	// (9) RICH INSTRUCTION HTAB: exact identity, keys/PP/G, no mutation.
	// =====================================================================
	printf("Battery 9: rich instruction walk HTAB evidence and permissions\n");
	init_instruction_arch_state(&state, /*problem=*/false);
	state.sdr1 = SDR1;
	state.sr[1] = VSID_A;
	memset(pmem, 0, sizeof(pmem));
	install_pte_full(VSID_A, PIDX, RPN_A, SDR1, false, 3, 2);
	const uint32_t instruction_primary_slot3 =
		pteg_base(VSID_A, PIDX, SDR1, false) + 3u * 8u;
	const uint32_t instruction_pte1_before =
		pmem[(instruction_primary_slot3 + 4u) / 4u];
	instruction_reader.calls = 0;
	iwalk = instruction_walk(&state, EA, &instruction_reader);
	CHECK(iwalk.status == PAGED_MMU_INSTRUCTION_RESOLVED_PTE);
	CHECK(!iwalk.pte_secondary && iwalk.pte_slot == 3u);
	CHECK(iwalk.pte0_address == instruction_primary_slot3);
	CHECK(iwalk.pte1_address == instruction_primary_slot3 + 4u);
	CHECK(iwalk.pte0 == pmem[instruction_primary_slot3 / 4u]);
	CHECK(iwalk.pte1 == instruction_pte1_before);
	CHECK(iwalk.pa == ((RPN_A << 12) | (EA & 0xfffu)));
	CHECK(iwalk.relevant_sr == VSID_A && iwalk.selected_key == 0u);
	CHECK(!iwalk.protection_denied && !iwalk.guarded);
	CHECK(pmem[(instruction_primary_slot3 + 4u) / 4u] == instruction_pte1_before);

	memset(pmem, 0, sizeof(pmem));
	install_pte_full(VSID_A, PIDX, RPN_B, SDR1, true, 5, 2);
	instruction_reader.calls = 0;
	iwalk = instruction_walk(&state, EA, &instruction_reader);
	CHECK(iwalk.status == PAGED_MMU_INSTRUCTION_RESOLVED_PTE);
	CHECK(iwalk.pte_secondary && iwalk.pte_slot == 5u);
	CHECK(iwalk.pa == ((RPN_B << 12) | (EA & 0xfffu)));
	CHECK(instruction_reader.calls > 8u);

	/* Independently stated 6xx instruction-read permission table. Key 0 permits
	 * every PP encoding; key 1 denies only PP=00. Test both selected-key sources
	 * (Ks/Kp), irrelevant-key independence, and G for every row. */
	static const bool instruction_pte_read_allow[2][4] = {
		{true, true, true, true},
		{false, true, true, true}
	};
	for (uint32_t pr = 0; pr < 2; ++pr) {
		for (uint32_t ks = 0; ks < 2; ++ks) {
			for (uint32_t kp = 0; kp < 2; ++kp) {
				for (uint32_t pp = 0; pp < 4; ++pp) {
					for (uint32_t guarded = 0; guarded < 2; ++guarded) {
						init_instruction_arch_state(&state, pr != 0);
						state.sdr1 = SDR1;
						state.sr[1] = VSID_A |
						              (ks ? 0x40000000u : 0u) |
						              (kp ? 0x20000000u : 0u);
						memset(pmem, 0, sizeof(pmem));
						install_pte_full(VSID_A, PIDX, RPN_A, SDR1, false,
						                 0, pp | (guarded ? 0x8u : 0u));
						const uint32_t pte1_address =
							pteg_base(VSID_A, PIDX, SDR1, false) + 4u;
						const uint32_t pte1_before = pmem[pte1_address / 4u];
						iwalk = instruction_walk(&state, EA, &instruction_reader);
						const uint32_t key = pr ? kp : ks;
						const bool allowed = instruction_pte_read_allow[key][pp];
						const paged_mmu_instruction_walk_status_t expected =
							!allowed ? PAGED_MMU_INSTRUCTION_PROTECTION
							: guarded ? PAGED_MMU_INSTRUCTION_GUARDED
							          : PAGED_MMU_INSTRUCTION_RESOLVED_PTE;
						CHECK(iwalk.status == expected);
						CHECK(iwalk.selected_key == key && iwalk.pp == pp);
						CHECK(iwalk.protection_denied == !allowed);
						CHECK(iwalk.guarded == (guarded != 0));
						CHECK(iwalk.pte0_address + 4u == iwalk.pte1_address);
						CHECK(iwalk.pte1 == pte1_before);
						CHECK(pmem[pte1_address / 4u] == pte1_before);
					}
				}
			}
		}
	}

	/* Primary match owns the instruction route, including a fault; a secondary
	 * alias cannot replace its selected PTE evidence. */
	init_instruction_arch_state(&state, /*problem=*/false);
	state.sdr1 = SDR1;
	state.sr[1] = 0x40000000u | VSID_A; /* Ks=1 */
	memset(pmem, 0, sizeof(pmem));
	install_pte_full(VSID_A, PIDX, RPN_A, SDR1, false, 7, 0x8u); /* deny+G */
	install_pte_full(VSID_A, PIDX, RPN_B, SDR1, true, 0, 2);
	iwalk = instruction_walk(&state, EA, &instruction_reader);
	CHECK(iwalk.status == PAGED_MMU_INSTRUCTION_PROTECTION);
	CHECK(!iwalk.pte_secondary && iwalk.pte_slot == 7u);
	CHECK(iwalk.protection_denied && iwalk.guarded);
	CHECK(iwalk.pa == ((RPN_A << 12) | (EA & 0xfffu)));

	// =====================================================================
	// (10) RICH INSTRUCTION FAIL-CLOSED INPUT/BACKEND/MISS.
	// =====================================================================
	printf("Battery 10: rich instruction walk fail-closed outcomes\n");
	init_instruction_arch_state(&state, /*problem=*/false);
	state.sdr1 = SDR1;
	state.sr[1] = VSID_A;
	memset(pmem, 0, sizeof(pmem));
	iwalk = instruction_walk(&state, EA, 0);
	CHECK(iwalk.status == PAGED_MMU_INSTRUCTION_BACKEND_FAILURE);
	CHECK(iwalk.bat_pair == 0xffu && iwalk.pte_slot == 0xffu);

	instruction_reader.fail_enabled = true;
	instruction_reader.fail_address = pteg_base(VSID_A, PIDX, SDR1, false);
	instruction_reader.calls = 0;
	iwalk = instruction_walk(&state, EA, &instruction_reader);
	CHECK(iwalk.status == PAGED_MMU_INSTRUCTION_BACKEND_FAILURE);
	CHECK(instruction_reader.calls == 1u);

	memset(pmem, 0, sizeof(pmem));
	install_pte_full(VSID_A, PIDX, RPN_A, SDR1, false, 0, 2);
	instruction_reader.fail_address =
		pteg_base(VSID_A, PIDX, SDR1, false) + 4u;
	instruction_reader.calls = 0;
	iwalk = instruction_walk(&state, EA, &instruction_reader);
	CHECK(iwalk.status == PAGED_MMU_INSTRUCTION_BACKEND_FAILURE);
	CHECK(instruction_reader.calls == 2u);
	CHECK(iwalk.pte_slot == 0xffu); /* no complete PTE evidence was selected */

	instruction_reader.fail_enabled = false;
	memset(pmem, 0, sizeof(pmem));
	instruction_reader.calls = 0;
	iwalk = instruction_walk(&state, EA, &instruction_reader);
	CHECK(iwalk.status == PAGED_MMU_INSTRUCTION_TRANSLATION_MISS);
	CHECK(instruction_reader.calls == 16u);
	CHECK(iwalk.pte_slot == 0xffu);

	paged_mmu_instruction_walk_t invalid_instruction;
	CHECK(paged_mmu_walk_instruction(0, EA, pmem_read_be32,
	                                 &instruction_reader, &invalid_instruction)
	      == PAGED_MMU_INSTRUCTION_INVALID_ARGUMENT);
	CHECK(invalid_instruction.status == PAGED_MMU_INSTRUCTION_INVALID_ARGUMENT);
	CHECK(invalid_instruction.ea == EA);
	CHECK(paged_mmu_walk_instruction(&state, EA, pmem_read_be32,
	                                 &instruction_reader, 0)
	      == PAGED_MMU_INSTRUCTION_INVALID_ARGUMENT);

	printf("\ntest_paged_mmu: ALL %d CHECKS PASSED\n", n_pass);
	return 0;
}
