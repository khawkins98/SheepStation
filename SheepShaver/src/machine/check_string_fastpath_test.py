#!/usr/bin/env python3
"""Extracted-source equivalence, fail-closed guard, and mutation suite for #3492
execute_load_string / execute_store_string single-page fast path.
"""

import os
from pathlib import Path
import subprocess
import tempfile
import unittest

MACHINE_DIR = Path(__file__).resolve().parent
SHEEP_DIR = MACHINE_DIR.parent.parent
PPC_EXECUTE = SHEEP_DIR / "src" / "kpx_cpu" / "src" / "cpu" / "ppc" / "ppc-execute.cpp"

COMMON_DEPS = [
    str(SHEEP_DIR / "src" / "kpx_cpu" / "guest_data_mmu_live.cpp"),
    str(MACHINE_DIR / "core99_native_aperture.cpp"),
    str(MACHINE_DIR / "guest_tlb.cpp"),
    str(MACHINE_DIR / "guest_data_mmu.cpp"),
    str(MACHINE_DIR / "paged_mmu.cpp"),
    str(MACHINE_DIR / "paged_mmu_live.cpp"),
    str(MACHINE_DIR / "mmio_bus.cpp"),
    str(MACHINE_DIR / "machine_profile.cpp"),
    str(MACHINE_DIR / "namespace_admission.cpp"),
    str(MACHINE_DIR / "vm_data_realm.cpp"),
]


def extract_fastpath_slice(text: str) -> str:
    start_marker = "static inline uint32 ppc_string_load_be32("
    end_marker = "\n/**\n *\tLoad/Store String Word instruction"
    start = text.index(start_marker)
    end = text.index(end_marker, start)
    return text[start:end]


PREFIX = r'''
#define SHEEPSHAVER 1
#include "guest_xlate.h"
#include "../kpx_cpu/guest_data_mmu_live_platform.h"
#include "mmio_bus.h"
#include "core99_native_aperture.h"
#include "core99_native_route.hpp"
#include "s1_lowmem_view.h"
#include "ns_contract_tripwire.h"
#include "paged_mmu_live.h"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unistd.h>

typedef uint8_t uint8;
typedef uint16_t uint16;
typedef uint32_t uint32;
typedef uint64_t uint64;
typedef uintptr_t uintptr;

static const uint32_t kRamSize = 0x100000u;
static const uint32_t kRomBase = 0x50000000u;
static const uint32_t kSdr1 = 0x00010000u;
alignas(16384) static uint8_t g_ram[kRamSize];
alignas(4096) static uint8_t g_rom[0x1000];

uint32 RAMBase = 0;
uint32 RAMSize = kRamSize;
static uintptr VMBaseDiff = reinterpret_cast<uintptr>(g_ram);
static inline uintptr vm_wrap_address(uint32 a) { return static_cast<uintptr>(a); }

static bool ns_edp_stage6_armed = false;
static uintptr_t ns_lmwo_hook_ppc = 0;
static bool g_nk_copy_requested = false;
static inline bool NsNkCopyAccessRequested() __attribute__((unused));
static inline bool NsNkCopyAccessRequested() { return g_nk_copy_requested; }
static int s_fmc_armed = 0;
static bool ns_2043_cdef_armed = false;
volatile uint32_t ns_m18_vm_shadow_active_flag = 0;
static bool g_sheepmem_census = false;
static inline bool sheepmem_data_census_requested() { return g_sheepmem_census; }
static bool g_shadow_access_interp = false;
static inline bool ns_shadow_access_interp_enabled() { return g_shadow_access_interp; }
volatile uint32_t ns_fl_hle_scope = 0;
static unsigned char g_touch_byte = 0;
static unsigned char *ns_vm_touch_bitmap = nullptr;
static bool ns_source_route_access_active = false;
static bool g_paged_mmu_active = false;
static bool g_opcode_v0227 = false;
static inline bool ns_opcode_test_v0227_data_mmu_scope_active() { return g_opcode_v0227; }
static bool g_opcode_native = false;
static inline bool ns_opcode_test_native_vector_scope_active() { return g_opcode_native; }
static bool g_nk_dsisr_force = false;
static inline bool NsNkCopyDsisrForceAdmitRequested() { return g_nk_dsisr_force; }
static uintptr_t ns_m18_natmem_emu_base = 0;
static uint32_t ns_edp_redirect_live_edp = 0;
static uint32_t ns_kdp_inforec_alias_live_kdp = 0;
static uint32_t ns_irp_redirect_live_irp = 0;
extern "C" { volatile uint32_t ns_s1_low_armed = 0; }
static unsigned g_low_notes = 0;
static bool g_low_note_inconsistent = false;

static inline void ns_xlate_low_note(uint32 ea, uint32 pa, const char *)
{
	++g_low_notes;
	if (!s1::xlate_low_consistent(ea, pa, ns_s1_low_armed != 0))
		g_low_note_inconsistent = true;
}

static inline MMIOBusSpanClass ppc_data_mmio_span(uint32 ea, uint32 width, MMIOResolvedSpan *out)
{
	return MMIOBusClassifySpan(ea, width, out);
}

static newsheep::nkdr::internal::GuestDataMmuCpuSnapshot g_cpu;
namespace newsheep { namespace nkdr { namespace internal {
bool guest_data_mmu_live_capture_cpu_snapshot(GuestDataMmuCpuSnapshot *out)
{
	if (!out) return false;
	*out = g_cpu;
	return true;
}
}}}

__EXTRACTED_FASTPATH__
'''

