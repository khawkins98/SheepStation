/*
 *  ns_exc_ring.h - NS_EXC_RING: bounded record of exception entries delivered to the guest.
 *
 *  WHY (technical): Virtual PC 6.1 inside Mac OS 9.2.2 fails its PC "Start Up" with
 *  "Unknown Exception 0". The suspected mechanism is that VPC runs untranslated x86 pages
 *  as guarded/no-execute so the CPU raises an instruction-fetch ISI that VPC's handler then
 *  dispatches; if the vector, SRR1 cause bits, DAR/DSISR or entry MSR we deliver differ
 *  from a real G4, the handler rejects the fault. QEMU cannot be the oracle (its hash32 MMU
 *  ignores G on fetch), and the existing observers are partial: NS_EXC_CENSUS counts only
 *  DEC/EXT/sc/program, and NS_NK_DELIVER_DEBUG stops after eight events. This records the
 *  exact architectural frame of every delivery that passes a filter, at the single applier
 *  (powerpc_cpu::apply_exception_entry) that both the interpreter and the JIT use.
 *  WHY (plain): show exactly what the guest's exception handler was handed, one line per
 *  exception, so it can be compared field by field with the PowerPC manuals.
 *
 *  This header is the pure core (parse, filter, record, print); the production hook lives
 *  in sheepshaver_glue.cpp and is reached through ns_exc_ring_hook.h. It is header-only so
 *  ns_exc_ring_test.cpp can pin the parse, the bound and the line format without a CPU.
 *
 *  BOUND: at most NS_EXC_RING_MAX_N (4096) entries are kept twice over: the first N admitted
 *  deliveries, then a ring of the last N. Storage is allocated once at configure time; the
 *  record path never allocates. Every admitted delivery past the first N overwrites the
 *  oldest "last" slot, so the middle of a long run is counted (dropped=) but not kept.
 *
 *  OBSERVATION ONLY: nothing here writes guest memory or CPU state. It does not establish
 *  that the guest handler accepted or rejected the frame, what the NanoKernel did after its
 *  vector entry, or anything about exceptions the emulator resolves without a delivery
 *  (HLE, legacy shims that do not reach the applier); see ns_exc_ring_hook.h for coverage.
 */
#ifndef NS_EXC_RING_H
#define NS_EXC_RING_H

#include <atomic>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>

