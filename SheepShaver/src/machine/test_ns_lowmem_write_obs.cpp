/* Unit tests for NS_LOWMEM_WRITE_OBS (ns_lowmem_write_obs.h / .cpp, #1959).
 *
 * WHY THESE EXIST.  The #1959 decision rule reads three things from this observer: whether a
 * write is a HIT (an aliased write into physical `low`), whether it happened BEFORE the
 * guest's first bomb-shaped DSErrCode, and which bytes of a page it covered.  A wrong answer
 * to any of them turns into a wrong SUPPORTED/REFUTED verdict with no boot able to show it.
 * So: the predicate is checked case by case, and then a MUTATION CHECK re-runs the same case
 * table against deliberately broken predicates and requires every mutant to be caught.  A
 * case table that a mutant survives is too weak to certify the real predicate.
 *
 * WHAT THEY DO NOT SHOW.  That the emulator's hook sites fire, or fire for every write of
 * their class.  The boot-log `[LOWMEM-WOBS] AGENT ... witness=LIVE` line owns that.
 */
#include "ns_lowmem_write_obs.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unistd.h>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

/* ---- the predicate case table ---- */
struct Case { int agent; uint32_t ea, pa; int hit; const char *why; };
static const Case k_cases[] = {
	/* pte: logical and physical pages differ, physical in low -> hit */
	{ NS_LMWO_AGENT_PTE, 0x008c50f0u, 0x008c90f0u, 1, "pte aliased (c2 table frame)" },
	/* pte: same page (identity) -> not a hit, even in low */
	{ NS_LMWO_AGENT_PTE, 0x008c90f0u, 0x008c90f8u, 0, "pte identity page" },
	/* pte: physical at/above the NK window -> not a hit */
	{ NS_LMWO_AGENT_PTE, 0x102d5e00u, 0x00eff000u, 0, "pte pa == low_end" },
	{ NS_LMWO_AGENT_PTE, 0x102d5e00u, 0x089a2e00u, 0, "pte pa in ram above low" },
	/* pte: last byte of low, different page -> hit */
	{ NS_LMWO_AGENT_PTE, 0x00000ffcu, 0x00efeffcu, 1, "pte last low page" },
	/* hle behaves like pte */
	{ NS_LMWO_AGENT_HLE_XLATE, 0x10000000u, 0x00001000u, 1, "hle aliased" },
	{ NS_LMWO_AGENT_HLE_XLATE, 0x00001000u, 0x00001004u, 0, "hle identity page" },
	/* vmc behaves like pte: only a remapped write is a hit */
	{ NS_LMWO_AGENT_VM_CONSULT, 0x00805748u, 0x00809748u, 1, "vmc remapped" },
	{ NS_LMWO_AGENT_VM_CONSULT, 0x00805748u, 0x00805748u, 0, "vmc identity (the flat world)" },
	/* dr0 and dma: physical address below low_end is always a hit, same page or not */
	{ NS_LMWO_AGENT_DR0_INTERP, 0x00000af0u, 0x00000af0u, 1, "dr0i identity still a hit" },
	{ NS_LMWO_AGENT_DR0_IJIT, 0x00000000u, 0x00000000u, 1, "dr0j page 0" },
	{ NS_LMWO_AGENT_DMA, 0x00400000u, 0x00400000u, 1, "dma low" },
	{ NS_LMWO_AGENT_DMA, 0x00f00000u, 0x00f00000u, 0, "dma nk window" },
	{ NS_LMWO_AGENT_DR0_INTERP, 0x0fe00000u, 0x0fe00000u, 0, "dr0i htab (ram, above low)" },
	/* unknown agents are never hits */
	{ NS_LMWO_AGENTS, 0x0u, 0x1000u, 0, "agent out of range" },
	{ -1, 0x0u, 0x1000u, 0, "negative agent" },
};

typedef int (*pred_fn)(int, uint32_t, uint32_t);

