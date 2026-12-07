#ifndef NS_HOST_SUBPAGE_ALIAS_H
#define NS_HOST_SUBPAGE_ALIAS_H
/*
 * #2041: plan a shared-backing host alias (mach_vm_remap copy=FALSE) against the
 * HOST page size before any site issues it.
 *
 * WHY (technical): on Apple Silicon the host page is 16 KiB.  Measured on macOS 27
 * (26A428, the remap4k probe in #2041): mach_vm_remap with a 4 KiB size rounds BOTH
 * source and destination down to 16 KiB, aliases the whole 16 KiB granule, and returns
 * the rounded destination.  When source and destination sit at different offsets inside
 * their granules, the requested 4 KiB lands on the WRONG sibling page.  The kernel does
 * not refuse; it silently widens.  test_host_subpage_alias pins that behaviour on the
 * build host so a future kernel change is visible.
 * WHY (plain): a site that meant to share one 4 KiB guest page was also sharing three
 * neighbouring guest pages, and could share the wrong page entirely.  Writes through
 * either view then land in memory the site never meant to touch.
 *
 * The planner is pure arithmetic so the refusal rule is unit-tested without Mach:
 *   EXACT  - size, source and destination are all host-page multiples: issue as asked.
 *   WIDEN  - the caller explicitly admitted widening AND source and destination share
 *            their in-granule offset, so the widened map keeps every requested byte on
 *            its intended partner.  The plan names the collateral, the bytes mapped
 *            beyond the request, so the caller can account for them.
 *   REFUSE - everything else.  The caller must NOT call mach_vm_remap.
 * WHAT THIS DOES NOT ESTABLISH: that a WIDEN plan is safe.  Safety of the collateral is
 * the admitting site's claim to make and to justify (see ns_m18_irp_alias).  It also
 * says nothing about mach_vm_map/mmap callers, which #2041 did not audit.
 */
#include <stdint.h>

enum NsSubpageAliasVerdict {
	NS_SUBPAGE_ALIAS_EXACT = 0,
	NS_SUBPAGE_ALIAS_WIDEN = 1,
	NS_SUBPAGE_ALIAS_REFUSE = 2
};

enum NsSubpageAliasReason {
	NS_SUBPAGE_ALIAS_OK = 0,
	NS_SUBPAGE_ALIAS_BAD_HOST_PAGE,    /* 0 or not a power of two */
	NS_SUBPAGE_ALIAS_ZERO_SIZE,
	NS_SUBPAGE_ALIAS_WRAP,             /* src or dst + size wraps 64 bits */
	NS_SUBPAGE_ALIAS_SUBPAGE_SIZE,     /* size < host page, widening not admitted */
	NS_SUBPAGE_ALIAS_MISALIGNED,       /* src/dst/size not host-page multiples, widening not admitted */
	NS_SUBPAGE_ALIAS_OFFSET_MISMATCH   /* widening admitted, but it would map the wrong sibling */
};

static inline const char *NsSubpageAliasReasonName(NsSubpageAliasReason r)
{
	switch (r) {
	case NS_SUBPAGE_ALIAS_OK:              return "ok";
	case NS_SUBPAGE_ALIAS_BAD_HOST_PAGE:   return "bad-host-page";
	case NS_SUBPAGE_ALIAS_ZERO_SIZE:       return "zero-size";
	case NS_SUBPAGE_ALIAS_WRAP:            return "wrap";
	case NS_SUBPAGE_ALIAS_SUBPAGE_SIZE:    return "size-below-host-page";
	case NS_SUBPAGE_ALIAS_MISALIGNED:      return "not-host-page-aligned";
	case NS_SUBPAGE_ALIAS_OFFSET_MISMATCH: return "in-page-offset-mismatch(wrong-sibling)";
	}
	return "unknown";
}

struct NsSubpageAliasPlan {
	NsSubpageAliasVerdict verdict;
	NsSubpageAliasReason reason;
	/* The remap to issue (valid for EXACT and WIDEN). */
	uint64_t src, dst, size;
	/* Collateral in DESTINATION space: [pre_lo, req_dst) and [req_end, post_hi).
	 * Both empty for EXACT and REFUSE. */
	uint64_t pre_lo, req_dst, req_end, post_hi;
};

