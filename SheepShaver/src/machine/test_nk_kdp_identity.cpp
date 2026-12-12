/*
 *  test_nk_kdp_identity.cpp - NanoKernel KDP identity state machine
 *  (nk_kdp_identity.h).  Pure: no emulator, no guest.
 *
 *  Covers: establishment at the first kernel SDR1 (and refusal outside RAM),
 *  foreign / kernel-return / SPRG0-vouched relocation / provisional and
 *  ambiguous follow, the accessor and kernel-context answers, the canonical
 *  ISI/DSI route admission, the EDP-frame fail-stop predicate the SDR1 handler
 *  evaluates (identity vs NS_NK_KDP_FROM_SDR1 escape), Restart across 128 /
 *  256 / 512 MiB geometries, snapshot seeding in kernel and foreign contexts,
 *  bounded receipts, and the escape parser.
 *
 *  Does not cover: the emulator seams themselves (jit-test/
 *  run-nk-kdp-identity.sh drives execute_mtspr and the ISI/DSI routes on both
 *  lanes) or a real Restart/snapshot of a booted guest (UNMEASURED here).
 */
#include "nk_kdp_identity.h"

#include <stdio.h>
#include <string.h>

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
	fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); g_fail = 1; } } while (0)

static const uint32_t kRamBase = 0;
static const uint32_t k256 = 0x10000000u, k128 = 0x08000000u, k512 = 0x20000000u;
/* Kernel SDR1s at RAM top.  Only 0x0fe0001f is a traced value (vpc11-sdr1:
 * v02.28 universal 9.2.2, 256 MiB, VM on, product medium).  0x07f0000f is quoted
 * by COHERENT-VM-ON-DESIGN (128 MiB) and 0x1fc0003f is DERIVED by the same
 * RAM-top rule, not measured; the state machine does not depend on which. */
static const uint32_t kSdr1_256 = 0x0fe0001fu, kKdp_256 = 0x0fdfe000u;
static const uint32_t kSdr1_128 = 0x07f0000fu, kKdp_128 = 0x07efe000u;
static const uint32_t kSdr1_512 = 0x1fc0003fu, kKdp_512 = 0x1fbfe000u;
static const uint32_t kVpc = 0x00be0000u, kVpcDerived = 0x00bde000u;

static NsNkKdpIdentity &fresh(uint8_t mode)
{
	NsNkKdpIdentity &s = ns_nk_kdp_identity_state();
	memset(&s, 0, sizeof(s));
	s.mode = mode;
	return s;
}

/* The predicate execute_mtspr(SPR_SDR1) evaluates after the note:
 * ns_nk_live_kdp_base(s) + 0x1000 != live EDP  ->  wp3-edp-live-frame-changed. */
static bool edp_stop(uint32_t sdr1, uint32_t live_edp)
{
	return ns_nk_identity_kdp_for(sdr1) + 0x1000u != live_edp;
}

