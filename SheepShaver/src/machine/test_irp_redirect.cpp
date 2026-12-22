/* Unit tests for WP3-K Stage 8 (#2927/#2871) 4 KiB XLATE IRP aperture redirect
 * and its opt-in NS_WP3=...,irp-one-page selector. */
#undef NDEBUG
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "edp_redirect.h"
#include "ns_irp_redirect.h"
#include "ns_wp3.h"

static void test_live_pa_validation(void)
{
	/* Valid live_irp PAs across 128 MiB, 256 MiB, and 512 MiB Coherent layouts. */
	assert(ns_irp_redirect_live_pa_valid(0x07ef4000u, 0x00000000u, 0x08000000u));
	assert(ns_irp_redirect_live_pa_valid(0x0fdf4000u, 0x00000000u, 0x10000000u));
	assert(ns_irp_redirect_live_pa_valid(0x1fbf4000u, 0x00000000u, 0x20000000u));

	/* Last valid 4 KiB page inside RAM succeeds; one page past fails. */
	assert(ns_irp_redirect_live_pa_valid(0x0ffff000u, 0x00000000u, 0x10000000u));
	assert(!ns_irp_redirect_live_pa_valid(0x10000000u, 0x00000000u, 0x10000000u));

	/* Non-zero ram_base bounds checked cleanly. */
	assert(ns_irp_redirect_live_pa_valid(0x20001000u, 0x20000000u, 0x08000000u));
	assert(!ns_irp_redirect_live_pa_valid(0x1ffff000u, 0x20000000u, 0x08000000u));

	/* Zero, unaligned, forge-self, under-sized RAM, and 32-bit wrap rejected. */
	assert(!ns_irp_redirect_live_pa_valid(0x00000000u, 0x00000000u, 0x10000000u));
	assert(!ns_irp_redirect_live_pa_valid(0x0fdf4004u, 0x00000000u, 0x10000000u));
	assert(!ns_irp_redirect_live_pa_valid(0x0fdf4800u, 0x00000000u, 0x10000000u));
	assert(!ns_irp_redirect_live_pa_valid(0x68ff4000u, 0x68000000u, 0x02000000u));
	assert(!ns_irp_redirect_live_pa_valid(0x00001000u, 0x00000000u, 0x00000800u));
	assert(!ns_irp_redirect_live_pa_valid(0xfffff000u, 0x00000000u, 0x10000000u));
}

