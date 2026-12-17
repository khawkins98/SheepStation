/* Exact v02.28 cold-boot allocation model. No guest memory or host I/O. */
/*
 * Mac OS 9.2.2 >512 MB RAM capacity qualification (768 / 1024 MB).
 * Behavioral oracle only (zero code imported): Ptolemy v1.0-gold
 * (dadanobel/ptolemy, commit 0f2112f4686204bd01d5a381d0adaee706b013ab,
 * product/InstallCore.swift:1190-1195) confirms retail Mac OS 9.2.2 runs up to
 * 1024+ MB and disables guest Virtual Memory automatically at >= 1 GB. Bank
 * topology and layout admission here remain independently captured from
 * SheepStation's v02.28 ROM.
 */
#ifndef NEWWORLD_NK_LAYOUT_H
#define NEWWORLD_NK_LAYOUT_H

#include <stddef.h>
#include <stdint.h>
#include "newworld_ram_capacity.h"

struct NewWorldNkBank {
	uint32_t start;
	uint32_t size;
};

enum NewWorldNkLayoutError {
	NEWWORLD_NK_LAYOUT_INPUT,
	NEWWORLD_NK_LAYOUT_NO_RESERVATION,
	NEWWORLD_NK_LAYOUT_PAGE_LIST,
	NEWWORLD_NK_LAYOUT_TOO_FEW_PAGES,
	NEWWORLD_NK_LAYOUT_READY
};

struct NewWorldNkPageCounts {
	bool valid;
	uint32_t primed;
	uint32_t logical;
	uint32_t spilled;
};

// 503121e4..225c primes from a cursor at the LAST flat-list entry. Using
// ceil(pages/2048) instead of (pages-1)/2048 changes the answer at boundaries.
// The separate ceiling helper permits synthetic clamp tests inside the bounded
// planner's <=1 GiB domain; it does not qualify a larger guest configuration.
static inline NewWorldNkPageCounts NewWorldNkReconcilePages(uint32_t pages,
	uint32_t logical_ceiling)
{
	NewWorldNkPageCounts result = {};
	if (!pages || !logical_ceiling) return result;
	result.primed = ((pages - 1) >> 11) + 18;
	if (pages <= result.primed) return result;
	const uint32_t remaining = pages - result.primed;
	result.logical = remaining < logical_ceiling ? remaining : logical_ceiling;
	result.spilled = remaining - result.logical;
	result.valid = true;
	return result;
}

struct NewWorldNkLayout {
	bool valid;
	NewWorldNkLayoutError error;
	uint32_t physical_bytes;
	uint32_t bank_pages;
	uint32_t htab_bytes;
	uint32_t page_list_bytes;
	uint32_t reservation_bytes;
	uint32_t reservation_base;
	uint32_t reservation_end;
	uint32_t alignment_tail_bytes;
	uint32_t reservation_bank;
	uint32_t htab_base;
	uint32_t kdp;
	uint32_t irp;
	uint32_t flat_list_base;
	uint32_t pages_before_priming;
	uint32_t primed_pages;
	uint32_t logical_ceiling;
	uint32_t spilled_pages;
	uint32_t usable_bytes;
};

