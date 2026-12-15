/*
 *  virt_clock.cpp - Machine Layer M2 virtual clock (see virt_clock.h / MACHINE-LAYER-PLAN §2c).
 *
 *  Threading: dec_set_value/dec_set_tb/tb_offset are CPU-thread-owned (all guest
 *  SPR traffic runs on the CPU thread via the interpreter slow path). The
 *  gen/armed/pending state crosses to the scheduler pump thread -> atomics.
 *  Ratio math uses unsigned __int128: ns up to host-uptime scale (~1e14) times
 *  tb_freq (25e6) overflows uint64.
 */

#include "virt_clock.h"
#include "device_state_codec.h"
#include "ns_virt_tick.h"   /* #1950 increment 2: work->TB rounding helpers (header-only) */
#include <string.h>
#include <stdlib.h>   /* getenv — gated [DEC-PROBE] diagnostic only */

VirtClock g_virt_clock;   // zero-initialized: now_ns==NULL -> VirtClockReady()==false

// NS_M18 S3 T3: host-DEC-arming suppression flag (NK supervisor owns DEC). Pure
// module state — default false (byte-identical); flipped only by the gated glue
// path via VirtClockSuppressHostDEC(). No gate symbol here so the standalone
// virt_clock/exc_chain unit tests link without ppc-cpu.o.
static bool g_vclk_host_dec_suppressed = false;
void VirtClockSuppressHostDEC(bool on) { g_vclk_host_dec_suppressed = on; }

static inline bool dec_lifecycle_on(const VirtClock *c)
{
	return __atomic_load_n(&c->dec_lifecycle.configured, __ATOMIC_RELAXED) != 0;
}

/* Diagnostic call sites are ordinary CPU/pump-thread code, never signal
 * handlers. A tiny private spin lock therefore makes the fixed ledger
 * race-free without introducing a machine/device lock or changing scheduling
 * when the immutable default-off gate is false. */
static void dec_lifecycle_lock(VirtClockDECLifecycleLedger *l)
{
	while (__atomic_test_and_set(&l->lock, __ATOMIC_ACQUIRE)) { }
}

static void dec_lifecycle_unlock(VirtClockDECLifecycleLedger *l)
{
	__atomic_clear(&l->lock, __ATOMIC_RELEASE);
}

static VirtClockDECLifecycleEpisode *dec_lifecycle_row_locked(
	VirtClockDECLifecycleLedger *l, uint32_t generation, bool create)
{
	if (!generation) { l->ownership_lost = 1; return NULL; }
	if (!l->base_generation) l->base_generation = generation;
	const uint32_t index = generation - l->base_generation;
	if (index >= VIRT_CLOCK_DEC_LIFECYCLE_CAP) {
		l->overflow = 1; return NULL;
	}
	VirtClockDECLifecycleEpisode *r = &l->rows[index];
	if (!r->valid && create) {
		r->valid = 1; r->dec_generation = generation;
		r->fe06_generation = l->fe06_generation;
		if (index + 1 > l->count) l->count = (uint16_t)(index + 1);
	} else if (!r->valid || r->dec_generation != generation) {
		l->ownership_lost = 1; return NULL;
	}
	return r;
}

void VirtClockDECLifecycleConfigure(VirtClock *c)
{
	__atomic_store_n(&c->dec_lifecycle.configured, 1, __ATOMIC_RELEASE);
}

void VirtClockDECLifecycleRefuse(VirtClock *c)
{
	c->dec_lifecycle.invalid_config = 1;
}

void VirtClockDECLifecycleAuthenticate(VirtClock *c, uint64_t fe06_generation)
{
	if (!dec_lifecycle_on(c)) return;
	VirtClockDECLifecycleLedger *l = &c->dec_lifecycle;
	dec_lifecycle_lock(l);
	if (l->authenticated) {
		if (l->fe06_generation != fe06_generation) l->ownership_lost = 1;
		dec_lifecycle_unlock(l); return;
	}
	l->authenticated = 1; l->fe06_generation = fe06_generation;
	const uint64_t arm = __atomic_load_n(&c->dec_arm_word, __ATOMIC_ACQUIRE);
	const uint32_t pending_gen = __atomic_load_n(&c->dec_pending_generation,
	                                            __ATOMIC_ACQUIRE);
	if (pending_gen || VirtClockDECPending(c)) {
		/* A condition fired before exact FE06 ENTRY; its owner cannot be recovered
		 * merely from the current arm word, so do not retroactively adopt it. */
		l->ownership_lost = 1;
	} else if (arm & 1) {
		VirtClockDECLifecycleEpisode *r = dec_lifecycle_row_locked(
		        l, (uint32_t)(arm >> 1), true);
		if (r) {
			r->adopted = 1; r->armed_at_auth = 1;
			r->write_value = c->dec_set_value;
			r->write_pc = c->dec_write_note_pc;
			r->write_tb = c->dec_set_tb;
		}
	}
	dec_lifecycle_unlock(l);
}

