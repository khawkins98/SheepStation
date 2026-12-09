/* Portable C++11 unit test for access-time MMIO guest-PC attribution (#3161).
 *
 * Covers both halves of mmio_access_pc.h / mmio_bus.cpp:
 *  1. MMIOGuestPCSiteMap: exact multi-offset recording, out-of-order insertion,
 *     idempotent re-record, conflicting-PC ambiguity detection (never fabricates
 *     a PC), transaction truncate() rollback for discarded compiles, dynamic
 *     growth, and post-flush clear() / destroy().
 *  2. MMIOAccessPCScope / ns_device_access_guest_pc: outside-scope "none",
 *     exact per-route kinds ("fault", "thunk", "direct", "interp"), nested
 *     save/restore, and honest zero+kind on "ambiguous" / "unmapped".
 *
 * Build & run: make -C SheepShaver/src/machine test_mmio_access_pc && ./SheepShaver/src/machine/test_mmio_access_pc
 */
#include "mmio_access_pc.h"
#include "mmio_bus.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static int n_pass = 0;
#define CHECK(cond) do { assert(cond); n_pass++; } while (0)

static inline uintptr_t addr_of(const void *p) { return (uintptr_t)p; }

static void test_site_map_exact_and_offsets(void)
{
	MMIOGuestPCSiteMap map;

	uint32_t dummy_code[32] = {};
	uint32_t out_pc = 0xDEADBEEFu;

	// Empty map -> unmapped, out_guest_pc cleared to 0.
	CHECK(map.lookup(addr_of(&dummy_code[0]), &out_pc) == MMIO_SITE_PC_UNMAPPED);
	CHECK(out_pc == 0);
	CHECK(map.count() == 0);

	// Distinct host sites emitted for non-zero block offsets (+0, +8, +12),
	// plus an out-of-order insert at +4 to exercise binary-search insertion.
	CHECK(map.record(addr_of(&dummy_code[2]), 0x00F10000u));
	CHECK(map.record(addr_of(&dummy_code[5]), 0x00F10008u));
	CHECK(map.record(addr_of(&dummy_code[9]), 0x00F1000Cu));
	CHECK(map.record(addr_of(&dummy_code[3]), 0x00F10004u));
	CHECK(map.count() == 4);

	CHECK(map.lookup(addr_of(&dummy_code[2]), &out_pc) == MMIO_SITE_PC_EXACT && out_pc == 0x00F10000u);
	CHECK(map.lookup(addr_of(&dummy_code[3]), &out_pc) == MMIO_SITE_PC_EXACT && out_pc == 0x00F10004u);
	CHECK(map.lookup(addr_of(&dummy_code[5]), &out_pc) == MMIO_SITE_PC_EXACT && out_pc == 0x00F10008u);
	CHECK(map.lookup(addr_of(&dummy_code[9]), &out_pc) == MMIO_SITE_PC_EXACT && out_pc == 0x00F1000Cu);
	CHECK(map.lookup(addr_of(&dummy_code[6]), &out_pc) == MMIO_SITE_PC_UNMAPPED && out_pc == 0);

	// Idempotent re-record of the exact same (host_site, guest_pc) stays EXACT.
	CHECK(map.record(addr_of(&dummy_code[5]), 0x00F10008u));
	CHECK(map.count() == 4);
	CHECK(map.lookup(addr_of(&dummy_code[5]), &out_pc) == MMIO_SITE_PC_EXACT && out_pc == 0x00F10008u);

	// Conflicting guest PC at the same host site (interior + tail) becomes AMBIGUOUS and returns 0.
	CHECK(map.record(addr_of(&dummy_code[5]), 0x00F19998u));
	CHECK(map.lookup(addr_of(&dummy_code[5]), &out_pc) == MMIO_SITE_PC_AMBIGUOUS);
	CHECK(out_pc == 0);
	CHECK(map.record(addr_of(&dummy_code[9]), 0x00F18888u));
	CHECK(map.lookup(addr_of(&dummy_code[9]), &out_pc) == MMIO_SITE_PC_AMBIGUOUS);
	CHECK(out_pc == 0);
	// Subsequent record (even matching original PC) never clears AMBIGUOUS.
	CHECK(map.record(addr_of(&dummy_code[5]), 0x00F10008u));
	CHECK(map.lookup(addr_of(&dummy_code[5]), &out_pc) == MMIO_SITE_PC_AMBIGUOUS);
	CHECK(out_pc == 0);
	// Other sites are unaffected.
	CHECK(map.lookup(addr_of(&dummy_code[2]), &out_pc) == MMIO_SITE_PC_EXACT && out_pc == 0x00F10000u);

	// Zero address safety.
	CHECK(map.lookup(0, &out_pc) == MMIO_SITE_PC_UNMAPPED && out_pc == 0);
	CHECK(!map.record(0, 0x12345678u));
	CHECK(map.count() == 4);

	map.destroy();
}

