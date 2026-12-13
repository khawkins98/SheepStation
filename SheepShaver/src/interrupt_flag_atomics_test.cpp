/*
 * Host race test for the read-modify-write helpers behind main_unix.cpp's
 * atomic_add/atomic_and/atomic_or (src/Unix/interrupt_flag_atomics.h).
 *
 * InterruptFlags is OR-ed from host threads (60 Hz tick, Time Manager, audio,
 * ether, serial, ADB) and AND-ed on the CPU thread. Each thread here owns one
 * bit of a shared word and repeatedly sets then clears it. Nobody else touches
 * that bit, so with a real atomic RMW it must read as set straight after the
 * owner's OR and as clear straight after its AND. A plain load/modify/store
 * lets another thread's stale store erase a fresh set or revive a cleared bit,
 * which is the lost-interrupt failure (a dropped INTFLAG_AUDIO leaves the SDL3
 * audio thread in an untimed semaphore wait).
 *
 * Bound: a race test can prove the bug present, never prove it absent. A pass
 * means no lost update in this many iterations on this host; the guarantee
 * itself comes from the __atomic builtins in the header.
 */

#include "Unix/interrupt_flag_atomics.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>

/* Forced out of line (the shipped wrappers may be inlined into their callers;
 * this is a test choice, not a copy of product codegen) so -O2 cannot fuse the
 * owner's OR, check and AND into one register-held sequence. */
__attribute__((noinline)) static int call_or(int *w, int v) { return ns_atomic_fetch_or_int(w, v); }
__attribute__((noinline)) static int call_and(int *w, int v) { return ns_atomic_fetch_and_int(w, v); }
__attribute__((noinline)) static int call_add(int *w, int v) { return ns_atomic_fetch_add_int(w, v); }

enum { kThreads = 4, kIters = 2000000 };

static int g_word;
static int g_counter;
static volatile int g_go;

struct Worker {
	pthread_t tid;
	int bit;
	long lost_set;     /* own bit missing right after own OR */
	long revived;      /* own bit present right after own AND */
};

static void wait_go() { while (!__atomic_load_n(&g_go, __ATOMIC_ACQUIRE)) { } }

static void *bit_worker(void *arg)
{
	Worker *w = (Worker *)arg;
	wait_go();
	for (int i = 0; i < kIters; i++) {
		call_or(&g_word, w->bit);
		if (!(__atomic_load_n(&g_word, __ATOMIC_RELAXED) & w->bit))
			w->lost_set++;
		call_and(&g_word, ~w->bit);
		if (__atomic_load_n(&g_word, __ATOMIC_RELAXED) & w->bit)
			w->revived++;
	}
	return NULL;
}

static void *add_worker(void *)
{
	wait_go();
	for (int i = 0; i < kIters; i++)
		call_add(&g_counter, 1);
	return NULL;
}

static void start_and_join(Worker *ws, void *(*fn)(void *))
{
	__atomic_store_n(&g_go, 0, __ATOMIC_RELEASE);
	for (int t = 0; t < kThreads; t++)
		if (pthread_create(&ws[t].tid, NULL, fn, &ws[t]) != 0) {
			perror("pthread_create");
			exit(2);
		}
	__atomic_store_n(&g_go, 1, __ATOMIC_RELEASE);
	for (int t = 0; t < kThreads; t++)
		pthread_join(ws[t].tid, NULL);
}

int main()
{
	int failures = 0;

	ns_interrupt_flag_atomics_stats_reset();
	Worker ws[kThreads] = {};
	for (int t = 0; t < kThreads; t++)
		ws[t].bit = 1 << (t * 3);   /* disjoint, not adjacent */
	start_and_join(ws, bit_worker);
	long lost = 0, revived = 0;
	for (int t = 0; t < kThreads; t++) {
		lost += ws[t].lost_set;
		revived += ws[t].revived;
	}
	const NsInterruptFlagAtomicsStats bit_stats = ns_interrupt_flag_atomics_stats_snapshot();
	if (lost || revived || g_word != 0 || (bit_stats.retries_or + bit_stats.retries_and) == 0) {
		printf("FAIL: or/and on disjoint bits: lost_set=%ld revived=%ld final=0x%x "
		       "retries_or=%llu retries_and=%llu (%d threads x %d pairs)\n",
		       lost, revived, (unsigned)g_word,
		       (unsigned long long)bit_stats.retries_or,
		       (unsigned long long)bit_stats.retries_and,
		       kThreads, kIters);
		failures++;
	} else {
		printf("PASS: or/and on disjoint bits: no lost or revived bit "
		       "retries_or=%llu retries_and=%llu (%d threads x %d pairs)\n",
		       (unsigned long long)bit_stats.retries_or,
		       (unsigned long long)bit_stats.retries_and,
		       kThreads, kIters);
	}

	ns_interrupt_flag_atomics_stats_reset();
	Worker as[kThreads] = {};
	start_and_join(as, add_worker);
	const long want = (long)kThreads * kIters;
	const NsInterruptFlagAtomicsStats add_stats = ns_interrupt_flag_atomics_stats_snapshot();
	if (g_counter != want || add_stats.retries_add == 0) {
		printf("FAIL: add: counter=%d want=%ld retries_add=%llu\n",
		       g_counter, want, (unsigned long long)add_stats.retries_add);
		failures++;
	} else {
		printf("PASS: add: counter=%ld retries_add=%llu\n",
		       want, (unsigned long long)add_stats.retries_add);
	}

	return failures ? 1 : 0;
}