static void test_mapping_and_edges(void)
{
	const uint32_t live_irp = 0x0fdf4000u;
	uint32_t pa = 0xdeadbeefu;

	/* Inactive (live_irp == 0) and unaligned live_irp always reject. */
	assert(!ns_irp_redirect_map(0u, 0x68ff4000u, 4u, &pa));
	assert(!ns_irp_redirect_map(0u, 0x68ff4f70u, 4u, &pa));
	assert(!ns_irp_redirect_map(0x0fdf4004u, 0x68ff4f70u, 4u, &pa));

	/* Key ROM/Hnfo/IRP offsets map exactly to live_irp + off. */
	assert(ns_irp_redirect_map(live_irp, 0x68ff4000u, 4u, &pa) && pa == 0x0fdf4000u);
	assert(ns_irp_redirect_map(live_irp, 0x68ff4dc0u, 4u, &pa) && pa == 0x0fdf4dc0u); /* SystemInfo */
	assert(ns_irp_redirect_map(live_irp, 0x68ff4f00u, 4u, &pa) && pa == 0x0fdf4f00u); /* Hnfo base */
	assert(ns_irp_redirect_map(live_irp, 0x68ff4f04u, 4u, &pa) && pa == 0x0fdf4f04u); /* DeviceTreeBase */
	assert(ns_irp_redirect_map(live_irp, 0x68ff4f08u, 4u, &pa) && pa == 0x0fdf4f08u); /* UIT */
	assert(ns_irp_redirect_map(live_irp, 0x68ff4f10u, 4u, &pa) && pa == 0x0fdf4f10u); /* lookup */
	assert(ns_irp_redirect_map(live_irp, 0x68ff4f14u, 4u, &pa) && pa == 0x0fdf4f14u); /* mask */
	assert(ns_irp_redirect_map(live_irp, 0x68ff4f18u, 4u, &pa) && pa == 0x0fdf4f18u); /* OpenPICBase */
	assert(ns_irp_redirect_map(live_irp, 0x68ff4f28u, 4u, &pa) && pa == 0x0fdf4f28u); /* PendingInts */
	assert(ns_irp_redirect_map(live_irp, 0x68ff4f3cu, 4u, &pa) && pa == 0x0fdf4f3cu); /* PRAM */
	assert(ns_irp_redirect_map(live_irp, 0x68ff4f70u, 4u, &pa) && pa == 0x0fdf4f70u); /* 'Hnfo' */
	assert(ns_irp_redirect_map(live_irp, 0x68ff4f80u, 4u, &pa) && pa == 0x0fdf4f80u); /* VIAIntVect */
	assert(ns_irp_redirect_map(live_irp, 0x68ff4ffcu, 4u, &pa) && pa == 0x0fdf4ffcu);
	assert(ns_irp_redirect_map(live_irp, 0x68ff4fffu, 1u, &pa) && pa == 0x0fdf4fffu);
	assert(ns_irp_redirect_map(live_irp, 0x68ff4f70u, 4u, NULL));

	/* Bare pointer (width == 0) maps start byte inside the page only. */
	assert(ns_irp_redirect_map(live_irp, 0x68ff4000u, 0u, &pa) && pa == 0x0fdf4000u);
	assert(ns_irp_redirect_map(live_irp, 0x68ff4fffu, 0u, &pa) && pa == 0x0fdf4fffu);
	assert(!ns_irp_redirect_map(live_irp, 0x68ff3fffu, 0u, &pa));
	assert(!ns_irp_redirect_map(live_irp, 0x68ff5000u, 0u, &pa));

	/* Upper-edge straddlers rejected by map AND flagged by crosses_edge. */
	assert(!ns_irp_redirect_map(live_irp, 0x68ff4fffu, 2u, &pa));
	assert(ns_irp_redirect_crosses_edge(0x68ff4fffu, 2u));
	assert(!ns_irp_redirect_map(live_irp, 0x68ff4ffeu, 4u, &pa));
	assert(ns_irp_redirect_crosses_edge(0x68ff4ffeu, 4u));
	assert(!ns_irp_redirect_map(live_irp, 0x68ff4ff8u, 16u, &pa));
	assert(ns_irp_redirect_crosses_edge(0x68ff4ff8u, 16u));

	/* Lower-edge straddlers rejected by map AND flagged by crosses_edge. */
	assert(!ns_irp_redirect_map(live_irp, 0x68ff3fffu, 2u, &pa));
	assert(ns_irp_redirect_crosses_edge(0x68ff3fffu, 2u));
	assert(!ns_irp_redirect_map(live_irp, 0x68ff3ffeu, 4u, &pa));
	assert(ns_irp_redirect_crosses_edge(0x68ff3ffeu, 4u));
	assert(!ns_irp_redirect_map(live_irp, 0x68ff3ff8u, 16u, &pa));
	assert(ns_irp_redirect_crosses_edge(0x68ff3ff8u, 16u));

	/* Non-straddling accesses at edges do not trigger crosses_edge. */
	assert(!ns_irp_redirect_crosses_edge(0x68ff3ffcu, 4u));
	assert(!ns_irp_redirect_crosses_edge(0x68ff3fffu, 1u));
	assert(!ns_irp_redirect_crosses_edge(0x68ff4000u, 4u));
	assert(!ns_irp_redirect_crosses_edge(0x68ff4ffcu, 4u));
	assert(!ns_irp_redirect_crosses_edge(0x68ff4fffu, 1u));
	assert(!ns_irp_redirect_crosses_edge(0x68ff5000u, 4u));

	/* Neighbouring pages (KDP InfoRecord alias, formerly K2 collateral
	 * [0x68ff5000,0x68ff8000), KDP, EDP, and 32-bit wrap) untouched. */
	assert(!ns_irp_redirect_map(live_irp, 0x68ff2000u, 4u, &pa));
	assert(!ns_irp_redirect_map(live_irp, 0x68ff3ffcu, 4u, &pa));
	assert(!ns_irp_redirect_map(live_irp, 0x68ff5000u, 4u, &pa));
	assert(!ns_irp_redirect_map(live_irp, 0x68ff6080u, 4u, &pa));
	assert(!ns_irp_redirect_map(live_irp, 0x68ff7ffcu, 4u, &pa));
	assert(!ns_irp_redirect_map(live_irp, 0x68ffe000u, 4u, &pa));
	assert(!ns_irp_redirect_map(live_irp, 0x68fff000u, 4u, &pa));
	assert(!ns_irp_redirect_map(live_irp, 0xfffffffcu, 8u, &pa));
	assert(!ns_irp_redirect_crosses_edge(0xfffffffcu, 8u));
}

