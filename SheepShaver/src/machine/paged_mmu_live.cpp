/*
 *  paged_mmu_live.cpp — S1 live-MMU translation-state manager (T1, softmmu-only)
 *
 *  See paged_mmu_live.h for the contract. Pure + offline; wraps paged_mmu_translate
 *  (the uncached HTAB walker, ★B2). The window (dolphin_bat_arena) is NOT used — ★B1
 *  softmmu-only; the window is a deferred post-harvest perf milestone.
 *
 *  Scope note (T1 = move-the-wall / G4): route() classifies IDENTITY vs the
 *  non-identity DBAT extents the NK programs (where BEPI≠BRPN — e.g. the wall's
 *  DBAT1 0x68000000→0x00f00000). That is the complete set of remapped regions
 *  PRE-wall (the page table is empty until post-wall paging — R-PW1 [OWED]). The
 *  segment-swap / page-table-translated class is a POST-wall refinement of the
 *  classifier (owed with S3 + the page-walk oracle); it is out of T1's scope.
 */
#include "paged_mmu_live.h"
#include "paged_mmu.h"
#include "cpu_mmu_snapshot.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* PowerPC BAT decode (matches paged_mmu.cpp / dolphin_bat_arena.cpp). */
#define BAT_BEPI(batu)  ((batu) & 0xFFFE0000u)
#define BAT_BRPN(batl)  ((batl) & 0xFFFE0000u)
#define BAT_BL(batu)    (((batu) >> 2) & 0x7FFu)
#define BAT_SIZE(batu)  (((BAT_BL(batu)) + 1u) << 17)   /* (BL+1) * 128 KB */
#define BAT_VALID(batu) (((batu) & 0x3u) != 0u)          /* Vs | Vp */

#define PML_MAX_EXTENTS 8   /* 4 DBAT pairs is the live max; headroom */
#define PML_MAX_OF_MAPS 32  /* OF /mmu map records (mirrors the OF stub's MMU_MAP_MAX) */

struct pml_extent { uint32_t ea_base, size; };   /* non-identity [base, base+size); size avoids 4GB-top wrap */

/* An OF Client-Interface `/mmu map` record (first-slice side table; routing is owed to
 * the next slice — see pml_record_of_map). */
struct pml_of_map { uint32_t virt, phys, size, mode; };

struct paged_mmu_live {
	uint32_t sr[16];
	uint32_t bat[16];   /* 0..7 = IBAT, 8..15 = DBAT (SPR 528..543, idx = spr-528) */
	uint32_t sdr1;
	uint32_t msr;
	struct pml_extent ext[PML_MAX_EXTENTS];
	int n_ext;
	int verify_identity;            /* ★B2 cross-check toggle (off by default) */
	unsigned identity_violations;   /* count of IDENTITY EAs the live MMU would remap */
	/* #1151 census: the violation counter ALONE cannot make a zero believable, because
	 * three different outcomes all used to leave it at zero -- the walk agreed (genuinely
	 * V=P), the walk found no translation at all (an EA we serve flat that the guest's own
	 * tables do not map: a DSI the guest never got to see), or the branch never ran.  Split
	 * all three, and run the walk under BOTH the recorded MSR[DR] and a forced DR=1 so a
	 * stale-DR false zero is measured instead of argued about. */
	struct pml_verify_counts vc;
	struct pml_of_map of_maps[PML_MAX_OF_MAPS];  /* /mmu=S1 first-slice OF map ingest */
	int n_of_maps;
	uint64_t mutation_generation;     /* invalidates classifier-only identity-page memo */
};

/* Rebuild the non-identity-extent classifier from the DBAT pairs (data path).
 * A DBAT is non-identity iff it is valid AND BEPI != BRPN. */
static void pml_rebuild_extents(paged_mmu_live_t *m)
{
	m->n_ext = 0;
	for (int p = 0; p < 4 && m->n_ext < PML_MAX_EXTENTS; p++) {
		uint32_t batu = m->bat[8 + p * 2];
		uint32_t batl = m->bat[8 + p * 2 + 1];
		if (!BAT_VALID(batu))
			continue;
		uint32_t bepi = BAT_BEPI(batu);
		uint32_t brpn = BAT_BRPN(batl);
		if (bepi == brpn)
			continue;                       /* identity BAT (V=P) — not remapped */
		m->ext[m->n_ext].ea_base = bepi;
		m->ext[m->n_ext].size    = BAT_SIZE(batu);
		m->n_ext++;
	}
}

paged_mmu_live_t *pml_create(void)
{
	paged_mmu_live_t *m = (paged_mmu_live_t *)calloc(1, sizeof(*m));
	return m;
}

void pml_destroy(paged_mmu_live_t *m) { free(m); }

volatile uint32_t g_pml_real_mode_identity_gen = 0;

void pml_reset(paged_mmu_live_t *m)
{
	if (!m) return;
	uint64_t next_generation = m->mutation_generation + 1;
	memset(m->sr, 0, sizeof(m->sr));
	memset(m->bat, 0, sizeof(m->bat));
	m->sdr1 = 0; m->msr = 0; m->n_ext = 0;
	m->n_of_maps = 0;
	m->mutation_generation = next_generation;
	g_pml_real_mode_identity_gen++;
}

void pml_notify_sr(paged_mmu_live_t *m, uint32_t idx, uint32_t val)
{
	if (!m) return;
	m->sr[idx & 0xF] = val;
	m->mutation_generation++;
	/* SR changes affect page-table translation, not the BAT classifier; no extent
	 * rebuild needed for the move-the-wall scope (post-wall segment classifier owed). */
}

void pml_notify_bat(paged_mmu_live_t *m, uint32_t spr, uint32_t val)
{
	if (!m) return;
	if (spr < 528 || spr > 543)
		return;                              /* not an IBAT/DBAT SPR */
	m->bat[spr - 528] = val;
	pml_rebuild_extents(m);                  /* DBAT change can move a non-identity window */
	m->mutation_generation++;
}

