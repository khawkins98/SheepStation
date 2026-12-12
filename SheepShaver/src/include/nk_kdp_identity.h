/*
 *  nk_kdp_identity.h - per-boot NanoKernel identity (KDP PA + kernel SDR1),
 *  kept separate from the CURRENT architectural translation context.
 *
 *  WHY (technical).  SheepStation historically derived the NanoKernel's
 *  kernel-data page from the live SDR1 on every read:
 *      KDP = (SDR1 & 0xFFFF0000) - 0x2000
 *  That is the NanoKernel's own Init.s placement rule (it writes SDR1 once,
 *  then loads SPRG0 = HTAB - 0x2000; docs/newworld-boot/memory-map.md), but it
 *  is not how the kernel FINDS its data afterwards: the kernel reads EWA via
 *  SPRG0 and never re-derives KDP from SDR1.  Supervisor code may install its
 *  own hashed page table without moving KDP.  Microsoft Virtual PC 6.1 does
 *  exactly that (2026-12-12, vpc11-sdr1: 00bdd510 `mtsdr1 r7`, SDR1=00be0000
 *  after loading all 16 SRs and clearing BAT0/1), and the SDR1-derived KDP
 *  then "moved", tripping `wp3-edp-live-frame-changed` and, without the stop,
 *  would have re-pointed every KDP consumer at VPC's code page.
 *
 *  CONTRACT.  The identity is established at the first NanoKernel SDR1 install
 *  (the only point the KDP is knowable early enough for the SDR1-seam
 *  consumers; SPRG0 is loaded AFTER SDR1 in Init.s, so it cannot be the
 *  source at that instant) and corroborated by SPRG0 == KDP whenever an SDR1
 *  write is observed.  At each later SDR1 write with derived KDP D != identity
 *  KDP K, SPRG0 (the kernel's own EWA/KDP pointer) classifies it:
 *    SPRG0 == K           FOREIGN: a foreign translation context.  K stays.
 *    SPRG0 == D (valid)   RELOCATED: the kernel pointer follows the new HTAB
 *                         (NK-coupled relocation, anticipated by nk_kdp.h);
 *                         the identity moves with a new generation, and the
 *                         SDR1 handler keeps its old relocation fail-stops.
 *    otherwise            not positively foreign: FOLLOW the SDR1 exactly as
 *                         the pre-identity code did (PROVISIONAL before any
 *                         SPRG0 corroboration, AMBIGUOUS after).  Unknown
 *                         cases therefore keep the old behaviour and its
 *                         loud stops; only the case the kernel's own pointer
 *                         vouches for changes.
 *  A write whose derived KDP equals K is KERNEL (a return from a foreign
 *  context when one was active).
 *
 *  LATE RECONCILIATION.  Init.s orders a kernel install as `mtsdr1` THEN SPRG0,
 *  so a genuine second install (historically: S4's disk `krnl 0` was recorded
 *  as relocating the KDP AGAIN, old -> new) is first seen with SPRG0 still
 *  naming the old KDP and is classified FOREIGN.  While a foreign SDR1 is
 *  active, ns_nk_identity_reconcile() promotes it to RELOCATED-LATE as soon as
 *  SPRG0 names the derived KDP of that SDR1: checked at the next SDR1 write,
 *  every canonical ISI/DSI preflight, and every DEC delivery seam.  Not an
 *  mtsprg0 hook: the JIT stores SPRGs natively, so such a hook would be
 *  lane-dependent.  Between the two events every consumer reads the old KDP.
 *
 *  BOUNDS / WHAT THIS DOES NOT ESTABLISH.
 *   - Translation state is untouched: the SDR1 register, PML notification,
 *     TLB/JIT/decode-cache invalidation all still follow every write.  This
 *     header only decides which KDP the KERNEL-DATA consumers read.
 *   - NAMED RISK (S4 disk `krnl 0` re-relocation, formerly recorded in
 *     nk_kdp.h): an Init.s-order relocation is FOREIGN until late
 *     reconciliation sees SPRG0 follow; consumers in that window, and a
 *     relocation whose SPRG0 never names the new KDP at a checked seam, keep
 *     the old KDP.  One traced run wrote SDR1 exactly once (vpc11-sdr1: v02.28
 *     universal 9.2.2, 256 MiB, VM on, product medium; seq 56, 00f10604,
 *     SDR1=0fe0001f).  Other ROMs, media, RAM sizes, New Classic and
 *     disk-krnl paths are UNMEASURED; NS_NK_KDP_FROM_SDR1=1 restores the old
 *     derivation for A/B.
 *   - It does not make VPC's world switch work end to end; it only stops the
 *     emulator from mistaking VPC's HTAB for a moved KDP.
 *
 *  Header-only pure state so test_nk_kdp_identity and the standalone ISI/DSI
 *  unit fixtures can include it without the emulator.
 */
