#include "Unix/phase_ledger_state.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static void test_newworld_generation_capture()
{
	/* A neighboring value changes while every real backend stays identical.
	 * It must not become the fifth/classic generation and refuse the phase. */
	struct ProducerWithNeighbor {
		uint64_t generations[NS_PHASE_BACKEND_CLASSIC_DISK];
		uint64_t unrelated;
	};
	ProducerWithNeighbor before = {{1, 2, 3, 4}, 17};
	ProducerWithNeighbor after = {{1, 2, 3, 4}, 18};
	NsPhasePlatformSnapshot start = {}, end = {}, delta = {};
	start.qualified = end.qualified = true;
	start.backend_observer_armed = end.backend_observer_armed = true;
	start.backend_expected_mask = end.backend_expected_mask = 6;
	start.backend_qualified_mask = end.backend_qualified_mask = 6;
	start.host_thread_cpu_clock_valid = end.host_thread_cpu_clock_valid = true;
	start.host_thread_cpu_ns = 100;
	end.host_thread_cpu_ns = 200;
	ns_phase_platform_capture_newworld_generations(&start, before.generations);
	ns_phase_platform_capture_newworld_generations(&end, after.generations);
	assert(start.backend_generations[NS_PHASE_BACKEND_CLASSIC_DISK] == 0);
	assert(end.backend_generations[NS_PHASE_BACKEND_CLASSIC_DISK] == 0);
	ns_phase_platform_build_delta(start, end, true, &delta);
	assert(delta.qualified && delta.monotonic);
	assert(delta.backend_generations[NS_PHASE_BACKEND_ATAPI_SHARED] == 3);

	/* The separate classic producer still controls replacement qualification. */
	start.backend_generations[NS_PHASE_BACKEND_CLASSIC_DISK] = 7;
	ns_phase_platform_capture_newworld_generations(&start, before.generations);
	assert(start.backend_generations[NS_PHASE_BACKEND_CLASSIC_DISK] == 7);
	end.backend_generations[NS_PHASE_BACKEND_CLASSIC_DISK] = 8;
	ns_phase_platform_build_delta(start, end, true, &delta);
	assert(!delta.qualified);
}