void pml_notify_sdr1(paged_mmu_live_t *m, uint32_t val) { if (m) { m->sdr1 = val; m->mutation_generation++; } }
void pml_notify_msr (paged_mmu_live_t *m, uint32_t val) { if (m) { m->msr  = val; m->mutation_generation++; } }

int pml_nonidentity_extent_count(const paged_mmu_live_t *m) { return m ? m->n_ext : 0; }

/* /mmu=S1: ingest an OF `/mmu map` into the side table (most-recent on overflow is dropped
 * with a warning, never silently). Slice 2 wired pml_translate() to HONOR these records:
 * an EA in [virt,virt+size) routes to the offset-preserving recorded phys (SOFTMMU for a
 * non-identity phys!=virt record; IDENTITY for a phys==virt no-op) — see pml_of_map_lookup
 * + pml_translate's OF-map precedence block. */
void pml_record_of_map(paged_mmu_live_t *m, uint32_t virt, uint32_t phys,
                       uint32_t size, uint32_t mode)
{
	if (!m) return;
	if (m->n_of_maps >= PML_MAX_OF_MAPS) {
		fprintf(stderr, "[PML-OF-MAP] table full (%d) — dropping virt=%08x phys=%08x "
		                "(raise PML_MAX_OF_MAPS)\n", PML_MAX_OF_MAPS, virt, phys);
		return;
	}
	struct pml_of_map *r = &m->of_maps[m->n_of_maps++];
	r->virt = virt; r->phys = phys; r->size = size; r->mode = mode;
	m->mutation_generation++;
	g_pml_real_mode_identity_gen++;
}

int pml_of_map_count(const paged_mmu_live_t *m) { return m ? m->n_of_maps : 0; }

void pml_set_identity_verify(paged_mmu_live_t *m, int on) {
	if (m) { m->verify_identity = on ? 1 : 0; m->mutation_generation++; g_pml_real_mode_identity_gen++; }
}
unsigned pml_identity_violations(const paged_mmu_live_t *m) { return m ? m->identity_violations : 0; }
void pml_identity_verify_counts(const paged_mmu_live_t *m, struct pml_verify_counts *out)
{
	if (!out) return;
	if (!m) { struct pml_verify_counts z = {}; *out = z; return; }
	*out = m->vc;
	out->violations = m->identity_violations;
}

static int pml_in_nonidentity(const paged_mmu_live_t *m, uint32_t ea)
{
	for (int i = 0; i < m->n_ext; i++)
		if ((uint32_t)(ea - m->ext[i].ea_base) < m->ext[i].size)  /* unsigned: wrap-safe at the 4GB top */
			return 1;
	return 0;
}

/* /mmu=S1 slice 2: look `ea` up in the recorded OF-map side table. Most-recent record wins
 * on overlap (mirrors the OF stub's mmu_lookup_recorded: the Trampoline re-maps a range only
 * to change it). Returns -1 = not in any OF map; 0 = identity record (phys==virt, V=P);
 * 1 = non-identity record (*out_pa = the offset-preserving recorded phys). */
static int pml_of_map_lookup(const paged_mmu_live_t *m, uint32_t ea, uint32_t *out_pa)
{
	for (int i = m->n_of_maps - 1; i >= 0; i--) {
		uint32_t base = m->of_maps[i].virt;
		if ((uint32_t)(ea - base) < m->of_maps[i].size) {   /* unsigned: wrap-safe */
			if (out_pa) *out_pa = m->of_maps[i].phys + (ea - base);
			return (m->of_maps[i].phys == m->of_maps[i].virt) ? 0 : 1;
		}
	}
	return -1;
}

