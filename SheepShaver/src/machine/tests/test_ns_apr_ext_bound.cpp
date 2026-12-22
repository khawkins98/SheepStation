/* Unit tests for the #1653 extension-bound re-validation decision (ns_apr_ext_bound.h).
 *
 * WHY THESE EXIST.  PR #1658 shipped the re-validation with a 65,536-consult cadence against a
 * run that made ~10,360 consults, so `relatched=0 relatch_refused=0` was true by construction on
 * every boot to date and the path had NEVER executed.  These tests execute all four outcomes
 * offline, so the rule is measured rather than merely written down.  They say nothing about the
 * cadence, about the guest field being read correctly, or about any address being mapped - see
 * the header's "WHAT THIS DOES NOT ESTABLISH".
 *
 * The numbers are the measured #1653 arm: RAM end 0x10000000 (256 MiB), ROM base 0x50000000,
 * configured bound 0x00010900 pages = 0x10900000, logical bound 0x0003fef9 pages = 0x3fef9000.
 */
#include "ns_apr_ext_bound.h"

#include <cstdio>
#include <cstring>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

static const uint32_t kRamEnd = 0x10000000u;   /* RAMBase 0 + 256 MiB */
static const uint32_t kRomBase = 0x50000000u;
static const uint32_t kConfiguredPages = 0x00010900u;  /* VMGlobals+0x00 on the measured arm */
static const uint32_t kLogicalPages = 0x0003fef9u;     /* VMGlobals+0x17c on the measured arm */

static struct ns_apr_ext_decision decide(uint32_t latched, uint32_t observed)
{
	return ns_apr_ext_decide(latched, observed, kRamEnd, kRomBase);
}

/* The common case: the source still reads what the latch came from. */
static void test_unchanged(void)
{
	CHECK(decide(kLogicalPages, kLogicalPages).action == NS_APR_EXT_UNCHANGED);
	CHECK(decide(kLogicalPages, kLogicalPages).new_end == 0);
	CHECK(decide(kConfiguredPages, kConfiguredPages).action == NS_APR_EXT_UNCHANGED);
	/* Zero is not special-cased: a latch of 0 is never live, so 0 -> 0 is simply unchanged. */
	CHECK(decide(0, 0).action == NS_APR_EXT_UNCHANGED);
}

/* Grow, in range: the whole point of re-validating. */
static void test_relatch(void)
{
	struct ns_apr_ext_decision d = decide(kLogicalPages, kLogicalPages + 1);
	CHECK(d.action == NS_APR_EXT_RELATCH);
	CHECK(d.new_end == 0x3fefa000u);

	/* The measured configured -> logical move, i.e. what a run that latched the old bound early
	 * and re-validated later would decide. */
	d = decide(kConfiguredPages, kLogicalPages);
	CHECK(d.action == NS_APR_EXT_RELATCH);
	CHECK(d.new_end == 0x3fef9000u);

	/* Boundary: the largest end the range test still accepts is exactly rom_base. */
	d = decide(kLogicalPages, kRomBase >> 12);
	CHECK(d.action == NS_APR_EXT_RELATCH);
	CHECK(d.new_end == kRomBase);

	/* Boundary: the smallest accepted end is one page past RAM end. */
	d = decide(1u, (kRamEnd >> 12) + 1u);
	CHECK(d.action == NS_APR_EXT_RELATCH);
	CHECK(d.new_end == kRamEnd + 0x1000u);
}

/* Grow-only.  A shrink is recorded and refused so that one address cannot change route mid-run. */
static void test_refuse_shrink(void)
{
	struct ns_apr_ext_decision d = decide(kLogicalPages, kLogicalPages - 1);
	CHECK(d.action == NS_APR_EXT_REFUSE_SHRINK);
	CHECK(d.new_end == 0);
	/* A shrink all the way back to the configured bound is still a shrink, even though that
	 * value is the default arm's perfectly legitimate bound. */
	CHECK(decide(kLogicalPages, kConfiguredPages).action == NS_APR_EXT_REFUSE_SHRINK);
	/* A source that reads 0 (field cleared / not yet written) is a shrink, not an unlatch. */
	CHECK(decide(kLogicalPages, 0).action == NS_APR_EXT_REFUSE_SHRINK);
}

/* Fail closed on a grow whose end leaves the (RAM end, ROM base] window. */
static void test_refuse_range(void)
{
	/* Exactly RAM end: bigger than the latch, but leaves no extension at all. */
	CHECK(decide(1u, kRamEnd >> 12).action == NS_APR_EXT_REFUSE_RANGE);
	/* One page past ROM base. */
	CHECK(decide(kLogicalPages, (kRomBase >> 12) + 1u).action == NS_APR_EXT_REFUSE_RANGE);
	/* Far above ROM: the NK's VMMaxVirtualPages ceiling (KDP+0x6b4 = 0x0005fffe on the measured
	 * arm) is NOT a legal extension end, and must be refused if it is ever read by mistake. */
	CHECK(decide(kLogicalPages, 0x0005fffeu).action == NS_APR_EXT_REFUSE_RANGE);
	/* A refused decision never carries an end. */
	CHECK(decide(kLogicalPages, 0x0005fffeu).new_end == 0);
}

