/*
 *  hle_guest_span.cpp - #1958: per-site resolve-or-refuse for guest pointers
 *  read by HLE handlers.  Contract, modes and limits: hle_guest_span.h.
 *
 *  Deliberately light on dependencies (stdint/stdio plus two headers of pure
 *  declarations) so tools/test_hle_guest_span.py can compile this file
 *  unchanged against a mock vm_guest_buffer_host_ex() and exercise the refusal
 *  paths offline.  Do not pull cpu_emulation.h in here.
 */

#include <stdint.h>
#include <stdio.h>

#include "vm_guest_buffer.h"
#include "hle_guest_span.h"

/* The end of RAM, for the above-RAM counters only; nothing here decides on it.
 * Defined in main_unix.cpp (declared there as uint32, the same 32-bit type). */
extern uint32_t RAMBase;
extern uint32_t RAMSize;

/* Per-site witness budgets.  FIRST prints the opening answers whatever they
 * were, so an armed site that is simply quiet can be told from one that never
 * ran; REFUSALS is a separate reserve so the interesting event is not starved
 * by successes ahead of it (the #1772 [RSRC-CHECKLOAD] two-budget shape).  Kept
 * small on purpose: fe75 alone arrives 149-273 times per VM-on desktop run, and
 * DiskPrime thousands of times on a VM-off boot. */
#define NS_HLE_WITNESS_FIRST    4
#define NS_HLE_WITNESS_REFUSALS 8

struct ns_hle_site_stats {
	unsigned long long calls;
	unsigned long long served;
	unsigned long long translated;     /* served through the paged-MMU slow path */
	unsigned long long refused;
	unsigned long long above_ram;      /* addr itself at or past the end of RAM   */
	unsigned long long above_ram_served;
	unsigned long long pagewise;       /* fields_ok calls that needed the per-page retry */
	/* Witness lines SPENT so far, compared against the NS_HLE_WITNESS_* limits.
	 * #2017 (d): these used to be remaining budgets set by a lazy init whose
	 * "benign race" was not benign -- a second thread still inside the init loop
	 * could store the full budget back over units the first thread had already
	 * spent, so a site could print more than its bound.  Counting UP from the
	 * zero every static starts with needs no initialiser at all, so there is no
	 * init to race. */
	int witness_first_spent;
	int witness_refusals_spent;
};

static ns_hle_site_stats g_sites[NS_HLE_SITE_COUNT];

static const char *const k_site_names[] = {
	"extfs-comm-pb",
	"extfs-volmount-info",
	"extfs-hfs-pb",
	"extfs-name-in",
	"extfs-name-out",
	"extfs-iobuf",
	"extfs-volparms",
	"extfs-fcb",
	"extfs-wdcb",
	"extfs-vcb",
	"disk-prime-buf",
	"cdrom-prime-buf",
	"sony-prime-buf",
	"extfs-comm-stack",
	"extfs-hfs-stack",
	"adb-op-block",
	"adb-op-buf",
	"emulop-stack",
	"scrap-put-buf",
	"debug-str",
	"audio-source-out",
	"audio-info-out",
	"audio-info-list",
	"sony-control-buf",
	"sony-status-buf",
	"extfs-icon",
	"checkload-native",
	"checkload-emulop",
	"video-control-param",
	"video-status-param",
	"video-set-entries",
	"video-get-entries",
	"video-gamma-user",
	"video-gamma-table",
	"video-cursor-rec",
	"video-cursor-data",
	"video-vpblock",
	"e2e-observer",
	"ui-snapshot",
	"audio-native-descriptor",
	"audio-native-samples",
	"audio-interrupt-state",
	"audio-interrupt-descriptor",
	"audio-interrupt-samples",
	"scrap-import-fill",
	"soundin-pb",
	"soundin-buf",
	"soundin-info-buf",
	"soundin-info-list",
	"webcam-param",
	"webcam-buf",
	"xpram-buf",
	"scsi-stack",
	"scsi-cdb",
	"scsi-tib",
	"scsi-buf",
	"audio-params",
	"guest-agent-buf",
	"video-import-table",
	"video-pb",
	"video-driver-init",
	"serial-dce",
	"serial-pb",
	"serial-buf",
	"cdrom-toc-buf",
	"cdrom-status-buf",
};
/* One name per enum value: an unnamed site would print "(null)" in every
 * witness, and a reader grepping for it would find nothing (#1967). */
static_assert(sizeof(k_site_names) / sizeof(k_site_names[0]) == NS_HLE_SITE_COUNT,
              "k_site_names must name every NS_HLE_SITE_* id, in enum order");