int pml_translate(paged_mmu_live_t *m, uint32_t ea, uint32_t *out_pa, pml_regime_t *out_regime)
{
	if (!m) { if (out_regime) *out_regime = PML_IDENTITY; if (out_pa) *out_pa = ea; return 1; }
	/* /mmu=S1 OF-map routing (slice 2): an explicit OF `/mmu map` takes PRECEDENCE in its
	 * [virt,virt+size) range over the BAT/identity classifier — it is the translation OF
	 * itself established, so it is authoritative for its range; the BAT/SR shadow is consulted
	 * only for EAs OUTSIDE any recorded OF map. (Pre-NK, OF-map ranges are temporally disjoint
	 * from the NK's later BAT install anyway, so the precedence is observable only if they ever
	 * overlap.) A non-identity record routes SOFTMMU to the recorded phys; an identity record
	 * (phys==virt) routes IDENTITY (V=P). This is still a HOST-side classifier change behind
	 * the NS_M18_MMU_S1 shadow — it does NOT make pml the live guest authority. */
	{
		uint32_t of_pa = ea;
		int ofr = pml_of_map_lookup(m, ea, &of_pa);
		if (ofr == 1) {                              /* non-identity OF map → recorded phys */
			if (out_regime) *out_regime = PML_SOFTMMU;
			if (out_pa) *out_pa = of_pa;
			return 1;
		}
		if (ofr == 0) {                              /* identity OF map (phys==virt) → V=P */
			if (out_regime) *out_regime = PML_IDENTITY;
			if (out_pa) *out_pa = ea;
			return 1;
		}
	}
	if (!pml_in_nonidentity(m, ea)) {
		/* ★B2 cross-check (T1 review MAJOR): the IDENTITY default is only sound while
		 * R-PW1 holds (no pre-wall non-identity PTE). When verify is on, prove it per
		 * access — if the live page table resolves this "identity" EA to a different PA,
		 * that is a silent wrong-V=P read; count it and shout. */
		if (m->verify_identity) {
			/* #1151.  The recorded-DR arm answers "with the address space the guest is
			 * actually in, does its own page table send this EA elsewhere?"  The forced
			 * DR=1 arm answers the same question with translation unconditionally on, so
			 * a stale MSR shadow cannot manufacture a clean zero.  (Since set_msr_
			 * architectural notifies us from mtmsr, rfi AND exception entry, the shadow
			 * should not be stale any more -- the dr1_seen/dr0_seen split below MEASURES
			 * that instead of trusting the comment below it.) */
			const uint32_t vdr = (m->msr & 0x10u) ? 1u : 0u;
			m->vc.checked++;
			if (vdr) m->vc.dr1_seen++; else m->vc.dr0_seen++;
			uint32_t vpa = ea;
			if (paged_mmu_translate(m->sr, m->bat, m->sdr1, ea, vdr, &vpa)) {
				if (vpa != ea) {
					m->identity_violations++;
					if (m->vc.printed < PML_VERIFY_PRINT_CAP) {
						m->vc.printed++;
						fprintf(stderr, "[PML-VERIFY] IDENTITY EA %08x would remap to %08x "
						                "(R-PW1 violated - non-identity PTE/segment)\n", ea, vpa);
					}
				} else {
					m->vc.identity_ok++;
				}
			} else {
				/* No BAT and no PTE resolves this EA.  We are serving it flat out of the
				 * NATMEM window; on real hardware the guest would have taken a DSI here.
				 * This is the outcome the old single counter silently folded into "clean". */
				m->vc.unmapped++;
				if (m->vc.printed_unmapped < PML_VERIFY_PRINT_CAP) {
					m->vc.printed_unmapped++;
					fprintf(stderr, "[PML-VERIFY] IDENTITY EA %08x has NO guest translation "
					                "(dr=%u) - served flat where hardware would DSI\n", ea, vdr);
				}
			}
			/* Forced-DR=1 arm: same walk, translation unconditionally on. */
			uint32_t fpa = ea;
			if (paged_mmu_translate(m->sr, m->bat, m->sdr1, ea, 1u, &fpa)) {
				if (fpa != ea) m->vc.dr1_forced_remapped++;
				else           m->vc.dr1_forced_identity++;
			} else {
				m->vc.dr1_forced_unmapped++;
			}
		}
		if (out_regime) *out_regime = PML_IDENTITY;
		if (out_pa) *out_pa = ea;            /* V=P */
		return 1;
	}
	/* SOFTMMU: the uncached walker (BAT-first, then HTAB). Thread the live MSR[DR] bit
	 * (mask 0x10) — paged_mmu_translate has a real-mode (DR=0) EA=PA path that a hardcoded
	 * 1 would defeat (a DR=0 non-identity access is EA=PA on hardware, NOT BAT-translated).
	 * [audit#1 M1 / audit#2 M2, converged 2026-06-15 — correct real-mode semantics.]
	 * CAVEAT (Rider 2, T6): m->msr is fed by pml_notify_msr from execute_mtmsr only;
	 * rfi/exception-entry msr writes bypass it, so the DR bit can be stale until T6 wires
	 * full msr coverage. Empirically re-verified that the wall still moves with DR threaded
	 * (the NK enables translation via mtmsr before the window fetch). */
	uint32_t msr_dr = (m->msr & 0x10u) ? 1u : 0u;   /* MSR[DR] */
	uint32_t pa = ea;
	int ok = paged_mmu_translate(m->sr, m->bat, m->sdr1, ea, msr_dr, &pa) ? 1 : 0;
	if (out_regime) *out_regime = PML_SOFTMMU;
	if (out_pa && ok) *out_pa = pa;
	return ok;
}

/* ---- #1151 advisor spike: NS_M18_HTAB_FAULT --------------------------------- */
static volatile uint64_t s_htab_fault_counts[5];
static int s_htab_fault_armed = -1;
int ns_m18_htab_fault_cached_level(void)
{
	// Diagnostic observation must not parse policy, register an exit hook, or
	// convert an unresolved gate into a decision merely by inspecting it.
	return s_htab_fault_armed;
}
static void ns_m18_htab_fault_dump(void)
{
	if (s_htab_fault_armed > 0) {
		fprintf(stderr, "[HTAB-FAULT] armed=%d consulted=%llu rerouted=%llu dsi_prepared=%llu "
		        "canonical_completed=%llu packed_rerouted=%llu\n",
		        s_htab_fault_armed,
		        (unsigned long long)s_htab_fault_counts[0],
		        (unsigned long long)s_htab_fault_counts[1],
		        (unsigned long long)s_htab_fault_counts[2],
		        (unsigned long long)s_htab_fault_counts[3],
		        (unsigned long long)s_htab_fault_counts[4]);
	} else {
		/* Unarmed run (#1605). consulted/rerouted/packed_rerouted increment only inside
		 * `ns_m18_htab_fault_armed() > 0` branches (ppc-execute.cpp, ppc-jit.cpp), so a
		 * number there would be a zero that was never able to count: print UNARMED.
		 * dsi_prepared and canonical_completed increment unconditionally and are real. */
		fprintf(stderr, "[HTAB-FAULT] armed=0 consulted=UNARMED rerouted=UNARMED "
		        "dsi_prepared=%llu canonical_completed=%llu packed_rerouted=UNARMED "
		        "(gate %s)\n",
		        (unsigned long long)s_htab_fault_counts[2],
		        (unsigned long long)s_htab_fault_counts[3],
		        s_htab_fault_armed < 0 ? "UNRESOLVED" : "OFF");
	}
	fflush(stderr);
}
/* Registered once, from whichever comes first: arming, or the first counted event.
 *
 * WHY (#1603/#1605): this dump used to be registered only inside the armed branch, while
 * dsi_prepared counts on every run. NS_M18_HTAB_FAULT also changes guest behaviour
 * (dec_expiries 15.8k->0.4k, irq_fired 26k->215k), so no frontier arm armed it, and a
 * campaign read the missing line as "no DSIs" while the guest took ~1,275/s.
 *
 * Deliberate limits: registration is a bare atexit (the [DUMP-REGISTRY] interposer
 * catches it in the emulator) so the test binaries that link this TU without
 * ns_exit_dumps.cpp still link. A run that never reaches a counted event registers
 * nothing and prints no line -- an absence, not a zero. Registration never resolves
 * the gate: ns_m18_htab_fault_cached_level() stays -1 until policy asks for it. */
