/*
 *  test_obs_ring.cpp - unit gate for the off-thread observer ring (#911)
 *
 *  The facility's whole justification is that an observer can hand work off
 *  without losing it silently, so the loss accounting is tested as hard as the
 *  happy path: a full ring must DROP AND COUNT, never block and never discard
 *  quietly. An absence in a sink's output is a measured zero only when
 *  obs_ring_dropped() is also zero, and S3 pins exactly that.
 */

#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <atomic>

#include "obs_ring.h"

#define KIND_A  1u
#define KIND_B  2u
#define KIND_C  3u

static int failures = 0;

static void check(bool ok, const char *what)
{
	if (!ok) {
		printf("  FAIL: %s\n", what);
		failures++;
	}
}

/* ---------------------------------------------------------------- sinks --- */

struct Collector {
	std::atomic<uint32_t> count;
	std::atomic<uint32_t> bad_payload;
	std::atomic<uint64_t> sum;
	Collector() : count(0), bad_payload(0), sum(0) {}
};

/* Payload convention: a uint32 sequence number followed by `n` bytes each equal
 * to (seq & 0xff). That lets the sink verify the payload was copied whole and
 * was not torn by the producer running concurrently. */
static void collect(uint32_t kind, const void *payload, uint32_t bytes, void *ctx)
{
	Collector *c = (Collector *)ctx;
	(void)kind;
	if (bytes < sizeof(uint32_t)) {
		c->bad_payload.fetch_add(1);
		return;
	}
	uint32_t seq;
	memcpy(&seq, payload, sizeof(seq));
	const uint8_t want = (uint8_t)(seq & 0xffu);
	const uint8_t *body = (const uint8_t *)payload + sizeof(uint32_t);
	for (uint32_t i = 0; i < bytes - sizeof(uint32_t); ++i) {
		if (body[i] != want) {
			c->bad_payload.fetch_add(1);
			return;
		}
	}
	c->count.fetch_add(1);
	c->sum.fetch_add(seq);
}

static bool publish_seq(uint32_t kind, uint32_t seq, uint32_t body_bytes)
{
	uint8_t buf[512];
	if (body_bytes + sizeof(uint32_t) > sizeof(buf))
		return false;
	memcpy(buf, &seq, sizeof(seq));
	memset(buf + sizeof(uint32_t), (int)(seq & 0xffu), body_bytes);
	return obs_ring_publish(kind, buf, (uint32_t)(body_bytes + sizeof(uint32_t)));
}

/* Wait until the consumer has caught up, with a bounded deadline so a hang is a
 * loud failure rather than a stuck suite. */
static bool wait_consumed(uint64_t target, int timeout_ms)
{
	for (int i = 0; i < timeout_ms * 10; ++i) {
		if (obs_ring_consumed() >= target)
			return true;
		usleep(100);
	}
	return false;
}

/* ------------------------------------------------------------------ S1 --- */
/* Every published record reaches its sink, with its payload intact. */

static void s1_roundtrip(void)
{
	printf("[S1] publish -> consumer -> sink roundtrip\n");
	Collector c;
	check(obs_ring_init(64 * 1024), "S1 init");
	check(obs_ring_register(KIND_A, collect, &c), "S1 register");
	check(!obs_ring_register(KIND_A, collect, &c), "S1 duplicate kind refused");
	check(!obs_ring_active(), "S1 not active before start");
	check(obs_ring_start(), "S1 start");
	check(obs_ring_active(), "S1 active after start");

	const uint32_t N = 500;
	uint64_t expect_sum = 0;
	for (uint32_t i = 0; i < N; ++i) {
		check(publish_seq(KIND_A, i, 32), "S1 publish");
		expect_sum += i;
	}
	check(wait_consumed(N, 2000), "S1 consumer drained in time");
	obs_ring_stop();

	check(c.count.load() == N, "S1 all records delivered");
	check(c.bad_payload.load() == 0, "S1 no torn payloads");
	check(c.sum.load() == expect_sum, "S1 payload contents exact");
	check(obs_ring_published() == N, "S1 published count");
	check(obs_ring_dropped() == 0, "S1 lossless");
	obs_ring_report("S1");
	obs_ring_shutdown();
}

/* ------------------------------------------------------------------ S2 --- */
/* Wraparound: many small records through a small ring must survive the
 * end-of-buffer filler path. This is the case that would silently corrupt if
 * a record were ever allowed to straddle the physical end. */

static void s2_wraparound(void)
{
	printf("[S2] wraparound with end-of-buffer filler\n");
	Collector c;
	check(obs_ring_init(4096), "S2 init");
	check(obs_ring_register(KIND_B, collect, &c), "S2 register");
	check(obs_ring_start(), "S2 start");

	/* 40 bytes payload -> 48-byte step; 4 KiB holds ~85, so 4000 records wrap
	 * the buffer ~47 times. Publish with a slow hand so the consumer keeps up
	 * and the ring stays non-full: this test is about correctness across the
	 * wrap, not about drops (S3 owns those). */
	const uint32_t N = 4000;
	uint32_t sent = 0;
	for (uint32_t i = 0; i < N; ++i) {
		while (!publish_seq(KIND_B, i, 36))
			usleep(50);              /* ring momentarily full; retry */
		sent++;
	}
	check(wait_consumed(sent, 5000), "S2 consumer drained in time");
	obs_ring_stop();

	check(c.count.load() == sent, "S2 all records survived the wrap");
	check(c.bad_payload.load() == 0, "S2 no torn payloads across wrap");
	check(obs_ring_high_water() <= 4096u, "S2 high water within capacity");
	obs_ring_report("S2");
	obs_ring_shutdown();
}

