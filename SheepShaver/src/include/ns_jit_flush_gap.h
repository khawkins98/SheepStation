/*
 *  ns_jit_flush_gap.h - NS_JIT_FLUSH_GAP_CENSUS (#2967, part of #2927), default off
 *
 *  WHY (technical).  A deferred JIT flush request (ns_jit_flush_latch.h) raises the wake bit,
 *  but ordinary direct block chains (B chain_code) test no spcflags bit, so between a request
 *  and the dispatcher boundary that consumes it, already-translated blocks can keep running.
 *  The [JIT-FLUSH-WAKE] receipt shows requests are made with generated code on the stack; it
 *  cannot say whether a block that the consumption invalidated actually ran in between.  This
 *  census measures, per latch id:
 *    1. where each request was made: from C with no generated code on the stack, from C called
 *       by generated code of the innermost execute() (that code resumes when C returns), from
 *       C under a nested execute() (generated code is further down, below that execute), or
 *       from another thread;
 *    2. the exposure window from the request to its consumption, in guest block-body entries
 *       and in arrivals that did not come from the dispatcher (direct chains, stage-1 not-taken
 *       chains), counted by emitted counters (census codegen only);
 *    3. what the consumption did: a JIT flush, a data-TLB mirror clear, or nothing (the XLATE
 *       alias re-check finding the alias where it was), and for the alias request the BAT/SDR1
 *       write that triggered it;
 *    4. the decisive count: consumptions that flushed the JIT and whose window had at least one
 *       block-body entry ("exposed"); exact when no block was compiled inside the window.
 *  Plain terms: when the emulator asks "throw away compiled code soon", how much compiled code
 *  ran before "soon" arrived, and did throwing it away matter.
 *
 *  This header holds the pure counting core (no globals, no emulator types) so the JIT-harness
 *  fixture (flush-gap-fixture.inc) and the runtime (ppc-cpu.cpp) share one implementation.
 *
 *  WHAT THIS DOES NOT ESTABLISH.
 *   - "exposed" says a flushed cache had block bodies entered while the flush was pending.  For
 *     a whole-JIT flush every block compiled before the request was in the flushed region, so
 *     with zero compiles inside the window every counted entry was a pre-request block; with
 *     compiles inside the window the count is an upper bound (exact=0).  It does not say the
 *     block computed a different result than a fresh translation would have.
 *   - The emitted counters run per block entry, not per instruction; a block's own forward
 *     intra-block branches are not entries (they never re-enter a block).
 *   - BLIND SPOT: code that runs in the REST of the requesting block, after a mid-block helper
 *     call returns into the block (the DR stack-transition call, load/store and MMIO slow
 *     paths), is not an entry and is not counted.  Of today's latches only xl_mmio can be
 *     requested from such a helper (the MMIO-registry hook), and its consumption is a mirror
 *     clear, never scored as exposed.  nks (the DEC seam) and vec_gate are also requested from
 *     C inside a block, but never fired in the measured boots, so their placement is
 *     unmeasured.  The bridged mtspr that triggers xl_alias ends its block (bare epilogue), so
 *     nothing of that block runs after the request.
 *   - Requests from another thread (MMIO hook) are classified "foreign"; their window snapshot
 *     races the CPU thread's counters (approximate).
 */
#ifndef NS_JIT_FLUSH_GAP_H
#define NS_JIT_FLUSH_GAP_H

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif
/* Latched from NS_JIT_FLUSH_GAP_CENSUS=1 at static initialisation (ppc-cpu.cpp).  Every C-side
 * hook is behind a predictable test of this one byte; with it clear the hooks do nothing. */
extern bool ns_jit_flush_gap_on;
/* Called by ns_jit_flush_latch_request (ppc-cpu.cpp) after the latch store, before the raise. */
void ns_jit_flush_gap_on_request(unsigned id);
/* Called by each latch consumer when it clears its latch; change = NS_FGAP_CH_*; pc = the guest
 * PC of the dispatch that consumed it (0 = unknown). */
void ns_jit_flush_gap_on_consume(unsigned id, unsigned change, uint32_t pc);
/* A guest mapping write that will reach ns_xlate_flush: kind = NS_FGAP_TRIG_*, idx = BAT
 * register index (0..15) or 0, old/new register values. */