// Model the original v02.28 producer, not the sealed compatibility adapter.
// The physical size is the firmware's capacity scalar, NOT the sum of its free
// banks. Banks already exclude Trampoline claims. See the source/provenance and
// synthetic-versus-live distinction in docs/planning/2026-11-16-RAM-LAYOUT.md.
// This deliberately excludes the signed near-2-GiB adjustment and says nothing
// about emulator aperture safety or boot admission at an unqualified capacity.
static inline NewWorldNkLayout NewWorldV0228KernelLayoutFor(uint32_t capacity,
	const NewWorldNkBank *raw_banks, size_t bank_count, uint32_t lowmem_delta)
{
	NewWorldNkLayout result = {};
	if (!raw_banks || !bank_count || bank_count > 26 ||
	    capacity < 0x01000000u || capacity > 0x40000000u ||
	    (capacity & 0xfffu) || (lowmem_delta & 0xfffu) || lowmem_delta >= capacity)
		return result;

	NewWorldNkBank banks[26] = {};
	uint64_t previous_end = 0, total_bytes = 0;
	size_t first = bank_count;
	for (size_t i = 0; i < bank_count; ++i) {
		banks[i] = raw_banks[i];
		if (!banks[i].size) continue;
		const uint64_t end = (uint64_t)banks[i].start + banks[i].size;
		if ((banks[i].start & 0xfffu) || (banks[i].size & 0xfffu) ||
		    banks[i].start < previous_end || end > capacity)
			return result;
		previous_end = end;
		total_bytes += banks[i].size;
		if (first == bank_count) first = i;
	}
	if (first == bank_count || total_bytes > capacity ||
	    lowmem_delta > banks[first].size)
		return result;

	// 50310548..598: only the first nonempty bank loses relocated LowMemory.
	// Refuse an oversized delta instead of modeling the kernel's fallback-to-zero
	// branch: that input is outside this planner's deliberate valid-delta scope.
	banks[first].start += lowmem_delta;
	banks[first].size -= lowmem_delta;
	result.physical_bytes = capacity - lowmem_delta;
	result.bank_pages = (uint32_t)((total_bytes - lowmem_delta) >> 12);

	// 5031059c..5cc. Preserve the PowerPC word arithmetic explicitly; widening
	// the accepted domain would also require the earlier signed-size special case.
	uint32_t bits = result.physical_bytes - 1, leading_zeroes = 0;
	for (uint32_t bit = 0x80000000u; bit && !(bits & bit); bit >>= 1)
		++leading_zeroes;
	const uint32_t mask = ((0x01ff0000u >> leading_zeroes) | 0xffffu) & 0x003fffffu;
	result.htab_bytes = mask + 1;
	result.page_list_bytes = (((result.physical_bytes - 1 + 0x00400000u) >> 10) & 0x003ff000u);
	result.reservation_bytes = result.htab_bytes + result.page_list_bytes + 0xc000u;
	result.error = NEWWORLD_NK_LAYOUT_NO_RESERVATION;
	bool placed = false;
	for (size_t slot = bank_count; slot > 0; --slot) {
		const size_t i = slot - 1;
		if (!banks[i].size) continue;
		const uint32_t bank_end = banks[i].start + banks[i].size;
		const uint32_t end = bank_end & ~mask;
		if (end < result.reservation_bytes) continue;
		const uint32_t base = end - result.reservation_bytes;
		if (base < banks[i].start || base > bank_end) continue;
		result.reservation_base = result.flat_list_base = base;
		result.reservation_end = end;
		result.alignment_tail_bytes = bank_end - end;
		result.reservation_bank = (uint32_t)i;
		placed = true;
		break;
	}
	if (!placed) return result;
	result.htab_base = result.reservation_end - result.htab_bytes;
	result.kdp = result.htab_base - 0x2000u;
	result.irp = result.kdp - 0xa000u;

	// 50312168..1dc excludes exactly the reserved interval, retaining any bank
	// tail ABOVE its aligned end. Page attributes do not affect these page-aligned
	// comparisons. Counting all pages below reservation_base would lose that tail.
	uint64_t pages = 0;
	for (size_t i = 0; i < bank_count; ++i) {
		if (!banks[i].size) continue;
		const uint32_t end = banks[i].start + banks[i].size;
		const uint32_t lo = banks[i].start > result.reservation_base ? banks[i].start : result.reservation_base;
		const uint32_t hi = end < result.reservation_end ? end : result.reservation_end;
		const uint32_t overlap = hi > lo ? hi - lo : 0;
		pages += (banks[i].size - overlap) >> 12;
	}
	result.error = NEWWORLD_NK_LAYOUT_PAGE_LIST;
	if (pages * 4 > result.page_list_bytes) return result;
	result.pages_before_priming = (uint32_t)pages;
	// Original ConfigInfo's PageMap contains five full segments and 0xfffe pages
	// in the sixth. An analysis result here does not authenticate another ROM.
	result.logical_ceiling = 0x5fffeu;
	const NewWorldNkPageCounts counts = NewWorldNkReconcilePages((uint32_t)pages, result.logical_ceiling);
	result.error = NEWWORLD_NK_LAYOUT_TOO_FEW_PAGES;
	if (!counts.valid) return result;
	result.primed_pages = counts.primed;
	result.spilled_pages = counts.spilled;
	result.usable_bytes = counts.logical << 12;
	result.valid = true;
	result.error = NEWWORLD_NK_LAYOUT_READY;
	return result;
}

// Captured default v02.28 Trampoline topology: 256/512 MiB (2026-11-16),
// 64/128 MiB (2026-11-17 producer-only captures), and 768/1024 MiB
// (2026-12-17 NS_NW_RAM_PRODUCER_ONLY=1 captures + live v02.28 boot verdicts).
// This shared bank construction admits source-grounded layout calculations;
// it is not a guest-health verdict. This is a bounded constructor, not an
// assertion that all staging options or future capacities produce these banks.
// The general model above accepts an explicitly supplied table; new product
// sizes still require producer capture (and >= 1280 MiB collides with ROM_BASE).
static inline NewWorldNkLayout NewWorldV0228QualifiedKernelLayoutFor(uint32_t capacity)
{
	if (!NewWorldRamQualifiedCapacity(capacity))
		return NewWorldNkLayout{};
	const NewWorldNkBank banks[] = {
		{0, 0x00c00000u},
		{0x00e58000u, 0x000a7000u},
		{0x01000000u, 0x00181000u},
		{0x01184000u, capacity - 0x01184000u}
	};
	return NewWorldV0228KernelLayoutFor(capacity, banks, 4, 0x4000u);
}

#endif
