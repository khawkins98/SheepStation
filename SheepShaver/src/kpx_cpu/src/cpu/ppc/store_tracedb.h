/*
 *  store_tracedb.h - HEAVY-side capture half of the L3 guest-store TRACE DATABASE.
 *
 *  Operation NewSheep diagnostic tooling ("boot once, ask forever", see
 *  docs/DEBUG-TOOLING-LEVELS.md L3). The offline HEAVY fold and query tools
 *  (ss-tracedb-capture-heavy.py, ss-query.py) were retired in #3646; this raw
 *  "ST #.." log format is unchanged and remains the instrument's contract.
 *
 *  WHY THIS FILE EXISTS
 *  --------------------
 *  The QEMU capture half (a TCG memwatch plugin -> ss-tracedb-capture-qemu.py) has
 *  shipped; the HEAVY half was the open follow-up. The pre-existing HEAVY store
 *  instruments (NS_JIT_WATCH_ADDR / NS_M18_HANDLE_HDR_WATCH) are capped at a handful
 *  of fixed addresses AND attribute writes at ring-record (poll) granularity, so they
 *  cannot stream a whole REGION's stores with an EXACT writer. That cap is the RE tax:
 *  every new 4-addr hypothesis costs a rebuild+boot (~45s). This file streams every
 *  interpreted guest STORE that lands in a configured REGION SET to an on-disk log,
 *  carrying (seq, addr, value, writer-pc, r24, sz) -- the same record shape as the
 *  QEMU sibling -- so it folds into the identical ss-tracedb.py .jsonl schema.
 *
 *  SEAM / SCOPE (report this honestly -- the truth protocol applies to the TOOL too)
 *  --------------------------------------------------------------------------------
 *  The observation points are both INTERPRETER loops in ppc-cpu.cpp: the legacy
 *  decode-cache per-instruction path and the uncached path used by the DR arena after
 *  VM publication. The DR 68k emulator's System Memory-Manager writes therefore flow
 *  through a covered seam with the live 68k PC in r24 (gpr[24]) -- exactly the #201
 *  mp-block-tag writer we want to name. A
 *  store executed by a JIT-compiled NK/RAM block is an inline host `str` with NO C
 *  callout and is therefore NOT seen here; that is a known coverage boundary, not a
 *  silent gap -- the DB records its region_set so a query answers "not in capture"
 *  rather than a false "nobody wrote it".
 *
 *  GATE (default-OFF -> byte-identical, zero overhead)
 *  ---------------------------------------------------
 *    NS_M18_TRACEDB=<out-log-path>          arm capture; write raw [ST] lines here.
 *    NS_M18_TRACEDB_REGIONS=lo:size[,...]   hex region set (<=8). Default = the System
 *                                           zone 0x10000000:0x15890.
 *  When armed, the ppc-cpu.cpp execute loop routes every cached block through the
 *  per-insn path (same seam NS_M18_DECODE_TRACE uses) and also observes the uncached
 *  postpublication interpreter before each instruction executes. When unarmed, the
 *  only cost is a cached, predicted-not-taken branch at each interpreter dispatch.
 *
 *  This header is included ONCE by ppc-cpu.cpp (all symbols static) so the capture
 *  LOGIC stays isolated from ppc-cpu.cpp's concurrently-edited allocator/guard code;
 *  the ppc-cpu.cpp footprint is a 1-line include + a 2-line hook in the dtrace branch.
 *
 *  Read-only w.r.t. the guest. Not stock SheepShaver.
 */

#ifndef STORE_TRACEDB_H
#define STORE_TRACEDB_H

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <csignal>
#include <fcntl.h>
#include <unistd.h>
#include "tracedb_sigsafe.h"   // async-signal-safe write()/itoa for the crash drain (#205)

// #1163: the default trace region below is RAM-relative, not the historical literal
// 0x10000000 -- that base is stale on the NewWorld phys-zero profile (RAMBase==0,
// commit db4be3e0d "newworld: base physical RAM at page zero").
extern uint32_t RAMBase;