namespace ns_exc_ring {

enum { NS_EXC_RING_MAX_N = 4096, NS_EXC_RING_MAX_VECTORS = 16 };

/* Where the word at SRR0 came from. The read never fills a TLB or sets R/C. */
enum WordState : uint8_t {
	WordRead = 0,      /* architectural walk resolved; word read from that physical address */
	WordNoRoute,       /* the walk did not resolve (walk= says why): nothing to read */
	WordUnreadable,    /* resolved, but the frame is MMIO or not host-readable: refused */
	WordNotAttempted,  /* the caller supplied no reader (unit tests, early harness) */
};

/* Handler-address class. On this platform every hardware vector lands in the NanoKernel
 * (ROM image); a guest-installed handler (VPC's) is reached later by NK software dispatch,
 * so `ram` here would mean something re-pointed the hardware vector itself. */
enum Target : uint8_t { TargetRom = 0, TargetRam, TargetLow, TargetUnresolved };

struct Event {
	uint64_t seq = 0;          /* 1-based admitted-delivery number */
	uint32_t vector = 0;       /* architectural vector offset (0x300, 0x400, ..., 0xf20); 0 = unknown */
	uint32_t srr0 = 0, srr1 = 0;
	uint32_t msr_before = 0, msr_after = 0;
	uint32_t handler = 0;
	bool has_dar = false;      /* only when this entry writes DAR/DSISR (DSI) */
	uint32_t dar = 0, dsisr = 0;
	const char *walk = "-";    /* static string: instruction-side walk class at SRR0 */
	uint32_t pa = 0;           /* walk's physical address when it resolved */
	bool has_pte1 = false;     /* walk selected a PTE: its second word (WIMG/PP) */
	uint32_t pte1 = 0;
	uint8_t word_state = WordNotAttempted;
	uint32_t word = 0;
	uint8_t target = TargetUnresolved;
	const char *kind = nullptr; /* static strings from the call site */
	const char *site = nullptr;
};

struct Config {
	unsigned n = 0;
	bool pc_filter = false;
	uint32_t pc_lo = 0, pc_hi = 0;
	unsigned nvec = 0;
	uint32_t vectors[NS_EXC_RING_MAX_VECTORS] = {};
};

static inline bool parse_u32(const char *s, const char **end, uint32_t *out)
{
	if (!s || !*s) return false;
	char *e = nullptr;
	const unsigned long long v = strtoull(s, &e, 16);
	if (e == s || v > 0xffffffffull) return false;
	*out = (uint32_t)v;
	*end = e;
	return true;
}

/* NS_EXC_RING=<N> (decimal 1..4096), NS_EXC_RING_PC=<lo>-<hi> (hex, inclusive, on SRR0),
 * NS_EXC_RING_VEC=<v>[,<v>...] (hex vector offsets, at most 16). Unset/empty/"0" ring =>
 * off (returns false with an empty err). Any malformed value refuses the whole instrument
 * (returns false with err set): a filter that silently widened to "everything" would make
 * a missing event look like proof of absence. */
static inline bool parse(const char *ring, const char *pc, const char *vec, Config *out,
                         char *err, size_t errlen)
{
	if (errlen) err[0] = 0;
	*out = Config();
	if (!ring || !*ring || !strcmp(ring, "0")) return false;
	char *e = nullptr;
	const unsigned long n = strtoul(ring, &e, 10);
	if (e == ring || *e || n == 0 || n > NS_EXC_RING_MAX_N) {
		snprintf(err, errlen, "NS_EXC_RING=%s is not a decimal count in 1..%d", ring,
		         (int)NS_EXC_RING_MAX_N);
		return false;
	}
	out->n = (unsigned)n;
	if (pc && *pc) {
		const char *p = pc;
		if (!parse_u32(p, &p, &out->pc_lo) || *p != '-' ||
		    !parse_u32(p + 1, &p, &out->pc_hi) || *p || out->pc_lo > out->pc_hi) {
			snprintf(err, errlen, "NS_EXC_RING_PC=%s is not <hexlo>-<hexhi> with lo<=hi", pc);
			return false;
		}
		out->pc_filter = true;
	}
	if (vec && *vec) {
		const char *p = vec;
		for (;;) {
			uint32_t v = 0;
			if (out->nvec == NS_EXC_RING_MAX_VECTORS || !parse_u32(p, &p, &v) || v == 0 ||
			    v > 0x1fff) {
				snprintf(err, errlen, "NS_EXC_RING_VEC=%s is not a list of at most %d hex "
				         "vector offsets", vec, (int)NS_EXC_RING_MAX_VECTORS);
				return false;
			}
			out->vectors[out->nvec++] = v;
			if (!*p) break;
			if (*p != ',') {
				snprintf(err, errlen, "NS_EXC_RING_VEC=%s is not a list of at most %d hex "
				         "vector offsets", vec, (int)NS_EXC_RING_MAX_VECTORS);
				return false;
			}
			++p;
		}
	}
	return true;
}

static inline const char *target_name(uint8_t t)
{
	switch (t) {
	case TargetRom: return "rom";
	case TargetRam: return "ram";
	case TargetLow: return "low";
	default: return "unresolved";
	}
}

/* Per-vector slot for the summary: 0x100..0x1f00 by hundreds, 0xf20 kept distinct from 0xf00. */
static inline unsigned vector_slot(uint32_t v)
{
	if (v == 0xf20) return 32;
	if (v & 0xff) return 33;           /* any other non-architectural value */
	return (v >> 8) & 31;              /* 0 = unknown */
}

class Ring {
public:
	bool configure(const Config &c)
	{
		cfg_ = c;
		first_.assign(c.n, Event());
		last_.assign(c.n, Event());
		return c.n != 0;
	}
	const Config &config() const { return cfg_; }

	/* Cheap pre-check so the caller can skip the walk for filtered-out deliveries. */
	bool admits(uint32_t vector, uint32_t srr0) const
	{
		if (cfg_.n == 0) return false;
		if (cfg_.pc_filter && (srr0 < cfg_.pc_lo || srr0 > cfg_.pc_hi)) return false;
		if (cfg_.nvec) {
			for (unsigned i = 0; i < cfg_.nvec; i++)
				if (cfg_.vectors[i] == vector) return true;
			return false;
		}
		return true;
	}

