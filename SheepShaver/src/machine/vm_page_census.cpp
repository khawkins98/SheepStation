/*
 *  vm_page_census.cpp - #1151 diag: guest page-table census (see vm_page_census.h).
 *
 *  Pure and allocation-free.  Guest memory is reached only through the caller's physical
 *  reader, so the same code runs under the standalone unit suite and inside the emulator.
 *
 *  Every uncertainty FAILS CLOSED: an unreadable word, an InHTAB index that leaves the
 *  table, or a PTE without V is counted in its own bucket and never contributes a frame.
 *  A census that cannot see the table must say so, not report a clean zero.
 */

#include "vm_page_census.h"

/* PPC PTE word 0: V(bit31) VSID(bits 30..7) H(bit 6) API(bits 5..0).
 * PTE word 1: RPN(bits 31..12) ... R C WIMG PP. */
#define PTE_V     0x80000000u
#define PTE_H     0x00000040u
#define PTE_VSID(w0) (((w0) >> 7) & 0x00ffffffu)

int NsVmHtabCensusRun(uint32_t sdr1, NsVmPhysRead32Fn read32, void *ctx,
                      uint32_t cap_ptegs, NsVmHtabCensus *out)
{
	if (!out || !read32)
		return -1;
	NsVmHtabCensus z = {};
	*out = z;
	out->htaborg = sdr1 & 0xffff0000u;
	out->htabmask = sdr1 & 0x1ffu;
	/* Minimum HTAB is 64KB; HTABMASK adds 64KB granules. */
	const uint64_t bytes = (uint64_t)(out->htabmask + 1u) << 16;
	if (!out->htaborg || bytes > 0x02000000ull)
		return -1;
	out->htab_bytes = (uint32_t)bytes;
	out->ptegs = out->htab_bytes / 64u;
	uint32_t walk = out->ptegs;
	if (cap_ptegs && walk > cap_ptegs)
		walk = cap_ptegs;

	int have_frame = 0;
	/* Distinct-frame estimate: a bounded open-addressed set, no allocation.  It is an
	 * ESTIMATE and labelled as one -- once the table saturates we stop inserting, so the
	 * number is a floor, never an inflated claim. */
	enum { SET = 1024 };
	uint32_t seen[SET];
	uint8_t used[SET];
	for (int i = 0; i < SET; i++) { seen[i] = 0; used[i] = 0; }
	uint32_t inserted = 0;

	for (uint32_t pteg = 0; pteg < walk; pteg++) {
		for (uint32_t slot = 0; slot < 8; slot++) {
			const uint32_t pa = out->htaborg + pteg * 64u + slot * 8u;
			uint32_t w0 = 0, w1 = 0;
			if (read32(pa, &w0, ctx) != 0 || read32(pa + 4u, &w1, ctx) != 0) {
				out->read_failures++;
				continue;
			}
			if (!(w0 & PTE_V))
				continue;
			out->valid_ptes++;
			if (PTE_VSID(w0) == 0)
				out->valid_ptes_v0++;
			if (w0 & PTE_H)
				out->secondary_ptes++;
			const uint32_t frame = w1 & 0xfffff000u;
			if (!have_frame) {
				out->min_frame = out->max_frame = frame;
				have_frame = 1;
			} else {
				if (frame < out->min_frame) out->min_frame = frame;
				if (frame > out->max_frame) out->max_frame = frame;
			}
			if (inserted < SET) {
				uint32_t h = (frame >> 12) & (SET - 1);
				uint32_t probes = 0;
				while (probes < SET && used[h] && seen[h] != frame) {
					h = (h + 1) & (SET - 1);
					probes++;
				}
				if (probes < SET && !used[h]) {
					used[h] = 1; seen[h] = frame; inserted++;
				}
			}
		}
	}
	out->distinct_frames_sampled = inserted;
	return 0;
}

int NsVmFlatPageDecode(uint32_t desc, uint32_t htaborg, uint32_t htab_bytes,
                       NsVmPhysRead32Fn read32, void *ctx, uint32_t *out_frame)
{
	if (!(desc & 0x1u))          /* M68pdResident clear -> no frame at all */
		return 0;
	if (!(desc & 0x800u)) {      /* frame lives in the descriptor */
		if (out_frame) *out_frame = desc & 0xfffff000u;
		return 1;
	}
	/* M68pdInHTAB: bits 0..19 are a PTE INDEX, one PTEG (8 bytes here -- the kernel's
	 * own shift) apart.  Never admit that index as an address. */
	if (!read32)
		return -1;
	const uint64_t off = ((uint64_t)(desc >> 12)) << 3;
	if (off + 8u > (uint64_t)htab_bytes)
		return -1;               /* out of table: fail closed */
	uint32_t w0 = 0, w1 = 0;
	if (read32(htaborg + (uint32_t)off, &w0, ctx) != 0 ||
	    read32(htaborg + (uint32_t)off + 4u, &w1, ctx) != 0)
		return -1;
	if (!(w0 & PTE_V))
		return -1;               /* not a valid PTE: fail closed */
	if (out_frame) *out_frame = w1 & 0xfffff000u;
	return 1;
}

