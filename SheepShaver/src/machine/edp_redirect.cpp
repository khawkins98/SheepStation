/*
 *  edp_redirect.cpp -- #1620 arm T1a (NS_M18_EDP_REDIRECT, default OFF).
 *  See ../include/edp_redirect.h for what is redirected, why, the seed rule and the limits.
 *
 *  This file owns the gate state, the pure mapping and seed functions (unit-tested in
 *  test_edp_redirect.cpp), the refusal check and the exit report. The seams themselves live
 *  in vm.hpp (W-D), ppc-execute.cpp (W-A), ppc-jit.cpp (W-B, W-J) and sheepshaver_glue.cpp
 *  (activation, copier skips).
 */
#include "edp_redirect.h"
#include "ns_kdp_inforec_alias.h"
#include "ns_irp_redirect.h"
#include "host_mapping_probe.h"   /* #1621: crash-exit LIVE-AT-EXIT guard */

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

extern "C" {
uint8_t ns_edp_redirect_armed = 0;
bool ns_edp_stage6_armed = false;
bool ns_coherent_vmon_active = false;
uint32_t ns_edp_redirect_live_edp = 0;
uint32_t ns_kdp_inforec_alias_live_kdp = 0;
uint32_t ns_irp_redirect_live_irp = 0;
NsIrpRedirectStats ns_irp_redirect_stats = {};
uint64_t ns_edp_redirect_jit_base = 0;
uint64_t ns_edp_redirect_scalar_base = 0;
uint64_t ns_edp_redirect_count[NS_EDP_REDIRECT_PATHS][2] = {};
uint64_t ns_edp_redirect_straddle[NS_EDP_REDIRECT_PATHS] = {};
uint64_t ns_edp_redirect_copier_skip[NS_EDP_COPIERS] = {};
uint64_t ns_edp_redirect_jit_emitted = 0;
uint64_t ns_edp_redirect_jit_refused_sites = 0;
uint8_t ns_edp_redirect_allow_ipl_mirror = 0;
}

namespace {

const char *const kPathName[NS_EDP_REDIRECT_PATHS] = {
	"W-A interp-router", "W-B ijit-scalar-realm", "W-D host-vm_do_get_real_address",
	"W-J legacy-natmem", "W-J legacy-arena", "W-J canonical-natmem", "W-J canonical-arena"
};
const char *const kCopierName[NS_EDP_COPIERS] = {
	"republish_memcpy", "cb_snapshot_restore", "launch_cb_184_194_19c",
	"swi_mailbox_layout", "swi_mailbox_deliver", "swi_mailbox_deliver_v0213"
};

enum { kMaxConflictRecord = 32, kMaxSeededRecord = 64 };

/* T4 IPL-mirror counters. [poll][phase] visits/equal-skips, [site][phase] copies/self-copies.
 * phase 0 = redirect not yet active, 1 = active. */
uint64_t s_ipl_visits[2][2], s_ipl_equal[2][2];
uint64_t s_ipl_copies[NS_EDP_IPL_MIRROR_SITES][2], s_ipl_self[NS_EDP_IPL_MIRROR_SITES][2];
const char *const kIplSite[NS_EDP_IPL_MIRROR_SITES] = {
	"dec_live_to_forge", "dec_forge_to_live", "ext_rfi_live_to_forge"
};

struct Activation {
	int active;
	uint32_t live_edp;
	unsigned shadow_active;
	NsEdpSeedResult seed;
	uint32_t conflict_off[kMaxConflictRecord], conflict_live[kMaxConflictRecord],
	         conflict_forge[kMaxConflictRecord];
	uint32_t seeded_off[kMaxSeededRecord], seeded_val[kMaxSeededRecord];
	uint8_t *live_host;
	uint8_t *forge_host;
	uint8_t *forge_emu_host;
	uint8_t forge_at_activation[NS_EDP_REDIRECT_PAGE];
	uint8_t forge_emu_at_activation[NS_EDP_REDIRECT_PAGE];
};
Activation *s_act;

inline uint32_t be32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

bool env_set(const char *name)
{
	const char *v = getenv(name);
	return v && *v && strcmp(v, "0") != 0;
}
bool env_zero(const char *name)
{
	const char *v = getenv(name);
	return v && strcmp(v, "0") == 0;
}

void report_atexit() { ns_edp_redirect_report(stderr); fflush(stderr); }

bool s_irp_atexit_registered = false;
void irp_report_atexit() { ns_irp_redirect_report(stderr); fflush(stderr); }

unsigned diff_words(const uint8_t *a, const uint8_t *b)
{
	unsigned n = 0;
	for (unsigned off = 0; off < NS_EDP_REDIRECT_PAGE; off += 4)
		if (memcmp(a + off, b + off, 4) != 0) n++;
	return n;
}

} // namespace

