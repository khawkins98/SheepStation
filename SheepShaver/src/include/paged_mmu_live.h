/*
 *  paged_mmu_live.h — S1 live-MMU translation-state manager (T1, softmmu-only)
 *
 *  The offline core of the S1 live paged MMU (plan rev-2, ★B1 softmmu-only — the
 *  window is DEFERRED). Holds the shadow (SR/BAT/SDR1) the NK programs at runtime,
 *  and routes each guest effective address to one of two regimes:
 *
 *    PML_IDENTITY — V=P: the EA is accessed at its own physical address (the bulk of
 *                   traffic: RAM, ROM, NK code — none of which the NK remaps). The
 *                   caller uses the bare NATMEM path; NO per-access translation.
 *    PML_SOFTMMU  — the EA falls in a NON-IDENTITY region the NK has remapped (a
 *                   BAT window where BEPI≠BRPN — e.g. the wall's DBAT1
 *                   0x68000000→0x00f00000 — or, post-wall, a page-table-translated
 *                   EA). Resolved by paged_mmu_translate() (BAT-first, then HTAB walk).
 *
 *  This module is PURE + OFFLINE: no emulator/glue dependency, no host VM, gated by
 *  its callers (it does nothing until the interception sites feed it notify_* and the
 *  consult calls route()). It unit-tests standalone against the harvested NK oracle,
 *  exactly like paged_mmu.cpp and dolphin_bat_arena.cpp.
 *
 *  ★B1: SOFTMMU-ONLY. The dolphin_bat_arena window is NOT used here — its "proven
 *  BAT-only" opt-in predicate is unprovable with the init-only oracle; softmmu (which
 *  walks the live HTAB and is immune to the PTE-engine stale-PA hole) is the default
 *  for all non-identity EAs. The window returns as a post-harvest perf milestone.
 *  ★B2: the correctness gate uses the UNCACHED paged_mmu_translate walker (no TLB cache).
 */
#ifndef PAGED_MMU_LIVE_H
#define PAGED_MMU_LIVE_H

#include <stdint.h>
#include "paged_mmu.h"

#ifdef __cplusplus
/* CPU-owned NS_M18_PAGED_MMU && NkSupervisorEnabled gate, with its existing
 * C++ linkage. Host-thread users need this declaration without importing CPU/JIT headers
 * and their legacy math macros. The implementation remains in ppc-cpu.cpp. */