static int real_pred(int a, uint32_t ea, uint32_t pa) { return ns_lmwo_is_hit(a, ea, pa); }

/* Mutants: each is one plausible slip in the real predicate. */
static int mut_le_end(int a, uint32_t ea, uint32_t pa)      /* > instead of >= at low_end */
{
	if (pa > NS_LMWO_LOW_END) return 0;
	if (a == NS_LMWO_AGENT_PTE || a == NS_LMWO_AGENT_HLE_XLATE || a == NS_LMWO_AGENT_VM_CONSULT) return (pa >> 12) != (ea >> 12);
	return a >= 0 && a < NS_LMWO_AGENTS;
}
static int mut_no_page_test(int a, uint32_t, uint32_t pa)   /* forgot the identity-page test */
{
	return pa < NS_LMWO_LOW_END && a >= 0 && a < NS_LMWO_AGENTS;
}
static int mut_page_test_all(int a, uint32_t ea, uint32_t pa) /* applied the page test to dr0/dma */
{
	return pa < NS_LMWO_LOW_END && a >= 0 && a < NS_LMWO_AGENTS && (pa >> 12) != (ea >> 12);
}
static int mut_byte_compare(int a, uint32_t ea, uint32_t pa) /* compared addresses, not pages */
{
	if (pa >= NS_LMWO_LOW_END) return 0;
	if (a == NS_LMWO_AGENT_PTE || a == NS_LMWO_AGENT_HLE_XLATE || a == NS_LMWO_AGENT_VM_CONSULT) return pa != ea;
	return a >= 0 && a < NS_LMWO_AGENTS;
}
static int mut_ea_bound(int a, uint32_t ea, uint32_t pa)     /* bounded the logical address */
{
	if (ea >= NS_LMWO_LOW_END) return 0;
	if (a == NS_LMWO_AGENT_PTE || a == NS_LMWO_AGENT_HLE_XLATE || a == NS_LMWO_AGENT_VM_CONSULT) return (pa >> 12) != (ea >> 12);
	return a >= 0 && a < NS_LMWO_AGENTS;
}
static int mut_hle_identity(int a, uint32_t ea, uint32_t pa) /* treated hle like dr0 */
{
	if (pa >= NS_LMWO_LOW_END) return 0;
	if (a == NS_LMWO_AGENT_PTE || a == NS_LMWO_AGENT_VM_CONSULT) return (pa >> 12) != (ea >> 12);
	return a >= 0 && a < NS_LMWO_AGENTS;
}
static int mut_vmc_identity(int a, uint32_t ea, uint32_t pa) /* treated vmc like dr0 */
{
	if (pa >= NS_LMWO_LOW_END) return 0;
	if (a == NS_LMWO_AGENT_PTE || a == NS_LMWO_AGENT_HLE_XLATE) return (pa >> 12) != (ea >> 12);
	return a >= 0 && a < NS_LMWO_AGENTS;
}
static int mut_agent_range(int a, uint32_t ea, uint32_t pa)  /* no agent range check */
{
	if (pa >= NS_LMWO_LOW_END) return 0;
	if (a == NS_LMWO_AGENT_PTE || a == NS_LMWO_AGENT_HLE_XLATE || a == NS_LMWO_AGENT_VM_CONSULT) return (pa >> 12) != (ea >> 12);
	return 1;
}

static int table_failures(pred_fn f)
{
	int bad = 0;
	for (size_t i = 0; i < sizeof k_cases / sizeof k_cases[0]; ++i)
		if (!!f(k_cases[i].agent, k_cases[i].ea, k_cases[i].pa) != k_cases[i].hit)
			++bad;
	return bad;
}

static void test_predicate_table(void)
{
	for (size_t i = 0; i < sizeof k_cases / sizeof k_cases[0]; ++i) {
		const int got = ns_lmwo_is_hit(k_cases[i].agent, k_cases[i].ea, k_cases[i].pa);
		if (got != k_cases[i].hit) {
			fprintf(stderr, "FAIL case '%s': got %d want %d\n", k_cases[i].why, got, k_cases[i].hit);
			++failures;
		}
	}
}