#ifndef NK_KDP_IDENTITY_H
#define NK_KDP_IDENTITY_H

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum NsNkKdpMode : uint8_t {
	NS_NK_KDP_MODE_UNRESOLVED = 0,
	NS_NK_KDP_MODE_IDENTITY   = 1,   /* default */
	NS_NK_KDP_MODE_FROM_SDR1  = 2    /* NS_NK_KDP_FROM_SDR1=1: pre-identity behaviour */
};

enum NsNkIdentitySource : uint8_t {
	NS_NK_ID_SRC_NONE = 0,
	NS_NK_ID_SRC_FIRST_SDR1,      /* the kernel's boot-time SDR1 install */
	NS_NK_ID_SRC_RELOCATION,      /* SPRG0-vouched relocation */
	NS_NK_ID_SRC_FOLLOW,          /* provisional/ambiguous: followed SDR1 like the old code */
	NS_NK_ID_SRC_SNAPSHOT,        /* restored from a snapshot's published live KDP */
	NS_NK_ID_SRC_FIXTURE          /* opcode-harness fixture declaration */
};

enum NsNkSdr1Class : uint8_t {
	NS_NK_SDR1_PRE_IDENTITY = 0,  /* no identity, derived KDP unusable: legacy */
	NS_NK_SDR1_ESTABLISHED,
	NS_NK_SDR1_KERNEL,
	NS_NK_SDR1_KERNEL_RETURN,
	NS_NK_SDR1_FOREIGN,
	NS_NK_SDR1_RELOCATED,
	NS_NK_SDR1_PROVISIONAL_FOLLOW,
	NS_NK_SDR1_AMBIGUOUS_FOLLOW,
	NS_NK_SDR1_ESCAPE,
	NS_NK_SDR1_RELOCATED_LATE     /* reconcile: an earlier foreign write was the kernel's */
};

struct NsNkKdpIdentity {
	uint32_t kdp;            /* 0 = no identity (legacy SDR1 derivation) */
	uint64_t published_kernel; /* host readers access only via atomic helpers */
	uint32_t kernel_sdr1;    /* last kernel-context SDR1; 0 = unknown (snapshot taken in a foreign context) */
	uint32_t generation;     /* monotonic across reset_boot; bumps on every (re)establishment */
	uint8_t  source;
	uint8_t  corroborated;   /* SPRG0 == kdp has been observed */
	uint8_t  mode;
	uint8_t  foreign_active; /* the last observed SDR1 was a foreign context */
	uint8_t  late_pending;   /* a late reconciliation moved kdp; the emulator's
	                          * EDP-frame / alias checks have not run for it yet */
	uint64_t foreign_writes;
	uint64_t kernel_returns;
	uint64_t relocations;
	uint64_t follows;
	uint64_t escape_writes;
	uint32_t rare_receipts;  /* bounded receipt budget for rare classes */
};