// powerpc_registers (gpr[32]) is already visible at the include site in ppc-cpu.cpp.

#define STDB_MAX_REGIONS 8

struct stdb_region { uint32 lo; uint32 hi; };  // [lo, hi)

// #205: this seam used to stream via a fully-buffered FILE*, so a SIGSEGV->abort (which
// bypasses atexit AND leaves the ~1 MB stdio buffer unflushed) yielded ZERO records for
// exactly the crash walls that matter. It now streams through a self-managed write buffer
// flushed with write(2) to a fd pre-opened at arm time, so the crash path (sigsegv_handler)
// can flush the tail with an async-signal-safe write() -- no stdio buffer to lose, no fopen/
// fprintf/malloc in the handler (signal-safety(7); the walls we chase corrupt the heap, so a
// stdio flush from a fault handler could deadlock on the malloc lock).
static int         s_stdb_fd        = -1;   // pre-opened capture fd (write() target)
static char        s_stdb_wbuf[1 << 20];    // self-managed write buffer (was the stdio buffer)
static size_t      s_stdb_wlen      = 0;     // bytes pending in s_stdb_wbuf
static int         s_stdb_state     = -1;   // -1 unparsed, 0 off, 1 armed
static volatile sig_atomic_t s_stdb_drained = 0;  // one-shot latch (crash vs atexit)
static stdb_region s_stdb_rgn[STDB_MAX_REGIONS];
static int         s_stdb_nrgn      = 0;
static unsigned long long s_stdb_seq = 0;
static unsigned long long s_stdb_hits = 0;
static unsigned long long s_stdb_observed = 0;

// Flush the pending write buffer with write(2). Async-signal-safe (no stdio/heap), so it
// is shared by the hot path, the atexit close, AND the crash drain.
static inline void store_tracedb_flush(void)
{
	if (s_stdb_wlen) {
		tdb_safe_write(s_stdb_fd, s_stdb_wbuf, s_stdb_wlen);
		s_stdb_wlen = 0;
	}
}

static void store_tracedb_close(void)
{
	if (s_stdb_drained)
		return;
	s_stdb_drained = 1;
	if (s_stdb_fd >= 0) {
		store_tracedb_flush();
		fprintf(stderr,
		        "[TRACEDB] closed: %llu instruction(s) observed; %llu store record(s) captured (seq high=%llu)\n",
		        s_stdb_observed, s_stdb_hits, s_stdb_seq);
		close(s_stdb_fd);
		s_stdb_fd = -1;
	}
}

// #205 crash drain: called from sigsegv_handler (atexit will NOT run on EXIT 133). Flushes
// the pending buffer with write() only -- async-signal-safe. One-shot-latched against the
// atexit close so whichever fires first owns the tail.
static void store_tracedb_crash_drain(void)
{
	if (s_stdb_drained || s_stdb_fd < 0)
		return;
	s_stdb_drained = 1;
	store_tracedb_flush();
	TDB_PUTS(2, "[TRACEDB] crash-drained interp-seam store buffer via async-signal-safe write()\n");
}

// Exported (single-TU header -> one definition). Called by sigsegv_handler.
extern "C" void store_tracedb_crash_flush(void)
{
	store_tracedb_crash_drain();
}

extern "C" bool ppc_interp_tracedb_status(uint64_t *sequence, uint64_t *hits)
{
	/* An empty stream and an unarmed seam are different evidence. These are
	 * progress snapshots, not ordering against JIT or SDL threads. */
	if (sequence)
		*sequence = __atomic_load_n(&s_stdb_seq, __ATOMIC_RELAXED);
	if (hits)
		*hits = __atomic_load_n(&s_stdb_hits, __ATOMIC_RELAXED);
	return s_stdb_state == 1 && s_stdb_fd >= 0;
}

