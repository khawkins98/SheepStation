/* Unit tests for the NS_DETLOG rings and writer (ns_detlog.h / ns_detlog.cpp, #1938 Stage A).
 *
 * WHY THESE EXIST.  The log's value rests on three properties no boot can cheaply show:
 * records land in order with the ordinal the caller supplied, a full ring DROPS AND COUNTS
 * instead of overwriting or going silent, and the budget freezes recording at exactly the
 * budget record and writes the file then.  These tests read the written file back byte for
 * byte.  They say nothing about whether the emulator's call sites fire, or about the lane
 * counters being deterministic -- the boot-log [DETLOG] ARMED / WROTE lines and the
 * ss-determinism-diff positive control own those questions.
 */
#include "ns_detlog.h"
#include "ns_virt_tick.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <unistd.h>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

static std::vector<unsigned char> slurp(const char *path)
{
	std::vector<unsigned char> v;
	FILE *f = fopen(path, "rb");
	if (!f) return v;
	unsigned char buf[4096];
	size_t n;
	while ((n = fread(buf, 1, sizeof buf, f)) > 0) v.insert(v.end(), buf, buf + n);
	fclose(f);
	return v;
}

static const ns_detlog_header *hdr(const std::vector<unsigned char> &v)
{
	return v.size() >= sizeof(ns_detlog_header) ? (const ns_detlog_header *)v.data() : NULL;
}

static const ns_detlog_rec *rec(const std::vector<unsigned char> &v, size_t i)
{
	return (const ns_detlog_rec *)(v.data() + NS_DETLOG_HEADER_BYTES + i * NS_DETLOG_REC_BYTES);
}

static char g_path[256];

static void test_disarmed_is_inert(void)
{
	ns_detlog_reset_for_test();
	uint64_t ord[4] = {1, 2, 3, 4};
	CHECK(!ns_detlog_armed());
	CHECK(ns_detlog_cpu(NS_DETLOG_K_MFTB, 0x100, 5, 268, 0, ord) == 0);
	ns_detlog_host(NS_DETLOG_K_HOST_TICKS, 1, 0, ord);
	CHECK(ns_detlog_cpu_stored() == 0);
	unlink(g_path);
	ns_detlog_flush(NS_DETLOG_END_EXIT);
	CHECK(access(g_path, F_OK) != 0);   /* disarmed never writes a file */
}

static void test_order_ordinal_and_lane(void)
{
	ns_detlog_reset_for_test();
	CHECK(ns_detlog_init_explicit(g_path, 16, 8, 0) == 1);
	uint64_t o1[4] = {10, 0, 0, 0}, o2[4] = {10, 0, 0, 7}, o3[4] = {12, 0, 0, 7};
	ns_detlog_cpu(NS_DETLOG_K_MFTB, 0x5031aaa0, 0x1234, 268, 0xabcd, o1);
	ns_detlog_cpu(NS_DETLOG_K_DEC_READ, 0x5031aab0, 0xffff0000u, 0, 0x1111, o2);
	ns_detlog_cpu(NS_DETLOG_K_IRQ_POLL, 0x5031aac0, (5ull << 32) | 0x2, 0x3, 0x2222, o3);
	ns_detlog_host(NS_DETLOG_K_HOST_TICKS, 77, 0, o2);
	ns_detlog_flush(NS_DETLOG_END_EXIT);
	std::vector<unsigned char> f = slurp(g_path);
	const ns_detlog_header *h = hdr(f);
	CHECK(h && memcmp(h->magic, NS_DETLOG_MAGIC, 8) == 0);
	if (!h) return;
	CHECK(h->end_reason == NS_DETLOG_END_EXIT);
	CHECK(h->cpu_stored == 3 && h->cpu_seen == 3 && h->cpu_dropped == 0);
	CHECK(h->host_stored == 1 && h->host_dropped == 0);
	CHECK(h->pid == (uint32_t)getpid());
	CHECK(f.size() == NS_DETLOG_HEADER_BYTES + 4 * NS_DETLOG_REC_BYTES);
	CHECK(rec(f, 0)->kind == NS_DETLOG_K_MFTB && rec(f, 0)->value == 0x1234 && rec(f, 0)->aux == 268);
	CHECK(rec(f, 0)->lane == NS_DETLOG_LANE_NONE);   /* no previous record */
	CHECK(rec(f, 1)->lane == 3);                      /* interp-insn advanced by 7 */
	CHECK(rec(f, 2)->lane == 0);                      /* legacy-jit advanced by 2 */
	CHECK(rec(f, 2)->ord[0] == 12 && rec(f, 2)->ord[3] == 7);
	CHECK(rec(f, 2)->seq == 2 && rec(f, 2)->reghash == 0x2222);
	CHECK(rec(f, 3)->kind == NS_DETLOG_K_HOST_TICKS && rec(f, 3)->value == 77);
	CHECK(rec(f, 3)->lane == NS_DETLOG_LANE_NONE && rec(f, 3)->pc == 0);
	/* First flush wins: a second flush must not rewrite with a different end reason. */
	ns_detlog_flush(NS_DETLOG_END_ABORT);
	CHECK(hdr(slurp(g_path)) && hdr(slurp(g_path))->end_reason == NS_DETLOG_END_EXIT);
}