static void test_vpc_sequence(void)
{
	NsNkKdpIdentity &s = fresh(NS_NK_KDP_MODE_IDENTITY);
	CHECK(ns_nk_identity_kdp_for(kSdr1_256) == kKdp_256);   /* pre-identity: derived */
	CHECK(ns_nk_identity_note_sdr1(s, kSdr1_256, 0, kRamBase, k256) == NS_NK_SDR1_ESTABLISHED);
	CHECK(s.kdp == kKdp_256 && s.kernel_sdr1 == kSdr1_256 && s.generation == 1 &&
	      s.source == NS_NK_ID_SRC_FIRST_SDR1 && !s.corroborated);
	const uint32_t edp = kKdp_256 + 0x1000u;
	/* VPC: SPRG0 still names the kernel's KDP. */
	CHECK(ns_nk_identity_note_sdr1(s, kVpc, kKdp_256, kRamBase, k256) == NS_NK_SDR1_FOREIGN);
	CHECK(s.kdp == kKdp_256 && s.foreign_active && s.corroborated && s.generation == 1);
	CHECK(ns_nk_identity_kdp_for(kVpc) == kKdp_256);
	CHECK(!ns_nk_identity_kernel_context(kVpc));
	CHECK(ns_nk_identity_kernel_context(kSdr1_256));
	CHECK(!edp_stop(kVpc, edp));                              /* the false positive is gone */
	CHECK(ns_nk_identity_route_kdp(kVpc, kKdp_256) == kKdp_256);
	CHECK(ns_nk_identity_route_kdp(kVpc, kVpcDerived) == kVpcDerived); /* legacy rule kept */
	CHECK(ns_nk_identity_route_kdp(kVpc, 0x12345000u) == 0);  /* SPRG0 replaced: refused */
	/* Return to the kernel. */
	CHECK(ns_nk_identity_note_sdr1(s, kSdr1_256, kKdp_256, kRamBase, k256) == NS_NK_SDR1_KERNEL_RETURN);
	CHECK(!s.foreign_active && s.kernel_returns == 1 && s.kdp == kKdp_256);
	CHECK(ns_nk_identity_note_sdr1(s, kSdr1_256, kKdp_256, kRamBase, k256) == NS_NK_SDR1_KERNEL);
	/* Same KDP, different HTABMASK: still the kernel. */
	CHECK(ns_nk_identity_note_sdr1(s, 0x0fe0000fu, kKdp_256, kRamBase, k256) == NS_NK_SDR1_KERNEL);
	CHECK(s.kernel_sdr1 == 0x0fe0000fu);

	/* The escape restores the old derivation, and with it the old stop. */
	NsNkKdpIdentity &e = fresh(NS_NK_KDP_MODE_FROM_SDR1);
	CHECK(ns_nk_identity_note_sdr1(e, kSdr1_256, 0, kRamBase, k256) == NS_NK_SDR1_ESCAPE);
	CHECK(ns_nk_identity_note_sdr1(e, kVpc, kKdp_256, kRamBase, k256) == NS_NK_SDR1_ESCAPE);
	CHECK(e.kdp == 0 && e.escape_writes == 2);
	CHECK(ns_nk_identity_kdp_for(kVpc) == kVpcDerived);
	CHECK(edp_stop(kVpc, edp));
	CHECK(ns_nk_identity_kernel_context(kVpc));               /* escape: no gating */
	CHECK(ns_nk_identity_route_kdp(kVpc, kKdp_256) == 0);     /* the pre-identity ISI/DSI reject */
}

