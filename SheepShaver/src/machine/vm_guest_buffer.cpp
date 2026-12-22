/*
 *  vm_guest_buffer.cpp - #1691/#1695: host pointer for a guest-supplied buffer.
 *
 *  Contract, gate semantics, the reason codes and the list of things a non-NULL
 *  answer does NOT establish live in vm_guest_buffer.h.  Read that first.
 */

#include "sysdeps.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cpu_emulation.h"
#include "ns_exit_dumps.h"
#include "paged_mmu_live.h"
#include "vm_guest_buffer.h"
#include "vm_guest_buffer_policy.h"
#include "hle_guest_span.h"
#include "ns_lowmem_write_obs.h"

/* #1959 NS_LOWMEM_WRITE_OBS hook (default NULL = off; contract in ns_lowmem_write_obs.h). */
ns_lmwo_hook_fn ns_lmwo_hook_vmgb;
vmgb_span_precheck_fn vmgb_hle_span_precheck;
vmgb_span_precheck_access_fn vmgb_hle_span_precheck_access;

/* #2017: the SheepMem allocation as DATA, published unconditionally from
 * SheepMem::Init() (main_unix.cpp).  A zero size means "not yet allocated" and
 * declares nothing.
 *
 * WHY NOT ns_host_rom_area_size / ns_host_thunk_base (#1366), which this file
 * used until #2017.  Those are the INSTRUCTION-realm declaration: they are
 * published only when one ROMBaseHost-relative offset addresses both regions
 * (the [HOST-EXEC-WINDOW] layout check) and the thunk half is withheld on purpose
 * by NS_HOST_EXEC_SEAL_THUNK=0.  Neither condition says anything about whether a
 * DATA access through Mac2HostAddr reaches the bytes -- it always does, both
 * regions are acquired before any EmulOp can run.  Keying the data side on the
 * exec declaration refused ROM Pascal-string names and ROM resource spans in the
 * CheckLoad funnel whenever the declaration was withheld, silently skipping the
 * patch (#2017 a).  On a default build the two describe the same bytes, so this
 * changes nothing there. */
extern "C" uint32 ns_sheepmem_data_base;
extern "C" uint32 ns_sheepmem_data_size;

/* ------------------------------------------------------------------------
 * #1695 THE DENOMINATOR.  NS_M18_GUEST_BUFFER_CENSUS, DEFAULT OFF.
 *
 * WHY (technical).  Every #1695 claim so far is a NUMERATOR with no
 * denominator behind it.  We have two measured out-of-RAM guest pointers
 * (#1691's 0x102d5e00 and #1758's 0x102d64e8) and no idea whether the guest
 * hands HLE code ONE such pointer per run or a thousand of which all but a
 * few happen to land inside the NATMEM mapping.  Until that number exists,
 * "the class is quiescent" and "we watched a once-per-run event twice" are
 * THE SAME OBSERVATION, and a quiet armed run cannot be told from a run that
 * never reached a call site (gate_abstention_prints_pass, #1604/#1605).
 *
 * WHY (plain).  We keep finding the same bug one address at a time.  This
 * counts how often the shape actually occurs, so "we fixed it" can be said
 * against a total instead of against two anecdotes.
 *
 * WHAT IT DOES NOT ESTABLISH.  Its domain is calls to
 * vm_guest_buffer_host_ex(), i.e. ADOPTED sites on an ARMED run only.  It
 * says NOTHING about the flat accessor sites that have not been adopted --
 * those never reach this function, so a zero here is a statement about our
 * call sites, never about the guest.  The current inventory floor is >= 47
 * sites in 14 files (#1759, 2026-09-19; a stated-domain grep, not a dataflow
 * analysis).  CLAIM-REF: 1695-GREP-R-DOES-NOT-FOLLOW-SYMLINKS status=WITHDRAWN.
 * The older "1,826 Read/WriteMacInt* call sites" figure is NOT
 * that denominator and was withdrawn on #1695 as exposure, not defects.  It is also blind
 * to anything reached through Execute68k, and "distinct" below means
 * distinct WITHIN a 32-entry cap, not globally distinct.
 * ------------------------------------------------------------------------ */

#define NS_GB_CENSUS_SAMPLES 32

