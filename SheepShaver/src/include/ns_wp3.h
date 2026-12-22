/* #2927/#3116 WP3: startup-resolved CPU-contract stages, default ON for
 * Phase 1 (no-dec-ipl-copy when EDP redirect is off, line, apply, trap-latch) and
 * the rfi-latch stage (#3237; it blocks itself at seal time under EDP redirect and
 * every diagnostic interlock, printing [WP3-RFI-LATCH] BLOCKED reason=).
 * Interrupt-line handling and the shared Stage 3 applier are permanent. Explicit
 * lists select the remaining diagnostic stages and may still include the
 * historical line and apply tokens. Stage 6 edp-one-page and Stage 8
 * irp-one-page are opt-in. */
#ifndef NS_WP3_H
#define NS_WP3_H

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct NsWp3State { bool initialized, explicit_list, no_dec_ipl_copy, trap_latch, rfi_latch, edp_one_page, irp_one_page; };
inline NsWp3State &ns_wp3_state() { static NsWp3State s = {}; return s; }

/* Explicit lists reject unknown, empty, and duplicate stages so a typo cannot
 * silently select a different diagnostic configuration. */
static inline bool ns_wp3_parse(const char *value, bool &no_dec_ipl_copy,
                                bool &trap_latch, bool &rfi_latch,
                                bool &edp_one_page, bool &irp_one_page)
{
	bool saw_line = false;
	bool saw_apply = false;
	const char stage[] = "no-dec-ipl-copy";
	const char trap_stage[] = "trap-latch";
	const char rfi_stage[] = "rfi-latch";
	const char edp_stage[] = "edp-one-page";
	const char irp_stage[] = "irp-one-page";
	for (const char *p = value; ; ) {
		const char *end = strchr(p, ',');
		const size_t length = end ? (size_t)(end - p) : strlen(p);
		if (length == sizeof(stage) - 1 && !strncmp(p, stage, length) && !no_dec_ipl_copy)
			no_dec_ipl_copy = true;
		else if (length == 4 && !strncmp(p, "line", length) && !saw_line)
			saw_line = true;
		else if (length == 5 && !strncmp(p, "apply", length) && !saw_apply)
			saw_apply = true;
		else if (length == sizeof(trap_stage) - 1 && !strncmp(p, trap_stage, length) && !trap_latch)
			trap_latch = true;
		else if (length == sizeof(rfi_stage) - 1 && !strncmp(p, rfi_stage, length) && !rfi_latch)
			rfi_latch = true;
		else if (length == sizeof(edp_stage) - 1 && !strncmp(p, edp_stage, length) && !edp_one_page)
			edp_one_page = true;
		else if (length == sizeof(irp_stage) - 1 && !strncmp(p, irp_stage, length) && !irp_one_page)
			irp_one_page = true;
		else
			return false;
		if (!end) return true;
		p = end + 1;
	}
}

static inline bool ns_wp3_init_from_env(bool redirect_armed, FILE *out = stderr)
{
	NsWp3State &s = ns_wp3_state();
	if (s.initialized) return true;
	bool no_dec = false, trap_latch = false, rfi_latch = false;
	bool edp_one_page = false, irp_one_page = false;
	const char *value = getenv("NS_WP3");
	if (value && !strcmp(value, "none")) {
		fprintf(out, "[WP3] REFUSED: none is retired; the NewWorld interrupt line and shared applier are permanent\n");
		return false;
	}
	if (!value || !*value) {
		/* Phase 1 default ON: omit no-dec-ipl-copy automatically when EDP
		 * redirect is armed so VM-ON / redirect profiles keep running without
		 * violating the redirect census contract. Explicit requests still
		 * refuse below. rfi-latch is default ON since the #3116 A/B
		 * (pre-registered at issuecomment-7068553012); it is not omitted under
		 * redirect because its own interlock blocks it there with a receipt. */
		no_dec = !redirect_armed;
		trap_latch = true;
		rfi_latch = true;
	} else if (!ns_wp3_parse(value, no_dec, trap_latch, rfi_latch,
	                         edp_one_page, irp_one_page)) {
		fprintf(out, "[WP3] REFUSED: unknown, empty or duplicate stage\n");
		return false;
	}
	/* The legacy redirect census calls a site an actual copy. Suppressing its
	 * write would make that receipt false; do not widen that observer's contract.
	 * Coherent Memory already excludes redirect, the only acceptance arm here. */
	if (no_dec && redirect_armed) {
		fprintf(out, "[WP3] REFUSED: no-dec-ipl-copy with EDP redirect\n");
		return false;
	}
	/* Legacy redirect seeds the page differently and keeps its own census
	 * contract, so refuse edp-one-page alongside NS_M18_EDP_REDIRECT=1.
	 * #3398: edp-one-page now composes cleanly with rfi-latch (one-page seal
	 * after Stage 6 activation skips the redundant K6/K8 two-page copiers). */
	if (edp_one_page && redirect_armed) {
		fprintf(out, "[WP3] REFUSED: edp-one-page with legacy redirect\n");
		return false;
	}
	s.explicit_list = (value && *value);
	s.edp_one_page = edp_one_page;
	s.irp_one_page = irp_one_page;
	s.no_dec_ipl_copy = no_dec;
	s.trap_latch = trap_latch;
	s.rfi_latch = rfi_latch;
	s.initialized = true;
	const char *names[7];
	unsigned n = 0;
	if (no_dec) names[n++] = "no-dec-ipl-copy";
	names[n++] = "line";
	names[n++] = "apply";
	if (trap_latch) names[n++] = "trap-latch";
	if (rfi_latch) names[n++] = "rfi-latch";
	if (edp_one_page) names[n++] = "edp-one-page";
	if (irp_one_page) names[n++] = "irp-one-page";
	fprintf(out, "[WP3] stages=");
	for (unsigned i = 0; i < n; ++i)
		fprintf(out, "%s%s", i ? "," : "", names[i]);
	fputs(" default_on=1\n", out);
	return true;
}

