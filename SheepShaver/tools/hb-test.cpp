/* Standalone regression test for jit-heartbeat.hpp warning rules.
 *
 * Capture stderr because hb_tick() deliberately has no return-value API: its
 * user-visible diagnostic line is the contract this test needs to protect. */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include <string>

#include "jit-heartbeat.hpp"

static int failures;
static int checks;

static std::string capture_stderr(void (*scenario)(void))
{
	FILE *capture = tmpfile();
	if (!capture) {
		perror("hb-test: tmpfile");
		exit(2);
	}
	fflush(stderr);
	int saved_stderr = dup(fileno(stderr));
	if (saved_stderr < 0 || dup2(fileno(capture), fileno(stderr)) < 0) {
		perror("hb-test: redirect stderr");
		exit(2);
	}

	scenario();
	fflush(stderr);
	if (dup2(saved_stderr, fileno(stderr)) < 0) {
		perror("hb-test: restore stderr");
		exit(2);
	}
	close(saved_stderr);

	rewind(capture);
	std::string output;
	char buffer[1024];
	size_t count;
	while ((count = fread(buffer, 1, sizeof buffer, capture)) != 0)
		output.append(buffer, count);
	if (ferror(capture)) {
		fprintf(stderr, "hb-test: failed to read captured stderr\n");
		exit(2);
	}
	fclose(capture);
	return output;
}

static void expect_contains(const char *scenario, const std::string &output,
	                        const char *expected)
{
	checks++;
	if (output.find(expected) != std::string::npos)
		return;
	failures++;
	fprintf(stderr, "hb-test: FAIL %s: missing %s\ncaptured:\n%s",
	        scenario, expected, output.c_str());
}

static void expect_absent(const char *scenario, const std::string &output,
	                      const char *unexpected)
{
	checks++;
	if (output.find(unexpected) == std::string::npos)
		return;
	failures++;
	fprintf(stderr, "hb-test: FAIL %s: unexpectedly found %s\ncaptured:\n%s",
	        scenario, unexpected, output.c_str());
}

static void expect_near(const char *scenario, double actual, double expected,
	                    double tolerance)
{
	checks++;
	double difference = actual - expected;
	if (difference < 0)
		difference = -difference;
	if (difference <= tolerance)
		return;
	failures++;
	fprintf(stderr, "hb-test: FAIL %s: got %.6f, expected %.6f\n",
	        scenario, actual, expected);
}

static void expect_bool(const char *scenario, bool actual, bool expected)
{
	checks++;
	if (actual == expected)
		return;
	failures++;
	fprintf(stderr, "hb-test: FAIL %s: got %s, expected %s\n",
	        scenario, actual ? "true" : "false", expected ? "true" : "false");
}

static void test_engine_authority(void)
{
	expect_bool("JIT heartbeat in JIT mode",
	            hb_engine_is_authoritative(true, true), true);
	expect_bool("interpreter heartbeat during JIT fallback",
	            hb_engine_is_authoritative(false, true), false);
	expect_bool("interpreter heartbeat in interpreter mode",
	            hb_engine_is_authoritative(false, false), true);
	expect_bool("JIT heartbeat in interpreter mode",
	            hb_engine_is_authoritative(true, false), false);
}

static void test_quiet_env(void)
{
	expect_bool("quiet env unset", hb_output_enabled_from_quiet_env(NULL), true);
	expect_bool("quiet env empty", hb_output_enabled_from_quiet_env(""), true);
	expect_bool("quiet env zero", hb_output_enabled_from_quiet_env("0"), true);
	expect_bool("quiet env exact one", hb_output_enabled_from_quiet_env("1"), false);
	expect_bool("quiet env malformed", hb_output_enabled_from_quiet_env("10"), true);
}

static void test_statm_parser(void)
{
	FILE *statm = tmpfile();
	if (!statm) {
		perror("hb-test: statm tmpfile");
		exit(2);
	}
	fputs("123 25 7 3 0 9 0\n", statm);
	rewind(statm);
	expect_near("statm resident pages", hb_rss_mb_from_statm(statm, 4096),
	            25.0 / 256.0, 1e-9);
	fclose(statm);

	statm = tmpfile();
	if (!statm) {
		perror("hb-test: malformed statm tmpfile");
		exit(2);
	}
	fputs("malformed\n", statm);
	rewind(statm);
	expect_near("malformed statm", hb_rss_mb_from_statm(statm, 4096), -1.0, 0.0);
	fclose(statm);
	expect_near("invalid page size", hb_rss_mb_from_statm(NULL, 0), -1.0, 0.0);
}