static int s_htab_fault_dump_registered = 0;
static void ns_m18_htab_fault_register_dump(void)
{
	if (s_htab_fault_dump_registered) return;
	s_htab_fault_dump_registered = 1;
	atexit(ns_m18_htab_fault_dump);
}
int ns_m18_htab_fault_armed(void)
{
	if (s_htab_fault_armed < 0) {
		const char *v = getenv("NS_M18_HTAB_FAULT");
		s_htab_fault_armed = (v && strcmp(v, "1") == 0) ? 1 :
		                     (v && strcmp(v, "2") == 0) ? 2 :
		                     (v && strcmp(v, "3") == 0) ? 3 :
		                     (v && strcmp(v, "4") == 0) ? 4 : 0;
		if (s_htab_fault_armed) {
			fprintf(stderr, "[HTAB-FAULT] ARMED level=%d: post-publish DR=1 data spans are "
			        "direct only under an identity DBAT; all else walks the HTAB and may DSI"
			        "%s\n", s_htab_fault_armed,
			        s_htab_fault_armed >= 3
			          ? (s_htab_fault_armed >= 4
			               ? " (level 4: the packed band AND the published VM shadow"
			                 " window are faulted -- SUBSUMPTION TEST)"
			               : " (level 3: the packed-ambiguity band is faulted too)")
			          : "");
			ns_m18_htab_fault_register_dump();
		}
	}
	return s_htab_fault_armed;
}
static int s_htab_fault_trace_budget = -1;
int ns_m18_htab_fault_trace_budget(void)
{
	if (s_htab_fault_trace_budget < 0) {
		const char *v = getenv("NS_M18_HTAB_FAULT_TRACE");
		s_htab_fault_trace_budget = v ? atoi(v) : 0;
		if (s_htab_fault_trace_budget < 0) s_htab_fault_trace_budget = 0;
	}
	return s_htab_fault_trace_budget;
}
void ns_m18_htab_fault_trace(const char *what, uint32_t pc, uint32_t ea, uint32_t width,
                             uint32_t msr, uint32_t a, uint32_t b, uint32_t c)
{
	if (ns_m18_htab_fault_trace_budget() <= 0) return;
	s_htab_fault_trace_budget--;
	fprintf(stderr, "[HTAB-FAULT-TRACE] %s pc=%08x ea=%08x w=%u msr=%08x a=%08x b=%08x c=%08x\n",
	        what, pc, ea, width, msr, a, b, c);
}
void ns_m18_htab_fault_note(unsigned idx)
{
	if (idx < 5) s_htab_fault_counts[idx]++;
	if (__builtin_expect(!s_htab_fault_dump_registered, 0))
		ns_m18_htab_fault_register_dump();
}
/* Read-only accessor so the default-off [DSI-BAND] census (ppc-execute.cpp) can print
 * these counters beside its band split.  Does not resolve policy or register anything. */
uint64_t ns_m18_htab_fault_count(unsigned idx)
{
	return idx < 5 ? (uint64_t)s_htab_fault_counts[idx] : 0;
}
/* BAT-covered identity: honors MSR[DR] (real mode = identity), the Vs/Vp validity
 * bit selected by MSR[PR], and requires BEPI==BRPN with the whole span inside one
 * block. Recorded OF maps are deliberately NOT consulted: once the NanoKernel owns
 * SR/BAT/SDR1 the Open Firmware translations are dead on real hardware too. */
int pml_live_span_is_bat_identity(uint32_t ea, uint32_t width)
{
	paged_mmu_live_t *m = pml_live();
	if (!m || width == 0) return 0;
	if ((m->msr & 0x10u) == 0) return 1;                 /* MSR[DR]=0: EA=PA */
	const uint32_t last = ea + width - 1u;
	if (last < ea) return 0;
	const uint32_t need = (m->msr & 0x4000u) ? 0x1u : 0x2u; /* PR=1 -> Vp, else Vs */
	for (int p = 0; p < 4; p++) {
		const uint32_t batu = m->bat[8 + p * 2];
		const uint32_t batl = m->bat[8 + p * 2 + 1];
		if ((batu & need) == 0) continue;
		const uint32_t bl = (batu >> 2) & 0x7FFu;
		const uint32_t hmask = (bl << 17) | 0x1FFFFu;
		const uint32_t bepi = batu & 0xFFFE0000u;
		const uint32_t brpn = batl & 0xFFFE0000u;
		if ((ea & ~hmask) != (bepi & ~hmask)) continue;
		if ((last & ~hmask) != (bepi & ~hmask)) return 0;   /* span leaves the block */
		return bepi == brpn ? 1 : 0;                        /* first matching BAT wins */
	}
	return 0;
}

pml_regime_t pml_route(paged_mmu_live_t *m, uint32_t ea, uint32_t *out_pa)
{
	pml_regime_t r = PML_IDENTITY;
	pml_translate(m, ea, out_pa, &r);
	return r;
}

/* ---- S1 T3: process singleton + interception wrappers ----------------------
 * Mirrors nk_mmu_trace's file-static-state + free-function idiom. The interpreter
 * (ppc-execute.cpp) calls these beside nk_mmu_trace_record, gated by the caller on
 * PagedMmuEnabled(); they hold no handle. Lazy-created on first call; the same
 * instance is shared with the T4 consult via pml_live(). Single-threaded NK
 * bringup (★A6) — no locking needed. */
static paged_mmu_live_t *g_pml = 0;

paged_mmu_live_t *pml_live(void)
{
	if (!g_pml)
		g_pml = pml_create();
	return g_pml;
}

void pml_live_reset(void)
{
	if (g_pml)
		pml_reset(g_pml);
}

void pml_live_notify_sr  (uint32_t idx, uint32_t val) { pml_notify_sr  (pml_live(), idx, val); }
void pml_live_notify_bat (uint32_t spr, uint32_t val) { pml_notify_bat (pml_live(), spr, val); }
void pml_live_notify_sdr1(uint32_t val)               { pml_notify_sdr1(pml_live(), val); }
void pml_live_notify_msr (uint32_t val)               { pml_notify_msr (pml_live(), val); }