static void test_mutation_check(void)
{
	struct { pred_fn f; const char *name; } mutants[] = {
		{ mut_le_end, "pa > low_end" }, { mut_no_page_test, "no page test" },
		{ mut_page_test_all, "page test on dr0/dma" }, { mut_byte_compare, "byte compare" },
		{ mut_ea_bound, "bound on ea" }, { mut_hle_identity, "hle as dr0" },
		{ mut_vmc_identity, "vmc as dr0" },
		{ mut_agent_range, "no agent range" },
	};
	CHECK(table_failures(real_pred) == 0);
	int killed = 0;
	const int n = (int)(sizeof mutants / sizeof mutants[0]);
	for (int i = 0; i < n; ++i) {
		const int bad = table_failures(mutants[i].f);
		if (bad == 0)
			fprintf(stderr, "FAIL mutant SURVIVED: %s\n", mutants[i].name);
		else
			++killed;
	}
	fprintf(stderr, "[mutation] %d/%d mutants killed\n", killed, n);
	CHECK(killed == n);
	/* af0 predicate: exactly 0000 and ffff are not bombs */
	CHECK(!ns_lmwo_af0_is_bomb(0x0000) && !ns_lmwo_af0_is_bomb(0xffff));
	CHECK(ns_lmwo_af0_is_bomb(0x0005) && ns_lmwo_af0_is_bomb(0x0002) && ns_lmwo_af0_is_bomb(0x0001));
}

/* ---- recorder behaviour ---- */
static uint16_t g_fake_af0 = 0xffff;
static uint64_t g_fake_ms = 1000;
static uint16_t fake_af0(void) { return g_fake_af0; }
static uint64_t fake_clock(void) { return g_fake_ms; }

static void test_disarmed_is_inert(void)
{
	ns_lmwo_reset_for_test();
	CHECK(!ns_lmwo_armed());
	CHECK(ns_lmwo_hook_gdm == NULL && ns_lmwo_hook_ppc == NULL && ns_lmwo_hook_jit == NULL &&
	      ns_lmwo_hook_vmgb == NULL && ns_lmwo_hook_vm == NULL);
	ns_lmwo_note(NS_LMWO_AGENT_PTE, 0x008c50f0u, 0x008c90f0u, 4, 0);
	CHECK(ns_lmwo_consulted(NS_LMWO_AGENT_PTE, 0) == 0 && ns_lmwo_hits(NS_LMWO_AGENT_PTE, 0) == 0);
}

static void test_arm_sets_every_hook(void)
{
	ns_lmwo_reset_for_test();
	CHECK(ns_lmwo_arm_explicit(NULL, fake_af0, fake_clock) == 1);
	CHECK(ns_lmwo_hook_gdm == ns_lmwo_note && ns_lmwo_hook_ppc == ns_lmwo_note &&
	      ns_lmwo_hook_jit == ns_lmwo_note && ns_lmwo_hook_vmgb == ns_lmwo_note &&
	      ns_lmwo_hook_vm == ns_lmwo_note);
}