static void test_full_ring_drops_and_counts(void)
{
	ns_detlog_reset_for_test();
	CHECK(ns_detlog_init_explicit(g_path, 4, 2, 0) == 1);
	uint64_t o[4] = {0, 0, 0, 0};
	for (int i = 0; i < 10; i++) {
		o[0] = (uint64_t)i;
		ns_detlog_cpu(NS_DETLOG_K_MFTB, 0x100 + i, (uint64_t)i, 268, 0, o);
	}
	for (int i = 0; i < 5; i++)
		ns_detlog_host(NS_DETLOG_K_HOST_INTFLAG, (uint64_t)i, 0, o);
	CHECK(ns_detlog_cpu_stored() == 4);
	CHECK(ns_detlog_cpu_dropped() == 6);
	ns_detlog_flush(NS_DETLOG_END_EXIT);
	std::vector<unsigned char> f = slurp(g_path);
	const ns_detlog_header *h = hdr(f);
	CHECK(h != NULL);
	if (!h) return;
	/* Keep-first, never overwrite: the earliest records are the ones a first-divergence
	 * search needs, so the survivors must be records 0..3. */
	CHECK(h->cpu_stored == 4 && h->cpu_seen == 10 && h->cpu_dropped == 6);
	CHECK(rec(f, 0)->value == 0 && rec(f, 3)->value == 3);
	CHECK(h->host_stored == 2 && h->host_seen == 5 && h->host_dropped == 3);
}

static int g_hook_calls = 0;
static void hook(void) { g_hook_calls++; }

static void test_budget_freezes_and_writes(void)
{
	ns_detlog_reset_for_test();
	CHECK(ns_detlog_init_explicit(g_path, 64, 8, 5) == 1);
	ns_detlog_set_stop_hook(hook);
	unlink(g_path);
	uint64_t o[4] = {0, 0, 0, 0};
	int hit = 0;
	for (int i = 0; i < 9; i++) {
		o[0] = 100 + (uint64_t)i;
		hit += ns_detlog_cpu(NS_DETLOG_K_DEC_READ, 0x200, (uint64_t)i, 0, 0, o);
	}
	CHECK(hit == 1);
	CHECK(g_hook_calls == 1);
	CHECK(ns_detlog_stopped());
	/* The file exists as soon as the budget record is taken, before any exit path. */
	std::vector<unsigned char> f = slurp(g_path);
	const ns_detlog_header *h = hdr(f);
	CHECK(h != NULL);
	if (!h) return;
	CHECK(h->end_reason == NS_DETLOG_END_BUDGET);
	CHECK(h->budget == 5 && (h->flags & 1));
	CHECK(h->cpu_stored == 5 && h->cpu_seen == 5);
	CHECK(h->final_ord[0] == 104);
	/* Records after the stop are counted but not stored, and an exit flush is a no-op. */
	ns_detlog_host(NS_DETLOG_K_HOST_TICKS, 1, 0, o);
	ns_detlog_flush(NS_DETLOG_END_EXIT);
	std::vector<unsigned char> g = slurp(g_path);
	CHECK(hdr(g) && hdr(g)->end_reason == NS_DETLOG_END_BUDGET && hdr(g)->host_stored == 0);
}

/* #2003: the work budget stops at the first record whose work counter is >= the budget, no
 * matter how many records a spin produced before it.  This is the U2 case from #1953 in
 * miniature: 50 spin records at one work value must NOT end the window (a record budget of 50
 * would have), and the stop lands on the first record past the work point. */