static struct {
	unsigned long long calls;
	unsigned long long served_fast;	/* HOST_REGION or FLAT_NO_MMU */
	unsigned long long served_slow;	/* VMGB_SERVED_TRANSLATED   */
	unsigned long long refused;
	unsigned long long reason[16];	/* indexed by VMGB_* code (< VMGB_REASON_COUNT) */
	unsigned long long above_ram;	/* addr itself past RAM end  */
	unsigned long long above_ram_served;
	unsigned long long crosses_ram_end;	/* starts in RAM, ends past it */
	unsigned long long sample_contended;	/* sampler was busy; not recorded */
	unsigned long long sample_overflow;	/* above-RAM page seen after the cap filled */
	uint32 sample[NS_GB_CENSUS_SAMPLES];	/* distinct above-RAM page bases */
	unsigned sample_n;
	/* Non-blocking guard for the sample table only.  A TRYLOCK, never a wait:
	 * this function runs from an EmulOp inside the 68k interpreter and must
	 * never block or fault, so contention is COUNTED (sample_contended) rather
	 * than waited out.  The counters above are atomic and need no guard. */
	volatile int sample_lock;
} g_gb_census;

static void ns_gb_census_report(void);
/* #1621 S0 (ppc-execute.cpp). */
extern "C" uint32_t ns_fl_hle_res_armed;
extern "C" void ns_fl_hle_res_note(uint32_t addr, uint32_t len, int served_fast, int served_xlate);

/* 1 when NS_M18_GUEST_BUFFER_CENSUS is set to anything but "" or "0".
 * Latched for the #1634 reason (an uncached getenv() measured at ~66% of the
 * CPU thread), and it prints BOTH states so an unarmed run witnesses its own
 * off-ness in band instead of resting on the launch-time env list. */
static int ns_gb_census_on(void)
{
	static int latched = -1;
	if (latched < 0) {
		const char *v = getenv("NS_M18_GUEST_BUFFER_CENSUS");
		latched = (v != NULL && *v != '\0' && strcmp(v, "0") != 0) ? 1 : 0;
		if (latched) {
			/* Register the exit report AT ARMING TIME, not from the first counted
			 * call.  An armed run that never reaches an adopted call site must
			 * still print a REPORT saying NO-DENOMINATOR: registering on first use
			 * would make calls == 0 print NOTHING, and an unprinted counter is not
			 * a zero (#1604/#1605) -- it would also make the NO-DENOMINATOR branch
			 * below unreachable, since the registering call is itself counted.
			 *
			 * This is reached only from ns_m18_hle_guest_buffer_xlate_on() (called
			 * from subsystem init) or from the helper itself, so it is always well
			 * after static init and therefore lands AFTER the [DUMP-DONE] barrier.
			 * ns_exit_dumps.h does now RUN pre-barrier handlers before the _exit()
			 * on the NS_TERM_DUMP path, so a static-init registration would no
			 * longer be silently discarded -- but a handler that does not depend on
			 * that rescue is one fewer thing to be wrong about.
			 *
			 * ⚠ NOT COVERED: main_unix.cpp's fatal-crash branch (emul_thread_fatal,
			 * the SIGSEGV shape #1691/#1758 actually die in) does not run atexit
			 * handlers at all -- see the ns_m18_zone_dump_now() comment there, which
			 * exists for the same reason.  On such a run the bounded per-call
			 * witnesses are the evidence and this REPORT will be ABSENT; absent is
			 * not zero. */
			NSExitDumpRegisterNamed("ns_gb_census_report", ns_gb_census_report);
			fprintf(stderr, "[GUEST-BUFFER-CENSUS] gate=ARMED (#1695) counting every "
			        "vm_guest_buffer_host_ex() call; exit report prints calls, "
			        "fast/slow split, the VMGB_* histogram and how many spans sat "
			        "above the end of RAM. DOMAIN = adopted call sites on a run with "
			        "NS_M18_HLE_GUEST_BUFFER_XLATE armed; it is blind to every "
			        "unadopted flat accessor, so calls=0 is a fact about OUR sites, "
			        "not about the guest.\n");
		} else
			fprintf(stderr, "[GUEST-BUFFER-CENSUS] gate=off (#1695) no denominator "
			        "will be produced by this run\n");
		fflush(stderr);
	}
	return latched;
}