static void test_counts_split_and_bitmap(void)
{
	ns_lmwo_reset_for_test();
	g_fake_af0 = 0xffff; g_fake_ms = 1000;
	ns_lmwo_arm_explicit(NULL, fake_af0, fake_clock);
	/* witness: a non-hit still counts as consulted */
	ns_lmwo_note(NS_LMWO_AGENT_PTE, 0x102d5e00u, 0x089a2e00u, 4, 0x500e4d08u);
	CHECK(ns_lmwo_consulted(NS_LMWO_AGENT_PTE, 0) == 1 && ns_lmwo_hits(NS_LMWO_AGENT_PTE, 0) == 0);
	/* pre-bomb hit: 8 bytes at 0x008c90f0 */
	g_fake_ms = 1500;
	ns_lmwo_note(NS_LMWO_AGENT_PTE, 0x008c50f0u, 0x008c90f0u, 8, 0x3f94af70u);
	CHECK(ns_lmwo_hits(NS_LMWO_AGENT_PTE, 1) == 1);
	CHECK(ns_lmwo_page_hits(0x008c9u, NS_LMWO_AGENT_PTE) == 1);
	CHECK(ns_lmwo_byte_written_pre_bomb(0x008c90f0u) && ns_lmwo_byte_written_pre_bomb(0x008c90f7u));
	CHECK(!ns_lmwo_byte_written_pre_bomb(0x008c90efu) && !ns_lmwo_byte_written_pre_bomb(0x008c90f8u));
	/* the bomb latches on a transient value and stays latched after it returns to 0000 */
	g_fake_af0 = 0x0005; g_fake_ms = 2000;
	ns_lmwo_note(NS_LMWO_AGENT_DR0_INTERP, 0x00000af0u, 0x00000af0u, 2, 0x50004a0eu);
	uint16_t v = 0; uint64_t t = 0;
	CHECK(ns_lmwo_bomb_latched(&v, &t) == 1 && v == 0x0005 && t == 1000);
	CHECK(ns_lmwo_hits(NS_LMWO_AGENT_DR0_INTERP, 0) == 1 && ns_lmwo_hits(NS_LMWO_AGENT_DR0_INTERP, 1) == 0);
	CHECK(!ns_lmwo_byte_written_pre_bomb(0x00000af0u));   /* post-bomb hit leaves no pre bit */
	g_fake_af0 = 0x0000;
	ns_lmwo_note(NS_LMWO_AGENT_DMA, 0x00400000u, 0x00400000u, 512, 0);
	CHECK(ns_lmwo_bomb_latched(&v, NULL) == 1 && v == 0x0005);
	CHECK(ns_lmwo_consulted(NS_LMWO_AGENT_DMA, 1) == 0 && ns_lmwo_consulted(NS_LMWO_AGENT_DMA, 0) == 1);
	/* a span running past low_end marks only the low bytes and does not index past the table */
	ns_lmwo_note(NS_LMWO_AGENT_DMA, 0x00efeff0u, 0x00efeff0u, 0x100, 0);
	CHECK(ns_lmwo_page_hits(NS_LMWO_PAGES - 1, NS_LMWO_AGENT_DMA) == 1);
	/* out-of-range agent is ignored entirely */
	ns_lmwo_note(NS_LMWO_AGENTS, 0, 0x1000, 4, 0);
	CHECK(ns_lmwo_consulted(NS_LMWO_AGENTS, 0) == 0);
}

static void test_no_reader_means_no_split(void)
{
	ns_lmwo_reset_for_test();
	ns_lmwo_arm_explicit(NULL, NULL, fake_clock);
	ns_lmwo_note(NS_LMWO_AGENT_PTE, 0x008c50f0u, 0x008c90f0u, 4, 0);
	CHECK(ns_lmwo_bomb_latched(NULL, NULL) == 0);
	CHECK(ns_lmwo_hits(NS_LMWO_AGENT_PTE, 1) == 1);
}

static std::string slurp(const char *path)
{
	std::string s;
	FILE *f = fopen(path, "r");
	if (!f) return s;
	char buf[4096];
	size_t n;
	while ((n = fread(buf, 1, sizeof buf, f)) > 0) s.append(buf, n);
	fclose(f);
	return s;
}