/* #2871 Stage 4 / Phase B + #3398: auto-arm WP3-K Stage 6 (edp-one-page) when
 * finalized Coherent Memory runs with guest VM-on (default ON unless
 * NS_M18_COHERENT_VM_ON=0), removing the manual NS_WP3=...edp-one-page
 * dependency. Default VM-off Coherent and Routed VM-on never call this, so
 * Stage 6 remains opt-in for VM-off Coherent.
 *
 * #3398: preserve s.rfi_latch (default ON, or OFF if the caller explicitly
 * omitted rfi-latch in NS_WP3). Under Stage 6, rfi-latch seals in one-page
 * mode once Stage 6 activates at [ECB-REPUB], skipping the redundant K6/K8
 * two-page copiers. Refuses if legacy NS_M18_EDP_REDIRECT is armed. */
static inline bool ns_wp3_auto_arm_edp_one_page(bool redirect_armed, FILE *out = stderr)
{
	NsWp3State &s = ns_wp3_state();
	if (s.edp_one_page)
		return true;
	if (redirect_armed) {
		fprintf(out, "[WP3] REFUSED: auto-arm edp-one-page with legacy EDP redirect\n");
		return false;
	}
	s.edp_one_page = true;
	fprintf(out, "[WP3] auto-armed stage=edp-one-page reason=coherent-vm-on rfi_latch=%s\n",
	        s.rfi_latch ? "on" : "off");
	return true;
}

/* Startup-only state: no getenv, new JIT poll or dispatch-fast-edge work. */
static inline bool ns_wp3_no_dec_ipl_copy() { return ns_wp3_state().no_dec_ipl_copy; }
static inline bool ns_wp3_trap_latch() { return ns_wp3_state().trap_latch; }
static inline bool ns_wp3_rfi_latch() { return ns_wp3_state().rfi_latch; }
static inline bool ns_wp3_edp_one_page() { return ns_wp3_state().edp_one_page; }
static inline bool ns_wp3_irp_one_page() { return ns_wp3_state().irp_one_page; }

/* #2041 graduation: under Coherent Memory (xlate_armed == true), Stage 8
 * irp-one-page defaults ON unless an explicit NS_WP3=... override list omits
 * irp-one-page. Keeps the [WP3] stages=... startup receipt unchanged while
 * eliminating the 16 KiB mach_vm_remap and collateral by default. */
static inline bool ns_wp3_irp_one_page_effective(bool xlate_armed)
{
	if (!xlate_armed)
		return false;
	const NsWp3State &s = ns_wp3_state();
	return s.irp_one_page || !s.explicit_list;
}

/* #3116 Stage 3 applier liveness. The [WP3] selector receipt only says the
 * applier is permanent; these counts show it actually wrote exception entries,
 * bucketed by the optional writes each plan asked for (DSI fault registers,
 * unavailable-stub r1/lr, SPRG save, none). Written on the CPU thread; read
 * once by the exit dump after it stops.
 * Not established: the exception class of each entry; compare [EXC-CENSUS]. */
struct NsWp3ApplyCounts { unsigned long long entries, dsi, stub, sprg_save, plain; };
inline NsWp3ApplyCounts &ns_wp3_apply_counts() { static NsWp3ApplyCounts c = {}; return c; }
static inline void ns_wp3_apply_count(bool dsi, bool stub, bool sprg_save)
{
	NsWp3ApplyCounts &c = ns_wp3_apply_counts();
	c.entries++;
	if (dsi) c.dsi++;
	else if (stub) c.stub++;
	else if (sprg_save) c.sprg_save++;
	else c.plain++;
}
static inline void ns_wp3_apply_report_exit()
{
	const NsWp3ApplyCounts &c = ns_wp3_apply_counts();
	fprintf(stderr, "[WP3-APPLY] entries=%llu sprg_save=%llu dsi=%llu stub=%llu plain=%llu\n",
	        c.entries, c.sprg_save, c.dsi, c.stub, c.plain);
}

/* #3380: WP3 Stage 3 SRR-write ordering witness seam for apply_exception_entry.
 * Production builds keep these always-false/no-op inline stubs (compiled out to
 * zero runtime cost).  src/machine/wp3-stage3/entry.cpp defines
 * NS_WP3_SRR_WITNESS_CUSTOM and supplies recording hooks to pin SPRG-before-SRR
 * and SRR-before-MSR/PC ordering at every delivery site without depending on
 * any runtime observer. */
#ifndef NS_WP3_SRR_WITNESS_CUSTOM
template <typename Cpu>
static inline bool ns_wp3_srr_write_before(Cpu *, int, const char *, const char *,
                                           uint32_t *, uint32_t *)
{
	return false;
}
template <typename Cpu>
static inline void ns_wp3_srr_write_after(Cpu *, int, const char *, const char *,
                                          uint32_t, uint32_t)
{
}
#endif

#endif
