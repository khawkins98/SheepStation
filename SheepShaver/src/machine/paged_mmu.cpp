/*
 *  paged_mmu.cpp - PowerPC classic 32-bit MMU translation core (NS_M18 S1 Task A2)
 *
 *  NOTE: as of S1 T2 (`f92a706f`) this TU IS linked into the SheepShaver binary
 *  and its phys-reader is installed under the NS_M18_PAGED_MMU gate (see
 *  ppc-cpu.cpp powerpc_cpu::initialize). It remains INERT at default-OFF (reader
 *  NULL) and `paged_mmu_translate` still has NO caller in the binary until the T4
 *  per-access consult; the machine/ unit-test Makefile also still builds it.
 *
 *  Pure, mechanism-agnostic effective->physical translation:
 *    1. BAT match first (the 4 DBAT pairs: BEPI/BL/BRPN, Vs/Vp validity).
 *    2. segment + hashed-PTE (HTAB) walk: SR -> VSID, primary/secondary PTEG
 *       via SDR1 HTABORG/HTABMASK, PTE match (V/VSID/H/API), RPN -> PA.
 *
 *  Reference: PowerPC Microprocessor Family: The Programming Environments
 *  (PEM) §7.4 (block address translation) and §7.5 (page address translation),
 *  cross-read against PearPC ppc_mmu.cc. This is a SPEC-DERIVED implementation;
 *  no external oracle is linked here (the PearPC/QEMU cross-check is OWED, see
 *  test_paged_mmu.cpp). High BATs (SPR 560-575) are NOT modelled (plan AD-2:
 *  dead code on the target machine).
 *
 *  This function is standalone — it has no caller in the emulator yet.
 */
#include "paged_mmu.h"
#include <cstdio>     // S3 arm-C diagnostic (NS_M18_MMU_LOG)
#include <cstdlib>    // getenv

static paged_mmu_phys_reader g_phys_reader = 0;
static void *g_phys_opaque = 0;

void paged_mmu_set_phys_reader(paged_mmu_phys_reader fn, void *opaque)
{
	g_phys_reader = fn;
	g_phys_opaque = opaque;
}

static inline uint32_t phys_read32(uint32_t pa)
{
	if (!g_phys_reader)
		return 0;
	return g_phys_reader(pa, g_phys_opaque);
}

/* --- BAT block address translation (one upper/lower pair) ------------------ *
 * Upper:  BEPI[0:14]  resv[15:18]  BL[19:29]  Vs[30]  Vp[31]
 * Lower:  BRPN[0:14]  resv[15:24]  WIMG[25:28]  resv[29]  PP[30:31]
 * Block size = (BL+1) * 128 KB; the in-block "don't care" mask is
 *   hmask = (BL << 17) | 0x1FFFF.  (BL=0 => 0x1FFFF = 128 KB; BL=0x7FF => 256 MB-1.) */
static bool bat_pair_match(uint32_t batu, uint32_t batl, uint32_t ea, uint32_t *out_pa)
{
	// Validity: either supervisor (Vs) or user (Vp) — privilege is not modelled.
	if ((batu & 0x3) == 0)
		return false;

	uint32_t bl    = (batu >> 2) & 0x7FF;     // BL field, bits 19-29
	uint32_t hmask = (bl << 17) | 0x1FFFF;    // in-block offset mask
	uint32_t bepi  = batu & 0xFFFE0000;       // BEPI, bits 0-14
	uint32_t brpn  = batl & 0xFFFE0000;       // BRPN, bits 0-14

	if ((ea & ~hmask) != (bepi & ~hmask))
		return false;

	*out_pa = (brpn & ~hmask) | (ea & hmask);
	return true;
}

/* --- hashed-PTE (HTAB) page table walk ------------------------------------ *
 * Build the PTEG physical address from SDR1 + the 19-bit hash, then scan the
 * 8 PTEs of the PTEG for a (V, VSID, H, API) match. */