	/* Every delivery is counted (seen); only admitted ones are stored. The lock is a
	 * one-writer spin flag: the CPU thread records, and the exit dump may run on the
	 * NS_TERM_DUMP drain thread while the CPU is still live, so a torn row is prevented
	 * rather than merely unlikely. After dump() the ring is closed and stays quiet. */
	void note_seen() { ++seen_; }
	void record(Event ev)
	{
		lock();
		if (!closed_ && cfg_.n) {
			ev.seq = ++admitted_;
			++by_vec_[vector_slot(ev.vector)];
			if (admitted_ <= cfg_.n) first_[admitted_ - 1] = ev;
			else last_[(admitted_ - cfg_.n - 1) % cfg_.n] = ev;
		}
		unlock();
	}

	static void print_event(FILE *f, const char *part, const Event &e)
	{
		char dar[24], dsisr[24], pa[24], pte1[24], word[24];
		if (e.has_dar) {
			snprintf(dar, sizeof dar, "%08x", e.dar);
			snprintf(dsisr, sizeof dsisr, "%08x", e.dsisr);
		} else {
			strcpy(dar, "-");
			strcpy(dsisr, "-");
		}
		if (e.word_state == WordRead || e.word_state == WordUnreadable)
			snprintf(pa, sizeof pa, "%08x", e.pa);
		else
			strcpy(pa, "-");
		if (e.has_pte1) snprintf(pte1, sizeof pte1, "%08x", e.pte1);
		else strcpy(pte1, "-");
		switch (e.word_state) {
		case WordRead: snprintf(word, sizeof word, "%08x", e.word); break;
		case WordNoRoute: strcpy(word, "noroute"); break;
		case WordUnreadable: strcpy(word, "unreadable"); break;
		default: strcpy(word, "unread"); break;
		}
		fprintf(f, "[EXC-RING] #%llu part=%s vec=%04x site=%s/%s srr0=%08x srr1=%08x "
		        "msr_before=%08x msr_after=%08x handler=%08x tgt=%s dar=%s dsisr=%s "
		        "walk=%s pa=%s pte1=%s word=%s\n",
		        (unsigned long long)e.seq, part, e.vector, e.kind ? e.kind : "-",
		        e.site ? e.site : "-", e.srr0, e.srr1, e.msr_before, e.msr_after, e.handler,
		        target_name(e.target), dar, dsisr, e.walk ? e.walk : "-", pa, pte1, word);
	}

	void dump(FILE *f)
	{
		lock();
		closed_ = true;
		const uint64_t admitted = admitted_;
		const uint64_t nfirst = admitted < cfg_.n ? admitted : cfg_.n;
		const uint64_t rest = admitted - nfirst;
		const uint64_t nlast = rest < cfg_.n ? rest : cfg_.n;
		fprintf(f, "[EXC-RING] summary seen=%llu admitted=%llu first=%llu last=%llu "
		        "dropped=%llu n=%u by_vec:",
		        (unsigned long long)seen_.load(), (unsigned long long)admitted,
		        (unsigned long long)nfirst, (unsigned long long)nlast,
		        (unsigned long long)(rest - nlast), cfg_.n);
		for (unsigned s = 0; s < 34; s++) {
			if (!by_vec_[s]) continue;
			if (s == 0) fprintf(f, " unknown=%llu", (unsigned long long)by_vec_[s]);
			else if (s == 32) fprintf(f, " 0f20=%llu", (unsigned long long)by_vec_[s]);
			else if (s == 33) fprintf(f, " other=%llu", (unsigned long long)by_vec_[s]);
			else fprintf(f, " %04x=%llu", s << 8, (unsigned long long)by_vec_[s]);
		}
		fprintf(f, "\n");
		for (uint64_t i = 0; i < nfirst; i++)
			print_event(f, "first", first_[i]);
		/* Oldest kept "last" row first, so rows stay in seq order. */
		const uint64_t start = rest > cfg_.n ? (rest % cfg_.n) : 0;
		for (uint64_t i = 0; i < nlast; i++)
			print_event(f, "last", last_[(start + i) % cfg_.n]);
		fflush(f);
		unlock();
	}

	uint64_t admitted() const { return admitted_; }
	uint64_t seen() const { return seen_.load(); }

private:
	void lock() { while (lock_.test_and_set(std::memory_order_acquire)) {} }
	void unlock() { lock_.clear(std::memory_order_release); }

	Config cfg_;
	std::vector<Event> first_, last_;
	std::atomic<uint64_t> seen_{0};
	uint64_t admitted_ = 0;
	uint64_t by_vec_[34] = {};
	bool closed_ = false;
	std::atomic_flag lock_ = ATOMIC_FLAG_INIT;
};

} // namespace ns_exc_ring

#endif /* NS_EXC_RING_H */