int NsVmFlatPageCensusRun(uint32_t flat_ptr, uint32_t entries, uint32_t htaborg,
                          uint32_t htab_bytes, uint32_t ram_base,
                          NsVmPhysRead32Fn read32, void *ctx,
                          NsVmFlatPageCensus *out)
{
	if (!out || !read32)
		return -1;
	NsVmFlatPageCensus z = {};
	*out = z;
	if (!flat_ptr || (flat_ptr & 3u) || !entries ||
	    (uint64_t)flat_ptr + (uint64_t)entries * 4u > 0x100000000ull)
		return -1;
	out->entries = entries;

	/* Pass 1: Boyer-Moore majority vote over delta = frame - (index << 12).  This finds
	 * THE majority delta if one exists; pass 2 counts it exactly, so a table with no
	 * majority reports modal_delta_count honestly and the reader can see it is not a
	 * linear map rather than being handed a fabricated base. */
	uint32_t cand = 0; uint32_t votes = 0;
	for (uint32_t i = 0; i < entries; i++) {
		uint32_t desc = 0;
		if (read32(flat_ptr + i * 4u, &desc, ctx) != 0)
			continue;
		uint32_t frame = 0;
		if (NsVmFlatPageDecode(desc, htaborg, htab_bytes, read32, ctx, &frame) != 1)
			continue;
		const uint32_t delta = frame - (i << 12);
		if (!votes) { cand = delta; votes = 1; }
		else if (delta == cand) votes++;
		else votes--;
	}
	out->modal_delta = cand;

	for (uint32_t i = 0; i < entries; i++) {
		uint32_t desc = 0;
		if (read32(flat_ptr + i * 4u, &desc, ctx) != 0) {
			out->read_failures++;
			continue;
		}
		if (!(desc & 0x1u)) {
			out->nonresident++;
			if (desc & 0x00010000u)
				out->nonresident_inited++;
			continue;
		}
		out->resident++;
		const int inhtab = (desc & 0x800u) != 0;
		if (inhtab) out->inhtab++; else out->direct++;

		uint32_t frame = 0;
		const int r = NsVmFlatPageDecode(desc, htaborg, htab_bytes, read32, ctx, &frame);
		if (r != 1) {
			if (inhtab) {
				const uint64_t off = ((uint64_t)(desc >> 12)) << 3;
				if (off + 8u > (uint64_t)htab_bytes) out->inhtab_bad_index++;
				else out->inhtab_invalid_pte++;
			} else {
				out->read_failures++;
			}
			continue;
		}
		out->decoded++;
		const uint32_t logical = i << 12;
		const uint32_t delta = frame - logical;
		/* Space-saving top-K: a delta already tracked increments; otherwise it replaces
		 * the weakest slot and inherits its count (so a genuinely frequent delta cannot
		 * be starved out, while a one-off cannot claim a large count). */
		{
			uint32_t slot = NS_VM_FLATPAGE_TOPK, weakest = 0;
			for (uint32_t k = 0; k < out->topk_count; k++) {
				if (out->topk_delta[k] == delta) { slot = k; break; }
				if (out->topk_hits[k] < out->topk_hits[weakest]) weakest = k;
			}
			if (slot < NS_VM_FLATPAGE_TOPK) out->topk_hits[slot]++;
			else if (out->topk_count < NS_VM_FLATPAGE_TOPK) {
				out->topk_delta[out->topk_count] = delta;
				out->topk_hits[out->topk_count] = 1;
				out->topk_count++;
			} else {
				out->topk_delta[weakest] = delta;
				out->topk_hits[weakest]++;
			}
		}
		if (delta == out->modal_delta) out->modal_delta_count++;
		else {
			out->nonidentity_modal++;
			if (inhtab) out->nonidentity_inhtab_modal++;
			else out->nonidentity_direct_modal++;
			if (out->sample_count < NS_VM_FLATPAGE_SAMPLES) {
				const uint32_t s = out->sample_count++;
				out->sample_index[s] = i;
				out->sample_desc[s] = desc;
				out->sample_frame[s] = frame;
			}
		}
		if (frame != logical) out->nonidentity_base0++;
		if (frame != ram_base + logical) out->nonidentity_rambase++;
	}
	return 0;
}