static bool htab_walk(uint32_t vsid, uint32_t page_index, uint32_t api,
                      uint32_t sdr1, bool secondary, uint32_t ea, uint32_t *out_pa)
{
	uint32_t htaborg  = sdr1 & 0xFFFF0000;    // bits 0-15
	uint32_t htabmask = sdr1 & 0x1FF;         // bits 23-31 (9 bits)

	uint32_t hash = (vsid ^ page_index) & 0x7FFFF;   // 19-bit primary hash
	if (secondary)
		hash = (~hash) & 0x7FFFF;

	// PTEG physical address (PEM Fig 7-21):
	//   PA[0:6]   = HTABORG[0:6]
	//   PA[7:15]  = HTABORG[7:15] | (Hash[0:8] & HTABMASK)
	//   PA[16:25] = Hash[9:18]
	//   PA[26:31] = 0  (PTEG = 64 bytes)
	uint32_t pteg_addr =
		  (htaborg & 0xFE000000)
		| ((((htaborg & 0x01FF0000) >> 16) | ((hash >> 10) & htabmask)) << 16)
		| ((hash & 0x3FF) << 6);

	uint32_t want_h = secondary ? 1u : 0u;

	for (int i = 0; i < 8; i++) {
		uint32_t pte0 = phys_read32(pteg_addr + i * 8);
		uint32_t pte1 = phys_read32(pteg_addr + i * 8 + 4);

		bool     v       = (pte0 >> 31) & 1;
		uint32_t pte_vsid= (pte0 >> 7) & 0xFFFFFF;
		uint32_t pte_h   = (pte0 >> 6) & 1;
		uint32_t pte_api = pte0 & 0x3F;

		if (v && pte_vsid == vsid && pte_h == want_h && pte_api == api) {
			uint32_t rpn = (pte1 >> 12) & 0xFFFFF;   // RPN, bits 0-19
			*out_pa = (rpn << 12) | (ea & 0xFFF);
			return true;
		}
	}
	return false;
}

/* --- Explicit-reader, privilege-correct data walk ------------------------- *
 *
 * Keep this mechanism separate from the legacy bool+PA entry points below.
 * Those callers historically treated either BAT validity bit as sufficient and
 * did not supply privilege or access intent; silently tightening them here
 * would change an already-shipped diagnostic route. The canonical transaction
 * consumes this richer result directly instead of trying to recreate evidence
 * from that lossy legacy answer. */

static bool data_bat_address_match(uint32_t batu, uint32_t batl, uint32_t ea,
	                               uint32_t *out_pa)
{
	const uint32_t bl = (batu >> 2) & 0x7ffu;
	const uint32_t hmask = (bl << 17) | 0x1ffffu;
	const uint32_t bepi = batu & 0xfffe0000u;
	const uint32_t brpn = batl & 0xfffe0000u;
	if ((ea & ~hmask) != (bepi & ~hmask))
		return false;
	if (out_pa)
		*out_pa = (brpn & ~hmask) | (ea & hmask);
	return true;
}

static bool data_bat_permission(uint32_t pp, bool write_access)
{
	/* 6xx BAT PP: 00=no access, 01/11=read-only, 10=read/write. */
	return write_access ? pp == 2u : pp != 0u;
}

static bool data_pte_permission(uint32_t key, uint32_t pp, bool write_access)
{
	/* PowerPC 6xx page-protection table. The selected segment key is Ks in
	 * supervisor state and Kp in problem state. Keeping the full table explicit
	 * prevents the common but false shortcut that C=0 denies a store. */
	static const bool allow[2][4][2] = {
		/* key=0: PP 00,01,10 are RW; 11 is read-only. */
		{{true, true}, {true, true}, {true, true}, {true, false}},
		/* key=1: PP 00 none; 01/11 read-only; 10 RW. */
		{{false, false}, {true, false}, {true, true}, {true, false}}
	};
	return allow[key ? 1 : 0][pp & 3u][write_access ? 1 : 0];
}

