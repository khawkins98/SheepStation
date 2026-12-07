/*
 *  obs_ring.cpp - bounded observer ring with an off-thread consumer (#911)
 *
 *  See obs_ring.h for the contract and for why the producer does no signalling.
 *
 *  Layout. One byte buffer of power-of-two capacity, addressed by two free-running
 *  64-bit counters: `s_head` (producer, bytes ever written) and `s_tail` (consumer,
 *  bytes ever read). Resident bytes are head - tail, which is correct across
 *  wraparound without a separate "full" flag because the counters never wrap in
 *  any realistic run.
 *
 *  Records are [uint32 kind][uint32 bytes][payload][pad to 8]. A record is always
 *  written contiguously: if it would straddle the physical end of the buffer, the
 *  producer first writes an OBS_KIND_PAD filler covering the remainder so the
 *  consumer can skip it. That costs a little capacity and buys a consumer that
 *  never has to reassemble a split payload.
 *
 *  Ordering. The producer fills the record, then publishes it with ONE
 *  release-store to s_head. The consumer acquire-loads s_head, so every byte of a
 *  record it can see is already written. Symmetrically the consumer release-stores
 *  s_tail and the producer acquire-loads it to compute free space. That pair of
 *  edges is the entire synchronisation; there is no mutex on the hot path.
 */

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <atomic>

#include "obs_ring.h"

#define OBS_HDR_BYTES   8u              /* kind + bytes */
#define OBS_ALIGN       8u
#define OBS_MIN_CAP     (4u * 1024u)
#define OBS_MAX_SINKS   32u

namespace {

struct SinkEntry {
	uint32_t     kind;
	obs_sink_fn  fn;
	void        *ctx;
};

uint8_t  *s_buf      = NULL;
uint32_t  s_cap      = 0;               /* power of two */
uint32_t  s_mask     = 0;

/* Producer-owned / consumer-owned cursors. Only these two are on the hot path. */
std::atomic<uint64_t> s_head(0);
std::atomic<uint64_t> s_tail(0);

/* Counters. Producer-side ones are plain (single producer); consumer-side ones
 * are written only by the consumer. Both are read by reporters after stop(). */
std::atomic<uint64_t> s_published(0);
std::atomic<uint64_t> s_consumed(0);
std::atomic<uint64_t> s_dropped(0);
std::atomic<uint64_t> s_dropped_bytes(0);
std::atomic<uint64_t> s_unrouted(0);
std::atomic<uint32_t> s_high_water(0);

SinkEntry s_sinks[OBS_MAX_SINKS];
uint32_t  s_sink_count = 0;

pthread_t          s_thread;
std::atomic<bool>  s_running(false);
std::atomic<bool>  s_stop_requested(false);

inline uint32_t round_up(uint32_t v, uint32_t a)
{
	return (v + (a - 1u)) & ~(a - 1u);
}

uint32_t round_pow2(uint32_t v)
{
	uint32_t p = OBS_MIN_CAP;
	while (p < v && p < (1u << 30))
		p <<= 1;
	return p;
}

const SinkEntry *find_sink(uint32_t kind)
{
	for (uint32_t i = 0; i < s_sink_count; ++i)
		if (s_sinks[i].kind == kind)
			return &s_sinks[i];
	return NULL;
}

/* Write one record's header+payload at the given absolute offset. Caller has
 * already proven the record fits contiguously and that space is free. */
void write_record(uint64_t at, uint32_t kind, const void *payload, uint32_t bytes)
{
	uint32_t off = (uint32_t)(at & s_mask);
	uint32_t hdr[2] = { kind, bytes };
	memcpy(s_buf + off, hdr, OBS_HDR_BYTES);
	if (bytes != 0u && payload != NULL)
		memcpy(s_buf + off + OBS_HDR_BYTES, payload, bytes);
}

/* Deliver every complete record currently visible. Returns records delivered. */
uint32_t drain_once(void)
{
	uint32_t delivered = 0;
	for (;;) {
		const uint64_t head = s_head.load(std::memory_order_acquire);
		uint64_t tail = s_tail.load(std::memory_order_relaxed);
		if (tail >= head)
			break;

		const uint32_t off = (uint32_t)(tail & s_mask);
		uint32_t hdr[2];
		memcpy(hdr, s_buf + off, OBS_HDR_BYTES);
		const uint32_t kind  = hdr[0];
		const uint32_t bytes = hdr[1];
		const uint32_t step  = round_up(OBS_HDR_BYTES + bytes, OBS_ALIGN);

		if (kind != OBS_KIND_PAD) {
			const SinkEntry *sink = find_sink(kind);
			if (sink != NULL)
				sink->fn(kind, s_buf + off + OBS_HDR_BYTES, bytes, sink->ctx);
			else
				s_unrouted.fetch_add(1, std::memory_order_relaxed);
			s_consumed.fetch_add(1, std::memory_order_relaxed);
			delivered++;
		}

		/* Release the space only after the sink has finished reading it. */
		s_tail.store(tail + step, std::memory_order_release);
	}
	return delivered;
}

void *consumer_main(void *)
{
	/* Poll. An idle backoff keeps a quiet ring off the CPU without ever
	 * requiring the producer to signal. */
	struct timespec idle;
	idle.tv_sec  = 0;
	idle.tv_nsec = 200 * 1000;          /* 200us */

	while (!s_stop_requested.load(std::memory_order_acquire)) {
		if (drain_once() == 0)
			nanosleep(&idle, NULL);
	}
	/* Final drain: everything published before the stop request is delivered,
	 * so a run's totals are complete rather than truncated at shutdown. */
	drain_once();
	return NULL;
}

} /* namespace */