static void test_ram_matrix_geometry(void)
{
	/* Verify 128/256/512 MiB Coherent layouts match live_irp = live_kdp - 0xa000
	 * and stay disjoint from [0, 0x40000000) VM logical space. */
	const struct {
		uint32_t ram_size;
		uint32_t live_irp;
	} cases[] = {
		{ 0x08000000u, 0x07ef4000u },
		{ 0x10000000u, 0x0fdf4000u },
		{ 0x20000000u, 0x1fbf4000u },
	};
	assert(NS_IRP_REDIRECT_FORGE_BASE >= 0x40000000u);
	for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
		assert(ns_irp_redirect_live_pa_valid(cases[i].live_irp, 0u, cases[i].ram_size));
		uint32_t pa = 0;
		assert(ns_irp_redirect_map(cases[i].live_irp, 0x68ff4f28u, 4u, &pa));
		assert(pa == cases[i].live_irp + 0xf28u && pa + 4u <= cases[i].ram_size);
		assert(ns_irp_redirect_map(cases[i].live_irp, 0x68ff4f70u, 4u, &pa));
		assert(pa == cases[i].live_irp + 0xf70u && pa + 4u <= cases[i].ram_size);
	}
}

static void test_global_linkage_and_reset(void)
{
	assert(ns_irp_redirect_live_irp == 0u);
	ns_irp_redirect_live_irp = 0x0fdf4000u;
	assert(ns_irp_redirect_live_irp == 0x0fdf4000u);
	ns_edp_redirect_reset_for_test();
	assert(ns_irp_redirect_live_irp == 0u);
}

static void init_wp3_capture(const char *env_val, bool redirect_armed,
                             bool expect_ok, char *buf, size_t buf_sz)
{
	ns_wp3_state() = {};
	if (env_val)
		setenv("NS_WP3", env_val, 1);
	else
		unsetenv("NS_WP3");
	FILE *f = tmpfile();
	assert(f != NULL);
	const bool ok = ns_wp3_init_from_env(redirect_armed, f);
	assert(ok == expect_ok);
	rewind(f);
	const size_t n = fread(buf, 1, buf_sz - 1, f);
	buf[n] = '\0';
	fclose(f);
}