static void dec_lifecycle_note_write_locked(VirtClock *c, uint32_t generation,
	uint32_t value, uint32_t pc, uint64_t tb)
{
	VirtClockDECLifecycleLedger *l = &c->dec_lifecycle;
	if (l->authenticated && !l->ownership_lost) {
		VirtClockDECLifecycleEpisode *r = dec_lifecycle_row_locked(l, generation, true);
		if (r) {
			if (r->write_tb || (r->adopted && r->dec_generation == generation))
				l->ownership_lost = 1;
			else {
				r->write_value = value; r->write_pc = pc; r->write_tb = tb;
				r->write_seq = ++l->event_seq;
				++l->writes;
			}
		}
	}
}

static void dec_latch_condition_locked(VirtClock *c, uint32_t generation,
	uint8_t source)
{
	VirtClockDECLifecycleLedger *l = &c->dec_lifecycle;
	const uint32_t prior = __atomic_load_n(&c->dec_pending_generation,
	                                      __ATOMIC_RELAXED);
	__atomic_store_n(&c->dec_pending_generation, generation, __ATOMIC_RELEASE);
	__atomic_store_n(&c->dec_pending, 1, __ATOMIC_RELEASE);
	__atomic_fetch_add(&c->dec_expiries, 1, __ATOMIC_RELAXED);
	if (prior && prior != generation) l->ownership_lost = 1;
	if (l->authenticated && !l->ownership_lost) {
		VirtClockDECLifecycleEpisode *r = dec_lifecycle_row_locked(l, generation, false);
		if (!r || l->pending_generation || r->expiry_source)
			l->ownership_lost = 1;
		else {
			r->expiry_source = source; r->pending_latched = 1;
			r->latch_seq = ++l->event_seq;
			l->pending_generation = generation; ++l->expiries;
		}
	}
}

void VirtClockInit(VirtClock *c, uint32_t tb_freq_hz, uint64_t (*now_ns)(void *), void *opaque)
{
	memset(c, 0, sizeof(*c));
	c->tb_freq_hz = tb_freq_hz ? tb_freq_hz : 25000000u;
	c->now_ns = now_ns;
	c->opaque = opaque;
	c->time_scale = 1;
	c->host_anchor_ns = now_ns ? now_ns(opaque) : 0;
	c->guest_anchor_ns = c->host_anchor_ns;
}

uint32_t VirtClockParseTimeScale(const char *value)
{
	if (!value || !*value)
		return 1;
	uint32_t scale = 0;
	for (const char *p = value; *p; ++p) {
		if (*p < '0' || *p > '9')
			return 1;
		scale = scale * 10u + (uint32_t)(*p - '0');
		if (scale > 16)
			return 1;
	}
	return scale >= 1 ? scale : 1;
}

static uint64_t scaled_now_ns(const VirtClock *c, uint64_t host_now_ns)
{
	if (c->time_scale == 1 && c->guest_anchor_ns == c->host_anchor_ns)
		return host_now_ns;
	const uint64_t elapsed = host_now_ns - c->host_anchor_ns;
	return c->guest_anchor_ns +
	       (uint64_t)((unsigned __int128)elapsed * c->time_scale);
}

void VirtClockSetTimeScale(VirtClock *c, uint32_t scale)
{
	if (scale < 1 || scale > 16)
		scale = 1;
	const uint64_t host_now_ns = c->now_ns ? c->now_ns(c->opaque) : 0;
	const uint64_t guest_now_ns = scaled_now_ns(c, host_now_ns);
	c->host_anchor_ns = host_now_ns;
	c->guest_anchor_ns = guest_now_ns;
	c->time_scale = scale;
}

uint64_t VirtClockNowNS(VirtClock *c)
{
	const uint64_t host_now_ns = c->now_ns ? c->now_ns(c->opaque) : 0;
	return scaled_now_ns(c, host_now_ns);
}

static inline uint64_t ns_to_tb(const VirtClock *c, uint64_t ns)
{
	/* Exact 25 MHz fast-path avoids 128-bit __udivmodti4 (25e6 / 1e9 == 1 / 40). */
	if (__builtin_expect(c->tb_freq_hz == 25000000u, 1))
		return ns / 40u;
	return (uint64_t)(((unsigned __int128)ns * c->tb_freq_hz) / 1000000000u);
}

static inline uint64_t tb_to_ns(const VirtClock *c, uint64_t tb)
{
	return (uint64_t)(((unsigned __int128)tb * 1000000000u) / c->tb_freq_hz);
}

/* Raw (offset-free) TB.  Work timebase: floor(work * num / den), the read rounding DOWN
 * (ns_virt_tb_from_work).  Otherwise the original host-ns-derived value. */
static inline uint64_t tb_raw(VirtClock *c)
{
	if (c->work_src)
		return ns_virt_tb_from_work(*c->work_src, c->work_tb_num, c->work_tb_den);
	return ns_to_tb(c, VirtClockNowNS(c));
}

uint64_t VirtClockTB(VirtClock *c)
{
	c->tb_reads++;                                 // CPU-thread-only counter
	return tb_raw(c) + c->tb_offset;
}

uint64_t VirtClockRawTB(VirtClock *c)
{
	c->tb_reads++;
	return tb_raw(c);
}

/* The DEC's count base.  Host timebase: the full TB, offset included -- the original
 * behaviour, kept byte-identical.  Work timebase: the raw TB, so a guest mttbl/mttbu between
 * an mtdec and its expiry does not move the expiry (OEA: separate registers), and so the work
 * deadline computed at the write stays exactly equal to the lazy read-side check (a TB write
 * would otherwise shift one and not the other). */
