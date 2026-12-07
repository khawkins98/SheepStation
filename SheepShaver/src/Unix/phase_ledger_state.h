#ifndef NEWSHEEP_PHASE_LEDGER_STATE_H
#define NEWSHEEP_PHASE_LEDGER_STATE_H

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../include/phase_ledger_widths.h"

enum NsPhaseStorageBackend {
	NS_PHASE_BACKEND_ATA_PRIMARY = 0,
	NS_PHASE_BACKEND_ATA_SLAVE,
	NS_PHASE_BACKEND_ATAPI_SHARED,
	NS_PHASE_BACKEND_ATAPI_STANDALONE,
	NS_PHASE_BACKEND_CLASSIC_DISK,
	NS_PHASE_BACKEND_COUNT
};

struct NsPhaseAtapiSnapshot {
	uint64_t mmio_reads, mmio_writes, packet_cmds, identify_cmds;
	uint64_t read10_cmds, read12_cmds, blocks_read;
};

struct NsPhaseBackendSnapshot {
	uint64_t read_calls, write_calls, read_bytes, write_bytes;
	uint64_t read_ns, write_ns, sequential_reads, sequential_writes;
};

struct NsPhasePlatformSnapshot {
	uint64_t reads, writes, identify_cmds, init_params_cmds;
	uint64_t read_cmds, write_cmds, sectors_read, sectors_written;
	uint64_t timing_reads, timing_writes;
	NsPhaseAtapiSnapshot atapi_shared, atapi_standalone;
	NsPhaseBackendSnapshot backends[NS_PHASE_BACKEND_COUNT];
	uint32_t backend_expected_mask, backend_qualified_mask;
	uint64_t backend_generations[NS_PHASE_BACKEND_COUNT];
	uint64_t atapi_shared_media_generation, atapi_standalone_media_generation;
	bool backend_observer_armed;
	uint64_t host_thread_cpu_ns;
	bool host_thread_cpu_clock_valid;
	uint64_t kcall_slots[NS_PHASE_KCALL_SLOTS];
	uint64_t resume[NS_PHASE_RESUME_COUNTERS];
	uint32_t guest_ticks;
	bool qualified, frozen, monotonic;
};

/* The native NewWorld producer owns only the four slots before CLASSIC_DISK.
 * Keep its source bound in the type: copying the wider destination reads past
 * the source object and can invent a backend change between phase boundaries.
 * Callers zero-initialize the snapshot; the helper leaves the classic slot
 * untouched for its topology-specific producer. */
static inline void ns_phase_platform_capture_newworld_generations(
	NsPhasePlatformSnapshot *snapshot,
	const uint64_t (&generations)[NS_PHASE_BACKEND_CLASSIC_DISK])
{
	memcpy(snapshot->backend_generations, generations, sizeof(generations));
}

static inline uint64_t ns_phase_platform_counter_delta(
	uint64_t after, uint64_t before, bool *monotonic)
{
	if (after >= before)
		return after - before;
	/* A reset/wrap of a 64-bit host counter invalidates the interval. Returning
	 * zero is fail-closed: it never turns the discontinuity into huge work. */
	*monotonic = false;
	return 0;
}