static void healthy_boot(void)
{
	hb_state st = {};
	uint64_t rgn[5] = {0, 0, 0, 0, 0};
	rgn[0] = 100000000; rgn[1] = 200000000;
	hb_tick(&st, NULL, true, 10.0, 300000000ULL, 1000, rgn, 1000);
	rgn[0] += 100000000; rgn[1] += 200000000;
	hb_tick(&st, NULL, true, 20.0, 600000000ULL, 1200, rgn, 2000);
	rgn[0] += 100000000; rgn[1] += 200000000;
	hb_tick(&st, NULL, true, 30.0, 900000000ULL, 1400, rgn, 3000);
}

static void rate_collapse(void)
{
	hb_state st = {};
	uint64_t rgn[5] = {300000000, 0, 0, 0, 0};
	hb_tick(&st, NULL, true, 10.0, 300000000ULL, 1000, rgn, 100);
	hb_tick(&st, NULL, true, 20.0, 600000000ULL, 1100, rgn, 200);
	hb_tick(&st, NULL, true, 40.0, 600001000ULL, 1100, rgn, 200);
}

/* #1128: a SETTLED IDLE desktop is not a collapsing one.
 *
 * MEASURED 2026-08-23: a healthy 9.2.1 control held at an idle Finder for six minutes ran a
 * flat 0.2 M/s at 6-14% host CPU and emitted "rate collapsed; cpu starved" NINE times. Both
 * rules compared a live guest against its BOOT rate, so every run that reached the desktop
 * and waited tripped them forever. That false alarm sent an investigation chasing a phantom
 * stall for part of a session, which is the real cost of a warning that cries wolf. */
static void steady_idle_desktop(void)
{
	hb_state st = {};
	uint64_t rgn[5] = {0, 0, 0, 0, 0};
	uint64_t blocks = 3600000000ULL;   /* after a fast boot */
	hb_tick(&st, NULL, true, 10.0, blocks, 70000, rgn, 1000);
	/* Settle to a flat 0.2 M/s and stay there, as a real idle desktop does. */
	for (int i = 2; i <= 8; i++) {
		blocks += 2000000ULL;          /* 0.2 M/s over a 10 s window */
		rgn[0] = blocks;
		hb_tick(&st, NULL, true, i * 10.0, blocks, 70000 + i, rgn, 1000 + i);
	}
}

/* The other half of that contract: silencing the warning must not blind it. A genuine
 * collapse -- the rate falling away from its own immediately preceding window -- must
 * still flag, or the fix has simply removed the instrument. */
static void real_rate_collapse_after_idle(void)
{
	hb_state st = {};
	uint64_t rgn[5] = {0, 0, 0, 0, 0};
	uint64_t blocks = 3600000000ULL;
	hb_tick(&st, NULL, true, 10.0, blocks, 70000, rgn, 1000);
	blocks += 20000000ULL;             /* 2.0 M/s */
	rgn[0] = blocks;
	hb_tick(&st, NULL, true, 20.0, blocks, 70001, rgn, 1001);
	blocks += 20000000ULL;             /* still 2.0 M/s at t=30 */
	rgn[0] = blocks;
	hb_tick(&st, NULL, true, 30.0, blocks, 70002, rgn, 1002);
	blocks += 100000ULL;               /* 0.01 M/s at t=40 -- fell off a cliff */
	rgn[0] = blocks;
	hb_tick(&st, NULL, true, 40.0, blocks, 70003, rgn, 1003);
}

static void compile_freeze(void)
{
	hb_state st = {};
	uint64_t rgn[5] = {0, 0, 0, 0, 0};
	uint64_t blocks = 0;
	for (int i = 1; i <= 6; i++) {
		blocks += 300000000ULL;
		rgn[0] = blocks;
		hb_tick(&st, NULL, true, i * 10.0, blocks, 5000, rgn, 100);
	}
}