/* T4a per-access consult (the vm_do_get_real_address hook). Returns the PHYSICAL
 * address for a non-identity EA the NK remapped (so the host access lands on phys),
 * or `ea` unchanged for identity EAs (V=P — the hot path) and for an unresolved
 * softmmu miss (falls back to V=P, which faults as before — correct pre-fault-handler).
 *
 * LEGACY RE-ENTRANCY GUARD: the original softmmu HTAB callback reads PTEs via the T2
 * phys-reader = vm_read_memory_4 → vm_do_get_real_address → here. Those PTEG
 * addresses are ALREADY physical and must NOT be re-translated (and re-entry would
 * recurse). The thread-local flag makes any nested consult a pass-through.
 *
 * Thread model (★A6 + T4 precondition): the NK bringup is single-threaded; this is
 * only reached on the gated newworld path. The guard is __thread so a concurrent
 * non-NK access can't corrupt an in-flight walk. The production callback consumes
 * guest-physical PTE addresses directly and can therefore bypass the guard. */
static __thread int s_pml_in_consult = 0;
/* Fail safe to the guarded legacy contract until initialize() installs a reader
 * and explicitly declares it flat.  Unit tests also toggle this before consulting. */
static int s_pml_phys_reader_flat = 0;

void pml_set_phys_reader_flat(int on)
{
	/* Normalize at the boot-time boundary so the per-access branch is a plain load.
	 * This flag describes the installed callback; it does not alter translation. */
	s_pml_phys_reader_flat = on ? 1 : 0;
}

/* This memo is deliberately not a soft-MMU/TLB cache: it stores only a 4 KiB
 * page proven wholly outside every OF map and every non-identity BAT extent.
 * The cached answer is therefore the live classifier's V=P result, never a PA.
 * Every shadow mutation advances mutation_generation before the next consult.
 * If pml_route later grows a new non-identity regime, its mutation seam must join
 * that contract before this memo can classify the new regime's pages. */
#define PML_IDENTITY_PAGE_CACHE_SIZE 64
struct pml_identity_page_cache_entry {
	uint32_t tag;
	uint64_t generation;
	int valid;
};
static int s_identity_page_cache_on = 0;
static int s_identity_page_profile_on = 0;
static int s_identity_page_cache_dump_registered = 0;
static struct pml_identity_page_cache_entry
	s_identity_page_cache[PML_IDENTITY_PAGE_CACHE_SIZE];
static uint64_t s_identity_page_hits, s_identity_page_misses, s_identity_page_fills;

static int pml_page_wholly_identity(const paged_mmu_live_t *m, uint32_t ea)
{
	if (!m || m->verify_identity)
		return 0;
	const uint64_t lo = (uint64_t)(ea & ~0xfffu);
	const uint64_t hi = lo + 0x1000u;
	for (int i = 0; i < m->n_of_maps; i++) {
		const uint64_t rlo = m->of_maps[i].virt;
		const uint64_t rhi = rlo + m->of_maps[i].size;
		if (lo < rhi && rlo < hi)
			return 0;
	}
	for (int i = 0; i < m->n_ext; i++) {
		const uint64_t rlo = m->ext[i].ea_base;
		const uint64_t rhi = rlo + m->ext[i].size;
		if (lo < rhi && rlo < hi)
			return 0;
	}
	return 1;
}

static void pml_identity_page_cache_dump(void)
{
	/* A test or future reconfiguration may turn the observer back off after its
	 * one-time atexit registration.  Honor the final selector and stay silent. */
	if (!s_identity_page_profile_on)
		return;
	fprintf(stderr, "[PML-IDENTITY-PAGE-CACHE] hits=%llu misses=%llu fills=%llu\n",
	        (unsigned long long)s_identity_page_hits,
	        (unsigned long long)s_identity_page_misses,
	        (unsigned long long)s_identity_page_fills);
}

void pml_set_identity_page_cache(int on)
{
	s_identity_page_cache_on = on ? 1 : 0;
	memset(s_identity_page_cache, 0, sizeof(s_identity_page_cache));
}

void pml_set_identity_page_profile(int on)
{
	s_identity_page_profile_on = on ? 1 : 0;
	s_identity_page_hits = s_identity_page_misses = s_identity_page_fills = 0;
	g_pml_real_mode_identity_gen++;
	if (s_identity_page_profile_on && !s_identity_page_cache_dump_registered) {
		atexit(pml_identity_page_cache_dump);
		s_identity_page_cache_dump_registered = 1;
	}
}

int pml_live_real_mode_page_identity(uint32_t page, uint32_t *out_gen)
{
	if ((page & 0xfffu) != 0 || s_identity_page_profile_on)
		return 0;
	const paged_mmu_live_t *m = g_pml;
	if (m) {
		if (m->verify_identity)
			return 0;
		const uint64_t lo = (uint64_t)page;
		const uint64_t hi = lo + 0x1000u;
		for (int i = 0; i < m->n_of_maps; i++) {
			const uint64_t rlo = m->of_maps[i].virt;
			const uint64_t rhi = rlo + m->of_maps[i].size;
			if (lo < rhi && rlo < hi)
				return 0;
		}
	}
	if (out_gen)
		*out_gen = g_pml_real_mode_identity_gen;
	return 1;
}

/* Shadow SDR1/MSR accessors — the exact state pml_translate uses (set by
 * pml_live_notify_sdr1/msr). For diagnostics that need the live MMU regs without a
 * powerpc_cpu handle (e.g. the NS_M18_PAGED_READ atexit dump). */
uint32_t pml_live_get_sdr1(void) { return pml_live()->sdr1; }
uint32_t pml_live_get_msr(void)  { return pml_live()->msr; }
uint64_t pml_live_get_mutation_generation(void) { return pml_live()->mutation_generation; }

