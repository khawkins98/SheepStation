/*
 *  guest_clock.cpp -- NS_GUEST_CLOCK=cpu|work|clamp paced guest clock (#1981, #1938).  Contract, limits and
 *  the reasons for each rule: include/guest_clock.h.  Tests: machine/test_guest_clock.cpp.
 */
#include "guest_clock.h"
#include "device_state_codec.h"

#include <string.h>
#include <stdlib.h>
#include <strings.h>
#include <errno.h>

GuestClockMode GuestClockParseMode(const char *s)
{
	if (!s || !*s)
		return GUEST_CLOCK_MODE_HOST;
	if (strcmp(s, "cpu") == 0)
		return GUEST_CLOCK_MODE_CPU;
	if (strcmp(s, "work") == 0)
		return GUEST_CLOCK_MODE_WORK;
	if (strcmp(s, "clamp") == 0)
		return GUEST_CLOCK_MODE_CLAMP;
	/* Opt-out spellings: "host", plus the off set shared by every default-on switch
	 * (0/off/false/no, any case; MachineEnvValueIsOff for the graduated selectors), so an
	 * `=false` written by habit selects the host clock instead of exiting 2. */
	if (strcasecmp(s, "host") == 0 || strcmp(s, "0") == 0 || strcasecmp(s, "off") == 0 ||
	    strcasecmp(s, "false") == 0 || strcasecmp(s, "no") == 0)
		return GUEST_CLOCK_MODE_HOST;
	return GUEST_CLOCK_MODE_INVALID;
}

GuestClockMode GuestClockResolveMode(const char *s, bool determinism_armed)
{
	if (s && *s)
		return GuestClockParseMode(s);
	return determinism_armed ? GUEST_CLOCK_MODE_HOST : GUEST_CLOCK_MODE_CLAMP;
}

void GuestClockInit(GuestClock *c, uint64_t base_guest_ns, uint64_t wall_ns, uint64_t cpu_ns,
                    uint64_t interp_cap_ns, uint64_t idle_ceiling_ns)
{
	c->interp_cap_ns = interp_cap_ns ? interp_cap_ns : GUEST_CLOCK_DEFAULT_INTERP_CAP_NS;
	c->idle_ceiling_ns = idle_ceiling_ns ? idle_ceiling_ns : GUEST_CLOCK_DEFAULT_IDLE_CEILING_NS;
	c->base_guest_ns = base_guest_ns;
	c->base_wall_ns = wall_ns;
	c->base_cpu_ns = cpu_ns;
	c->credited_ns = base_guest_ns;
	c->ckpt_wall_ns = wall_ns;
	c->ckpt_cpu_ns = cpu_ns;
	c->last_returned_ns = base_guest_ns;
	c->published_ns.store(base_guest_ns, std::memory_order_relaxed);
	c->checkpoints.store(0, std::memory_order_relaxed);
	c->cpu_credit_ns.store(0, std::memory_order_relaxed);
	c->clipped_ns.store(0, std::memory_order_relaxed);
	c->cpu_seen_ns.store(0, std::memory_order_relaxed);
	c->max_gap_ns.store(0, std::memory_order_relaxed);
	for (int i = 0; i < GUEST_CLOCK_GAP_BUCKETS; i++)
		c->gap_hist[i].store(0, std::memory_order_relaxed);
	c->interp_capped.store(0, std::memory_order_relaxed);
	c->mode = GUEST_CLOCK_MODE_CPU;
	c->enforce_ceiling = 0;
	c->credit_idle = 1;
	c->ceiling_slack_ns = 0;
	for (int l = 0; l < GUEST_CLOCK_WORK_LANES; l++) {
		c->ps_per_unit[l] = 0;
		c->base_units[l] = 0;
		c->ckpt_units[l] = 0;
		c->units_seen[l].store(0, std::memory_order_relaxed);
	}
	c->allowance_ns = 0;
	c->ps_carry = 0;
	c->work_credit_ns.store(0, std::memory_order_relaxed);
	c->ceiling_hits.store(0, std::memory_order_relaxed);
	c->lead_max_ns.store(0, std::memory_order_relaxed);
	c->clamp_max_step_ns = 0;
	c->clamp_hb_period_ns = 0;
	c->clamp_hb_threshold_ns = 0;
	c->clamp_observations.store(0, std::memory_order_relaxed);
	c->clamp_clips.store(0, std::memory_order_relaxed);
	c->clamp_max_gap_ns.store(0, std::memory_order_relaxed);
	c->clamp_busy_gaps.store(0, std::memory_order_relaxed);
	c->clamp_busy_gaps_ckpt.store(0, std::memory_order_relaxed);
	c->clamp_busy_ns.store(0, std::memory_order_relaxed);
	for (int i = 0; i < GUEST_CLOCK_GAP_BUCKETS; i++)
		c->clamp_busy_hist[i].store(0, std::memory_order_relaxed);
	c->hb_last_ns.store(wall_ns, std::memory_order_relaxed);
	c->hb_beats.store(0, std::memory_order_relaxed);
	c->hb_max_gap_ns.store(0, std::memory_order_relaxed);
	c->fz_count.store(0, std::memory_order_relaxed);
	for (int i = 0; i < GUEST_CLOCK_CLAMP_FREEZE_RING; i++) {
		c->fz_start[i].store(0, std::memory_order_relaxed);
		c->fz_end[i].store(0, std::memory_order_relaxed);
	}
	c->frozen_ns.store(0, std::memory_order_relaxed);
	c->pending_idle_ns.store(0, std::memory_order_relaxed);
	for (int k = 0; k < GUEST_CLOCK_IDLE_N; k++) {
		c->idle_noted_ns[k].store(0, std::memory_order_relaxed);
		c->idle_notes[k].store(0, std::memory_order_relaxed);
		c->idle_ceiled[k].store(0, std::memory_order_relaxed);
	}
	c->suspend_active.store(false, std::memory_order_relaxed);
	c->suspend_resume_wall_ns.store(0, std::memory_order_relaxed);
	c->idle_seq.store(0, std::memory_order_relaxed);
	c->idle_base_guest_ns.store(base_guest_ns, std::memory_order_relaxed);
	c->idle_start_wall_ns.store(wall_ns, std::memory_order_relaxed);
	c->idle_max_wall_ns.store(wall_ns, std::memory_order_relaxed);
	c->idle_resume_wall_ns.store(0, std::memory_order_relaxed);
	c->idle_relax_entries.store(0, std::memory_order_relaxed);
	c->idle_relax_parks.store(0, std::memory_order_relaxed);
}