int ns_edp_redirect_map(uint32_t live_edp, uint32_t ea, uint32_t width, uint32_t *out_pa,
                        int *straddle)
{
	if (straddle) *straddle = 0;
	if (live_edp == 0) return 0;
	const uint32_t d = ea - (uint32_t)NS_EDP_REDIRECT_FORGE_EDP;
	if (d >= (uint32_t)NS_EDP_REDIRECT_PAGE) return 0;
	if (width > (uint32_t)NS_EDP_REDIRECT_PAGE - d) {
		if (straddle) *straddle = 1;
		return 0;
	}
	if (out_pa) *out_pa = live_edp + d;
	return 1;
}

void ns_edp_redirect_seed_words(uint8_t *live, const uint8_t *forge, NsEdpSeedResult *r,
                                unsigned max_record, uint32_t *c_off, uint32_t *c_live,
                                uint32_t *c_forge, uint32_t *s_off, uint32_t *s_val,
                                unsigned max_seeded_record, bool stage6)
{
	NsEdpSeedResult local;
	memset(&local, 0, sizeof(local));
	for (uint32_t off = 0; off < NS_EDP_REDIRECT_PAGE; off += 4) {
		const uint32_t lw = be32(live + off);
		const uint32_t fw = be32(forge + off);
		// M2 assigns this region to the emulator, including deliberate zero words.
		// Preserve the legacy live-wins rule for every other redirect caller.
		if (stage6 && off >= 0x700 && off < 0xa58) {
			if (lw != fw) {
				memcpy(live + off, forge + off, 4);
				local.forge_owned_changes++;
			}
			continue;
		}
		if (lw == 0 && fw == 0) {
			local.both_zero++;
		} else if (lw == 0) {
			/* Only the forge page ever received this word: carry it once. */
			if (s_off && s_val && local.seeded < max_seeded_record) {
				s_off[local.seeded] = off;
				s_val[local.seeded] = fw;
			}
			memcpy(live + off, forge + off, 4);
			local.seeded++;
			if (off >= 0x100 && off < 0x200) local.seeded_cb++;
		} else {
			/* Live already owns it (the NK wrote it). Live wins; a differing non-zero
			 * forge word is a conflict that the report names. */
			local.kept_live++;
			if (fw != 0 && fw != lw) {
				if (c_off && c_live && c_forge && local.conflicts < max_record) {
					c_off[local.conflicts] = off;
					c_live[local.conflicts] = lw;
					c_forge[local.conflicts] = fw;
				}
				local.conflicts++;
			}
		}
	}
	if (r) *r = local;
}

