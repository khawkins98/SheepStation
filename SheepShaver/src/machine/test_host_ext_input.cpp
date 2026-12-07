#include "host_ext_input.hpp"

#include <stdio.h>
#include <pthread.h>
#include <sched.h>

using newsheep::HostExtInputLatch;
using newsheep::HostExtInputReceipt;

struct ThreadCase {
	HostExtInputLatch input;
	uint32_t payload;
	bool ok;
};

static void *publish_one(void *opaque)
{
	ThreadCase *c = static_cast<ThreadCase *>(opaque);
	c->payload = 0x68ffe374u;
	c->ok = c->input.assert_edge().valid();
	return NULL;
}

struct ProducerCase {
	HostExtInputLatch *input;
	unsigned count;
};

static void *publish_many(void *opaque)
{
	ProducerCase *c = static_cast<ProducerCase *>(opaque);
	for (unsigned i = 0; i < c->count; ++i) {
		while (!c->input->assert_edge().valid())
			sched_yield();
	}
	return NULL;
}

#define CHECK(x) do { if (!(x)) { \
	fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #x); \
	return 1; \
} } while (0)

int main()
{
	HostExtInputLatch input;
	CHECK(!input.acquire_pending().valid());

	const HostExtInputReceipt first = input.assert_edge();
	CHECK(first.valid());
	CHECK(input.acquire_pending().generation == first.generation);
	/* Held level and deferred delivery retain one exact receipt. */
	CHECK(!input.assert_edge().valid());
	CHECK(input.acquire_pending().generation == first.generation);

	/* A fabricated/stale receipt cannot retire the live input. */
	CHECK(!input.consume(HostExtInputReceipt(first.generation + 1)));
	CHECK(input.acquire_pending().generation == first.generation);
	CHECK(input.consume(first));
	CHECK(!input.acquire_pending().valid());
	CHECK(!input.consume(first));                 // duplicate consume

	const HostExtInputReceipt second = input.assert_edge();
	CHECK(second.valid());
	CHECK(second.generation > first.generation); // monotonic, never recycled
	CHECK(!input.consume(first));                 // stale prior generation
	CHECK(input.acquire_pending().generation == second.generation);
	CHECK(input.deassert());
	CHECK(!input.acquire_pending().valid());
	CHECK(!input.deassert());

	/* The producer's ordinary writes become visible with the acquired receipt.
	 * This is the same release/acquire handoff used by device and CPU threads. */
	ThreadCase threaded = { HostExtInputLatch(), 0, false };
	pthread_t producer;
	CHECK(pthread_create(&producer, NULL, publish_one, &threaded) == 0);
	HostExtInputReceipt published;
	while (!(published = threaded.input.acquire_pending()).valid())
		sched_yield();
	CHECK(threaded.payload == 0x68ffe374u);
	/* Model integration ordering: it remains pending through architectural
	 * apply, and only that exact CPU-held receipt may retire it afterward. */
	CHECK(threaded.input.acquire_pending().generation == published.generation);
	CHECK(threaded.input.consume(published));
	CHECK(pthread_join(producer, NULL) == 0);
	CHECK(threaded.ok);

	/* Regression for reserve/publish ABA: racing producers must never let an
	 * older reserved generation appear after a newer receipt was consumed. */
	HostExtInputLatch raced;
	static const unsigned kProducers = 4;
	static const unsigned kPerProducer = 500;
	pthread_t producers[kProducers];
	ProducerCase producer_case = { &raced, kPerProducer };
	for (unsigned i = 0; i < kProducers; ++i)
		CHECK(pthread_create(&producers[i], NULL, publish_many, &producer_case) == 0);
	uint64_t last_generation = 0;
	for (unsigned seen = 0; seen < kProducers * kPerProducer; ++seen) {
		HostExtInputReceipt receipt;
		while (!(receipt = raced.acquire_pending()).valid())
			sched_yield();
		CHECK(receipt.generation > last_generation);
		CHECK(raced.consume(receipt));
		last_generation = receipt.generation;
	}
	for (unsigned i = 0; i < kProducers; ++i)
		CHECK(pthread_join(producers[i], NULL) == 0);
	CHECK(!raced.acquire_pending().valid());

	puts("host_ext_input: PASS");
	return 0;
}