static void oth_and_transition_thrash(void)
{
	hb_state st = {};
	uint64_t rgn[5] = {300000000, 0, 0, 0, 0};
	hb_tick(&st, NULL, true, 10.0, 300000000ULL, 1000, rgn, 0);
	rgn[0] += 280000000; rgn[3] += 1000;
	hb_tick(&st, NULL, true, 20.0, 580001000ULL, 1100, rgn, 50000000ULL);
}

static void oth_exactly_one_percent(void)
{
	hb_state st = {};
	uint64_t rgn[5] = {100000000, 0, 0, 0, 0};
	hb_tick(&st, NULL, true, 10.0, 100000000ULL, 1000, rgn, 0);
	rgn[0] += 99000000; rgn[3] += 1000000;
	hb_tick(&st, NULL, true, 20.0, 200000000ULL, 1100, rgn, 0);
}

static void oth_above_one_percent(void)
{
	hb_state st = {};
	uint64_t rgn[5] = {100000000, 0, 0, 0, 0};
	hb_tick(&st, NULL, true, 10.0, 100000000ULL, 1000, rgn, 0);
	rgn[0] += 98999999; rgn[3] += 1000001;
	hb_tick(&st, NULL, true, 20.0, 200000000ULL, 1100, rgn, 0);
}

static void early_oth_transient_then_clean(void)
{
	hb_state st = {};
	uint64_t rgn[5] = {95000000, 0, 0, 5000000, 0};
	hb_tick(&st, NULL, true, 10.0, 100000000ULL, 1000, rgn, 0);
	rgn[0] += 100000000;
	hb_tick(&st, NULL, true, 20.0, 200000000ULL, 1100, rgn, 0);
}

static void interpreter_format(void)
{
	hb_state st = {};
	uint64_t rgn[5] = {50000000, 100000000, 20000000, 0, 0};
	hb_tick(&st, NULL, false, 10.0, 170000000ULL, 0, rgn, 500);
}

int main()
{
	test_engine_authority();
	test_quiet_env();
	test_statm_parser();

	std::string output = capture_stderr(healthy_boot);
	expect_contains("healthy boot", output, "[HB 10s]");
	expect_absent("healthy boot", output, "[WARN:");
	expect_absent("healthy boot", output, "[SUSPECT:");

	output = capture_stderr(rate_collapse);
	expect_contains("rate collapse", output, "rate collapsed");

	output = capture_stderr(compile_freeze);
	expect_contains("compile freeze suspect", output, "[SUSPECT: comp frozen]");
	expect_contains("compile freeze warning", output, "comp frozen 5+ HBs");

	output = capture_stderr(oth_and_transition_thrash);
	expect_contains("transition thrash", output, "transition thrash >1M/s");
	expect_contains("OTH growth", output, "OTH-region execution");

	output = capture_stderr(oth_exactly_one_percent);
	expect_contains("OTH exact boundary", output, "OTH-region execution");
	expect_absent("OTH exact boundary", output, "OTH-region >1% of blocks");

	output = capture_stderr(oth_above_one_percent);
	expect_contains("OTH above boundary", output, "OTH-region >1% of blocks");

	output = capture_stderr(early_oth_transient_then_clean);
	expect_absent("early OTH transient", output, "OTH-region");

	output = capture_stderr(interpreter_format);
	expect_contains("interpreter format", output, " interp | iNK=");
	expect_absent("interpreter format", output, "[WARN:");
	expect_absent("interpreter format", output, "[SUSPECT:");

	{
		std::string out = capture_stderr(steady_idle_desktop);
		expect_absent("steady idle desktop is not a rate collapse", out, "rate collapsed");
		expect_absent("steady idle desktop is not cpu starvation", out, "cpu starved");
		expect_absent("steady idle desktop is not cpu low", out, "cpu low");
	}
	{
		std::string out = capture_stderr(real_rate_collapse_after_idle);
		expect_contains("a real collapse after idle still flags", out, "rate collapsed");
	}

	if (failures) {
		fprintf(stderr, "hb-test: FAIL (%d/%d checks failed)\n", failures, checks);
		return 1;
	}

	printf("hb-test: PASS (%d checks)\n", checks);
	return 0;
}
