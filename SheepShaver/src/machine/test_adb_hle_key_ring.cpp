/*
 *  test_adb_hle_key_ring.cpp - #2502 legacy HLE ADB key ring: order, refusal on full,
 *  lost key-up accounting, conservation, and a locked two-thread producer/consumer run.
 *
 *  The pre-#2502 ring had no full check, so the 17th pending event made the ring read
 *  as empty and lost all 16. The overflow cases below are the regression for that.
 */
#include "adb_hle_key_ring.h"
#include <assert.h>
#include <initializer_list>  // brace-list range-for below; libstdc++ does not include it transitively (CI Linux)
#include <stdio.h>
#include <string.h>
#include <mutex>
#include <thread>

static int n_pass = 0;
#define CHECK(cond) do { assert(cond); n_pass++; } while (0)

int main()
{
	ADBHleKeyRing r;
	memset(&r, 0, sizeof r);
	uint8_t code = 0;

	// Empty ring pops nothing and is conserved.
	CHECK(!adb_hle_key_ring_pop(&r, &code));
	CHECK(adb_hle_key_ring_conserved(&r));

	// FIFO order through a wrap.
	for (int round = 0; round < 3; round++) {
		for (uint8_t c = 0; c < 10; c++)
			CHECK(adb_hle_key_ring_push(&r, (uint8_t)(c + round)));
		for (uint8_t c = 0; c < 10; c++) {
			CHECK(adb_hle_key_ring_pop(&r, &code));
			CHECK(code == (uint8_t)(c + round));
		}
	}
	CHECK(adb_hle_key_ring_conserved(&r));

	// Capacity is SIZE-1; the next push is refused and nothing already queued is lost.
	memset(&r, 0, sizeof r);
	for (int i = 0; i < ADB_HLE_KEY_RING_SIZE - 1; i++)
		CHECK(adb_hle_key_ring_push(&r, (uint8_t)i));
	CHECK(adb_hle_key_ring_pending(&r) == ADB_HLE_KEY_RING_SIZE - 1);
	CHECK(r.peak == ADB_HLE_KEY_RING_SIZE - 1);
	CHECK(!adb_hle_key_ring_push(&r, 0x37));		// Command down refused
	CHECK(!adb_hle_key_ring_push(&r, 0x37 | 0x80));	// Command up refused
	CHECK(r.overflow == 2 && r.lost_up == 1);
	CHECK(adb_hle_key_ring_pending(&r) == ADB_HLE_KEY_RING_SIZE - 1);
	for (int i = 0; i < ADB_HLE_KEY_RING_SIZE - 1; i++) {
		CHECK(adb_hle_key_ring_pop(&r, &code));
		CHECK(code == (uint8_t)i);
	}
	CHECK(!adb_hle_key_ring_pop(&r, &code));
	CHECK(adb_hle_key_ring_conserved(&r));

	// #2502 offer(): a key-up is deferred, never dropped, and keeps its place ahead of
	// later events; a key-down behind owed key-ups is refused (a missed keystroke).
	{
		ADBHleKeyRing q;
		ADBOwedKeyUps owed;
		memset(&q, 0, sizeof q);
		memset(&owed, 0, sizeof owed);
		for (int i = 0; i < ADB_HLE_KEY_RING_SIZE - 1; i++)
			CHECK(adb_hle_key_ring_offer(&q, &owed, 0x00));		// fill with 'a' downs
		CHECK(adb_hle_key_ring_full(&q));
		CHECK(adb_hle_key_ring_offer(&q, &owed, 0x37 | 0x80));		// Command up: owed
		CHECK(owed.count == 1 && owed.deferred == 1 && q.lost_up == 0);
		CHECK(adb_hle_key_ring_offer(&q, &owed, 0x37 | 0x80));		// again: coalesced
		CHECK(owed.count == 1 && owed.coalesced == 1);
		CHECK(!adb_hle_key_ring_offer(&q, &owed, 0x37));		// Command down: refused
		CHECK(q.overflow == 1);
		CHECK(adb_hle_key_ring_pop(&q, &code) && code == 0x00);	// consumer frees a slot
		adb_hle_key_ring_refill(&q, &owed);
		CHECK(owed.count == 0 && owed.flushed == 1);
		CHECK(adb_hle_key_ring_full(&q));			// the flushed up refilled it
		CHECK(adb_hle_key_ring_offer(&q, &owed, 0x3a | 0x80));		// Option up: owed
		CHECK(owed.count == 1);
		uint8_t last = 0;
		while (adb_hle_key_ring_pop(&q, &code)) {
			last = code;
			adb_hle_key_ring_refill(&q, &owed);
		}
		CHECK(last == (0x3a | 0x80));		// owed Option up delivered last, after Command up
		CHECK(owed.count == 0 && owed.deferred == owed.flushed + owed.coalesced);
		CHECK(q.lost_up == 0 && adb_hle_key_ring_conserved(&q));
	}

	// The 28-edge golden burst (#2502: a, Shift-a, Ctrl-a, Option-a, Cmd-a, four arrows down
	// then up) fits the ring with no consumer running at all.
	{
		ADBHleKeyRing q;
		ADBOwedKeyUps owed;
		memset(&q, 0, sizeof q);
		memset(&owed, 0, sizeof owed);
		const uint8_t burst[] = {0x00, 0x80, 0x38, 0x00, 0xb8, 0x80, 0x36, 0x00, 0xb6, 0x80,
		                         0x3a, 0x00, 0xba, 0x80, 0x37, 0x00, 0x80, 0xb7,
		                         0x3b, 0x3e, 0x3c, 0x3d, 0xbb, 0xbe, 0xbc, 0xbd, 0x38, 0xb8};
		for (uint8_t ev : burst)
			CHECK(adb_hle_key_ring_offer(&q, &owed, ev));
		CHECK(q.overflow == 0 && owed.deferred == 0);
		CHECK(adb_hle_key_ring_pending(&q) == sizeof burst);
	}

	// Two threads under one lock, as adb.cpp uses mouse_lock: every key-down/key-up pair
	// arrives exactly once and in order when the producer retries a refused push.
	memset(&r, 0, sizeof r);
	std::mutex lock;
	const int pairs = 20000;
	std::thread producer([&] {
		for (int i = 0; i < pairs; i++) {
			const uint8_t key = (uint8_t)(i % 0x7f);
			for (uint8_t ev : {key, (uint8_t)(key | 0x80)}) {
				for (;;) {
					std::lock_guard<std::mutex> g(lock);
					if (adb_hle_key_ring_push(&r, ev))
						break;
				}
			}
		}
	});
	int seen = 0;
	bool ordered = true;
	while (seen < pairs * 2) {
		uint8_t ev;
		bool got;
		{
			std::lock_guard<std::mutex> g(lock);
			got = adb_hle_key_ring_pop(&r, &ev);
		}
		if (!got)
			continue;
		const int i = seen / 2;
		const uint8_t key = (uint8_t)(i % 0x7f);
		if (ev != ((seen & 1) ? (uint8_t)(key | 0x80) : key))
			ordered = false;
		seen++;
	}
	producer.join();
	CHECK(ordered);
	CHECK(r.delivered == (uint64_t)pairs * 2);
	CHECK(r.enqueued == (uint64_t)pairs * 2);
	CHECK(adb_hle_key_ring_conserved(&r));

	printf("test_adb_hle_key_ring: %d checks passed\n", n_pass);
	return 0;
}