static void ns_gb_census_report(void)
{
	/* Unconditional once registered: a report that prints nothing when the
	 * numbers are boring is indistinguishable from one that never ran. */
	const unsigned long long calls = __atomic_load_n(&g_gb_census.calls, __ATOMIC_RELAXED);
	const uint64_t ram_end = (uint64_t)RAMBase + (uint64_t)RAMSize;

	fprintf(stderr, "[GUEST-BUFFER-CENSUS] REPORT calls=%llu ram=[%08x,%08llx) "
	        "xlate_gate=%s\n",
	        calls, (unsigned)RAMBase, (unsigned long long)ram_end,
	        ns_m18_hle_guest_buffer_xlate_on() ? "ARMED" : "off");
	/* #1958's per-site split ([HLE-GUEST-SPAN] REPORT) is no longer printed from
	 * here: since #2017 it is its own exit handler, registered on every run from
	 * ns_m18_hle_guest_buffer_xlate_on(), so the e2e runners can read it without
	 * this default-off census.  Its lines count SITE answers (one fields_ok call
	 * may make several helper calls page by page), so their sum is not `calls`. */

	if (calls == 0) {
		/* NOT "0.00%".  An empty domain has no rate; printing one would read as
		 * a measured zero (gate_abstention_prints_pass).  Say which of the two
		 * empty-domain causes the reader must still rule out. */
		fprintf(stderr, "[GUEST-BUFFER-CENSUS] NO-DENOMINATOR: zero calls reached this "
		        "function. That is EITHER 'no adopted site ran' OR "
		        "'NS_M18_HLE_GUEST_BUFFER_XLATE was off so every site took its flat "
		        "branch'. It is NOT a measurement that the guest supplied no "
		        "out-of-RAM pointers.\n");
		fflush(stderr);
		return;
	}

	const unsigned long long fast = __atomic_load_n(&g_gb_census.served_fast, __ATOMIC_RELAXED);
	const unsigned long long slow = __atomic_load_n(&g_gb_census.served_slow, __ATOMIC_RELAXED);
	const unsigned long long ref  = __atomic_load_n(&g_gb_census.refused, __ATOMIC_RELAXED);
	const unsigned long long above = __atomic_load_n(&g_gb_census.above_ram, __ATOMIC_RELAXED);
	const unsigned long long above_s = __atomic_load_n(&g_gb_census.above_ram_served, __ATOMIC_RELAXED);
	const unsigned long long cross = __atomic_load_n(&g_gb_census.crosses_ram_end, __ATOMIC_RELAXED);

	fprintf(stderr, "[GUEST-BUFFER-CENSUS] fast=%llu (%.2f%%) slow=%llu (%.2f%%) "
	        "refused=%llu (%.2f%%)\n",
	        fast, 100.0 * (double)fast / (double)calls,
	        slow, 100.0 * (double)slow / (double)calls,
	        ref,  100.0 * (double)ref  / (double)calls);

	/* ★ THE NUMBER THE CAMPAIGN HAS NEVER HAD. */
	fprintf(stderr, "[GUEST-BUFFER-CENSUS] above-ram=%llu (%.2f%% of %llu) served=%llu "
	        "refused=%llu crosses-ram-end=%llu\n",
	        above, 100.0 * (double)above / (double)calls, calls,
	        above_s, above - above_s, cross);

	fprintf(stderr, "[GUEST-BUFFER-CENSUS] reason");
	for (int i = 0; i < VMGB_REASON_COUNT; i++)
		fprintf(stderr, " %s=%llu", vm_guest_buffer_reason_name(i),
		        __atomic_load_n(&g_gb_census.reason[i], __ATOMIC_RELAXED));
	fprintf(stderr, "\n");

	/* The sample is a WITNESS, not an enumeration: distinct within a 32-entry
	 * cap, in first-seen order, page-aligned.  overflow/contended are printed
	 * so a short list cannot be misread as "only this many addresses existed". */
	fprintf(stderr, "[GUEST-BUFFER-CENSUS] above-ram distinct page sample n=%u cap=%u "
	        "overflow=%llu contended=%llu:",
	        g_gb_census.sample_n, (unsigned)NS_GB_CENSUS_SAMPLES,
	        __atomic_load_n(&g_gb_census.sample_overflow, __ATOMIC_RELAXED),
	        __atomic_load_n(&g_gb_census.sample_contended, __ATOMIC_RELAXED));
	if (g_gb_census.sample_n == 0)
		fprintf(stderr, " NONE-RECORDED");
	for (unsigned i = 0; i < g_gb_census.sample_n; i++)
		fprintf(stderr, " %08x", (unsigned)g_gb_census.sample[i]);
	fprintf(stderr, "\n");
	fflush(stderr);
}

/* Record one answer.  Called only when the census gate is armed; the exit
 * report was already registered when the gate latched ARMED, so this function
 * only counts and can never be the thing that decides whether a report exists. */