static void test_work_budget_ignores_spin_records(void)
{
	ns_detlog_reset_for_test();
	ns_virt_tick_rt *vt = ns_virt_tick_state();
	memset(vt, 0, sizeof *vt);
	vt->armed = 1;
	CHECK(ns_detlog_init_explicit(g_path, 256, 8, 0) == 1);
	ns_detlog_set_budget_work_for_test(1000);
	ns_detlog_set_stop_hook(hook);
	g_hook_calls = 0;
	unlink(g_path);
	uint64_t o[4] = {0, 0, 0, 0};
	int hit = 0;
	vt->work = 400;
	for (int i = 0; i < 50; i++)          /* a host-timed DEC spin: records, no work */
		hit += ns_detlog_cpu(NS_DETLOG_K_DEC_READ, 0x20fed4, (uint64_t)i, 0, 0, o);
	CHECK(hit == 0 && !ns_detlog_stopped());
	vt->work = 999;
	hit += ns_detlog_cpu(NS_DETLOG_K_MFTB, 0x300, 1, 268, 0, o);
	CHECK(hit == 0);                      /* one unit short: never early */
	vt->work = 1003;
	hit += ns_detlog_cpu(NS_DETLOG_K_VTICK, 0x304, 1003, 0, 0, o);
	CHECK(hit == 1 && g_hook_calls == 1 && ns_detlog_stopped());
	vt->work = 5000;
	hit += ns_detlog_cpu(NS_DETLOG_K_MFTB, 0x308, 2, 268, 0, o);
	CHECK(hit == 1);                      /* after the stop: counted, not stored */
	std::vector<unsigned char> f = slurp(g_path);
	const ns_detlog_header *h = hdr(f);
	CHECK(h != NULL);
	if (h) {
		CHECK(h->end_reason == NS_DETLOG_END_BUDGET_WORK);
		CHECK((h->flags & NS_DETLOG_FLAG_BUDGET_WORK) && !(h->flags & NS_DETLOG_FLAG_BUDGET_RECORDS));
		CHECK(h->budget == 0 && h->budget_work == 1000);
		CHECK(h->final_work == 1003);
		CHECK(h->cpu_stored == 52 && h->cpu_seen == 52);
	}
	memset(vt, 0, sizeof *vt);
}

/* Both budgets armed: whichever is reached first names the end. */
static void test_record_budget_still_wins_when_first(void)
{
	ns_detlog_reset_for_test();
	ns_virt_tick_rt *vt = ns_virt_tick_state();
	memset(vt, 0, sizeof *vt);
	vt->armed = 1;
	CHECK(ns_detlog_init_explicit(g_path, 64, 8, 3) == 1);
	ns_detlog_set_budget_work_for_test(1000000);
	unlink(g_path);
	uint64_t o[4] = {0, 0, 0, 0};
	for (int i = 0; i < 3; i++) {
		vt->work = 10 * (uint64_t)i;
		ns_detlog_cpu(NS_DETLOG_K_MFTB, 0x100, 0, 268, 0, o);
	}
	const ns_detlog_header *h = NULL;
	std::vector<unsigned char> f = slurp(g_path);
	h = hdr(f);
	CHECK(h && h->end_reason == NS_DETLOG_END_BUDGET);
	CHECK(h && (h->flags & 3u) == 3u && h->budget == 3 && h->budget_work == 1000000);
	CHECK(h && h->final_work == 20);
	memset(vt, 0, sizeof *vt);
}

static void test_parse_budgets(void)
{
	uint64_t r = 9, w = 9;
	const char *why = NULL;
	CHECK(ns_detlog_parse_budgets(NULL, NULL, &r, &w, &why) == 0 && r == 0 && w == 0);
	CHECK(ns_detlog_parse_budgets("800000", NULL, &r, &w, &why) == 0 && r == 800000 && w == 0);
	CHECK(ns_detlog_parse_budgets("records:12", NULL, &r, &w, &why) == 0 && r == 12 && w == 0);
	CHECK(ns_detlog_parse_budgets("work:5000000", NULL, &r, &w, &why) == 0 && r == 0 && w == 5000000);
	CHECK(ns_detlog_parse_budgets(NULL, "7000", &r, &w, &why) == 0 && r == 0 && w == 7000);
	CHECK(ns_detlog_parse_budgets("100", "7000", &r, &w, &why) == 0 && r == 100 && w == 7000);
	/* Refusals: zero, junk, a kind a budget cannot take, and the same budget spelled twice. */
	CHECK(ns_detlog_parse_budgets("0", NULL, &r, &w, &why) == -1 && why);
	CHECK(ns_detlog_parse_budgets("12k", NULL, &r, &w, &why) == -1);
	CHECK(ns_detlog_parse_budgets("ticks:60", NULL, &r, &w, &why) == -1);
	CHECK(ns_detlog_parse_budgets("work:", NULL, &r, &w, &why) == -1);
	CHECK(ns_detlog_parse_budgets(NULL, "work:5", &r, &w, &why) == 0 && w == 5);
	CHECK(ns_detlog_parse_budgets(NULL, "records:5", &r, &w, &why) == -1);
	CHECK(ns_detlog_parse_budgets("work:5", "6", &r, &w, &why) == -1);
}

int main(void)
{
	snprintf(g_path, sizeof g_path, "%s/test_ns_detlog.%d.bin",
	         getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp", (int)getpid());
	test_disarmed_is_inert();
	test_order_ordinal_and_lane();
	test_full_ring_drops_and_counts();
	test_budget_freezes_and_writes();
	test_work_budget_ignores_spin_records();
	test_record_budget_still_wins_when_first();
	test_parse_budgets();
	unlink(g_path);
	ns_detlog_reset_for_test();
	if (failures) {
		fprintf(stderr, "test_ns_detlog: %d FAILED\n", failures);
		return 1;
	}
	printf("test_ns_detlog: all passed\n");
	return 0;
}