void ns_jit_flush_gap_note_mapping_write(unsigned kind, unsigned idx, uint32_t old_v, uint32_t new_v);
/* XLATE alias re-check outcome (1 = alias where it was, 0 = moved/unresolved). */
void ns_jit_flush_gap_note_alias(int alias_ok);
/* execute() entry: the frame record of execute() at this depth (for the nested test). */
void ns_jit_flush_gap_note_execute(void *cpu, int depth, const void *frame);
/* Receipt [JIT-FLUSH-GAP] (READY and exit), printed from ns_jit_flush_latch_report. */
void ns_jit_flush_gap_report(const char *when);
#ifdef __cplusplus
}
#endif

enum {
	NS_FGAP_CH_NOOP   = 0,   /* consumed, nothing invalidated (alias re-check found no move) */
	NS_FGAP_CH_FLUSH  = 1,   /* consumed with a whole-JIT flush (every compiled block dropped) */
	NS_FGAP_CH_MIRROR = 2,   /* consumed with an XLATE data-TLB mirror clear (no code dropped) */
	NS_FGAP_CH_N      = 3,
};
enum {
	NS_FGAP_TRIG_NONE = 0, NS_FGAP_TRIG_BAT = 1, NS_FGAP_TRIG_SDR1 = 2, NS_FGAP_TRIG_HOST_BAT = 3,
	NS_FGAP_TRIG_N = 4,
};