inline NsNkKdpIdentity &ns_nk_kdp_identity_state()
{
	static NsNkKdpIdentity s = {};
	return s;
}

static inline uint32_t ns_nk_kdp_derive(uint32_t sdr1)
{
	const uint32_t htab = sdr1 & 0xFFFF0000u;
	return htab >= 0x2000u ? htab - 0x2000u : 0u;
}

/* CPU owns the mutable identity. Host readers must never combine the HTAB
 * of one kernel generation with another generation's descriptor table. */
struct NsNkKernelMap {
	uint32_t kernel_sdr1, kdp;
	bool accepts(uint32_t captured_sdr1) const {
		return !kdp || (kernel_sdr1 && captured_sdr1 == kernel_sdr1);
	}
};

static inline void ns_nk_publish_kernel(NsNkKdpIdentity &s)
{
	const uint64_t pair = s.mode == NS_NK_KDP_MODE_FROM_SDR1 ? 0 :
	                      (uint64_t(s.kernel_sdr1) << 32) | s.kdp;
	__atomic_store_n(&s.published_kernel, pair, __ATOMIC_RELEASE);
}

static inline NsNkKernelMap ns_nk_read_kernel(const NsNkKdpIdentity &s)
{
	const uint64_t pair = __atomic_load_n(&s.published_kernel, __ATOMIC_ACQUIRE);
	return {uint32_t(pair >> 32), uint32_t(pair)};
}

/* -1 = refused, 0 = identity (default), 1 = derive from current SDR1. Only the
 * empty/unset value, "0" and "1" are accepted so a typo cannot silently pick
 * an arm. */
static inline int ns_nk_kdp_from_sdr1_parse(const char *v)
{
	if (v == NULL || *v == '\0' || strcmp(v, "0") == 0) return 0;
	if (strcmp(v, "1") == 0) return 1;
	return -1;
}

static inline uint8_t ns_nk_kdp_mode(NsNkKdpIdentity &s)
{
	if (__builtin_expect(s.mode == NS_NK_KDP_MODE_UNRESOLVED, 0)) {
		const char *v = getenv("NS_NK_KDP_FROM_SDR1");
		const int p = ns_nk_kdp_from_sdr1_parse(v);
		if (p < 0) {
			/* main() refuses this before any CPU runs; reaching it here means a
			 * standalone consumer skipped that check.  Fail closed. */
			fprintf(stderr, "[NK-KDP] REFUSED NS_NK_KDP_FROM_SDR1=%s (accepted: 0, 1)\n", v);
			exit(2);
		}
		s.mode = p ? NS_NK_KDP_MODE_FROM_SDR1 : NS_NK_KDP_MODE_IDENTITY;
		if (p)
			fprintf(stderr, "[NK-KDP] ESCAPE NS_NK_KDP_FROM_SDR1=1: KDP derives from the CURRENT "
			        "SDR1 on every read (pre-identity behaviour, A/B only)\n");
	}
	return s.mode;
}

/* Boot geometry: a KDP page must lie inside guest RAM.  ram_size==0 means the
 * caller has no RAM geometry (opcode harness); the check is then skipped and
 * the receipt says geometry=unknown. */
static inline bool ns_nk_kdp_geometry_ok(uint32_t kdp, uint32_t ram_base, uint32_t ram_size)
{
	if (kdp == 0) return false;
	if (ram_size == 0) return true;
	return kdp >= ram_base + 0x1000u &&
	       (uint64_t)kdp + 0x1000u <= (uint64_t)ram_base + (uint64_t)ram_size;
}

static inline void ns_nk_identity_establish(NsNkKdpIdentity &s, uint32_t kdp, uint32_t sdr1,
                                            uint8_t source, bool corroborated)
{
	s.kdp = kdp;
	s.kernel_sdr1 = sdr1;
	ns_nk_publish_kernel(s);
	s.generation++;
	s.source = source;
	s.corroborated = corroborated ? 1u : 0u;
	s.foreign_active = 0;
}

