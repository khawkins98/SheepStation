/*
 * Clean-room CPU duty-cycle pacer and masked-DEC hang watchdog.
 * Technique / contract inspiration (zero code imported): Ptolemy v1.0-gold
 * (dadanobel/ptolemy, commit 0f2112f4686204bd01d5a381d0adaee706b013ab,
 * include/cpu_pace.h, include/classic_watch.h, src/firmware.c, GPL-2.0-or-later):
 *   - 4 ms duty-cycle slice with clamped late-wakeup / catch-up credit,
 *     zero-cost 100% bypass, reset on guest idle, and unscaled TB/DEC;
 *   - >=250 ms masked-DEC sampler (dec_pending && !MSR[EE]) with >1 s sleep-gap
 *     reset and 10 s sustained trigger + auto-clear on recovery.
 */

#ifndef CPU_PACE_H
#define CPU_PACE_H

#include <stdint.h>

enum {
	CPU_PACE_SLICE_NS           = 4000000ull, /* 4 ms duty-cycle window */
	CPU_PACE_RUN_NS_PER_PCT     = 40000ull,   /* 40 us run budget per 1% */
	CPU_PACE_MAX_LATE_NS        = 8000000ull, /* 8 ms max overrun clamp */
	CPU_PACE_MAX_REST_NS        = 8000000ull, /* 8 ms max single rest clamp */
	CPU_PACE_MAX_CREDIT_LATE_NS = 4000000ull, /* 4 ms late-wake credit cutoff */
	CPU_PACE_MAX_CREDIT_NS      = 4000000ull  /* 4 ms max resume credit */
};

struct CpuPaceState {
	uint64_t deadline_ns;
	uint64_t resume_ns;
};

static inline void cpu_pace_reset(CpuPaceState *st)
{
	if (st) {
		st->deadline_ns = 0;
		st->resume_ns = 0;
	}
}

/*
 * Advance the 4 ms duty-cycle pacer.
 * Returns rest_ns (> 0 when the CPU thread should sleep, 0 when it may run)
 * and writes the same value to *out_rest_ns when non-NULL.
 * At percent <= 0 or percent >= 100, returns 0 immediately with *out_rest_ns = 0.
 */
static inline uint64_t cpu_pace_step(CpuPaceState *st, int percent,
                                     uint64_t now_ns, uint64_t *out_rest_ns)
{
	if (!st || percent <= 0 || percent >= 100) {
		if (out_rest_ns)
			*out_rest_ns = 0;
		return 0;
	}

	const uint64_t p = (uint64_t)percent;
	const uint64_t run_ns = CPU_PACE_RUN_NS_PER_PCT * p;

	if (st->resume_ns != 0) {
		if (now_ns < st->resume_ns) {
			uint64_t rem = st->resume_ns - now_ns;
			if (rem > CPU_PACE_MAX_REST_NS)
				rem = CPU_PACE_MAX_REST_NS;
			if (out_rest_ns)
				*out_rest_ns = rem;
			return rem;
		}
		const uint64_t wake_late = now_ns - st->resume_ns;
		uint64_t credit = (wake_late > CPU_PACE_MAX_CREDIT_LATE_NS)
			? 0ull
			: (wake_late * p) / (100ull - p);
		if (credit > CPU_PACE_MAX_CREDIT_NS)
			credit = CPU_PACE_MAX_CREDIT_NS;
		st->resume_ns = 0;
		st->deadline_ns = now_ns + run_ns + credit;
		if (out_rest_ns)
			*out_rest_ns = 0;
		return 0;
	}

	if (st->deadline_ns == 0) {
		st->deadline_ns = now_ns + run_ns;
		if (out_rest_ns)
			*out_rest_ns = 0;
		return 0;
	}

	if (now_ns < st->deadline_ns) {
		if (out_rest_ns)
			*out_rest_ns = 0;
		return 0;
	}

	uint64_t late = now_ns - st->deadline_ns;
	if (late > CPU_PACE_MAX_LATE_NS)
		late = CPU_PACE_MAX_LATE_NS;

	uint64_t rest = ((run_ns + late) * (100ull - p)) / p;
	if (rest > CPU_PACE_MAX_REST_NS)
		rest = CPU_PACE_MAX_REST_NS;

	st->deadline_ns = 0;
	st->resume_ns = now_ns + rest;
	if (out_rest_ns)
		*out_rest_ns = rest;
	return rest;
}

/* Strict integer parser for NS_CPU_SPEED: accepts "1".."100" only. */
static inline bool cpu_pace_parse_percent(const char *s, int *out_pct)
{
	if (!s || !*s || !out_pct)
		return false;
	int val = 0;
	for (const char *p = s; *p; ++p) {
		if (*p < '0' || *p > '9')
			return false;
		val = val * 10 + (*p - '0');
		if (val > 100)
			return false;
	}
	if (val < 1 || val > 100)
		return false;
	*out_pct = val;
	return true;
}

/*
 * Function-local static arming word (matches guest_clock.h:455) so standalone
 * JIT harnesses that do not link main_unix.o remain link-clean.
 * False while cpu_speed_pct == 100 at startup; flips sticky true on the first
 * < 100% configuration or live slider change.
 */
inline int *ns_cpu_pace_armed_word(void)
{
	static int armed;
	return &armed;
}

static inline bool ns_cpu_pace_armed(void)
{
	return __builtin_expect(__atomic_load_n(ns_cpu_pace_armed_word(), __ATOMIC_RELAXED) != 0, 0);
}

#ifdef __cplusplus
extern "C" {
#endif
void ns_cpu_pace_service_boundary(bool allow_sleep, bool terminal_unwind, bool vm_sleep_requested);
void ns_cpu_pace_idle_begin(void);
void ns_cpu_pace_idle_end(void);
void ns_cpu_pace_vm_sleep_exit(void);
bool ns_cpu_pace_set_percent(int percent);
int  ns_cpu_pace_get_percent(void);
void ns_cpu_pace_request_cpu_poll(void);
void ns_cpu_pace_arm_jit_flush_if_needed(void);
#ifdef __cplusplus
}
#endif

#endif /* CPU_PACE_H */