int pml_live_span_dbat_translate(uint32_t ea, uint32_t width, uint32_t msr, uint32_t *out_pa)
{
	paged_mmu_live_t *m = pml_live();
	if (!m || width == 0 || (msr & 0x10u) == 0) return 0;  /* DR=0 is not a BAT answer */
	const uint32_t last = ea + width - 1u;
	if (last < ea) return 0;
	const uint32_t need = (msr & 0x4000u) ? 0x1u : 0x2u;   /* PR=1 -> Vp, else Vs */
	for (int p = 0; p < 4; p++) {
		const uint32_t batu = m->bat[8 + p * 2];
		const uint32_t batl = m->bat[8 + p * 2 + 1];
		if ((batu & need) == 0) continue;
		const uint32_t bl = (batu >> 2) & 0x7FFu;
		const uint32_t hmask = (bl << 17) | 0x1FFFFu;
		const uint32_t bepi = batu & 0xFFFE0000u;
		if ((ea & ~hmask) != (bepi & ~hmask)) continue;
		if ((last & ~hmask) != (bepi & ~hmask)) return 0;   /* span leaves the block */
		if (out_pa) *out_pa = ((batl & 0xFFFE0000u) & ~hmask) | (ea & hmask);
		return 1;                                           /* first matching BAT wins */
	}
	return 0;
}

int pml_live_get_dbat(unsigned n, uint32_t *upper, uint32_t *lower)
{
	paged_mmu_live_t *m = pml_live();
	if (!m || n > 3u) return 0;
	if (upper) *upper = m->bat[8 + n * 2];
	if (lower) *lower = m->bat[8 + n * 2 + 1];
	return 1;
}

/* ---- #1151 Rung 1: NS_M18_NK_NAMESPACE_EARLY_AUTHORITY (DEFAULT-OFF, diagnostic) ----
 * Full contract in paged_mmu_live.h. Same lazy-env-parse + one-shot-armed-print
 * pattern as ns_m18_htab_fault_armed() above. */
static int s_nk_namespace_early_authority_armed = -1;
static volatile int s_nk_namespace_installed = 0;

int ns_m18_nk_namespace_early_authority_armed(void)
{
	if (s_nk_namespace_early_authority_armed < 0) {
		const char *v = getenv("NS_M18_NK_NAMESPACE_EARLY_AUTHORITY");
		s_nk_namespace_early_authority_armed = (v && strcmp(v, "1") == 0) ? 1 : 0;
		if (s_nk_namespace_early_authority_armed) {
			fprintf(stderr, "[NK-NAMESPACE-EARLY-AUTHORITY] ARMED: canonical data authority "
			        "additionally opens at the guest's own first nonzero mtsdr1 (NK cold-init "
			        "namespace install), OR'd alongside the existing post-VMInit shadow-publish "
			        "edge. ADDITIVE ONLY: request.ram_base/ram_size/rom_base/rom_size and "
			        "dr1_bat_identity_span stay tied to the ORIGINAL shadow_published||arena "
			        "signal, so this arm measures ONLY the phase-timing change. See "
			        "docs/newworld-boot/I1151-NK-NAMESPACE-EARLY-AUTHORITY.md.\n");
		}
	}
	return s_nk_namespace_early_authority_armed;
}

void ns_m18_nk_namespace_installed_note(uint32_t pc, uint32_t sdr1)
{
	if (!ns_m18_nk_namespace_early_authority_armed())
		return;
	if (!sdr1)
		return; /* a zero mtsdr1 is not a namespace install */
	if (__atomic_exchange_n(&s_nk_namespace_installed, 1, __ATOMIC_ACQ_REL) == 0)
		fprintf(stderr, "[NK-NAMESPACE-EARLY-AUTHORITY] installed pc=%08x sdr1=%08x\n",
		        pc, sdr1);
}

int ns_m18_nk_namespace_installed(void)
{
	return __atomic_load_n(&s_nk_namespace_installed, __ATOMIC_ACQUIRE);
}

int pml_live_capture(pml_capture_state_t *out)
{
    if (!g_pml || !out) return 0;
    memset(out, 0, sizeof(*out));
    memcpy(out->arch.sr, g_pml->sr, sizeof(g_pml->sr));
    memcpy(out->arch.bat, g_pml->bat, sizeof(g_pml->bat));
    out->arch.sdr1=g_pml->sdr1; out->arch.msr=g_pml->msr;
    out->arch.mapping_generation=g_pml->mutation_generation;
    out->n_ext=g_pml->n_ext; out->n_maps=g_pml->n_of_maps;
    out->verify_identity=g_pml->verify_identity;
    for (unsigned i=0;i<out->n_ext;++i) {
        out->ext[i][0]=g_pml->ext[i].ea_base; out->ext[i][1]=g_pml->ext[i].size;
    }
    for (unsigned i=0;i<out->n_maps;++i) {
        out->maps[i][0]=g_pml->of_maps[i].virt; out->maps[i][1]=g_pml->of_maps[i].phys;
        out->maps[i][2]=g_pml->of_maps[i].size; out->maps[i][3]=g_pml->of_maps[i].mode;
    }
    return 1;
}
int pml_live_capture_matches(const pml_capture_state_t *expected)
{
    pml_capture_state_t now;
    return expected && pml_live_capture(&now) && !memcmp(expected,&now,sizeof(now));
}
int pml_capture_classify(const pml_capture_state_t *state,uint32_t ea,uint32_t *out)
{
    if (!state || !out || state->n_ext>PML_MAX_EXTENTS || state->n_maps>PML_MAX_OF_MAPS)
        return PML_CAPTURE_UNAVAILABLE;
    /* Reuse the production priority/overlap predicates on an isolated copy;
     * calling pml_route would erase a translation failure by returning EA. */
    paged_mmu_live_t copy={}; copy.n_ext=state->n_ext; copy.n_of_maps=state->n_maps;
    for (unsigned i=0;i<state->n_ext;++i) {
        copy.ext[i].ea_base=state->ext[i][0]; copy.ext[i].size=state->ext[i][1];
    }
    for (unsigned i=0;i<state->n_maps;++i) {
        copy.of_maps[i].virt=state->maps[i][0]; copy.of_maps[i].phys=state->maps[i][1];
        copy.of_maps[i].size=state->maps[i][2]; copy.of_maps[i].mode=state->maps[i][3];
    }
    int mapped=pml_of_map_lookup(&copy,ea,out);
    if (mapped>=0) return mapped ? PML_CAPTURE_OF_TRANSLATED : PML_CAPTURE_OF_IDENTITY;
    if (pml_in_nonidentity(&copy,ea)) return PML_CAPTURE_WALK_REQUIRED;
    *out=ea; return PML_CAPTURE_IDENTITY;
}