const char *ns_hle_site_name(int site)
{
	if (site < 0 || site >= NS_HLE_SITE_COUNT)
		return "unknown";
	return k_site_names[site];
}

/* Spend one witness line if fewer than `limit` have been spent; 1 when one was
 * available.  A CAS loop rather than fetch_add so the counter stops AT the limit
 * and can never wrap into "unlimited". */
static int ns_hle_take(int *spent, int limit)
{
	int v = __atomic_load_n(spent, __ATOMIC_RELAXED);
	while (v < limit) {
		if (__atomic_compare_exchange_n(spent, &v, v + 1, false,
		                                __ATOMIC_RELAXED, __ATOMIC_RELAXED))
			return 1;
	}
	return 0;
}

static inline int ns_hle_above_ram(uint32_t addr)
{
	return (uint64_t)addr >= (uint64_t)RAMBase + (uint64_t)RAMSize;
}

/* Count one site-level answer and print a bounded witness.  `mode` is "span"
 * or "fields"; reason/pa/arch are the (first failing, or whole-span) helper
 * answer so a refusal names WHY, exactly as [EXTFS-ICON] and [RSRC-CHECKLOAD]
 * do.  pa=0 means "not resolved", not physical address zero. */
static void ns_hle_note(int site, const char *mode, uint32_t addr, uint32_t len,
                        int ok, int reason, uint32_t pa, int arch, int pagewise,
                        int witness)
{
	ns_hle_site_stats *s = &g_sites[site];
	const unsigned long long n = __atomic_add_fetch(&s->calls, 1, __ATOMIC_RELAXED);
	const int above = ns_hle_above_ram(addr);
	if (ok) {
		__atomic_fetch_add(&s->served, 1, __ATOMIC_RELAXED);
		if (reason == VMGB_SERVED_TRANSLATED)
			__atomic_fetch_add(&s->translated, 1, __ATOMIC_RELAXED);
	} else {
		__atomic_fetch_add(&s->refused, 1, __ATOMIC_RELAXED);
	}
	if (above) {
		__atomic_fetch_add(&s->above_ram, 1, __ATOMIC_RELAXED);
		if (ok)
			__atomic_fetch_add(&s->above_ram_served, 1, __ATOMIC_RELAXED);
	}
	if (pagewise)
		__atomic_fetch_add(&s->pagewise, 1, __ATOMIC_RELAXED);

	if (!witness)
		return;	/* count-only site: the caller prints its own witness */
	int print = ns_hle_take(&s->witness_first_spent, NS_HLE_WITNESS_FIRST);
	if (!print && !ok)
		print = ns_hle_take(&s->witness_refusals_spent, NS_HLE_WITNESS_REFUSALS);
	if (print) {
		fprintf(stderr, "[HLE-GUEST-SPAN] site=%s mode=%s addr=%08x len=%u verdict=%s "
		        "reason=%s pa=%08x arch=%d pagewise=%d n=%llu\n",
		        ns_hle_site_name(site), mode, (unsigned)addr, (unsigned)len,
		        ok ? "SERVED" : "REFUSED", vm_guest_buffer_reason_name(reason),
		        (unsigned)pa, arch, pagewise, n);
		fflush(stderr);
	}
}

uint8_t *ns_hle_guest_span_access(int site, uint32_t addr, uint32_t len, int access)
{
	if (site < 0 || site >= NS_HLE_SITE_COUNT)
		return NULL;	/* a programming error; fail closed rather than index out of range */
	int reason = VMGB_REFUSED_ZERO_LEN;
	uint32_t pa = 0;
	int arch = -1;
	uint8_t *const host = vm_guest_buffer_host_access_ex(addr, len, access, &reason, &pa, &arch);
	ns_hle_note(site, "span", addr, len, host != NULL, reason, pa, arch, 0, 1);
	return host;
}