#ifdef __cplusplus
namespace ns_fgap {

enum { N_ID = 8, N_TOP = 4 };
/* Request origin (innermost-frame class). */
enum : uint8_t { IN_C = 0, IN_JIT_DIRECT = 1, IN_JIT_NESTED = 2, IN_FOREIGN = 3, IN_WALK_LIMIT = 4,
                 IN_N = 5 };

/* Counter snapshot: block-body entries (emitted, after the entry-poll position, every block
 * including DR/arena blocks that have no poll), ABI entries (emitted in the prologue: the
 * dispatcher's calls), entry-poll returns (emitted on the poll's return path: an entry that ran
 * no body), jump-cache hits (#2966, arrive at chain_code), blocks compiled. */
struct Snap { uint64_t body, abi, bounce, ilk, compiles; };

struct Exposure { uint64_t entries, chains, abi, bounce, compiles; };

/* Arrivals at a block = body entries + poll returns.  Every arrival is an ABI call from the
 * dispatcher, a jump-cache hit, or a chain (direct or stage-1 not-taken), so
 *   chains = (body + bounce) - (abi + ilk).
 * A chain whose target's poll returned is still counted as a traversal (it ran no body). */
inline Exposure delta(const Snap &a, const Snap &b)
{
	Exposure e;
	e.entries = b.body - a.body;
	e.abi = b.abi - a.abi;
	e.bounce = b.bounce - a.bounce;
	e.compiles = b.compiles - a.compiles;
	const uint64_t arrivals = e.entries + e.bounce, dispatched = e.abi + (b.ilk - a.ilk);
	e.chains = arrivals > dispatched ? arrivals - dispatched : 0;
	return e;
}

/* Histogram buckets: 0, 1, 2-10, 11-100, >100. */
inline unsigned bucket(uint64_t n)
{
	return n == 0 ? 0u : n == 1 ? 1u : n <= 10 ? 2u : n <= 100 ? 3u : 4u;
}

struct Trigger { uint8_t kind, idx; uint32_t old_v, new_v; };

struct Window {
	bool open;
	uint8_t inner;
	uint8_t req_ir;           /* MSR[IR] at the request: 0, 1, or 2 = unknown (no register file) */
	uint32_t req_pc;
	Snap at;
	Trigger trig;
	bool have_pre;            /* pre-request BAT/SDR1 image known (BAT or SDR1 trigger) */
	uint32_t pre_bat[16], pre_sdr1;
	uint64_t writes;          /* further mapping writes while this window was open */
};

struct Top { uint64_t entries, chains; uint32_t req_pc, cons_pc; uint8_t id, change, inner, exact, req_ir, cons_ir; };

struct PerId {
	uint64_t requests, inner[IN_N];
	uint64_t k_hist[3];        /* IN_JIT_DIRECT: C frames below the request: 1-2, 3-4, 5+ */
	uint64_t rerequests;       /* requests while this id's window was already open (coalesced) */
	uint64_t consumed, orphan; /* orphan: consumed with no open window (requested before arming) */
	uint64_t change[NS_FGAP_CH_N];
	uint64_t hist_e[5], hist_c[5], max_e, max_c;
	uint64_t exposed, exposed_exact, exposed_entries;   /* FLUSH with >= 1 body entry in window */
	uint64_t by_inner_exposed[IN_N];
	/* Windows by MSR[IR] at request and at consumption (index req_ir * 2 + cons_ir; windows
	 * with either side unknown are not counted).  Why: the alias re-check is consumed only at an
	 * IR=1 dispatch, so a window opened at IR=0 lasts until the guest returns to IR=1 code;
	 * this makes "the window ran at IR=0" checkable at its two ends.  It does not record the
	 * MSR of the blocks inside the window. */
	uint64_t ir_pair[4];
};

struct State {
	PerId id[N_ID];
	Window w[N_ID];
	Top top[N_TOP];
	/* mapping writes (xl_alias triggers) */
	uint64_t writes[NS_FGAP_TRIG_N], sdr1_same;
	Trigger last; bool last_fresh;
	uint64_t alias_ok, alias_moved;
	uint64_t net_same, net_changed, net_unknown;   /* alias windows: BAT/SDR1 at consume vs pre */
};

inline void reset(State &s) { memset(&s, 0, sizeof s); }

/* A mapping write (before ns_xlate_flush).  Remembered as the trigger of the next request; and
 * counted against an alias window that is already open (its re-request is coalesced at the
 * source: ns_xlate_flush requests only when the latch is 0). */
inline void note_write(State &s, unsigned kind, unsigned idx, uint32_t old_v, uint32_t new_v, unsigned alias_id)
{
	if (kind >= NS_FGAP_TRIG_N) kind = NS_FGAP_TRIG_NONE;
	++s.writes[kind];
	if (kind == NS_FGAP_TRIG_SDR1 && old_v == new_v) ++s.sdr1_same;
	s.last.kind = (uint8_t)kind; s.last.idx = (uint8_t)(idx & 15u);
	s.last.old_v = old_v; s.last.new_v = new_v;
	s.last_fresh = true;
	if (alias_id < N_ID && s.w[alias_id].open) ++s.w[alias_id].writes;
}

/* k = frame records between the request and the first frame called by generated code.
 * alias_id: the one latch id a mapping write triggers (ns_xlate_flush -> the alias re-check);
 * only its request takes the remembered write as its trigger.  Any other request (the XLATE arm
 * that follows an early SDR1 write, say) must not inherit a write it did not follow. */
inline void on_request(State &s, unsigned id, uint8_t inner, unsigned k, uint32_t pc, const Snap &now,
                       const uint32_t *bat16, uint32_t sdr1, unsigned alias_id, uint8_t ir = 2)
{
	if (id >= N_ID) return;
	PerId &p = s.id[id];
	++p.requests;
	++p.inner[inner < IN_N ? inner : IN_WALK_LIMIT];
	if (inner == IN_JIT_DIRECT) ++p.k_hist[k <= 2 ? 0 : k <= 4 ? 1 : 2];
	Window &w = s.w[id];
	if (w.open) {   /* the latch was still pending: the earlier window stays the one measured */
		++p.rerequests;
		return;
	}
	memset(&w, 0, sizeof w);
	w.open = true; w.inner = inner; w.req_pc = pc; w.at = now; w.req_ir = ir;
	if (id == alias_id && s.last_fresh) {
		w.trig = s.last;
		s.last_fresh = false;
		if (bat16 && (w.trig.kind == NS_FGAP_TRIG_BAT || w.trig.kind == NS_FGAP_TRIG_SDR1)) {
			/* The write already landed; the pre-request image is today's with the one
			 * register put back. */
			memcpy(w.pre_bat, bat16, sizeof w.pre_bat);
			w.pre_sdr1 = sdr1;
			if (w.trig.kind == NS_FGAP_TRIG_BAT) w.pre_bat[w.trig.idx] = w.trig.old_v;
			else w.pre_sdr1 = w.trig.old_v;
			w.have_pre = true;
		}
	}
}

inline void top_insert(State &s, const Top &t)
{
	unsigned i = N_TOP;
	while (i > 0 && s.top[i - 1].entries < t.entries) --i;
	if (i >= N_TOP) return;
	for (unsigned j = N_TOP - 1; j > i; --j) s.top[j] = s.top[j - 1];
	s.top[i] = t;
}

inline void on_consume(State &s, unsigned id, unsigned change, uint32_t pc, const Snap &now,
                       const uint32_t *bat16, uint32_t sdr1, uint8_t ir = 2)
{
	if (id >= N_ID) return;
	PerId &p = s.id[id];
	if (change >= NS_FGAP_CH_N) change = NS_FGAP_CH_FLUSH;
	++p.consumed;
	++p.change[change];
	Window &w = s.w[id];
	if (!w.open) { ++p.orphan; return; }
	w.open = false;
	const Exposure e = delta(w.at, now);
	++p.hist_e[bucket(e.entries)];
	++p.hist_c[bucket(e.chains)];
	if (e.entries > p.max_e) p.max_e = e.entries;
	if (e.chains > p.max_c) p.max_c = e.chains;
	const bool exact = e.compiles == 0;
	if (change == NS_FGAP_CH_FLUSH && e.entries >= 1) {
		++p.exposed;
		++p.by_inner_exposed[w.inner < IN_N ? w.inner : IN_WALK_LIMIT];
		p.exposed_entries += e.entries;
		if (exact) ++p.exposed_exact;
	}
	if (w.have_pre && bat16) {
		const bool same = memcmp(w.pre_bat, bat16, sizeof w.pre_bat) == 0 && w.pre_sdr1 == sdr1;
		if (same) ++s.net_same; else ++s.net_changed;
	} else if (w.trig.kind != NS_FGAP_TRIG_NONE) {
		++s.net_unknown;
	}
	if (w.req_ir < 2 && ir < 2) ++p.ir_pair[w.req_ir * 2u + ir];
	Top t = { e.entries, e.chains, w.req_pc, pc, (uint8_t)id, (uint8_t)change, w.inner, (uint8_t)exact,
	          w.req_ir, ir };
	top_insert(s, t);
}

/* Receipt.  `names` are the latch ids' short names (ns_jit_flush_latch.h order).  Its window
 * counts are block ENTRIES: the rest of a requesting block after a mid-block helper returns
 * into it is not counted (see the BLIND SPOT note at the top of this file). */
inline void report(FILE *f, const State &s, const char *when, const Snap &now, bool witness_live,
                   const char *const *names)
{
	fprintf(f, "[JIT-FLUSH-GAP] phase=%s armed=1 counters{body=%llu abi=%llu poll_returns=%llu "
	        "ilk_hits=%llu compiles=%llu} witness=%s\n", when,
	        (unsigned long long)now.body, (unsigned long long)now.abi, (unsigned long long)now.bounce,
	        (unsigned long long)now.ilk, (unsigned long long)now.compiles,
	        witness_live ? "live" : "NON-MEASUREMENT(no emitted entry counted; window counts are NOT 0)");
	uint64_t exposed = 0, exposed_exact = 0, flushes = 0, noop = 0;
	for (unsigned i = 0; i < N_ID; ++i) {
		const PerId &p = s.id[i];
		exposed += p.exposed; exposed_exact += p.exposed_exact;
		flushes += p.change[NS_FGAP_CH_FLUSH]; noop += p.change[NS_FGAP_CH_NOOP];
		if (!p.requests && !p.consumed) continue;
		fprintf(f, "[JIT-FLUSH-GAP] phase=%s id=%s requests=%llu inner{c=%llu jit_direct=%llu "
		        "jit_nested=%llu foreign=%llu walk_limit=%llu} direct_k{1-2=%llu 3-4=%llu 5+=%llu} "
		        "rerequests=%llu consumed=%llu orphan=%llu open=%d change{noop=%llu flush=%llu mirror=%llu} "
		        "win_entries{0=%llu 1=%llu 2-10=%llu 11-100=%llu >100=%llu} max_entries=%llu "
		        "win_chains{0=%llu 1=%llu 2-10=%llu 11-100=%llu >100=%llu} max_chains=%llu "
		        "exposed=%llu exposed_exact=%llu exposed_entries=%llu exposed_by_inner{c=%llu "
		        "jit_direct=%llu jit_nested=%llu foreign=%llu walk_limit=%llu} "
		        "ir_req_cons{0>0=%llu 0>1=%llu 1>0=%llu 1>1=%llu}\n",
		        when, names[i], (unsigned long long)p.requests,
		        (unsigned long long)p.inner[IN_C], (unsigned long long)p.inner[IN_JIT_DIRECT],
		        (unsigned long long)p.inner[IN_JIT_NESTED], (unsigned long long)p.inner[IN_FOREIGN],
		        (unsigned long long)p.inner[IN_WALK_LIMIT],
		        (unsigned long long)p.k_hist[0], (unsigned long long)p.k_hist[1], (unsigned long long)p.k_hist[2],
		        (unsigned long long)p.rerequests, (unsigned long long)p.consumed, (unsigned long long)p.orphan,
		        s.w[i].open ? 1 : 0,
		        (unsigned long long)p.change[NS_FGAP_CH_NOOP], (unsigned long long)p.change[NS_FGAP_CH_FLUSH],
		        (unsigned long long)p.change[NS_FGAP_CH_MIRROR],
		        (unsigned long long)p.hist_e[0], (unsigned long long)p.hist_e[1], (unsigned long long)p.hist_e[2],
		        (unsigned long long)p.hist_e[3], (unsigned long long)p.hist_e[4], (unsigned long long)p.max_e,
		        (unsigned long long)p.hist_c[0], (unsigned long long)p.hist_c[1], (unsigned long long)p.hist_c[2],
		        (unsigned long long)p.hist_c[3], (unsigned long long)p.hist_c[4], (unsigned long long)p.max_c,
		        (unsigned long long)p.exposed, (unsigned long long)p.exposed_exact,
		        (unsigned long long)p.exposed_entries,
		        (unsigned long long)p.by_inner_exposed[IN_C], (unsigned long long)p.by_inner_exposed[IN_JIT_DIRECT],
		        (unsigned long long)p.by_inner_exposed[IN_JIT_NESTED], (unsigned long long)p.by_inner_exposed[IN_FOREIGN],
		        (unsigned long long)p.by_inner_exposed[IN_WALK_LIMIT],
		        (unsigned long long)p.ir_pair[0], (unsigned long long)p.ir_pair[1],
		        (unsigned long long)p.ir_pair[2], (unsigned long long)p.ir_pair[3]);
		if (s.w[i].open) {
			const Exposure e = delta(s.w[i].at, now);
			fprintf(f, "[JIT-FLUSH-GAP] phase=%s id=%s open_window req_pc=%08x entries_so_far=%llu "
			        "chains_so_far=%llu\n", when, names[i], s.w[i].req_pc,
			        (unsigned long long)e.entries, (unsigned long long)e.chains);
		}
	}
	static const char *const ch[NS_FGAP_CH_N] = { "noop", "flush", "mirror" };
	static const char *const in[IN_N] = { "c", "jit_direct", "jit_nested", "foreign", "walk_limit" };
	for (unsigned i = 0; i < N_TOP; ++i) {
		const Top &t = s.top[i];
		if (!t.entries && !t.chains && !t.req_pc && !t.cons_pc) continue;
		fprintf(f, "[JIT-FLUSH-GAP] phase=%s top%u id=%s entries=%llu chains=%llu req_pc=%08x "
		        "cons_pc=%08x change=%s inner=%s exact=%u req_ir=%u cons_ir=%u\n", when, i, names[t.id < N_ID ? t.id : 0],
		        (unsigned long long)t.entries, (unsigned long long)t.chains, t.req_pc, t.cons_pc,
		        ch[t.change < NS_FGAP_CH_N ? t.change : 1], in[t.inner < IN_N ? t.inner : IN_WALK_LIMIT],
		        t.exact, t.req_ir, t.cons_ir);
	}
	fprintf(f, "[JIT-FLUSH-GAP] phase=%s mapping_writes{bat=%llu sdr1=%llu sdr1_same_value=%llu "
	        "host_bat=%llu} alias_recheck{ok_noop=%llu moved_flush=%llu} alias_window_net{same=%llu "
	        "changed=%llu unknown=%llu}\n", when,
	        (unsigned long long)s.writes[NS_FGAP_TRIG_BAT], (unsigned long long)s.writes[NS_FGAP_TRIG_SDR1],
	        (unsigned long long)s.sdr1_same, (unsigned long long)s.writes[NS_FGAP_TRIG_HOST_BAT],
	        (unsigned long long)s.alias_ok, (unsigned long long)s.alias_moved,
	        (unsigned long long)s.net_same, (unsigned long long)s.net_changed, (unsigned long long)s.net_unknown);
	/* The decisive line.  PROVEN needs a flush consumption with >=1 block-body entry and no
	 * compile inside its window; BOUND = such windows exist only with compiles inside. */
	const char *verdict = !witness_live ? "UNMEASURED"
	                    : exposed_exact ? "STALE-BLOCK-RAN-PROVEN"
	                    : exposed ? "STALE-BLOCK-RAN-BOUND-ONLY" : "NO-STALE-BLOCK-OBSERVED";
	fprintf(f, "[JIT-FLUSH-GAP] phase=%s verdict=%s flush_consumptions=%llu noop_consumptions=%llu "
	        "exposed=%llu exposed_exact=%llu\n", when, verdict, (unsigned long long)flushes,
	        (unsigned long long)noop, (unsigned long long)exposed, (unsigned long long)exposed_exact);
}

}   /* namespace ns_fgap */
#endif /* __cplusplus */

#endif /* NS_JIT_FLUSH_GAP_H */