static inline uint64_t dec_base_tb(VirtClock *c)
{
	return c->work_src ? VirtClockRawTB(c) : VirtClockTB(c);
}

bool VirtClockUseWorkTimebase(VirtClock *c, const uint64_t *work_src, uint64_t num,
                              uint64_t den, void (*on_dec_work)(void *, uint64_t, uint32_t))
{
	if (!work_src || !num || !den)
		return false;
	if (c->tb_reads || c->mfspr_dec_reads || c->mtspr_dec_writes || c->tb_writes)
		return false;   /* something already saw the host TB: a switch now could go backwards */
	c->work_src = work_src;
	c->work_tb_num = num;
	c->work_tb_den = den;
	c->on_dec_work = on_dec_work;
	return true;
}

/* Consume the outstanding arm and latch the condition. (rev 2 finding C1)
 * The generation check and the arm-consume are ONE compare-exchange on the
 * fused word - a stale event can never steal a fresh generation's arm. */
static void dec_latch_condition(VirtClock *c, uint32_t generation, uint8_t source)
{
	if (!dec_lifecycle_on(c)) {
		/* Preserve the original default-off machine path exactly. */
		__atomic_store_n(&c->dec_pending, 1, __ATOMIC_RELEASE);
		__atomic_fetch_add(&c->dec_expiries, 1, __ATOMIC_RELAXED);
		return;
	}
	VirtClockDECLifecycleLedger *l = &c->dec_lifecycle;
	dec_lifecycle_lock(l);
	dec_latch_condition_locked(c, generation, source);
	dec_lifecycle_unlock(l);
}