int pml_live_try_arch_state(paged_mmu_arch_state_t *out_state)
{
	if (!g_pml || !out_state)
		return 0;
	memcpy(out_state->sr, g_pml->sr, sizeof(out_state->sr));
	memcpy(out_state->bat, g_pml->bat, sizeof(out_state->bat));
	out_state->sdr1 = g_pml->sdr1;
	out_state->msr = g_pml->msr;
	out_state->mapping_generation = g_pml->mutation_generation;
	return 1;
}

int pml_live_arch_state_matches(const paged_mmu_arch_state_t *expected)
{
	paged_mmu_arch_state_t current;
	if (!expected || !pml_live_try_arch_state(&current))
		return 0;
	return memcmp(current.sr, expected->sr, sizeof(current.sr)) == 0 &&
	       memcmp(current.bat, expected->bat, sizeof(current.bat)) == 0 &&
	       current.sdr1 == expected->sdr1 && current.msr == expected->msr &&
	       current.mapping_generation == expected->mapping_generation;
}

/* Keep the translation body out of line and free of TLS references.  When it was
 * inlined into pml_live_consult_ea(), Darwin/Clang hoisted materialization of the
 * `s_pml_in_consult` thread-local through ___tlv_get_addr ahead of the source-level
 * short circuit.  The noinline boundary makes the entry function own the only TLS
 * reference, so its first branch can reach this common body without a TLV lookup.
 * Generated AArch64, not the C++ control flow alone, is the acceptance oracle. */
static __attribute__((noinline)) uint32_t pml_live_consult_ea_body(uint32_t ea)
{
	paged_mmu_live_t *m = pml_live();
	uint32_t page = 0;
	struct pml_identity_page_cache_entry *entry = 0;
	if (s_identity_page_cache_on) {
		page = ea & ~0xfffu;
		entry = &s_identity_page_cache[(page >> 12) & (PML_IDENTITY_PAGE_CACHE_SIZE - 1)];
		if (entry->valid && entry->tag == page &&
		    entry->generation == m->mutation_generation && !m->verify_identity) {
			/* Accounting is an explicit observer.  Production pays only the
			 * predicted-not-taken gate, not a write on every memo hit. */
			if (__builtin_expect(s_identity_page_profile_on, 0))
				s_identity_page_hits++;
			return ea;
		}
		if (__builtin_expect(s_identity_page_profile_on, 0))
			s_identity_page_misses++;
	}
	uint32_t pa = ea;
	pml_regime_t regime = pml_route(m, ea, &pa); /* IDENTITY -> ea; SOFTMMU resolved -> pa; miss -> ea */
	if (s_identity_page_cache_on && regime == PML_IDENTITY && pml_page_wholly_identity(m, ea)) {
		entry->tag = page;
		entry->generation = m->mutation_generation;
		entry->valid = 1;
		if (__builtin_expect(s_identity_page_profile_on, 0))
			s_identity_page_fills++;
	}
	return pa;
}

uint32_t pml_live_consult_ea(uint32_t ea)
{
	/* This must remain the first decision in the TLS-owning function.  A combined
	 * `flat || in_consult` expression looked equivalent in C++, but still paid the
	 * Darwin TLV resolver on the flat hot path. */
	if (s_pml_phys_reader_flat)
		return pml_live_consult_ea_body(ea);
	if (s_pml_in_consult)
		return ea;                       /* nested PTE read during a legacy walk: physical pass-through */
	s_pml_in_consult = 1;
	uint32_t pa = pml_live_consult_ea_body(ea);
	s_pml_in_consult = 0;
	return pa;
}

/* #1151: the recorded MSR[DR], for the census touch bitmap.  Marking a page touched on a
 * DR=0 real-mode access would conflate a PHYSICAL address with a LOGICAL page of the same
 * number -- the NK's own data structures live at physical addresses whose numeric value is
 * also a (non-resident) logical page index, so an undiscriminated bitmap manufactures
 * "non-resident page accessed" hits that are nothing of the kind. */
int pml_live_data_translation_on(void)
{
	paged_mmu_live_t *m = pml_live();
	return m && (m->msr & 0x10u) ? 1 : 0;
}

int pml_live_span_is_identity(uint32_t ea, uint32_t width)
{
	if (!width || width > 32 || (uint64_t)ea + width > UINT64_C(0x100000000))
		return 0;
	for (uint32_t i = 0; i < width; ++i)
		if (pml_live_consult_ea(ea + i) != ea + i)
			return 0;
	return 1;
}

/* ⛔ EVIDENCE, NOT AUTHORITY. This resolves an EA and nothing else.
 *
 * WHY (technical): it calls paged_mmu_translate() -> paged_mmu_translate_access(), which does a
 * DBAT scan and an htab_walk and returns the PA. It consults NO PP bits -- data_pte_permission()
 * and data_bat_permission() live in the same file and are reached only from
 * paged_mmu_walk_data()/paged_mmu_walk_instruction(), never from here -- and it mutates NO PTE
 * R/C. paged_mmu.h states the contract for the walk result directly: "This is evidence, not
 * permission to access `pa`", and "width, alignment, endpoint classification, and PTE R/C
 * mutation belong to the enclosing canonical transaction."
 *
 * WHY (plain): a successful answer here does NOT mean the guest is allowed to touch that memory,
 * and using the answer to write does NOT tell the guest's pager the page got dirty.
 *
 * So do not promote this into a serving route for host/HLE code. Two concrete failures it cannot
 * see: (1) a write served through a read-only (PP) mapping that real hardware refuses with a DSI
 * protection fault -- a guest-invisible corruption a refusal structurally cannot cause; (2) a
 * write that leaves the page Changed=0, i.e. 256 bytes stored into a page we have just told the
 * NK is clean, which the guest's own VMMarkCleanUnused then acts on. If serving is ever wanted,
 * the route is paged_mmu_walk_data() (which returns PAGED_MMU_DATA_PROTECTION and yields pp and
 * pte1_address) plus the existing guest_data_mmu R/C CAS -- the canonical transaction, not a raw
 * walk -- and reads before writes, because a served read cannot corrupt guest memory and a served
 * write can.
 *
 * Its legitimate use, and the one that earned it (#1691, 2026-09-19): a DIAGNOSTIC cross-check
 * taken AFTER a decision, to distinguish "our route is blind here" from "there is nothing to
 * find". pml_live_consult_ea() returns the EA unchanged for BOTH a miss and an identity mapping;
 * this function reports a miss as a miss. That difference is what named #1691's refusal, and it
 * is all this function is for. */
