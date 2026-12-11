/*
 *  edp_redirect.h -- #1620 arm T1a (NS_M18_EDP_REDIRECT, default OFF): one EmulatorData page.
 *
 *  WHAT (technical). After the NanoKernel relocates its kernel data, every access to the
 *  forge EmulatorData page [0x68fff000,0x69000000) is sent to the live EmulatorData page
 *  (live KDP + 0x1000, a RAM page the NK owns) in software, at each access path the
 *  #1620 T0/T0.1 access census (draft PR #1631; an instrument, not in this tree) measured as live:
 *    W-A  interpreter source router      (ppc_data_shadow_address)
 *    W-B  canonical ijit scalar realm     (ppc_jit_canonical_scalar_realm + its EMU arm)
 *    W-D  host C++                        (vm_do_get_real_address_access: Mac2HostAddr,
 *                                          ReadMacInt*, WriteMacInt*, vm_memcpy, ...)
 *    W-J  JIT inline address former       (emit_shadow_base; legacy arena, legacy natmem and
 *                                          canonical lanes), emitted only when the gate was
 *                                          armed at TRANSLATION time
 *  No host page is remapped or aliased: every redirected access is handed a pointer into the
 *  NATMEM view of the live page (VMBaseDiff + live_edp + offset), the same host bytes the
 *  NanoKernel reads and writes.
 *
 *  WHY (plain). On a real Mac the 68k emulator's EmulatorData (logical 0x68fff000) and the
 *  NanoKernel's ContextBlock page (physical, KDP+0x1000) are ONE page joined by the MMU
 *  (QEMU oracle, #1620). We built two and copied cells between them. Each missing copy was a
 *  wall: exception enables never reached the kernel (the blue task was terminated), the
 *  fault address never reached the emulator (SysError 1), and CB+0x5c was 0 on the forge
 *  side (return to PPC 0). Redirecting the accesses removes the copies instead of adding a
 *  thirteenth one. The maintainer chose this (option D) over a host page share (option A)
 *  because host pages are 16 KiB and a share would alias three neighbouring guest pages.
 *
 *  ACTIVATION. The live page is only known once the NK has set SDR1 and the ECB republish
 *  seam (ns_nk_republish_ecb_live, receipt [ECB-REPUB] live KDP=...) runs. That is the
 *  earliest point, and it is where the gate activates. Before it, the forge page IS the
 *  EmulatorData page (the Trampoline boots the NK with KDP=0x68ffe000), so nothing is
 *  redirected. T0.1 measured the P1 window ([DR68K] -> [ECB-REPUB]) at ~10 ms; the heavy
 *  emulator/NK traffic (47M legacy-JIT accesses) all falls after activation.
 *
 *  SEED RULE (once, at activation). For each big-endian 32-bit word of the page: if the
 *  live word is zero and the forge word is not, copy the forge word; otherwise keep live.
 *  A word where both are non-zero and differ is a CONFLICT: live wins and it is printed.
 *  Justification: the census (i1620-t01 prepub.txt) shows the only pre-activation forge-EDP
 *  writers are host C++ InitAll/trampoline writes in P0 (+0x1fc, +0x2c4, +0x2ec, +0x7fc,
 *  +0x800..+0xa18) plus UNSPLIT pointer hand-outs at +0x000; the live page's non-zero cells
 *  at that moment are the NK's own (InitEmulator's CB at +0x100..+0x200). "Live wins" keeps
 *  the NK's authentic values; "zero takes forge" carries the producer writes that only ever
 *  reached the forge page. Word, not byte, granularity so a partially-zero live word is
 *  never spliced with forge bytes into a value neither side wrote. This SUPERSEDES the
 *  republish memcpy + CB snapshot restore, which are skipped (and counted) under the gate.
 *
 *  COPIERS. With the gate on, no forge<->live copier may run: the flags that would add one
 *  (NS_M18_EDP_PROPAGATE and the others in ns_edp_redirect_conflicting_env) make the process
 *  refuse to start, loudly. The default-on copiers (republish memcpy, CB restore, launch-CB
 *  +0x184/+0x194/+0x19c propagation, SWI mailbox forge<->live) are skipped and counted.
 *
 *  DELIBERATE LIMITS (do not widen without a new measurement):
 *   - EDP page only. Forge KDP (0x68ffe000) is T1b; 0x68ffc000/0x68ffd000 are never
 *     redirected (unmapped in emulator context on the oracle).
 *   - The second shm alias 0x5ffff000 (T0: effectively unused) is not redirected.
 *   - An operand that starts inside the page but runs past its end (ea+width > 0x69000000)
 *     is NOT redirected and is counted as straddle_refused (W-A, W-B, W-D; the W-J tail
 *     refuses it without counting). One that starts below the page is not redirected and
 *     not counted.
 *   - Host code that indexes a host view directly (ns_m18_natmem_emu_base + ea,
 *     RAMBaseHost + ea) or caches a Mac2HostAddr pointer taken before activation is not
 *     seen. The exit report hashes both forge views to show whether anything still wrote
 *     the forge page after activation.
 *   - Counters are plain (non-atomic) increments: totals, not exact under host threads.
 */
