/*
 *  test_guest_xlate_adapter.cpp - #1621 S3 PR1: the live XLATE adapter
 *  (guest_xlate.h, compiled out of kpx_cpu/guest_data_mmu_live.cpp unless
 *  NS_XLATE_ADAPTER_TEST is defined, which only this fixture does).
 *
 *  What this adds over test_guest_tlb (the library): the adapter's own decisions --
 *  that a served access names host bytes inside the REGISTERED RAM geometry (and
 *  never a frame outside it), that R/C reach the guest's big-endian PTE word through
 *  the live atomic CAS, that a granted store is still found after its READ slot is
 *  reused by another page (both tables are peeked), that apertures and page
 *  straddles are refused before any walk, that a fetch decodes the big-endian word,
 *  and that the HLE resolver falls back to the page-list frame.
 *
 *  Expected values come from the PowerPC 6xx PTE layout and from the fixture's own
 *  byte placement, not from the implementation.  NOT covered: the emulator glue
 *  (ppc-execute.cpp interlock, census, S1a coupling), which needs a CPU.
 */
#include "guest_xlate.h"
#include "../../kpx_cpu/guest_data_mmu_live_platform.h"
#include "mmio_bus.h"
#include "nk_kdp_identity.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

using namespace newsheep::nkdr::internal;

static unsigned n_pass;
#define CHECK(c) do { assert(c); ++n_pass; } while (0)

static const uint32_t kRamSize = 0x100000u;
static const uint32_t kRomBase = 0x50000000u;
static const uint32_t kSdr1 = 0x00010000u;   /* HTABORG 0x10000, HTABMASK 0 (64 KiB) */
alignas(8) static uint8_t ram[kRamSize];
alignas(8) static uint8_t rom[0x1000];

static GuestDataMmuCpuSnapshot cpu;