/* The 64-bit shift is load-bearing.  0x00100000 pages << 12 is 0x1_00000000, which truncates to
 * 0 in 32 bits and would sail through a naive `end > ram_size` test as a tiny extension. */
static void test_no_32bit_wrap(void)
{
	CHECK(decide(kLogicalPages, 0x00100000u).action == NS_APR_EXT_REFUSE_RANGE);
	/* 0x00100001 << 12 truncates to 0x1000, which is inside RAM: also refused. */
	CHECK(decide(kLogicalPages, 0x00100001u).action == NS_APR_EXT_REFUSE_RANGE);
	CHECK(decide(kLogicalPages, 0xffffffffu).action == NS_APR_EXT_REFUSE_RANGE);
}

/* The rule is a function of its four arguments only - no hidden dependence on the measured arm's
 * geometry.  A 128 MiB guest decides the same way about its own numbers. */
static void test_other_geometry(void)
{
	const uint32_t ram = 0x08000000u, rom = 0x50000000u;
	struct ns_apr_ext_decision d = ns_apr_ext_decide(0x8000u, 0x9000u, ram, rom);
	CHECK(d.action == NS_APR_EXT_RELATCH && d.new_end == 0x09000000u);
	CHECK(ns_apr_ext_decide(0x8000u, 0x8000u, ram, rom).action == NS_APR_EXT_UNCHANGED);
	CHECK(ns_apr_ext_decide(0x9000u, 0x8000u, ram, rom).action == NS_APR_EXT_REFUSE_SHRINK);
	/* 0x10900 pages is a legal extension end on the 256 MiB arm and a legal one here too;
	 * the refusal below is driven by rom_base, which is what the test is pinning. */
	CHECK(ns_apr_ext_decide(0x8000u, 0x10900u, ram, rom).action == NS_APR_EXT_RELATCH);
	CHECK(ns_apr_ext_decide(0x8000u, 0x60000u, ram, rom).action == NS_APR_EXT_REFUSE_RANGE);
}

/* #1883: the default-on resolution table for NS_M18_ARENA_PAST_RAM_FAULT and its floor.  Every
 * row is pinned so a later edit cannot silently turn a typo or an unset env back into "off". */
static void test_default_on_table(void)
{
	const char *s = 0;
	CHECK(ns_apr_gate_parse(0, &s) == 1 && strcmp(s, "default") == 0);
	CHECK(ns_apr_gate_parse("", &s) == 1 && strcmp(s, "default") == 0);
	CHECK(ns_apr_gate_parse("1", &s) == 1 && strcmp(s, "env") == 0);
	CHECK(ns_apr_gate_parse("0", &s) == 0 && strcmp(s, "env") == 0);
	CHECK(ns_apr_gate_parse("yes", &s) == 1 && strcmp(s, "default-unrecognised-env") == 0);
	CHECK(ns_apr_gate_parse("00", &s) == 1 && strcmp(s, "default-unrecognised-env") == 0);
	CHECK(ns_apr_floor_parse(0, &s) == 1 && strcmp(s, "default") == 0);
	CHECK(ns_apr_floor_parse("bank0", &s) == 1 && strcmp(s, "env") == 0);
	CHECK(ns_apr_floor_parse("0", &s) == 0 && strcmp(s, "env") == 0);
	CHECK(ns_apr_floor_parse("1", &s) == 1 && strcmp(s, "default-unrecognised-env") == 0);
	/* The floor is a modifier: off whenever the gate is off, whatever its own env says. */
	CHECK(ns_apr_floor_effective(0, 0) == 1);
	CHECK(ns_apr_floor_effective("1", "bank0") == 1);
	CHECK(ns_apr_floor_effective(0, "0") == 0);
	CHECK(ns_apr_floor_effective("0", 0) == 0);
	CHECK(ns_apr_floor_effective("0", "bank0") == 0);
}

int main(void)
{
	test_default_on_table();
	test_unchanged();
	test_relatch();
	test_refuse_shrink();
	test_refuse_range();
	test_no_32bit_wrap();
	test_other_geometry();
	if (failures) {
		fprintf(stderr, "test_ns_apr_ext_bound: %d FAILED\n", failures);
		return 1;
	}
	printf("test_ns_apr_ext_bound: PASS\n");
	return 0;
}
