#ifndef NS_MEM_SCAN_SAFE_H
#define NS_MEM_SCAN_SAFE_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#if defined(NS_MEM_SCAN_FORCE_NONAPPLE)
#undef __APPLE__
#undef __MACH__
#elif defined(__APPLE__) && defined(__MACH__)
#include <mach/mach.h>
#include <mach/mach_vm.h>
#endif

enum { NS_MEM_SCAN_PAGE_SIZE = 4096 };

struct NsMemScanStats {
	uint64_t considered;
	uint64_t copied;
	uint64_t refused;
};

typedef bool (*NsMemScanCopyPage)(void *, uint32_t, uint8_t *);
typedef void (*NsMemScanHit)(void *, unsigned, uint32_t, uint32_t,
	const uint8_t *, size_t);

/* Copyability is the contract: success means the kernel copied one complete
 * page now.  It says nothing about guest residency or allocation identity. */
static inline bool ns_mem_scan_copy_host_page(uint64_t host, uint8_t *out)
{
#if defined(__APPLE__) && defined(__MACH__)
	mach_vm_size_t copied = 0;
	return host != 0 &&
		mach_vm_read_overwrite(mach_task_self(), (mach_vm_address_t)host,
			NS_MEM_SCAN_PAGE_SIZE, (mach_vm_address_t)(uintptr_t)out,
			&copied) == KERN_SUCCESS && copied == NS_MEM_SCAN_PAGE_SIZE;
#else
	(void)host;
	(void)out;
	return false;
#endif
}

static inline bool ns_mem_scan_match(const uint8_t *p, const char tag[4])
{
	return p[0] == (uint8_t)tag[0] && p[1] == (uint8_t)tag[1] &&
		p[2] == (uint8_t)tag[2] && p[3] == (uint8_t)tag[3];
}

/* Scan copied snapshots only. lo and hi must be 4 KiB aligned, lo < hi, and
 * hi <= 0xfffff000 so uint32_t page iteration cannot wrap. A refused page
 * breaks adjacency, so a tag can cross a boundary only when both neighboring
 * pages were copied completely. Neighboring copies are sequential rather than
 * one atomic guest snapshot; a cross-page hit proves the assembled copied
 * bytes, not simultaneous source-page contents. */
static inline void ns_mem_scan_pages(uint32_t lo, uint32_t hi,
	const char (*tags)[4], unsigned ntags, uint32_t *hits, uint32_t cap,
	NsMemScanCopyPage copy_page, void *copy_ctx, NsMemScanHit on_hit,
	void *hit_ctx, NsMemScanStats *stats)
{
	uint8_t page[NS_MEM_SCAN_PAGE_SIZE], prior[NS_MEM_SCAN_PAGE_SIZE];
	bool prior_ok = false;
	uint32_t prior_ea = 0;
	for (uint32_t ea = lo; ea < hi; ea += NS_MEM_SCAN_PAGE_SIZE) {
		stats->considered++;
		if (!copy_page(copy_ctx, ea, page)) {
			stats->refused++;
			prior_ok = false;
			continue;
		}
		stats->copied++;
		if (prior_ok && prior_ea + NS_MEM_SCAN_PAGE_SIZE == ea) {
			uint8_t edge[6];
			memcpy(edge, prior + NS_MEM_SCAN_PAGE_SIZE - 3, 3);
			memcpy(edge + 3, page, 3);
			for (unsigned off = 0; off < 3; ++off)
				for (unsigned t = 0; t < ntags; ++t)
					if (hits[t] < cap && ns_mem_scan_match(edge + off, tags[t])) {
						uint8_t context[16];
						memcpy(context, prior + NS_MEM_SCAN_PAGE_SIZE - 8, 8);
						memcpy(context + 8, page, 8);
						on_hit(hit_ctx, t, prior_ea + NS_MEM_SCAN_PAGE_SIZE - 3 + off,
							prior_ea + NS_MEM_SCAN_PAGE_SIZE - 8, context, sizeof context);
						hits[t]++;
					}
		}
		for (uint32_t off = 0; off + 4 <= NS_MEM_SCAN_PAGE_SIZE; ++off)
			for (unsigned t = 0; t < ntags; ++t)
				if (hits[t] < cap && ns_mem_scan_match(page + off, tags[t])) {
					uint32_t c0 = off >= 8 ? off - 8 : 0;
					size_t n = NS_MEM_SCAN_PAGE_SIZE - c0;
					if (n > 16) n = 16;
					on_hit(hit_ctx, t, ea + off, ea + c0, page + c0, n);
					hits[t]++;
				}
		memcpy(prior, page, sizeof prior);
		prior_ea = ea;
		prior_ok = true;
	}
}

#endif