/* Classify one SDR1 write (call after the register is updated, with the SPRG0
 * value current at the write) and update the identity. */
static inline NsNkSdr1Class ns_nk_identity_note_sdr1(NsNkKdpIdentity &s, uint32_t sdr1,
                                                     uint32_t sprg0, uint32_t ram_base,
                                                     uint32_t ram_size)
{
	if (ns_nk_kdp_mode(s) == NS_NK_KDP_MODE_FROM_SDR1) {
		s.escape_writes++;
		return NS_NK_SDR1_ESCAPE;
	}
	const uint32_t d = ns_nk_kdp_derive(sdr1);
	const bool d_ok = ns_nk_kdp_geometry_ok(d, ram_base, ram_size);
	if (s.kdp == 0) {
		if (!d_ok)
			return NS_NK_SDR1_PRE_IDENTITY;
		ns_nk_identity_establish(s, d, sdr1, NS_NK_ID_SRC_FIRST_SDR1, sprg0 == d);
		return NS_NK_SDR1_ESTABLISHED;
	}
	if (d == s.kdp) {
		s.kernel_sdr1 = sdr1;
		ns_nk_publish_kernel(s);
		if (sprg0 == s.kdp) s.corroborated = 1;
		if (s.foreign_active) {
			s.foreign_active = 0;
			s.kernel_returns++;
			return NS_NK_SDR1_KERNEL_RETURN;
		}
		return NS_NK_SDR1_KERNEL;
	}
	if (sprg0 == s.kdp) {
		s.corroborated = 1;
		s.foreign_active = 1;
		s.foreign_writes++;
		return NS_NK_SDR1_FOREIGN;
	}
	if (d_ok && sprg0 == d) {
		ns_nk_identity_establish(s, d, sdr1, NS_NK_ID_SRC_RELOCATION, true);
		s.relocations++;
		return NS_NK_SDR1_RELOCATED;
	}
	const NsNkSdr1Class cls = s.corroborated ? NS_NK_SDR1_AMBIGUOUS_FOLLOW
	                                         : NS_NK_SDR1_PROVISIONAL_FOLLOW;
	s.follows++;
	if (d_ok) {
		ns_nk_identity_establish(s, d, sdr1, NS_NK_ID_SRC_FOLLOW, false);
	} else {
		/* Nothing usable to follow: drop to the legacy derivation, exactly what
		 * the pre-identity accessor returned for this SDR1. */
		s.kdp = 0;
		s.kernel_sdr1 = 0;
		ns_nk_publish_kernel(s);
		s.source = NS_NK_ID_SRC_NONE;
		s.corroborated = 0;
		s.foreign_active = 0;
	}
	return cls;
}

/* Late reconciliation (see header): while a foreign SDR1 is active, SPRG0 now
 * naming that SDR1's derived KDP means the earlier "foreign" write was a kernel
 * install in Init.s order.  Promote it.  `sdr1` is the SDR1 that was current
 * when that SPRG0 value was observed.  Returns true on promotion.  Geometry is
 * checked only when the caller knows it (ram_size != 0); the ISI/DSI units instead
 * authenticate a full writable RAM page before invoking this helper. */
static inline bool ns_nk_identity_reconcile(NsNkKdpIdentity &s, uint32_t sdr1, uint32_t sprg0,
                                            uint32_t ram_base, uint32_t ram_size)
{
	if (__builtin_expect(!s.foreign_active, 1))
		return false;
	if (s.mode != NS_NK_KDP_MODE_IDENTITY || s.kdp == 0)
		return false;
	const uint32_t d = ns_nk_kdp_derive(sdr1);
	if (d == 0 || d == s.kdp || sprg0 != d || !ns_nk_kdp_geometry_ok(d, ram_base, ram_size))
		return false;
	ns_nk_identity_establish(s, d, sdr1, NS_NK_ID_SRC_RELOCATION, true);
	s.relocations++;
	s.late_pending = 1;
	return true;
}