int main()
{
	test_newworld_generation_capture();
	NsPhasePlatformSnapshot start = {};
	NsPhasePlatformSnapshot end = {};
	NsPhasePlatformSnapshot delta = {};
	start.qualified = true;
	start.reads = 10;
	start.writes = 20;
	start.identify_cmds = 30;
	start.init_params_cmds = 40;
	start.read_cmds = 50;
	start.write_cmds = 60;
	start.sectors_read = 70;
	start.sectors_written = 80;
	start.timing_reads = 90;
	start.timing_writes = 100;
	start.host_thread_cpu_ns = 1000;
	start.host_thread_cpu_clock_valid = true;
	start.guest_ticks = 0xfffffff0u;
	end = start;
	end.reads += 1;
	end.writes += 2;
	end.identify_cmds += 3;
	end.init_params_cmds += 4;
	end.read_cmds += 5;
	end.write_cmds += 6;
	end.sectors_read += 7;
	end.sectors_written += 8;
	end.timing_reads += 9;
	end.timing_writes += 10;
	start.atapi_shared.blocks_read = 300;
	end.atapi_shared.blocks_read = 311;
	start.atapi_shared.read10_cmds = 20;
	end.atapi_shared.read10_cmds = 23;
	start.backend_expected_mask = end.backend_expected_mask =
		(1u << NS_PHASE_BACKEND_ATA_PRIMARY) |
		(1u << NS_PHASE_BACKEND_ATAPI_SHARED);
	start.backend_qualified_mask = end.backend_qualified_mask =
		start.backend_expected_mask;
	start.backend_observer_armed = end.backend_observer_armed = true;
	for (unsigned i = 0; i < NS_PHASE_BACKEND_COUNT; i++)
		start.backend_generations[i] = end.backend_generations[i] = 10 + i;
	start.atapi_shared_media_generation = end.atapi_shared_media_generation = 20;
	start.atapi_standalone_media_generation = end.atapi_standalone_media_generation = 30;
	start.backends[NS_PHASE_BACKEND_ATA_PRIMARY].read_calls = 100;
	end.backends[NS_PHASE_BACKEND_ATA_PRIMARY].read_calls = 105;
	start.backends[NS_PHASE_BACKEND_ATA_PRIMARY].read_bytes = 51200;
	end.backends[NS_PHASE_BACKEND_ATA_PRIMARY].read_bytes = 53760;
	start.backends[NS_PHASE_BACKEND_ATA_PRIMARY].read_ns = 1000;
	end.backends[NS_PHASE_BACKEND_ATA_PRIMARY].read_ns = 1400;
	start.backends[NS_PHASE_BACKEND_ATAPI_SHARED].read_calls = 200;
	end.backends[NS_PHASE_BACKEND_ATAPI_SHARED].read_calls = 207;
	start.backends[NS_PHASE_BACKEND_ATAPI_SHARED].read_bytes = 409600;
	end.backends[NS_PHASE_BACKEND_ATAPI_SHARED].read_bytes = 423936;
	start.backends[NS_PHASE_BACKEND_ATAPI_SHARED].read_ns = 2000;
	end.backends[NS_PHASE_BACKEND_ATAPI_SHARED].read_ns = 2600;
	end.host_thread_cpu_ns += 500;
	end.host_thread_cpu_clock_valid = true;
	end.guest_ticks = 0x10u; /* 32 ticks across the deliberate 32-bit wrap. */
	for (unsigned i = 0; i < NS_PHASE_KCALL_SLOTS; i++) {
		start.kcall_slots[i] = 100 + i;
		end.kcall_slots[i] = start.kcall_slots[i] + i + 1;
	}
	for (unsigned i = 0; i < NS_PHASE_RESUME_COUNTERS; i++) {
		start.resume[i] = 200 + i;
		end.resume[i] = start.resume[i] + 10 + i;
	}

	ns_phase_platform_build_delta(start, end, true, &delta);
	assert(delta.qualified && delta.frozen && delta.monotonic);
	assert(delta.reads == 1 && delta.writes == 2);
	assert(delta.identify_cmds == 3 && delta.init_params_cmds == 4);
	assert(delta.read_cmds == 5 && delta.write_cmds == 6);
	assert(delta.sectors_read == 7 && delta.sectors_written == 8);
	assert(delta.timing_reads == 9 && delta.timing_writes == 10);
	assert(delta.atapi_shared.read10_cmds == 3 &&
	       delta.atapi_shared.blocks_read == 11);
	assert(delta.backend_expected_mask == 5 && delta.backend_qualified_mask == 5);
	assert(delta.backends[NS_PHASE_BACKEND_ATA_PRIMARY].read_calls == 5);
	assert(delta.backends[NS_PHASE_BACKEND_ATAPI_SHARED].read_calls == 7);
	assert(delta.host_thread_cpu_ns == 500 && delta.guest_ticks == 32);
	assert(delta.host_thread_cpu_clock_valid);
	for (unsigned i = 0; i < NS_PHASE_KCALL_SLOTS; i++)
		assert(delta.kcall_slots[i] == i + 1);
	for (unsigned i = 0; i < NS_PHASE_RESUME_COUNTERS; i++)
		assert(delta.resume[i] == 10 + i);

	/* Production reserves 4096 bytes for platform JSON. Pin the complete record,
	 * not merely a searchable prefix: silent snprintf truncation is invalid JSON
	 * and would turn a successful capture into an unreadable artifact. */
	char report[4096];
	ns_phase_platform_format_json(delta, report, sizeof(report));
	assert(strlen(report) < sizeof(report) - 1);
	assert(report[strlen(report) - 1] == '}');
	assert(strstr(report, "\"coverage\":\"phase-local-storage-cumulative-delta\""));
	assert(strstr(report, "\"qualified\":true,\"frozen\":true,\"monotonic\":true"));
	assert(strstr(report, "\"shared\":{\"mmioReads\":0,\"mmioWrites\":0,"
	                      "\"packetCommands\":0,\"identifyCommands\":0,"
	                      "\"read10Commands\":3,\"read12Commands\":0,"
	                      "\"blocksRead\":11}"));
	assert(strstr(report, "\"backend\":{\"observerArmed\":true,"
	                      "\"expectedMask\":5,\"qualifiedMask\":5,"
	                      "\"readCalls\":12,\"writeCalls\":0,"
	                      "\"readBytes\":16896,\"writeBytes\":0,"
	                      "\"readNs\":1000,\"writeNs\":0,"));
	assert(strstr(report, "\"name\":\"ata-primary\",\"generation\":10,"
	                      "\"readCalls\":5,\"writeCalls\":0,"
	                      "\"readBytes\":2560,\"writeBytes\":0,"
	                      "\"readNs\":400,\"writeNs\":0,"
	                      "\"sequentialReads\":0,\"sequentialWrites\":0}"));
	assert(strstr(report, "\"name\":\"classic-disk\",\"generation\":14,"
	                      "\"readCalls\":0,\"writeCalls\":0,"));

	/* Losing ATA qualification at either boundary must remain visible. */
	ns_phase_platform_build_delta(start, end, false, &delta);
	assert(!delta.qualified && delta.monotonic);
	start.qualified = false;
	ns_phase_platform_build_delta(start, end, true, &delta);
	assert(!delta.qualified && delta.monotonic);

	/* Replacement and guest eject can preserve the same occupancy bit and even
	 * repeat counter values. Identity/media epochs make that ABA unqualified. */
	end = start;
	end.backend_generations[NS_PHASE_BACKEND_ATAPI_SHARED]++;
	ns_phase_platform_build_delta(start, end, true, &delta);
	assert(!delta.qualified && delta.monotonic);
	end = start;
	end.atapi_shared_media_generation++;
	ns_phase_platform_build_delta(start, end, true, &delta);
	assert(!delta.qualified && delta.monotonic);
	end = start;
	end.host_thread_cpu_clock_valid = false;
	ns_phase_platform_build_delta(start, end, true, &delta);
	assert(!delta.qualified && !delta.host_thread_cpu_clock_valid);

	/* The lightweight ledger remains useful without syscall profiling. Its JSON
	 * says the backend observer was off instead of manufacturing zero cost. */
	end = start;
	start.qualified = true;
	start.backend_observer_armed = end.backend_observer_armed = false;
	start.backend_qualified_mask = end.backend_qualified_mask = 0;
	ns_phase_platform_build_delta(start, end, true, &delta);
	assert(delta.qualified && !delta.backend_observer_armed);

	/* A 64-bit producer moving backwards is discontinuity, not UINT64 wrap. */
	start.qualified = true;
	end.reads = start.reads - 1;
	ns_phase_platform_build_delta(start, end, true, &delta);
	assert(!delta.monotonic && delta.reads == 0 && delta.frozen);

	/* A live backend that was not observable is UNKNOWN, never a zero-cost read. */
	end = start;
	start.backend_observer_armed = end.backend_observer_armed = true;
	start.backend_qualified_mask = start.backend_expected_mask;
	end.backend_expected_mask = start.backend_expected_mask;
	end.backend_qualified_mask = start.backend_qualified_mask &
		~(1u << NS_PHASE_BACKEND_ATAPI_SHARED);
	ns_phase_platform_build_delta(start, end, true, &delta);
	assert(!delta.qualified && delta.monotonic);

	puts("phase-ledger-state: PASS");
	return 0;
}
