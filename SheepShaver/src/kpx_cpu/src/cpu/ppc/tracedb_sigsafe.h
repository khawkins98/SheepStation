/*
 *  tracedb_sigsafe.h - async-signal-safe formatting + write helpers for the L3
 *  guest-store TRACE DATABASE crash-drain (issue #205).
 *
 *  WHY THIS FILE EXISTS
 *  --------------------
 *  Both L3 capture seams (store_tracedb.h interp seam, arena_tracedb.h JIT-arena
 *  seam) drained their capture to disk ONLY at atexit. A boot that ends in
 *  SIGSEGV->abort (EXIT 133) bypasses atexit, so the capture yielded ZERO offline
 *  queries -- blind to exactly the CRASH walls that matter most (WallScout's
 *  post-#201 scout got 0 store queries for this reason). The fix: also drain from
 *  the emulator's SIGSEGV/SIGBUS crash path (sheepshaver_glue.cpp sigsegv_handler,
 *  alongside the existing ppc_jit_r24ring_crash_flush / ns_m18_t68k_crash_flush).
 *
 *  SIGNAL-SAFETY (the correctness bar -- signal-safety(7))
 *  ------------------------------------------------------
 *  A drain reached from a fault handler MUST use ONLY async-signal-safe operations.
 *  fprintf / fopen / malloc / snprintf are NOT async-signal-safe (they take libc
 *  locks and touch the heap) -- and a #201-class wall is frequently a HEAP-corruption
 *  crash, i.e. the fault can land WHILE the crashing thread holds the malloc lock.
 *  Calling fopen/fprintf from there can DEADLOCK or corrupt -- strictly worse than no
 *  drain. write(2) to a PRE-OPENED fd IS on the async-signal-safe list, and integer->
 *  text formatting done by hand (no stdio, no heap) is pure/reentrant. So:
 *    - the capture fd is opened at ARM time (normal context), never in the handler;
 *    - the handler formats records with the hand-rolled itoa/hex helpers below into a
 *      stack batch buffer and flushes with write(2) only.
 *  This is a stronger guarantee than the sibling stdio crash flushes (r24ring), and
 *  the right one precisely because the walls we chase corrupt the heap.
 *
 *  Included by both seams (all symbols static/inline -> per-TU copy, no linkage
 *  conflict). Read-only w.r.t. the guest. Not stock SheepShaver.
 */

#ifndef TRACEDB_SIGSAFE_H
#define TRACEDB_SIGSAFE_H

#include <unistd.h>
#include <cerrno>
#include <cstdint>
#include <cstddef>

/* write(2) the whole buffer; async-signal-safe (handles EINTR + short writes). */
static inline void tdb_safe_write(int fd, const void *p, size_t n)
{
	if (fd < 0)
		return;
	const char *b = (const char *)p;
	while (n) {
		ssize_t w = write(fd, b, n);
		if (w < 0) { if (errno == EINTR) continue; break; }
		if (w == 0) break;
		b += w;
		n -= (size_t)w;
	}
}

/* write a string LITERAL by its compile-time length (sizeof includes the NUL). */
#define TDB_PUTS(fd, s) tdb_safe_write((fd), (s), sizeof(s) - 1)

static const char TDB_HEXD[16] = {
	'0','1','2','3','4','5','6','7','8','9','a','b','c','d','e','f'
};

/* 8 lowercase hex digits, no NUL terminator. Returns 8. */
static inline int tdb_hex8(char *d, uint32_t v)
{
	for (int i = 7; i >= 0; --i) { d[i] = TDB_HEXD[v & 0xf]; v >>= 4; }
	return 8;
}

/* unsigned decimal, no NUL terminator. Returns the digit count. */
static inline int tdb_udec(char *d, uint64_t v)
{
	char tmp[20];
	int n = 0;
	do { tmp[n++] = (char)('0' + (int)(v % 10)); v /= 10; } while (v);
	for (int i = 0; i < n; ++i) d[i] = tmp[n - 1 - i];
	return n;
}

/*
 * Format ONE record in the EXACT byte layout both seams historically emitted via
 * fprintf("ST #%llu pc=0x%08x addr=0x%08x val=0x%08x sz=%u r24=0x%08x\n", ...), so
 * a fold of a crash-drained log is unchanged. Caller buffer
 * must hold >= 128 bytes. Returns the number of bytes written (no NUL). No stdio,
 * no heap -> async-signal-safe.
 */
static inline int tdb_fmt_st(char *d, uint64_t seq, uint32_t pc, uint32_t addr,
                             uint32_t val, uint32_t sz, uint32_t r24)
{
	char *p = d;
	*p++='S'; *p++='T'; *p++=' '; *p++='#';
	p += tdb_udec(p, seq);
	*p++=' '; *p++='p'; *p++='c'; *p++='='; *p++='0'; *p++='x'; p += tdb_hex8(p, pc);
	*p++=' '; *p++='a'; *p++='d'; *p++='d'; *p++='r'; *p++='='; *p++='0'; *p++='x'; p += tdb_hex8(p, addr);
	*p++=' '; *p++='v'; *p++='a'; *p++='l'; *p++='='; *p++='0'; *p++='x'; p += tdb_hex8(p, val);
	*p++=' '; *p++='s'; *p++='z'; *p++='='; p += tdb_udec(p, sz);
	*p++=' '; *p++='r'; *p++='2'; *p++='4'; *p++='='; *p++='0'; *p++='x'; p += tdb_hex8(p, r24);
	*p++='\n';
	return (int)(p - d);
}

#endif /* TRACEDB_SIGSAFE_H */