int ns_hle_guest_fields_ok_access(int site, uint32_t addr, uint32_t len, int access)
{
	if (site < 0 || site >= NS_HLE_SITE_COUNT)
		return 0;
	if (len == 0)
		return 1;	/* nothing will be touched; see the header */

	int reason = VMGB_REFUSED_ZERO_LEN;
	uint32_t pa = 0;
	int arch = -1;
	if (vm_guest_buffer_host_access_ex(addr, len, access, &reason, &pa, &arch) != NULL) {
		ns_hle_note(site, "fields", addr, len, 1, reason, pa, arch, 0, 1);
		return 1;
	}

	/* A whole-span refusal is not yet an answer for per-field accessors: the flat
	 * path resolves each access on its own page, so a record whose pages map to
	 * non-adjacent frames (discontiguous), or that starts inside RAM and ends in a
	 * translated page, is still served correctly by it.  Retry page by page and
	 * refuse only if SOME page cannot be resolved -- the case in which a flat
	 * accessor on that page would walk off the mapping.  A wrap or a span that
	 * never crosses a page cannot be rescued by splitting, so those stand. */
	const int whole_reason = reason;
	const uint64_t end = (uint64_t)addr + (uint64_t)len;
	const int crosses = ((uint64_t)(addr & 0xfffu) + (uint64_t)len) > 0x1000u;
	if (whole_reason == VMGB_REFUSED_WRAP || end > UINT64_C(0x100000000) || !crosses) {
		ns_hle_note(site, "fields", addr, len, 0, whole_reason, pa, arch, 0, 1);
		return 0;
	}
	uint64_t a = addr;
	uint32_t first_pa = 0;
	int first = 1;
	int any_translated = 0;
	while (a < end) {
		const uint64_t page_end = (a & ~UINT64_C(0xfff)) + 0x1000u;
		const uint32_t chunk = (uint32_t)((page_end < end ? page_end : end) - a);
		int r = VMGB_REFUSED_ZERO_LEN;
		uint32_t p = 0;
		int ar = -1;
		if (vm_guest_buffer_host_access_ex((uint32_t)a, chunk, access, &r, &p, &ar) == NULL) {
			/* Report the FAILING page's answer: it is the one that explains the
			 * refusal, and its address is printed so the page can be walked. */
			ns_hle_note(site, "fields", (uint32_t)a, chunk, 0, r, p, ar, 1, 1);
			return 0;
		}
		if (first) {
			first_pa = p;
			reason = r;
			first = 0;
		}
		if (r == VMGB_SERVED_TRANSLATED)
			any_translated = 1;
		a = page_end;
	}
	/* Counted as translated when ANY page needed the slow path, so the REPORT's
	 * translated= column is not hidden by an in-RAM first page. */
	if (any_translated)
		reason = VMGB_SERVED_TRANSLATED;
	ns_hle_note(site, "fields", addr, len, 1, reason, first_pa, -1, 1, 1);
	return 1;
}

uint8_t *ns_hle_guest_span(int site, uint32_t addr, uint32_t len)
{ return ns_hle_guest_span_access(site, addr, len, VMGB_ACCESS_UNKNOWN); }
int ns_hle_guest_fields_ok(int site, uint32_t addr, uint32_t len)
{ return ns_hle_guest_fields_ok_access(site, addr, len, VMGB_ACCESS_UNKNOWN); }

void ns_hle_guest_span_count(int site, uint32_t addr, int ok, int reason)
{
	if (site < 0 || site >= NS_HLE_SITE_COUNT)
		return;
	ns_hle_note(site, "count", addr, 0, ok, reason, 0, -1, 0, 0);
}

void ns_hle_guest_span_report(void)
{
	int printed = 0;
	for (int i = 0; i < NS_HLE_SITE_COUNT; i++) {
		const ns_hle_site_stats *s = &g_sites[i];
		const unsigned long long calls = __atomic_load_n(&s->calls, __ATOMIC_RELAXED);
		if (calls == 0)
			continue;
		fprintf(stderr, "[HLE-GUEST-SPAN] REPORT site=%s calls=%llu served=%llu "
		        "translated=%llu refused=%llu above-ram=%llu above-ram-served=%llu "
		        "pagewise=%llu\n",
		        ns_hle_site_name(i), calls,
		        __atomic_load_n(&s->served, __ATOMIC_RELAXED),
		        __atomic_load_n(&s->translated, __ATOMIC_RELAXED),
		        __atomic_load_n(&s->refused, __ATOMIC_RELAXED),
		        __atomic_load_n(&s->above_ram, __ATOMIC_RELAXED),
		        __atomic_load_n(&s->above_ram_served, __ATOMIC_RELAXED),
		        __atomic_load_n(&s->pagewise, __ATOMIC_RELAXED));
		printed++;
	}
	/* A report that prints nothing when every site is idle is indistinguishable
	 * from one that never ran (#1604/#1605). */
	if (printed == 0)
		fprintf(stderr, "[HLE-GUEST-SPAN] REPORT NONE: no #1958 site was called on "
		        "this run (either none was reached or NS_M18_HLE_GUEST_BUFFER_XLATE=0); "
		        "this is NOT a count of zero guest pointers\n");
	fflush(stderr);
}