static void test_report_file(void)
{
	char path[] = "/tmp/test_ns_lmwo_XXXXXX";
	const int fd = mkstemp(path);
	CHECK(fd >= 0);
	if (fd < 0) return;
	close(fd);
	ns_lmwo_reset_for_test();
	g_fake_af0 = 0xffff; g_fake_ms = 10;
	ns_lmwo_arm_explicit(path, fake_af0, fake_clock);
	ns_lmwo_note(NS_LMWO_AGENT_PTE, 0x008c50f0u, 0x008c90f0u, 8, 0x3f94af70u);
	ns_lmwo_note(NS_LMWO_AGENT_PTE, 0x008c50f8u, 0x008c90f8u, 4, 0x3f94af74u);
	g_fake_af0 = 0x0005;
	ns_lmwo_note(NS_LMWO_AGENT_DR0_IJIT, 0x0u, 0x0u, 4, 0);
	ns_lmwo_report();
	const std::string s = slurp(path);
	CHECK(s.find("bomb LATCHED 0005") != std::string::npos);
	CHECK(s.find("PAGE 008c9000 pte=2 dr0i=0 dr0j=0 dma=0 hle=0 vmc=0 pre=2 pre_bytes=[0f0-0fb]") != std::string::npos);
	CHECK(s.find("PAGE 00000000 pte=0 dr0i=0 dr0j=1 dma=0 hle=0 vmc=0 pre=0 pre_bytes=[]") != std::string::npos);
	CHECK(s.find("agent=pte t_ms=0 ea=008c50f0 pa=008c90f0 w=8 pc=3f94af70 af0=ffff") != std::string::npos);
	unlink(path);
}

/* Range controls exercise the real arming parser and recorder, not just a copied
 * predicate. No getenv is used by the recorder after the one-time arm. */
static void test_configured_range(void)
{
	const char *invalid[] = { "", "0", "eff000 ", " eff000", "+eff000", "-eff000",
		"0x", "eff00g", "efefff", "1000001", "ffffffff", "100000000", "0x10000000000000000" };
	setenv("NS_LOWMEM_WRITE_OBS", "1", 1);
	for (const char *end : invalid) {
		ns_lmwo_reset_for_test();
		setenv("NS_LOWMEM_WRITE_OBS_END", end, 1);
		CHECK(ns_lmwo_arm_from_env(fake_af0) == 0);
		CHECK(!ns_lmwo_armed() && ns_lmwo_hook_gdm == NULL && ns_lmwo_hook_vm == NULL);
		ns_lmwo_note(NS_LMWO_AGENT_DMA, 0, 0, 4, 0);
		CHECK(ns_lmwo_consulted(NS_LMWO_AGENT_DMA, 0) == 0);
		/* A failed parse is latched too: changing the environment cannot retry it. */
		setenv("NS_LOWMEM_WRITE_OBS_END", "01000000", 1);
		CHECK(ns_lmwo_arm_from_env(fake_af0) == 0);
	}
	const char *valid[] = { "eff000", "00EFF001", "0x00f40000", "0X01000000" };
	const uint32_t ends[] = { NS_LMWO_LOW_END, NS_LMWO_LOW_END + 1, 0x00f40000, NS_LMWO_MAX_END };
	g_fake_af0 = 0xffff;
	for (unsigned i = 0; i < sizeof ends / sizeof ends[0]; ++i) {
		ns_lmwo_reset_for_test();
		setenv("NS_LOWMEM_WRITE_OBS_END", valid[i], 1);
		CHECK(ns_lmwo_arm_from_env(fake_af0) == 1);
		setenv("NS_LOWMEM_WRITE_OBS_END", "eff000", 1);
		CHECK(ns_lmwo_arm_from_env(fake_af0) == 1); // already armed: no reparse
		const uint32_t end = ends[i];
		/* Last byte, enormous cross-end width: addition must not wrap and the
		 * bitmap must clip. Counts intentionally belong to the starting page. */
		ns_lmwo_note(NS_LMWO_AGENT_DMA, end - 1, end - 1, UINT32_MAX, 0);
		CHECK(ns_lmwo_hits(NS_LMWO_AGENT_DMA, 1) == 1);
		CHECK(ns_lmwo_page_hits((end - 1) >> 12, NS_LMWO_AGENT_DMA) == 1);
		CHECK(ns_lmwo_byte_written_pre_bomb(end - 1));
		CHECK(!ns_lmwo_byte_written_pre_bomb(end));
		CHECK(!ns_lmwo_byte_written_pre_bomb(UINT32_MAX));
		ns_lmwo_note(NS_LMWO_AGENT_DMA, end, end, 1, 0);
		ns_lmwo_note(NS_LMWO_AGENT_DMA, UINT32_MAX, UINT32_MAX, 2, 0);
		CHECK(ns_lmwo_hits(NS_LMWO_AGENT_DMA, 0) == 1);
		CHECK(ns_lmwo_consulted(NS_LMWO_AGENT_DMA, 0) == 3);
		/* Aliased PTE is covered, identity PTE remains excluded in NK too. */
		ns_lmwo_note(NS_LMWO_AGENT_PTE, 0x10000000, end - 1, 0, 0);
		ns_lmwo_note(NS_LMWO_AGENT_PTE, end - 1, end - 1, 4, 0);
		CHECK(ns_lmwo_hits(NS_LMWO_AGENT_PTE, 0) == 1);
		CHECK(ns_lmwo_page_hits(NS_LMWO_MAX_PAGES, NS_LMWO_AGENT_DMA) == 0);
	}
	/* Unset uses exactly the old boundary. END alone cannot arm the observer. */
	ns_lmwo_reset_for_test();
	unsetenv("NS_LOWMEM_WRITE_OBS_END");
	CHECK(ns_lmwo_arm_from_env(fake_af0) == 1);
	ns_lmwo_note(NS_LMWO_AGENT_DMA, NS_LMWO_LOW_END, NS_LMWO_LOW_END, 4, 0);
	CHECK(ns_lmwo_hits(NS_LMWO_AGENT_DMA, 0) == 0);
	ns_lmwo_reset_for_test();
	setenv("NS_LOWMEM_WRITE_OBS", "0", 1);
	setenv("NS_LOWMEM_WRITE_OBS_END", "bad", 1);
	CHECK(ns_lmwo_arm_from_env(fake_af0) == 0);
	unsetenv("NS_LOWMEM_WRITE_OBS");
	unsetenv("NS_LOWMEM_WRITE_OBS_END");
}