static uint32_t data_pteg_address(uint32_t vsid, uint32_t page_index,
	                              uint32_t sdr1, bool secondary)
{
	const uint32_t htaborg = sdr1 & 0xffff0000u;
	const uint32_t htabmask = sdr1 & 0x1ffu;
	uint32_t hash = (vsid ^ page_index) & 0x7ffffu;
	if (secondary)
		hash = (~hash) & 0x7ffffu;
	return (htaborg & 0xfe000000u)
	     | ((((htaborg & 0x01ff0000u) >> 16) |
	         ((hash >> 10) & htabmask)) << 16)
	     | ((hash & 0x3ffu) << 6);
}

paged_mmu_data_walk_status_t paged_mmu_walk_data(
	const paged_mmu_arch_state_t *state, uint32_t ea, bool write_access,
	paged_mmu_read_be32_fn read_be32, void *reader_opaque,
	paged_mmu_data_walk_t *out_walk)
{
	if (!out_walk)
		return PAGED_MMU_DATA_INVALID_ARGUMENT;
	*out_walk = paged_mmu_data_walk_t();
	out_walk->status = PAGED_MMU_DATA_INVALID_ARGUMENT;
	out_walk->ea = ea;
	out_walk->bat_pair = 0xffu;
	out_walk->pte_slot = 0xffu;
	if (!state)
		return out_walk->status;

	/* Real mode bypasses both BAT and HTAB, so no physical reader is needed. */
	if ((state->msr & 0x10u) == 0) {
		out_walk->pa = ea;
		out_walk->status = PAGED_MMU_DATA_RESOLVED_REAL;
		return out_walk->status;
	}

	const bool problem_state = (state->msr & 0x4000u) != 0;
	for (uint32_t pair = 0; pair < 4; ++pair) {
		const uint32_t batu = state->bat[8 + pair * 2];
		const uint32_t batl = state->bat[8 + pair * 2 + 1];
		uint32_t pa = 0;
		if (!data_bat_address_match(batu, batl, ea, &pa))
			continue;
		/* A BAT invalid for the current privilege does not participate; a later
		 * BAT or the HTAB may still own the address. A privilege-valid BAT whose
		 * PP denies this access is the selected translation and must not fall
		 * through into a different page mapping. */
		const uint32_t privilege_valid = problem_state ? (batu & 0x1u)
		                                                : (batu & 0x2u);
		if (!privilege_valid)
			continue;
		out_walk->pa = pa;
		out_walk->bat_pair = (uint8_t)pair;
		out_walk->bat_upper = batu;
		out_walk->bat_lower = batl;
		out_walk->pp = (uint8_t)(batl & 0x3u);
		out_walk->status = data_bat_permission(out_walk->pp, write_access)
			? PAGED_MMU_DATA_RESOLVED_BAT : PAGED_MMU_DATA_PROTECTION;
		return out_walk->status;
	}

	const uint32_t sr = state->sr[(ea >> 28) & 0xfu];
	out_walk->relevant_sr = sr;
	/* T=1 names a direct-store segment. It is an architectural fault class,
	 * not a page-table miss and never permission to try same-number memory. */
	if (sr & 0x80000000u) {
		out_walk->status = PAGED_MMU_DATA_DIRECT_STORE;
		return out_walk->status;
	}

	const uint32_t key = problem_state ? ((sr >> 29) & 1u)
	                                   : ((sr >> 30) & 1u);
	out_walk->selected_key = (uint8_t)key;
	if (!read_be32) {
		out_walk->status = PAGED_MMU_DATA_BACKEND_FAILURE;
		return out_walk->status;
	}

	const uint32_t vsid = sr & 0x00ffffffu;
	const uint32_t page_index = (ea >> 12) & 0xffffu;
	const uint32_t api = (page_index >> 10) & 0x3fu;
	for (uint32_t pass = 0; pass < 2; ++pass) {
		const bool secondary = pass != 0;
		const uint32_t pteg = data_pteg_address(vsid, page_index, state->sdr1,
		                                                secondary);
		for (uint32_t slot = 0; slot < 8; ++slot) {
			const uint32_t pte0_address = pteg + slot * 8u;
			uint32_t pte0 = 0;
			if (!read_be32(reader_opaque, pte0_address, &pte0)) {
				out_walk->status = PAGED_MMU_DATA_BACKEND_FAILURE;
				return out_walk->status;
			}
			if ((pte0 & 0x80000000u) == 0 ||
			    ((pte0 >> 7) & 0x00ffffffu) != vsid ||
			    ((pte0 >> 6) & 1u) != (secondary ? 1u : 0u) ||
			    (pte0 & 0x3fu) != api)
				continue;

			const uint32_t pte1_address = pte0_address + 4u;
			uint32_t pte1 = 0;
			if (!read_be32(reader_opaque, pte1_address, &pte1)) {
				out_walk->status = PAGED_MMU_DATA_BACKEND_FAILURE;
				return out_walk->status;
			}
			out_walk->pte_secondary = secondary;
			out_walk->pte_slot = (uint8_t)slot;
			out_walk->pte0_address = pte0_address;
			out_walk->pte1_address = pte1_address;
			out_walk->pte0 = pte0;
			out_walk->pte1 = pte1;
			out_walk->pp = (uint8_t)(pte1 & 0x3u);
			out_walk->pa = (pte1 & 0xfffff000u) | (ea & 0xfffu);
			out_walk->status = data_pte_permission(key, out_walk->pp, write_access)
				? PAGED_MMU_DATA_RESOLVED_PTE : PAGED_MMU_DATA_PROTECTION;
			return out_walk->status;
		}
	}

	out_walk->status = PAGED_MMU_DATA_TRANSLATION_MISS;
	return out_walk->status;
}