#ifndef NS_EDP_REDIRECT_H
#define NS_EDP_REDIRECT_H

#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { NS_EDP_REDIRECT_FORGE_EDP = 0x68fff000u, NS_EDP_REDIRECT_PAGE = 0x1000u };

/* Redirect paths. W-J lanes are legacy/canonical x natmem/arena, as ppc-jit.cpp emit_load_mem_base selects them. */
enum {
	NS_EDP_REDIRECT_W_A = 0,
	NS_EDP_REDIRECT_W_B = 1,
	NS_EDP_REDIRECT_W_D = 2,
	NS_EDP_REDIRECT_W_J_LEGACY_NATMEM = 3,
	NS_EDP_REDIRECT_W_J_LEGACY_ARENA = 4,
	NS_EDP_REDIRECT_W_J_CANON_NATMEM = 5,
	NS_EDP_REDIRECT_W_J_CANON_ARENA = 6,
	NS_EDP_REDIRECT_PATHS = 7
};
/* Default-on copiers the gate skips (counted so a skip is never silent). */
enum {
	NS_EDP_COPIER_REPUBLISH_MEMCPY = 0,
	NS_EDP_COPIER_CB_RESTORE = 1,
	NS_EDP_COPIER_LAUNCH_CB = 2,
	NS_EDP_COPIER_SWI_LAYOUT = 3,
	NS_EDP_COPIER_SWI_DELIVER = 4,
	NS_EDP_COPIER_SWI_DELIVER_V0213 = 5,
	NS_EDP_COPIERS = 6
};

/* 1 when NS_M18_EDP_REDIRECT=1 was resolved at startup (translation-time emission gate). */
extern uint8_t ns_edp_redirect_armed;
extern bool ns_edp_stage6_armed;
/* Guest physical base of the live EDP page; 0 until activation. Read on every seam. */
extern uint32_t ns_edp_redirect_live_edp;
/* Host base such that base + ea == host pointer to live_edp + (ea - 0x68fff000); 0 until
 * activation. The W-J emitted tail loads this cell on every in-window access. */
extern uint64_t ns_edp_redirect_jit_base;
/* Base the ijit EMU_DIRECT arm loads (when armed at translation): the realm call sets it to
 * ns_m18_natmem_emu_base normally and to ns_edp_redirect_jit_base for a redirected operand. */
extern uint64_t ns_edp_redirect_scalar_base;
/* [path][0 = before VM shadow publish, 1 = after]. W-J lanes use slot 0 only (no split). */
extern uint64_t ns_edp_redirect_count[NS_EDP_REDIRECT_PATHS][2];
extern uint64_t ns_edp_redirect_straddle[NS_EDP_REDIRECT_PATHS];
extern uint64_t ns_edp_redirect_copier_skip[NS_EDP_COPIERS];
/* Translation-time W-J bookkeeping: tails emitted, and armed sites that could not carry one. */
extern uint64_t ns_edp_redirect_jit_emitted;
extern uint64_t ns_edp_redirect_jit_refused_sites;

/* Explicit experiment stop for an operand whose bytes require two backings. */
[[noreturn]] void ns_edp_stage6_reject_span(uint32_t ea, uint64_t width);

/* Pure mapping (unit-tested). Returns 1 and sets *out_pa when [ea,ea+width) lies wholly inside
 * the forge EDP page and live_edp != 0; width 0 means "pointer, extent unknown" and only the
 * start is checked. Returns 0 otherwise. Sets *straddle (if non-NULL) when the operand starts
 * inside the page but runs past its end. */