static const char *edp_redirect_conflict(bool stage6)
{
	/* Each of these either copies cells between the forge and live EDP pages, remaps or
	 * protects the forge page, or writes EDP cells on a schedule of its own. Under a
	 * one-page redirect every one of them is either a no-op that would still be counted as
	 * traffic, or a second writer that the arm would silently absorb. Refusing is cheaper
	 * than reasoning about each combination. */
	static const char *const kSet[] = {
		"NS_M18_EDP_PROPAGATE",               /* forge->live +0x140/144/14c/154/400 copier */
		"NS_M18_IPL_MIRROR",                  /* EDP+0x70 IPL mirror */
		"NS_FAULT_HANDOFF_EXC_CB_TO_FORGE",   /* #1622 H5 live->forge 11-cell copy */
		"NS_FAULT_HANDOFF_TRAPTABLE_TO_FORGE",/* #1622 H7 live->forge CB+0x5c copy */
		"NS_M18_EDP_ALIAS",                   /* #284 host remap of the page */
		"NS_M18_EDP_ALIAS_VERIFY",
		"NS_M18_EDP_PAGEMAP",                 /* pre-launch host share (option A seam) */
		"NS_M18_EDP_FASTMEM",                 /* PROT_NONE + fault redirect of the page */
		"NS_M18_EDP_ONE_PAGE",                /* option A host share (#1620 E1/E2) */
		"NS_M18_EDP_RELOC",                   /* R/W EDP+0x810..0x81c */
		"NS_M18_DR_CR2_INJECT",               /* W EDP+0x70 */
		"NS_M18_LIVE_EDP_LAUNCH",             /* launch-context spike */
		"NS_M18_ALT_EDP_TABLE",               /* primary->alternate EDP table copy */
		"NS_M18_ECB_REPUBLISH_OFF",           /* removes the activation seam itself */
	};
	/* Deliberately NOT refused: NS_M18_LOWMEM_ALIAS / NS_M18_IRP_ALIAS (profile default-on).
	 * They alias the 68k low-memory and IRP views, not the EmulatorData page, and copy no EDP
	 * cell. NS_M18_IPL_MIRROR IS refused although the VM-on profile sets it: it is an EDP+0x70
	 * forge<->live copier, so a T1a arm must pass NS_M18_IPL_MIRROR=0 explicitly. */
	/* #1620 T4: NS_M18_EDP_REDIRECT_ALLOW_IPL_MIRROR=1 lifts the refusal for the IPL mirror
	 * ONLY (diagnostic confound split; see edp_redirect.h). Exactly "1" lifts it. */
	const char *allow = getenv("NS_M18_EDP_REDIRECT_ALLOW_IPL_MIRROR");
	const bool allow_ipl = allow && strcmp(allow, "1") == 0;
	for (size_t i = 0; i < sizeof(kSet) / sizeof(kSet[0]); i++) {
		if ((stage6 || allow_ipl) && strcmp(kSet[i], "NS_M18_IPL_MIRROR") == 0) continue;
		if (env_set(kSet[i])) return kSet[i];
	}
	/* The activation seam only runs with the live-KDP republish; turning it off would
	 * leave the gate armed and never active. */
	if (env_zero("NS_M18_LIVE_KDP")) return "NS_M18_LIVE_KDP=0";
	return NULL;
}

const char *ns_edp_redirect_conflicting_env(void)
{
	return edp_redirect_conflict(false);
}

[[noreturn]] void ns_edp_stage6_reject_span(uint32_t ea, uint64_t width)
{
	fprintf(stderr, "[WP3-EDP] FAIL-STOP edge-crossing ea=%08x width=%llu\n", ea, (unsigned long long)width);
	fflush(stderr);
	abort();
}

bool ns_edp_redirect_arm_stage6(void)
{
	if (const char *conflict = edp_redirect_conflict(true)) {
		fprintf(stderr, "[WP3-EDP] REFUSED reason=%s\n", conflict);
		return false;
	}
	ns_edp_stage6_armed = true;
	ns_edp_redirect_armed = 1;
	// Keep the IPL mirror's pre-activation behavior and count its equal reads
	// after activation. Its two operands then resolve to the same bytes.
	ns_edp_redirect_allow_ipl_mirror = 1;
	fprintf(stderr, "[WP3-EDP] ARMED route=aperture-redirect jit=xlate-cache-and-legacy-tail\n");
	atexit(report_atexit);
	return true;
}