static inline void ns_phase_platform_build_delta(
	const NsPhasePlatformSnapshot &start, const NsPhasePlatformSnapshot &end,
	bool end_qualified, NsPhasePlatformSnapshot *out)
{
	memset(out, 0, sizeof(*out));
	out->qualified = start.qualified && end_qualified;
	out->monotonic = true;
#define NS_PHASE_PLATFORM_DELTA(field) \
	out->field = ns_phase_platform_counter_delta(end.field, start.field, &out->monotonic)
	NS_PHASE_PLATFORM_DELTA(reads);
	NS_PHASE_PLATFORM_DELTA(writes);
	NS_PHASE_PLATFORM_DELTA(identify_cmds);
	NS_PHASE_PLATFORM_DELTA(init_params_cmds);
	NS_PHASE_PLATFORM_DELTA(read_cmds);
	NS_PHASE_PLATFORM_DELTA(write_cmds);
	NS_PHASE_PLATFORM_DELTA(sectors_read);
	NS_PHASE_PLATFORM_DELTA(sectors_written);
	NS_PHASE_PLATFORM_DELTA(timing_reads);
	NS_PHASE_PLATFORM_DELTA(timing_writes);
	#define NS_PHASE_ATAPI_DELTA(device, field) \
		out->device.field = ns_phase_platform_counter_delta( \
			end.device.field, start.device.field, &out->monotonic)
	NS_PHASE_ATAPI_DELTA(atapi_shared, mmio_reads);
	NS_PHASE_ATAPI_DELTA(atapi_shared, mmio_writes);
	NS_PHASE_ATAPI_DELTA(atapi_shared, packet_cmds);
	NS_PHASE_ATAPI_DELTA(atapi_shared, identify_cmds);
	NS_PHASE_ATAPI_DELTA(atapi_shared, read10_cmds);
	NS_PHASE_ATAPI_DELTA(atapi_shared, read12_cmds);
	NS_PHASE_ATAPI_DELTA(atapi_shared, blocks_read);
	NS_PHASE_ATAPI_DELTA(atapi_standalone, mmio_reads);
	NS_PHASE_ATAPI_DELTA(atapi_standalone, mmio_writes);
	NS_PHASE_ATAPI_DELTA(atapi_standalone, packet_cmds);
	NS_PHASE_ATAPI_DELTA(atapi_standalone, identify_cmds);
	NS_PHASE_ATAPI_DELTA(atapi_standalone, read10_cmds);
	NS_PHASE_ATAPI_DELTA(atapi_standalone, read12_cmds);
	NS_PHASE_ATAPI_DELTA(atapi_standalone, blocks_read);
	#undef NS_PHASE_ATAPI_DELTA
	out->backend_expected_mask = start.backend_expected_mask | end.backend_expected_mask;
	out->backend_qualified_mask = start.backend_qualified_mask & end.backend_qualified_mask;
	out->backend_observer_armed = start.backend_observer_armed && end.backend_observer_armed;
	for (unsigned i = 0; i < NS_PHASE_BACKEND_COUNT; i++)
		out->backend_generations[i] = end.backend_generations[i];
	out->atapi_shared_media_generation = end.atapi_shared_media_generation;
	out->atapi_standalone_media_generation = end.atapi_standalone_media_generation;
	for (unsigned i = 0; i < NS_PHASE_BACKEND_COUNT; i++) {
		#define NS_PHASE_BACKEND_DELTA(field) \
			out->backends[i].field = ns_phase_platform_counter_delta( \
				end.backends[i].field, start.backends[i].field, &out->monotonic)
		NS_PHASE_BACKEND_DELTA(read_calls);
		NS_PHASE_BACKEND_DELTA(write_calls);
		NS_PHASE_BACKEND_DELTA(read_bytes);
		NS_PHASE_BACKEND_DELTA(write_bytes);
		NS_PHASE_BACKEND_DELTA(read_ns);
		NS_PHASE_BACKEND_DELTA(write_ns);
		NS_PHASE_BACKEND_DELTA(sequential_reads);
		NS_PHASE_BACKEND_DELTA(sequential_writes);
		#undef NS_PHASE_BACKEND_DELTA
	}
	/* A backend appearing/disappearing inside the interval breaks attribution.
	 * This is fail-closed for runtime optical swaps: its I/O cannot be silently
	 * assigned to a source which did not exist at both boundaries. */
	if (start.backend_observer_armed != end.backend_observer_armed ||
	    (out->backend_observer_armed &&
	     (start.backend_expected_mask != end.backend_expected_mask ||
	    (out->backend_qualified_mask & out->backend_expected_mask) !=
	        out->backend_expected_mask)))
		out->qualified = false;
	for (unsigned i = 0; i < NS_PHASE_BACKEND_COUNT; i++)
		if (start.backend_generations[i] != end.backend_generations[i])
			out->qualified = false;
	if (start.atapi_shared_media_generation != end.atapi_shared_media_generation ||
	    start.atapi_standalone_media_generation != end.atapi_standalone_media_generation)
		out->qualified = false;
	NS_PHASE_PLATFORM_DELTA(host_thread_cpu_ns);
	out->host_thread_cpu_clock_valid = start.host_thread_cpu_clock_valid &&
	                                   end.host_thread_cpu_clock_valid;
	if (start.host_thread_cpu_clock_valid != end.host_thread_cpu_clock_valid ||
	    !out->host_thread_cpu_clock_valid)
		out->qualified = false;
	for (unsigned i = 0; i < NS_PHASE_KCALL_SLOTS; i++)
		out->kcall_slots[i] = ns_phase_platform_counter_delta(
			end.kcall_slots[i], start.kcall_slots[i], &out->monotonic);
	for (unsigned i = 0; i < NS_PHASE_RESUME_COUNTERS; i++)
		out->resume[i] = ns_phase_platform_counter_delta(
			end.resume[i], start.resume[i], &out->monotonic);
#undef NS_PHASE_PLATFORM_DELTA
	/* TickCount is an intentionally wrapping 32-bit guest clock. Unsigned
	 * subtraction preserves a short interval across rollover; treating it like
	 * the 64-bit host counters would falsely disqualify an otherwise valid run. */
	out->guest_ticks = end.guest_ticks - start.guest_ticks;
	out->frozen = true;
}