/* The KDP every kernel-data consumer should read for an access made while
 * `sdr1` is current.  0 = no KDP derivable (callers map that to the forge). */
static inline uint32_t ns_nk_identity_kdp_for(uint32_t sdr1)
{
	NsNkKdpIdentity &s = ns_nk_kdp_identity_state();
	if (ns_nk_kdp_mode(s) == NS_NK_KDP_MODE_FROM_SDR1 || s.kdp == 0)
		return ns_nk_kdp_derive(sdr1);
	return s.kdp;
}

/* True when `sdr1` is the kernel's own translation context (or no identity is
 * known, which keeps the pre-identity behaviour).  Mac OS-specific structures
 * that pair KDP tables with the CURRENT HTAB (FlatPageList HLE, WP3 seals) are
 * only meaningful here. */
static inline bool ns_nk_identity_kernel_context(uint32_t sdr1)
{
	NsNkKdpIdentity &s = ns_nk_kdp_identity_state();
	if (ns_nk_kdp_mode(s) == NS_NK_KDP_MODE_FROM_SDR1 || s.kdp == 0)
		return true;
	return ns_nk_kdp_derive(sdr1) == s.kdp;
}

/* Exception-realm admission for the canonical ISI/DSI routes: the kernel's own
 * pointer (SPRG0) must name the KDP the route reads.  The SDR1-derived form is
 * the original rule; the identity form admits the same kernel under a foreign
 * SDR1.  Returns the admitted KDP or 0. */
static inline uint32_t ns_nk_identity_route_kdp(uint32_t sdr1, uint32_t sprg0)
{
	const uint32_t d = ns_nk_kdp_derive(sdr1);
	if (d != 0 && sprg0 == d)
		return d;
	NsNkKdpIdentity &s = ns_nk_kdp_identity_state();
	if (ns_nk_kdp_mode(s) == NS_NK_KDP_MODE_FROM_SDR1 || s.kdp == 0)
		return 0;
	return sprg0 == s.kdp ? s.kdp : 0;
}

/* Restart: the next NanoKernel generation must establish its own identity.
 * The generation counter and mode survive so receipts stay ordered. */
static inline void ns_nk_identity_reset_boot(NsNkKdpIdentity &s)
{
	s.kdp = 0;
	s.kernel_sdr1 = 0;
	ns_nk_publish_kernel(s);
	s.source = NS_NK_ID_SRC_NONE;
	s.corroborated = 0;
	s.foreign_active = 0;
	s.late_pending = 0;
	s.rare_receipts = 0;
}

/* Snapshot restore / fixtures: declare a known identity.  current_sdr1 is the
 * restored architectural SDR1; when it is not the kernel's context the kernel
 * SDR1 itself is unknown (0) and the identity starts foreign-active. */
static inline void ns_nk_identity_seed(NsNkKdpIdentity &s, uint32_t kdp, uint32_t current_sdr1,
                                       uint32_t sprg0, uint8_t source)
{
	(void)ns_nk_kdp_mode(s);
	const bool kernel = ns_nk_kdp_derive(current_sdr1) == kdp;
	ns_nk_identity_establish(s, kdp, kernel ? current_sdr1 : 0u, source, sprg0 == kdp);
	s.foreign_active = kernel ? 0 : 1;
}

static inline const char *ns_nk_sdr1_class_name(NsNkSdr1Class c)
{
	switch (c) {
	case NS_NK_SDR1_PRE_IDENTITY:       return "pre-identity";
	case NS_NK_SDR1_ESTABLISHED:        return "established";
	case NS_NK_SDR1_KERNEL:             return "kernel";
	case NS_NK_SDR1_KERNEL_RETURN:      return "kernel-return";
	case NS_NK_SDR1_FOREIGN:            return "foreign";
	case NS_NK_SDR1_RELOCATED:          return "relocated";
	case NS_NK_SDR1_PROVISIONAL_FOLLOW: return "provisional-follow";
	case NS_NK_SDR1_AMBIGUOUS_FOLLOW:   return "ambiguous-follow";
	case NS_NK_SDR1_ESCAPE:             return "escape";
	case NS_NK_SDR1_RELOCATED_LATE:     return "relocated-late";
	}
	return "?";
}