bool ns_edp_redirect_reset_stage6(void)
{
	if (!ns_edp_stage6_armed || ns_edp_redirect_live_edp == 0)
		return false;
	// The next NanoKernel generation must publish its own EDP after reset.
	ns_edp_redirect_live_edp = 0;
	ns_edp_redirect_jit_base = 0;
	ns_edp_redirect_scalar_base = 0;
	free(s_act);
	s_act = NULL;
	return true;
}

void ns_edp_redirect_arm_for_test(void)
{
	ns_edp_redirect_armed = 1;
}

void ns_edp_redirect_reset_for_test(void)
{
	ns_edp_redirect_armed = 0;
	ns_edp_stage6_armed = false;
	ns_coherent_vmon_active = false;
	ns_edp_redirect_live_edp = 0;
	ns_kdp_inforec_alias_live_kdp = 0;
	ns_irp_redirect_live_irp = 0;
	memset(&ns_irp_redirect_stats, 0, sizeof(ns_irp_redirect_stats));
	ns_edp_redirect_jit_base = 0;
	ns_edp_redirect_scalar_base = 0;
	memset(ns_edp_redirect_count, 0, sizeof(ns_edp_redirect_count));
	memset(ns_edp_redirect_straddle, 0, sizeof(ns_edp_redirect_straddle));
	memset(ns_edp_redirect_copier_skip, 0, sizeof(ns_edp_redirect_copier_skip));
	ns_edp_redirect_jit_emitted = 0;
	ns_edp_redirect_jit_refused_sites = 0;
	ns_edp_redirect_allow_ipl_mirror = 0;
	memset(s_ipl_visits, 0, sizeof(s_ipl_visits));
	memset(s_ipl_equal, 0, sizeof(s_ipl_equal));
	memset(s_ipl_copies, 0, sizeof(s_ipl_copies));
	memset(s_ipl_self, 0, sizeof(s_ipl_self));
	free(s_act);
	s_act = NULL;
}

void ns_edp_redirect_arm_value(const char *v)
{
	static bool resolved = false;
	if (resolved) return;
	resolved = true;
	if (!v) return;
	if (strcmp(v, "1") != 0) {
		fprintf(stderr, "[EDP-REDIRECT] NOT-ARMED NS_M18_EDP_REDIRECT=%s (only \"1\" arms)\n", v);
		return;
	}
	const char *conflict = ns_edp_redirect_conflicting_env();
	if (conflict) {
		fprintf(stderr,
		        "[EDP-REDIRECT] REFUSED: NS_M18_EDP_REDIRECT=1 with %s set. The one-page "
		        "redirect requires every forge<->live EmulatorData copier and every competing "
		        "EDP mapping OFF (#1620 T1a). Unset one of them.\n", conflict);
		fflush(stderr);
		exit(2);
	}
	ns_edp_redirect_arm_for_test();
	{
		const char *allow = getenv("NS_M18_EDP_REDIRECT_ALLOW_IPL_MIRROR");
		if (allow && strcmp(allow, "1") == 0) {
			ns_edp_redirect_allow_ipl_mirror = 1;
			const char *m = getenv("NS_M18_IPL_MIRROR");
			fprintf(stderr,
			        "[EDP-REDIRECT] !!! OVERRIDE ARMED NS_M18_EDP_REDIRECT_ALLOW_IPL_MIRROR=1 "
			        "(#1620 T4 DIAGNOSTIC, NOT A PRODUCT CONFIG): NS_M18_IPL_MIRROR refusal "
			        "LIFTED, NS_M18_IPL_MIRROR=%s; every other copier is still refused; "
			        "mirror copies are counted per site as self-copy or cross-page, before "
			        "and after activation !!!\n", m ? m : "(unset)");
		}
	}
	fprintf(stderr,
	        "[EDP-REDIRECT] ARMED (#1620 T1a) page=[68fff000,69000000) -> live KDP+0x1000 at "
	        "the [ECB-REPUB] seam; paths=W-A interp router, W-B ijit scalar realm, W-D host "
	        "vm_do_get_real_address, W-J emit_shadow_base (translation-time); seed=word-wise "
	        "live-zero-takes-forge, live wins; copiers skipped=republish memcpy, CB restore, "
	        "launch-CB, SWI mailbox; not redirected: 68ffe KDP, 68ffc/68ffd, 5ffff alias, "
	        "page-end straddles\n");
	fflush(stderr);
	atexit(report_atexit);
}