static void test_extended_report(void)
{
	char path[] = "/tmp/test_ns_lmwo_range_XXXXXX";
	int fd = mkstemp(path);
	CHECK(fd >= 0);
	if (fd < 0) return;
	close(fd);
	ns_lmwo_reset_for_test();
	g_fake_af0 = 0xffff;
	setenv("NS_LOWMEM_WRITE_OBS", path, 1);
	setenv("NS_LOWMEM_WRITE_OBS_END", "eff001", 1);
	CHECK(ns_lmwo_arm_from_env(fake_af0));
	ns_lmwo_note(NS_LMWO_AGENT_DMA, 0x00eff000, 0x00eff000, 32, 0);
	ns_lmwo_report();
	std::string s = slurp(path);
	CHECK(s.find("range end=00eff001 pages=3840 cap=01000000") != std::string::npos);
	CHECK(s.find("PAGE 00eff000 pte=0 dr0i=0 dr0j=0 dma=1 hle=0 vmc=0 pre=1 pre_bytes=[000-000]") != std::string::npos);
	unlink(path);
	unsetenv("NS_LOWMEM_WRITE_OBS");
	unsetenv("NS_LOWMEM_WRITE_OBS_END");
}

int main(void)
{
	test_predicate_table();
	test_mutation_check();
	test_disarmed_is_inert();
	test_arm_sets_every_hook();
	test_counts_split_and_bitmap();
	test_no_reader_means_no_split();
	test_report_file();
	test_configured_range();
	test_extended_report();
	if (failures) {
		fprintf(stderr, "test_ns_lowmem_write_obs: %d FAILURE(S)\n", failures);
		return 1;
	}
	printf("test_ns_lowmem_write_obs: all passed\n");
	return 0;
}
