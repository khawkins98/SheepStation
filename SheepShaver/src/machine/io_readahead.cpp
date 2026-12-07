/*
 *  io_readahead.cpp - speculative sector readahead on a helper thread (#911)
 *
 *  See io_readahead.h for the contract, and in particular for why this cannot
 *  affect guest-visible behaviour: the helper only ever pread()s into a private
 *  scratch buffer and discards the result.
 *
 *  The mailbox is one slot guarded by a sequence counter. The producer bumps the
 *  sequence, writes the request, then release-stores a "ready" generation. The
 *  helper acquire-loads the generation and re-reads it after copying the slot;
 *  if it moved, the producer overwrote the slot mid-read and the helper simply
 *  retries with the newer request. That is a seqlock, and it is chosen precisely
 *  because it puts no lock, no syscall and no wakeup on the emulator thread.
 */

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <atomic>

#include "io_readahead.h"

#define RA_DEFAULT_WINDOW  (64u * 1024u)
#define RA_MAX_WINDOW      (1024u * 1024u)

namespace {

struct Slot {
	int      fd;
	uint64_t offset;
	uint32_t length;
};

Slot                  s_slot     = { -1, 0, 0 };
std::atomic<uint64_t> s_seq(0);          /* odd => write in progress          */
std::atomic<uint64_t> s_ready(0);        /* generation the producer published */
uint64_t              s_taken    = 0;    /* generation the helper consumed    */

std::atomic<uint64_t> s_hints(0);
std::atomic<uint64_t> s_superseded(0);
std::atomic<uint64_t> s_prefetches(0);
std::atomic<uint64_t> s_bytes(0);
std::atomic<uint64_t> s_errors(0);

uint8_t              *s_scratch  = NULL;
uint32_t              s_window   = RA_DEFAULT_WINDOW;

pthread_t             s_thread;
std::atomic<bool>     s_running(false);
std::atomic<bool>     s_stop(false);

void *helper_main(void *)
{
	struct timespec idle;
	idle.tv_sec  = 0;
	idle.tv_nsec = 500 * 1000;           /* 500us */

	while (!s_stop.load(std::memory_order_acquire)) {
		const uint64_t ready = s_ready.load(std::memory_order_acquire);
		if (ready == s_taken) {
			nanosleep(&idle, NULL);
			continue;
		}

		/* Seqlock read: copy the slot, then confirm it did not move under us. */
		Slot req;
		uint64_t before, after;
		int attempts = 0;
		do {
			before = s_seq.load(std::memory_order_acquire);
			if (before & 1ull) {         /* producer mid-write */
				after = before + 1;      /* force a retry      */
				continue;
			}
			req = s_slot;
			/* The fence is load-bearing: an acquire on the second sequence
			 * load stops LATER accesses rising above it, but does NOT stop
			 * the preceding slot reads from sinking BELOW it -- AArch64's
			 * LDAR permits exactly that, which would let a torn slot pass
			 * validation. The standard seqlock reader needs an explicit
			 * acquire fence between the data copy and the re-read. */
			std::atomic_thread_fence(std::memory_order_acquire);
			after = s_seq.load(std::memory_order_relaxed);
		} while (before != after && ++attempts < 16);

		s_taken = ready;
		if (attempts >= 16 || req.fd < 0 || req.length == 0)
			continue;

		uint32_t want = req.length;
		if (want > s_window)
			want = s_window;
		const ssize_t got = pread(req.fd, s_scratch, want, (off_t)req.offset);
		if (got < 0) {
			s_errors.fetch_add(1, std::memory_order_relaxed);
			continue;
		}
		s_prefetches.fetch_add(1, std::memory_order_relaxed);
		s_bytes.fetch_add((uint64_t)got, std::memory_order_relaxed);
	}
	return NULL;
}

} /* namespace */

extern "C" {

bool io_readahead_start(uint32_t window_bytes)
{
	if (s_running.load(std::memory_order_acquire))
		return false;
	s_window = window_bytes ? window_bytes : RA_DEFAULT_WINDOW;
	if (s_window > RA_MAX_WINDOW)
		s_window = RA_MAX_WINDOW;
	s_scratch = (uint8_t *)malloc(s_window);
	if (s_scratch == NULL)
		return false;

	s_seq.store(0, std::memory_order_relaxed);
	s_ready.store(0, std::memory_order_relaxed);
	s_taken = 0;
	s_hints.store(0, std::memory_order_relaxed);
	s_superseded.store(0, std::memory_order_relaxed);
	s_prefetches.store(0, std::memory_order_relaxed);
	s_bytes.store(0, std::memory_order_relaxed);
	s_errors.store(0, std::memory_order_relaxed);
	s_stop.store(false, std::memory_order_release);

	if (pthread_create(&s_thread, NULL, helper_main, NULL) != 0) {
		free(s_scratch);
		s_scratch = NULL;
		return false;
	}
	s_running.store(true, std::memory_order_release);
	return true;
}

void io_readahead_stop(void)
{
	if (!s_running.load(std::memory_order_acquire))
		return;
	s_stop.store(true, std::memory_order_release);
	pthread_join(s_thread, NULL);
	s_running.store(false, std::memory_order_release);
	free(s_scratch);
	s_scratch = NULL;
}

bool io_readahead_active(void)
{
	return s_running.load(std::memory_order_acquire);
}

void io_readahead_hint(int fd, uint64_t next_offset, uint32_t length)
{
	if (!s_running.load(std::memory_order_relaxed) || fd < 0 || length == 0)
		return;

	/* An unconsumed previous hint is about to be overwritten: count it, because
	 * "prefetches far below hints" is the signal that the helper never kept up
	 * and any A/B result should be read in that light. */
	if (s_ready.load(std::memory_order_relaxed) != s_taken)
		s_superseded.fetch_add(1, std::memory_order_relaxed);

	const uint64_t seq = s_seq.load(std::memory_order_relaxed);
	s_seq.store(seq + 1, std::memory_order_relaxed);     /* odd: writing */
	std::atomic_thread_fence(std::memory_order_release);

	s_slot.fd     = fd;
	s_slot.offset = next_offset;
	s_slot.length = length;

	std::atomic_thread_fence(std::memory_order_release);
	s_seq.store(seq + 2, std::memory_order_relaxed);     /* even: settled */
	s_ready.store(seq + 2, std::memory_order_release);

	s_hints.fetch_add(1, std::memory_order_relaxed);
}

uint64_t io_readahead_hints(void)      { return s_hints.load(std::memory_order_relaxed); }
uint64_t io_readahead_superseded(void) { return s_superseded.load(std::memory_order_relaxed); }
uint64_t io_readahead_prefetches(void) { return s_prefetches.load(std::memory_order_relaxed); }
uint64_t io_readahead_bytes(void)      { return s_bytes.load(std::memory_order_relaxed); }
uint64_t io_readahead_errors(void)     { return s_errors.load(std::memory_order_relaxed); }

void io_readahead_report(const char *tag)
{
	fprintf(stderr,
	        "[IO-READAHEAD] %s hints=%llu superseded=%llu prefetches=%llu "
	        "bytes=%llu errors=%llu window=%u active=%s\n",
	        tag != NULL ? tag : "(untagged)",
	        (unsigned long long)io_readahead_hints(),
	        (unsigned long long)io_readahead_superseded(),
	        (unsigned long long)io_readahead_prefetches(),
	        (unsigned long long)io_readahead_bytes(),
	        (unsigned long long)io_readahead_errors(),
	        s_window,
	        io_readahead_active() ? "yes" : "no");
}

} /* extern "C" */