static void activate_edp_redirect_common(uint32_t live_edp, uint64_t vm_base_diff,
                                         uint8_t *live_host, uint8_t *forge_host,
                                         uint8_t *forge_emu_host, unsigned shadow_active,
                                         bool seed_words)
{
	if (!ns_edp_redirect_armed || ns_edp_redirect_live_edp != 0 || live_edp == 0) return;
	if (!live_host || !forge_host) {
		fprintf(stderr, "[EDP-REDIRECT] ACTIVATION REFUSED live_edp=%08x: host pointer "
		        "unavailable (live=%p forge=%p); the gate stays inactive\n",
		        live_edp, (void *)live_host, (void *)forge_host);
		return;
	}
	s_act = (Activation *)calloc(1, sizeof(Activation));
	if (!s_act) {
		fprintf(stderr, "[EDP-REDIRECT] ACTIVATION REFUSED: out of memory\n");
		return;
	}
	s_act->live_edp = live_edp;
	s_act->shadow_active = shadow_active;
	s_act->live_host = live_host;
	s_act->forge_host = forge_host;
	s_act->forge_emu_host = forge_emu_host;
	if (seed_words) {
		ns_edp_redirect_seed_words(live_host, forge_host, &s_act->seed, kMaxConflictRecord,
		                           s_act->conflict_off, s_act->conflict_live,
		                           s_act->conflict_forge, s_act->seeded_off, s_act->seeded_val,
		                           kMaxSeededRecord, ns_edp_stage6_armed);
	}
	memcpy(s_act->forge_at_activation, forge_host, NS_EDP_REDIRECT_PAGE);
	if (forge_emu_host)
		memcpy(s_act->forge_emu_at_activation, forge_emu_host, NS_EDP_REDIRECT_PAGE);
	/* Publish the JIT base first, then the C gate: a JIT access reads only the base, a C
	 * seam only live_edp, and both are written on the emulator thread at a trap seam. */
	ns_edp_redirect_jit_base =
		vm_base_diff + (uint64_t)live_edp - (uint64_t)NS_EDP_REDIRECT_FORGE_EDP;
	ns_edp_redirect_live_edp = live_edp;
	s_act->active = 1;
	if (!seed_words)
		return;
	const NsEdpSeedResult &r = s_act->seed;
	if (ns_edp_stage6_armed)
		fprintf(stderr, "[WP3-EDP] ACTIVE live=%08x forge_owned_changes=%u\n",
		        live_edp, r.forge_owned_changes);
	fprintf(stderr,
	        "[EDP-REDIRECT] ACTIVE live_edp=%08x forge=68fff000 jit_base=%016llx "
	        "shadow_active=%u seed: seeded=%u (cb_region=%u) kept_live=%u both_zero=%u "
	        "conflicts=%u (%s)\n",
	        live_edp, (unsigned long long)ns_edp_redirect_jit_base, shadow_active, r.seeded,
	        r.seeded_cb, r.kept_live, r.both_zero, r.conflicts, ns_edp_stage6_armed ? "live wins outside forge-owned range" : "live wins");
	for (unsigned i = 0; i < r.seeded && i < (unsigned)kMaxSeededRecord; i++)
		fprintf(stderr, "[EDP-REDIRECT] SEED +%03x := %08x (live was 0)%s\n",
		        s_act->seeded_off[i], s_act->seeded_val[i],
		        (s_act->seeded_off[i] >= 0x100 && s_act->seeded_off[i] < 0x200) ?
		        " CB-region" : "");
	if (r.seeded > (unsigned)kMaxSeededRecord)
		fprintf(stderr, "[EDP-REDIRECT] SEED ... %u more not listed\n",
		        r.seeded - (unsigned)kMaxSeededRecord);
	for (unsigned i = 0; i < r.conflicts && i < (unsigned)kMaxConflictRecord; i++)
		fprintf(stderr, "[EDP-REDIRECT] CONFLICT +%03x live=%08x forge=%08x (kept live)\n",
		        s_act->conflict_off[i], s_act->conflict_live[i], s_act->conflict_forge[i]);
	fflush(stderr);
}