static bool dec_fire(VirtClock *c, uint32_t gen, uint8_t source)
{
	if (dec_lifecycle_on(c)) {
		VirtClockDECLifecycleLedger *l = &c->dec_lifecycle;
		dec_lifecycle_lock(l);
		uint64_t expected = ((uint64_t)gen << 1) | 1;
		const bool fired = __atomic_compare_exchange_n(&c->dec_arm_word, &expected,
		        (uint64_t)gen << 1, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
		if (fired) dec_latch_condition_locked(c, gen, source);
		dec_lifecycle_unlock(l);
		return fired;
	}
	uint64_t expected = ((uint64_t)gen << 1) | 1;          // this gen, still armed
	if (!__atomic_compare_exchange_n(&c->dec_arm_word, &expected,
	                                 (uint64_t)gen << 1,    // same gen, disarmed
	                                 false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
		return false;                             // stale gen, or already fired
	dec_latch_condition(c, gen, source);             // (rev 2 finding S5)
	return true;
}

uint32_t VirtClockReadDEC(VirtClock *c)
{
	c->mfspr_dec_reads++;                          // CPU-thread-only counter
	uint64_t tb = dec_base_tb(c);
	uint64_t elapsed = tb - c->dec_set_tb;
	/* Lazy expiry check (works without a scheduler): the counter crossed below
	 * zero once elapsed exceeds the written value (expiry at v+1 ticks). */
	uint64_t w = __atomic_load_n(&c->dec_arm_word, __ATOMIC_ACQUIRE);
	if ((w & 1) && elapsed > c->dec_set_value)
		dec_fire(c, (uint32_t)(w >> 1), VIRT_CLOCK_DEC_EXPIRY_LAZY_READ);
	/* Gated [DEC-PROBE] (reviewer MSG-36) — diagnostic only, default OFF. Logarithmic
	 * sample of the lazy-expiry inputs at the NK's mfspr-DEC reads: is VirtClockTB()
	 * advancing (now_ns installed?) or constant (init/seed gap → elapsed≈0 → never
	 * expires)? now_ns==0 ⇒ the clock callback was never wired under the gate. */
	{
		static int s_probe = -1;
		if (s_probe < 0) { const char *e = getenv("NS_DEC_PROBE"); s_probe = (e && e[0] && e[0] != '0') ? 1 : 0; }
		if (s_probe) {
			uint64_t n = c->mfspr_dec_reads;
			if ((n & (n - 1)) == 0)   /* 1,2,4,8,… */
				fprintf(stderr, "[DEC-PROBE #%llu] TB=%llu now_ns=%llu dec_set_tb=%llu "
				        "dec_set_value=%08x elapsed=%llu arm=%u expiries=%llu\n",
				        (unsigned long long)n, (unsigned long long)tb,
				        (unsigned long long)VirtClockNowNS(c), (unsigned long long)c->dec_set_tb,
				        c->dec_set_value, (unsigned long long)elapsed, (unsigned)(w & 1),
				        (unsigned long long)c->dec_expiries);
		}
	}
	return c->dec_set_value - (uint32_t)elapsed;  // uint32 wrap = free-run past zero
}

void VirtClockWriteDEC(VirtClock *c, uint32_t v)
{
	/* OEA DEC exception condition: the condition is sign-transition driven, not
	 * merely timer-driven. A guest write that changes the current decrementer
	 * from MSB-clear to MSB-set must signal immediately. The NanoKernel uses the
	 * exact 0x7fffffff -> 0xffffffff pair at its idle/re-arm seam. Compute the
	 * current pre-write value modulo 2^32 before replacing the clock state. The
	 * cold counter remains unspecified/unmodeled until the first guest write. */
	const bool had_prior_write = c->mtspr_dec_writes != 0;
	const uint64_t write_tb = dec_base_tb(c);
	const uint32_t old_value = c->dec_set_value - (uint32_t)(write_tb - c->dec_set_tb);
	const bool write_edge = had_prior_write && !(old_value & 0x80000000u) && (v & 0x80000000u);
	c->mtspr_dec_writes++;                         // CPU-thread-only counter
	// W2-4 DEC-cadence capture (CPU-thread-only; no stdio here)
	c->dec_write_pc_ring[c->dec_write_ring_pos & 7] = c->dec_write_note_pc;
	c->dec_write_ring[c->dec_write_ring_pos++ & 7] = v;
	if      (v == 0)            c->dec_w_zero++;
	else if (v & 0x80000000u)   c->dec_w_msb++;
	else if (v < 0x1000u)       c->dec_w_tiny++;
	else if (v < 0x40000u)      c->dec_w_small++;
	else                        c->dec_w_mid++;
	c->dec_set_tb = write_tb;
	c->dec_set_value = v;
	/* NS_DEC_WRITE_TRACE=N — bounded, default-off diagnostic. Unlike [DEC-ARM],
	 * this reports the guest's exact pre-clamp mtdec operand and source PC. It is
	 * intentionally implemented at the virtual-clock write boundary so both the
	 * interpreter and JIT slow paths have identical observation semantics. */
	{
		static uint64_t s_trace_cap = UINT64_MAX;
		if (s_trace_cap == UINT64_MAX) {
			const char *e = getenv("NS_DEC_WRITE_TRACE");
			s_trace_cap = (e && *e) ? strtoull(e, NULL, 0) : 0;
		}
		if (s_trace_cap && c->mtspr_dec_writes <= s_trace_cap)
			fprintf(stderr, "[DEC-WRITE #%llu] pc=%08x value=%08x TB=%llu\n",
			        (unsigned long long)c->mtspr_dec_writes,
			        c->dec_write_note_pc, v, (unsigned long long)c->dec_set_tb);
		else if (s_trace_cap && c->mtspr_dec_writes == s_trace_cap + 1)
			fprintf(stderr, "[DEC-WRITE] trace capped at %llu writes\n",
			        (unsigned long long)s_trace_cap);
	}
	uint32_t gen = (uint32_t)(__atomic_load_n(&c->dec_arm_word, __ATOMIC_RELAXED) >> 1) + 1;
	/* Under capture, publish the fixed row before the arm becomes visible to the
	 * pump thread. Default-off retains the original arm store exactly. */
	if (dec_lifecycle_on(c)) {
		VirtClockDECLifecycleLedger *l = &c->dec_lifecycle;
		dec_lifecycle_lock(l);
		dec_lifecycle_note_write_locked(c, gen, v, c->dec_write_note_pc, write_tb);
		__atomic_store_n(&c->dec_arm_word, ((uint64_t)gen << 1) | 1, __ATOMIC_RELEASE);
		dec_lifecycle_unlock(l);
	} else {
		__atomic_store_n(&c->dec_arm_word, ((uint64_t)gen << 1) | 1, __ATOMIC_RELEASE);
	}
	if (write_edge)
		dec_latch_condition(c, gen, VIRT_CLOCK_DEC_EXPIRY_WRITE_EDGE);
	// NS_M18 S3 T3: under the NK supervisor the host on_dec_write arming is
	// RETIRED — the clock state above is still updated (the NK reads DEC via
	// mfspr / VirtClockReadDEC's lazy expiry), but the synthetic host scheduler is
	// not armed. Default OFF => byte-identical.
	/* The immediate write condition does not stop DEC. Keep the generation armed
	 * for its later count-driven 0->1 MSB transition (after v+1 ticks). */
	/* #1950 increment 2: on the work timebase the expiry is a WORK deadline for the CPU
	 * thread, never the host one-shot.  Target raw TB = write + v + 1 (the same count-through
	 * as the lazy check above: elapsed > v); the work value rounds UP, so the first unit at
	 * or past it is exactly the first at which a DEC read would latch.  The NK-supervisor
	 * suppression applies to both paths alike: suppressed, nothing is armed. */
	if (c->work_src) {
		if (c->on_dec_work && !g_vclk_host_dec_suppressed)
			c->on_dec_work(c->cb_opaque,
			               ns_virt_tb_work_deadline(write_tb + (uint64_t)v + 1ull,
			                                        c->work_tb_num, c->work_tb_den),
			               gen);
		return;
	}
	if (c->on_dec_write && !g_vclk_host_dec_suppressed)
		c->on_dec_write(c->cb_opaque, tb_to_ns(c, (uint64_t)v + 1), gen);
}

void VirtClockWriteTBL(VirtClock *c, uint32_t v)
{
	c->tb_writes++;
	uint64_t cur = VirtClockTB(c);
	uint64_t want = (cur & 0xFFFFFFFF00000000ull) | v;
	c->tb_offset += want - cur;            // arithmetic mod 2^64 (well-defined unsigned wrap)
}

void VirtClockWriteTBU(VirtClock *c, uint32_t v)
{
	c->tb_writes++;
	uint64_t cur = VirtClockTB(c);
	uint64_t want = ((uint64_t)v << 32) | (uint32_t)cur;
	c->tb_offset += want - cur;
}

bool VirtClockDECExpire(VirtClock *c, uint32_t gen)
{
	return dec_fire(c, gen, VIRT_CLOCK_DEC_EXPIRY_ONESHOT);
}

bool VirtClockDECPending(const VirtClock *c)
{
	return __atomic_load_n((uint32_t *)&c->dec_pending, __ATOMIC_ACQUIRE) != 0;
}

void VirtClockClearDECPending(VirtClock *c)
{
	if (!dec_lifecycle_on(c)) {
		/* Preserve the original default-off machine path exactly. */
		__atomic_store_n(&c->dec_pending, 0, __ATOMIC_RELEASE);
		return;
	}
	VirtClockDECLifecycleLedger *l = &c->dec_lifecycle;
	dec_lifecycle_lock(l);
	const uint32_t generation = __atomic_load_n(&c->dec_pending_generation,
	                                           __ATOMIC_RELAXED);
	__atomic_store_n(&c->dec_pending, 0, __ATOMIC_RELEASE);
	__atomic_store_n(&c->dec_pending_generation, 0, __ATOMIC_RELEASE);
	if (l->authenticated && !l->ownership_lost) {
		VirtClockDECLifecycleEpisode *r = dec_lifecycle_row_locked(l, generation, false);
		if (!r || l->pending_generation != generation || !r->pending_latched ||
		    r->pending_cleared)
			l->ownership_lost = 1;
		else {
			r->pending_cleared = 1; r->clear_seq = ++l->event_seq;
			l->pending_generation = 0; ++l->clears;
		}
	}
	dec_lifecycle_unlock(l);
}

uint32_t VirtClockDECPendingGeneration(const VirtClock *c)
{
	if (!dec_lifecycle_on(c)) return 0;
	return __atomic_load_n(&c->dec_pending_generation, __ATOMIC_ACQUIRE);
}

void VirtClockDECLifecycleNoteKick(VirtClock *c, uint32_t generation, bool returned)
{
	if (!dec_lifecycle_on(c)) return;
	VirtClockDECLifecycleLedger *l = &c->dec_lifecycle;
	dec_lifecycle_lock(l);
	if (l->authenticated && !l->ownership_lost) {
		VirtClockDECLifecycleEpisode *r = dec_lifecycle_row_locked(l, generation, false);
		if (!r || !r->pending_latched || (returned && !r->kick_requested))
			l->ownership_lost = 1;
		else if (!returned) {
			r->kick_requested = 1; r->kick_seq = ++l->event_seq; ++l->kicks;
		} else r->kick_returned = 1;
	}
	dec_lifecycle_unlock(l);
}

void VirtClockDECLifecycleNoteHandle(VirtClock *c, uint32_t generation,
	uint32_t pc, uint32_t msr, uint8_t choice, bool delivered)
{
	if (!dec_lifecycle_on(c)) return;
	VirtClockDECLifecycleLedger *l = &c->dec_lifecycle;
	dec_lifecycle_lock(l);
	if (l->authenticated && !l->ownership_lost) {
		VirtClockDECLifecycleEpisode *r = dec_lifecycle_row_locked(l, generation, false);
		if (!r || !r->pending_latched || (delivered && choice != VIRT_CLOCK_DEC_CHOICE_DEC))
			l->ownership_lost = 1;
		else {
			if (r->delivered) { l->ownership_lost = 1; dec_lifecycle_unlock(l); return; }
			++l->handles; ++r->handle_attempts;
			r->handle_seen = 1; r->handle_pc = pc; r->handle_msr = msr;
			r->handle_seq = ++l->event_seq;
			r->choice = choice; r->delivered = delivered ? 1 : 0;
			if (delivered) { r->delivery_seq = r->handle_seq; ++l->deliveries; }
		}
	}
	dec_lifecycle_unlock(l);
}

void VirtClockDECLifecycleNoteProviderResume(VirtClock *c,
	uint64_t fe06_generation, uint32_t provider_tcb, uint32_t resume_pc)
{
	if (!dec_lifecycle_on(c)) return;
	VirtClockDECLifecycleLedger *l = &c->dec_lifecycle;
	dec_lifecycle_lock(l);
	if (!l->authenticated || l->fe06_generation != fe06_generation ||
	    !provider_tcb || l->provider_resume_seq)
		l->ownership_lost = 1;
	else {
		l->provider_tcb = provider_tcb;
		l->provider_resume_pc = resume_pc;
		l->provider_resume_seq = ++l->event_seq;
	}
	dec_lifecycle_unlock(l);
}

void VirtClockDECLifecycleNoteFE06Return(VirtClock *c, uint64_t fe06_generation)
{
	if (!dec_lifecycle_on(c)) return;
	VirtClockDECLifecycleLedger *l = &c->dec_lifecycle;
	dec_lifecycle_lock(l);
	if (!l->authenticated || l->fe06_generation != fe06_generation ||
	    l->fe06_return_seq)
		l->ownership_lost = 1;
	else l->fe06_return_seq = ++l->event_seq;
	dec_lifecycle_unlock(l);
}

static bool dec_lifecycle_edge_measured(const VirtClockDECLifecycleLedger &s,
	uint64_t provider_resumes, uint32_t provider_tcb)
{
	if (!s.configured || !s.authenticated || !s.count || s.invalid_config ||
	    s.overflow || s.ownership_lost || !s.provider_resume_seq ||
	    !s.fe06_return_seq || s.provider_resume_seq >= s.fe06_return_seq ||
	    !s.provider_tcb || s.provider_tcb != provider_tcb || !provider_resumes)
		return false;
	for (unsigned i = 0; i < s.count; ++i) {
		const VirtClockDECLifecycleEpisode &r = s.rows[i];
		if (r.valid && r.fe06_generation == s.fe06_generation &&
		    r.delivery_seq && r.delivery_seq < s.provider_resume_seq)
			return true;
	}
	return false;
}

bool VirtClockDECLifecycleEdgeMeasured(const VirtClock *c,
	uint64_t provider_resumes, uint32_t provider_tcb)
{
	if (!dec_lifecycle_on(c)) return false;
	VirtClockDECLifecycleLedger *l = (VirtClockDECLifecycleLedger *)&c->dec_lifecycle;
	dec_lifecycle_lock(l);
	const VirtClockDECLifecycleLedger snapshot = *l;
	dec_lifecycle_unlock(l);
	return dec_lifecycle_edge_measured(snapshot, provider_resumes, provider_tcb);
}

void VirtClockDumpDECLifecycle(const VirtClock *c, FILE *f,
	uint64_t fe06_entries, uint64_t fe06_returns, uint64_t provider_resumes,
	uint32_t provider_tcb)
{
	if (!dec_lifecycle_on(c) && !c->dec_lifecycle.invalid_config) return;
	VirtClockDECLifecycleLedger *l = (VirtClockDECLifecycleLedger *)&c->dec_lifecycle;
	dec_lifecycle_lock(l);
	VirtClockDECLifecycleLedger snapshot = *l;
	dec_lifecycle_unlock(l);
	unsigned incomplete = 0;
	for (unsigned i = 0; i < snapshot.count; ++i) {
		const VirtClockDECLifecycleEpisode &r = snapshot.rows[i];
		if (!r.valid) { ++incomplete; continue; }
		if (r.pending_latched && (!r.handle_seen || !r.pending_cleared)) ++incomplete;
		fprintf(f, "[FE06-DEC] row=%u fe06=%llu decgen=%u adopted=%u armed-at-auth=%u "
		        "write=%08x@%08x tb=%llu seq=%llu/%llu/%llu/%llu/%llu/%llu "
		        "expiry=%u pending=%u kick=%u/%u "
		        "handle=%u attempts=%u pc=%08x msr=%08x choice=%u delivered=%u cleared=%u\n",
		        i, (unsigned long long)r.fe06_generation, r.dec_generation,
		        r.adopted, r.armed_at_auth, r.write_value, r.write_pc,
		        (unsigned long long)r.write_tb,
		        (unsigned long long)r.write_seq, (unsigned long long)r.latch_seq,
		        (unsigned long long)r.kick_seq, (unsigned long long)r.handle_seq,
		        (unsigned long long)r.delivery_seq, (unsigned long long)r.clear_seq,
		        r.expiry_source, r.pending_latched,
		        r.kick_requested, r.kick_returned, r.handle_seen, r.handle_attempts, r.handle_pc,
		        r.handle_msr, r.choice, r.delivered, r.pending_cleared);
	}
	const bool lifecycle_conclusive = snapshot.configured && snapshot.authenticated &&
	        snapshot.count != 0 &&
	        !snapshot.invalid_config && !snapshot.overflow &&
	        !snapshot.ownership_lost && !incomplete;
	bool delivery_seen = false;
	for (unsigned i = 0; i < snapshot.count; ++i)
		delivery_seen |= snapshot.rows[i].delivery_seq != 0;
	const bool edge_measured = lifecycle_conclusive && delivery_seen &&
	        dec_lifecycle_edge_measured(snapshot, provider_resumes, provider_tcb);
	const char *edge_verdict = edge_measured ? "MEASURED" :
	        (snapshot.ownership_lost || snapshot.overflow || incomplete
	            ? "INCONCLUSIVE" : "UNMEASURED");
	fprintf(f, "[FE06-DEC] SUMMARY configured=%u authenticated=%u fe06-generation=%llu "
	        "rows=%u/%u writes=%llu expiries=%llu kicks=%llu handles=%llu "
	        "deliveries=%llu clears=%llu overflow=%u ownership-lost=%u partial=%u "
	        "resume-seq=%llu resume-pc=%08x return-seq=%llu temporal=%s owned-tcb=%08x "
	        "lifecycle-verdict=%s edge-verdict=%s deferred-provider-snapshot entries=%llu returns=%llu "
	        "resumes=%llu tcb=%08x return-attribution=UNKNOWN no-replay=1 "
	        "no-timer-change=1 no-pending-mutation=1 ledger-guest-read=0 "
	        "ledger-guest-write=0 authority=existing-read-only-receipts\n",
	        snapshot.configured, snapshot.authenticated,
	        (unsigned long long)snapshot.fe06_generation, snapshot.count,
	        VIRT_CLOCK_DEC_LIFECYCLE_CAP, (unsigned long long)snapshot.writes,
	        (unsigned long long)snapshot.expiries, (unsigned long long)snapshot.kicks,
	        (unsigned long long)snapshot.handles, (unsigned long long)snapshot.deliveries,
	        (unsigned long long)snapshot.clears, snapshot.overflow,
	        snapshot.ownership_lost, incomplete,
	        (unsigned long long)snapshot.provider_resume_seq,
	        snapshot.provider_resume_pc,
	        (unsigned long long)snapshot.fe06_return_seq,
	        snapshot.provider_resume_seq && snapshot.fe06_return_seq
	            ? (snapshot.provider_resume_seq < snapshot.fe06_return_seq
	                ? "RESUME-BEFORE-RETURN" : "RETURN-BEFORE-RESUME") : "UNMEASURED",
	        snapshot.provider_tcb,
	        lifecycle_conclusive ? "MEASURED" : "INCONCLUSIVE", edge_verdict,
	        (unsigned long long)fe06_entries, (unsigned long long)fe06_returns,
	        (unsigned long long)provider_resumes, provider_tcb);
}

void VirtClockDumpStats(const VirtClock *c, FILE *f)
{
	// dec_expiries/dec_pending cross threads: relaxed atomic reads (the rest are
	// CPU-thread counters; this is an at-exit/diagnostic dump).
	fprintf(f, "[VCLK] tb_freq=%uHz mfspr_dec=%llu mtspr_dec=%llu tb_writes=%llu "
	        "dec_expiries=%llu pending=%u\n",
	        c->tb_freq_hz,
	        (unsigned long long)c->mfspr_dec_reads,
	        (unsigned long long)c->mtspr_dec_writes,
	        (unsigned long long)c->tb_writes,
	        (unsigned long long)__atomic_load_n((uint64_t *)&c->dec_expiries, __ATOMIC_RELAXED),
	        (unsigned)__atomic_load_n((uint32_t *)&c->dec_pending, __ATOMIC_RELAXED));
	if (c->mtspr_dec_writes) {
		fprintf(f, "[VCLK] dec writes: zero=%llu tiny=%llu small=%llu mid=%llu msb=%llu last8=",
		        (unsigned long long)c->dec_w_zero, (unsigned long long)c->dec_w_tiny,
		        (unsigned long long)c->dec_w_small, (unsigned long long)c->dec_w_mid,
		        (unsigned long long)c->dec_w_msb);
		for (int i = 0; i < 8; i++)
			fprintf(f, "%08x@%08x%s", c->dec_write_ring[(c->dec_write_ring_pos + i) & 7],
			        c->dec_write_pc_ring[(c->dec_write_ring_pos + i) & 7],
			        i == 7 ? "\n" : ",");
	}
	/* #1950 increment 2: printed only on the work timebase, so the default dump is unchanged. */
	if (c->work_src)
		fprintf(f, "[VCLK] timebase=WORK (NS_VIRT_TB=icount) tb_per_unit=%llu/%llu work=%llu "
		        "raw_tb=%llu tb_offset=%llu tb_reads=%llu\n",
		        (unsigned long long)c->work_tb_num, (unsigned long long)c->work_tb_den,
		        (unsigned long long)*c->work_src,
		        (unsigned long long)ns_virt_tb_from_work(*c->work_src, c->work_tb_num,
		                                                 c->work_tb_den),
		        (unsigned long long)c->tb_offset, (unsigned long long)c->tb_reads);
}

static const uint32_t kVirtClockStateTag = 0x4B4C4356u; /* "VCLK" */
static const uint16_t kVirtClockStateVersion = 1u;

bool VirtClock::SaveState(DeviceStateWriter &w) const
{
	const uint64_t host_now = this->now_ns ? this->now_ns(this->opaque) : this->host_anchor_ns;
	const uint64_t guest_now = scaled_now_ns(this, host_now);
	const uint64_t arm_word = __atomic_load_n(const_cast<uint64_t *>(&this->dec_arm_word),
	                                          __ATOMIC_ACQUIRE);
	const uint32_t pending = __atomic_load_n(const_cast<uint32_t *>(&this->dec_pending),
	                                         __ATOMIC_ACQUIRE);
	const uint32_t pending_gen = __atomic_load_n(
	    const_cast<uint32_t *>(&this->dec_pending_generation), __ATOMIC_ACQUIRE);
	const uint64_t expiries = __atomic_load_n(const_cast<uint64_t *>(&this->dec_expiries),
	                                          __ATOMIC_RELAXED);

	if (!w.BeginBlock(kVirtClockStateTag, kVirtClockStateVersion))
		return false;
	if (!w.WriteU32(this->tb_freq_hz) ||
	    !w.WriteU32(this->time_scale) ||
	    !w.WriteU64(guest_now) ||
	    !w.WriteU64(this->tb_offset) ||
	    !w.WriteU32(this->dec_set_value) ||
	    !w.WriteU64(this->dec_set_tb) ||
	    !w.WriteU64(arm_word) ||
	    !w.WriteU32(pending ? 1u : 0u) ||
	    !w.WriteU32(pending_gen) ||
	    !w.WriteU64(this->mfspr_dec_reads) ||
	    !w.WriteU64(this->mtspr_dec_writes) ||
	    !w.WriteU64(this->tb_writes) ||
	    !w.WriteU64(expiries) ||
	    !w.WriteU64(this->work_tb_num) ||
	    !w.WriteU64(this->work_tb_den) ||
	    !w.WriteU64(this->tb_reads))
		return false;
	return w.EndBlock();
}

bool VirtClock::LoadState(DeviceStateReader &r, uint64_t fresh_host_now_ns)
{
	DeviceStateReader sub;
	if (!r.ReadBlock(kVirtClockStateTag, kVirtClockStateVersion, &sub))
		return false;

	uint32_t tb_freq_hz_v = 0, time_scale_v = 0;
	uint64_t guest_now_v = 0, tb_offset_v = 0;
	uint32_t dec_set_value_v = 0;
	uint64_t dec_set_tb_v = 0, arm_word_v = 0;
	uint32_t pending_v = 0, pending_gen_v = 0;
	uint64_t mfspr_dec_reads_v = 0, mtspr_dec_writes_v = 0;
	uint64_t tb_writes_v = 0, expiries_v = 0;
	uint64_t work_tb_num_v = 0, work_tb_den_v = 0, tb_reads_v = 0;

	if (!sub.ReadU32(&tb_freq_hz_v) ||
	    !sub.ReadU32(&time_scale_v) ||
	    !sub.ReadU64(&guest_now_v) ||
	    !sub.ReadU64(&tb_offset_v) ||
	    !sub.ReadU32(&dec_set_value_v) ||
	    !sub.ReadU64(&dec_set_tb_v) ||
	    !sub.ReadU64(&arm_word_v) ||
	    !sub.ReadU32(&pending_v) ||
	    !sub.ReadU32(&pending_gen_v) ||
	    !sub.ReadU64(&mfspr_dec_reads_v) ||
	    !sub.ReadU64(&mtspr_dec_writes_v) ||
	    !sub.ReadU64(&tb_writes_v) ||
	    !sub.ReadU64(&expiries_v) ||
	    !sub.ReadU64(&work_tb_num_v) ||
	    !sub.ReadU64(&work_tb_den_v) ||
	    !sub.ReadU64(&tb_reads_v) ||
	    !sub.ExpectEOF())
		return false;

	if (tb_freq_hz_v == 0 || time_scale_v < 1 || time_scale_v > 16 || pending_v > 1)
		return false;

	/* Commit restored guest state while preserving all wired host callbacks. */
	this->tb_freq_hz = tb_freq_hz_v;
	this->time_scale = time_scale_v;
	this->host_anchor_ns = fresh_host_now_ns;
	this->guest_anchor_ns = guest_now_v;
	this->tb_offset = tb_offset_v;
	this->dec_set_value = dec_set_value_v;
	this->dec_set_tb = dec_set_tb_v;
	__atomic_store_n(&this->dec_arm_word, arm_word_v, __ATOMIC_RELEASE);
	__atomic_store_n(&this->dec_pending, pending_v, __ATOMIC_RELEASE);
	__atomic_store_n(&this->dec_pending_generation, pending_gen_v, __ATOMIC_RELEASE);
	this->mfspr_dec_reads = mfspr_dec_reads_v;
	this->mtspr_dec_writes = mtspr_dec_writes_v;
	this->tb_writes = tb_writes_v;
	__atomic_store_n(&this->dec_expiries, expiries_v, __ATOMIC_RELAXED);
	this->work_tb_num = work_tb_num_v;
	this->work_tb_den = work_tb_den_v;
	this->tb_reads = tb_reads_v;

	/* Clear capture-only diagnostic rings on restore. */
	memset(this->dec_write_ring, 0, sizeof(this->dec_write_ring));
	memset(this->dec_write_pc_ring, 0, sizeof(this->dec_write_pc_ring));
	this->dec_write_note_pc = 0;
	this->dec_write_ring_pos = 0;
	this->dec_w_zero = this->dec_w_tiny = this->dec_w_small = 0;
	this->dec_w_mid = this->dec_w_msb = 0;
	memset(&this->dec_lifecycle, 0, sizeof(this->dec_lifecycle));

	/* Single timer ownership: re-arm the DEC expiry callback if DEC is armed. */
	if ((arm_word_v & 1ull) != 0 && !g_vclk_host_dec_suppressed) {
		const uint32_t gen = (uint32_t)(arm_word_v >> 1);
		if (this->work_src) {
			if (this->on_dec_work && this->work_tb_num && this->work_tb_den) {
				const uint64_t target_tb =
				    this->dec_set_tb + (uint64_t)this->dec_set_value + 1ull;
				this->on_dec_work(
				    this->cb_opaque,
				    ns_virt_tb_work_deadline(target_tb, this->work_tb_num,
				                             this->work_tb_den),
				    gen);
			}
		} else if (this->on_dec_write) {
			const uint64_t cur_tb = ns_to_tb(this, this->guest_anchor_ns) +
			                        this->tb_offset;
			const uint64_t elapsed = cur_tb - this->dec_set_tb;
			const uint64_t remaining_ticks =
			    (elapsed <= (uint64_t)this->dec_set_value)
			        ? ((uint64_t)this->dec_set_value + 1ull - elapsed)
			        : 0ull;
			this->on_dec_write(this->cb_opaque,
			                   tb_to_ns(this, remaining_ticks), gen);
		}
	}
	return true;
}

bool VirtClock::LoadState(DeviceStateReader &r)
{
	const uint64_t fresh_host = this->now_ns ? this->now_ns(this->opaque) : 0;
	return LoadState(r, fresh_host);
}