static void test_relocation_and_follow(void)
{
	NsNkKdpIdentity &s = fresh(NS_NK_KDP_MODE_IDENTITY);
	ns_nk_identity_note_sdr1(s, kSdr1_256, 0, kRamBase, k256);
	/* SPRG0 moved with the HTAB: genuine, the identity follows and the old
	 * frame-change stop still fires for an armed EDP redirect. */
	CHECK(ns_nk_identity_note_sdr1(s, kSdr1_128, kKdp_128, kRamBase, k256) == NS_NK_SDR1_RELOCATED);
	CHECK(s.kdp == kKdp_128 && s.generation == 2 && s.source == NS_NK_ID_SRC_RELOCATION);
	CHECK(edp_stop(kSdr1_128, kKdp_256 + 0x1000u));
	/* Never corroborated (Init.s window) and SPRG0 names neither: follow. */
	NsNkKdpIdentity &p = fresh(NS_NK_KDP_MODE_IDENTITY);
	ns_nk_identity_note_sdr1(p, kSdr1_256, 0x68ffe000u, kRamBase, k256);
	CHECK(ns_nk_identity_note_sdr1(p, kSdr1_128, 0x68ffe000u, kRamBase, k256) ==
	      NS_NK_SDR1_PROVISIONAL_FOLLOW);
	CHECK(p.kdp == kKdp_128 && p.source == NS_NK_ID_SRC_FOLLOW);
	/* Corroborated, then SPRG0 names neither: ambiguous, also follows (loud). */
	NsNkKdpIdentity &a = fresh(NS_NK_KDP_MODE_IDENTITY);
	ns_nk_identity_note_sdr1(a, kSdr1_256, kKdp_256, kRamBase, k256);
	CHECK(a.corroborated);
	CHECK(ns_nk_identity_note_sdr1(a, kVpc, 0, kRamBase, k256) == NS_NK_SDR1_AMBIGUOUS_FOLLOW);
	CHECK(a.kdp == kVpcDerived && edp_stop(kVpc, kKdp_256 + 0x1000u));
	/* Follow to an unusable SDR1 drops to the legacy derivation. */
	/* (A follow re-establishes uncorroborated, so the next one is provisional.) */
	CHECK(ns_nk_identity_note_sdr1(a, 0, 0, kRamBase, k256) == NS_NK_SDR1_PROVISIONAL_FOLLOW);
	CHECK(a.kdp == 0 && ns_nk_identity_kdp_for(0) == 0);
	/* SDR1 outside RAM never establishes an identity. */
	NsNkKdpIdentity &g = fresh(NS_NK_KDP_MODE_IDENTITY);
	CHECK(ns_nk_identity_note_sdr1(g, kSdr1_512, 0, kRamBase, k256) == NS_NK_SDR1_PRE_IDENTITY);
	CHECK(ns_nk_identity_note_sdr1(g, 0, 0, kRamBase, k256) == NS_NK_SDR1_PRE_IDENTITY);
	CHECK(g.kdp == 0);
}

static void test_late_reconciliation(void)
{
	/* Init.s-order second install (the S4 disk `krnl 0` risk): SDR1 moves while
	 * SPRG0 still names the old KDP -> foreign; SPRG0 then follows -> promoted. */
	NsNkKdpIdentity &s = fresh(NS_NK_KDP_MODE_IDENTITY);
	ns_nk_identity_note_sdr1(s, kSdr1_256, kKdp_256, kRamBase, k256);
	CHECK(!ns_nk_identity_reconcile(s, kSdr1_256, kKdp_256, kRamBase, k256)); /* not foreign */
	CHECK(ns_nk_identity_note_sdr1(s, kSdr1_128, kKdp_256, kRamBase, k256) == NS_NK_SDR1_FOREIGN);
	CHECK(ns_nk_identity_kdp_for(kSdr1_128) == kKdp_256);                    /* window: stale */
	CHECK(!ns_nk_identity_reconcile(s, kSdr1_128, kKdp_256, kRamBase, k256)); /* SPRG0 not yet */
	CHECK(!ns_nk_identity_reconcile(s, kSdr1_128, 0x12345000u, kRamBase, k256));
	CHECK(!ns_nk_identity_reconcile(s, kSdr1_128, kKdp_128, kRamBase, k128 / 2)); /* outside RAM */
	CHECK(ns_nk_identity_reconcile(s, kSdr1_128, kKdp_128, kRamBase, k256));
	CHECK(s.kdp == kKdp_128 && s.kernel_sdr1 == kSdr1_128 && s.generation == 2 &&
	      s.source == NS_NK_ID_SRC_RELOCATION && !s.foreign_active && s.relocations == 1);
	CHECK(ns_nk_identity_kdp_for(kSdr1_128) == kKdp_128);
	CHECK(!ns_nk_identity_reconcile(s, kSdr1_128, kKdp_128, kRamBase, k256)); /* idempotent */
	/* Unknown geometry (ISI/DSI units) relies on SPRG0 alone. */
	NsNkKdpIdentity &u = fresh(NS_NK_KDP_MODE_IDENTITY);
	ns_nk_identity_note_sdr1(u, kSdr1_256, kKdp_256, kRamBase, k256);
	ns_nk_identity_note_sdr1(u, kSdr1_512, kKdp_256, kRamBase, k512);
	CHECK(ns_nk_identity_reconcile(u, kSdr1_512, kKdp_512, 0, 0) && u.kdp == kKdp_512);
	CHECK(u.late_pending);
	ns_nk_identity_reset_boot(u);
	CHECK(!u.late_pending && !ns_nk_read_kernel(u).kdp && !ns_nk_read_kernel(u).kernel_sdr1);
	/* A real foreign context (VPC) whose SPRG0 never follows stays foreign. */
	NsNkKdpIdentity &v = fresh(NS_NK_KDP_MODE_IDENTITY);
	ns_nk_identity_note_sdr1(v, kSdr1_256, kKdp_256, kRamBase, k256);
	/* Switch immediately after the host pinned a kernel read, before its
	 * architecture fallback captures the new live registers. */
	const auto pin = ns_nk_read_kernel(v);
	CHECK(pin.kdp == kKdp_256 && pin.accepts(kSdr1_256));
	ns_nk_identity_note_sdr1(v, kVpc, kKdp_256, kRamBase, k256);
	CHECK(!pin.accepts(kVpc) && ns_nk_read_kernel(v).kernel_sdr1 == kSdr1_256);
	CHECK(!ns_nk_identity_reconcile(v, kVpc, kKdp_256, kRamBase, k256) && v.kdp == kKdp_256);
	/* Escape: never reconciles (no identity). */
	NsNkKdpIdentity &e = fresh(NS_NK_KDP_MODE_FROM_SDR1);
	ns_nk_identity_note_sdr1(e, kSdr1_256, kKdp_256, kRamBase, k256);
	CHECK(!ns_nk_identity_reconcile(e, kSdr1_128, kKdp_128, kRamBase, k256));
}