MAIN_CPP = r'''
#include <vector>

static void be32_put(uint32_t pa, uint32_t v)
{
	g_ram[pa] = (uint8_t)(v >> 24);
	g_ram[pa + 1] = (uint8_t)(v >> 16);
	g_ram[pa + 2] = (uint8_t)(v >> 8);
	g_ram[pa + 3] = (uint8_t)v;
}

static uint32_t be32_get(uint32_t pa)
{
	return ((uint32_t)g_ram[pa] << 24) | ((uint32_t)g_ram[pa + 1] << 16) |
	       ((uint32_t)g_ram[pa + 2] << 8) | g_ram[pa + 3];
}

static uint32_t pteg_base(uint32_t vsid, uint32_t page_index)
{
	const uint32_t hash = (vsid ^ page_index) & 0x7ffffu;
	return (kSdr1 & 0xffff0000u) | ((hash & 0x3ffu) << 6);
}

static uint32_t install_pte(uint32_t ea, uint32_t rpn, uint32_t attrs)
{
	const uint32_t vsid = g_cpu.state.sr[ea >> 28] & 0x00ffffffu;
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

/* Verbatim reference per-byte loop semantics from ppc-execute.cpp for
 * differential verification against ppc_data_string_load_fast / store_fast. */
static void reference_byte_load(uint32 *gprs, int rd, int nb, uint32 ea, uint32 msr, bool xlate)
{
	for (int i = 0; i < nb; ++i) {
		uint32 value = 0;
		if (xlate) {
			uint8_t *host = nullptr;
			uint32_t pa = 0, bits = 0;
			assert(guest_xlate_data(ea + i, 1, false, msr, &host, &pa, &bits) == GUEST_XLATE_OK);
			value = *host;
		} else {
			value = g_ram[(ea + i) - RAMBase];
		}
		switch (i & 3) {
		case 0:
			gprs[rd] = value << 24;
			break;
		case 1:
			gprs[rd] = (gprs[rd] & 0xff00ffffu) | (value << 16);
			break;
		case 2:
			gprs[rd] = (gprs[rd] & 0xffff00ffu) | (value << 8);
			break;
		case 3:
			gprs[rd] = (gprs[rd] & 0xffffff00u) | value;
			rd = (rd + 1) & 0x1f;
			break;
		}
	}
}

static void reference_byte_store(const uint32 *gprs, int rs, int nb, uint32 ea, uint32 msr, bool xlate)
{
	int sh = 24;
	for (int i = 0; i < nb; ++i) {
		const uint32 value = (gprs[rs] >> sh) & 0xffu;
		if (xlate) {
			uint8_t *host = nullptr;
			uint32_t pa = 0, bits = 0;
			assert(guest_xlate_data(ea + i, 1, true, msr, &host, &pa, &bits) == GUEST_XLATE_OK);
			*host = static_cast<uint8_t>(value);
		} else {
			g_ram[(ea + i) - RAMBase] = static_cast<uint8_t>(value);
		}
		sh -= 8;
		if (sh < 0) {
			sh = 24;
			rs = (rs + 1) & 0x1f;
		}
	}
}

static void reset_guards()
{
	ns_edp_stage6_armed = false;
	ns_lmwo_hook_ppc = 0;
	g_nk_copy_requested = false;
	s_fmc_armed = 0;
	ns_2043_cdef_armed = false;
	ns_m18_vm_shadow_active_flag = 0;
	g_sheepmem_census = false;
	g_shadow_access_interp = false;
	ns_ct_state().on = 0;
	ns_fl_hle_scope = 0;
	ns_vm_touch_bitmap = nullptr;
	ns_source_route_access_active = false;
	g_paged_mmu_active = false;
	g_opcode_v0227 = false;
	g_opcode_native = false;
	g_nk_dsisr_force = false;
	ns_m18_natmem_emu_base = 0;
	ns_edp_redirect_live_edp = 0;
	ns_kdp_inforec_alias_live_kdp = 0;
	ns_irp_redirect_live_irp = 0;
	ns_s1_low_armed = 0;
	g_low_notes = 0;
	g_low_note_inconsistent = false;
	newsheep::core99::native_aperture().disable();
}

static uint64_t dummy_mmio_r(void *, uint32_t, unsigned) { return 0; }
static void dummy_mmio_w(void *, uint32_t, unsigned, uint64_t) {}
static const MMIODevice kDummyDev = { "test-mmio", nullptr, dummy_mmio_r, dummy_mmio_w, nullptr };
static bool dummy_barrier() { return true; }
static bool dummy_nat_supports(void *, uint32_t, unsigned, bool) { return false; }
static bool dummy_nat_r(void *, uint32_t, unsigned, uint64_t *) { return false; }
static bool dummy_nat_w(void *, uint32_t, unsigned, uint64_t) { return false; }

static void init_ram_pattern(uint8_t *buf, size_t n, uint32_t seed)
{
	uint32_t x = seed;
	for (size_t i = 0; i < n; ++i) {
		x = x * 1664525u + 1013904223u;
		buf[i] = static_cast<uint8_t>((x >> 16) & 0xffu);
	}
}

static void verify_equivalence_pair(uint32_t msr, uint32_t ea, int reg, int nb, bool xlate)
{
	uint32_t gpr_fast[32], gpr_ref[32];
	for (int r = 0; r < 32; ++r) {
		const uint32_t init = 0xf0e1d2c3u ^ (uint32_t)(r * 0x01010101u);
		gpr_fast[r] = init;
		gpr_ref[r] = init;
	}
	if (nb == 0) {
		// Architectural XER[25:31]==0: zero memory reads/writes, zero GPR updates.
		uint8_t ram_snap[kRamSize];
		memcpy(ram_snap, g_ram, kRamSize);
		assert(ppc_data_string_fastpath_host(msr, ea, 0, false) == nullptr);
		assert(ppc_data_string_fastpath_host(msr, ea, 0, true) == nullptr);
		assert(memcmp(g_ram, ram_snap, kRamSize) == 0);
		return;
	}
	// 1) Load equivalence (dirty initial GPRs test trailing zero-fill & untouched GPRs)
	const uint8 *h_load = ppc_data_string_fastpath_host(msr, ea, (uint32_t)nb, false);
	if (h_load == nullptr) {
		fprintf(stderr, "h_load==nullptr msr=%08x ea=%08x nb=%d xlate=%d low_inconsistent=%d\n",
		        msr, ea, nb, xlate ? 1 : 0, g_low_note_inconsistent ? 1 : 0);
	}
	assert(h_load != nullptr);
	ppc_data_string_load_fast(gpr_fast, reg, nb, h_load);
	reference_byte_load(gpr_ref, reg, nb, ea, msr, xlate);
	assert(memcmp(gpr_fast, gpr_ref, sizeof(gpr_fast)) == 0);

	// 2) Store equivalence on separate scratch copies of g_ram
	uint8_t saved_ram[kRamSize], fast_ram[kRamSize];
	memcpy(saved_ram, g_ram, kRamSize);
	for (int r = 0; r < 32; ++r)
		gpr_fast[r] = 0x11223344u + (uint32_t)(r * 0x03050709u);

	uint8 *h_store = ppc_data_string_fastpath_host(msr, ea, (uint32_t)nb, true);
	assert(h_store != nullptr);
	ppc_data_string_store_fast(gpr_fast, reg, nb, h_store);
	memcpy(fast_ram, g_ram, kRamSize);

	memcpy(g_ram, saved_ram, kRamSize);
	if (xlate)
		guest_xlate_flush_all("test");
	reference_byte_store(gpr_fast, reg, nb, ea, msr, xlate);
	if (memcmp(g_ram, fast_ram, kRamSize) != 0) {
		for (size_t off = 0; off < kRamSize; ++off) {
			if (g_ram[off] != fast_ram[off]) {
				fprintf(stderr, "RAM MISMATCH msr=%08x ea=%08x nb=%d reg=%d xlate=%d off=0x%zx ref=%02x fast=%02x\n",
				        msr, ea, nb, reg, xlate ? 1 : 0, off, g_ram[off], fast_ram[off]);
				break;
			}
		}
	}
	assert(memcmp(g_ram, fast_ram, kRamSize) == 0);
}

int main()
{
	reset_guards();
	init_ram_pattern(g_ram, kRamSize, 0x12345678u);

	// Setup XLATE backing geometry: RAM [0, 1 MiB), ROM [0x50000000, 4 KiB).
	newsheep::nkdr::internal::GuestDataMmuPhysicalGeometry geom;
	geom.ram[0] = newsheep::nkdr::internal::GuestDataMmuPhysicalExtent(
	    0, kRamSize, reinterpret_cast<uintptr_t>(g_ram));
	geom.ram_count = 1;
	geom.rom = newsheep::nkdr::internal::GuestDataMmuPhysicalExtent(
	    kRomBase, sizeof(g_rom), reinterpret_cast<uintptr_t>(g_rom));
	assert(guest_data_mmu_live_register_geometry(geom));
	assert(guest_xlate_add_aperture("test-ap", 0x10060000u, 0x1000u) >= 0);
	assert(guest_xlate_arm());

	g_cpu.state.sdr1 = kSdr1;
	for (unsigned i = 0; i < 16; ++i)
		g_cpu.state.sr[i] = 0x100u + i;
	const uint32_t kMsrDr = 0x10u;

	// Install XLATE PTEs in high logical region [0x10020000..0x10027fff] -> PA [0x00080000..0x00087fff]
	// leaving [0x00010000..0x0001ffff] untouched for HTAB and testing EA != PA above s1::LOW_END.
	for (uint32_t pg = 0; pg < 8; ++pg)
		install_pte(0x10020000u + pg * 0x1000u, 0x80u + pg, 0x2u); // RW
	// Read-only PTE at EA 0x10030000 -> PA 0x00090000 (PP=3)
	install_pte(0x10030000u, 0x90u, 0x3u);
	// Outside-RAM / ROM PA PTE at EA 0x10040000 -> PA 0x50000000
	install_pte(0x10040000u, kRomBase >> 12, 0x2u);
	// Identity low-memory RW PTE at EA 0x00028000 -> PA 0x00028000 (below s1::LOW_END)
	install_pte(0x00028000u, 0x28u, 0x2u);
	// Top-page RW PTE at EA 0xfffff000 -> PA 0x00080000 (verifies top-page wrap refusal)
	install_pte(0xfffff000u, 0x80u, 0x2u);

	// ---- Suite 1: Unpaged Flat RAM (NS_TEST_HEX / DR=0) edge + equivalence ----
	ns_xlate_requested = 0;
	ns_xlate_armed = 0;
	assert(ppc_data_string_fastpath_host(0, 0x4000u, 4, false) == g_ram + 0x4000u);
	// Below gZeroPage (< 0x3000) and above RAMSize refuse cleanly
	assert(ppc_data_string_fastpath_host(0, 0x2000u, 4, false) == nullptr);
	assert(ppc_data_string_fastpath_host(0, 0x2ffeu, 4, false) == nullptr);
	assert(ppc_data_string_fastpath_host(0, kRamSize - 2, 4, false) == nullptr);
	assert(ppc_data_string_fastpath_host(0, 0x5fffe100u, 4, true) == nullptr);
	assert(ppc_data_string_fastpath_host(0, 0x68ffe100u, 4, false) == nullptr);

	// Relocated RAMBase (0x10000000) check
	RAMBase = 0x10000000u;
	VMBaseDiff = reinterpret_cast<uintptr_t>(g_ram) - RAMBase;
	assert(ppc_data_string_fastpath_host(0, 0x10004000u, 16, true) == g_ram + 0x4000u);
	assert(ppc_data_string_fastpath_host(0, 0x10002000u, 4, true) == nullptr);
	RAMBase = 0;
	VMBaseDiff = reinterpret_cast<uintptr_t>(g_ram);

	// Exhaustive flat nb=0..32, 127 across alignments 0..3 and wraps rD=30,31
	verify_equivalence_pair(0, 0x4000u, 5, 0, false);
	for (int align = 0; align < 4; ++align) {
		for (int nb = 1; nb <= 32; ++nb)
			verify_equivalence_pair(0, 0x4000u + (uint32_t)align, 30, nb, false);
		verify_equivalence_pair(0, 0x4000u + (uint32_t)align, 31, 127, false);
		verify_equivalence_pair(0, 0x4000u + (uint32_t)align, 0, 127, false);
	}
	// Exact page-end (4096) succeeds; 1-byte straddle (4097) refuses
	assert(ppc_data_string_fastpath_host(0, 0x4fe0u, 32, false) == g_ram + 0x4fe0u);
	verify_equivalence_pair(0, 0x4fe0u, 29, 32, false);
	verify_equivalence_pair(0, 0x4f81u, 30, 127, false); // 0xf81 + 127 = 4096 exact
	assert(ppc_data_string_fastpath_host(0, 0x4fe1u, 32, false) == nullptr); // 4097 straddle
	assert(ppc_data_string_fastpath_host(0, 0x4f82u, 127, true) == nullptr); // 4097 straddle

	// 32-bit wrap & top page refusal (flat and mapped XLATE)
	assert(ppc_data_string_fastpath_host(0, 0xfffffffeu, 3, false) == nullptr);
	assert(ppc_data_string_fastpath_host(0, 0xfffffffcu, 4, true) == nullptr);
	assert(ppc_data_string_fastpath_host(0, 0xffffffffu, 1, false) == nullptr);
	ns_xlate_requested = 1;
	ns_xlate_armed = 1;
	g_cpu.state.msr = kMsrDr;
	assert(ppc_data_string_fastpath_host(kMsrDr, 0xfffffffcu, 4, false) == nullptr);
	assert(ppc_data_string_fastpath_host(kMsrDr, 0xfffffffeu, 3, true) == nullptr);
	ns_xlate_requested = 0;
	ns_xlate_armed = 0;

	// MSR[LE]=1 refusal
	assert(ppc_data_string_fastpath_host(1u, 0x4000u, 4, false) == nullptr);
	assert(ppc_data_string_fastpath_host(kMsrDr | 1u, 0x10020000u, 4, false) == nullptr);

	// ---- Suite 2: Coherent XLATE DR=1 equivalence, permissions, and fallbacks ----
	ns_xlate_requested = 1;
	ns_xlate_armed = 1;
	g_cpu.state.msr = kMsrDr;

	// Unarmed -> refuses
	ns_xlate_armed = 0;
	assert(ppc_data_string_fastpath_host(kMsrDr, 0x10020000u, 4, false) == nullptr);
	ns_xlate_armed = 1;

	// DR=0 under ns_xlate_armed=1 -> conservative refusal
	assert(ppc_data_string_fastpath_host(0, 0x4000u, 4, false) == nullptr);

	// Valid XLATE RW PTE: full alignment, length, and wrap equivalence (also identity lowmem)
	verify_equivalence_pair(kMsrDr, 0x00028010u, 5, 16, true);
	verify_equivalence_pair(kMsrDr, 0x10020000u, 8, 0, true);
	for (int align = 0; align < 4; ++align) {
		for (int nb = 1; nb <= 32; ++nb)
			verify_equivalence_pair(kMsrDr, 0x10020000u + (uint32_t)align, 30, nb, true);
		verify_equivalence_pair(kMsrDr, 0x10021000u + (uint32_t)align, 31, 127, true);
	}
	// Exact page-end (4096) in XLATE works; 4097 straddle refuses!
	verify_equivalence_pair(kMsrDr, 0x10020fe0u, 5, 32, true);
	verify_equivalence_pair(kMsrDr, 0x10020f81u, 31, 127, true);
	assert(ppc_data_string_fastpath_host(kMsrDr, 0x10020fe1u, 32, false) == nullptr);
	assert(ppc_data_string_fastpath_host(kMsrDr, 0x10020ffeu, 3, true) == nullptr);
	assert(ppc_data_string_fastpath_host(kMsrDr, 0x10020f82u, 127, false) == nullptr);

	// Read-only PTE (PP=3): load hits fast path; store MUST fail-closed (nullptr, no mutation)
	const uint8 *ro_host = ppc_data_string_fastpath_host(kMsrDr, 0x10030010u, 16, false);
	assert(ro_host == g_ram + 0x90010u);
	assert(ppc_data_string_fastpath_host(kMsrDr, 0x10030010u, 16, true) == nullptr);
	assert(ppc_data_string_fastpath_host(kMsrDr, 0x10030010u, 1, true) == nullptr);

	// Unmapped page (DSI) refuses both load & store
	assert(ppc_data_string_fastpath_host(kMsrDr, 0x10050000u, 8, false) == nullptr);
	assert(ppc_data_string_fastpath_host(kMsrDr, 0x10050000u, 8, true) == nullptr);

	// Aperture page refuses
	assert(ppc_data_string_fastpath_host(kMsrDr, 0x10060010u, 8, false) == nullptr);
	assert(ppc_data_string_fastpath_host(kMsrDr, 0x10060010u, 8, true) == nullptr);

	// Non-RAM / ROM backing refuses
	assert(ppc_data_string_fastpath_host(kMsrDr, 0x10040000u, 4, false) == nullptr);
	assert(ppc_data_string_fastpath_host(kMsrDr, 0x10040000u, 4, true) == nullptr);

	// ---- Suite 3: NewWorld XLATE+PagedMMU/EDP admission vs fail-closed guards ----
	// Confirm baseline XLATE hit first
	assert(ppc_data_string_fastpath_host(kMsrDr, 0x10020000u, 16, true) == g_ram + 0x80000u);

	// NewWorld XLATE DR=1 MUST stay LIVE when PagedMmuEnabled() and VM-on EDP stage6 are armed
	const uint32_t kMsrNewWorld = 0xd032u;
	g_paged_mmu_active = true;
	assert(ppc_data_string_fastpath_host(kMsrNewWorld, 0x10020000u, 16, false) == g_ram + 0x80000u);
	assert(ppc_data_string_fastpath_host(kMsrNewWorld, 0x10020000u, 16, true) == g_ram + 0x80000u);
	verify_equivalence_pair(kMsrNewWorld, 0x10020001u, 31, 64, true);

	ns_edp_stage6_armed = true;
	assert(ppc_data_string_fastpath_host(kMsrNewWorld, 0x10020000u, 16, false) == g_ram + 0x80000u);
	assert(ppc_data_string_fastpath_host(kMsrNewWorld, 0x10020000u, 16, true) == g_ram + 0x80000u);
	verify_equivalence_pair(kMsrNewWorld, 0x10020003u, 30, 32, true);
	ns_edp_stage6_armed = false;
	g_paged_mmu_active = false;

	// Common observers still fail-closed under XLATE DR=1
	g_nk_copy_requested = true;
	assert(ppc_data_string_fastpath_host(kMsrDr, 0x10020000u, 16, false) == nullptr);
	g_nk_copy_requested = false;

	s_fmc_armed = 1;
	assert(ppc_data_string_fastpath_host(kMsrDr, 0x10020000u, 16, false) == nullptr);
	s_fmc_armed = 0;

	ns_2043_cdef_armed = true;
	assert(ppc_data_string_fastpath_host(kMsrDr, 0x10020000u, 16, false) == nullptr);
	ns_2043_cdef_armed = false;

	ns_m18_vm_shadow_active_flag = 1;
	assert(ppc_data_string_fastpath_host(kMsrDr, 0x10020000u, 16, false) == nullptr);
	ns_m18_vm_shadow_active_flag = 0;

	g_shadow_access_interp = true;
	assert(ppc_data_string_fastpath_host(kMsrDr, 0x10020000u, 16, false) == nullptr);
	g_shadow_access_interp = false;

	ns_ct_state().on = 1;
	assert(ppc_data_string_fastpath_host(kMsrDr, 0x10020000u, 16, false) == nullptr);
	ns_ct_state().on = 0;

	g_opcode_v0227 = true;
	assert(ppc_data_string_fastpath_host(kMsrDr, 0x10020000u, 16, false) == nullptr);
	g_opcode_v0227 = false;

	g_opcode_native = true;
	assert(ppc_data_string_fastpath_host(kMsrDr, 0x10020000u, 16, false) == nullptr);
	g_opcode_native = false;

	g_nk_dsisr_force = true;
	assert(ppc_data_string_fastpath_host(kMsrDr, 0x10020000u, 16, false) == nullptr);
	g_nk_dsisr_force = false;

	// Arm 1 (Coherent XLATE DR=1) MUST also refuse the 4 opt-in diagnostic observers
	// symmetrically on both load and store paths so per-byte observers keep firing.
	ns_lmwo_hook_ppc = 1;
	assert(ppc_data_string_fastpath_host(kMsrDr, 0x10020000u, 16, false) == nullptr);
	assert(ppc_data_string_fastpath_host(kMsrDr, 0x10020000u, 16, true) == nullptr);
	ns_lmwo_hook_ppc = 0;

	g_sheepmem_census = true;
	assert(ppc_data_string_fastpath_host(kMsrDr, 0x10020000u, 16, false) == nullptr);
	assert(ppc_data_string_fastpath_host(kMsrDr, 0x10020000u, 16, true) == nullptr);
	g_sheepmem_census = false;

	ns_vm_touch_bitmap = &g_touch_byte;
	assert(ppc_data_string_fastpath_host(kMsrDr, 0x10020000u, 16, false) == nullptr);
	assert(ppc_data_string_fastpath_host(kMsrDr, 0x10020000u, 16, true) == nullptr);
	ns_vm_touch_bitmap = nullptr;

	ns_source_route_access_active = true;
	assert(ppc_data_string_fastpath_host(kMsrDr, 0x10020000u, 16, false) == nullptr);
	assert(ppc_data_string_fastpath_host(kMsrDr, 0x10020000u, 16, true) == nullptr);
	ns_source_route_access_active = false;

	// core99 native engine toggle
	const long host_page = sysconf(_SC_PAGESIZE);
	assert(host_page > 0);
	assert(newsheep::core99::native_aperture().configure_backing(
	    reinterpret_cast<uintptr_t>(g_ram),
	    newsheep::core99::kCompatibilityBase,
	    newsheep::core99::kCompatibilitySize,
	    static_cast<uint32_t>(host_page)));
	assert(newsheep::core99::native_aperture().set_execution_barrier(dummy_barrier));
	newsheep::core99::NativeDevice dev;
	dev.supports = dummy_nat_supports;
	dev.read = dummy_nat_r;
	dev.write = dummy_nat_w;
	assert(newsheep::core99::native_aperture().enable(dev));
	assert(ns_core99_native_engine_active());
	assert(ppc_data_string_fastpath_host(kMsrDr, 0x10020000u, 16, false) == nullptr);
	assert(newsheep::core99::native_aperture().disable());
	assert(!ns_core99_native_engine_active());

	// Non-XLATE Arm 2 MUST refuse paged-MMU, EDP stage6, hooks, and shadow/aperture pointers
	ns_xlate_requested = 0;
	ns_xlate_armed = 0;
	assert(ppc_data_string_fastpath_host(0, 0x4000u, 8, false) == g_ram + 0x4000u);

	g_paged_mmu_active = true;
	assert(ppc_data_string_fastpath_host(0, 0x4000u, 8, false) == nullptr);
	assert(ppc_data_string_fastpath_host(kMsrNewWorld, 0x4000u, 8, true) == nullptr);
	g_paged_mmu_active = false;

	ns_edp_stage6_armed = true;
	assert(ppc_data_string_fastpath_host(0, 0x4000u, 8, false) == nullptr);
	ns_edp_stage6_armed = false;

	ns_lmwo_hook_ppc = 1;
	assert(ppc_data_string_fastpath_host(0, 0x4000u, 8, true) == nullptr);
	ns_lmwo_hook_ppc = 0;

	g_sheepmem_census = true;
	assert(ppc_data_string_fastpath_host(0, 0x4000u, 8, false) == nullptr);
	g_sheepmem_census = false;

	ns_fl_hle_scope = 1;
	assert(ppc_data_string_fastpath_host(0, 0x4000u, 8, false) == nullptr);
	ns_fl_hle_scope = 0;

	ns_vm_touch_bitmap = &g_touch_byte;
	assert(ppc_data_string_fastpath_host(0, 0x4000u, 8, true) == nullptr);
	ns_vm_touch_bitmap = nullptr;

	ns_source_route_access_active = true;
	assert(ppc_data_string_fastpath_host(0, 0x4000u, 8, false) == nullptr);
	ns_source_route_access_active = false;

	ns_m18_natmem_emu_base = reinterpret_cast<uintptr_t>(g_ram);
	assert(ppc_data_string_fastpath_host(0, 0x4000u, 8, false) == nullptr);
	ns_m18_natmem_emu_base = 0;

	ns_edp_redirect_live_edp = 0x5000u;
	assert(ppc_data_string_fastpath_host(0, 0x4000u, 8, false) == nullptr);
	ns_edp_redirect_live_edp = 0;

	ns_kdp_inforec_alias_live_kdp = 0x5000u;
	assert(ppc_data_string_fastpath_host(0, 0x4000u, 8, false) == nullptr);
	ns_kdp_inforec_alias_live_kdp = 0;

	ns_irp_redirect_live_irp = 0x5000u;
	assert(ppc_data_string_fastpath_host(0, 0x4000u, 8, false) == nullptr);
	ns_irp_redirect_live_irp = 0;

	ns_s1_low_armed = 1;
	assert(ppc_data_string_fastpath_host(0, 0x4000u, 8, false) == nullptr);
	ns_s1_low_armed = 0;

	// MMIOBus region + aperture refusal (both <= 32 and nb > 32)
	ns_xlate_requested = 1;
	ns_xlate_armed = 1;
	install_pte(0x00070000u, 0x70u, 0x2u);
	assert(MMIOBusRegister(0x00070100u, 0x100u, MMIO_TRAPPED, &kDummyDev));
	// Before MMIO: allowed
	assert(ppc_data_string_fastpath_host(kMsrDr, 0x00070000u, 32, false) == g_ram + 0x70000u);
	// Inside / overlapping MMIO (both <= 32 and 64 bytes) -> MUST refuse!
	assert(ppc_data_string_fastpath_host(kMsrDr, 0x000700f0u, 32, false) == nullptr);
	assert(ppc_data_string_fastpath_host(kMsrDr, 0x000700e0u, 64, true) == nullptr);
	assert(ppc_data_string_fastpath_host(kMsrDr, 0x00070100u, 4, true) == nullptr);
	assert(MMIOBusRegister(0x00071000u, 0x200u, MMIO_APERTURE, &kDummyDev));
	install_pte(0x00071000u, 0x71u, 0x2u);
	assert(ppc_data_string_fastpath_host(kMsrDr, 0x00071010u, 16, false) == nullptr);
	assert(ppc_data_string_fastpath_host(kMsrDr, 0x00070ff0u, 32, false) == nullptr); // cross-page + aperture

	// Randomized equivalence sweep across nb=0..127, offsets, and register wraps
	uint32_t rng = 0xdeadbeefu;
	for (int iter = 0; iter < 500; ++iter) {
		rng = rng * 1664525u + 1013904223u;
		const int nb = static_cast<int>(rng & 127u);
		const int reg = static_cast<int>((rng >> 8) & 31u);
		const uint32_t off = (rng >> 16) & 0xfffu;
		const uint32_t pg = ((rng >> 28) & 7u) * 0x1000u;
		const uint32_t ea = 0x10020000u + pg + off;
		if (nb == 0 || off + (uint32_t)nb <= 0x1000u)
			verify_equivalence_pair(kMsrDr, ea, reg, nb, true);
		else
			assert(ppc_data_string_fastpath_host(kMsrDr, ea, (uint32_t)nb, (iter & 1) != 0) == nullptr);
	}

	assert(!g_low_note_inconsistent);
	printf("test_string_fastpath: all equivalence, xlate, mmio, and fail-closed checks PASSED\n");
	return 0;
}
'''