// Parse-once arm check. Returns 1 when NS_M18_TRACEDB names a writable log.
static int store_tracedb_armed(void)
{
	if (__builtin_expect(s_stdb_state >= 0, true))
		return s_stdb_state;
	s_stdb_state = 0;
	const char *path = getenv("NS_M18_TRACEDB");
	if (!path || !*path || !strcmp(path, "0"))
		return 0;
	// #205: pre-open a raw fd (not a FILE*) so the SIGSEGV/SIGBUS crash path can flush the
	// tail with write(2) only. Streaming goes through the self-managed s_stdb_wbuf below.
	s_stdb_fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (s_stdb_fd < 0) {
		fprintf(stderr, "[TRACEDB] FAILED to open %s -- capture disabled\n", path);
		return 0;
	}

	// Region set (default = the System zone the #101/#201 recon lives in).
	const char *rgns = getenv("NS_M18_TRACEDB_REGIONS");
	if (rgns && *rgns) {
		char buf[256];
		strncpy(buf, rgns, sizeof(buf) - 1);
		buf[sizeof(buf) - 1] = 0;
		char *save = NULL;
		for (char *tok = strtok_r(buf, ",", &save);
		     tok && s_stdb_nrgn < STDB_MAX_REGIONS;
		     tok = strtok_r(NULL, ",", &save)) {
			char *colon = strchr(tok, ':');
			if (!colon) continue;
			*colon = 0;
			uint32 lo   = (uint32)strtoul(tok, NULL, 16);
			uint32 size = (uint32)strtoul(colon + 1, NULL, 16);
			if (!size) continue;
			s_stdb_rgn[s_stdb_nrgn].lo = lo;
			s_stdb_rgn[s_stdb_nrgn].hi = lo + size;
			s_stdb_nrgn++;
		}
	}
	if (s_stdb_nrgn == 0) {
		// #205: widened from 0x15890 to 0x50000 so the default also covers the adjacent
		// heaps the crash walls live in (e.g. the #201 accl list nodes at ~0x1004xxxx);
		// override with NS_M18_TRACEDB_REGIONS for a tighter/other window.
		s_stdb_rgn[0].lo = RAMBase;             // System zone base (#1163: RAM-relative, was hardcoded 0x10000000)
		s_stdb_rgn[0].hi = RAMBase + 0x50000;   // ..+0x50000 (System zone + adjacent heaps)
		s_stdb_nrgn = 1;
	}

	// A header line records the exact watched region set (the truth-protocol anchor).
	// Built at arm time (normal context) directly into the self-managed write buffer via
	// snprintf; the hot path and crash drain never use snprintf.
	int hn = snprintf(s_stdb_wbuf, sizeof(s_stdb_wbuf), "# HEAVY store-tracedb; regions=");
	for (int i = 0; i < s_stdb_nrgn; i++)
		hn += snprintf(s_stdb_wbuf + hn, sizeof(s_stdb_wbuf) - hn, "%s0x%08x:0x%08x",
		               i ? "," : "", s_stdb_rgn[i].lo, s_stdb_rgn[i].hi);
	hn += snprintf(s_stdb_wbuf + hn, sizeof(s_stdb_wbuf) - hn, "\n");
	s_stdb_wlen = (size_t)hn;

	fprintf(stderr, "[TRACEDB] armed -> %s ; %d region(s):", path, s_stdb_nrgn);
	for (int i = 0; i < s_stdb_nrgn; i++)
		fprintf(stderr, " [0x%08x,0x%08x)", s_stdb_rgn[i].lo, s_stdb_rgn[i].hi);
	fprintf(stderr, "\n");

	atexit(store_tracedb_close);
	s_stdb_state = 1;
	return 1;
}

static inline int stdb_in_region(uint32 ea)
{
	for (int i = 0; i < s_stdb_nrgn; i++)
		if (ea >= s_stdb_rgn[i].lo && ea < s_stdb_rgn[i].hi)
			return 1;
	return 0;
}