static void test_restart_geometries(void)
{
	NsNkKdpIdentity &s = fresh(NS_NK_KDP_MODE_IDENTITY);
	const struct { uint32_t ram, sdr1, kdp; } geo[] = {
		{ k256, kSdr1_256, kKdp_256 }, { k128, kSdr1_128, kKdp_128 },
		{ k512, kSdr1_512, kKdp_512 }, { k256, kSdr1_256, kKdp_256 }
	};
	uint32_t gen = 0;
	for (unsigned i = 0; i < sizeof(geo) / sizeof(geo[0]); ++i) {
		/* Leave the previous generation inside a foreign context: Restart must
		 * not inherit either its KDP or its foreign state. */
		if (i) {
			ns_nk_identity_note_sdr1(s, kVpc, s.kdp, kRamBase, geo[i - 1].ram);
			CHECK(s.foreign_active);
			ns_nk_identity_reset_boot(s);
			CHECK(s.kdp == 0 && !s.foreign_active && s.generation == gen);
			CHECK(ns_nk_identity_kdp_for(geo[i].sdr1) == geo[i].kdp);  /* pre-identity */
		}
		CHECK(ns_nk_identity_note_sdr1(s, geo[i].sdr1, 0, kRamBase, geo[i].ram) ==
		      NS_NK_SDR1_ESTABLISHED);
		CHECK(s.kdp == geo[i].kdp && s.generation == ++gen);
		CHECK(ns_nk_identity_note_sdr1(s, kVpc, geo[i].kdp, kRamBase, geo[i].ram) ==
		      NS_NK_SDR1_FOREIGN);
		CHECK(ns_nk_identity_kdp_for(kVpc) == geo[i].kdp);
		CHECK(ns_nk_identity_note_sdr1(s, geo[i].sdr1, geo[i].kdp, kRamBase, geo[i].ram) ==
		      NS_NK_SDR1_KERNEL_RETURN);
	}
}