int ns_edp_redirect_map(uint32_t live_edp, uint32_t ea, uint32_t width, uint32_t *out_pa,
                        int *straddle);

/* Pure seed (unit-tested). Word-granular, see SEED RULE above. conflict_off/_live/_forge may be
 * NULL; up to max_record conflicts are recorded. */
struct NsEdpSeedResult {
	unsigned seeded;
	unsigned kept_live;
	unsigned both_zero;
	unsigned conflicts;
	unsigned forge_owned_changes;
	unsigned seeded_cb;   /* seeded words inside the CB region +0x100..+0x200 */
};
void ns_edp_redirect_seed_words(uint8_t *live_page, const uint8_t *forge_page,
                                struct NsEdpSeedResult *result, unsigned max_record,
                                uint32_t *conflict_off, uint32_t *conflict_live,
                                uint32_t *conflict_forge, uint32_t *seeded_off,
                                uint32_t *seeded_val, unsigned max_seeded_record,
                                bool stage6 = false);

/* Names of flags that add a forge<->live copier or a competing EDP mapping. Returns the first
 * one set in the environment (NULL if none). "Set" = non-empty and not "0", except
 * NS_M18_LIVE_KDP / NS_M18_NK_SUPERVISOR, which conflict when explicitly "0". */
const char *ns_edp_redirect_conflicting_env(void);

/* Resolves NS_M18_EDP_REDIRECT once. Exactly "1" arms; any other value prints NOT-ARMED. On a
 * conflict prints [EDP-REDIRECT] REFUSED and exits the process with status 2. */
void ns_edp_redirect_arm_value(const char *value);
/* Caller must already have admitted the exact Stage 6 architecture. */
bool ns_edp_redirect_arm_stage6(void);
/* Clear publication at a NewWorld boot-generation boundary. True if the
 * caller must invalidate cached serving routes before the CPU runs again. */
bool ns_edp_redirect_reset_stage6(void);
/* Test seams. */
void ns_edp_redirect_arm_for_test(void);
void ns_edp_redirect_reset_for_test(void);

/* Activation at the republish seam. live_host/forge_host are the NATMEM host pointers of the
 * two pages; forge_emu_host is the NATMEM_EMU view of the forge page (NULL if not built).
 * Seeds once, publishes the redirect, prints the ACTIVE receipt. Idempotent. */
void ns_edp_redirect_activate(uint32_t live_edp, uint64_t vm_base_diff, uint8_t *live_host,
                              uint8_t *forge_host, uint8_t *forge_emu_host,
                              unsigned shadow_active);
/* Snapshot-restore variant: live_edp page in restored RAM already contains post-activation
 * contents, so re-arm redirect pointers WITHOUT seeding from stale forge words. */
void ns_edp_redirect_restore_active(uint32_t live_edp, uint64_t vm_base_diff, uint8_t *live_host,
                                    uint8_t *forge_host, uint8_t *forge_emu_host,
                                    unsigned shadow_active);

/* #1620 T4 DIAGNOSTIC OVERRIDE: NS_M18_EDP_REDIRECT_ALLOW_IPL_MIRROR=1 (default OFF).
 *
 * WHAT (technical). Removes NS_M18_IPL_MIRROR, and only it, from the refusal list, so the
 * redirect can run with the EDP+0x70 IPL mirror still on. Every other copier stays refused.
 * Once the redirect is active, W-D resolves the mirror's forge cell (0x68fff070) to
 * live_edp+0x70, so both halves of each mirror read the same host bytes; a copy, if one
 * ever happens, writes a cell onto itself. The counters report that per call site and per
 * phase (before / after activation), so "the mirror went silent" is a counted equal-skip,
 * not an absent log line.
 *
 * WHY (plain). T2 changed two things at once (redirect on, mirror off) because the gate
 * refused the mirror. Mirror-off alone (C3) never published the VM, so it could not separate
 * them. This override is the confound split: redirect on, mirror left at its profile default.
 *
 * LIMITS. Diagnostic only; NOT a product configuration and not evidence that the mirror is
 * safe to combine with the redirect in general. The self-copy test compares resolved guest
 * cells (redirect mapping applied); that equals host-page identity only because both cells
 * are reached through the one NATMEM view. It does not see a host-view index that bypasses
 * vm_do_get_real_address. Before activation the mirror copies between two distinct pages
 * exactly as on the control; those copies are reported in their own phase column. */