static inline const char *ns_nk_identity_source_name(uint8_t src)
{
	switch (src) {
	case NS_NK_ID_SRC_NONE:       return "none";
	case NS_NK_ID_SRC_FIRST_SDR1: return "first-sdr1";
	case NS_NK_ID_SRC_RELOCATION: return "relocation";
	case NS_NK_ID_SRC_FOLLOW:     return "follow";
	case NS_NK_ID_SRC_SNAPSHOT:   return "snapshot";
	case NS_NK_ID_SRC_FIXTURE:    return "fixture";
	}
	return "?";
}

/* Bounded receipts.  class=kernel (a same-KDP rewrite) and pre-identity writes
 * print nothing.  Frequent classes (foreign, kernel-return, escape) print
 * their first 8 events and then only at powers of two, so a guest that flips
 * contexts on every call cannot flood the log; the count in each line keeps
 * the total readable.  Rare classes share a 32-line budget per boot.
 * Returns true when a line was printed. */
static inline bool ns_nk_identity_receipt_due(uint64_t n)
{
	return n <= 8u || (n & (n - 1u)) == 0u;
}

/* live_kdp is what the CONSUMERS read after the event (ns_nk_live_kdp_base,
 * which also folds in NS_M18_NK_KDP_LIVE and the forge fallback); the tests
 * assert it, so a regression in the accessor itself cannot pass on identity
 * state alone. */
static inline bool ns_nk_identity_receipt(FILE *out, NsNkKdpIdentity &s, NsNkSdr1Class c,
                                          uint32_t pc, uint32_t before, uint32_t sdr1,
                                          uint32_t sprg0, uint32_t ram_size, uint32_t live_kdp)
{
	uint64_t n = 0;
	switch (c) {
	case NS_NK_SDR1_PRE_IDENTITY:
	case NS_NK_SDR1_KERNEL:
		return false;
	case NS_NK_SDR1_FOREIGN:       n = s.foreign_writes; break;
	case NS_NK_SDR1_KERNEL_RETURN: n = s.kernel_returns; break;
	case NS_NK_SDR1_ESCAPE:
		if (sdr1 == before) return false;
		n = s.escape_writes;
		break;
	default:
		if (s.rare_receipts >= 32u) return false;
		s.rare_receipts++;
		n = 1;
		break;
	}
	if (!ns_nk_identity_receipt_due(n))
		return false;
	if (c == NS_NK_SDR1_ESCAPE) {
		fprintf(out, "[NK-KDP] SDR1 class=escape #%llu pc=%08x sdr1=%08x kdp=%08x (derived) "
		        "live_kdp=%08x\n", (unsigned long long)n, pc, sdr1, ns_nk_kdp_derive(sdr1), live_kdp);
		return true;
	}
	fprintf(out,
	        "[NK-KDP] SDR1 class=%s #%llu pc=%08x before=%08x sdr1=%08x derived=%08x sprg0=%08x "
	        "identity_kdp=%08x kernel_sdr1=%08x gen=%u source=%s corroborated=%u geometry=%s "
	        "live_kdp=%08x\n",
	        ns_nk_sdr1_class_name(c), (unsigned long long)n, pc, before, sdr1,
	        ns_nk_kdp_derive(sdr1), sprg0, s.kdp, s.kernel_sdr1, s.generation,
	        ns_nk_identity_source_name(s.source), s.corroborated,
	        ram_size ? "ram" : "unknown", live_kdp);
	return true;
}

#endif /* NK_KDP_IDENTITY_H */