/* --- Explicit-reader, privilege-correct instruction walk ----------------- *
 *
 * This is deliberately a sibling of paged_mmu_walk_data rather than a wrapper
 * around the legacy PA-only instruction helper. Fetch faults need the exact
 * selected route and its attributes so a later transaction can revalidate the
 * same evidence without guessing it back from a physical address. */

static paged_mmu_instruction_walk_status_t instruction_selected_status(
	bool permitted, bool guarded,
	paged_mmu_instruction_walk_status_t resolved_status)
{
	/* Keep both attributes in the result, but give protection the selected-fault
	 * precedence. This matters for the architectural R update on a matching PTE:
	 * a denied+guarded PTE is still the selected protection route, while an
	 * otherwise permitted guarded route has no permission-side mutation. */
	if (!permitted)
		return PAGED_MMU_INSTRUCTION_PROTECTION;
	if (guarded)
		return PAGED_MMU_INSTRUCTION_GUARDED;
	return resolved_status;
}

paged_mmu_instruction_walk_status_t paged_mmu_walk_instruction(
	const paged_mmu_arch_state_t *state, uint32_t ea,
	paged_mmu_read_be32_fn read_be32, void *reader_opaque,
	paged_mmu_instruction_walk_t *out_walk)
{
	if (!out_walk)
		return PAGED_MMU_INSTRUCTION_INVALID_ARGUMENT;
	*out_walk = paged_mmu_instruction_walk_t();
	out_walk->status = PAGED_MMU_INSTRUCTION_INVALID_ARGUMENT;
	out_walk->ea = ea;
	out_walk->bat_pair = 0xffu;
	out_walk->pte_slot = 0xffu;
	if (!state)
		return out_walk->status;

	/* IR=0 bypasses IBAT, segment, and HTAB translation. In particular, neither
	 * an SR[N] bit nor a same-number guarded mapping can qualify identity fetch. */
	if ((state->msr & 0x20u) == 0) {
		out_walk->pa = ea;
		out_walk->status = PAGED_MMU_INSTRUCTION_RESOLVED_REAL;
		return out_walk->status;
	}

	const bool problem_state = (state->msr & 0x4000u) != 0;
	for (uint32_t pair = 0; pair < 4; ++pair) {
		const uint32_t batu = state->bat[pair * 2];
		const uint32_t batl = state->bat[pair * 2 + 1];
		uint32_t pa = 0;
		if (!data_bat_address_match(batu, batl, ea, &pa))
			continue;
		const uint32_t privilege_valid = problem_state ? (batu & 0x1u)
		                                                : (batu & 0x2u);
		if (!privilege_valid)
			continue;

		out_walk->pa = pa;
		out_walk->bat_pair = (uint8_t)pair;
		out_walk->bat_upper = batu;
		out_walk->bat_lower = batl;
		out_walk->pp = (uint8_t)(batl & 0x3u);
		out_walk->protection_denied =
			!data_bat_permission(out_walk->pp, /*write_access=*/false);
		/* PEM Table 7-10: IBATxL has no G (guarded) bit; bit 28 (0x8) is
		 * reserved/ignored on instruction BATs (unlike DBATxL). */
		out_walk->guarded = false;
		out_walk->status = instruction_selected_status(
			!out_walk->protection_denied, out_walk->guarded,
			PAGED_MMU_INSTRUCTION_RESOLVED_BAT);
		return out_walk->status;
	}

	const uint32_t sr = state->sr[(ea >> 28) & 0xfu];
	out_walk->relevant_sr = sr;
	if (sr & 0x80000000u) {
		out_walk->status = PAGED_MMU_INSTRUCTION_DIRECT_STORE;
		return out_walk->status;
	}
	if (sr & 0x10000000u) {
		out_walk->status = PAGED_MMU_INSTRUCTION_NO_EXECUTE;
		return out_walk->status;
	}

	const uint32_t key = problem_state ? ((sr >> 29) & 1u)
	                                   : ((sr >> 30) & 1u);
	out_walk->selected_key = (uint8_t)key;
	if (!read_be32) {
		out_walk->status = PAGED_MMU_INSTRUCTION_BACKEND_FAILURE;
		return out_walk->status;
	}

	const uint32_t vsid = sr & 0x00ffffffu;
	const uint32_t page_index = (ea >> 12) & 0xffffu;
	const uint32_t api = (page_index >> 10) & 0x3fu;
	for (uint32_t pass = 0; pass < 2; ++pass) {
		const bool secondary = pass != 0;
		const uint32_t pteg = data_pteg_address(vsid, page_index, state->sdr1,
		                                                secondary);
		for (uint32_t slot = 0; slot < 8; ++slot) {
			const uint32_t pte0_address = pteg + slot * 8u;
			uint32_t pte0 = 0;
			if (!read_be32(reader_opaque, pte0_address, &pte0)) {
				out_walk->status = PAGED_MMU_INSTRUCTION_BACKEND_FAILURE;
				return out_walk->status;
			}
			if ((pte0 & 0x80000000u) == 0 ||
			    ((pte0 >> 7) & 0x00ffffffu) != vsid ||
			    ((pte0 >> 6) & 1u) != (secondary ? 1u : 0u) ||
			    (pte0 & 0x3fu) != api)
				continue;

			const uint32_t pte1_address = pte0_address + 4u;
			uint32_t pte1 = 0;
			if (!read_be32(reader_opaque, pte1_address, &pte1)) {
				out_walk->status = PAGED_MMU_INSTRUCTION_BACKEND_FAILURE;
				return out_walk->status;
			}
			out_walk->pte_secondary = secondary;
			out_walk->pte_slot = (uint8_t)slot;
			out_walk->pte0_address = pte0_address;
			out_walk->pte1_address = pte1_address;
			out_walk->pte0 = pte0;
			out_walk->pte1 = pte1;
			out_walk->pp = (uint8_t)(pte1 & 0x3u);
			out_walk->pa = (pte1 & 0xfffff000u) | (ea & 0xfffu);
			out_walk->protection_denied =
				!data_pte_permission(key, out_walk->pp, /*write_access=*/false);
			out_walk->guarded = (pte1 & 0x8u) != 0;
			out_walk->status = instruction_selected_status(
				!out_walk->protection_denied, out_walk->guarded,
				PAGED_MMU_INSTRUCTION_RESOLVED_PTE);
			return out_walk->status;
		}
	}

	out_walk->status = PAGED_MMU_INSTRUCTION_TRANSLATION_MISS;
	return out_walk->status;
}

