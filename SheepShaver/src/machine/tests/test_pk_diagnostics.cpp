/*
 * test_pk_diagnostics.cpp - Portable standalone unit tests for New Classic's
 * diagnostic formatter and ring helpers (#3736).
 */

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include "pk_diagnostics.h"

static std::string read_tmp_file(FILE *f)
{
	std::rewind(f);
	std::string out;
	char buf[256];
	while (true) {
		const size_t n = std::fread(buf, 1, sizeof buf, f);
		if (n == 0)
			break;
		out.append(buf, n);
	}
	return out;
}

static void test_slot_names_and_bounds()
{
	assert(std::strcmp(pk_slot_name(0), "ReturnFromException") == 0);
	assert(std::strcmp(pk_slot_name(1), "RunAlternateContext") == 0);
	assert(std::strcmp(pk_slot_name(8), "MPDispatch") == 0);
	assert(std::strcmp(pk_slot_name(16), "RFI-slot16") == 0);
	for (unsigned i = 0; i < 17; i++) {
		const char *name = pk_slot_name(i);
		assert(name != NULL && name[0] != '\0');
		assert(std::strcmp(name, "?") != 0);
	}
	assert(std::strcmp(pk_slot_name(17), "?") == 0);
	assert(std::strcmp(pk_slot_name(999), "?") == 0);
	assert(std::strcmp(pk_slot_name(0xffffffffu), "?") == 0);
}

static void test_trail_ring_bounded_wrap()
{
	PkTrailRing ring;
	ring.reset();
	assert(ring.count == 0);

	/* Record 300 entries (> PK_TRAIL == 256) to exercise ring wraparound. */
	for (uint32_t i = 0; i < 300; i++)
		ring.record(0x68060000u + i * 4u, 0x50000000u + i * 2u, 0x4e75u, 0x00100000u - i);
	assert(ring.count == 300);

	FILE *f = std::tmpfile();
	assert(f != NULL);
	ring.dump_n("wrap", 500, f);
	const std::string text = read_tmp_file(f);
	std::fclose(f);

	assert(text.find("[PK-TRAIL] wrap: last 256 of 300 block entries") != std::string::npos);
	assert(text.find("[PK-TRAIL] #43 ") == std::string::npos);
	assert(text.find("[PK-TRAIL] #44 680600b0 50000058 4e75 000fffd4") != std::string::npos);
	assert(text.find("[PK-TRAIL] #299 680604ac 50000256 4e75 000ffed5") != std::string::npos);

	FILE *f2 = std::tmpfile();
	assert(f2 != NULL);
	ring.dump_n("tail4", 4, f2);
	const std::string tail4 = read_tmp_file(f2);
	std::fclose(f2);
	assert(tail4.find("[PK-TRAIL] tail4: last 4 of 300 block entries") != std::string::npos);
	assert(tail4.find("[PK-TRAIL] #295 ") == std::string::npos);
	assert(tail4.find("[PK-TRAIL] #296 ") != std::string::npos);
	assert(tail4.find("[PK-TRAIL] #299 ") != std::string::npos);
}

static void test_kernel_stats_and_dev_report_formatting()
{
	PkKernelStatsSnapshot snap = {};
	snap.ctx_is_alt = true;
	snap.cur_task = 0x001b0001u;
	snap.ctx_switches = 42;
	snap.task_switches = 9;
	snap.mp_task_runs = 17;
	snap.objects_count = 123;
	snap.next_index = 0x45;
	snap.blue_blocking = 3;
	snap.timer_fires = 88;
	snap.mp_counts[7] = 2;
	snap.mp_counts[55] = 19;
	snap.swi_posted = 11;
	snap.swi_acked = 10;
	snap.mcr_delivered = 22;
	snap.mcr_pending = 0x00e00000u;
	snap.vec_enabled = 1;
	snap.vec_cb_entries = 6;
	snap.vec_stats.cb_saves = 50;
	snap.vec_stats.cb_restores = 49;
	snap.vec_stats.cb_misses = 4;
	snap.vec_stats.cb_evictions = 1;
	snap.vec_stats.task_saves = 8;
	snap.vec_stats.task_restores = 7;
	snap.vec_stats.nonzero_vrsave = 3;
	snap.vec_stats.nonzero_vr = 12;
	PkTaskSummary t = { 0x001b0001u, 2, 17, 0x00234568u, 4, 0x001c0001u };
	snap.tasks.push_back(t);
	snap.romhi_reads = 5;
	snap.romhi_writes = 2;
	snap.macio_base = 0xf3000000u;
	PkDevBlockSnapshot b = { "via1(cuda)", 0x16000u, 0x18000u, 10, 20 };
	snap.dev_blocks.push_back(b);

	FILE *f = std::tmpfile();
	assert(f != NULL);
	pk_kernel_stats_report(snap, f);
	pk_dev_report_snapshot("unit", snap, f);
	const std::string out = read_tmp_file(f);
	std::fclose(f);

	assert(out.find("[PK-K] ctx=alt cur=001b0001 ctx_switches=42 task_switches=9 mp_task_runs=17 "
	                "objects=123 next_index=0x45 blue_blocking=3 timer_fires=88 mpcalls: 7=2 55=19") != std::string::npos);
	assert(out.find("[PK-IRQ] SUMMARY posted=11 acked=10 mcr_delivered=22 mcr_pending=00e00000") != std::string::npos);
	assert(out.find("[PK-VEC] enabled=1 cb_entries=6 cb_saves=50 cb_restores=49 cb_misses=4 "
	                "cb_evictions=1 task_saves=8 task_restores=7 nonzero_vrsave=3 nonzero_vr=12") != std::string::npos);
	assert(out.find("[PK-TASK] 001b0001 state=2 runs=17 pc=00234568 wait=4/001c0001") != std::string::npos);
	assert(out.find("[PK-ROMHI] unit: reads=5 writes_dropped=2") != std::string::npos);
	assert(out.find("[PK-DEV] unit: via1(cuda) [f3016000..f3018000) reads=10 writes=20") != std::string::npos);
}

int main()
{
	test_slot_names_and_bounds();
	test_trail_ring_bounded_wrap();
	test_kernel_stats_and_dev_report_formatting();
	std::printf("test_pk_diagnostics: PASS\n");
	return 0;
}
