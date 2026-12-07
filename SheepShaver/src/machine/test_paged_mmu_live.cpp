/*
 *  test_paged_mmu_live.cpp — T1 micro-test (G1 extension, NON-CIRCULAR)
 *
 *  Replays the NK oracle (the committed 33-row final-program fixture by default; the
 *  full 139-row gitignored oracle if present via NS_NK_ORACLE) through pml_notify_* and asserts the routing:
 *  the non-identity DBAT windows (incl. the wall 0x6806e8c0) route SOFTMMU and
 *  translate to the HAND-DERIVED oracle PA; RAM / NK-code EAs route IDENTITY. Expects
 *  are hand-literals from the BAT decode (not captured from the code under test).
 *  Plus a non-vacuous corruption check. No emulator/boot; standalone like Battery D.
 */
#include "paged_mmu_live.h"
#include "paged_mmu.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail = 0;
#define CHECK(c, msg) do { if (!(c)) { fprintf(stderr, "  ! FAIL: %s\n", msg); g_fail = 1; } \
                           else        fprintf(stderr, "  ok: %s\n", msg); } while (0)

/* Empty HTAB: the wall + DBAT EAs are BAT-covered (resolve without PTEs); any
 * page-table EA misses (correct — pre-wall the HTAB is zeroed, R-PW1). */
static uint32_t pmem_read(uint32_t pa, void *opaque) { (void)pa; (void)opaque; return 0; }

/* ★B2 POSITIVE-CASE synthetic HTAB (audit#2 M1): a populated page table so the
 * identity-verify cross-check's POSITIVE path is exercised (the empty-HTAB fixture
 * only proves the negative). Backs guest-phys [SYN_HTABORG, +64KB); host-native
 * uint32 words (the walker reads host-native via the reader). */
#define SYN_HTABORG 0x00300000u
static uint8_t g_syn_htab[0x10000];
static uint32_t syn_pmem_read(uint32_t pa, void *opaque)
{
	(void)opaque;
	uint32_t off = pa - SYN_HTABORG;
	if (off + 4 > sizeof(g_syn_htab)) return 0;
	uint32_t v; memcpy(&v, g_syn_htab + off, 4); return v;   /* host-native */
}

/* (mnemonic, idx) -> SPR: IBAT0U=528..IBAT3L=535, DBAT0U=536..DBAT3L=543. */
static uint32_t bat_spr(const char *op, unsigned idx)
{
	if (!strcmp(op, "MTIBATU")) return 528 + (idx & 3) * 2;
	if (!strcmp(op, "MTIBATL")) return 529 + (idx & 3) * 2;
	if (!strcmp(op, "MTDBATU")) return 536 + (idx & 3) * 2;
	if (!strcmp(op, "MTDBATL")) return 537 + (idx & 3) * 2;
	return 0;
}

static int load_oracle(const char *path, paged_mmu_live_t *m)
{
	FILE *f = fopen(path, "r");
	if (!f) return -1;
	char line[256]; int applied = 0;
	while (fgets(line, sizeof(line), f)) {
		if (line[0] == '#' || line[0] == '\n') continue;
		char op[32]; char *vp = strstr(line, "val=");
		if (!vp || sscanf(line, "%*u %31s", op) != 1) continue;
		unsigned idx = 0, val = 0;
		char *ip = strstr(line, "idx="); if (ip) sscanf(ip, "idx=%x", &idx);
		sscanf(vp, "val=%x", &val);
		if      (!strncmp(op, "MTIBAT", 6) || !strncmp(op, "MTDBAT", 6)) {
			uint32_t spr = bat_spr(op, idx); if (spr) { pml_notify_bat(m, spr, val); applied++; }
		} else if (!strcmp(op, "MTSR"))   { pml_notify_sr(m, idx, val); applied++; }
		/* MTSRIN: use the parsed idx (production execute_mtsrin logs idx = gpr(rB)>>28).
		 * [audit#1 M2] — the old `(val>>28)&0xF` used the SR *value*, landing all writes
		 * in one SR and leaving the SR-shadow path untested. */
		else if (!strcmp(op, "MTSRIN"))   { pml_notify_sr(m, idx, val); applied++; }
		else if (!strcmp(op, "MTSDR1"))   { pml_notify_sdr1(m, val); applied++; }
	}
	fclose(f);
	return applied;
}