static void ns_gb_census_record(uint32 addr, uint32 len, int reason, const uint8_t *host)
{
	__atomic_fetch_add(&g_gb_census.calls, 1, __ATOMIC_RELAXED);
	if (reason >= 0 && reason < 16)
		__atomic_fetch_add(&g_gb_census.reason[reason], 1, __ATOMIC_RELAXED);
	if (host != NULL) {
		/* FLAT_NO_MMU is a fast answer too: no walk was made. */
		if (reason != VMGB_SERVED_TRANSLATED)
			__atomic_fetch_add(&g_gb_census.served_fast, 1, __ATOMIC_RELAXED);
		else
			__atomic_fetch_add(&g_gb_census.served_slow, 1, __ATOMIC_RELAXED);
	} else {
		__atomic_fetch_add(&g_gb_census.refused, 1, __ATOMIC_RELAXED);
	}

	/* 64-bit arithmetic against the END OF RAM, computed here from RAMBase and
	 * RAMSize rather than from any latched "extension end" field.  The
	 * wrong-field bound (#1653) cost this campaign weeks precisely because a
	 * configured-pages field was used as a logical-space end; there is no field
	 * to get wrong in `RAMBase + RAMSize`. */
	const uint64_t ram_end = (uint64_t)RAMBase + (uint64_t)RAMSize;
	const uint64_t a = (uint64_t)addr;
	const uint64_t e = a + (uint64_t)len;
	if (a >= ram_end) {
		__atomic_fetch_add(&g_gb_census.above_ram, 1, __ATOMIC_RELAXED);
		if (host != NULL)
			__atomic_fetch_add(&g_gb_census.above_ram_served, 1, __ATOMIC_RELAXED);

		const uint32 page = addr & ~0xfffu;
		if (__atomic_exchange_n(&g_gb_census.sample_lock, 1, __ATOMIC_ACQ_REL) != 0) {
			__atomic_fetch_add(&g_gb_census.sample_contended, 1, __ATOMIC_RELAXED);
		} else {
			bool seen = false;
			for (unsigned i = 0; i < g_gb_census.sample_n; i++)
				if (g_gb_census.sample[i] == page) { seen = true; break; }
			if (!seen) {
				if (g_gb_census.sample_n < NS_GB_CENSUS_SAMPLES)
					g_gb_census.sample[g_gb_census.sample_n++] = page;
				else
					__atomic_fetch_add(&g_gb_census.sample_overflow, 1, __ATOMIC_RELAXED);
			}
			__atomic_store_n(&g_gb_census.sample_lock, 0, __ATOMIC_RELEASE);
		}
	} else if (a >= (uint64_t)RAMBase && e > ram_end) {
		/* Starts inside RAM and runs off the end: the case a start-only bound
		 * check passes and the copy still walks off the mapping. */
		__atomic_fetch_add(&g_gb_census.crosses_ram_end, 1, __ATOMIC_RELAXED);
	}
}

/* #1883: DEFAULT ON; NS_M18_HLE_GUEST_BUFFER_XLATE=0 is a temporary opt-out.
 *
 * Resolution: unset or empty -> on, source=default; "0" -> off, source=env (the
 * opt-out); "1" -> on, source=env; any other value -> on,
 * source=default-unrecognised-env.  Before #1883 any value other than "" or "0"
 * armed the gate, so no previously-arming value changes meaning.
 *
 * WHY (technical).  With the gate off, the adopted sites (extfs ffsGetIconMessage,
 * rsrc_patches check_load_invoc/named_check_load_invoc) dereference a
 * guest-supplied pointer through the flat NATMEM accessor.  Under guest VM-on that
 * pointer can be a legal logical address above RAMSize, and the flat access walks
 * off the mapping: SIGSEGV ea 0x4000102d5ec0/0x4000102d5e00 (#1691) on every
 * gate-off VM-on run that reached a settled Finder, and the interleaved
 * C,T,C,T pair i1691-ctct-20260919 (2/2 each way) on the v02.27 VM-on recipe arm.
 * WHY (plain).  The guest handed us an address it knows how to find; we looked
 * it up the wrong way and crashed instead of drawing an icon or patching a
 * resource.
 * WHY THIS IS SAFE ON ARMS WITHOUT GUEST VM (the reachability argument, and its
 * limit).  The armed path changes behaviour ONLY by refusing.  Every SERVED answer
 * is the pointer the flat accessor would have produced: the fast path resolves
 * through the same vm_do_get_real_address_width() the flat accessors use (its
 * width argument matters only to the default-off NS_M18_EDP_REDIRECT straddle
 * check), and the slow path serves VMBaseDiff + pml_live_consult_ea(addr), which
 * is what vm_do_get_real_address_width() computes when g_paged_mmu_active is set.
 * #2017 CORRECTED THE LIMIT OF THAT ARGUMENT.  Before #2017 a refusal also
 * happened on arms where the flat path worked: on OldWorld (no paged MMU) every
 * span outside RAM/ROM/the thunk window was refused, including host-backed video
 * memory, and ROM/SheepMem spans were refused whenever the #1366 exec-window
 * declaration was withheld.  Now (vm_guest_buffer_policy.h) a span is refused
 * only for len 0, a wrap, trapped MMIO, or -- on a paged-MMU arm only -- a span
 * outside RAM/ROM/SheepMem that the paged MMU cannot translate contiguously into
 * RAM.  Without a paged MMU every other span is served flat.  Every refusal is
 * COUNTED in the [HLE-GUEST-SPAN] REPORT (printed at exit on every run since
 * #2017, and checked by the VM-off e2e runners) and printed by a witness line
 * (8-refusal reserve per site; [EXTFS-ICON] has one 8-line budget; a CheckLoad
 * skip caused by an arm-independent refusal prints without a budget), so a
 * VM-off run whose REPORT shows refused=0 took the flat pointers.  #1958's page-wise mode
 * (ns_hle_guest_fields_ok) keeps that property: it only ADMITS the site's
 * existing flat accessors, and refuses only when some page of the record would
 * have been accessed off the mapping.  That
 * is an in-band check per run, not a proof for every guest and workload.
 * WHY THE OPT-OUT IS RETAINED (temporarily): it is the only way to reproduce a
 * pre-flip run on a post-flip binary.  It is not a supported configuration. */