MUTATIONS = [
    ("drop_straddle_guard", "if (__builtin_expect((ea & 0xfffu) + nb > 0x1000u, 0))", "if (__builtin_expect((ea & 0xfffu) + nb > 0x2000u, 0))"),
    ("drop_wrap_guard", "if (__builtin_expect(last_ea < ea || ea >= UINT32_C(0xfffff000), 0))", "if (false)"),
    ("drop_le_guard", "if (__builtin_expect(nb == 0 || nb > 127u || (msr & 1u) != 0, 0))", "if (__builtin_expect(nb == 0 || nb > 127u, 0))"),
    ("drop_rd_mod32", "rd = (rd + 1) & 0x1f;", "rd = rd + 1;"),
    ("drop_zerofill", "uint32 v = static_cast<uint32>(tail[0]) << 24;", "uint32 v = (gprs[rd] & 0x00ffffffu) | (static_cast<uint32>(tail[0]) << 24);"),
    ("drop_write_perm", "guest_xlate_data(ea, nb, is_write, msr, &host, &pa, &fault_bits) !=", "guest_xlate_data(ea, nb, false, msr, &host, &pa, &fault_bits) !="),
    ("drop_nk_copy_guard", "NsNkCopyAccessRequested() ||", ""),
    ("drop_lmwo_guard", "ns_lmwo_hook_ppc != 0 ||", ""),
    ("drop_sheepmem_census_guard", "sheepmem_data_census_requested() ||", ""),
    ("drop_vm_touch_bitmap_guard", "ns_vm_touch_bitmap != nullptr ||", ""),
    ("drop_source_route_guard", "ns_source_route_access_active ||", ""),
    ("drop_mmio_guard", "if (__builtin_expect(!ppc_data_string_mmio_absent(ea, nb), 0))", "if (false)"),
    ("MUTANT_PAGED_MMU_REFUSES_XLATE", "NsNkCopyDsisrForceAdmitRequested(), 0))", "NsNkCopyDsisrForceAdmitRequested() || g_paged_mmu_active, 0))"),
]


class StringFastpathTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.raw_text = PPC_EXECUTE.read_text(encoding="utf-8")
        cls.extracted = extract_fastpath_slice(cls.raw_text)
        cls.cxx = os.environ.get("CXX", "c++")
        cls.obj_tmp = tempfile.TemporaryDirectory()
        cls.common_flags = [
            "-std=c++11",
            "-Wall",
            "-Wextra",
            "-O2",
            "-DNS_XLATE_ADAPTER_TEST",
            "-DMACHINE_PROFILE_STANDALONE_TEST",
            f"-I{SHEEP_DIR / 'src' / 'include'}",
            f"-I{SHEEP_DIR / 'src' / 'kpx_cpu'}",
            f"-I{SHEEP_DIR.parent / 'shared' / 'include'}",
        ]
        cls.dep_objs = []
        for idx, dep in enumerate(COMMON_DEPS):
            obj = str(Path(cls.obj_tmp.name) / f"dep_{idx}.o")
            res = subprocess.run(
                [cls.cxx, *cls.common_flags, "-c", dep, "-o", obj],
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
                timeout=120,
            )
            if res.returncode != 0:
                raise RuntimeError(f"Failed compiling {dep}:\n{res.stdout}\n{res.stderr}")
            cls.dep_objs.append(obj)

    @classmethod
    def tearDownClass(cls):
        cls.obj_tmp.cleanup()

    def _compile_and_run(self, extracted_src: str, work: Path, strict_warnings: bool = True):
        cpp = work / "harness.cpp"
        bin_path = work / "harness"
        src = PREFIX.replace("__EXTRACTED_FASTPATH__", extracted_src) + "\n" + MAIN_CPP
        cpp.write_text(src, encoding="utf-8")
        cmd = [
            self.cxx,
            *self.common_flags,
            *(["-Werror"] if strict_warnings else []),
            str(cpp),
            *self.dep_objs,
            "-o",
            str(bin_path),
        ]
        comp = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=120)
        self.assertEqual(comp.returncode, 0, msg=comp.stdout + comp.stderr)
        return subprocess.run([str(bin_path)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=30)

    def test_baseline_passes(self):
        with tempfile.TemporaryDirectory() as td:
            res = self._compile_and_run(self.extracted, Path(td), strict_warnings=True)
            self.assertEqual(res.returncode, 0, msg=res.stdout + res.stderr)
            self.assertIn("PASSED", res.stdout)

    def test_mutations_fail(self):
        for name, target, replacement in MUTATIONS:
            with self.subTest(mutant=name):
                self.assertIn(target, self.extracted, msg=f"target missing for {name}")
                mutated = self.extracted.replace(target, replacement, 1)
                with tempfile.TemporaryDirectory() as td:
                    res = self._compile_and_run(mutated, Path(td), strict_warnings=False)
                    self.assertNotEqual(res.returncode, 0, msg=f"mutant {name} unexpectedly survived")


if __name__ == "__main__":
    unittest.main(verbosity=2)
