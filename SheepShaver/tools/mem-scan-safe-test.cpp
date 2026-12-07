#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include "mem_scan_safe.h"

struct Fixture {
	uint8_t pages[3][NS_MEM_SCAN_PAGE_SIZE];
	bool readable[3];
	unsigned hit_count;
	uint32_t hit_ea;
};

static bool copy_fixture(void *opaque, uint32_t ea, uint8_t *out)
{
	Fixture *f = static_cast<Fixture *>(opaque);
	unsigned page = ea / NS_MEM_SCAN_PAGE_SIZE;
	if (page >= 3 || !f->readable[page]) return false;
	memcpy(out, f->pages[page], NS_MEM_SCAN_PAGE_SIZE);
	return true;
}

static void hit_fixture(void *opaque, unsigned, uint32_t ea, uint32_t,
	const uint8_t *, size_t)
{
	Fixture *f = static_cast<Fixture *>(opaque);
	f->hit_count++;
	f->hit_ea = ea;
}

static void scan_fixture(bool middle_readable, unsigned expected_hits)
{
	Fixture f = {};
	f.readable[0] = true;
	f.readable[1] = middle_readable;
	f.readable[2] = true;
	memcpy(f.pages[0] + NS_MEM_SCAN_PAGE_SIZE - 2, "ME", 2);
	memcpy(f.pages[1], "M!", 2);
	memcpy(f.pages[2], "M!", 2); /* catches a false bridge across refused page 1 */
	const char tags[1][4] = {{'M','E','M','!'}};
	uint32_t hits[1] = {};
	NsMemScanStats stats = {};
	ns_mem_scan_pages(0, 3 * NS_MEM_SCAN_PAGE_SIZE, tags, 1, hits, 256,
		copy_fixture, &f, hit_fixture, &f, &stats);
	assert(stats.considered == 3 && stats.copied == (middle_readable ? 3u : 2u));
	assert(stats.refused == (middle_readable ? 0u : 1u));
	assert(hits[0] == expected_hits && f.hit_count == expected_hits);
	if (expected_hits) assert(f.hit_ea == NS_MEM_SCAN_PAGE_SIZE - 2);
}

int main()
{
	scan_fixture(true, 1);
	scan_fixture(false, 0);
	uint8_t out[NS_MEM_SCAN_PAGE_SIZE];
#if defined(__APPLE__) && defined(__MACH__)
	const size_t host_page = (size_t)getpagesize();
	void *p = mmap(NULL, host_page, PROT_READ | PROT_WRITE,
		MAP_PRIVATE | MAP_ANON, -1, 0);
	assert(p != MAP_FAILED);
	memset(p, 0x5a, host_page);
	assert(ns_mem_scan_copy_host_page((uint64_t)(uintptr_t)p, out));
	assert(out[0] == 0x5a && out[NS_MEM_SCAN_PAGE_SIZE - 1] == 0x5a);
	assert(mprotect(p, NS_MEM_SCAN_PAGE_SIZE, PROT_NONE) == 0);
	assert(!ns_mem_scan_copy_host_page((uint64_t)(uintptr_t)p, out));
	assert(mprotect(p, host_page, PROT_READ | PROT_WRITE) == 0);
	assert(munmap(p, host_page) == 0);
	assert(!ns_mem_scan_copy_host_page((uint64_t)(uintptr_t)p, out));
	puts("PASS synthetic-cross-page=1 refused-neighbor=1 darwin-rw=1 darwin-prot-none-refused=1 darwin-unmapped-refused=1");
#else
	assert(!ns_mem_scan_copy_host_page(1, out));
	puts("PASS synthetic-cross-page=1 refused-neighbor=1 compiled-policy=nonapple copy-policy=refuse");
#endif
}