static inline NsSubpageAliasPlan NsSubpageAliasPlanFor(uint64_t src, uint64_t dst,
	uint64_t size, uint64_t host_page, bool allow_widen)
{
	NsSubpageAliasPlan p = {};
	p.verdict = NS_SUBPAGE_ALIAS_REFUSE;
	p.req_dst = p.pre_lo = dst;
	p.req_end = p.post_hi = dst + size;
	if (host_page == 0 || (host_page & (host_page - 1)) != 0) {
		p.reason = NS_SUBPAGE_ALIAS_BAD_HOST_PAGE;
		return p;
	}
	if (size == 0) {
		p.reason = NS_SUBPAGE_ALIAS_ZERO_SIZE;
		return p;
	}
	if (src + size < src || dst + size < dst) {
		p.reason = NS_SUBPAGE_ALIAS_WRAP;
		p.req_end = p.post_hi = dst;
		return p;
	}
	const uint64_t mask = host_page - 1;
	if ((src & mask) == 0 && (dst & mask) == 0 && (size & mask) == 0) {
		p.verdict = NS_SUBPAGE_ALIAS_EXACT;
		p.reason = NS_SUBPAGE_ALIAS_OK;
		p.src = src;
		p.dst = dst;
		p.size = size;
		return p;
	}
	if (!allow_widen) {
		p.reason = size < host_page ? NS_SUBPAGE_ALIAS_SUBPAGE_SIZE
		                            : NS_SUBPAGE_ALIAS_MISALIGNED;
		return p;
	}
	/* Widening keeps byte k of the request on byte k of the source only when both
	 * sit at the same offset inside their granules.  Otherwise the kernel's rounding
	 * would pair the request with a different sibling page: refuse. */
	if ((src & mask) != (dst & mask)) {
		p.reason = NS_SUBPAGE_ALIAS_OFFSET_MISMATCH;
		return p;
	}
	const uint64_t lo = dst & ~mask;
	const uint64_t end = dst + size;
	const uint64_t hi = (end + mask) & ~mask;
	if (hi < end) {                    /* round-up wrapped */
		p.reason = NS_SUBPAGE_ALIAS_WRAP;
		return p;
	}
	p.verdict = NS_SUBPAGE_ALIAS_WIDEN;
	p.reason = NS_SUBPAGE_ALIAS_OK;
	p.src = src & ~mask;
	p.dst = lo;
	p.size = hi - lo;
	p.pre_lo = lo;
	p.post_hi = hi;
	return p;
}

/* A site that admits WIDEN bounds it with a guest-space window: the widened
 * destination, translated back to guest addresses, must lie inside [win_lo, win_hi).
 * EXACT always fits; REFUSE never does.  guest_dst/host_dst name the same byte. */
static inline bool NsSubpageAliasPlanFitsGuestWindow(const NsSubpageAliasPlan &p,
	uint32_t guest_dst, uint64_t host_dst, uint32_t win_lo, uint32_t win_hi)
{
	if (p.verdict == NS_SUBPAGE_ALIAS_REFUSE)
		return false;
	if (p.verdict == NS_SUBPAGE_ALIAS_EXACT)
		return true;
	const uint64_t below = host_dst - p.dst;          /* WIDEN: p.dst <= host_dst */
	if (below > guest_dst)
		return false;
	const uint64_t g_lo = (uint64_t)guest_dst - below;
	return g_lo >= win_lo && g_lo + p.size <= (uint64_t)win_hi;
}

#if defined(__APPLE__)
/* ---- The guarded remap (#2041).  Header-only so the unit test drives the exact code the
 * emulator runs; sheepshaver_glue.cpp wraps it as ns_alias_remap_guarded(). ---- */
#include <stdio.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>

enum NsAliasRemapOutcome { NS_ALIAS_REMAPPED = 0, NS_ALIAS_REFUSED, NS_ALIAS_FAILED };

/* One receipt per (site, kind); the sites are one-shot, but a refusal must not repeat
 * if a caller re-enters.  Sites are compared by pointer: pass string literals. */
struct NsAliasReceiptLog {
	const char *site[16];
	int kind[16];
	unsigned n;
};

static inline bool NsAliasReceiptOnce(NsAliasReceiptLog *log, const char *site, int kind)
{
	if (!log)
		return true;
	for (unsigned i = 0; i < log->n; ++i)
		if (log->site[i] == site && log->kind[i] == kind)
			return false;
	if (log->n < 16) {
		log->site[log->n] = site;
		log->kind[log->n] = kind;
		++log->n;
	}
	return true;
}

/* Issue a shared-backing alias only when the plan allows it.
 *   guard_enabled=false : pre-#2041 behaviour, remap exactly as asked (GUARD-OFF receipt).
 *   EXACT               : remap as asked (EXACT receipt).
 *   WIDEN               : only with allow_widen AND the widened guest destination inside
 *                         [win_lo, win_hi); remap the whole granule (WIDENED receipt,
 *                         naming the collateral).
 *   anything else       : REFUSED receipt; mach_vm_remap is NOT called.
 * guest_dst/guest_src name the same bytes as dst/src and are used for receipts and the
 * window only; the plan is computed on the host addresses, which are what the kernel
 * rounds. */