void GuestClockConfigureWork(GuestClock *c, const uint64_t units[GUEST_CLOCK_WORK_LANES],
                             const uint64_t ps_per_unit[GUEST_CLOCK_WORK_LANES],
                             uint64_t ceiling_slack_ns, bool enforce_ceiling, bool credit_idle)
{
	c->mode = GUEST_CLOCK_MODE_WORK;
	c->enforce_ceiling = enforce_ceiling ? 1 : 0;
	c->credit_idle = credit_idle ? 1 : 0;
	for (int l = 0; l < GUEST_CLOCK_WORK_LANES; l++) {
		c->ps_per_unit[l] = ps_per_unit[l];
		c->base_units[l] = units[l];
		c->ckpt_units[l] = units[l];
	}
	c->ceiling_slack_ns = ceiling_slack_ns ? ceiling_slack_ns
	                                       : GUEST_CLOCK_DEFAULT_CEILING_SLACK_NS;
	/* Started full, so the enforced bound is "credit <= wall since arming + slack" exactly. */
	c->allowance_ns = c->ceiling_slack_ns;
	c->ps_carry = 0;
}

void GuestClockConfigureClamp(GuestClock *c, uint64_t max_step_ns, uint64_t hb_period_ns,
                              uint64_t hb_threshold_ns)
{
	c->mode = GUEST_CLOCK_MODE_CLAMP;
	c->clamp_max_step_ns = max_step_ns ? max_step_ns : GUEST_CLOCK_DEFAULT_MAX_STEP_NS;
	c->clamp_hb_period_ns = hb_period_ns ? hb_period_ns : GUEST_CLOCK_CLAMP_HB_PERIOD_NS;
	c->clamp_hb_threshold_ns = hb_threshold_ns ? hb_threshold_ns
	                                           : GUEST_CLOCK_CLAMP_HB_THRESHOLD_NS;
	c->hb_last_ns.store(c->ckpt_wall_ns, std::memory_order_relaxed);
}