static void test_wp3_stage8_selector(void)
{
	char out[512];

	/* Default (unset): Stage 8 irp-one-page stays OFF in ns_wp3_irp_one_page(),
	 * while #2041 graduation enables ns_wp3_irp_one_page_effective(true) on
	 * Coherent Memory and keeps Routed/non-XLATE (false) off. */
	init_wp3_capture(NULL, false, true, out, sizeof(out));
	assert(!ns_wp3_irp_one_page());
	assert(ns_wp3_irp_one_page_effective(true));
	assert(!ns_wp3_irp_one_page_effective(false));
	assert(strcmp(out, "[WP3] stages=no-dec-ipl-copy,line,apply,trap-latch,rfi-latch default_on=1\n") == 0);

	/* Explicit NS_WP3 list without irp-one-page serves as A/B rollback. */
	init_wp3_capture("no-dec-ipl-copy,line,apply,trap-latch,rfi-latch", false, true, out, sizeof(out));
	assert(!ns_wp3_irp_one_page());
	assert(!ns_wp3_irp_one_page_effective(true));
	assert(!ns_wp3_irp_one_page_effective(false));

	/* Explicit irp-one-page alone (line and apply are permanent). */
	init_wp3_capture("irp-one-page", false, true, out, sizeof(out));
	assert(ns_wp3_irp_one_page() && !ns_wp3_edp_one_page() && !ns_wp3_rfi_latch());
	assert(ns_wp3_irp_one_page_effective(true));
	assert(!ns_wp3_irp_one_page_effective(false));
	assert(strcmp(out, "[WP3] stages=line,apply,irp-one-page default_on=1\n") == 0);

	/* VM-off Coherent stack: default stages + rfi-latch + irp-one-page. */
	init_wp3_capture("no-dec-ipl-copy,line,apply,trap-latch,rfi-latch,irp-one-page",
	                 false, true, out, sizeof(out));
	assert(ns_wp3_irp_one_page() && ns_wp3_rfi_latch() && !ns_wp3_edp_one_page());
	assert(strcmp(out, "[WP3] stages=no-dec-ipl-copy,line,apply,trap-latch,rfi-latch,irp-one-page default_on=1\n") == 0);

	/* VM-on Coherent stack: explicit edp-one-page + irp-one-page. */
	init_wp3_capture("irp-one-page,edp-one-page,trap-latch,apply,line,no-dec-ipl-copy",
	                 false, true, out, sizeof(out));
	assert(ns_wp3_irp_one_page() && ns_wp3_edp_one_page() && !ns_wp3_rfi_latch());
	assert(strcmp(out, "[WP3] stages=no-dec-ipl-copy,line,apply,trap-latch,edp-one-page,irp-one-page default_on=1\n") == 0);

	/* #3398: edp-one-page composes cleanly with rfi-latch and irp-one-page,
	 * while still refusing legacy NS_M18_EDP_REDIRECT=1. */
	init_wp3_capture("no-dec-ipl-copy,line,apply,trap-latch,rfi-latch,edp-one-page,irp-one-page",
	                 false, true, out, sizeof(out));
	assert(ns_wp3_irp_one_page() && ns_wp3_edp_one_page() && ns_wp3_rfi_latch());
	assert(strcmp(out, "[WP3] stages=no-dec-ipl-copy,line,apply,trap-latch,rfi-latch,edp-one-page,irp-one-page default_on=1\n") == 0);
	init_wp3_capture("line,apply,trap-latch,rfi-latch,edp-one-page", true, false, out, sizeof(out));
	assert(strstr(out, "[WP3] REFUSED: edp-one-page with legacy redirect") != NULL);

	/* Auto-arming Stage 6 under Coherent VM-on preserves irp-one-page and rfi-latch. */
	init_wp3_capture("no-dec-ipl-copy,line,apply,trap-latch,rfi-latch,irp-one-page",
	                 false, true, out, sizeof(out));
	FILE *f = tmpfile();
	assert(f != NULL);
	assert(ns_wp3_auto_arm_edp_one_page(false, f));
	fclose(f);
	assert(ns_wp3_edp_one_page() && ns_wp3_irp_one_page() && ns_wp3_rfi_latch());

	/* Duplicate and misspelled tokens refuse cleanly. */
	init_wp3_capture("irp-one-page,irp-one-page", false, false, out, sizeof(out));
	assert(strstr(out, "[WP3] REFUSED") != NULL);
	init_wp3_capture("irp-one-pag", false, false, out, sizeof(out));
	assert(strstr(out, "[WP3] REFUSED") != NULL);
	init_wp3_capture("irp_one_page", false, false, out, sizeof(out));
	assert(strstr(out, "[WP3] REFUSED") != NULL);

	unsetenv("NS_WP3");
	ns_wp3_state() = {};
}

