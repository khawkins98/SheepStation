/*
 *  test_ns_diag_guest_span.cpp - #2582 regression: the [HWINFO-VEC] exit printer must not
 *  dereference a guest pointer whose host page is absent.
 *
 *  T-8 (2026-10-20) read NKHWInfo +0x10 = 0xaa715b4d and faulted in Quit(), losing the exit
 *  RAM image.  Here a synthetic guest space (one PROT_NONE reservation with a few RW pages)
 *  stands in for NATMEM; the readers abort() if asked to load from an address the predicate
 *  should have refused, so "it printed UNREADABLE" and "it never touched the page" are both
 *  checked, and the T-8 shape runs in a forked child whose exit status proves no SIGSEGV.
 */
#include "ns_diag_guest_span.h"

#include <assert.h>
#include <signal.h>
#include <string>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

/* HOST page size: mprotect/munmap granularity (16 KiB on Apple Silicon), not the 4 KiB
 * guest page the predicate walks in -- so each host page here is several guest pages. */
static uint32_t PG;
static uint8_t *arena;            /* guest 0 .. 16 host pages */
static uint32_t ARENA;
static uint32_t device_lo = 0, device_hi = 0;   /* [lo,hi) device window, empty by default */

static uint8_t *resolve(uint32_t g)
{
	/* Out-of-arena guest addresses resolve into the arena's PROT_NONE tail (page 15), the
	 * same way a garbage guest pointer lands on an unmapped NATMEM page. */
	return g < ARENA ? arena + g : arena + 15 * PG;
}
static bool is_device(uint32_t g) { return g >= device_lo && g < device_hi; }
static bool readable(uint32_t g, uint32_t n) { return ns_diag_guest_span_readable(g, n, resolve, is_device); }

static uint32_t rd16(uint32_t g)
{
	if (!readable(g, 2)) abort();       /* the printer dereferenced a refused pointer */
	const uint8_t *p = resolve(g);
	return (uint32_t)(p[0] << 8 | p[1]);
}
static uint32_t rd32(uint32_t g)
{
	if (!readable(g, 4)) abort();
	const uint8_t *p = resolve(g);
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static std::string dump(uint32_t vlt, uint32_t vmt)
{
	char *buf = NULL; size_t len = 0;
	FILE *f = open_memstream(&buf, &len);
	assert(f);
	NsDiagGuestReader r = { rd16, rd32, readable };
	ns_diag_dump_hwinfo_vectors(f, vlt, vmt, r);
	fclose(f);
	std::string s(buf, len);
	free(buf);
	return s;
}

int main()
{
	PG = (uint32_t)getpagesize();
	ARENA = 16 * PG;
	void *m = mmap(NULL, ARENA, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
	assert(m != MAP_FAILED);
	arena = (uint8_t *)m;
	/* pages 0..3 RW, page 4 unmapped (a hole), 5 RW, everything else PROT_NONE */
	assert(mprotect(arena, 4 * PG, PROT_READ | PROT_WRITE) == 0);
	assert(mprotect(arena + 5 * PG, PG, PROT_READ | PROT_WRITE) == 0);
	assert(munmap(arena + 4 * PG, PG) == 0);

	/* --- predicate --- */
	assert(readable(0x10, 0));                        /* empty span */
	assert(readable(0x100, 0x80));                    /* inside one RW page */
	assert(readable(PG - 2, 4));                      /* RW -> RW page crossing */
	assert(!readable(4 * PG - 2, 4));                 /* RW -> hole */
	assert(!readable(4 * PG + 0x10, 2));              /* inside the hole */
	assert(readable(5 * PG, 2));                      /* RW page after the hole */
	assert(!readable(5 * PG + PG - 2, 4));            /* RW -> PROT_NONE */
	assert(!readable(0xaa715b4du, 128));              /* the T-8 pointer */
	assert(!readable(0xffffff00u, 0x200));            /* wraps the guest space */
	assert(!ns_diag_guest_span_readable(0x100, 4, NULL, is_device));
	device_lo = 0x2800; device_hi = 0x2900;           /* mapped, but a device window */
	assert(!readable(0x2700, 0x200));                 /* window strictly inside the span */
	assert(!readable(0x28f0, 4));
	assert(readable(0x2700, 0x100));                  /* ends just before the window */
	device_lo = device_hi = 0;

	/* --- printer, healthy shape: byte-identical to the pre-#2582 inline format --- */
	const uint32_t vlt = 0x3f80, vmt = 0x3f40;        /* zeros, like every healthy run */
	std::string ok = dump(vlt, vmt);
	assert(ok.find("[HWINFO-VEC] VectorLookupTable @0x00003f80 (short*): 0000 0000 ") != std::string::npos);
	assert(ok.find("[HWINFO-VEC] VectorMaskTable   @0x00003f40 (long*) : 00000000 ") != std::string::npos);
	assert(ok.find("[HWINFO-VEC] non-zero: lookup 0/64 entries, mask 0/32 => tables EMPTY") != std::string::npos);
	arena[0x3f80 + 1] = 7;   /* the tables overlap (0x3f40+0x80 > 0x3f80), as in the guest */
	ok = dump(vlt, vmt);
	assert(ok.find("lookup 1/64 entries, mask 1/32 => tables POPULATED") != std::string::npos);

	/* --- printer, T-8 shape (garbage pointers), in a child so a fault is visible --- */
	fflush(stdout);
	const pid_t pid = fork();
	assert(pid >= 0);
	if (pid == 0) {
		std::string bad = dump(0xaa715b4du, 0x5b053d3eu);
		bool good = bad.find("@0xaa715b4d (short*): <unreadable") != std::string::npos
		         && bad.find("@0x5b053d3e (long*) : <unreadable") != std::string::npos
		         && bad.find("non-zero: UNMEASURED (lookup=UNREADABLE mask=UNREADABLE)") != std::string::npos
		         && bad.find("tables EMPTY") == std::string::npos;
		/* one readable, one not: still UNMEASURED, never a count */
		std::string half = dump(vlt, 4 * PG + 8);
		good = good && half.find("@0x00003f80 (short*): 0007 0000 ") != std::string::npos
		            && half.find("non-zero: UNMEASURED (lookup=readable mask=UNREADABLE)") != std::string::npos;
		/* the 128-byte census extent is checked, not just the 32 bytes printed:
		 * a table that starts mapped but runs into the hole is refused */
		std::string tail = dump(4 * PG - 0x40, 0);
		good = good && tail.find("<unreadable") != std::string::npos
		            && tail.find("lookup=UNREADABLE mask=null") != std::string::npos;
		_exit(good ? 0 : 3);
	}
	int status = 0;
	assert(waitpid(pid, &status, 0) == pid);
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		fprintf(stderr, "FAIL: T-8 shape child status=%d (signal=%d)\n", status,
		        WIFSIGNALED(status) ? WTERMSIG(status) : 0);
		return 1;
	}
	printf("test_ns_diag_guest_span: OK\n");
	return 0;
}