void ns_edp_redirect_activate(uint32_t live_edp, uint64_t vm_base_diff, uint8_t *live_host,
                              uint8_t *forge_host, uint8_t *forge_emu_host,
                              unsigned shadow_active)
{
	activate_edp_redirect_common(live_edp, vm_base_diff, live_host, forge_host,
	                             forge_emu_host, shadow_active, true);
}

void ns_edp_redirect_restore_active(uint32_t live_edp, uint64_t vm_base_diff, uint8_t *live_host,
                                    uint8_t *forge_host, uint8_t *forge_emu_host,
                                    unsigned shadow_active)
{
	activate_edp_redirect_common(live_edp, vm_base_diff, live_host, forge_host,
	                             forge_emu_host, shadow_active, false);
}

void ns_edp_redirect_note_ipl_mirror(unsigned poll, int site, uint32_t live_cell,
                                     uint32_t forge_cell)
{
	if (!ns_edp_redirect_armed || poll > 1) return;
	const unsigned ph = ns_edp_redirect_live_edp != 0 ? 1 : 0;
	s_ipl_visits[poll][ph]++;
	if (site < 0 || site >= NS_EDP_IPL_MIRROR_SITES) {
		s_ipl_equal[poll][ph]++;
		return;
	}
	s_ipl_copies[site][ph]++;
	/* Self-copy: both cells resolve to the same guest cell (hence the same NATMEM host
	 * bytes) under the redirect mapping in force at the moment of the copy. */
	if (ns_edp_redirect_resolve_cell(live_cell) == ns_edp_redirect_resolve_cell(forge_cell))
		s_ipl_self[site][ph]++;
}