static void test_reader_witness_stats_and_report(void)
{
	ns_edp_redirect_reset_for_test();

	/* Default-OFF (generation == 0): report is completely silent. */
	FILE *f = tmpfile();
	assert(f != NULL);
	assert(ns_irp_redirect_report(f) == 0u);
	assert(ftell(f) == 0);
	fclose(f);

	/* Generation 1 arm + JIT/interp/host hits + straddles. */
	ns_irp_redirect_live_irp = 0x0fdf4000u;
	ns_irp_redirect_note_arm(0x0fdf4000u);
	assert(ns_irp_redirect_stats.generation == 1u);
	assert(ns_irp_redirect_stats.last_live_irp == 0x0fdf4000u);

	ns_irp_redirect_note_jit_fill(0x68001234u, 0x500049c2u, 0x68ff4f28u, 0x0fdf4f28u, 4u, 0);
	ns_irp_redirect_note_jit_fill(0x68001240u, 0x500049c6u, 0x68ff4f70u, 0x0fdf4f70u, 4u, 0);
	ns_irp_redirect_note_jit_fill(0x68001250u, 0x500049d0u, 0x68ff4f28u, 0x0fdf4f28u, 4u, 1);
	ns_irp_redirect_stats.jit_straddle++;
	ns_irp_redirect_note_interp_hit(0x68002000u, 0x68ff4f14u, 0x0fdf4f14u, 4u);
	ns_irp_redirect_note_interp_hit(0x68002004u, 0x68ff4f18u, 0x0fdf4f18u, 4u);
	ns_irp_redirect_stats.interp_straddle++;
	ns_irp_redirect_note_host_hit(0x68ff4f70u, 0x0fdf4f70u, 4u);
	ns_irp_redirect_note_host_hit(0x68ff4f28u, 0x0fdf4f28u, 4u);
	ns_irp_redirect_stats.host_straddle++;

	assert(ns_irp_redirect_stats.jit_fill[0] == 2u);
	assert(ns_irp_redirect_stats.jit_fill[1] == 1u);
	assert(ns_irp_redirect_stats.jit_reported[0] == 1u);
	assert(ns_irp_redirect_stats.jit_reported[1] == 1u);
	assert(ns_irp_redirect_stats.interp_hits == 2u);
	assert(ns_irp_redirect_stats.interp_reported == 1u);
	assert(ns_irp_redirect_stats.host_hits == 2u);
	assert(ns_irp_redirect_stats.host_reported == 1u);

	char out[512];
	f = tmpfile();
	assert(f != NULL);
	assert(ns_irp_redirect_report(f) == 1u);
	rewind(f);
	size_t n = fread(out, 1, sizeof(out) - 1, f);
	out[n] = '\0';
	fclose(f);
	assert(strcmp(out,
	              "[WP3-IRP] SUMMARY gens=1 live_irp=0fdf4000 active=1 "
	              "jit_fill_r=2 jit_fill_w=1 jit_straddle=1 "
	              "interp_hits=2 interp_straddle=1 "
	              "host_hits=2 host_straddle=1\n") == 0);

	/* Same-PID Restart: reset + Gen 2 arm clears per-generation receipt latches
	 * while preserving cumulative counters. */
	ns_irp_redirect_live_irp = 0u;
	ns_irp_redirect_note_reset();
	ns_irp_redirect_live_irp = 0x07ef4000u;
	ns_irp_redirect_note_arm(0x07ef4000u);
	assert(ns_irp_redirect_stats.generation == 2u);
	assert(ns_irp_redirect_stats.last_live_irp == 0x07ef4000u);
	assert(ns_irp_redirect_stats.jit_reported[0] == 0u);
	assert(ns_irp_redirect_stats.jit_reported[1] == 0u);
	assert(ns_irp_redirect_stats.interp_reported == 0u);
	assert(ns_irp_redirect_stats.host_reported == 0u);

	ns_edp_redirect_reset_for_test();
	assert(ns_irp_redirect_stats.generation == 0u);
	assert(ns_irp_redirect_stats.jit_fill[0] == 0u);
}

int main(void)
{
	test_live_pa_validation();
	test_mapping_and_edges();
	test_ram_matrix_geometry();
	test_global_linkage_and_reset();
	test_wp3_stage8_selector();
	test_reader_witness_stats_and_report();
	puts("test_irp_redirect: PASS");
	return 0;
}