bool PagedMmuEnabled(void);
extern "C" {
#endif

typedef enum {
	PML_IDENTITY = 0,   /* V=P; use the bare EA (no translation) */
	PML_SOFTMMU  = 1,   /* non-identity; *out_pa holds the resolved physical address */
} pml_regime_t;

/* Opaque state: the shadow SR/BAT/SDR1 + the derived non-identity-extent classifier. */
typedef struct paged_mmu_live paged_mmu_live_t;

paged_mmu_live_t *pml_create(void);
void              pml_destroy(paged_mmu_live_t *m);
void              pml_reset(paged_mmu_live_t *m);   /* clear shadow + classifier */

/* Interception notifications — called beside the existing nk_mmu_trace_record sites
 * (ppc-execute.cpp) when the NK programs its MMU. Each updates the shadow and, for
 * BAT, rebuilds the non-identity classifier. */
void pml_notify_sr  (paged_mmu_live_t *m, uint32_t idx /*0..15*/, uint32_t val);
void pml_notify_bat (paged_mmu_live_t *m, uint32_t spr /*528..543 IBAT/DBAT*/, uint32_t val);
void pml_notify_sdr1(paged_mmu_live_t *m, uint32_t val);
void pml_notify_msr (paged_mmu_live_t *m, uint32_t val);

/* Per-access consult (the hot path's slow arm). Returns the regime; on PML_SOFTMMU,
 * *out_pa = paged_mmu_translate(shadow). On PML_IDENTITY, *out_pa is set to `ea`
 * (V=P) for caller convenience. A SOFTMMU EA that translate() cannot resolve
 * (NOT-MAPPED, e.g. an empty HTAB pre-wall) still returns PML_SOFTMMU with
 * *out_pa unchanged and the function value indicating the miss — see pml_route(). */
pml_regime_t pml_route(paged_mmu_live_t *m, uint32_t ea, uint32_t *out_pa);

/* Like pml_route but also reports whether a SOFTMMU EA resolved (true) or missed
 * (false → NOT-MAPPED; the access should fault). IDENTITY always "resolves". */
int pml_translate(paged_mmu_live_t *m, uint32_t ea, uint32_t *out_pa, pml_regime_t *out_regime);

/* Diagnostics (for the micro-test + later live probes): number of non-identity BAT
 * extents currently classified. */
int pml_nonidentity_extent_count(const paged_mmu_live_t *m);

/* OF /mmu map ingestion feeds the production host classifier. pml_translate
 * checks recorded OF maps before BAT-derived nonidentity extents; the newest
 * overlapping record wins, including identity records. This is the host PML
 * routing policy, not proof that guest page tables or DR backing agree. */
void pml_record_of_map(paged_mmu_live_t *m, uint32_t virt, uint32_t phys,
                       uint32_t size, uint32_t mode);

/* Number of OF `/mmu map` records ingested via pml_record_of_map (test observability). */
int pml_of_map_count(const paged_mmu_live_t *m);

/* ★B2 hardening (T1 review, MAJOR finding) — IDENTITY-arm cross-check. When enabled,
 * every EA classified IDENTITY is re-run through paged_mmu_translate(msr_dr=1); if the
 * live SR/SDR1/HTAB actually resolve it to a DIFFERENT physical address (a non-identity
 * PTE we'd otherwise return as a silent wrong V=P read — the exact R-PW1 [OWED] risk),
 * a violation is counted and a [PML-VERIFY] line is emitted to stderr. Off by default
 * (zero cost on the move-the-wall path); the micro-test turns it ON and asserts zero
 * violations, converting the silent hole into a loud failure the moment R-PW1 breaks. */
void pml_set_identity_verify(paged_mmu_live_t *m, int on);
unsigned pml_identity_violations(const paged_mmu_live_t *m);

/* #1151: the violation counter alone cannot make a ZERO believable.  Three outcomes all
 * left it at zero -- the walk agreed (genuinely V=P), the walk found NO translation for an
 * EA we serve flat out of the NATMEM window (a DSI the guest never got to see), or the
 * branch never ran at all.  These counters split them, and re-run the same walk with DR
 * forced on so a stale MSR shadow cannot manufacture the zero either.  Diagnostic only;
 * every field is zero unless pml_set_identity_verify() armed the cross-check. */
enum { PML_VERIFY_PRINT_CAP = 64 };   /* stderr lines per class; counters stay uncapped */
struct pml_verify_counts {
	unsigned long long checked;               /* IDENTITY classifications cross-checked  */
	unsigned long long identity_ok;           /* ... walk resolved to the same address   */
	unsigned long long unmapped;              /* ... walk found no translation at all    */
	unsigned long long violations;            /* ... walk resolved ELSEWHERE (the wall)  */
	unsigned long long dr1_seen;              /* recorded MSR[DR]=1 at check time        */
	unsigned long long dr0_seen;              /* recorded MSR[DR]=0 at check time        */
	unsigned long long dr1_forced_identity;   /* forced-DR=1 arm: same address           */
	unsigned long long dr1_forced_remapped;   /* forced-DR=1 arm: resolved ELSEWHERE     */
	unsigned long long dr1_forced_unmapped;   /* forced-DR=1 arm: no translation         */
	unsigned printed;
	unsigned printed_unmapped;
};
void pml_identity_verify_counts(const paged_mmu_live_t *m, struct pml_verify_counts *out);

/* ---- S1 T3: process singleton + interception wrappers ----------------------
 *
 * The live-boot seam. Mirrors the nk_mmu_trace_record idiom: a single
 * process-global paged_mmu_live instance owned HERE, mutated by free-function
 * wrappers the interpreter calls beside each nk_mmu_trace_record (NO handle held
 * in ppc-execute.cpp). The wrappers lazily create the singleton on first call.
 * The SAME singleton is what the T4 per-access consult will read (pml_live()).
 *
 * Callers MUST gate these on PagedMmuEnabled() — the wrappers themselves do no
 * gating, so the gate-OFF path never reaches them (★B8 compile/early-out at the
 * call site keeps paravirtual byte-identical). idx = SR index 0..15 (notify_sr);
 * spr = 528..543 IBAT/DBAT SPR (notify_bat). */
void pml_live_notify_sr  (uint32_t idx, uint32_t val);
void pml_live_notify_bat (uint32_t spr, uint32_t val);
void pml_live_notify_sdr1(uint32_t val);
void pml_live_notify_msr (uint32_t val);
void pml_live_reset(void);                 /* clear the singleton's shadow (re-init) */
paged_mmu_live_t *pml_live(void);          /* the singleton (created on demand); for the T4 consult */

/* T4a per-access consult (the vm_do_get_real_address hook). EA → physical address:
 * non-identity (NK-remapped) EAs translate to phys; identity EAs + softmmu misses
 * return `ea` unchanged. The legacy HTAB callback is re-entrancy-guarded so its
 * own PTE reads pass through; a declared-flat callback bypasses that guard because
 * it consumes those already-physical addresses directly. Callers gate on
 * PagedMmuEnabled(). */
uint32_t pml_live_consult_ea(uint32_t ea);
/* True only when every byte in the bounded architectural span remains identity
 * under the current live classifier. This prevents a narrow nonidentity BAT
 * extent between scalar endpoints from inheriting direct-aperture authority. */
int pml_live_span_is_identity(uint32_t ea, uint32_t width);

/* Architectural accesses bypass the bootstrap identity classifier and use the
 * current MSR shadow's DR/IR bit respectively. A missing mapping remains a miss
 * so the eventual CPU integration can raise DSI/ISI; neither API takes a
 * pager/VMInit phase input or lets its caller override architectural state. */
int pml_live_translate_arch_data(uint32_t ea, uint32_t *out_pa);
int pml_live_translate_arch_instruction(uint32_t ea, uint32_t *out_pa);

/* Copy the complete architectural register shadow without exposing the singleton or
 * creating it as a side effect.  The canonical transaction takes a value
 * snapshot, then compares it again immediately before mutation; a pointer to
 * mutable PML state would let a later update silently change the evidence being
 * authenticated.  A successful comparison is not mapping, PTE, permission, or
 * endpoint authority: those mutable witnesses still require an immediate live
 * re-walk and revalidation.  Generation remains diagnostic until every guest
 * PTE/TLB lifecycle path participates, so exact field comparison is still required. */
int pml_live_try_arch_state(paged_mmu_arch_state_t *out_state);

/* #1151: the recorded MSR[DR] bit (1 = data translation on).  Diagnostic use only. */
int pml_live_data_translation_on(void);
int pml_live_arch_state_matches(const paged_mmu_arch_state_t *expected);

/* Declare the contract of the HTAB reader installed by boot-time setup.  This is
 * not a cache or an MMU-mode toggle: `on` means the callback consumes the walker's
 * guest-physical PTEG addresses directly, so pml_live_consult_ea() may skip its TLS
 * recursion guard.  `off` means the callback can re-enter vm_do_get_real_address()
 * and therefore still needs that guard.  Keep this declaration synchronized with
 * paged_mmu_set_phys_reader(); do not change it while guest accesses are running. */
void pml_set_phys_reader_flat(int on);

/* Enable the classifier-only identity-page memo. It stores no translated PA and
 * is invalidated by every mutation of the live MMU shadow. Boot-time setup only. */
void pml_set_identity_page_cache(int on);

/* Enable hit/miss/fill accounting for the identity-page memo.  This observer is
 * deliberately separate from the production selector so ordinary accesses do not
 * perform counter writes.  Boot-time setup only. */
void pml_set_identity_page_profile(int on);

/* ---- #1151 advisor spike: NS_M18_HTAB_FAULT (DEFAULT-OFF, diagnostic) ------------
 *
 * The production identity classifier (pml_live_span_is_identity) calls every EA
 * outside a NON-identity DBAT extent "V=P", so a DR=1 access to RAM that no BAT
 * covers is served flat and never consults the HTAB. Real hardware walks the HTAB
 * and raises a DSI on a miss; the NanoKernel's PutPTE (KDP.NKInfo.HashTableCreateCount)
 * runs only from that DSI. This spike replaces the identity predicate, post
 * VM-shadow publish only, with a BAT-COVERED identity predicate: a span is direct
 * only when MSR[DR]=0 or a valid identity DBAT (BEPI==BRPN, privilege-matched)
 * covers every byte. Everything else is routed to the canonical transaction, whose
 * HTAB walk raises the architectural DSI on a miss. NS_M18_HTAB_FAULT=1 applies it
 * to non-arena PPC PCs only; =2 additionally applies it to the 68k DR arena
 * (0x68000000-0x68100000), whose operands otherwise never consult the HTAB; =3
 * additionally faults the packed-ambiguity band [0x00f00000,0x0fc00000) that level
 * 2 still hands to the #1148 packed logical view (VM_DATA_LOGICAL_DIRECT), which is
 * where ~93% of arena spans land. Level 3 is the "walk it all" fidelity end state
 * and is the slowest: it is a MEASUREMENT knob, not a shipping configuration. */
int ns_m18_htab_fault_armed(void);
/* Noninitializing diagnostic read; -1 means policy has not been resolved. */
int ns_m18_htab_fault_cached_level(void);
int pml_live_span_is_bat_identity(uint32_t ea, uint32_t width);
/* DBAT-only translation of a whole span under an explicit MSR: returns 1 and the PA
 * of `ea` when MSR[DR]=1 and the first valid (Vs/Vp by MSR[PR]) DBAT matching `ea`
 * holds the whole span; 0 otherwise (DR=0, no match, or the span leaves the block).
 * Ported verbatim from #1647 (fix/1621-nk-arena-opcode-fetch) via M3-band v2 (c9e08b3ff) for #1621 Option 1;
 * if #1647 merges first, keep one copy. */
int pml_live_span_dbat_translate(uint32_t ea, uint32_t width, uint32_t msr, uint32_t *out_pa);
/* Live DBAT register pair n (0..3) as the shadow holds it; 0 if n is out of range. */
int pml_live_get_dbat(unsigned n, uint32_t *upper, uint32_t *lower);
/* Counters (atexit "[HTAB-FAULT]" line): 0 = gate consulted, 1 = span the legacy
 * predicate would have served flat but the gate routed canonical, 2 = DSI
 * FaultPrepared applied by the interpreter, 3 = canonical data completions. */
#define NS_M18_HTAB_FAULT_CONSULTED 0
#define NS_M18_HTAB_FAULT_REROUTED  1
#define NS_M18_HTAB_FAULT_DSI       2
#define NS_M18_HTAB_FAULT_COMPLETED 3
/* 4 = level-3 only: arena spans inside the packed-ambiguity band that level 2
 * would have served from the packed logical view and level 3 sent to the walk. */
#define NS_M18_HTAB_FAULT_PACKED    4
void ns_m18_htab_fault_note(unsigned idx);
/* Read-only counter accessor (unarmed runs included); idx as above, 0 if out of range.
 * Used by the default-off [DSI-BAND] census (ppc-execute.cpp). */
uint64_t ns_m18_htab_fault_count(unsigned idx);
/* Bounded event trace (NS_M18_HTAB_FAULT_TRACE=N, default 0): prints the first N
 * gate consults and the first N prepared DSIs to stderr. */
int  ns_m18_htab_fault_trace_budget(void);
void ns_m18_htab_fault_trace(const char *what, uint32_t pc, uint32_t ea, uint32_t width,
                             uint32_t msr, uint32_t a, uint32_t b, uint32_t c);

/* #1444 diagnostic copy of host-classifier inputs. This is not a PTE or
 * allocation lifetime generation. The caller owns synchronization and must keep
 * architectural walk results separate from this legacy host classification. */
typedef struct pml_capture_state {
    paged_mmu_arch_state_t arch;
    uint32_t ext[8][2], maps[32][4];
    uint32_t n_ext, n_maps, verify_identity;
} pml_capture_state_t;
enum pml_capture_route { PML_CAPTURE_UNAVAILABLE=0, PML_CAPTURE_IDENTITY,
    PML_CAPTURE_OF_IDENTITY, PML_CAPTURE_OF_TRANSLATED, PML_CAPTURE_WALK_REQUIRED };
int pml_live_capture(pml_capture_state_t *out);
int pml_live_capture_matches(const pml_capture_state_t *expected);
int pml_capture_classify(const pml_capture_state_t *state,uint32_t ea,uint32_t *out);

/* Shadow SDR1/MSR accessors (the state pml_translate uses) — for handle-free
 * diagnostics like the NS_M18_PAGED_READ atexit dump. */
uint32_t pml_live_get_sdr1(void);
uint32_t pml_live_get_msr(void);
/* The live shadow's mutation counter — bumped by every notify_sr/bat/sdr1/msr and by
 * every other shadow mutation (it is what invalidates the classifier-only identity-page
 * memo).  Exposed so a diagnostic can key a memo of its OWN on the same generation and
 * be invalidated by the same events: a cached per-page verdict that outlived an SR or
 * PTE-base change would report yesterday's mapping as today's.  It is NOT a PTE/TLB
 * lifecycle counter (the arch-state contract above says so explicitly), so it must not
 * be used to certify that a mapping is unchanged — only to decide when to re-look. */
uint64_t pml_live_get_mutation_generation(void);

/* ---- #1151 Rung 1: NS_M18_NK_NAMESPACE_EARLY_AUTHORITY (DEFAULT-OFF, diagnostic) ----
 *
 * docs/newworld-boot/I1151-VMEXP-PREVM-ARCH-CHERRYPICK-SCOPING.md §4.2/§4.3: production
 * currently sources NsPpcCanonicalDataAuthority()'s `shadow_published` argument from the
 * POST-VMInit StartVM shadow-publication edge (ns_vm_activation_note_shadow,
 * next_pc==0x00f18a4c). A retired prototype (176e60f59, evidential only -- not
 * cherry-picked, see the scoping doc §2) showed the real NanoKernel installs its
 * permanent, guest-authored memory namespace earlier, at its own cold-init `mtsdr1`.
 * This latch records that earlier moment so the authority predicate can OPTIONALLY
 * (gate-armed only) treat it as authority too, additively, alongside the existing
 * shadow_published/arena checks -- see NsPpcCanonicalDataAuthority's `namespace_installed`
 * parameter in ppc_memory_realm.h.
 *
 * ns_m18_nk_namespace_early_authority_armed(): env NS_M18_NK_NAMESPACE_EARLY_AUTHORITY=1,
 * default off (0), matching the ns_m18_htab_fault_armed() pattern above.
 *
 * ns_m18_nk_namespace_installed_note(pc, sdr1): called ONLY from execute_mtspr's
 * SPR_SDR1 case, ONLY for a nonzero SDR1 write (the NK's real cold-init installs a
 * nonzero hash-table base; a zero write is not a namespace install). STICKY: once set,
 * stays set for the process lifetime -- this is a one-shot "has the guest ever installed
 * its real namespace" latch, not a live SDR1 mirror (pml_live_get_sdr1() already is one).
 * A no-op when the gate above is not armed, so it costs nothing on the default path.
 *
 * ns_m18_nk_namespace_installed(): the latch's current value (0 until the note above
 * fires while armed).
 *
 * TRAP (scoping doc §4.3, investigated and closed by this pass -- see
 * docs/newworld-boot/I1151-NK-NAMESPACE-EARLY-AUTHORITY.md): flipping authority early
 * must NOT also flip request.ram_base/ram_size/rom_base/rom_size or
 * request.dr1_bat_identity_span from zero/inert to real -- those stay gated on the
 * ORIGINAL shadow_published||arena signal even when this gate is armed and the latch is
 * set, so an arm of this gate measures ONLY the phase-timing change, not a second,
 * confounded change to the request shape. */
int  ns_m18_nk_namespace_early_authority_armed(void);
void ns_m18_nk_namespace_installed_note(uint32_t pc, uint32_t sdr1);
int  ns_m18_nk_namespace_installed(void);

/* #3116/#3220 WP3 (NS_WP3=rfi-latch): real-mode (MSR[DR]==0) identity witness
 * for a 4 KiB page.  Bumped on pml_reset, pml_record_of_map, pml_set_identity_verify,
 * and pml_set_identity_page_profile so a latched caller can verify invariance with
 * a single scalar load instead of a cross-TU call. */
extern volatile uint32_t g_pml_real_mode_identity_gen;
int pml_live_real_mode_page_identity(uint32_t page, uint32_t *out_gen);

/* Canonical snapshot capture/restore for paged_mmu_live state (declared with
 * forward-declared struct so paged_mmu_live.h stays lightweight). */
struct SsMmuSnapshot;
int ss_snapshot_pml_capture(const paged_mmu_live_t *m, struct SsMmuSnapshot *out);
int ss_snapshot_pml_restore(paged_mmu_live_t *m, const struct SsMmuSnapshot *in);
void ss_snapshot_pml_set_nk_namespace_installed(int installed);

#ifdef __cplusplus
}
#endif

#endif /* PAGED_MMU_LIVE_H */