int ns_m18_hle_guest_buffer_xlate_on(void)
{
	/* Latched, not re-read: see the header's #1634 note.  Benign race -- every
	 * writer computes the same value from the same environment. */
	static int latched = -1;
	if (latched < 0) {
		const char *v = getenv("NS_M18_HLE_GUEST_BUFFER_XLATE");
		const char *source;
		if (v == NULL || *v == '\0') {
			latched = 1;
			source = "default";
		} else if (strcmp(v, "0") == 0) {
			latched = 0;
			source = "env";
		} else if (strcmp(v, "1") == 0) {
			latched = 1;
			source = "env";
		} else {
			latched = 1;
			source = "default-unrecognised-env";
		}
		/* Print BOTH states, unlike the sibling [DATA-TXN-HOST-APERTURE] banner
		 * which prints only when armed.  A gate that is silent when off cannot
		 * witness its own off-ness: a control run then rests on the launch-time
		 * env list, which is exactly what #1604/#1605 ruled is not a measurement.
		 * Callers force this latch from subsystem init so the banner lands even
		 * on a run that dies before any call site is reached. */
		if (latched)
			fprintf(stderr, "[HLE-GUEST-BUFFER-XLATE] gate=ARMED source=%s "
			        "(#1691/#1695; default on since #1883, =0 opts out) "
			        "guest-supplied HLE buffer pointers resolve through "
			        "vm_guest_buffer_host(); a span we cannot prove host-backed "
			        "is refused instead of accessed flat. sites=3+25 "
			        "(extfs ffsGetIconMessage -> afpItemNotFound; rsrc_patches "
			        "check_load_invoc/named_check_load_invoc -> skip this "
			        "resource; emul_op OP_CHECKLOAD fe73 -> skip this resource, "
			        "#1954; #1958 [HLE-GUEST-SPAN]: extfs fe74/fe75 param "
			        "blocks, names, I/O buffers, FCB/WDCB/VCB -> paramErr or the "
			        "call's own not-found error, disk/cdrom/sony Prime ioBuffer "
			        "-> paramErr; #1967: fe74/fe75 68k stack words, ADBOp block "
			        "and buffer, PutScrap/GetScrap/DebugStr stack and data -> "
			        "skip the host call, AudioDispatch GetSource/GetInfo outputs "
			        "and Sony Control 'SC'/Status 6 csParam -> paramErr). This "
			        "count is the ADOPTED set, not the #1695 "
			        "population\n", source);
		else
			/* NOT "byte-identical": SEMANTICALLY unchanged. The unarmed call site
			 * runs the same Host2Mac_memcpy with the same operands, but this branch
			 * adds an icon_buffer local that changed the compiler's inlining choice,
			 * so the #1691 fault moves from 0x102d5ec0 inside ExtFSComm to
			 * 0x102d5e00 in an out-of-line memmove -- same buffer, same page,
			 * different instruction (measured, run E, 2026-09-19). ExtFSInit also
			 * now forces this latch, and this banner is itself new output. An agent
			 * will paste this line as a control receipt, so it must not overclaim. */
			fprintf(stderr, "[HLE-GUEST-BUFFER-XLATE] gate=off (OPT-OUT, retained "
			        "temporarily; NS_M18_HLE_GUEST_BUFFER_XLATE=0) source=%s "
			        "(#1691/#1695, #1883) "
			        "call sites keep the original flat accessor; behaviour is "
			        "SEMANTICALLY the pre-#1691 path, NOT byte-identical -- this "
			        "branch's icon_buffer local moves the #1691 fault EA to the "
			        "buffer base (0x102d5e00) via an out-of-line copy\n", source);
		fflush(stderr);
		/* Force the census latch here too, so its banner lands on every run that
		 * prints this one -- including a run that dies before any call site is
		 * reached.  `latched` above is already assigned, so the report's own call
		 * back into this function cannot recurse. */
		(void)ns_gb_census_on();
		/* #2017: the per-site [HLE-GUEST-SPAN] REPORT is an exit handler on EVERY
		 * run, in both gate states, not only under the default-off census.  The
		 * VM-off e2e runners read its refused= column to prove the adopted sites
		 * took the flat pointers, and a REPORT that exists only when a diagnostic
		 * env is set cannot be read by a default-configured regression gate.  With
		 * the gate off it prints its NONE line, which says so.  Registered here,
		 * after main()'s [DUMP-DONE] barrier (this latch is first forced from
		 * ExtFSInit/CheckLoad inside InitAll), so a normal exit runs it; on the
		 * emul_thread_fatal crash path no atexit handler runs and the REPORT is
		 * ABSENT, which the runners treat as unmeasured, never as zero.  The CAS
		 * keeps a racing second latcher from registering it twice. */
		static int report_registered;
		int expected = 0;
		if (__atomic_compare_exchange_n(&report_registered, &expected, 1, false,
		                                __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
			NSExitDumpRegisterNamed("ns_hle_guest_span_report", ns_hle_guest_span_report);
	}
	return latched;
}

const char *vm_guest_buffer_reason_name(int reason)
{
	switch (reason) {
	case VMGB_SERVED_HOST_REGION:   return "host-region";
	case VMGB_SERVED_TRANSLATED:    return "translated";
	case VMGB_REFUSED_ZERO_LEN:     return "zero-len";
	case VMGB_REFUSED_WRAP:         return "wrap";
	case VMGB_REFUSED_MMIO:         return "mmio";
	case VMGB_REFUSED_MMU_INACTIVE: return "mmu-inactive";
	case VMGB_REFUSED_DR_OFF:       return "dr-off";
	case VMGB_REFUSED_NO_TRANSLATION: return "no-translation";
	case VMGB_REFUSED_DISCONTIGUOUS:  return "discontiguous";
	case VMGB_REFUSED_PHYS_UNBACKED:  return "phys-unbacked";
	case VMGB_SERVED_FLAT_NO_MMU:     return "flat-no-mmu";
	case VMGB_REFUSED_INVALID_INTENT: return "invalid-intent";
	case VMGB_REFUSED_ROM_WRITE:      return "rom-write";
	default:                        return "unknown";
	}
}

/* vm_is_mmio() is a C++ inline taking a guest address; the policy wants a plain
 * function pointer so its offline test can supply its own. */
static int vmgb_is_mmio(uint32_t addr)
{
	return vm_is_mmio(addr) ? 1 : 0;
}

/* Translate the whole span through the live paged MMU and return its physical
 * base, or false.  Every byte must land contiguously: we hand the caller ONE
 * pointer, so a span whose second page maps somewhere unrelated cannot be
 * served and must fail closed rather than silently truncate.
 *
 * pml_live_consult_ea() returns `ea` unchanged both for an identity mapping and
 * for a MISS; the two are indistinguishable here.  The identity-in-RAM case has
 * already been answered by the fast path above, so at this point `pa == ea` can
 * only mean "not translated", and we refuse.  This predicate therefore does NOT
 * establish that the address is unmapped -- only that we could not prove a
 * non-identity mapping for it.  *out_reason distinguishes the first-page refusal
 * from the contiguity refusal so the two do not read alike in a log. */
static bool translate_span(uint32 addr, uint32 len, uint32 *out_pa, int *out_reason)
{
	const uint32_t pa0 = pml_live_consult_ea(addr);
	if (pa0 == addr) {
		*out_reason = VMGB_REFUSED_NO_TRANSLATION;
		return false;
	}
	*out_pa = pa0;	/* report the base even on the contiguity refusal below */
	/* Walk the page boundaries the span crosses, if any. */
	uint64_t off = 0x1000u - (uint64_t)(addr & 0xfffu);
	while (off < (uint64_t)len) {
		if ((uint64_t)pml_live_consult_ea((uint32)((uint64_t)addr + off)) !=
		    (uint64_t)pa0 + off) {
			*out_reason = VMGB_REFUSED_DISCONTIGUOUS;
			return false;
		}
		off += 0x1000u;
	}
	return true;
}

uint8_t *vm_guest_buffer_host_ex(uint32_t addr, uint32_t len, int *out_reason,
                                 uint32_t *out_pa, int *out_arch)
{
	int reason = VMGB_REFUSED_ZERO_LEN;
	uint32 pa = 0;
	int arch = -1;	/* -1 = cross-check not run; see the header */
	uint8_t *host = NULL;
	const int pending_access = vmgb_pending_access_current();
	const bool want_write =
		(pending_access == VMGB_ACCESS_WRITE || pending_access == VMGB_ACCESS_READWRITE);

	/* (1)-(2) ROUTE.  The decision, its order and the #2017 reasoning live in
	 * vm_guest_buffer_policy.h, where tools/test_hle_guest_span.py compiles it.
	 *
	 * The host-backed regions, all acquired before any EmulOp can run:
	 *   - RAM;
	 *   - the ROM area [ROMBase, +ROM_AREA_SIZE) and the SheepMem allocation, as
	 *     DATA (see the ns_sheepmem_data_* note above for why these are not the
	 *     #1366 exec-window declaration).  Both sit at 0x50000000 and above, outside
	 *     the NK's ~1 GiB logical space, so neither is a guest-VM logical page; on
	 *     a default build the #1366 declaration named these same bytes, so no
	 *     VM-on answer changes.
	 * The signal stack between the two is deliberately NOT declared: it is host
	 * stack, and a guest buffer there is still refused on a paged-MMU arm.
	 *
	 * A SERVED route resolves through vm_do_get_real_address_width() rather than
	 * VMBaseDiff + addr, so that an in-region address keeps EXACTLY the behaviour
	 * it has today -- the #1620 EDP forge-page redirect and the existing
	 * g_paged_mmu_active consult both live in that function, and both are armed on
	 * the VM-on reference arm.  Recomputing the address by hand here would silently
	 * drop them for this one call site, which is a behaviour change we are not
	 * claiming.  No walk happens on these routes, deliberately (#1695). */
	{
		const vmgb_region_t regions[3] = {
			{ (uint32_t)RAMBase, (uint32_t)RAMSize },
			{ (uint32_t)ROMBase, ROMBase != 0 ? (uint32_t)ROM_AREA_SIZE : 0u },
			{ ns_sheepmem_data_base, ns_sheepmem_data_size },
		};
		const int route = vmgb_route(regions, 3, g_paged_mmu_active ? 1 : 0,
		                             vmgb_is_mmio, addr, len);
		if (route != VMGB_ROUTE_SLOW) {
			if (route == VMGB_SERVED_HOST_REGION || route == VMGB_SERVED_FLAT_NO_MMU) {
				if (__builtin_expect(vmgb_hle_span_precheck_access != NULL, 0)) {
					if (!vmgb_hle_span_precheck_access(addr, len, pending_access, &reason, &pa))
						goto done;
				} else if (__builtin_expect(vmgb_hle_span_precheck != NULL, 0) &&
				           !vmgb_hle_span_precheck(addr, len, &reason, &pa)) {
					goto done;
				}
			}
			reason = route;
			if (want_write) {
				if (route == VMGB_SERVED_HOST_REGION || route == VMGB_SERVED_FLAT_NO_MMU)
					host = (uint8_t *)vm_do_get_real_address_intent(addr, len, NS_XL_HLE_WRITE);
			} else
			if (route == VMGB_SERVED_HOST_REGION || route == VMGB_SERVED_FLAT_NO_MMU)
				host = (uint8_t *)vm_do_get_real_address_width(addr, len);
			goto done;
		}
	}

	/* (3) SLOW PATH -- out of every declared region.  This is the #1691 shape: a
	 * legal guest logical pointer above RAMSize with a live PTE behind it.  Ask the
	 * paged MMU, and only when data translation is actually on -- consulting it with
	 * MSR[DR]=0 would read a PHYSICAL address as if it were logical. */
	if (!pml_live_data_translation_on()) {
		reason = VMGB_REFUSED_DR_OFF;
		goto done;
	}
	if (__builtin_expect(vmgb_hle_span_precheck_access != NULL || vmgb_hle_span_precheck != NULL, 0)) {
		const int pre = vmgb_hle_span_precheck_access != NULL
		    ? vmgb_hle_span_precheck_access(addr, len, pending_access, &reason, &pa)
		    : vmgb_hle_span_precheck(addr, len, &reason, &pa);
		if (pre == 0)
			goto arch_crosscheck;
		if (pre == 2) {
			if (!vmgb_span_inside(RAMBase, RAMSize, pa, len)) {
				reason = VMGB_REFUSED_PHYS_UNBACKED;
				goto arch_crosscheck;
			}
			reason = VMGB_SERVED_TRANSLATED;
			host = (uint8_t *)vm_do_get_real_address_intent(
			    addr, len, want_write ? NS_XL_HLE_WRITE : NS_XL_HLE_UNKNOWN);
			if (__builtin_expect(ns_lmwo_hook_vmgb != 0, 0))
				ns_lmwo_hook_vmgb(NS_LMWO_AGENT_HLE_XLATE, addr, pa, len, 0);
			goto done;
		}
	}
	if (!translate_span(addr, len, &pa, &reason))
		goto arch_crosscheck;
	/* The translation must land on bytes we actually host.  A physical address is
	 * not automatically backed: the HTAB can name a frame outside the RAM we
	 * allocated, and serving that flat is how #1691 crashed in the first place. */
	if (!vmgb_span_inside(RAMBase, RAMSize, pa, len)) {
		reason = VMGB_REFUSED_PHYS_UNBACKED;
		goto arch_crosscheck;
	}
	reason = VMGB_SERVED_TRANSLATED;
	host = (uint8_t *)(VMBaseDiff + (uintptr)pa);
	/* #1959: a translated buffer is handed to HLE code that may write it.  If its frame is in
	 * physical `low` and not the caller's own logical page, the caller's writes land on memory
	 * flat code owns as another page -- reported as a POSSIBLE write (the pointer, not a store). */
	if (__builtin_expect(ns_lmwo_hook_vmgb != 0, 0))
		ns_lmwo_hook_vmgb(NS_LMWO_AGENT_HLE_XLATE, addr, pa, len, 0);
	goto done;

arch_crosscheck:
	/* DIAGNOSTIC ONLY -- this runs after the decision and cannot change it.
	 * pml_live_consult_ea() cannot tell a miss from an identity mapping, which is
	 * why a slow-path refusal above is ambiguous.  The architectural walk reports a
	 * miss AS a miss, so arch=1 with a refusal means the mapping exists and OUR
	 * route to it is blind (the #1621 shape), while arch=0 means there is nothing
	 * to find at fault time and the #1691 pointer is not resolvable here at all.
	 * It is a pure walk of the live shadow -- no allocation, no fault -- and the
	 * singleton is known to exist because pml_live_data_translation_on() returned 1
	 * above.  It does NOT establish permissions, residency, or that the entry was
	 * present when the guest chose the pointer. */
	{
		uint32_t arch_pa = 0;
		arch = pml_live_translate_arch_data(addr, &arch_pa) ? 1 : 0;
		if (arch && pa == 0)
			pa = arch_pa;	/* only for the log; the refusal stands */
	}

done:
	/* #1695 census -- default OFF, and it runs AFTER the decision: it reads the
	 * outcome and cannot change it.  Placed on the single `done:` so no exit from
	 * this function can escape being counted, which is what makes the total a
	 * denominator rather than another selective numerator. */
	if (ns_gb_census_on())
		ns_gb_census_record(addr, len, reason, host);
	/* #1621 S0 HLE-resolver lane (NS_M18_FLATMAP_CENSUS_LANES=hle, default off):
	 * the same single exit, after the decision, so it reads the outcome and cannot
	 * change it.  Unarmed: one load of a zero flag. */
	if (__builtin_expect(ns_fl_hle_res_armed != 0, 0))
		ns_fl_hle_res_note(addr, len, reason == VMGB_SERVED_HOST_REGION ||
		                              reason == VMGB_SERVED_FLAT_NO_MMU,
		                   reason == VMGB_SERVED_TRANSLATED);

	if (out_reason)
		*out_reason = reason;
	if (out_pa)
		*out_pa = pa;
	if (out_arch)
		*out_arch = arch;
	return host;
}

uint8_t *vm_guest_buffer_host(uint32_t addr, uint32_t len)
{
	return vm_guest_buffer_host_ex(addr, len, NULL, NULL, NULL);
}

uint8_t *vm_guest_buffer_host_access_ex(uint32_t addr, uint32_t len, int access,
    int *out_reason, uint32_t *out_pa, int *out_arch)
{
    int reason = -1;
    if (access < VMGB_ACCESS_UNKNOWN || access > VMGB_ACCESS_READWRITE)
        reason = VMGB_REFUSED_INVALID_INTENT;
    else if ((access == VMGB_ACCESS_WRITE || access == VMGB_ACCESS_READWRITE) &&
             len && ROMBase && uint64_t(addr) < uint64_t(ROMBase) + ROM_AREA_SIZE &&
             uint64_t(addr) + len > uint64_t(ROMBase))
        reason = VMGB_REFUSED_ROM_WRITE;
    if (reason >= 0) {
        if (out_reason) *out_reason = reason;
        if (out_pa) *out_pa = 0;
        if (out_arch) *out_arch = -1;
        return NULL;
    }
    const int prev_access = vmgb_pending_access_exchange(access);
    uint8_t *const host = vm_guest_buffer_host_ex(addr, len, out_reason, out_pa, out_arch);
    (void)vmgb_pending_access_exchange(prev_access);
    return host;
}