static inline NsAliasRemapOutcome NsAliasRemapGuarded(FILE *out, NsAliasReceiptLog *log,
	bool guard_enabled, uint64_t host_page, const char *site,
	uint32_t guest_dst, mach_vm_address_t dst, uint32_t guest_src, mach_vm_address_t src,
	mach_vm_size_t size, bool allow_widen, uint32_t win_lo, uint32_t win_hi,
	NsSubpageAliasPlan *plan_out, kern_return_t *kr_out)
{
	NsSubpageAliasPlan plan;
	if (!guard_enabled) {
		plan = NsSubpageAliasPlan();
		plan.verdict = NS_SUBPAGE_ALIAS_EXACT;
		plan.reason = NS_SUBPAGE_ALIAS_OK;
		plan.src = src; plan.dst = dst; plan.size = size;
		plan.pre_lo = plan.req_dst = dst;
		plan.req_end = plan.post_hi = dst + size;
		if (out && NsAliasReceiptOnce(log, site, 100))
			fprintf(out, "[ALIAS-SUBPAGE] GUARD-OFF site=%s dst=%08x src=%08x size=0x%llx "
			        "host_page=0x%llx (NS_M18_ALIAS_SUBPAGE_GUARD=0: remap issued as "
			        "requested; the kernel may widen it)\n", site, guest_dst, guest_src,
			        (unsigned long long)size, (unsigned long long)host_page);
	} else {
		plan = NsSubpageAliasPlanFor(src, dst, size, host_page, allow_widen);
	}
	const char *window_refusal = NULL;
	uint32_t g_lo = guest_dst, g_hi = guest_dst + (uint32_t)size, g_src_lo = guest_src;
	if (plan.verdict == NS_SUBPAGE_ALIAS_WIDEN) {
		g_lo = guest_dst - (uint32_t)(dst - plan.dst);
		g_hi = g_lo + (uint32_t)plan.size;
		g_src_lo = guest_src - (uint32_t)(src - plan.src);
		if (!NsSubpageAliasPlanFitsGuestWindow(plan, guest_dst, dst, win_lo, win_hi))
			window_refusal = "widened-range-outside-admitted-window";
	}
	if (plan.verdict == NS_SUBPAGE_ALIAS_REFUSE || window_refusal) {
		if (out && NsAliasReceiptOnce(log, site, NS_SUBPAGE_ALIAS_REFUSE))
			fprintf(out, "[ALIAS-SUBPAGE] REFUSED site=%s dst=%08x src=%08x size=0x%llx "
			        "host_page=0x%llx reason=%s -- no mach_vm_remap issued\n",
			        site, guest_dst, guest_src, (unsigned long long)size,
			        (unsigned long long)host_page,
			        window_refusal ? window_refusal : NsSubpageAliasReasonName(plan.reason));
		if (window_refusal)
			plan.verdict = NS_SUBPAGE_ALIAS_REFUSE;
		if (plan_out) *plan_out = plan;
		if (kr_out) *kr_out = KERN_INVALID_ARGUMENT;
		return NS_ALIAS_REFUSED;
	}
	mach_vm_address_t map_dst = (mach_vm_address_t)plan.dst;
	vm_prot_t cur = 0, mx = 0;
	const kern_return_t kr = mach_vm_remap(
		mach_task_self(), &map_dst, (mach_vm_size_t)plan.size, 0,
		VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, mach_task_self(),
		(mach_vm_address_t)plan.src, FALSE /* share backing */, &cur, &mx, VM_INHERIT_NONE);
	if (plan_out) *plan_out = plan;
	if (kr_out) *kr_out = kr;
	if (kr != KERN_SUCCESS)
		return NS_ALIAS_FAILED;
	if (!out)
		return NS_ALIAS_REMAPPED;
	if (plan.verdict == NS_SUBPAGE_ALIAS_WIDEN) {
		if (NsAliasReceiptOnce(log, site, NS_SUBPAGE_ALIAS_WIDEN))
			fprintf(out, "[ALIAS-SUBPAGE] WIDENED site=%s requested=[%08x,%08x)<-%08x "
			        "mapped=[%08x,%08x)<-%08x host_page=0x%llx "
			        "collateral=[%08x,%08x)+[%08x,%08x) admitted=[%08x,%08x)\n",
			        site, guest_dst, guest_dst + (uint32_t)size, guest_src,
			        g_lo, g_hi, g_src_lo, (unsigned long long)host_page,
			        g_lo, guest_dst, guest_dst + (uint32_t)size, g_hi, win_lo, win_hi);
	} else if (guard_enabled && NsAliasReceiptOnce(log, site, NS_SUBPAGE_ALIAS_EXACT)) {
		fprintf(out, "[ALIAS-SUBPAGE] EXACT site=%s dst=%08x src=%08x size=0x%llx "
		        "host_page=0x%llx\n", site, guest_dst, guest_src,
		        (unsigned long long)size, (unsigned long long)host_page);
	}
	return NS_ALIAS_REMAPPED;
}
#endif /* __APPLE__ */

#endif