/* ------------------------------------------------------------------ S3 --- */
/* A full ring drops and COUNTS. No consumer is started, so the ring can only
 * fill; the point is that publish() refuses rather than blocking, and that the
 * refusal is visible in the counters. */

static void s3_drop_is_counted_never_silent(void)
{
	printf("[S3] full ring drops, counts, and never blocks\n");
	check(obs_ring_init(4096), "S3 init");
	check(obs_ring_register(KIND_C, collect, NULL), "S3 register");
	/* deliberately no obs_ring_start() */

	uint32_t accepted = 0, refused = 0;
	for (uint32_t i = 0; i < 1000; ++i) {
		if (publish_seq(KIND_C, i, 60))
			accepted++;
		else
			refused++;
	}
	check(accepted > 0, "S3 some records accepted before full");
	check(refused > 0, "S3 ring filled and began refusing");
	check(accepted + refused == 1000u, "S3 every attempt accounted");
	check(obs_ring_published() == accepted, "S3 published == accepted");
	check(obs_ring_dropped() == refused, "S3 dropped == refused");
	check(obs_ring_dropped_bytes() > 0, "S3 dropped bytes recorded");
	check(obs_ring_consumed() == 0, "S3 nothing consumed without a consumer");

	/* The load-bearing claim: a zero in a sink's output is only a measured zero
	 * when dropped is also zero. Here it is emphatically not. */
	check(obs_ring_dropped() != 0, "S3 loss is visible to the reader");
	obs_ring_report("S3");
	obs_ring_shutdown();
}

/* ------------------------------------------------------------------ S4 --- */
/* Oversized and unrouted records are refused/counted rather than delivered. */

static void s4_refusals(void)
{
	printf("[S4] oversized refused; unrouted kinds counted\n");
	Collector c;
	check(obs_ring_init(64 * 1024), "S4 init");
	check(obs_ring_register(KIND_A, collect, &c), "S4 register");
	check(obs_ring_start(), "S4 start");

	static uint8_t big[OBS_RING_MAX_PAYLOAD + 16];
	memset(big, 0xab, sizeof(big));
	check(!obs_ring_publish(KIND_A, big, (uint32_t)sizeof(big)),
	      "S4 oversized payload refused");
	check(obs_ring_dropped() == 1, "S4 oversized counted as a drop");

	/* KIND_B has no sink registered here. */
	check(publish_seq(KIND_B, 7, 8), "S4 unrouted kind still accepted");
	for (int i = 0; i < 200 && obs_ring_unrouted() == 0; ++i)
		usleep(500);
	check(obs_ring_unrouted() == 1, "S4 unrouted record counted, not delivered");
	check(c.count.load() == 0, "S4 wrong sink never invoked");

	obs_ring_stop();
	obs_ring_report("S4");
	obs_ring_shutdown();
}

/* ------------------------------------------------------------------ S5 --- */
/* The producer's cost must not depend on the sink's cost. A deliberately slow
 * sink (the thing this facility exists to move off the hot path) must not make
 * publish() slower -- it may cause drops, which is the designed trade. */

struct SlowCtx { std::atomic<uint32_t> seen; SlowCtx() : seen(0) {} };

static void slow_sink(uint32_t, const void *, uint32_t, void *ctx)
{
	usleep(200);                        /* stand-in for an expensive derivation */
	((SlowCtx *)ctx)->seen.fetch_add(1);
}

static void s5_producer_cost_independent_of_sink(void)
{
	printf("[S5] slow sink does not block the producer\n");
	SlowCtx sc;
	check(obs_ring_init(64 * 1024), "S5 init");
	check(obs_ring_register(KIND_A, slow_sink, &sc), "S5 register");
	check(obs_ring_start(), "S5 start");

	/* 200 publishes against a 200us sink: a blocking design would need ~40ms of
	 * producer time. Assert only the qualitative property -- publish() returns
	 * without waiting on the sink -- because wall-clock thresholds in a unit
	 * test are exactly the kind of measurement this repo distrusts. */
	uint32_t accepted = 0;
	for (uint32_t i = 0; i < 200; ++i)
		if (publish_seq(KIND_A, i, 16))
			accepted++;

	const uint32_t seen_immediately = sc.seen.load();
	check(seen_immediately < accepted,
	      "S5 producer ran ahead of the sink (work really is deferred)");

	obs_ring_stop();                    /* drains before joining */
	check(sc.seen.load() == accepted, "S5 stop() drained every accepted record");
	check(obs_ring_consumed() == accepted, "S5 consumed == accepted");
	obs_ring_report("S5");
	obs_ring_shutdown();
}

/* ------------------------------------------------------------------ S6 --- */
/* Publishing with no ring at all is refused and counted, not a crash. A
 * diagnostic must never take down the boot it observes. */

static void s6_uninitialised_is_safe(void)
{
	printf("[S6] uninitialised ring refuses safely\n");
	check(!obs_ring_publish(KIND_A, "x", 1), "S6 publish without init refused");
	check(!obs_ring_start(), "S6 start without init refused");
	obs_ring_stop();                    /* must be a no-op, not a crash */
	obs_ring_shutdown();                /* must be a no-op, not a crash */
	printf("  (survived without a ring)\n");
}

int main(void)
{
	printf("=== obs_ring unit gate (#911) ===\n");
	s1_roundtrip();
	s2_wraparound();
	s3_drop_is_counted_never_silent();
	s4_refusals();
	s5_producer_cost_independent_of_sink();
	s6_uninitialised_is_safe();

	if (failures == 0) {
		printf("=== PASS ===\n");
		return 0;
	}
	printf("=== FAIL (%d) ===\n", failures);
	return 1;
}