extern uint8_t ns_edp_redirect_allow_ipl_mirror;
enum {
	NS_EDP_IPL_MIRROR_DEC_LIVE_TO_FORGE = 0, /* DEC-seam poll: NK post */
	NS_EDP_IPL_MIRROR_DEC_FORGE_TO_LIVE = 1, /* DEC-seam poll: 68k retirement */
	NS_EDP_IPL_MIRROR_EXT_RFI = 2,           /* ExternalInt6 rfi publication, live->forge */
	NS_EDP_IPL_MIRROR_SITES = 3
};
/* poll: 0 = DEC seam, 1 = EXT rfi seam. Called once per mirror visit (after its own enable
 * gate and address checks) with the copy site taken, or -1 when nothing was written. Counts
 * only while the redirect is armed; costs nothing otherwise. */
void ns_edp_redirect_note_ipl_mirror(unsigned poll, int site, uint32_t live_cell,
                                     uint32_t forge_cell);

/* Exit report; returns lines written. */
unsigned ns_edp_redirect_report(FILE *out);

#ifdef __cplusplus
}
#endif

/* Hot-path filter shared by the C seams. Returns the in-page offset (0..0xfff) when the operand
 * must be redirected, else -1. Counts nothing: the caller counts on its own path. */
static inline bool ns_edp_crosses_edge(uint32_t ea, uint64_t width)
{
	if (width <= 1)
		return false;
	const uint32_t delta = ea - NS_EDP_REDIRECT_FORGE_EDP;
	if (delta < NS_EDP_REDIRECT_PAGE)
		return width > NS_EDP_REDIRECT_PAGE - delta;
	return ea < NS_EDP_REDIRECT_FORGE_EDP && width > NS_EDP_REDIRECT_FORGE_EDP - ea;
}

/* The XLATE miss flags limit the span to one byte of width. Adding width-1
 * moves a lower-edge crossing to [0,width-1) and an upper-edge crossing to
 * the same range one page higher. Clear the page bit to test both. A bounded
 * inline check keeps ordinary translation misses out of the refusal path. */
static inline bool ns_edp_crosses_edge_u8(uint32_t ea, uint8_t width)
{
	static_assert(NS_EDP_REDIRECT_PAGE == 4096, "EDP edge fold requires a 4 KiB page");
	if (width <= 1)
		return false;
	const uint32_t tail = width - 1;
	const uint32_t shifted = ea - NS_EDP_REDIRECT_FORGE_EDP + tail;
	return (shifted & ~uint32_t(NS_EDP_REDIRECT_PAGE)) < tail;
}

static inline void ns_edp_stage6_guard_span(uint32_t ea, uint64_t width)
{
	if (__builtin_expect(ns_edp_stage6_armed, 0) && ns_edp_redirect_live_edp &&
	    ns_edp_crosses_edge(ea, width))
		ns_edp_stage6_reject_span(ea, width);
}

static inline int ns_edp_redirect_offset(uint32_t ea, uint32_t width)
{
	if (__builtin_expect(ns_edp_redirect_live_edp == 0, 1)) return -1;
	const uint32_t d = ea - (uint32_t)NS_EDP_REDIRECT_FORGE_EDP;
	if (d >= (uint32_t)NS_EDP_REDIRECT_PAGE || width > (uint32_t)NS_EDP_REDIRECT_PAGE - d) {
		// Legacy serving keeps its old fallback. The shared page would instead
		// expose stale forge bytes, so the opt-in experiment stops at either edge.
		ns_edp_stage6_guard_span(ea, width);
		return d >= (uint32_t)NS_EDP_REDIRECT_PAGE ? -1 : -2;
	}
	return (int)d;
}

/* Guest cell an access of width 2 to `ea` reaches right now (the redirect mapping applied). */
static inline uint32_t ns_edp_redirect_resolve_cell(uint32_t ea)
{
	const int off = ns_edp_redirect_offset(ea, 2);
	return off >= 0 ? ns_edp_redirect_live_edp + (uint32_t)off : ea;
}

#endif /* NS_EDP_REDIRECT_H */
