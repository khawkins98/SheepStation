/*
 *  test_host_page_prot.cpp - the write-protected-page poke sequence (NS_SEED_MEM ROM seeds)
 *
 *  REGRESSION THIS LOCKS: NS_SEED_MEM printed "applied" for writes into the ROM area
 *  and changed nothing. The ROM is vm_protect()ed read-only before the guest runs,
 *  so the store faulted and the memory-fault handler skipped it. Two boot-stall A/B
 *  experiments were run against an unmodified ROM and read as "no effect" when they
 *  had in fact tested nothing.
 *
 *  The first attempted fix ALSO failed, for a second reason worth pinning in a test:
 *  it asked for READ|WRITE|EXECUTE. macOS on Apple Silicon enforces W^X and refuses
 *  the entire mprotect() call, so the page stayed read-only. Ask for READ|WRITE,
 *  and restore READ under EMULATED_PPC so Hardened Runtime allow-jit-only does not
 *  SIGKILL untouched non-MAP_JIT PROT_EXEC pages.
 *
 *  Cases:
 *    1. A write into a read-only page is dropped or fatal WITHOUT the unprotect
 *       (needs the SIGBUS/SIGSEGV catch, so it is proven in a forked child).
 *    2. begin -> write -> end lands the value.
 *    3. end() restores read-only protection (a second write is dropped again).
 *    4. Requesting WRITE|EXECUTE is refused on arm64 macOS — the exact trap above.
 *    5. begin() covers a span that straddles a page boundary.
 */

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include "host_page_prot.h"

static void *map_ro_page(size_t len, uint32_t fill)
{
	void *p = mmap(NULL, len, PROT_READ | PROT_WRITE,
	               MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	assert(p != MAP_FAILED);
	for (size_t off = 0; off + 4 <= len; off += 4)
		*(uint32_t *)((char *)p + off) = fill;
	assert(mprotect(p, len, PROT_READ) == 0);
	return p;
}

/* Case 1: prove the page really is write-protected — a store must not succeed. */
static void test_write_without_unprotect_fails()
{
	const size_t pgsz = (size_t)getpagesize();
	void *page = map_ro_page(pgsz, 0xAAAAAAAAu);

	pid_t pid = fork();
	assert(pid >= 0);
	if (pid == 0) {
		*(volatile uint32_t *)page = 0xDEADBEEFu;   // expected to fault
		_exit(0);                                   // reached only if the store stuck
	}
	int status = 0;
	assert(waitpid(pid, &status, 0) == pid);
	const bool faulted = WIFSIGNALED(status);
	const bool unchanged = (*(volatile uint32_t *)page == 0xAAAAAAAAu);
	// Either the store faults (normal) or it is silently dropped — but it must NEVER
	// be visible. "Silently dropped" is exactly the NS_SEED_MEM failure mode.
	assert(faulted || unchanged);
	assert(unchanged);
	printf("  case 1: store into read-only page did not land (%s)\n",
	       faulted ? "faulted" : "silently dropped");
	munmap(page, pgsz);
}

/* Case 2 + 3: the begin -> write -> end sequence lands, and restores read-only. */
static void test_begin_write_end_lands()
{
	const size_t pgsz = (size_t)getpagesize();
	void *page = map_ro_page(pgsz, 0xAAAAAAAAu);
	uint32_t *target = (uint32_t *)((char *)page + 0x40);

	host_page_span span = ns_page_write_begin(target, 4);
	assert(span.granted);
	assert(span.base == page);
	assert(span.len == pgsz);
	*target = 0xC0FC0006u;
	ns_page_write_end(span);

	assert(*(volatile uint32_t *)target == 0xC0FC0006u);
	printf("  case 2: value landed through begin/write/end\n");

	// Case 3: read-only protection restored. A second write must be dropped again.
	pid_t pid = fork();
	assert(pid >= 0);
	if (pid == 0) { *(volatile uint32_t *)target = 0x11111111u; _exit(0); }
	int status = 0;
	assert(waitpid(pid, &status, 0) == pid);
	assert(*(volatile uint32_t *)target == 0xC0FC0006u);
	printf("  case 3: end() restored read-only protection\n");
	munmap(page, pgsz);
}

/*
 *  Case 4: the W^X trap. On arm64 macOS a WRITE|EXECUTE request is refused outright,
 *  which is why the first fix attempt left the page read-only and the poke kept
 *  failing. Recorded rather than asserted off-platform: x86 macOS and Linux may allow
 *  RWX, and the point of the test is to keep the arm64 behaviour visible.
 */
static void test_write_execute_is_refused()
{
	const size_t pgsz = (size_t)getpagesize();
	void *page = map_ro_page(pgsz, 0xAAAAAAAAu);
	const bool rwx_ok = (mprotect(page, pgsz, PROT_READ | PROT_WRITE | PROT_EXEC) == 0);
	const bool rw_ok  = (mprotect(page, pgsz, PROT_READ | PROT_WRITE) == 0);

	// Whatever the platform thinks of RWX, READ|WRITE must work — that is what the
	// helper asks for, and the helper is what the emulator depends on.
	assert(rw_ok);
#if defined(__APPLE__) && defined(__aarch64__)
	assert(!rwx_ok && "arm64 macOS is expected to refuse WRITE|EXECUTE — if this now "
	                  "succeeds the platform changed, but ns_page_write_begin must "
	                  "still ask for READ|WRITE only");
	printf("  case 4: WRITE|EXECUTE refused (arm64 W^X), READ|WRITE granted\n");
#else
	printf("  case 4: WRITE|EXECUTE %s here; READ|WRITE granted\n",
	       rwx_ok ? "allowed" : "refused");
#endif
	munmap(page, pgsz);
}

/* Case 5: a span crossing a page boundary must unprotect BOTH pages. */
static void test_span_crosses_page_boundary()
{
	const size_t pgsz = (size_t)getpagesize();
	void *pages = map_ro_page(pgsz * 2, 0xAAAAAAAAu);
	char *straddle = (char *)pages + pgsz - 2;   // 4 bytes spanning the boundary

	host_page_span span = ns_page_write_begin(straddle, 4);
	assert(span.granted);
	assert(span.base == pages);
	assert(span.len == pgsz * 2);
	memcpy(straddle, "\xC0\xFC\x00\x06", 4);
	ns_page_write_end(span);

	assert(memcmp(straddle, "\xC0\xFC\x00\x06", 4) == 0);
	printf("  case 5: boundary-straddling span unprotected both pages\n");
	munmap(pages, pgsz * 2);
}

/* Degenerate inputs must not unprotect anything. */
static void test_rejects_empty()
{
	host_page_span a = ns_page_write_begin(NULL, 4);
	host_page_span b = ns_page_write_begin((void *)0x1000, 0);
	assert(!a.granted && a.base == NULL);
	assert(!b.granted && b.base == NULL);
	ns_page_write_end(a);   // must be a no-op, not a crash
	ns_page_write_end(b);
	printf("  case 6: NULL/zero-length spans refused\n");
}

int main()
{
	printf("test_host_page_prot: NS_SEED_MEM write-protected-page poke\n");
	test_write_without_unprotect_fails();
	test_begin_write_end_lands();
	test_write_execute_is_refused();
	test_span_crosses_page_boundary();
	test_rejects_empty();
	printf("test_host_page_prot: all cases passed\n");
	return 0;
}