unsigned ns_edp_redirect_report(FILE *out)
{
	unsigned lines = 0;
	if (!ns_edp_redirect_armed) {
		fprintf(out, "[EDP-REDIRECT] SUMMARY armed=0\n");
		return 1;
	}
	if (!s_act || !s_act->active) {
		fprintf(out, "[EDP-REDIRECT] SUMMARY armed=1 activated=0: the [ECB-REPUB] seam never "
		        "activated the redirect, so every count below is a NON-MEASUREMENT, which is "
		        "NOT a count of 0\n");
		lines++;
	} else {
		fprintf(out, "[EDP-REDIRECT] SUMMARY armed=1 activated=1 live_edp=%08x "
		        "activated_after_publish=%u\n", s_act->live_edp, s_act->shadow_active);
		lines++;
	}
	for (unsigned p = 0; p < NS_EDP_REDIRECT_PATHS; p++) {
		if (p < NS_EDP_REDIRECT_W_J_LEGACY_NATMEM)
			fprintf(out, "[EDP-REDIRECT] PATH %-32s redirected pre_publish=%llu "
			        "post_publish=%llu straddle_refused=%llu\n", kPathName[p],
			        (unsigned long long)ns_edp_redirect_count[p][0],
			        (unsigned long long)ns_edp_redirect_count[p][1],
			        (unsigned long long)ns_edp_redirect_straddle[p]);
		else
			fprintf(out, "[EDP-REDIRECT] PATH %-32s redirected executed=%llu "
			        "(no pre/post split; legacy lanes stop at publish)\n", kPathName[p],
			        (unsigned long long)ns_edp_redirect_count[p][0]);
		lines++;
	}
	if (ns_edp_redirect_allow_ipl_mirror) {
		for (unsigned p = 0; p < 2; p++) {
			fprintf(out, "[EDP-REDIRECT] IPL-MIRROR-OVERRIDE poll=%s visits pre_activation=%llu "
			        "post_activation=%llu no_copy(live==forge) pre=%llu post=%llu\n",
			        p == 0 ? "dec_seam" : "ext_rfi",
			        (unsigned long long)s_ipl_visits[p][0], (unsigned long long)s_ipl_visits[p][1],
			        (unsigned long long)s_ipl_equal[p][0], (unsigned long long)s_ipl_equal[p][1]);
			lines++;
		}
		for (unsigned c = 0; c < NS_EDP_IPL_MIRROR_SITES; c++) {
			fprintf(out, "[EDP-REDIRECT] IPL-MIRROR-OVERRIDE copy site=%s pre_activation "
			        "copies=%llu self=%llu cross_page=%llu | post_activation copies=%llu "
			        "self=%llu cross_page=%llu\n", kIplSite[c],
			        (unsigned long long)s_ipl_copies[c][0], (unsigned long long)s_ipl_self[c][0],
			        (unsigned long long)(s_ipl_copies[c][0] - s_ipl_self[c][0]),
			        (unsigned long long)s_ipl_copies[c][1], (unsigned long long)s_ipl_self[c][1],
			        (unsigned long long)(s_ipl_copies[c][1] - s_ipl_self[c][1]));
			lines++;
		}
	}
	fprintf(out, "[EDP-REDIRECT] W-J translation-time tails_emitted=%llu refused_sites=%llu "
	        "(emitted counts are sites compiled, not accesses)\n",
	        (unsigned long long)ns_edp_redirect_jit_emitted,
	        (unsigned long long)ns_edp_redirect_jit_refused_sites);
	lines++;
	for (unsigned c = 0; c < NS_EDP_COPIERS; c++) {
		fprintf(out, "[EDP-REDIRECT] COPIER-SKIP %s=%llu\n", kCopierName[c],
		        (unsigned long long)ns_edp_redirect_copier_skip[c]);
		lines++;
	}
	/* #1621 (unconditional; report-only). WHY (technical): this report also runs from the
	 * atexit chain after a host SIGSEGV, and #1620 T10 faulted HERE reading live_host+0x70
	 * (host 0x40000fdff070): the NATMEM view of the live EDP page was no longer mapped by
	 * the time the report ran, so the second fault truncated every later atexit report
	 * ($AF0 was lost).  WHY (plain): the crash report crashed and hid the evidence.
	 * Each host page is probed before it is read; an unreadable one prints UNMEASURED,
	 * which is NOT a zero and NOT a value.  The probe changes nothing the guest sees. */
	const bool live_ok = s_act && s_act->active && s_act->live_host &&
		ns_host_span_readable((uintptr_t)s_act->live_host, NS_EDP_REDIRECT_PAGE);
	if (s_act && s_act->active && !live_ok) {
		fprintf(out, "[EDP-REDIRECT] LIVE-AT-EXIT UNMEASURED (live EDP host page %p not "
		        "readable at report time, e.g. a crash exit; not a value)\n",
		        (void *)s_act->live_host);
		lines++;
	}
	if (live_ok) {
		const uint8_t *l = s_act->live_host;
		/* The cells the #1603 layers are about, read from the page the NK owns. */
		fprintf(out, "[EDP-REDIRECT] LIVE-AT-EXIT +070=%04x +140=%08x +144=%08x +14c=%08x "
		        "+154=%08x +15c=%08x +184=%08x +194=%08x +19c=%08x +1c8=%08x +1d0=%08x "
		        "+400=%08x\n",
		        ((unsigned)l[0x70] << 8) | l[0x71], be32(l + 0x140), be32(l + 0x144),
		        be32(l + 0x14c), be32(l + 0x154), be32(l + 0x15c), be32(l + 0x184),
		        be32(l + 0x194), be32(l + 0x19c), be32(l + 0x1c8), be32(l + 0x1d0),
		        be32(l + 0x400));
		lines++;
	}
	if (s_act && s_act->active) {
		/* In-band witness for accesses the seams cannot see: if anything still wrote the
		 * forge page after activation (a cached pointer, a direct host-view index, an
		 * unredirected JIT form), these word counts are non-zero. */
		const bool forge_ok = s_act->forge_host &&
			ns_host_span_readable((uintptr_t)s_act->forge_host, NS_EDP_REDIRECT_PAGE);
		const bool emu_ok = s_act->forge_emu_host &&
			ns_host_span_readable((uintptr_t)s_act->forge_emu_host, NS_EDP_REDIRECT_PAGE);
		if (forge_ok)
			fprintf(out, "[EDP-REDIRECT] FORGE-AFTER-ACTIVATION natmem_words_changed=%u "
			        "emu_words_changed=%s\n",
			        diff_words(s_act->forge_at_activation, s_act->forge_host),
			        s_act->forge_emu_host ? "" : "UNMEASURED(no NATMEM_EMU view)");
		else
			fprintf(out, "[EDP-REDIRECT] FORGE-AFTER-ACTIVATION natmem_words_changed="
			        "UNMEASURED(forge host page not readable at report time)\n");
		if (s_act->forge_emu_host) {
			if (emu_ok)
				fprintf(out, "[EDP-REDIRECT] FORGE-AFTER-ACTIVATION emu_words_changed=%u\n",
				        diff_words(s_act->forge_emu_at_activation, s_act->forge_emu_host));
			else
				fprintf(out, "[EDP-REDIRECT] FORGE-AFTER-ACTIVATION emu_words_changed="
				        "UNMEASURED(NATMEM_EMU forge page not readable at report time)\n");
		}
		lines += s_act->forge_emu_host ? 2 : 1;
	}
	fprintf(out, "[EDP-REDIRECT] END lines=%u\n", lines + 1);
	return lines + 1;
}