int main(void)
{
	paged_mmu_arch_state_t live_snapshot;
	CHECK(!pml_live_try_arch_state(&live_snapshot),
	      "live snapshot: absent singleton fails without lazy creation");
	pml_set_identity_page_cache(1);  /* exercise the production-default memo */
	paged_mmu_set_phys_reader(pmem_read, NULL);
	const char *cands[] = { getenv("NS_NK_ORACLE"),
	    "fixtures/nk-bat-program.trace",                           /* committed default */
	    "../../../docs/planning/newsheep/nk-faithful-oracle.log",  /* full gitignored oracle */
	    "docs/planning/newsheep/nk-faithful-oracle.log" };
	paged_mmu_live_t *m = pml_create();
	pml_set_identity_verify(m, 1);   /* ★B2: assert no IDENTITY EA secretly remaps */
	pml_notify_msr(m, 0x10);         /* MSR[DR]=1: translation ON (the regime at the wall) */
	int applied = -1; const char *used = NULL;
	for (int i = 0; i < 4 && applied < 0; i++) {
		if (!cands[i]) continue;
		applied = load_oracle(cands[i], m);
		if (applied >= 0) used = cands[i];
	}
	printf("T1: paged_mmu_live oracle-replay routing test\n");
	/* Deterministic realm-span gate does not depend on the optional harvested
	 * oracle: program the authenticated DBAT1 geometry directly. */
	pml_live_reset();
	pml_set_phys_reader_flat(1);
	pml_live_notify_msr(0x10);
	pml_live_notify_bat(538, 0x6800001f);
	pml_live_notify_bat(539, 0x00f00043);
	CHECK(pml_live_span_is_identity(0x10100000u, 32),
	      "realm span: complete ordinary RAM access stays identity");
	CHECK(!pml_live_span_is_identity(0x6806e8c0u, 4),
	      "realm span: nonidentity DBAT access is never admitted direct");
	CHECK(!pml_live_span_is_identity(0x67fffff0u, 32),
	      "realm span: boundary crossing into nonidentity DBAT fails direct admission");
	pml_live_reset();
	pml_set_phys_reader_flat(0);
	if (applied < 0) { printf("  SKIP (oracle not found; set NS_NK_ORACLE)\n"); pml_destroy(m); return 0; }
	printf("  applied %d writes from %s; non-identity extents=%d\n",
	       applied, used, pml_nonidentity_extent_count(m));

	/* Hand-derived expects (BAT decode): DBAT1 0x68000000→0x00f00000 (wall slice);
	 * DBAT0 0xffc00000→0x00c00000. Both non-identity (BEPI≠BRPN). */
	struct { uint32_t ea, pa; pml_regime_t reg; const char *why; } rows[] = {
		{ 0x6806e8c0, 0x00f6e8c0, PML_SOFTMMU,  "THE WALL: DBAT1 0x00f00000+0x6e8c0" },
		{ 0x68000000, 0x00f00000, PML_SOFTMMU,  "DBAT1 base" },
		{ 0xffc00000, 0x00c00000, PML_SOFTMMU,  "DBAT0 base" },
		{ 0x10100000, 0x10100000, PML_IDENTITY, "guest RAM (V=P, not remapped)" },
		{ 0x00f10000, 0x00f10000, PML_IDENTITY, "NK code low region (V=P, not remapped)" },
		{ 0x00001000, 0x00001000, PML_IDENTITY, "low memory (V=P)" },
		{ 0xffffffff, 0x00ffffff, PML_SOFTMMU,  "DBAT0 top byte (inside, just below wrap)" },
	};
	int n = (int)(sizeof(rows) / sizeof(rows[0]));
	for (int i = 0; i < n; i++) {
		uint32_t pa = 0xDEADBEEF; pml_regime_t reg;
		int ok = pml_translate(m, rows[i].ea, &pa, &reg);
		int pass = (reg == rows[i].reg) && ok && (pa == rows[i].pa);
		fprintf(stderr, "  [%s] ea=%08x -> regime=%s pa=%08x %s (%s)\n",
		        pass ? "ok" : "FAIL", rows[i].ea,
		        reg == PML_IDENTITY ? "IDENTITY" : "SOFTMMU", pa,
		        pass ? "" : "*** MISMATCH ***", rows[i].why);
		if (!pass) g_fail = 1;
	}
	CHECK(pml_nonidentity_extent_count(m) == 2, "exactly 2 non-identity DBAT extents (DBAT0+DBAT1)");
	CHECK(pml_identity_violations(m) == 0,
	      "★B2: no IDENTITY-classified EA secretly remaps (R-PW1 holds for the fixture)");

	/* Identity-DBAT guard: program a VALID identity DBAT (BEPI==BRPN) into the spare
	 * DBAT2 pair — it must NOT inflate the non-identity extent count, and an EA inside
	 * it must classify IDENTITY (V=P), not SOFTMMU. */
	pml_notify_bat(m, 540 /*DBAT2U*/, 0x20000000 | (0x1f << 2) | 0x2); /* BEPI=0x20000000, BL=0x1f (4MB), Vp */
	pml_notify_bat(m, 541 /*DBAT2L*/, 0x20000000 | 0x2);              /* BRPN=0x20000000 == BEPI -> identity */
	CHECK(pml_nonidentity_extent_count(m) == 2, "identity DBAT2 (BEPI==BRPN) does NOT add an extent");
	{
		pml_regime_t reg; uint32_t pa = 0;
		pml_translate(m, 0x20001000, &pa, &reg);
		CHECK(reg == PML_IDENTITY && pa == 0x20001000, "EA in identity DBAT2 classifies IDENTITY (V=P)");
	}

	/* Non-vacuous guard: corrupt DBAT1's BRPN (make it identity) → the wall EA must
	 * then route IDENTITY, NOT SOFTMMU→0x00f6e8c0. Proves the test reads live state. */
	pml_notify_bat(m, 537 + 1 * 2 /*DBAT1L*/, 0x68000043);   /* BRPN := BEPI -> identity */
	{
		pml_regime_t reg; uint32_t pa = 0;
		pml_translate(m, 0x6806e8c0, &pa, &reg);
		CHECK(reg == PML_IDENTITY, "corrupting DBAT1 to identity flips the wall to IDENTITY (non-vacuous)");
	}

	pml_destroy(m);

	/* ---- T3: singleton interception wrappers --------------------------------
	 * The free-function seam ppc-execute.cpp calls (gated) must mutate the SAME
	 * shared singleton the T4 consult reads. Script a minimal mtsr/mtbat/mtsdr1
	 * sequence through pml_live_notify_* and assert the singleton's shadow routes
	 * the wall exactly as the handle API did. Non-circular: the expected PA is the
	 * same hand-derived oracle value (0x00f6e8c0), not read from the singleton. */
	pml_live_reset();
	/* The production reader declares that PTEG reads stay in physical memory, which
	 * selects the TLS-free entry path.  Translation results must remain identical;
	 * this test covers that selector while the generated-code audit separately
	 * proves the absence of a Darwin TLV lookup. */
	pml_set_phys_reader_flat(1);
	pml_live_notify_msr(0x10);        /* MSR[DR]=1: translation ON */
	pml_live_notify_sdr1(0x1fe0001f);
	pml_live_notify_bat(536 /*DBAT0U*/, 0xffc0007f);
	pml_live_notify_bat(537 /*DBAT0L*/, 0x00c00043);
	pml_live_notify_bat(538 /*DBAT1U*/, 0x6800001f);
	pml_live_notify_bat(539 /*DBAT1L*/, 0x00f00043);
	{
		uint32_t pa = 0xDEADBEEF; pml_regime_t reg;
		int ok = pml_translate(pml_live(), 0x6806e8c0, &pa, &reg);
		CHECK(ok && reg == PML_SOFTMMU && pa == 0x00f6e8c0,
		      "T3 singleton: pml_live_notify_* programs the shared shadow → wall routes SOFTMMU→0x00f6e8c0");
		CHECK(pml_nonidentity_extent_count(pml_live()) == 2,
		      "T3 singleton: 2 non-identity extents after the scripted DBAT sequence");

		/* T4a consult (the vm_do_get_real_address hook): EA → physical. The wall EA
		 * translates to its PA; an identity-RAM EA passes through unchanged (V=P). */
		CHECK(pml_live_consult_ea(0x6806e8c0) == 0x00f6e8c0,
		      "T4a consult: wall EA 0x6806e8c0 → phys 0x00f6e8c0 (non-identity translate)");
		CHECK(pml_live_consult_ea(0x10100000) == 0x10100000,
		      "T4a consult: identity-RAM EA passes through unchanged (V=P hot path)");
		CHECK(pml_live_consult_ea(0x00001000) == 0x00001000,
		      "T4a consult: low-mem identity EA unchanged");
		CHECK(pml_live_consult_ea(0x00001004) == 0x00001004,
		      "T4a identity-page memo: second access in a proven identity page remains V=P");
		CHECK(pml_live_span_is_identity(0x10100000u, 32),
		      "realm span: complete ordinary RAM access stays identity");
		CHECK(!pml_live_span_is_identity(0x6806e8c0u, 4),
		      "realm span: nonidentity DBAT access is never admitted direct");
		CHECK(!pml_live_span_is_identity(0x67fffff0u, 32),
		      "realm span: access crossing into nonidentity DBAT fails direct admission");

		/* #1151 spike: BAT-covered identity is a different question from
		 * "not remapped". With the scripted DBATs (0xffc00000->0x00c00000 and
		 * 0x68000000->0x00f00000, both Vs|Vp) no identity DBAT exists, so ordinary
		 * RAM is NOT bat-identity even though the legacy predicate calls it V=P. */
		CHECK(pml_live_span_is_identity(0x10100000u, 4) &&
		      !pml_live_span_is_bat_identity(0x10100000u, 4),
		      "bat-identity: uncovered RAM is legacy-identity but NOT bat-identity");
		CHECK(!pml_live_span_is_bat_identity(0x6806e8c0u, 4),
		      "bat-identity: a non-identity DBAT window is not identity");
		pml_live_notify_msr(0x00);
		CHECK(pml_live_span_is_bat_identity(0x10100000u, 4),
		      "bat-identity: MSR[DR]=0 is real-mode identity");
		pml_live_notify_msr(0x10);
		pml_live_notify_bat(540 /*DBAT2U*/, 0x10000003 | (0x7f << 2)); /* 16MB, Vs|Vp */
		pml_live_notify_bat(541 /*DBAT2L*/, 0x10000002);                /* identity */
		CHECK(pml_live_span_is_bat_identity(0x10100000u, 4),
		      "bat-identity: an identity DBAT (BEPI==BRPN) admits a covered span");
		CHECK(!pml_live_span_is_bat_identity(0x10fffffeu, 4),
		      "bat-identity: a span leaving the block is refused");
		CHECK(!pml_live_span_is_bat_identity(0x11000000u, 4),
		      "bat-identity: the first byte past the block is uncovered");
		pml_live_notify_msr(0x4010);                                     /* PR=1 */
		pml_live_notify_bat(540 /*DBAT2U*/, 0x10000002 | (0x7f << 2)); /* Vs only */
		CHECK(!pml_live_span_is_bat_identity(0x10100000u, 4),
		      "bat-identity: a supervisor-only DBAT does not cover a user access");
		pml_live_notify_msr(0x10);
		CHECK(pml_live_span_is_bat_identity(0x10100000u, 4),
		      "bat-identity: the same DBAT covers the supervisor access");
		pml_live_notify_bat(540 /*DBAT2U*/, 0);
		pml_live_notify_bat(541 /*DBAT2L*/, 0);

		/* #1621 DBAT-only span translation (ported from #1647 for M3-band v2), plus the
		 * v2 fact that v1's routed EA, the live KDP page 0fdfeecc, has no DBAT here. */
		{
			uint32_t bpa = 0, u = 0, l = 0;
			CHECK(pml_live_span_dbat_translate(0x6806d444u, 4, 0x1010u, &bpa) &&
			      bpa == 0x00f6d444u,
			      "dbat-translate: EA 6806d444 -> 00f6d444 through DBAT1");
			CHECK(!pml_live_span_dbat_translate(0x6806d444u, 4, 0x1000u, &bpa),
			      "dbat-translate: DR=0 is not a BAT translation");
			CHECK(!pml_live_span_dbat_translate(0x680ffffeu, 4, 0x1010u, &bpa),
			      "dbat-translate: a span leaving DBAT1 is refused");
			CHECK(!pml_live_span_dbat_translate(0x0fdfeeccu, 4, 0x1010u, &bpa),
			      "dbat-translate: KDP page 0fdfeecc has no DBAT (M3-band v2 counts it nk_private)");
			CHECK(pml_live_span_dbat_translate(0xffc00010u, 4, 0x10u, &bpa) &&
			      bpa == 0x00c00010u,
			      "dbat-translate: DBAT0 ROM window translates too (predicate is BAT-generic)");
			CHECK(!pml_live_span_dbat_translate(0xfffffffeu, 4, 0x10u, &bpa),
			      "dbat-translate: a 32-bit wrap is refused");
			pml_live_notify_bat(538 /*DBAT1U*/, 0x6800001d); /* Vp only */
			CHECK(!pml_live_span_dbat_translate(0x6806d444u, 4, 0x1010u, &bpa),
			      "dbat-translate: a user-only DBAT does not cover a supervisor load");
			CHECK(pml_live_span_dbat_translate(0x6806d444u, 4, 0x5010u, &bpa),
			      "dbat-translate: ...but covers the same load with PR=1");
			CHECK(pml_live_get_dbat(1, &u, &l) && u == 0x6800001du,
			      "dbat-get: DBAT1U reads back the shadow value");
			CHECK(!pml_live_get_dbat(4, &u, &l), "dbat-get: pair 4 is out of range");
			pml_live_notify_bat(538 /*DBAT1U*/, 0x6800001f);
		}

		pml_live_reset();
		CHECK(pml_nonidentity_extent_count(pml_live()) == 0,
		      "T3 singleton: pml_live_reset clears the shadow");
		CHECK(pml_live_consult_ea(0x6806e8c0) == 0x6806e8c0,
		      "T4a consult: after reset, the wall EA is identity again (no stale mapping)");

		CHECK(pml_live_consult_ea(0x40000100) == 0x40000100,
		      "T4a identity-page memo: candidate page initially routes V=P");
		CHECK(pml_live_consult_ea(0x40000104) == 0x40000104,
		      "T4a identity-page memo: candidate page hit remains V=P");
		pml_record_of_map(pml_live(), 0x40000000u, 0x30000000u, 0x1000u, 0x2au);
		CHECK(pml_live_consult_ea(0x40000104) == 0x30000104,
		      "T4a identity-page memo: OF-map mutation invalidates cached V=P");

		pml_live_reset();
		pml_live_notify_msr(0x10);
		CHECK(pml_live_consult_ea(0x40000100) == 0x40000100,
		      "T4a identity-page memo: DBAT candidate page initially routes V=P");
		CHECK(pml_live_consult_ea(0x40000104) == 0x40000104,
		      "T4a identity-page memo: DBAT candidate page hit remains V=P");
		pml_live_notify_bat(536 /*DBAT0U*/, 0x40000002); /* 128KB, Vp */
		pml_live_notify_bat(537 /*DBAT0L*/, 0x30000002); /* non-identity -> 0x30000000 */
		CHECK(pml_live_consult_ea(0x40000104) == 0x30000104,
		      "T4a identity-page memo: DBAT mutation invalidates cached V=P");
	}
	/* Restore the fail-safe legacy contract for the independent verification cases
	 * below; the selector is process-global and must not leak between test phases. */
	pml_set_phys_reader_flat(0);

	/* ---- ★B2 verify POSITIVE case (audit#2 M1) -----------------------------
	 * The empty-HTAB fixture only proves the cross-check's NEGATIVE path (no PTE →
	 * no violation, trivially). Populate a real PTE that remaps an IDENTITY EA (one
	 * NOT covered by any DBAT, so the classifier calls it IDENTITY) to a DIFFERENT
	 * RPN, and assert the verify cross-check FIRES (violations>=1) — proving it
	 * "converts the silent hole into a loud failure", not just asserts on emptiness. */
	{
		const uint32_t EA = 0x00200000;   /* identity: outside DBAT0(0xffc..)/DBAT1(0x68..) */
		const uint32_t VSID = 0x000ABCu, RPN = 0x00400u;   /* RPN<<12 = 0x00400000 != EA */
		uint32_t pidx = (EA >> 12) & 0xFFFF;
		uint32_t api  = (pidx >> 10) & 0x3F;
		uint32_t hash = (VSID ^ pidx) & 0x7FFFF;
		uint32_t htaborg = SYN_HTABORG, htabmask = 0;          /* SDR1 = htaborg | mask */
		uint32_t pteg = (htaborg & 0xFE000000)
		              | ((((htaborg & 0x01FF0000) >> 16) | ((hash >> 10) & htabmask)) << 16)
		              | ((hash & 0x3FF) << 6);
		uint32_t off = pteg - SYN_HTABORG;                     /* slot 0 of the primary PTEG */
		uint32_t pte0 = (1u << 31) | (VSID << 7) | (0u << 6) | api;   /* V, VSID, H=0, API */
		uint32_t pte1 = RPN << 12;
		memset(g_syn_htab, 0, sizeof(g_syn_htab));
		memcpy(g_syn_htab + off,     &pte0, 4);
		memcpy(g_syn_htab + off + 4, &pte1, 4);
		paged_mmu_set_phys_reader(syn_pmem_read, NULL);

		paged_mmu_live_t *mp = pml_create();
		pml_set_identity_verify(mp, 1);
		pml_notify_msr(mp, 0x10);                /* MSR[DR]=1 */
		pml_notify_sr(mp, 0, VSID);              /* segment 0 → VSID */
		pml_notify_sdr1(mp, htaborg | htabmask); /* point the walker at the synthetic HTAB */
		/* no DBAT → EA is IDENTITY by the classifier, but the HTAB remaps it */
		uint32_t pa = 0; pml_regime_t reg;
		pml_translate(mp, EA, &pa, &reg);
		CHECK(reg == PML_IDENTITY,
		      "★B2+: the remapped EA still classifies IDENTITY (no DBAT covers it)");
		CHECK(pml_identity_violations(mp) >= 1,
		      "★B2+ POSITIVE: a real PTE remapping an IDENTITY EA FIRES the verify cross-check");

		/* #1151 POSITIVE CONTROLS for the split counters. A zero from the live boot is
		 * only worth anything if each of these can be shown to move. */
		{
			struct pml_verify_counts vc;
			pml_identity_verify_counts(mp, &vc);
			CHECK(vc.checked >= 1 && vc.violations == pml_identity_violations(mp),
			      "#1151 POSITIVE: the cross-check counts what it examined, and violations agree");
			CHECK(vc.dr1_seen >= 1 && vc.dr0_seen == 0,
			      "#1151: the recorded MSR[DR] arm reports the DR it actually walked under");
			CHECK(vc.dr1_forced_remapped >= 1,
			      "#1151 POSITIVE: the forced-DR=1 arm also reports the remap");
			CHECK(vc.identity_ok == 0,
			      "#1151: a remapped EA is NOT miscounted as genuinely identity");
			/* An EA with no PTE and no BAT must land in `unmapped`, NOT in `identity_ok`:
			 * the whole point of the split is that "no translation" was previously folded
			 * into a clean zero. */
			uint32_t upa = 0; pml_regime_t ureg;
			pml_translate(mp, 0x00201000u, &upa, &ureg);
			pml_identity_verify_counts(mp, &vc);
			CHECK(vc.unmapped >= 1,
			      "#1151 POSITIVE: an EA the guest tables do not map is counted UNMAPPED, not clean");
		}

		/* The live architectural APIs deliberately have no pager phase input.
		 * Exercise the same PTE through the production singleton, including a
		 * nonzero page offset, so IR/DR remain the sole translation controls. */
		pml_live_reset();
		pml_live_notify_sr(0, VSID);
		pml_live_notify_sdr1(htaborg | htabmask);
		CHECK(pml_live_try_arch_state(&live_snapshot) &&
		      live_snapshot.sr[0] == VSID &&
		      live_snapshot.sdr1 == (htaborg | htabmask),
		      "live snapshot: copies current SR/SDR1 state by value");
		CHECK(pml_live_arch_state_matches(&live_snapshot),
		      "live snapshot: unchanged architectural state matches exactly");
		pml_live_notify_sr(1, 0x01234567u);
		CHECK(!pml_live_arch_state_matches(&live_snapshot),
		      "live snapshot: SR mutation invalidates retained register evidence");
		pml_live_notify_sr(1, 0u);
		CHECK(pml_live_try_arch_state(&live_snapshot) &&
		      pml_live_arch_state_matches(&live_snapshot),
		      "live snapshot: fresh copy accepts the restored SR register shadow");
		pml_live_notify_bat(528 /*IBAT0U*/, 0x40000003u);
		CHECK(!pml_live_arch_state_matches(&live_snapshot),
		      "live snapshot: BAT mutation invalidates retained register evidence");
		pml_live_notify_bat(528 /*IBAT0U*/, 0u);
		CHECK(pml_live_try_arch_state(&live_snapshot) &&
		      pml_live_arch_state_matches(&live_snapshot),
		      "live snapshot: fresh copy accepts the restored BAT register shadow");
		pml_live_notify_sdr1((htaborg | htabmask) + 1u);
		CHECK(!pml_live_arch_state_matches(&live_snapshot),
		      "live snapshot: SDR1 mutation invalidates retained register evidence");
		pml_live_notify_sdr1(htaborg | htabmask);
		CHECK(pml_live_try_arch_state(&live_snapshot) &&
		      pml_live_arch_state_matches(&live_snapshot),
		      "live snapshot: fresh copy accepts the restored SDR1 register shadow");
		{
			const uint32_t OFFSET_EA = EA + 0x123u;
			const uint32_t MISSING_EA = EA + 0x1000u;
			uint32_t live_pa = 0xdeadbeefu;
			pml_live_notify_msr(0x10u);
			CHECK(!pml_live_arch_state_matches(&live_snapshot),
			      "live snapshot: MSR/generation mutation invalidates retained evidence");
			CHECK(pml_live_try_arch_state(&live_snapshot) &&
			      live_snapshot.msr == 0x10u &&
			      pml_live_arch_state_matches(&live_snapshot),
			      "live snapshot: a fresh value copy matches the complete live shadow");
			CHECK(pml_live_translate_arch_data(OFFSET_EA, &live_pa) &&
			      live_pa == 0x00400123u,
			      "live architectural data: DR=1 walks the nonidentity HTAB without a phase flag");
			live_pa = 0xdeadbeefu;
			CHECK(!pml_live_translate_arch_data(MISSING_EA, &live_pa) &&
			      live_pa == 0xdeadbeefu,
			      "live architectural data: an HTAB miss fails without publishing a PA");
			pml_live_notify_msr(0u);
			CHECK(pml_live_translate_arch_data(OFFSET_EA, &live_pa) &&
			      live_pa == OFFSET_EA,
			      "live architectural data: DR=0 is identity despite the planted PTE");
			pml_live_notify_msr(0x20u);
			CHECK(pml_live_translate_arch_instruction(OFFSET_EA, &live_pa) &&
			      live_pa == 0x00400123u,
			      "live architectural fetch: IR=1 walks the nonidentity HTAB without a phase flag");
			live_pa = 0xdeadbeefu;
			CHECK(!pml_live_translate_arch_instruction(MISSING_EA, &live_pa) &&
			      live_pa == 0xdeadbeefu,
			      "live architectural fetch: an HTAB miss fails without publishing a PA");
			pml_live_notify_msr(0u);
			CHECK(pml_live_translate_arch_instruction(OFFSET_EA, &live_pa) &&
			      live_pa == OFFSET_EA,
			      "live architectural fetch: IR=0 is identity despite the planted PTE");
		}
		pml_live_reset();
		pml_destroy(mp);
		paged_mmu_set_phys_reader(pmem_read, NULL);   /* restore the empty reader */
	}

	/* ---- /mmu=S1 FIRST SLICE: the OF-CI shadow-verify falsifier ----------------
	 * The OF `/mmu` recording stub answers a host-side V=P identity for in-aperture EAs.
	 * This slice cross-checks that pml_route() AGREES on those identity cases (the exact
	 * verdict the [S2B-MMU-S1] log emits), and that pml_record_of_map() ingests the OF map.
	 * State here is the PRE-NK shadow (no BAT/SDR1 programmed) — exactly what the OF-CI
	 * callback sees when the stub answers identity — so every EA must route IDENTITY pa=ea. */
	{
		paged_mmu_live_t *ms = pml_create();
		paged_mmu_set_phys_reader(pmem_read, NULL);   /* empty HTAB, R-PW1 holds */
		pml_set_identity_verify(ms, 1);

		/* The identity EAs the OF stub serves V=P (low GPA, the loaded image, a RAM/ROM
		 * aperture address): pml_route must AGREE — PML_IDENTITY with pa==ea — zero violations. */
		const uint32_t ID_EAS[] = { 0x00000000u, 0x00200000u, 0x01000000u, 0x3ff00000u, 0xfff00000u };
		int all_agree = 1;
		for (unsigned i = 0; i < sizeof(ID_EAS)/sizeof(ID_EAS[0]); i++) {
			uint32_t pa = 0xdeadbeefu;
			pml_regime_t reg = pml_route(ms, ID_EAS[i], &pa);
			if (!(reg == PML_IDENTITY && pa == ID_EAS[i])) all_agree = 0;
		}
		CHECK(all_agree,
		      "/mmu=S1: pml_route AGREES with the V=P stub on identity EAs (IDENTITY, pa==ea)");
		CHECK(pml_identity_violations(ms) == 0,
		      "/mmu=S1: identity-verify ON -> ZERO violations on the pre-NK shadow (R-PW1 holds)");

		/* pml_record_of_map ingest (the frozen shared interface). */
		CHECK(pml_of_map_count(ms) == 0, "/mmu=S1: OF-map table starts empty");
		pml_record_of_map(ms, 0x80000000u, 0xf3000000u, 0x1000u, 0x2au);  /* non-identity (MMIO) */
		pml_record_of_map(ms, 0x00010000u, 0x00010000u, 0x1000u, 0x12u);  /* identity no-op */
		CHECK(pml_of_map_count(ms) == 2, "/mmu=S1: pml_record_of_map ingests OF /mmu map records");

		/* ---- slice 2: pml_translate/pml_route HONORS the recorded OF maps -----------
		 * A non-identity record routes SOFTMMU to the offset-preserving recorded phys; an
		 * identity record routes IDENTITY; an EA outside every record falls through to the
		 * BAT/identity classifier (here: IDENTITY, empty shadow). */
		{
			uint32_t pa; pml_regime_t reg;

			reg = pml_route(ms, 0x80000000u, &pa);   /* base of the non-identity map */
			CHECK(reg == PML_SOFTMMU && pa == 0xf3000000u,
			      "/mmu=S1: OF non-identity map base routes SOFTMMU to recorded phys");

			reg = pml_route(ms, 0x80000800u, &pa);   /* mid-range: offset preserved */
			CHECK(reg == PML_SOFTMMU && pa == 0xf3000800u,
			      "/mmu=S1: OF non-identity map mid-range preserves the offset (phys+off)");

			reg = pml_route(ms, 0x80001000u, &pa);   /* first byte PAST [virt,virt+size) */
			CHECK(reg == PML_IDENTITY && pa == 0x80001000u,
			      "/mmu=S1: EA just past the OF map falls through to IDENTITY (V=P)");

			reg = pml_route(ms, 0x00010040u, &pa);   /* inside the identity OF map */
			CHECK(reg == PML_IDENTITY && pa == 0x00010040u,
			      "/mmu=S1: OF identity map (phys==virt) routes IDENTITY (V=P)");

			int ok = pml_translate(ms, 0x80000abcu, &pa, &reg);
			CHECK(ok && reg == PML_SOFTMMU && pa == 0xf3000abcu,
			      "/mmu=S1: pml_translate reports ok+SOFTMMU+recorded phys for an in-range EA");

			CHECK(pml_identity_violations(ms) == 0,
			      "/mmu=S1: OF-map routing keeps identity-verify at ZERO violations");
		}

		pml_destroy(ms);
	}

	printf("test_paged_mmu_live: %s\n", g_fail ? "FAIL" : "ALL PASS");
	return g_fail;
}