void GuestClockHeartbeat(GuestClock *c, uint64_t now_ns)
{
	/* Load suspend_active (acquire) before reading resume anchors so any resume
	 * anchor written before clearing suspend/idle is visible here. */
	const bool suspended = c->suspend_active.load(std::memory_order_acquire);
	const uint64_t hb_raw = c->hb_last_ns.load(std::memory_order_relaxed);   /* single writer */
	if (suspended) {
		c->hb_beats.store(c->hb_beats.load(std::memory_order_relaxed) + 1,
		                  std::memory_order_relaxed);
		if (now_ns > hb_raw)
			c->hb_last_ns.store(now_ns, std::memory_order_release);
		return;
	}
	if (GuestClockIsIdle(c))
		return;
	const uint64_t res = c->suspend_resume_wall_ns.load(std::memory_order_acquire);
	const uint64_t idle_res = c->idle_resume_wall_ns.load(std::memory_order_acquire);
	uint64_t hb = res > hb_raw ? res : hb_raw;
	if (idle_res > hb)
		hb = idle_res;
	if (now_ns <= hb)
		return;
	const uint64_t gap = now_ns - hb;
	if (gap > c->hb_max_gap_ns.load(std::memory_order_relaxed))
		c->hb_max_gap_ns.store(gap, std::memory_order_relaxed);
	if (gap > c->clamp_hb_threshold_ns) {
		/* The heartbeat overslept by more than any scheduler jitter we expect: nothing in the
		 * process ran (SIGSTOP), or at least this thread did not.  The span it was due to be
		 * awake for is recorded; the owner decides how much of it overlapped its own gap. */
		const uint64_t start = hb + c->clamp_hb_period_ns;
		const uint64_t i = c->fz_count.load(std::memory_order_relaxed);
		c->fz_start[i % GUEST_CLOCK_CLAMP_FREEZE_RING].store(start, std::memory_order_relaxed);
		c->fz_end[i % GUEST_CLOCK_CLAMP_FREEZE_RING].store(now_ns, std::memory_order_relaxed);
		/* Entry, then count, then the stamp, each release: an owner that sees the new stamp
		 * also sees the new span (it loads the stamp first; see frozen_overlap). */
		c->fz_count.store(i + 1, std::memory_order_release);
		c->frozen_ns.store(c->frozen_ns.load(std::memory_order_relaxed) + (now_ns - start),
		                   std::memory_order_relaxed);
	}
	c->hb_beats.store(c->hb_beats.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
	c->hb_last_ns.store(now_ns, std::memory_order_release);
}

uint64_t GuestClockParseMaxStepUs(const char *s, uint64_t dflt_ns)
{
	if (!s || !*s)
		return dflt_ns;
	uint64_t us = 0;
	for (const char *p = s; *p; p++) {
		if (*p < '0' || *p > '9' || us > 1000000ull)
			return 0;
		us = us * 10ull + (uint64_t)(*p - '0');
	}
	const uint64_t ns = us * 1000ull;
	if (ns < GUEST_CLOCK_MIN_MAX_STEP_NS || ns > GUEST_CLOCK_MAX_MAX_STEP_NS)
		return 0;
	return ns;
}

uint64_t GuestClockParseNsPerUnit(const char *s, uint64_t dflt_ps)
{
	if (!s || !*s)
		return dflt_ps;
	if (!((s[0] >= '0' && s[0] <= '9') || s[0] == '.'))
		return 0;
	char *end = NULL;
	errno = 0;
	const double v = strtod(s, &end);
	if (errno != 0 || !end || *end != '\0' || !(v > 0.0) || v > 1000000.0)
		return 0;
	const uint64_t ps = (uint64_t)(v * 1000.0 + 0.5);
	return ps;   /* 0 when it rounds below 1 ps: refused */
}

bool GuestClockParseLaneWeights(const char *s, const uint64_t dflt_ps[GUEST_CLOCK_GUEST_LANES],
                                uint64_t out[GUEST_CLOCK_WORK_LANES])
{
	for (int l = 0; l < GUEST_CLOCK_GUEST_LANES; l++)
		out[l] = dflt_ps[l];
	out[GUEST_CLOCK_WARP_SLOT] = 0;
	if (!s || !*s)
		return true;
	if (!strchr(s, ',')) {
		const uint64_t v = GuestClockParseNsPerUnit(s, 0);
		if (!v)
			return false;
		for (int l = 0; l < GUEST_CLOCK_GUEST_LANES; l++)
			out[l] = v;
		return true;
	}
	char buf[160];
	if (strlen(s) >= sizeof(buf))
		return false;
	strcpy(buf, s);
	int n = 0;
	char *p = buf;
	for (;;) {
		char *comma = strchr(p, ',');
		if (comma)
			*comma = '\0';
		if (n >= GUEST_CLOCK_GUEST_LANES)
			return false;
		if (*p) {
			const uint64_t v = GuestClockParseNsPerUnit(p, 0);
			if (!v)
				return false;
			out[n] = v;
		}
		n++;
		if (!comma)
			break;
		p = comma + 1;
	}
	return n == GUEST_CLOCK_GUEST_LANES;
}

/* Single-writer counter bump: the owner is the only writer, so load+store is exact and
 * avoids an atomic RMW on the checkpoint path.  Readers see a torn-free 64-bit value. */
static inline void owner_add(std::atomic<uint64_t> &a, uint64_t v)
{
	a.store(a.load(std::memory_order_relaxed) + v, std::memory_order_relaxed);
}

static inline unsigned gap_bucket(uint64_t gap_ns)
{
	if (gap_ns < 2000000ull)   return 0;
	if (gap_ns < 5000000ull)   return 1;
	if (gap_ns < 20000000ull)  return 2;
	if (gap_ns < 100000000ull) return 3;
	return 4;
}

static inline uint64_t publish(GuestClock *c, uint64_t v)
{
	/* Monotonic CAS-max so owner publishes and mode=clamp idle-window extrapolations
	 * from non-owner threads can never move published_ns backwards. */
	uint64_t cur = c->published_ns.load(std::memory_order_acquire);
	while (v > cur && !c->published_ns.compare_exchange_weak(
	           cur, v, std::memory_order_acq_rel, std::memory_order_acquire)) {}
	return v > cur ? v : cur;
}

/* mode=work: weighted picoseconds of work between the checkpoint counters and `units`
 * (lanes that went backwards contribute 0), plus the carried sub-ns remainder.  Saturates
 * rather than wrapping: a jump that large is a counter bug, not guest work. */
static inline uint64_t work_ps_since_ckpt(const GuestClock *c, const uint64_t *units)
{
	uint64_t ps = c->ps_carry;
	for (int l = 0; l < GUEST_CLOCK_WORK_LANES; l++) {
		const uint64_t d = units[l] > c->ckpt_units[l] ? units[l] - c->ckpt_units[l] : 0;
		if (!d || !c->ps_per_unit[l])
			continue;
		if (d > (UINT64_MAX - ps) / c->ps_per_unit[l])
			return UINT64_MAX;
		ps += d * c->ps_per_unit[l];
	}
	return ps;
}

static inline uint64_t overlap(uint64_t a, uint64_t b, uint64_t s, uint64_t e)
{
	const uint64_t lo = a > s ? a : s, hi = b < e ? b : e;
	return hi > lo ? hi - lo : 0;
}

/* mode=clamp: frozen wall time inside the owner gap [a, b).  Recorded spans are disjoint and in
 * time order, so the scan runs newest-first and stops at the first span that ends before `a`.
 * The heartbeat's OPEN span covers a freeze the heartbeat has not woken from yet (after SIGCONT
 * the CPU thread can read the clock first): if its stamp is stale by more than the threshold,
 * [stamp + period, b) counts too, started no earlier than the newest recorded span's end so the
 * two can never double-count.  The stamp is loaded BEFORE the count (the heartbeat stores them
 * in the opposite order), so a fresh stamp always comes with its span. */
static uint64_t frozen_overlap(const GuestClock *c, uint64_t a, uint64_t b)
{
	const uint64_t hb_raw = c->hb_last_ns.load(std::memory_order_acquire);
	const uint64_t res = c->suspend_resume_wall_ns.load(std::memory_order_acquire);
	const uint64_t idle_res = c->idle_resume_wall_ns.load(std::memory_order_acquire);
	uint64_t hb = res > hb_raw ? res : hb_raw;
	if (idle_res > hb)
		hb = idle_res;
	const uint64_t n = c->fz_count.load(std::memory_order_acquire);
	uint64_t h = 0, newest_end = 0;
	for (uint64_t k = 0; k < n && k < (uint64_t)GUEST_CLOCK_CLAMP_FREEZE_RING; k++) {
		const uint64_t i = (n - 1 - k) % GUEST_CLOCK_CLAMP_FREEZE_RING;
		const uint64_t s = c->fz_start[i].load(std::memory_order_relaxed);
		const uint64_t e = c->fz_end[i].load(std::memory_order_relaxed);
		if (e > newest_end)
			newest_end = e;
		if (e <= a)
			break;
		h += overlap(a, b, s, e);
	}
	if (b > hb && b - hb > c->clamp_hb_threshold_ns) {
		uint64_t s = hb + c->clamp_hb_period_ns;
		if (s < newest_end)
			s = newest_end;
		h += overlap(a, b, s, b);
	}
	return h < b - a ? h : b - a;
}

/* mode=clamp: one owner observation (guest_clock.h, THE RULE).  Advances, records and
 * publishes; returns the new guest value.  A wall reading at or before the previous observation
 * credits nothing.  Fast path (gap <= max_step, nearly every TB/DEC/VIA read, #1985): one wall
 * compare, a relaxed load of the idle mailbox, plain owner stores and the publish -- no
 * heartbeat state is read. */
static inline uint64_t clamp_observe(GuestClock *c, uint64_t wall_ns, bool is_ckpt)
{
	if (wall_ns <= c->ckpt_wall_ns)
		return c->last_returned_ns;
	const uint64_t prev = c->ckpt_wall_ns;
	const uint64_t gap = wall_ns - prev;
	/* Idle notes do not enter the revised rule (a gap is credited in full unless frozen);
	 * drain them so the mailbox cannot grow.  idle_noted_ns keeps the receipt. */
	if (c->pending_idle_ns.load(std::memory_order_relaxed))
		c->pending_idle_ns.exchange(0, std::memory_order_acq_rel);
	uint64_t credit = gap;
	if (gap > c->clamp_max_step_ns) {
		const uint64_t h = frozen_overlap(c, prev, wall_ns);
		if (h > c->clamp_max_step_ns) {
			/* The whole point: a whole-process freeze handed to the guest in one piece is the
			 * jump that resonates.  Cut to max_step, and never repaid. */
			const uint64_t drop = h - c->clamp_max_step_ns;
			credit = gap - drop;
			owner_add(c->clipped_ns, drop);
			owner_add(c->clamp_clips, 1);
		} else {
			/* The CPU thread was busy or blocked (JIT compile, pread, start-up) while the rest
			 * of the process ran: real time, credited in full.  Counted so a quiet run shows
			 * where its long gaps are. */
			owner_add(c->clamp_busy_gaps, 1);
			if (is_ckpt)
				owner_add(c->clamp_busy_gaps_ckpt, 1);
			owner_add(c->clamp_busy_ns, gap);
			owner_add(c->clamp_busy_hist[gap_bucket(gap)], 1);
		}
	}
	if (gap > c->clamp_max_gap_ns.load(std::memory_order_relaxed))
		c->clamp_max_gap_ns.store(gap, std::memory_order_relaxed);
	owner_add(c->clamp_observations, 1);
	c->ckpt_wall_ns = wall_ns;
	c->credited_ns += credit;
	/* credited_ns only grows and every clamp read returns it; fold in published_ns
	 * too so owner reads remain monotonic after a mode=clamp idle-window extrapolation. */
	if (c->credited_ns > c->last_returned_ns)
		c->last_returned_ns = c->credited_ns;
	c->last_returned_ns = publish(c, c->last_returned_ns);
	return c->last_returned_ns;
}

uint64_t GuestClockCheckpoint(GuestClock *c, uint64_t wall_ns, uint64_t cpu_ns)
{
	return GuestClockCheckpointAt(c, wall_ns, cpu_ns, NULL);
}

uint64_t GuestClockCheckpointAt(GuestClock *c, uint64_t wall_ns, uint64_t cpu_ns,
                                const uint64_t *units)
{
	if (c->mode == GUEST_CLOCK_MODE_CLAMP) {
		/* Separate branch so mode=cpu|work below is untouched.  The checkpoint histogram
		 * keeps its meaning (gaps between CHECKPOINTS); clamp_max_gap_ns covers every
		 * observation, reads included. */
		const uint64_t dwall = wall_ns > c->ckpt_wall_ns ? wall_ns - c->ckpt_wall_ns : 0;
		const uint64_t v = clamp_observe(c, wall_ns, true);
		owner_add(c->checkpoints, 1);
		if (dwall > c->max_gap_ns.load(std::memory_order_relaxed))
			c->max_gap_ns.store(dwall, std::memory_order_relaxed);
		owner_add(c->gap_hist[gap_bucket(dwall)], 1);
		return v;
	}
	const uint64_t dwall = wall_ns > c->ckpt_wall_ns ? wall_ns - c->ckpt_wall_ns : 0;
	const uint64_t dcpu = cpu_ns > c->ckpt_cpu_ns ? cpu_ns - c->ckpt_cpu_ns : 0;
	const uint64_t idle = c->pending_idle_ns.exchange(0, std::memory_order_acq_rel);
	uint64_t credit;
	if (c->mode == GUEST_CLOCK_MODE_WORK) {
		uint64_t earned = 0;
		if (units) {
			const uint64_t ps = work_ps_since_ckpt(c, units);
			earned = ps / 1000ull;
			c->ps_carry = ps == UINT64_MAX ? 0 : ps % 1000ull;
		}
		/* credit_idle=0 (the NS_VIRT_TB composition): the note was still made and counted in
		 * idle_noted_ns for the receipt, but earns nothing; the nap earns via the warp slot. */
		const uint64_t want = earned + (c->credit_idle ? idle : 0);
		/* The bucket (header, NO WALL CAP BY DEFAULT): wall refills it, credit drains it, and
		 * whatever is left above the slack is forfeited.  Shadow by default -- it only counts
		 * how often weighted work outran wall -- because clipping would put quiet arms on a
		 * different clock from loaded ones.  Enforced, no stop or slow phase can be spent
		 * later as a burst. */
		const uint64_t available = c->allowance_ns + dwall;
		credit = want;
		if (want > available) {
			owner_add(c->ceiling_hits, 1);
			if (c->enforce_ceiling) {
				credit = available;
				owner_add(c->clipped_ns, want - available);
			}
		}
		const uint64_t left = available > credit ? available - credit : 0;
		c->allowance_ns = left < c->ceiling_slack_ns ? left : c->ceiling_slack_ns;
		owner_add(c->work_credit_ns, earned < credit ? earned : credit);
		if (units) {
			for (int l = 0; l < GUEST_CLOCK_WORK_LANES; l++) {
				if (units[l] > c->ckpt_units[l])
					c->ckpt_units[l] = units[l];
				c->units_seen[l].store(c->ckpt_units[l] - c->base_units[l],
				                       std::memory_order_relaxed);
			}
		}
	} else {
		const uint64_t work = dcpu + idle;
		/* The whole rule: guest time may not outrun wall time, and only CPU work or noted
		 * guest idle can earn it.  A SIGSTOP (wall moves, CPU does not) earns ~0 here. */
		credit = work < dwall ? work : dwall;
		owner_add(c->cpu_credit_ns, dcpu < credit ? dcpu : credit);
		if (work > credit)
			owner_add(c->clipped_ns, work - credit);
	}
	c->credited_ns += credit;
	if (cpu_ns > c->ckpt_cpu_ns)
		c->ckpt_cpu_ns = cpu_ns;
	if (wall_ns > c->ckpt_wall_ns)
		c->ckpt_wall_ns = wall_ns;
	c->cpu_seen_ns.store(c->ckpt_cpu_ns - c->base_cpu_ns, std::memory_order_relaxed);
	owner_add(c->checkpoints, 1);
	if (dwall > c->max_gap_ns.load(std::memory_order_relaxed))
		c->max_gap_ns.store(dwall, std::memory_order_relaxed);
	owner_add(c->gap_hist[gap_bucket(dwall)], 1);
	const uint64_t pub = c->credited_ns > c->last_returned_ns ? c->credited_ns
	                                                           : c->last_returned_ns;
	if (c->mode == GUEST_CLOCK_MODE_WORK) {
		const uint64_t g = pub - c->base_guest_ns, w = c->ckpt_wall_ns - c->base_wall_ns;
		if (g > w && g - w > c->lead_max_ns.load(std::memory_order_relaxed))
			c->lead_max_ns.store(g - w, std::memory_order_relaxed);
	}
	publish(c, pub);
	return pub;
}

bool GuestClockOwnerCheckpointDue(const GuestClock *c, uint64_t wall_ns)
{
	/* mode=clamp: every owner read is itself an observation, so there is nothing to catch up. */
	if (c->mode == GUEST_CLOCK_MODE_CLAMP)
		return false;
	return wall_ns > c->ckpt_wall_ns && wall_ns - c->ckpt_wall_ns >= c->interp_cap_ns;
}

uint64_t GuestClockReadOwner(GuestClock *c, uint64_t wall_ns)
{
	return GuestClockReadOwnerAt(c, wall_ns, NULL);
}

uint64_t GuestClockReadOwnerAt(GuestClock *c, uint64_t wall_ns, const uint64_t *units)
{
	if (c->mode == GUEST_CLOCK_MODE_CLAMP)
		return clamp_observe(c, wall_ns, false);
	if (c->mode == GUEST_CLOCK_MODE_WORK) {
		/* Work-interpolated: exactly what the next checkpoint will credit from work (minus
		 * idle not yet drained), so reads and credit cannot disagree and wall never enters.
		 * Not ceiling-clipped: with an enforced ceiling, a clipped checkpoint leaves time
		 * standing at last_returned until credit catches up. */
		uint64_t v = c->credited_ns;
		if (units) {
			const uint64_t ps = work_ps_since_ckpt(c, units);
			v += ps == UINT64_MAX ? 0 : ps / 1000ull;
		}
		if (v < c->last_returned_ns)
			v = c->last_returned_ns;
		c->last_returned_ns = v;
		publish(c, v);
		return v;
	}
	uint64_t since = wall_ns > c->ckpt_wall_ns ? wall_ns - c->ckpt_wall_ns : 0;
	if (since > c->interp_cap_ns) {
		/* Interpolating further would hand out wall time nobody has shown the CPU thread
		 * earned; stand still at the cap until the next checkpoint credits it (or not). */
		since = c->interp_cap_ns;
		owner_add(c->interp_capped, 1);
	}
	uint64_t v = c->credited_ns + since;
	if (v < c->last_returned_ns)
		v = c->last_returned_ns;
	c->last_returned_ns = v;
	publish(c, v);
	return v;
}

void GuestClockSuspendBegin(GuestClock *c, uint64_t wall_ns, uint64_t cpu_ns,
                            const uint64_t *units)
{
	if (c->suspend_active.load(std::memory_order_relaxed))
		return;
	GuestClockCheckpointAt(c, wall_ns, cpu_ns, units);
	c->suspend_active.store(true, std::memory_order_release);
}

void GuestClockSuspendEnd(GuestClock *c, uint64_t wall_ns, uint64_t cpu_ns,
                          const uint64_t *units)
{
	if (!c->suspend_active.load(std::memory_order_relaxed))
		return;
	c->pending_idle_ns.exchange(0, std::memory_order_acq_rel);
	if (wall_ns > c->ckpt_wall_ns)
		c->ckpt_wall_ns = wall_ns;
	if (cpu_ns > c->ckpt_cpu_ns)
		c->ckpt_cpu_ns = cpu_ns;
	if (units) {
		for (int l = 0; l < GUEST_CLOCK_WORK_LANES; l++) {
			if (units[l] > c->ckpt_units[l])
				c->ckpt_units[l] = units[l];
		}
	}
	/* Publish the resume wall anchor before clearing suspend_active so the heartbeat thread
	 * never computes a false freeze span across the sleep window. */
	c->suspend_resume_wall_ns.store(c->ckpt_wall_ns, std::memory_order_release);
	c->suspend_active.store(false, std::memory_order_release);
}

void GuestClockIdleBegin(GuestClock *c, uint64_t wall_ns, uint64_t max_sleep_ns)
{
	if (c->mode != GUEST_CLOCK_MODE_CLAMP ||
	    c->suspend_active.load(std::memory_order_relaxed))
		return;
	const uint64_t seq = c->idle_seq.load(std::memory_order_relaxed);
	if ((seq & 3ull) != 0)
		return;
	/* Settle any active-window gap and freeze overlap before relaxing the heartbeat. */
	clamp_observe(c, wall_ns, false);
	const uint64_t start = c->ckpt_wall_ns;
	const uint64_t max_w = (max_sleep_ns > UINT64_MAX - start)
	                     ? UINT64_MAX : (start + max_sleep_ns);
	/* Seqlock write protocol (C++11 / ARMv8): store odd seq, then a release fence
	 * (DMB ISH) so the subsequent relaxed payload stores cannot float ahead of seq+1,
	 * then publish even-active seq+2 with seq_cst. */
	c->idle_seq.store(seq + 1ull, std::memory_order_relaxed);
	std::atomic_thread_fence(std::memory_order_release);
	c->idle_base_guest_ns.store(c->credited_ns, std::memory_order_relaxed);
	c->idle_start_wall_ns.store(start, std::memory_order_relaxed);
	c->idle_max_wall_ns.store(max_w, std::memory_order_relaxed);
	c->idle_seq.store(seq + 2ull, std::memory_order_seq_cst);
	owner_add(c->idle_relax_entries, 1);
}

uint64_t GuestClockIdleEnd(GuestClock *c, uint64_t wall_ns)
{
	const uint64_t seq = c->idle_seq.load(std::memory_order_relaxed);
	if ((seq & 3ull) != 2ull)
		return c->last_returned_ns;
	const uint64_t start = c->idle_start_wall_ns.load(std::memory_order_relaxed);
	const uint64_t max_w = c->idle_max_wall_ns.load(std::memory_order_relaxed);
	const uint64_t actual = wall_ns > start ? wall_ns - start : 0;
	const uint64_t oversleep = wall_ns > max_w ? wall_ns - max_w : 0;
	if (c->pending_idle_ns.load(std::memory_order_relaxed))
		c->pending_idle_ns.exchange(0, std::memory_order_acq_rel);
	uint64_t credit = actual;
	if (oversleep > c->clamp_hb_threshold_ns && oversleep > c->clamp_max_step_ns) {
		/* Whole-process freeze during the bounded nap: oversleep beyond the
		 * scheduled cap is clamped to max_step without needing a 2 kHz heartbeat. */
		const uint64_t drop = oversleep - c->clamp_max_step_ns;
		credit = actual > drop ? actual - drop : 0;
		owner_add(c->clipped_ns, drop);
		owner_add(c->clamp_clips, 1);
	}
	if (actual > c->clamp_max_gap_ns.load(std::memory_order_relaxed))
		c->clamp_max_gap_ns.store(actual, std::memory_order_relaxed);
	owner_add(c->clamp_observations, 1);
	if (wall_ns > c->ckpt_wall_ns)
		c->ckpt_wall_ns = wall_ns;
	c->credited_ns += credit;
	if (c->credited_ns > c->last_returned_ns)
		c->last_returned_ns = c->credited_ns;
	/* Publish the settled value and resume wall anchor BEFORE clearing idle_seq so:
	 *  - non-owner readers that see idle_seq inactive immediately see the new published_ns,
	 *  - the waking heartbeat thread anchors at >= ckpt_wall_ns and records no false freeze. */
	c->last_returned_ns = publish(c, c->last_returned_ns);
	c->idle_resume_wall_ns.store(c->ckpt_wall_ns, std::memory_order_release);
	c->idle_seq.store(seq + 2ull, std::memory_order_seq_cst);
	return c->last_returned_ns;
}

uint64_t GuestClockReadPublishedAt(GuestClock *c, uint64_t wall_ns)
{
	if (c->mode != GUEST_CLOCK_MODE_CLAMP ||
	    c->suspend_active.load(std::memory_order_acquire))
		return c->published_ns.load(std::memory_order_acquire);
	const uint64_t s1 = c->idle_seq.load(std::memory_order_acquire);
	if ((s1 & 3ull) != 2ull)
		return c->published_ns.load(std::memory_order_acquire);
	const uint64_t base = c->idle_base_guest_ns.load(std::memory_order_relaxed);
	const uint64_t start = c->idle_start_wall_ns.load(std::memory_order_relaxed);
	const uint64_t max_w = c->idle_max_wall_ns.load(std::memory_order_relaxed);
	std::atomic_thread_fence(std::memory_order_acquire);
	const uint64_t s2 = c->idle_seq.load(std::memory_order_relaxed);
	if (s1 != s2)
		return c->published_ns.load(std::memory_order_acquire);
	const uint64_t w = wall_ns < max_w ? wall_ns : max_w;
	const uint64_t v = w > start ? base + (w - start) : base;
	return publish(c, v);
}

uint64_t GuestClockNoteIdle(GuestClock *c, GuestClockIdleKind kind, uint64_t slept_ns)
{
	if ((unsigned)kind >= (unsigned)GUEST_CLOCK_IDLE_N)
		return 0;
	uint64_t v = slept_ns;
	if (v > c->idle_ceiling_ns) {
		v = c->idle_ceiling_ns;
		c->idle_ceiled[kind].fetch_add(1, std::memory_order_relaxed);
	}
	c->idle_notes[kind].fetch_add(1, std::memory_order_relaxed);
	c->idle_noted_ns[kind].fetch_add(v, std::memory_order_relaxed);
	c->pending_idle_ns.fetch_add(v, std::memory_order_acq_rel);
	return v;
}

void GuestClockSnapshot(const GuestClock *c, uint64_t wall_now_ns, GuestClockReport *out)
{
	const uint64_t guest = GuestClockReadPublished(c) - c->base_guest_ns;
	const uint64_t wall = wall_now_ns > c->base_wall_ns ? wall_now_ns - c->base_wall_ns : 0;
	memset(out, 0, sizeof(*out));
	out->guest_s = (double)guest / 1e9;
	out->wall_s = (double)wall / 1e9;
	out->cpu_s = (double)c->cpu_seen_ns.load(std::memory_order_relaxed) / 1e9;
	out->nap_s = (double)c->idle_noted_ns[GUEST_CLOCK_IDLE_NAP].load(std::memory_order_relaxed) / 1e9;
	out->mmio_s = (double)c->idle_noted_ns[GUEST_CLOCK_IDLE_MMIO].load(std::memory_order_relaxed) / 1e9;
	out->clipped_s = (double)c->clipped_ns.load(std::memory_order_relaxed) / 1e9;
	/* wall/guest: 1 on an unloaded host, ~2 under a 50/50 SIGSTOP duty cycle.  0 when no
	 * guest time has been credited yet (reported, not divided by). */
	out->ratio = guest ? (double)wall / (double)guest : 0.0;
	out->max_gap_ms = (double)c->max_gap_ns.load(std::memory_order_relaxed) / 1e6;
	out->checkpoints = c->checkpoints.load(std::memory_order_relaxed);
	out->interp_capped = c->interp_capped.load(std::memory_order_relaxed);
	out->nap_notes = c->idle_notes[GUEST_CLOCK_IDLE_NAP].load(std::memory_order_relaxed);
	out->mmio_notes = c->idle_notes[GUEST_CLOCK_IDLE_MMIO].load(std::memory_order_relaxed);
	out->nap_ceiled = c->idle_ceiled[GUEST_CLOCK_IDLE_NAP].load(std::memory_order_relaxed);
	out->mmio_ceiled = c->idle_ceiled[GUEST_CLOCK_IDLE_MMIO].load(std::memory_order_relaxed);
	for (int i = 0; i < GUEST_CLOCK_GAP_BUCKETS; i++)
		out->gap_hist[i] = c->gap_hist[i].load(std::memory_order_relaxed);
	out->mode = c->mode;
	out->enforce_ceiling = c->enforce_ceiling;
	out->units_total = 0;
	for (int l = 0; l < GUEST_CLOCK_WORK_LANES; l++) {
		out->units[l] = c->units_seen[l].load(std::memory_order_relaxed);
		out->units_total += out->units[l];
		out->ns_per_unit[l] = (double)c->ps_per_unit[l] / 1000.0;
	}
	out->ceiling_hits = c->ceiling_hits.load(std::memory_order_relaxed);
	out->work_s = (double)c->work_credit_ns.load(std::memory_order_relaxed) / 1e9;
	out->lead_max_ms = (double)c->lead_max_ns.load(std::memory_order_relaxed) / 1e6;
	out->max_step_ms = (double)c->clamp_max_step_ns / 1e6;
	out->clamp_max_gap_ms = (double)c->clamp_max_gap_ns.load(std::memory_order_relaxed) / 1e6;
	out->clamp_observations = c->clamp_observations.load(std::memory_order_relaxed);
	out->clamp_clips = c->clamp_clips.load(std::memory_order_relaxed);
	out->frozen_ms = (double)c->frozen_ns.load(std::memory_order_relaxed) / 1e6;
	out->frozen_events = c->fz_count.load(std::memory_order_relaxed);
	out->busy_gaps = c->clamp_busy_gaps.load(std::memory_order_relaxed);
	out->busy_gaps_ckpt = c->clamp_busy_gaps_ckpt.load(std::memory_order_relaxed);
	out->busy_ms = (double)c->clamp_busy_ns.load(std::memory_order_relaxed) / 1e6;
	for (int i = 0; i < GUEST_CLOCK_GAP_BUCKETS; i++)
		out->busy_hist[i] = c->clamp_busy_hist[i].load(std::memory_order_relaxed);
	out->hb_beats = c->hb_beats.load(std::memory_order_relaxed);
	out->hb_max_gap_ms = (double)c->hb_max_gap_ns.load(std::memory_order_relaxed) / 1e6;
	out->idle_relax_entries = c->idle_relax_entries.load(std::memory_order_relaxed);
	out->idle_relax_parks = c->idle_relax_parks.load(std::memory_order_relaxed);
}

static const uint32_t kGuestClockStateTag = 0x4B4C4347u; /* "GCLK" */
static const uint16_t kGuestClockStateVersion = 1u;

bool GuestClock::SaveState(DeviceStateWriter &w) const
{
	if (!w.BeginBlock(kGuestClockStateTag, kGuestClockStateVersion))
		return false;

	if (!w.WriteI32(this->mode) ||
	    !w.WriteU64(this->interp_cap_ns) ||
	    !w.WriteU64(this->idle_ceiling_ns) ||
	    !w.WriteBool(this->enforce_ceiling != 0) ||
	    !w.WriteBool(this->credit_idle != 0) ||
	    !w.WriteU64(this->ceiling_slack_ns) ||
	    !w.WriteU64(this->clamp_max_step_ns) ||
	    !w.WriteU64(this->clamp_hb_period_ns) ||
	    !w.WriteU64(this->clamp_hb_threshold_ns))
		return false;

	for (int l = 0; l < GUEST_CLOCK_WORK_LANES; ++l) {
		if (!w.WriteU64(this->ps_per_unit[l]))
			return false;
	}

	if (!w.WriteU64(this->base_guest_ns) ||
	    !w.WriteU64(this->credited_ns) ||
	    !w.WriteU64(this->last_returned_ns) ||
	    !w.WriteU64(this->published_ns.load(std::memory_order_relaxed)) ||
	    !w.WriteU64(this->allowance_ns) ||
	    !w.WriteU64(this->ps_carry) ||
	    !w.WriteU64(this->pending_idle_ns.load(std::memory_order_relaxed)) ||
	    !w.WriteBool(this->suspend_active.load(std::memory_order_relaxed)) ||
	    !w.WriteU64(this->fz_count.load(std::memory_order_relaxed)) ||
	    !w.WriteU64(this->frozen_ns.load(std::memory_order_relaxed)))
		return false;

	/* Cumulative guest/report telemetry (host-anchor-independent). */
	if (!w.WriteU64(this->checkpoints.load(std::memory_order_relaxed)) ||
	    !w.WriteU64(this->cpu_credit_ns.load(std::memory_order_relaxed)) ||
	    !w.WriteU64(this->clipped_ns.load(std::memory_order_relaxed)) ||
	    !w.WriteU64(this->cpu_seen_ns.load(std::memory_order_relaxed)) ||
	    !w.WriteU64(this->max_gap_ns.load(std::memory_order_relaxed)) ||
	    !w.WriteU64(this->interp_capped.load(std::memory_order_relaxed)) ||
	    !w.WriteU64(this->work_credit_ns.load(std::memory_order_relaxed)) ||
	    !w.WriteU64(this->ceiling_hits.load(std::memory_order_relaxed)) ||
	    !w.WriteU64(this->lead_max_ns.load(std::memory_order_relaxed)) ||
	    !w.WriteU64(this->clamp_observations.load(std::memory_order_relaxed)) ||
	    !w.WriteU64(this->clamp_clips.load(std::memory_order_relaxed)) ||
	    !w.WriteU64(this->clamp_max_gap_ns.load(std::memory_order_relaxed)) ||
	    !w.WriteU64(this->clamp_busy_gaps.load(std::memory_order_relaxed)) ||
	    !w.WriteU64(this->clamp_busy_gaps_ckpt.load(std::memory_order_relaxed)) ||
	    !w.WriteU64(this->clamp_busy_ns.load(std::memory_order_relaxed)) ||
	    !w.WriteU64(this->hb_beats.load(std::memory_order_relaxed)) ||
	    !w.WriteU64(this->hb_max_gap_ns.load(std::memory_order_relaxed)))
		return false;

	for (int i = 0; i < GUEST_CLOCK_GAP_BUCKETS; ++i) {
		if (!w.WriteU64(this->gap_hist[i].load(std::memory_order_relaxed)) ||
		    !w.WriteU64(this->clamp_busy_hist[i].load(std::memory_order_relaxed)))
			return false;
	}
	for (int l = 0; l < GUEST_CLOCK_WORK_LANES; ++l) {
		if (!w.WriteU64(this->units_seen[l].load(std::memory_order_relaxed)))
			return false;
	}
	for (int k = 0; k < GUEST_CLOCK_IDLE_N; ++k) {
		if (!w.WriteU64(this->idle_noted_ns[k].load(std::memory_order_relaxed)) ||
		    !w.WriteU64(this->idle_notes[k].load(std::memory_order_relaxed)) ||
		    !w.WriteU64(this->idle_ceiled[k].load(std::memory_order_relaxed)))
			return false;
	}
	return w.EndBlock();
}

bool GuestClock::LoadState(DeviceStateReader &r, uint64_t fresh_wall_ns,
                           uint64_t fresh_cpu_ns, const uint64_t *fresh_units)
{
	DeviceStateReader sub;
	if (!r.ReadBlock(kGuestClockStateTag, kGuestClockStateVersion, &sub))
		return false;

	int32_t mode_v = 0;
	uint64_t interp_cap_v = 0, idle_ceiling_v = 0;
	bool enforce_ceiling_v = false, credit_idle_v = false;
	uint64_t ceiling_slack_v = 0;
	uint64_t clamp_max_step_v = 0, clamp_hb_period_v = 0, clamp_hb_threshold_v = 0;
	uint64_t ps_per_unit_v[GUEST_CLOCK_WORK_LANES];
	uint64_t base_guest_v = 0, credited_v = 0, last_returned_v = 0, published_v = 0;
	uint64_t allowance_v = 0, ps_carry_v = 0, pending_idle_v = 0;
	bool suspend_active_v = false;
	uint64_t fz_count_v = 0, frozen_v = 0;

	uint64_t checkpoints_v = 0, cpu_credit_v = 0, clipped_v = 0, cpu_seen_v = 0;
	uint64_t max_gap_v = 0, interp_capped_v = 0, work_credit_v = 0;
	uint64_t ceiling_hits_v = 0, lead_max_v = 0;
	uint64_t clamp_obs_v = 0, clamp_clips_v = 0, clamp_max_gap_v = 0;
	uint64_t clamp_busy_gaps_v = 0, clamp_busy_gaps_ckpt_v = 0, clamp_busy_ns_v = 0;
	uint64_t hb_beats_v = 0, hb_max_gap_v = 0;
	uint64_t gap_hist_v[GUEST_CLOCK_GAP_BUCKETS];
	uint64_t clamp_busy_hist_v[GUEST_CLOCK_GAP_BUCKETS];
	uint64_t units_seen_v[GUEST_CLOCK_WORK_LANES];
	uint64_t idle_noted_v[GUEST_CLOCK_IDLE_N];
	uint64_t idle_notes_v[GUEST_CLOCK_IDLE_N];
	uint64_t idle_ceiled_v[GUEST_CLOCK_IDLE_N];

	if (!sub.ReadI32(&mode_v) ||
	    !sub.ReadU64(&interp_cap_v) ||
	    !sub.ReadU64(&idle_ceiling_v) ||
	    !sub.ReadBool(&enforce_ceiling_v) ||
	    !sub.ReadBool(&credit_idle_v) ||
	    !sub.ReadU64(&ceiling_slack_v) ||
	    !sub.ReadU64(&clamp_max_step_v) ||
	    !sub.ReadU64(&clamp_hb_period_v) ||
	    !sub.ReadU64(&clamp_hb_threshold_v))
		return false;

	for (int l = 0; l < GUEST_CLOCK_WORK_LANES; ++l) {
		if (!sub.ReadU64(&ps_per_unit_v[l]))
			return false;
	}

	if (!sub.ReadU64(&base_guest_v) ||
	    !sub.ReadU64(&credited_v) ||
	    !sub.ReadU64(&last_returned_v) ||
	    !sub.ReadU64(&published_v) ||
	    !sub.ReadU64(&allowance_v) ||
	    !sub.ReadU64(&ps_carry_v) ||
	    !sub.ReadU64(&pending_idle_v) ||
	    !sub.ReadBool(&suspend_active_v) ||
	    !sub.ReadU64(&fz_count_v) ||
	    !sub.ReadU64(&frozen_v))
		return false;

	if (!sub.ReadU64(&checkpoints_v) ||
	    !sub.ReadU64(&cpu_credit_v) ||
	    !sub.ReadU64(&clipped_v) ||
	    !sub.ReadU64(&cpu_seen_v) ||
	    !sub.ReadU64(&max_gap_v) ||
	    !sub.ReadU64(&interp_capped_v) ||
	    !sub.ReadU64(&work_credit_v) ||
	    !sub.ReadU64(&ceiling_hits_v) ||
	    !sub.ReadU64(&lead_max_v) ||
	    !sub.ReadU64(&clamp_obs_v) ||
	    !sub.ReadU64(&clamp_clips_v) ||
	    !sub.ReadU64(&clamp_max_gap_v) ||
	    !sub.ReadU64(&clamp_busy_gaps_v) ||
	    !sub.ReadU64(&clamp_busy_gaps_ckpt_v) ||
	    !sub.ReadU64(&clamp_busy_ns_v) ||
	    !sub.ReadU64(&hb_beats_v) ||
	    !sub.ReadU64(&hb_max_gap_v))
		return false;

	for (int i = 0; i < GUEST_CLOCK_GAP_BUCKETS; ++i) {
		if (!sub.ReadU64(&gap_hist_v[i]) ||
		    !sub.ReadU64(&clamp_busy_hist_v[i]))
			return false;
	}
	for (int l = 0; l < GUEST_CLOCK_WORK_LANES; ++l) {
		if (!sub.ReadU64(&units_seen_v[l]))
			return false;
	}
	for (int k = 0; k < GUEST_CLOCK_IDLE_N; ++k) {
		if (!sub.ReadU64(&idle_noted_v[k]) ||
		    !sub.ReadU64(&idle_notes_v[k]) ||
		    !sub.ReadU64(&idle_ceiled_v[k]))
			return false;
	}
	if (!sub.ExpectEOF())
		return false;

	if (mode_v != GUEST_CLOCK_MODE_HOST &&
	    mode_v != GUEST_CLOCK_MODE_CPU &&
	    mode_v != GUEST_CLOCK_MODE_WORK &&
	    mode_v != GUEST_CLOCK_MODE_CLAMP)
		return false;

	/* Commit restored state and re-anchor host wall/CPU baselines cleanly so
	 * guest time remains frozen across disk save/restore with zero false clips. */
	this->mode = mode_v;
	this->interp_cap_ns = interp_cap_v;
	this->idle_ceiling_ns = idle_ceiling_v;
	this->enforce_ceiling = enforce_ceiling_v ? 1 : 0;
	this->credit_idle = credit_idle_v ? 1 : 0;
	this->ceiling_slack_ns = ceiling_slack_v;
	this->clamp_max_step_ns = clamp_max_step_v;
	this->clamp_hb_period_ns = clamp_hb_period_v;
	this->clamp_hb_threshold_ns = clamp_hb_threshold_v;
	for (int l = 0; l < GUEST_CLOCK_WORK_LANES; ++l) {
		this->ps_per_unit[l] = ps_per_unit_v[l];
		const uint64_t u = fresh_units ? fresh_units[l] : 0;
		this->base_units[l] = u;
		this->ckpt_units[l] = u;
		this->units_seen[l].store(units_seen_v[l], std::memory_order_relaxed);
	}

	this->base_guest_ns = base_guest_v;
	this->base_wall_ns = fresh_wall_ns;
	this->base_cpu_ns = fresh_cpu_ns;
	this->credited_ns = credited_v;
	this->ckpt_wall_ns = fresh_wall_ns;
	this->ckpt_cpu_ns = fresh_cpu_ns;
	this->last_returned_ns = last_returned_v;
	this->published_ns.store(published_v, std::memory_order_relaxed);
	this->allowance_ns = allowance_v;
	this->ps_carry = ps_carry_v;
	this->pending_idle_ns.store(pending_idle_v, std::memory_order_relaxed);

	this->checkpoints.store(checkpoints_v, std::memory_order_relaxed);
	this->cpu_credit_ns.store(cpu_credit_v, std::memory_order_relaxed);
	this->clipped_ns.store(clipped_v, std::memory_order_relaxed);
	this->cpu_seen_ns.store(cpu_seen_v, std::memory_order_relaxed);
	this->max_gap_ns.store(max_gap_v, std::memory_order_relaxed);
	this->interp_capped.store(interp_capped_v, std::memory_order_relaxed);
	this->work_credit_ns.store(work_credit_v, std::memory_order_relaxed);
	this->ceiling_hits.store(ceiling_hits_v, std::memory_order_relaxed);
	this->lead_max_ns.store(lead_max_v, std::memory_order_relaxed);
	this->clamp_observations.store(clamp_obs_v, std::memory_order_relaxed);
	this->clamp_clips.store(clamp_clips_v, std::memory_order_relaxed);
	this->clamp_max_gap_ns.store(clamp_max_gap_v, std::memory_order_relaxed);
	this->clamp_busy_gaps.store(clamp_busy_gaps_v, std::memory_order_relaxed);
	this->clamp_busy_gaps_ckpt.store(clamp_busy_gaps_ckpt_v, std::memory_order_relaxed);
	this->clamp_busy_ns.store(clamp_busy_ns_v, std::memory_order_relaxed);
	for (int i = 0; i < GUEST_CLOCK_GAP_BUCKETS; ++i) {
		this->gap_hist[i].store(gap_hist_v[i], std::memory_order_relaxed);
		this->clamp_busy_hist[i].store(clamp_busy_hist_v[i], std::memory_order_relaxed);
	}
	for (int k = 0; k < GUEST_CLOCK_IDLE_N; ++k) {
		this->idle_noted_ns[k].store(idle_noted_v[k], std::memory_order_relaxed);
		this->idle_notes[k].store(idle_notes_v[k], std::memory_order_relaxed);
		this->idle_ceiled[k].store(idle_ceiled_v[k], std::memory_order_relaxed);
	}

	/* Re-anchor heartbeat & clear stale host-timestamp freeze ring entries so
	 * future clamp observations cannot misread pre-save wall stamps as freezes. */
	this->hb_last_ns.store(fresh_wall_ns, std::memory_order_release);
	this->hb_beats.store(hb_beats_v, std::memory_order_relaxed);
	this->hb_max_gap_ns.store(hb_max_gap_v, std::memory_order_relaxed);
	this->fz_count.store(fz_count_v, std::memory_order_release);
	this->frozen_ns.store(frozen_v, std::memory_order_relaxed);
	for (int i = 0; i < GUEST_CLOCK_CLAMP_FREEZE_RING; ++i) {
		this->fz_start[i].store(0, std::memory_order_relaxed);
		this->fz_end[i].store(0, std::memory_order_relaxed);
	}
	this->suspend_resume_wall_ns.store(fresh_wall_ns, std::memory_order_release);
	this->suspend_active.store(suspend_active_v, std::memory_order_release);
	/* Reset owner-driven idle-relaxation seqlock so restored clocks never
	 * extrapolate against pre-save host wall timestamps. */
	this->idle_seq.store(0, std::memory_order_release);
	this->idle_base_guest_ns.store(published_v, std::memory_order_relaxed);
	this->idle_start_wall_ns.store(fresh_wall_ns, std::memory_order_relaxed);
	this->idle_max_wall_ns.store(fresh_wall_ns, std::memory_order_relaxed);
	this->idle_resume_wall_ns.store(fresh_wall_ns, std::memory_order_release);
	return true;
}

bool GuestClock::LoadState(DeviceStateReader &r)
{
	return LoadState(r, this->ckpt_wall_ns, this->ckpt_cpu_ns, this->ckpt_units);
}