extern "C" {

bool obs_ring_init(uint32_t capacity_bytes)
{
	if (s_buf != NULL)
		return false;
	const uint32_t cap = round_pow2(capacity_bytes < OBS_MIN_CAP ? OBS_MIN_CAP
	                                                             : capacity_bytes);
	s_buf = (uint8_t *)calloc(1, cap);
	if (s_buf == NULL)
		return false;
	s_cap  = cap;
	s_mask = cap - 1u;
	s_head.store(0, std::memory_order_relaxed);
	s_tail.store(0, std::memory_order_relaxed);
	s_published.store(0, std::memory_order_relaxed);
	s_consumed.store(0, std::memory_order_relaxed);
	s_dropped.store(0, std::memory_order_relaxed);
	s_dropped_bytes.store(0, std::memory_order_relaxed);
	s_unrouted.store(0, std::memory_order_relaxed);
	s_high_water.store(0, std::memory_order_relaxed);
	s_sink_count = 0;
	return true;
}

bool obs_ring_register(uint32_t kind, obs_sink_fn fn, void *ctx)
{
	if (fn == NULL || kind == OBS_KIND_PAD || s_sink_count >= OBS_MAX_SINKS)
		return false;
	if (s_running.load(std::memory_order_acquire))
		return false;                   /* registration is a setup-time action */
	if (find_sink(kind) != NULL)
		return false;
	s_sinks[s_sink_count].kind = kind;
	s_sinks[s_sink_count].fn   = fn;
	s_sinks[s_sink_count].ctx  = ctx;
	s_sink_count++;
	return true;
}

bool obs_ring_start(void)
{
	if (s_buf == NULL || s_running.load(std::memory_order_acquire))
		return false;
	s_stop_requested.store(false, std::memory_order_release);
	if (pthread_create(&s_thread, NULL, consumer_main, NULL) != 0)
		return false;                   /* caller falls back to inline derivation */
	s_running.store(true, std::memory_order_release);
	return true;
}

void obs_ring_stop(void)
{
	if (!s_running.load(std::memory_order_acquire))
		return;
	s_stop_requested.store(true, std::memory_order_release);
	pthread_join(s_thread, NULL);
	s_running.store(false, std::memory_order_release);
}

bool obs_ring_active(void)
{
	return s_running.load(std::memory_order_acquire);
}

bool obs_ring_publish(uint32_t kind, const void *payload, uint32_t bytes)
{
	if (s_buf == NULL || kind == OBS_KIND_PAD || bytes > OBS_RING_MAX_PAYLOAD) {
		s_dropped.fetch_add(1, std::memory_order_relaxed);
		s_dropped_bytes.fetch_add(bytes, std::memory_order_relaxed);
		return false;
	}

	const uint32_t need = round_up(OBS_HDR_BYTES + bytes, OBS_ALIGN);
	const uint64_t head = s_head.load(std::memory_order_relaxed);
	const uint64_t tail = s_tail.load(std::memory_order_acquire);
	uint32_t resident   = (uint32_t)(head - tail);

	/* If the record would straddle the physical end, a filler covers the tail of
	 * the buffer first -- so budget for both here and refuse the pair together
	 * rather than committing a filler we then cannot follow. */
	const uint32_t off       = (uint32_t)(head & s_mask);
	const uint32_t to_end    = s_cap - off;
	const bool     needs_pad = need > to_end;
	const uint32_t total     = needs_pad ? (to_end + need) : need;

	if (resident + total > s_cap) {
		s_dropped.fetch_add(1, std::memory_order_relaxed);
		s_dropped_bytes.fetch_add(bytes, std::memory_order_relaxed);
		return false;
	}

	uint64_t at = head;
	if (needs_pad) {
		/* to_end is always >= OBS_HDR_BYTES: capacity and every step are
		 * multiples of OBS_ALIGN (8), so an offset can never leave fewer than
		 * 8 bytes to the end. */
		write_record(at, OBS_KIND_PAD, NULL, to_end - OBS_HDR_BYTES);
		at += to_end;
	}
	write_record(at, kind, payload, bytes);

	/* Single release-store publishes the header, the payload and any filler. */
	s_head.store(at + need, std::memory_order_release);

	s_published.fetch_add(1, std::memory_order_relaxed);
	resident += total;
	if (resident > s_high_water.load(std::memory_order_relaxed))
		s_high_water.store(resident, std::memory_order_relaxed);
	return true;
}

uint64_t obs_ring_published(void)     { return s_published.load(std::memory_order_relaxed); }
uint64_t obs_ring_consumed(void)      { return s_consumed.load(std::memory_order_relaxed); }
uint64_t obs_ring_dropped(void)       { return s_dropped.load(std::memory_order_relaxed); }
uint64_t obs_ring_dropped_bytes(void) { return s_dropped_bytes.load(std::memory_order_relaxed); }
uint64_t obs_ring_unrouted(void)      { return s_unrouted.load(std::memory_order_relaxed); }
uint32_t obs_ring_high_water(void)    { return s_high_water.load(std::memory_order_relaxed); }

void obs_ring_report(const char *tag)
{
	const uint64_t dropped = obs_ring_dropped();
	fprintf(stderr,
	        "[OBS-RING] %s published=%llu consumed=%llu dropped=%llu "
	        "dropped-bytes=%llu unrouted=%llu high-water=%u/%u lossless=%s\n",
	        tag != NULL ? tag : "(untagged)",
	        (unsigned long long)obs_ring_published(),
	        (unsigned long long)obs_ring_consumed(),
	        (unsigned long long)dropped,
	        (unsigned long long)obs_ring_dropped_bytes(),
	        (unsigned long long)obs_ring_unrouted(),
	        obs_ring_high_water(), s_cap,
	        dropped == 0u ? "yes" : "NO");
}

void obs_ring_shutdown(void)
{
	obs_ring_stop();
	free(s_buf);
	s_buf  = NULL;
	s_cap  = 0;
	s_mask = 0;
	s_sink_count = 0;
}

} /* extern "C" */