static void test_snapshot_seed(void)
{
	/* Kernel-context snapshot. */
	NsNkKdpIdentity &s = fresh(NS_NK_KDP_MODE_IDENTITY);
	ns_nk_identity_seed(s, kKdp_256, kSdr1_256, kKdp_256, NS_NK_ID_SRC_SNAPSHOT);
	CHECK(s.kdp == kKdp_256 && s.kernel_sdr1 == kSdr1_256 && !s.foreign_active && s.corroborated);
	CHECK(ns_nk_identity_note_sdr1(s, kVpc, kKdp_256, kRamBase, k256) == NS_NK_SDR1_FOREIGN);
	/* Snapshot taken while VPC's HTAB was installed: the identity comes from the
	 * published live KDP, the kernel SDR1 is unknown, and the return still
	 * classifies as the kernel. */
	NsNkKdpIdentity &f = fresh(NS_NK_KDP_MODE_IDENTITY);
	ns_nk_identity_seed(f, kKdp_256, kVpc, kKdp_256, NS_NK_ID_SRC_SNAPSHOT);
	CHECK(f.kdp == kKdp_256 && f.kernel_sdr1 == 0 && f.foreign_active);
	CHECK(!ns_nk_read_kernel(f).accepts(kVpc));
	CHECK(ns_nk_identity_kdp_for(kVpc) == kKdp_256 && !ns_nk_identity_kernel_context(kVpc));
	CHECK(ns_nk_identity_note_sdr1(f, kSdr1_256, kKdp_256, kRamBase, k256) == NS_NK_SDR1_KERNEL_RETURN);
	CHECK(f.kernel_sdr1 == kSdr1_256 && ns_nk_read_kernel(f).accepts(kSdr1_256));
}

static void test_receipts_and_parse(void)
{
	NsNkKdpIdentity &s = fresh(NS_NK_KDP_MODE_IDENTITY);
	FILE *sink = fopen("/dev/null", "w");
	CHECK(sink != NULL);
	ns_nk_identity_note_sdr1(s, kSdr1_256, kKdp_256, kRamBase, k256);
	unsigned printed = 0;
	for (unsigned i = 1; i <= 40; ++i) {
		const NsNkSdr1Class c = ns_nk_identity_note_sdr1(s, kVpc, kKdp_256, kRamBase, k256);
		printed += ns_nk_identity_receipt(sink, s, c, 0, kSdr1_256, kVpc, kKdp_256, k256, kKdp_256) ? 1u : 0u;
		ns_nk_identity_note_sdr1(s, kSdr1_256, kKdp_256, kRamBase, k256);
	}
	CHECK(s.foreign_writes == 40 && s.kernel_returns == 40);
	CHECK(printed == 10);   /* 1..8, 16, 32 */
	CHECK(!ns_nk_identity_receipt(sink, s, NS_NK_SDR1_KERNEL, 0, 0, kSdr1_256, 0, k256, 0));
	for (unsigned i = 0; i < 40; ++i)
		ns_nk_identity_receipt(sink, s, NS_NK_SDR1_RELOCATED, 0, 0, kSdr1_256, 0, k256, 0);
	CHECK(s.rare_receipts == 32);
	fclose(sink);

	CHECK(ns_nk_kdp_from_sdr1_parse(NULL) == 0);
	CHECK(ns_nk_kdp_from_sdr1_parse("") == 0);
	CHECK(ns_nk_kdp_from_sdr1_parse("0") == 0);
	CHECK(ns_nk_kdp_from_sdr1_parse("1") == 1);
	CHECK(ns_nk_kdp_from_sdr1_parse("yes") == -1);
	CHECK(ns_nk_kdp_from_sdr1_parse("01") == -1);
	CHECK(ns_nk_kdp_derive(0) == 0 && ns_nk_kdp_derive(0x0000ffffu) == 0);
	CHECK(ns_nk_kdp_derive(kSdr1_256) == kKdp_256);
}

int main()
{
	test_vpc_sequence();
	test_relocation_and_follow();
	test_late_reconciliation();
	test_restart_geometries();
	test_snapshot_seed();
	test_receipts_and_parse();
	if (g_fail) {
		fprintf(stderr, "test_nk_kdp_identity: FAIL\n");
		return 1;
	}
	printf("test_nk_kdp_identity: PASS\n");
	return 0;
}
