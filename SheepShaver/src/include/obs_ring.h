/*
 *  obs_ring.h - bounded observer ring with an off-thread consumer (#911)
 *
 *  The problem this exists to solve: diagnostic observers that DERIVE inline on
 *  the emulator thread change the thing they measure. The recorded worst case is
 *  a deliberately bounded Rage128 precursor observer whose per-primitive scissor
 *  hash cut throughput 20x, forcing primitives-per-run to be tuned as a control
 *  for the observer's own perturbation.
 *
 *  The split follows the pattern already proven in-tree by arena_tracedb.h: the
 *  producer does bounded work on the hot path and the expensive derivation runs
 *  somewhere else. Here "somewhere else" is a consumer thread rather than an
 *  atexit drain, so an observer can keep deriving while the boot is still live.
 *
 *  Producer cost, by construction, is exactly: a capacity check, one memcpy of
 *  the caller's payload, and one release-store. There is NO producer-side
 *  signalling -- the consumer polls -- because waking a condvar from the
 *  emulator thread would put the very cost back onto the hot path that this
 *  facility exists to remove.
 *
 *  Threading contract (single-producer / single-consumer ONLY):
 *    - obs_ring_publish() may be called from exactly one thread (the emulator
 *      thread). It is not safe to publish from two threads concurrently.
 *    - The consumer thread is owned by this module. Sinks run on it.
 *    - A sink MUST NOT touch guest state. It sees a private copy of the payload
 *      and nothing else. This is the rule that keeps the split sound: guest
 *      memory and spcflags remain single-threaded exactly as before.
 *
 *  Loss policy (#911 acceptance criterion): a full ring DROPS and COUNTS. It
 *  never blocks the producer and never silently discards. An absence in a sink's
 *  output is only a measured zero if obs_ring_dropped() is also zero -- callers
 *  are expected to report both together.
 */

#ifndef OBS_RING_H
#define OBS_RING_H

#include <stdint.h>
#include <stddef.h>
#ifndef __cplusplus
#include <stdbool.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Reserved record kinds. Observers pick their own values above OBS_KIND_FIRST. */
enum {
	OBS_KIND_PAD   = 0u,   /* internal: end-of-buffer filler, never delivered */
	OBS_KIND_FIRST = 1u
};

/* Largest single payload a producer may publish. Deliberately modest: an
 * observer that wants to hand over more than this should hand over a reference
 * to something it already owns, not copy it on the hot path. */
#define OBS_RING_MAX_PAYLOAD  (64u * 1024u)

/* A sink runs on the consumer thread. `payload` is valid only for the duration
 * of the call; copy anything that must outlive it. */
typedef void (*obs_sink_fn)(uint32_t kind, const void *payload, uint32_t bytes,
                            void *ctx);

/* Allocate the ring. `capacity_bytes` is rounded up to a power of two and to at
 * least 4 KiB. Returns false if already initialised or on allocation failure. */
bool obs_ring_init(uint32_t capacity_bytes);

/* Register the sink for one record kind. Must be called before obs_ring_start().
 * Records whose kind has no sink are counted in obs_ring_unrouted(). */
bool obs_ring_register(uint32_t kind, obs_sink_fn fn, void *ctx);

/* Spawn the consumer thread. Returns false if the ring is uninitialised, the
 * thread already runs, or pthread_create() fails -- in which case the caller
 * should fall back to inline derivation rather than silently observing nothing. */
bool obs_ring_start(void);

/* Stop the consumer: drains every record already published, then joins. Safe to
 * call when not started. After this returns, counters are final. */
void obs_ring_stop(void);

/* Producer entry point -- emulator thread only. Bounded work, never blocks.
 * Returns false if the record was dropped (ring full, oversized, or no ring). */
bool obs_ring_publish(uint32_t kind, const void *payload, uint32_t bytes);

/* True once the consumer thread is running and publishes can be routed. Lets an
 * observer choose the off-thread path only when it is actually available. */
bool obs_ring_active(void);

/* Accounting. Report published/consumed/dropped together -- see loss policy. */
uint64_t obs_ring_published(void);
uint64_t obs_ring_consumed(void);
uint64_t obs_ring_dropped(void);        /* records refused at publish time */
uint64_t obs_ring_dropped_bytes(void);  /* payload bytes those records carried */
uint64_t obs_ring_unrouted(void);       /* consumed but no sink registered */
uint32_t obs_ring_high_water(void);     /* peak bytes resident in the ring */

/* One line to stderr naming every counter, so a run's log always states whether
 * the observation was lossless. Safe to call after obs_ring_stop(). */
void obs_ring_report(const char *tag);

/* Release the ring. Stops the consumer first if needed. */
void obs_ring_shutdown(void);

#ifdef __cplusplus
}
#endif

#endif /* OBS_RING_H */