void ns_irp_redirect_note_arm(uint32_t live_irp)
{
	ns_irp_redirect_stats.generation++;
	ns_irp_redirect_stats.last_live_irp = live_irp;
	ns_irp_redirect_stats.jit_reported[0] = 0u;
	ns_irp_redirect_stats.jit_reported[1] = 0u;
	ns_irp_redirect_stats.interp_reported = 0u;
	ns_irp_redirect_stats.host_reported = 0u;
	if (!s_irp_atexit_registered) {
		s_irp_atexit_registered = true;
		atexit(irp_report_atexit);
	}
}

void ns_irp_redirect_note_reset(void)
{
	if (ns_irp_redirect_stats.generation == 0u)
		return;
	fprintf(stderr, "[WP3-IRP] RESET gen=%u prev_live_irp=%08x\n",
	        ns_irp_redirect_stats.generation, ns_irp_redirect_stats.last_live_irp);
}

unsigned ns_irp_redirect_report(FILE *out)
{
	if (!out || ns_irp_redirect_stats.generation == 0u)
		return 0u;
	fprintf(out,
	        "[WP3-IRP] SUMMARY gens=%u live_irp=%08x active=%u "
	        "jit_fill_r=%llu jit_fill_w=%llu jit_straddle=%llu "
	        "interp_hits=%llu interp_straddle=%llu "
	        "host_hits=%llu host_straddle=%llu\n",
	        ns_irp_redirect_stats.generation,
	        ns_irp_redirect_stats.last_live_irp,
	        ns_irp_redirect_live_irp != 0u ? 1u : 0u,
	        (unsigned long long)ns_irp_redirect_stats.jit_fill[0],
	        (unsigned long long)ns_irp_redirect_stats.jit_fill[1],
	        (unsigned long long)ns_irp_redirect_stats.jit_straddle,
	        (unsigned long long)ns_irp_redirect_stats.interp_hits,
	        (unsigned long long)ns_irp_redirect_stats.interp_straddle,
	        (unsigned long long)ns_irp_redirect_stats.host_hits,
	        (unsigned long long)ns_irp_redirect_stats.host_straddle);
	return 1u;
}