static inline void ns_phase_platform_format_json(
	const NsPhasePlatformSnapshot &s, char *buf, int bufsz)
{
	if (!buf || bufsz <= 0)
		return;
	uint64_t kcall_total = 0;
	uint64_t backend_read_calls = 0, backend_write_calls = 0;
	uint64_t backend_read_bytes = 0, backend_write_bytes = 0;
	uint64_t backend_read_ns = 0, backend_write_ns = 0;
	for (unsigned i = 0; i < NS_PHASE_KCALL_SLOTS; i++)
		kcall_total += s.kcall_slots[i];
	for (unsigned i = 0; i < NS_PHASE_BACKEND_COUNT; i++) {
		backend_read_calls += s.backends[i].read_calls;
		backend_write_calls += s.backends[i].write_calls;
		backend_read_bytes += s.backends[i].read_bytes;
		backend_write_bytes += s.backends[i].write_bytes;
		backend_read_ns += s.backends[i].read_ns;
		backend_write_ns += s.backends[i].write_ns;
	}
	snprintf(buf, bufsz,
		"{\"coverage\":\"phase-local-storage-cumulative-delta\",\"qualified\":%s,"
		"\"frozen\":%s,\"monotonic\":%s,\"guestTicks\":%u,"
		"\"hostThreadCpuClockValid\":%s,\"hostThreadCpuNs\":%llu,"
		"\"kcallTotal\":%llu,\"kcallSlots\":["
		"%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,"
		"%llu,%llu,%llu,%llu,%llu],"
		"\"resume\":{\"calls\":%llu,\"eligible\":%llu,\"contZero\":%llu,"
		"\"cbAlready\":%llu,\"cbCopies\":%llu,\"resetBothEqual\":%llu,"
		"\"resetWrites\":%llu},"
		"\"ata\":{\"mmioReads\":%llu,"
		"\"mmioWrites\":%llu,\"identifyCommands\":%llu,\"initParamsCommands\":%llu,"
		"\"readCommands\":%llu,\"writeCommands\":%llu,\"sectorsRead\":%llu,"
		"\"sectorsWritten\":%llu,\"timingReads\":%llu,\"timingWrites\":%llu},"
		"\"atapi\":{\"shared\":{\"mmioReads\":%llu,\"mmioWrites\":%llu,"
		"\"packetCommands\":%llu,\"identifyCommands\":%llu,\"read10Commands\":%llu,"
		"\"read12Commands\":%llu,\"blocksRead\":%llu},"
		"\"standalone\":{\"mmioReads\":%llu,\"mmioWrites\":%llu,"
		"\"packetCommands\":%llu,\"identifyCommands\":%llu,\"read10Commands\":%llu,"
		"\"read12Commands\":%llu,\"blocksRead\":%llu}},"
		"\"backend\":{\"observerArmed\":%s,\"expectedMask\":%u,\"qualifiedMask\":%u,"
		"\"readCalls\":%llu,\"writeCalls\":%llu,\"readBytes\":%llu,"
		"\"writeBytes\":%llu,\"readNs\":%llu,\"writeNs\":%llu,"
		"\"sources\":["
		"{\"name\":\"ata-primary\",\"generation\":%llu,\"readCalls\":%llu,\"writeCalls\":%llu,\"readBytes\":%llu,\"writeBytes\":%llu,\"readNs\":%llu,\"writeNs\":%llu,\"sequentialReads\":%llu,\"sequentialWrites\":%llu},"
		"{\"name\":\"ata-slave\",\"generation\":%llu,\"readCalls\":%llu,\"writeCalls\":%llu,\"readBytes\":%llu,\"writeBytes\":%llu,\"readNs\":%llu,\"writeNs\":%llu,\"sequentialReads\":%llu,\"sequentialWrites\":%llu},"
		"{\"name\":\"atapi-shared\",\"generation\":%llu,\"mediaGeneration\":%llu,\"readCalls\":%llu,\"writeCalls\":%llu,\"readBytes\":%llu,\"writeBytes\":%llu,\"readNs\":%llu,\"writeNs\":%llu,\"sequentialReads\":%llu,\"sequentialWrites\":%llu},"
		"{\"name\":\"atapi-standalone\",\"generation\":%llu,\"mediaGeneration\":%llu,\"readCalls\":%llu,\"writeCalls\":%llu,\"readBytes\":%llu,\"writeBytes\":%llu,\"readNs\":%llu,\"writeNs\":%llu,\"sequentialReads\":%llu,\"sequentialWrites\":%llu},"
		"{\"name\":\"classic-disk\",\"generation\":%llu,\"readCalls\":%llu,\"writeCalls\":%llu,\"readBytes\":%llu,\"writeBytes\":%llu,\"readNs\":%llu,\"writeNs\":%llu,\"sequentialReads\":%llu,\"sequentialWrites\":%llu}]}}",
		s.qualified ? "true" : "false", s.frozen ? "true" : "false",
		s.monotonic ? "true" : "false", s.guest_ticks,
		s.host_thread_cpu_clock_valid ? "true" : "false",
		(unsigned long long)s.host_thread_cpu_ns,
		(unsigned long long)kcall_total,
		(unsigned long long)s.kcall_slots[0], (unsigned long long)s.kcall_slots[1],
		(unsigned long long)s.kcall_slots[2], (unsigned long long)s.kcall_slots[3],
		(unsigned long long)s.kcall_slots[4], (unsigned long long)s.kcall_slots[5],
		(unsigned long long)s.kcall_slots[6], (unsigned long long)s.kcall_slots[7],
		(unsigned long long)s.kcall_slots[8], (unsigned long long)s.kcall_slots[9],
		(unsigned long long)s.kcall_slots[10], (unsigned long long)s.kcall_slots[11],
		(unsigned long long)s.kcall_slots[12], (unsigned long long)s.kcall_slots[13],
		(unsigned long long)s.kcall_slots[14], (unsigned long long)s.kcall_slots[15],
		(unsigned long long)s.kcall_slots[16],
		(unsigned long long)s.resume[0], (unsigned long long)s.resume[1],
		(unsigned long long)s.resume[2], (unsigned long long)s.resume[3],
		(unsigned long long)s.resume[4], (unsigned long long)s.resume[5],
		(unsigned long long)s.resume[6],
		(unsigned long long)s.reads, (unsigned long long)s.writes,
		(unsigned long long)s.identify_cmds, (unsigned long long)s.init_params_cmds,
		(unsigned long long)s.read_cmds, (unsigned long long)s.write_cmds,
		(unsigned long long)s.sectors_read, (unsigned long long)s.sectors_written,
		(unsigned long long)s.timing_reads, (unsigned long long)s.timing_writes,
		(unsigned long long)s.atapi_shared.mmio_reads,
		(unsigned long long)s.atapi_shared.mmio_writes,
		(unsigned long long)s.atapi_shared.packet_cmds,
		(unsigned long long)s.atapi_shared.identify_cmds,
		(unsigned long long)s.atapi_shared.read10_cmds,
		(unsigned long long)s.atapi_shared.read12_cmds,
		(unsigned long long)s.atapi_shared.blocks_read,
		(unsigned long long)s.atapi_standalone.mmio_reads,
		(unsigned long long)s.atapi_standalone.mmio_writes,
		(unsigned long long)s.atapi_standalone.packet_cmds,
		(unsigned long long)s.atapi_standalone.identify_cmds,
		(unsigned long long)s.atapi_standalone.read10_cmds,
		(unsigned long long)s.atapi_standalone.read12_cmds,
		(unsigned long long)s.atapi_standalone.blocks_read,
		s.backend_observer_armed ? "true" : "false",
		(unsigned)s.backend_expected_mask, (unsigned)s.backend_qualified_mask,
		(unsigned long long)backend_read_calls,
		(unsigned long long)backend_write_calls,
		(unsigned long long)backend_read_bytes,
		(unsigned long long)backend_write_bytes,
		(unsigned long long)backend_read_ns,
		(unsigned long long)backend_write_ns,
		#define NS_BACKEND_JSON_ARGS(i) \
		(unsigned long long)s.backend_generations[i], \
		(unsigned long long)s.backends[i].read_calls, (unsigned long long)s.backends[i].write_calls, \
		(unsigned long long)s.backends[i].read_bytes, (unsigned long long)s.backends[i].write_bytes, \
		(unsigned long long)s.backends[i].read_ns, (unsigned long long)s.backends[i].write_ns, \
		(unsigned long long)s.backends[i].sequential_reads, (unsigned long long)s.backends[i].sequential_writes
		NS_BACKEND_JSON_ARGS(0), NS_BACKEND_JSON_ARGS(1),
		(unsigned long long)s.backend_generations[2],
		(unsigned long long)s.atapi_shared_media_generation,
		(unsigned long long)s.backends[2].read_calls, (unsigned long long)s.backends[2].write_calls,
		(unsigned long long)s.backends[2].read_bytes, (unsigned long long)s.backends[2].write_bytes,
		(unsigned long long)s.backends[2].read_ns, (unsigned long long)s.backends[2].write_ns,
		(unsigned long long)s.backends[2].sequential_reads, (unsigned long long)s.backends[2].sequential_writes,
		(unsigned long long)s.backend_generations[3],
		(unsigned long long)s.atapi_standalone_media_generation,
		(unsigned long long)s.backends[3].read_calls, (unsigned long long)s.backends[3].write_calls,
		(unsigned long long)s.backends[3].read_bytes, (unsigned long long)s.backends[3].write_bytes,
		(unsigned long long)s.backends[3].read_ns, (unsigned long long)s.backends[3].write_ns,
		(unsigned long long)s.backends[3].sequential_reads, (unsigned long long)s.backends[3].sequential_writes,
		NS_BACKEND_JSON_ARGS(4));
		#undef NS_BACKEND_JSON_ARGS
}

#endif