/*
 * Observe one about-to-execute interpreter instruction. If it is an integer STORE
 * whose effective address lands in the watched region set, emit one record.
 *
 * Called BEFORE bi->di[k].execute(): the store target address (ra/rb GPRs) and the
 * source value (rS GPR) are both stable across the store itself, so the pre-exec read
 * is the faithful (addr,value) that lands -- identical to the NS_ITRACE_WATCH_EA
 * observer's approach. For update forms (stwu/stwux) ra is written AFTER, so reading
 * it here yields the correct pre-update base -> correct ea. Read-only.
 */
static inline void store_tracedb_observe(powerpc_registers *r, uint32 pc, uint32 op)
{
	/* Count the seam itself, not only matching stores. A zero-store capture with
	 * a non-zero instruction count is measured exclusion evidence; without this
	 * liveness signal it is indistinguishable from a route that never ran. */
	s_stdb_observed++;
	uint32 primary = op >> 26;
	uint32 ea = 0, val = 0, sz = 0;
	bool is_store = false;

	if (primary >= 36 && primary <= 55) {
		// D-form integer stores (FP stores 52-55 are skipped: no fpr passed here).
		switch (primary) {
		case 36: case 37: sz = 4; is_store = true; break;   // stw, stwu
		case 38: case 39: sz = 1; is_store = true; break;   // stb, stbu
		case 44: case 45: sz = 2; is_store = true; break;   // sth, sthu
		default: break;                                     // 52-55 FP: skip
		}
		if (is_store) {
			uint32 ra = (op >> 16) & 31;
			ea = (ra ? r->gpr[ra] : 0) + (uint32)(int32)(int16)(op & 0xffff);
		}
	} else if (primary == 31) {
		uint32 xo = (op >> 1) & 0x3ff;
		switch (xo) {
		case 151: case 183: case 150: sz = 4; is_store = true; break;  // stwx, stwux, stwcx.
		case 215: case 247:           sz = 1; is_store = true; break;  // stbx, stbux
		case 407: case 439:           sz = 2; is_store = true; break;  // sthx, sthux
		case 662:                     sz = 4; is_store = true; break;  // stwbrx (byte-reversed)
		case 918:                     sz = 2; is_store = true; break;  // sthbrx (byte-reversed)
		default: break;
		}
		if (is_store) {
			uint32 ra = (op >> 16) & 31, rb = (op >> 11) & 31;
			ea = (ra ? r->gpr[ra] : 0) + r->gpr[rb];
		}
	}
	if (!is_store)
		return;
	if (!stdb_in_region(ea & ~3u))
		return;

	uint32 rS = (op >> 21) & 31;
	val = r->gpr[rS];
	uint32 xo = (op >> 1) & 0x3ff;
	if (primary == 31 && xo == 662)         // stwbrx: cell holds the byte-reversed word
		val = __builtin_bswap32(val);
	else if (primary == 31 && xo == 918)    // sthbrx: reversed halfword
		val = ((val & 0xff) << 8) | ((val >> 8) & 0xff);
	else if (sz == 1)
		val &= 0xff;
	else if (sz == 2)
		val &= 0xffff;

	// One raw record line in the ss-tracedb.py record shape.
	// r24 = the DR 68k PC (gpr[24]). Formatted with the
	// hand-rolled itoa (identical bytes to the old fprintf) into the self-managed buffer,
	// flushed with write(2) when full -- so the crash drain can flush the tail signal-safely.
	if (s_stdb_wlen + 128 > sizeof(s_stdb_wbuf))
		store_tracedb_flush();
	s_stdb_wlen += (size_t)tdb_fmt_st(s_stdb_wbuf + s_stdb_wlen, s_stdb_seq,
	                                  pc, ea, val, sz, r->gpr[24]);
	s_stdb_seq++;
	s_stdb_hits++;
}

#endif // STORE_TRACEDB_H