static bool paged_mmu_translate_access(const uint32_t sr[16], const uint32_t bat[16],
                                       uint32_t sdr1, uint32_t ea, uint32_t enabled,
                                       int bat_base, uint32_t *out_pa)
{
	uint32_t pa = 0;

	// (1) Real addressing mode (MSR[DR]=0): translation is OFF entirely — BOTH the
	//     BATs AND the page table are bypassed, PA == EA (PEM §7.4.1). This MUST be
	//     checked BEFORE the BAT scan: a DBAT that would otherwise match must NOT
	//     translate under DR=0 (early boot + exception vectors run real-mode and
	//     require strict EA=PA identity). [fix: paged_mmu adversary Finding 1,
	//     2026-06-15 — the prior "BAT applies regardless of MSR[DR]" was wrong.]
	if (!enabled) {
		*out_pa = ea;
		return true;
	}

	// (2) BAT match — data scans DBAT0..3; instruction fetch scans IBAT0..3.
	for (int p = 0; p < 4; p++) {
		uint32_t batu = bat[bat_base + p * 2];
		uint32_t batl = bat[bat_base + p * 2 + 1];
		if (bat_pair_match(batu, batl, ea, &pa)) {
			*out_pa = pa;
			return true;
		}
	}

	// (3) Segment + hashed-PTE walk.
	uint32_t srval = sr[(ea >> 28) & 0xF];

	// T=1 (direct-store / I/O controller) segments are not modelled.
	if (srval & 0x80000000)
		return false;

	uint32_t vsid       = srval & 0x00FFFFFF;          // VSID, SR bits 8-31
	uint32_t page_index = (ea >> 12) & 0xFFFF;         // EA bits 4-19 (16 bits)
	uint32_t api        = (page_index >> 10) & 0x3F;   // top 6 bits of page index

	bool ok = htab_walk(vsid, page_index, api, sdr1, /*secondary=*/false, ea, &pa)
	       || htab_walk(vsid, page_index, api, sdr1, /*secondary=*/true,  ea, &pa);

	/* S3 arm-C DIAGNOSTIC (NS_M18_MMU_LOG, default-OFF): one-shot log of how the executing context
	 * resolves the EmulatorData ConfigInfo EA 0x68ffexxx via the paged MMU — finds the PA the 'pwpc'
	 * read of 0x68ffefe4 lands on (vs the NK-supervisor identity). Page-scoped + capped. */
	{
		static int mmu_log = -1;
		if (mmu_log < 0) mmu_log = getenv("NS_M18_MMU_LOG") ? 1 : 0;
		if (mmu_log && (ea & ~0xFFFu) == 0x68ffe000u) {
			static int n = 0;
			if (n++ < 8)
				fprintf(stderr, "[MMU] ea=%08x sr=%08x vsid=%06x sdr1=%08x -> %s pa=%08x\n",
				        ea, srval, vsid, sdr1, ok ? "HTAB" : "FAULT", ok ? pa : 0);
		}
	}

	if (ok) {
		*out_pa = pa;
		return true;
	}

	return false;   // page fault
}

bool paged_mmu_translate(const uint32_t sr[16], const uint32_t bat[16],
                         uint32_t sdr1, uint32_t ea, uint32_t msr_dr,
                         uint32_t *out_pa)
{
	return paged_mmu_translate_access(sr, bat, sdr1, ea, msr_dr, 8, out_pa);
}

bool paged_mmu_translate_instruction(const uint32_t sr[16], const uint32_t bat[16],
                                     uint32_t sdr1, uint32_t ea, uint32_t msr_ir,
                                     uint32_t *out_pa)
{
	return paged_mmu_translate_access(sr, bat, sdr1, ea, msr_ir, 0, out_pa);
}