int pml_live_translate_arch_data(uint32_t ea, uint32_t *out_pa)
{
	paged_mmu_live_t *m = pml_live();
	uint32_t pa = ea;
	const uint32_t dr = (m->msr & 0x10u) ? 1u : 0u;
	const int ok = paged_mmu_translate(m->sr, m->bat, m->sdr1, ea, dr, &pa) ? 1 : 0;
	if (out_pa && ok)
		*out_pa = pa;
	return ok;
}

int pml_live_translate_arch_instruction(uint32_t ea, uint32_t *out_pa)
{
	paged_mmu_live_t *m = pml_live();
	uint32_t pa = ea;
	const uint32_t ir = (m->msr & 0x20u) ? 1u : 0u;
	const int ok = paged_mmu_translate_instruction(
		m->sr, m->bat, m->sdr1, ea, ir, &pa) ? 1 : 0;
	if (out_pa && ok)
		*out_pa = pa;
	return ok;
}

void ss_snapshot_pml_set_nk_namespace_installed(int installed)
{
	__atomic_store_n(&s_nk_namespace_installed, installed ? 1 : 0, __ATOMIC_RELEASE);
}

int ss_snapshot_pml_capture(const paged_mmu_live_t *m, struct SsMmuSnapshot *out)
{
	if (!m || !out)
		return 0;
	memset(out, 0, sizeof(*out));
	out->verify_identity = m->verify_identity ? 1u : 0u;
	out->nk_namespace_installed = ns_m18_nk_namespace_installed() ? 1u : 0u;
	out->tlb_policy = SS_MMU_TLB_POLICY_COLD_REBUILD;
	uint32_t flags = 0u;
	if (s_pml_phys_reader_flat)
		flags |= SS_MMU_MODE_PHYS_READER_FLAT;
	if (s_identity_page_cache_on)
		flags |= SS_MMU_MODE_IDENTITY_PAGE_CACHE;
	if (s_identity_page_profile_on)
		flags |= SS_MMU_MODE_IDENTITY_PAGE_PROFILE;
	out->mode_flags = flags;
	out->sdr1 = m->sdr1;
	out->htab_base = m->sdr1 & 0xffff0000u;
	out->htab_mask = m->sdr1 & 0x000001ffu;
	out->msr = m->msr;
	for (unsigned i = 0; i < 16u; ++i)
		out->sr[i] = m->sr[i];
	for (unsigned p = 0; p < 4u; ++p) {
		out->ibat[p][0] = m->bat[p * 2u];
		out->ibat[p][1] = m->bat[p * 2u + 1u];
		out->dbat[p][0] = m->bat[8u + p * 2u];
		out->dbat[p][1] = m->bat[8u + p * 2u + 1u];
	}
	const uint32_t n_maps = (m->n_of_maps > 0)
	    ? ((uint32_t)m->n_of_maps <= SS_MMU_MAX_OF_MAPS ? (uint32_t)m->n_of_maps : SS_MMU_MAX_OF_MAPS)
	    : 0u;
	out->of_map_count = n_maps;
	for (uint32_t i = 0; i < n_maps; ++i) {
		out->of_maps[i].virt = m->of_maps[i].virt;
		out->of_maps[i].phys = m->of_maps[i].phys;
		out->of_maps[i].size = m->of_maps[i].size;
		out->of_maps[i].mode = m->of_maps[i].mode;
	}
	return 1;
}

int ss_snapshot_pml_restore(paged_mmu_live_t *m, const struct SsMmuSnapshot *in)
{
	if (!m || !in || !ss_snapshot_mmu_validate(in))
		return 0;
	for (unsigned i = 0; i < 16u; ++i)
		m->sr[i] = in->sr[i];
	for (unsigned p = 0; p < 4u; ++p) {
		m->bat[p * 2u]      = in->ibat[p][0];
		m->bat[p * 2u + 1u] = in->ibat[p][1];
		m->bat[8u + p * 2u]      = in->dbat[p][0];
		m->bat[8u + p * 2u + 1u] = in->dbat[p][1];
	}
	m->sdr1 = in->sdr1;
	m->msr = in->msr;
	m->verify_identity = in->verify_identity ? 1 : 0;
	m->n_of_maps = (int)in->of_map_count;
	memset(m->of_maps, 0, sizeof(m->of_maps));
	for (uint32_t i = 0; i < in->of_map_count; ++i) {
		m->of_maps[i].virt = in->of_maps[i].virt;
		m->of_maps[i].phys = in->of_maps[i].phys;
		m->of_maps[i].size = in->of_maps[i].size;
		m->of_maps[i].mode = in->of_maps[i].mode;
	}
	pml_rebuild_extents(m);
	pml_set_phys_reader_flat((in->mode_flags & SS_MMU_MODE_PHYS_READER_FLAT) ? 1 : 0);
	pml_set_identity_page_cache((in->mode_flags & SS_MMU_MODE_IDENTITY_PAGE_CACHE) ? 1 : 0);
	pml_set_identity_page_profile((in->mode_flags & SS_MMU_MODE_IDENTITY_PAGE_PROFILE) ? 1 : 0);
	ss_snapshot_pml_set_nk_namespace_installed(in->nk_namespace_installed ? 1 : 0);
	m->mutation_generation++;
	g_pml_real_mode_identity_gen++;
	return 1;
}