static void test_site_map_truncate_rollback(void)
{
	MMIOGuestPCSiteMap map;

	uint32_t dummy_code[32] = {};
	uint32_t out_pc = 0;

	// Committed block 1.
	CHECK(map.record(addr_of(&dummy_code[1]), 0x00A00008u));
	const size_t mark = map.count();

	// Aborted block 2 writes two sites, then rolls back via truncate(mark).
	CHECK(map.record(addr_of(&dummy_code[4]), 0x00B00004u));
	CHECK(map.record(addr_of(&dummy_code[7]), 0x00B0000Cu));
	CHECK(map.count() == 3);
	map.truncate(mark);
	CHECK(map.count() == 1);

	CHECK(map.lookup(addr_of(&dummy_code[1]), &out_pc) == MMIO_SITE_PC_EXACT && out_pc == 0x00A00008u);
	CHECK(map.lookup(addr_of(&dummy_code[4]), &out_pc) == MMIO_SITE_PC_UNMAPPED && out_pc == 0);
	CHECK(map.lookup(addr_of(&dummy_code[7]), &out_pc) == MMIO_SITE_PC_UNMAPPED && out_pc == 0);

	// Subsequent block reusing dummy_code[4] with a new PC records cleanly as EXACT.
	CHECK(map.record(addr_of(&dummy_code[4]), 0x00C00010u));
	CHECK(map.lookup(addr_of(&dummy_code[4]), &out_pc) == MMIO_SITE_PC_EXACT && out_pc == 0x00C00010u);

	map.destroy();
}

static void test_site_map_staged_tx(void)
{
	MMIOGuestPCSiteMap map;

	uint32_t dummy_code[32] = {};
	uint32_t out_pc = 0;

	// Staged monotonic appends remain hidden until publish().
	CHECK(map.record_staged(addr_of(&dummy_code[1]), 0x00D00000u));
	CHECK(map.record_staged(addr_of(&dummy_code[3]), 0x00D00004u));
	CHECK(map.count() == 0);
	CHECK(map.staged_count() == 2);
	CHECK(map.lookup(addr_of(&dummy_code[1]), &out_pc) == MMIO_SITE_PC_UNMAPPED && out_pc == 0);

	map.publish();
	CHECK(map.count() == 2);
	CHECK(map.staged_count() == 2);
	CHECK(map.lookup(addr_of(&dummy_code[1]), &out_pc) == MMIO_SITE_PC_EXACT && out_pc == 0x00D00000u);
	CHECK(map.lookup(addr_of(&dummy_code[3]), &out_pc) == MMIO_SITE_PC_EXACT && out_pc == 0x00D00004u);

	// Aborted staged batch rolls back without perturbing published entries.
	const size_t mark = map.staged_count();
	CHECK(map.record_staged(addr_of(&dummy_code[6]), 0x00E00000u));
	CHECK(map.record_staged(addr_of(&dummy_code[8]), 0x00E00008u));
	CHECK(map.count() == 2);
	CHECK(map.staged_count() == 4);
	map.truncate(mark);
	CHECK(map.count() == 2);
	CHECK(map.staged_count() == 2);
	CHECK(map.lookup(addr_of(&dummy_code[6]), &out_pc) == MMIO_SITE_PC_UNMAPPED && out_pc == 0);

	// Reusing rolled-back host addresses in a new staged tx + out-of-order + conflict.
	CHECK(map.record_staged(addr_of(&dummy_code[6]), 0x00F00000u));
	CHECK(map.record_staged(addr_of(&dummy_code[9]), 0x00F0000Cu));
	CHECK(map.record_staged(addr_of(&dummy_code[7]), 0x00F00004u));
	CHECK(map.record_staged(addr_of(&dummy_code[9]), 0x00F0999Cu));
	map.publish();
	CHECK(map.count() == 5);
	CHECK(map.lookup(addr_of(&dummy_code[6]), &out_pc) == MMIO_SITE_PC_EXACT && out_pc == 0x00F00000u);
	CHECK(map.lookup(addr_of(&dummy_code[7]), &out_pc) == MMIO_SITE_PC_EXACT && out_pc == 0x00F00004u);
	CHECK(map.lookup(addr_of(&dummy_code[9]), &out_pc) == MMIO_SITE_PC_AMBIGUOUS && out_pc == 0);

	map.destroy();
}