extern "C" {
ns_xlate_jit_tlb_tables_t ns_xlate_jit_tlb;
uint16_t ns_xlate_jit_tlb_seg_mask = 0;
ns_xlate_jit_tlb_meta_t ns_xlate_jit_tlb_meta = {};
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

static void be32_put(uint32_t pa, uint32_t v)
{
	ram[pa] = (uint8_t)(v >> 24); ram[pa + 1] = (uint8_t)(v >> 16);
	ram[pa + 2] = (uint8_t)(v >> 8); ram[pa + 3] = (uint8_t)v;
}
static uint32_t be32_get(uint32_t pa)
{
	return ((uint32_t)ram[pa] << 24) | ((uint32_t)ram[pa + 1] << 16) |
	       ((uint32_t)ram[pa + 2] << 8) | ram[pa + 3];
}

/* Primary-hash PTEG for a 64 KiB HTAB (HTABMASK 0). */
static uint32_t pteg_base(uint32_t vsid, uint32_t page_index)
{
	const uint32_t hash = (vsid ^ page_index) & 0x7ffffu;
	return (kSdr1 & 0xffff0000u) | ((hash & 0x3ffu) << 6);
}
/* Install (or replace) the PTE for `ea` and return the PA of its pte1 word. */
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

static guest_tlb_page_list_status_t page_list(void *, uint32_t ea, uint32_t *frame,
                                              bool *writable)
{
	if ((ea & 0xfffff000u) == 0x00070000u) {
		*frame = 0x0000a000u;
		*writable = true;
		return GUEST_TLB_PAGE_LIST_RESIDENT;
	}
	return GUEST_TLB_PAGE_LIST_NONRESIDENT;
}

static const uint32_t kMsrDr = 0x10u, kMsrIr = 0x20u;

extern "C" {
guest_tlb_resolve_status_t guest_xlate_hle_resolve_flat(
	uint32_t ea, bool write, guest_tlb_flat_page_list_info_fn flat_info, void *opaque,
	uint8_t **out_host, uint32_t *out_pa);
void guest_xlate_pa_index_record(uint32_t pa_page, uint32_t ea_page);
unsigned guest_xlate_pa_index_take_aliases(uint32_t pa_page, uint32_t exclude_ea_page,
                                           uint32_t *out, unsigned cap, bool *out_overflow);
void guest_xlate_pa_index_reset(void);
void guest_xlate_get_pa_index_stats(guest_tlb_pa_index_stats_t *out);
}

int main()
{
	uint8_t *host = 0;
	uint32_t pa = 0, bits = 0, word = 0;

	/* Unarmed: nothing is served. */
	CHECK(guest_xlate_data(0x3000u, 4, false, kMsrDr, &host, &pa, &bits) == GUEST_XLATE_UNSERVED);

	/* Arming needs the registered geometry. */
	CHECK(!guest_xlate_arm());
	GuestDataMmuPhysicalGeometry g;
	g.ram[0] = GuestDataMmuPhysicalExtent(0, kRamSize, reinterpret_cast<uintptr_t>(ram));
	g.ram_count = 1;
	g.rom = GuestDataMmuPhysicalExtent(kRomBase, sizeof(rom), reinterpret_cast<uintptr_t>(rom));
	CHECK(guest_data_mmu_live_register_geometry(g));
	CHECK(guest_xlate_add_aperture("test-aperture", 0x00060010u, 0x10u) >= 0);  /* rounds to the page */
	CHECK(guest_xlate_arm());

	cpu.state.sdr1 = kSdr1;
	cpu.state.msr = kMsrDr | kMsrIr;
	for (unsigned i = 0; i < 16; ++i)
		cpu.state.sr[i] = 0x100u + i;

	/* PTE: EA 0x3000 -> PA 0x7000, PP=2 (read/write), R and C clear. */
	const uint32_t pte1 = install_pte(0x3000u, 0x7u, 0x2u);
	CHECK(guest_xlate_data(0x3010u, 4, false, kMsrDr, &host, &pa, &bits) == GUEST_XLATE_OK);
	CHECK(pa == 0x7010u && host == ram + 0x7010u);
	CHECK((be32_get(pte1) & 0x100u) != 0);          /* R set by the read */
	CHECK((be32_get(pte1) & 0x080u) == 0);          /* C not set by a read */
	CHECK(guest_xlate_served_host(0x3010u, 4, kMsrDr) == ram + 0x7010u);
	/* The first store to a clean page misses once and sets C. */
	CHECK(guest_xlate_data(0x3010u, 4, true, kMsrDr, &host, &pa, &bits) == GUEST_XLATE_OK);
	CHECK(host == ram + 0x7010u && (be32_get(pte1) & 0x080u) != 0);

	/* A granted store whose READ slot another page has since taken is still found
	 * (EA 0x01003000 shares slot (ea >> 12) & 4095 with 0x3000). */
	install_pte(0x01003000u, 0x9u, 0x2u);
	CHECK(guest_xlate_data(0x01003000u, 4, false, kMsrDr, &host, &pa, &bits) == GUEST_XLATE_OK);
	CHECK(host == ram + 0x9000u);
	CHECK(guest_xlate_data(0x3020u, 4, true, kMsrDr, &host, &pa, &bits) == GUEST_XLATE_OK);
	CHECK(guest_xlate_served_host(0x3020u, 4, kMsrDr) == ram + 0x7020u);

	/* A span crossing a 4 KiB page goes to the composite path, before any walk. */
	CHECK(guest_xlate_data(0x3ffeu, 4, false, kMsrDr, &host, &pa, &bits) == GUEST_XLATE_STRADDLE);
	/* No PTE: the guest's DSI, "no translation" (DSISR bit 1), plus the store bit. */
	CHECK(guest_xlate_data(0x00050000u, 4, true, kMsrDr, &host, &pa, &bits) == GUEST_XLATE_FAULT);
	CHECK(bits == (0x40000000u | 0x02000000u));
	/* An aperture is never translated, and is answered before the straddle test. */
	CHECK(guest_xlate_data(0x00060ffeu, 4, false, kMsrDr, &host, &pa, &bits) == GUEST_XLATE_APERTURE);
	CHECK(guest_xlate_is_aperture(0x00060000u) && !guest_xlate_is_aperture(0x00061000u));
	CHECK(guest_xlate_served_host(0x00060000u, 4, kMsrDr) == 0);
	/* A frame outside the registered RAM is never served, and its entry is dropped. */
	install_pte(0x4000u, 0x200u, 0x2u);               /* PA 0x00200000 > RAM */
	CHECK(guest_xlate_data(0x4000u, 4, false, kMsrDr, &host, &pa, &bits) == GUEST_XLATE_UNSERVED);
	CHECK(guest_xlate_served_host(0x4000u, 4, kMsrDr) == 0);
	/* Read-only PP=3: a load is served, a store is the guest's protection DSI. */
	install_pte(0x5000u, 0xbu, 0x3u);
	CHECK(guest_xlate_data(0x5000u, 4, false, kMsrDr, &host, &pa, &bits) == GUEST_XLATE_OK);
	CHECK(guest_xlate_data(0x5000u, 4, true, kMsrDr, &host, &pa, &bits) == GUEST_XLATE_FAULT);
	CHECK(bits == (0x08000000u | 0x02000000u));

	/* Fetch decodes the big-endian word at the PA the map names. */
	be32_put(0x7100u, 0x7c0802a6u);                   /* mflr r0 */
	CHECK(guest_xlate_fetch(0x3100u, kMsrIr, &word, &pa) == GUEST_XLATE_OK);
	CHECK(word == 0x7c0802a6u && pa == 0x7100u);
	CHECK(guest_xlate_fetch(0x00050000u, kMsrIr, &word, &pa) == GUEST_XLATE_FAULT);
	CHECK(guest_xlate_fetch(0x3100u, 0u, &word, &pa) == GUEST_XLATE_UNSERVED);  /* IR=0 */

	/* #1621 S3: the decode-cache check translates exactly like the fetch (same verdicts),
	 * reads no word and leaves the fetch[] counters alone; a frame the fetch could not
	 * read a word from is UNSERVED here too, so the cache never records it. */
	{
		guest_xlate_counts_t before, after;
		guest_xlate_get_counts(&before);
		CHECK(guest_xlate_fetch_pa(0x3104u, kMsrIr, &pa) == GUEST_XLATE_OK && pa == 0x7104u);
		CHECK(guest_xlate_fetch_pa(0x00050000u, kMsrIr, &pa) == GUEST_XLATE_FAULT);
		CHECK(guest_xlate_fetch_pa(0x00060000u, kMsrIr, &pa) == GUEST_XLATE_APERTURE);
		CHECK(guest_xlate_fetch_pa(0x3100u, 0u, &pa) == GUEST_XLATE_UNSERVED);   /* IR=0 */
		install_pte(0x00090000u, 0x200u, 0x2u);   /* PA 0x200000: outside the 1 MiB RAM */
		CHECK(guest_xlate_fetch_pa(0x00090000u, kMsrIr, &pa) == GUEST_XLATE_UNSERVED);
		CHECK(guest_xlate_fetch(0x00090000u, kMsrIr, &word, &pa) == GUEST_XLATE_UNSERVED);
		guest_xlate_get_counts(&after);
		CHECK(after.fetch[GUEST_XLATE_UNSERVED] == before.fetch[GUEST_XLATE_UNSERVED] + 1);
		after.fetch[GUEST_XLATE_UNSERVED] -= 1;
		CHECK(memcmp(before.fetch, after.fetch, sizeof before.fetch) == 0);
	}

	/* tlbie drops the cached translation: after the guest remaps the page and issues
	 * tlbie, the next access walks again and finds the new frame. */
	CHECK(guest_xlate_data(0x3010u, 4, false, kMsrDr, &host, &pa, &bits) == GUEST_XLATE_OK);
	CHECK(pa == 0x7010u);                             /* re-cache the read entry */
	install_pte(0x3000u, 0xcu, 0x2u | 0x180u);
	CHECK(guest_xlate_data(0x3010u, 4, false, kMsrDr, &host, &pa, &bits) == GUEST_XLATE_OK);
	CHECK(pa == 0x7010u);                             /* stale until invalidated */
	guest_xlate_invalidate_page(0x3000u);
	CHECK(guest_xlate_data(0x3010u, 4, false, kMsrDr, &host, &pa, &bits) == GUEST_XLATE_OK);
	CHECK(pa == 0xc010u && host == ram + 0xc010u);
	CHECK(guest_xlate_fetch_pa(0x3100u, kMsrIr, &pa) == GUEST_XLATE_OK && pa == 0xc100u);
	/* Segment-scoped mtsr flush: out-of-range sr_idx is a no-op; flushing a different
	 * segment preserves segment 0's cached PTE; flushing segment 0 clears it and counts
	 * flush_mtsr. */
	guest_xlate_flush_segment(16u);
	CHECK(guest_xlate_served_host(0x3010u, 4, kMsrDr) == ram + 0xc010u);
	guest_xlate_flush_segment(1u);
	CHECK(guest_xlate_served_host(0x3010u, 4, kMsrDr) == ram + 0xc010u);
	guest_xlate_flush_segment(0u);
	CHECK(guest_xlate_served_host(0x3010u, 4, kMsrDr) == 0);
	guest_xlate_flush_all("mtsr");
	CHECK(guest_xlate_served_host(0x3010u, 4, kMsrDr) == 0);

	/* HLE: no PTE, the NanoKernel page list holds the frame; not cached for the CPU. */
	CHECK(guest_xlate_hle_resolve(0x00070010u, false, page_list, &host, &pa) ==
	      GUEST_TLB_RESOLVE_PAGE_LIST);
	CHECK(pa == 0x0000a010u && host == ram + 0xa010u);
	CHECK(guest_xlate_served_host(0x00070010u, 4, kMsrDr) == 0);
	CHECK(guest_xlate_hle_resolve(0x00080000u, false, page_list, &host, &pa) ==
	      GUEST_TLB_RESOLVE_REFUSED_NONRESIDENT);
	CHECK(guest_xlate_hle_resolve(0x00060000u, false, page_list, &host, &pa) ==
	      GUEST_TLB_RESOLVE_APERTURE);

	/* #1621 S3 review gap 1 (B-prime): the HLE resolver honours write intent.  A read
	 * resolution of a clean PTE page sets R only; a write resolution sets C through the same
	 * CAS the CPU lanes use; a write to a PP=3 (read-only) page is refused for protection,
	 * which ns_xlate_hle_host turns into a fail-stop (gap 2) instead of a flat pointer. */
	{
		const uint32_t hp = install_pte(0x000a0000u, 0xdu, 0x2u);
		CHECK(guest_xlate_hle_resolve(0x000a0010u, false, page_list, &host, &pa) ==
		      GUEST_TLB_RESOLVE_MAP);
		CHECK(pa == 0xd010u && (be32_get(hp) & 0x100u) != 0 && (be32_get(hp) & 0x080u) == 0);
		guest_xlate_flush_all("other");
		CHECK(guest_xlate_hle_resolve(0x000a0010u, true, page_list, &host, &pa) ==
		      GUEST_TLB_RESOLVE_MAP);
		CHECK(pa == 0xd010u && host == ram + 0xd010u && (be32_get(hp) & 0x080u) != 0);
		install_pte(0x000b0000u, 0xeu, 0x3u);
		CHECK(guest_xlate_hle_resolve(0x000b0000u, true, page_list, &host, &pa) ==
		      GUEST_TLB_RESOLVE_REFUSED_PROTECTION);
		CHECK(guest_xlate_hle_resolve(0x000b0000u, false, page_list, &host, &pa) ==
		      GUEST_TLB_RESOLVE_MAP && pa == 0xe000u);
	}

	guest_xlate_counts_t c;
	guest_xlate_get_counts(&c);
	CHECK(c.tlbie == 1 && c.flush_mtsr == 3 && c.flush_other == 1);
	CHECK(c.data[1][GUEST_XLATE_FAULT] == 2 && c.data[0][GUEST_XLATE_STRADDLE] == 1);

	/* Same low EA, distinct supervisor. A stale hit must still stop even
	 * when the old frame remains backed by RAM. */
	{
		const auto saved = cpu;
		auto &id = ns_nk_kdp_identity_state();
		id.mode = NS_NK_KDP_MODE_IDENTITY;
		ns_nk_identity_establish(id, 0x3e000, 0x40000, NS_NK_ID_SRC_FIXTURE, true);
		CHECK(ns_nk_identity_note_sdr1(id, kSdr1, id.kdp, 0, kRamSize) == NS_NK_SDR1_FOREIGN);
		cpu.owner_cookie = cpu.scope_serial = 1;
		cpu.pc = 0x20000;
		cpu.sprg0 = 0x22000;
		cpu.state.msr = kMsrDr | 1u;
		const uint32_t slot = install_pte(4, 0xdu, 2u);
		CHECK(guest_xlate_data(4, 4, true, kMsrDr, &host, &pa, &bits) == GUEST_XLATE_OK);
		CHECK(pa == 0xd004 && host == ram + pa);
		auto matches = [&]() {
			return guest_xlate_foreign_low_matches(cpu.pc, 4, 4, true, kMsrDr, pa, host);
		};
		CHECK(matches());
		CHECK(guest_xlate_data(4, 4, false, kMsrDr, &host, &pa, &bits) == GUEST_XLATE_OK);
		CHECK(guest_xlate_foreign_low_matches(cpu.pc, 4, 4, false, kMsrDr, pa, host));
		CHECK(!guest_xlate_foreign_low_matches(cpu.pc, 4, 4, false, kMsrDr, pa, ram + 0x4004));
		CHECK(!guest_xlate_foreign_low_matches(cpu.pc + 4, 4, 4, false, kMsrDr, pa, host));
		cpu.owner_cookie = 0;
		CHECK(!matches());
		cpu.owner_cookie = 1;
		cpu.state.msr &= ~1u;
		CHECK(!matches());
		cpu.state.msr |= 1u;
		cpu.sprg0 = id.kdp;
		CHECK(!matches());
		cpu.sprg0 = 0x22000;
		be32_put(slot, 0xd003u);
		CHECK(!matches());
		be32_put(slot, 0xe002u);
		CHECK(!matches());
		be32_put(slot, 0xd182u);
		CHECK(matches());
		cpu.state.sdr1 = id.kernel_sdr1;
		CHECK(!matches());
		ns_nk_identity_reset_boot(id);
		cpu = saved;
	}

	/* A new boot reuses the host aperture, but neither its admission nor a
	 * cached physical frame can carry over from the previous guest map. */
	CHECK(guest_xlate_fetch_pa(0x3100u, kMsrIr, &pa) == GUEST_XLATE_OK && pa == 0xc100u);
	guest_xlate_reset_boot();
	CHECK(!guest_xlate_adapter_ready());
	CHECK(guest_xlate_fetch_pa(0x3100u, kMsrIr, &pa) == GUEST_XLATE_UNSERVED);
	CHECK(guest_xlate_is_aperture(0x00060000u));
	install_pte(0x3000u, 0x7u, 0x2u);
	CHECK(guest_xlate_arm());
	CHECK(guest_xlate_fetch_pa(0x3100u, kMsrIr, &pa) == GUEST_XLATE_OK && pa == 0x7100u);
	CHECK(guest_xlate_fetch_pa(0x00060000u, kMsrIr, &pa) == GUEST_XLATE_APERTURE);

	/* Fallback aperture: pre-VM admits flat miss, mapped translates, VM closes fallback. */
	{
		bool fb_admit = true;
		auto fb_fn = [](void *opaque, uint32_t) -> bool {
			return *static_cast<const bool *>(opaque);
		};
		CHECK(guest_xlate_add_fallback_aperture("test-fallback", 0x000c0000u, 0x00010000u,
		                                        +fb_fn, &fb_admit) >= 0);
		CHECK(!guest_xlate_is_eager_aperture(0x000c0000u));
		CHECK(guest_xlate_is_eager_aperture(0x00060000u));
		CHECK(guest_xlate_is_fallback_admitted(0x000c0010u));
		CHECK(guest_xlate_data(0x000c0010u, 4, false, kMsrDr, &host, &pa, &bits) ==
		      GUEST_XLATE_APERTURE);
		install_pte(0x000c0000u, 0x7u, 0x2u);
		CHECK(guest_xlate_data(0x000c0010u, 4, false, kMsrDr, &host, &pa, &bits) ==
		      GUEST_XLATE_OK && pa == 0x7010u);
		fb_admit = false;
		CHECK(!guest_xlate_is_fallback_admitted(0x000c1010u));
		CHECK(guest_xlate_data(0x000c1010u, 4, false, kMsrDr, &host, &pa, &bits) ==
		      GUEST_XLATE_FAULT && bits == 0x40000000u);
		CHECK(guest_xlate_fetch_pa(0x000c1010u, kMsrIr, &pa) == GUEST_XLATE_FAULT);
		fb_admit = true;
		CHECK(guest_xlate_fetch_pa(0x000c1010u, kMsrIr, &pa) == GUEST_XLATE_APERTURE);
	}

	/* #2871 Stage 4 (S5 closure): live adapter FlatPageList dirtying via atomic RAM CAS. */
	{
		const uint32_t flat_pa = 0x00030000u;
		guest_tlb_flat_page_list_t fl = { flat_pa, 0x100u, kSdr1 & 0xffff0000u, 0x10000u };
		auto fl_cb = [](void *opaque, guest_tlb_flat_page_list_t *out) -> bool {
			*out = *static_cast<const guest_tlb_flat_page_list_t *>(opaque);
			return true;
		};
		/* Direct resident entry at EA 0x00070000 -> PA 0x0000a000 (clean). */
		const uint32_t d_dir = flat_pa + (0x00070000u >> 12) * 4u;
		be32_put(d_dir, 0x0000a000u | GUEST_TLB_M68PD_RESIDENT);
		CHECK(guest_xlate_hle_resolve_flat(0x00070010u, false, +fl_cb, &fl, &host, &pa) ==
		      GUEST_TLB_RESOLVE_PAGE_LIST);
		CHECK(pa == 0x0000a010u && host == ram + 0xa010u);
		CHECK((be32_get(d_dir) & (GUEST_TLB_M68PD_USED | GUEST_TLB_M68PD_MODIFIED)) == 0);
		CHECK(guest_xlate_hle_resolve_flat(0x00070010u, true, +fl_cb, &fl, &host, &pa) ==
		      GUEST_TLB_RESOLVE_PAGE_LIST);
		CHECK(pa == 0x0000a010u && host == ram + 0xa010u);
		CHECK((be32_get(d_dir) & (GUEST_TLB_M68PD_USED | GUEST_TLB_M68PD_MODIFIED)) ==
		      (GUEST_TLB_M68PD_USED | GUEST_TLB_M68PD_MODIFIED));

		/* Write-protected direct entry: refused without dirtying. */
		const uint32_t d_wp = flat_pa + (0x00071000u >> 12) * 4u;
		be32_put(d_wp, 0x0000b000u | GUEST_TLB_M68PD_RESIDENT | GUEST_TLB_M68PD_WRITE_PROTECT);
		CHECK(guest_xlate_hle_resolve_flat(0x00071004u, true, +fl_cb, &fl, &host, &pa) ==
		      GUEST_TLB_RESOLVE_REFUSED_PROTECTION);
		CHECK((be32_get(d_wp) & (GUEST_TLB_M68PD_USED | GUEST_TLB_M68PD_MODIFIED)) == 0);

		/* M68pdInHTAB linked to a valid clean PTE under another VSID: dirties BOTH PTE and desc. */
		const uint32_t ea_inhtab = 0x00072000u;
		const uint32_t saved_sr0 = cpu.state.sr[0];
		cpu.state.sr[0] = 0x222u;
		const uint32_t linked_pte1 = install_pte(ea_inhtab, 0x0000cu, 0x2u);
		cpu.state.sr[0] = saved_sr0;
		const uint32_t pte_idx = (linked_pte1 - 4u - (kSdr1 & 0xffff0000u)) >> 3;
		const uint32_t d_inhtab = flat_pa + (ea_inhtab >> 12) * 4u;
		be32_put(d_inhtab, (pte_idx << 12) | GUEST_TLB_M68PD_IN_HTAB | GUEST_TLB_M68PD_RESIDENT);
		CHECK(guest_xlate_hle_resolve_flat(ea_inhtab + 8u, true, +fl_cb, &fl, &host, &pa) ==
		      GUEST_TLB_RESOLVE_PAGE_LIST);
		CHECK(pa == 0x0000c008u && host == ram + 0xc008u);
		CHECK((be32_get(linked_pte1) & 0x180u) == 0x180u);
		CHECK((be32_get(d_inhtab) & 0x18u) == 0x18u);

		guest_tlb_stats_t ts = {};
		guest_xlate_get_tlb_stats(&ts);
		CHECK(ts.hle_page_list_writes >= 2 && ts.hle_page_list_dirty_updates >= 2 &&
		      ts.hle_page_list_dirty_inhtab >= 1);
	}

	/* #2871 Stage 4: live adapter PA->EA reverse index integration through guest_xlate_fetch_pa. */
	{
		guest_xlate_pa_index_reset();
		const uint32_t ea_a = 0x00034000u;
		const uint32_t ea_b = 0x00035000u;
		install_pte(ea_a, 0x0000du, 0x2u);
		install_pte(ea_b, 0x0000du, 0x2u);   /* multi-EA alias onto PA 0x0000d000 */
		CHECK(guest_xlate_fetch_pa(ea_a + 0x10u, kMsrIr, &pa) == GUEST_XLATE_OK &&
		      pa == 0x0000d010u);
		CHECK(guest_xlate_fetch_pa(ea_b + 0x20u, kMsrIr, &pa) == GUEST_XLATE_OK &&
		      pa == 0x0000d020u);

		/* Simulate eviction of ea_a via tlbie + flush_all: PA index must still remember ea_a. */
		guest_xlate_invalidate_page(ea_a);
		guest_xlate_flush_all("other");
		uint32_t aliases[4] = {};
		bool ovf = true;
		const uint64_t ep = g_guest_tlb_fetch_epoch;
		CHECK(guest_xlate_pa_index_take_aliases(0x0000d000u, ea_b, aliases, 4, &ovf) == 1);
		CHECK(aliases[0] == ea_a && !ovf && g_guest_tlb_fetch_epoch != ep);

		/* Negative: static arena BAT & low-vector identity aliases are skipped by the index. */
		guest_xlate_pa_index_record(0x00f01000u, 0x68001000u);
		guest_xlate_pa_index_record(0x00001000u, 0x00001000u);
		CHECK(guest_xlate_pa_index_take_aliases(0x00f01000u, 0x00f01000u, aliases, 4, &ovf) == 0);
		CHECK(guest_xlate_pa_index_take_aliases(0x00001000u, 0x00002000u, aliases, 4, &ovf) == 0);

		/* Boot reset clears PA index so old boot aliases never carry over. */
		guest_xlate_pa_index_record(0x0000e000u, 0x00041000u);
		guest_xlate_reset_boot();
		CHECK(guest_xlate_arm());
		CHECK(guest_xlate_pa_index_take_aliases(0x0000e000u, 0x00042000u, aliases, 4, &ovf) == 0);
	}

	/* Side- and range-scoped BAT flush through the live adapter + selective JIT mirror
	 * clear helpers (ns_xlate_jit_tlb_clear_page/segment/bat_range). */
	{
		const uint32_t ea_in = 0x00021000u;
		const uint32_t ea_out = 0x00081000u;
		install_pte(ea_in, 0x0000du, 0x2u | 0x180u);
		install_pte(ea_out, 0x0000eu, 0x2u | 0x180u);
		CHECK(guest_xlate_data(ea_in, 4, false, kMsrDr, &host, &pa, &bits) == GUEST_XLATE_OK);
		CHECK(guest_xlate_data(ea_out, 4, false, kMsrDr, &host, &pa, &bits) == GUEST_XLATE_OK);
		CHECK(guest_xlate_fetch_pa(ea_in, kMsrIr, &pa) == GUEST_XLATE_OK);
		CHECK(guest_xlate_fetch_pa(ea_out, kMsrIr, &pa) == GUEST_XLATE_OK);

		guest_xlate_counts_t c0, c1;
		guest_xlate_get_counts(&c0);
		const uint64_t ep0 = g_guest_tlb_fetch_epoch;
		/* Invalid-to-invalid BATU does not flush or count flush_bat. */
		guest_xlate_flush_bat(true, 0u, 0x00020000u);
		guest_xlate_get_counts(&c1);
		CHECK(c1.flush_bat == c0.flush_bat && g_guest_tlb_fetch_epoch == ep0);
		CHECK(guest_xlate_served_host(ea_in, 4, kMsrDr) == ram + 0xd000u);

		/* DBAT covering [0x00020000, 0x00040000) clears ea_in data only, leaves ea_out
		 * data intact, and never bumps fetch epoch. */
		guest_xlate_flush_bat(true, 0x00020000u | 0x3u, 0u);
		guest_xlate_get_counts(&c1);
		CHECK(c1.flush_bat == c0.flush_bat + 1u && g_guest_tlb_fetch_epoch == ep0);
		CHECK(guest_xlate_served_host(ea_in, 4, kMsrDr) == 0);
		CHECK(guest_xlate_served_host(ea_out, 4, kMsrDr) == ram + 0xe000u);

		/* IBAT covering [0x00020000, 0x00040000) clears ea_in fetch and bumps epoch, while
		 * preserving ea_out data. */
		guest_xlate_flush_bat(false, 0x00020000u | 0x3u, 0u);
		guest_xlate_get_counts(&c1);
		CHECK(c1.flush_bat == c0.flush_bat + 2u && g_guest_tlb_fetch_epoch != ep0);
		CHECK(guest_xlate_served_host(ea_out, 4, kMsrDr) == ram + 0xe000u);

		/* Selective JIT mirror helpers (asymmetric 2048 ld / 512 st + O(populated) bitmaps): */
		memset(&ns_xlate_jit_tlb, 0, sizeof(ns_xlate_jit_tlb));
		ns_xlate_jit_tlb_clear_meta();
		const uint64_t b1 = 0x111100000000ull;
		const uint64_t b2 = 0x222200000000ull;
		ns_xlate_jit_tlb_put(0u, 0x10005000u, kMsrDr, b1);
		ns_xlate_jit_tlb_put(1u, 0x10005000u, kMsrDr, b1);
		ns_xlate_jit_tlb_put(0u, 0x20009000u, kMsrDr, b2);
		/* Asymmetric span checks: +4 MiB (0x400 pages) is distinct in 2048-entry LD,
		 * while +2 MiB (0x200 pages) aliases in 512-entry ST and stays distinct in LD. */
		ns_xlate_jit_tlb_put(0u, 0x30405000u, kMsrDr, b2); /* distinct 11-bit LD slot 0x405 */
		CHECK(ns_xlate_jit_tlb.ld[5].tag != 0 && ns_xlate_jit_tlb.ld[0x405].tag != 0);
		ns_xlate_jit_tlb_put(0u, 0x30205000u, kMsrDr, b2); /* distinct 11-bit LD slot 0x205 */
		CHECK(ns_xlate_jit_tlb.ld[5].tag != 0 && ns_xlate_jit_tlb.ld[0x205].tag != 0);
		ns_xlate_jit_tlb_put(1u, 0x30205000u, kMsrDr, b2); /* aliases 9-bit ST slot 5 */
		CHECK((ns_xlate_jit_tlb.st[5].tag & 0xfffff000u) == 0x30205000u);
		/* Restore slot 5 in both tables to 0x10005000 to test cross-segment tlbie vs diff EA[4:19]. */
		ns_xlate_jit_tlb_put(0u, 0x10005000u, kMsrDr, b1);
		ns_xlate_jit_tlb_put(1u, 0x10005000u, kMsrDr, b1);
		/* tlbie with different EA[4:19] (0x0805 vs 0x0005) in same 11-bit/9-bit slot 5 preserves entry. */
		ns_xlate_jit_tlb_clear_page(0x30805000u);
		CHECK(ns_xlate_jit_tlb.ld[5].tag != 0 && ns_xlate_jit_tlb.ld[5].ftag != 0);
		CHECK(ns_xlate_jit_tlb.st[5].tag != 0 && ns_xlate_jit_tlb.st[5].ftag != 0);
		/* Cross-segment tlbie with same EA[4:19] (0x0005) clears both load/store tag+ftag+base
		 * and preserves slot 9 (0x20009000). */
		ns_xlate_jit_tlb_clear_page(0x50005abcu);
		CHECK(ns_xlate_jit_tlb.ld[5].tag == 0 && ns_xlate_jit_tlb.ld[5].ftag == 0 &&
		      ns_xlate_jit_tlb.ld[5].base == 0);
		CHECK(ns_xlate_jit_tlb.st[5].tag == 0 && ns_xlate_jit_tlb.st[5].ftag == 0 &&
		      ns_xlate_jit_tlb.st[5].base == 0);
		CHECK(ns_xlate_jit_tlb.ld[9].tag != 0 && ns_xlate_jit_tlb.ld[9].ftag != 0);

		/* Segment clear (O(populated) bitmap):
		 * - Overwrite slot 9 (seg 2) in ST with seg 3 to verify clearing seg 2 NEVER
		 *   clobbers seg 3's occupant even though seg 2's bitmap bit for slot 9 was set.
		 * - Clear seg 1 (empty) -> no-op; clear seg 2 -> clears LD[9], keeps seg 3 entries. */
		ns_xlate_jit_tlb_put(1u, 0x20009000u, kMsrDr, b2);
		ns_xlate_jit_tlb_put(1u, 0x30009000u, kMsrDr, b1); /* overwrites ST[9] with seg 3 */
		ns_xlate_jit_tlb_put(0u, 0x3000a000u, kMsrDr, b1);
		ns_xlate_jit_tlb_clear_segment(1u);
		CHECK(ns_xlate_jit_tlb.ld[9].tag != 0 && ns_xlate_jit_tlb.ld[10].tag != 0);
		ns_xlate_jit_tlb_clear_segment(2u);
		CHECK(ns_xlate_jit_tlb.ld[9].tag == 0 && ns_xlate_jit_tlb.ld[9].ftag == 0);
		CHECK((ns_xlate_jit_tlb.st[9].tag & 0xfffff000u) == 0x30009000u);
		CHECK(ns_xlate_jit_tlb.ld[10].tag != 0 && ns_xlate_jit_tlb.ld[10].ftag != 0);
		CHECK((ns_xlate_jit_tlb_seg_mask & (1u << 2)) == 0);
		CHECK(ns_xlate_jit_tlb_meta.ld_wmask[2] == 0 && ns_xlate_jit_tlb_meta.st_wmask[2] == 0);

		/* BAT range clear (O(populated) bitmap): small 128 KiB DBAT [0x30000000, 0x30020000)
		 * clears 0x3000a000 (LD[10]) and 0x30009000 (ST[9]), preserves 0x3004b000 and seg 4. */
		ns_xlate_jit_tlb_put(0u, 0x3004b000u, kMsrDr, b2);
		ns_xlate_jit_tlb_put(0u, 0x4000c000u, kMsrDr, b2);
		ns_xlate_jit_tlb_clear_bat_range(0x30000000u | 0x2u, 0u);
		CHECK(ns_xlate_jit_tlb.ld[10].tag == 0 && ns_xlate_jit_tlb.ld[10].ftag == 0);
		CHECK(ns_xlate_jit_tlb.st[9].tag == 0 && ns_xlate_jit_tlb.st[9].ftag == 0);
		CHECK(ns_xlate_jit_tlb.ld[0x4b].tag != 0 && ns_xlate_jit_tlb.ld[0x4b].ftag != 0);
		CHECK(ns_xlate_jit_tlb.ld[12].tag != 0 && ns_xlate_jit_tlb.ld[12].ftag != 0);
		/* Large 16 MiB DBAT (bl=0x7f) clears 0x3004b000, 0x30205000, 0x30405000, keeps seg 4. */
		ns_xlate_jit_tlb_clear_bat_range(0x30000000u | (0x7fu << 2) | 0x2u, 0u);
		CHECK(ns_xlate_jit_tlb.ld[0x4b].tag == 0 && ns_xlate_jit_tlb.ld[0x4b].ftag == 0);
		CHECK(ns_xlate_jit_tlb.ld[0x205].tag == 0 && ns_xlate_jit_tlb.ld[0x405].tag == 0);
		CHECK((ns_xlate_jit_tlb_seg_mask & (1u << 3)) == 0);
		CHECK(ns_xlate_jit_tlb.ld[12].tag != 0 && ns_xlate_jit_tlb.ld[12].ftag != 0);
	}

	/* xlate_hle_finalize: a PA inside registered RAM that overlaps an MMIO
	 * aperture is NOT servable and must be refused with REFUSED_OTHER. */
	{
		static const MMIODevice ap_dev = {"test-mmio-ap", 0, 0, 0, 0};
		CHECK(MMIOBusRegister(0x0000f000u, 0x1000u, MMIO_APERTURE, &ap_dev));
		install_pte(0x000c0000u, 0xfu, 0x2u);
		guest_xlate_flush_all("other");
		host = 0;
		pa = 0;
		CHECK(guest_xlate_hle_resolve(0x000c0010u, false, page_list, &host, &pa) ==
		      GUEST_TLB_RESOLVE_REFUSED_OTHER);
		CHECK(host == 0);
		CHECK(guest_xlate_served_host(0x000c0010u, 4, kMsrDr) == 0);
		MMIOBusReset();
	}

	printf("test_guest_xlate_adapter: %u checks passed\n", n_pass);
	return 0;
}