static void test_site_map_growth_and_flush(void)
{
	MMIOGuestPCSiteMap map;

	// Exceed kInitialCapacity (16384) to actually exercise realloc() doubling.
	static const uint32_t kBulkCount = 20000u;
	static uint32_t bulk_code[kBulkCount];
	CHECK(kBulkCount > MMIOGuestPCSiteMap::kInitialCapacity);
	for (uint32_t i = 0; i < kBulkCount; i++)
		CHECK(map.record(addr_of(&bulk_code[i]), 0x01000000u + (i << 2)));
	CHECK(map.count() == kBulkCount);
	CHECK(map.capacity() > MMIOGuestPCSiteMap::kInitialCapacity);

	for (uint32_t i = 0; i < kBulkCount; i++) {
		uint32_t got = 0;
		CHECK(map.lookup(addr_of(&bulk_code[i]), &got) == MMIO_SITE_PC_EXACT);
		CHECK(got == (0x01000000u + (i << 2)));
	}

	// Simulate cache flush: clear() drops all pre-flush sites.
	map.clear();
	CHECK(map.count() == 0);
	for (uint32_t i = 0; i < kBulkCount; i += 97) {
		uint32_t got = 0xFFFFFFFFu;
		CHECK(map.lookup(addr_of(&bulk_code[i]), &got) == MMIO_SITE_PC_UNMAPPED);
		CHECK(got == 0);
	}

	// Post-flush recompile at the same host address with a new guest PC.
	CHECK(map.record(addr_of(&bulk_code[0]), 0x0200000Cu));
	uint32_t got = 0;
	CHECK(map.lookup(addr_of(&bulk_code[0]), &got) == MMIO_SITE_PC_EXACT);
	CHECK(got == 0x0200000Cu);

	map.destroy();
	CHECK(map.count() == 0);
	CHECK(map.capacity() == 0);
	CHECK(map.lookup(addr_of(&bulk_code[0]), &got) == MMIO_SITE_PC_UNMAPPED && got == 0);
}

static void test_access_pc_scopes(void)
{
	const char *kind = NULL;

	// Outside any MMIO dispatch scope -> 0, "none".
	CHECK(ns_device_access_guest_pc(&kind) == 0);
	CHECK(kind != NULL && strcmp(kind, "none") == 0);
	CHECK(ns_device_access_guest_pc(NULL) == 0);

	// Single scope across each route kind.
	const char *routes[4] = { "fault", "thunk", "direct", "interp" };
	for (int i = 0; i < 4; i++) {
		const uint32_t want = 0x00F10008u + (uint32_t)(i * 4);
		MMIOAccessPCScope scope(want, routes[i]);
		kind = NULL;
		CHECK(ns_device_access_guest_pc(&kind) == want);
		CHECK(kind != NULL && strcmp(kind, routes[i]) == 0);
	}
	CHECK(ns_device_access_guest_pc(&kind) == 0 && strcmp(kind, "none") == 0);

	// Nested scope saves and restores outer scope, including ambiguous/unmapped inner.
	{
		MMIOAccessPCScope outer(0x00F1200Cu, "direct");
		CHECK(ns_device_access_guest_pc(&kind) == 0x00F1200Cu && strcmp(kind, "direct") == 0);
		{
			MMIOAccessPCScope inner(0u, "ambiguous");
			CHECK(ns_device_access_guest_pc(&kind) == 0 && strcmp(kind, "ambiguous") == 0);
		}
		CHECK(ns_device_access_guest_pc(&kind) == 0x00F1200Cu && strcmp(kind, "direct") == 0);
		{
			MMIOAccessPCScope inner2(0u, "unmapped");
			CHECK(ns_device_access_guest_pc(&kind) == 0 && strcmp(kind, "unmapped") == 0);
		}
		CHECK(ns_device_access_guest_pc(&kind) == 0x00F1200Cu && strcmp(kind, "direct") == 0);
	}
	CHECK(ns_device_access_guest_pc(&kind) == 0 && strcmp(kind, "none") == 0);
}

int main(void)
{
	test_site_map_exact_and_offsets();
	test_site_map_truncate_rollback();
	test_site_map_staged_tx();
	test_site_map_growth_and_flush();
	test_access_pc_scopes();
	printf("RESULT: ALL PASS (%d checks)\n", n_pass);
	return 0;
}
