/*
 *  dev_via6522.cpp - VIA 6522 timer/IFR surface, M2 scope (SPIKE-S3 §1.5/§4.2).
 *  Timers use an explicit state machine (IDLE -> RUNNING -> FIRED). RUNNING->FIRED
 *  latches the IFR bit exactly once — eagerly via a bound EventScheduler callback,
 *  or lazily on the next register read (idempotent backstop). Cuda SR protocol:
 *  forwarded to a bound CudaDevice (M3b Task 3, VIABindCuda — seam contract in
 *  the header); unbound keeps the M1 loud stub exactly (paravirtual/unit tests).
 *  Conformance notes N6/N7/N8 + T1CL-read ack (rev 2 S9) resolved.
 *
 *  MacIO register layout: reg N at base + N*0x200 (stride 0x200, 16 registers).
 *  Reachable from the Mach handler thread: no malloc, no stdio (MACHINE-LAYER-PLAN
 *  §2g). The one-shot Cuda warning is therefore only LATCHED here (cuda_warn_what);
 *  a safe thread emits it later via VIATakePendingWarning().
 *
 *  §2g malloc-on-fault-path note (M2): timer_arm() calls
 *  v->sched->schedule_in() which may allocate a timer record + std::function capture.
 *  The Mach fault dispatch path can reach VIAWrite (via MMIOBusWrite from
 *  MMIOMachFaultDispatch), so schedule_in's allocation can run on the
 *  exception-handler thread. This is a KNOWN ACCEPTED M2 RISK — the allocation is
 *  bounded and small, and in practice timer_arm is called from writes to T1C-H/T2C-H
 *  which are config-time operations (not hot fault paths). A malloc-free eager path
 *  (pre-allocated event slot) is a future hardening item (M3). See
 *  MACHINE-LAYER-PLAN §2g rule 1.
 *
 *  Count-past-zero read-back returns 0 after FIRED by default (scope fence §4.2:
 *  no S3 consumer reads T2C after expiry).  #1938 found a consumer that does (the
 *  Trampoline's T1 bus-clock calibration); VIASetPostExpiryCount (NS_VIA_TIMER_POSTEXPIRY,
 *  default off) models the one-shot wrap through 0xFFFF.  Free-run T1 read-back past
 *  zero is still unmodeled.
 */

#include "dev_via6522.h"
#include "device_state_codec.h"
#include "dev_cuda.h"
#include "dev_pmu.h"
#include "event_sched.h"
#include "mmio_access_pc.h"   /* #3161 access-time guest PC */
#include <stdio.h>    // snprintf only (buffer formatting — no FILE* I/O; §2g note in header)
#include <string.h>

// Register indices (reg N accessed at base + N*0x200).
enum { R_ORB=0, R_ORA=1, R_DDRB=2, R_DDRA=3, R_T1CL=4, R_T1CH=5, R_T1LL=6, R_T1LH=7,
       R_T2CL=8, R_T2CH=9, R_SR=10, R_ACR=11, R_PCR=12, R_IFR=13, R_IER=14, R_ORA_NH=15 };

#define IFR_SR 0x04
#define IFR_T2 0x20
#define IFR_T1 0x40

// S37 Instrument B (NS_M18_IRQ_TRACE): the IRQ-chain stage tracer. Defined in
// mmio_bus.cpp (the TU that carries FILE* stdio + the guest-PC accessors), so
// this source stays §2g-clean (no FILE* I/O here). Read-only; default-off no-op.
extern "C" void ns_m18_irq_trace(const char *stage, uint32_t val, uint32_t aux);
extern "C" uint32_t ns_m18_guest_pc_68k(void);
extern "C" uint32_t ns_m18_guest_pc_ppc(void);
extern "C" uint32_t ns_m18_guest_msr_ppc(void);
extern "C" int ns_m18_cpu_ext_pending(void);
extern "C" unsigned ns_m18_cpu_execute_depth(void);
extern "C" uint32_t ns_m18_pic_cuda_state(void);
extern "C" uint32_t ns_m18_pic_arb_state(void);
extern "C" uint32_t ns_m18_pci_inta2_state(void);
extern "C" uint32_t ns_m18_v0213_irq_cell(unsigned which);

static void via_sr_order_record(VIA6522 *v, uint8_t event, uint8_t before,
	                            uint8_t after, uint8_t value)
{
	if (!v->sr_order_enabled)
		return;
	const uint64_t sequence = v->sr_order_total++;
	VIASROrderRecord *record =
	    &v->sr_order[sequence % (sizeof(v->sr_order) / sizeof(v->sr_order[0]))];
	record->sequence = sequence;
	record->pc68k = ns_m18_guest_pc_68k();
	record->event = event;
	record->before = before;
	record->after = after;
	record->value = value;
}

static bool via_trace_on();

void VIAReset(VIA6522 *v, uint32_t base, uint64_t (*now)(void *), void *opaque)
{
	memset(v, 0, sizeof(*v));
	v->base = base; v->now_ticks = now; v->clock_opaque = opaque;
	(void)via_trace_on();
}

void VIABindScheduler(VIA6522 *v, EventScheduler *sched,
                      bool (*locked_call)(uint32_t addr, void (*fn)(void *), void *opaque))
{
	v->sched = sched;
	v->locked_call = locked_call;
}

// One-shot warning latch for Cuda-protocol register touches (loud-stub rule).
// NO stdio here: this runs on fault-reachable paths (Mach exception-handler
// thread, under the bus lock). The message is latched; VIATakePendingWarning()
// hands it to a safe thread for emission.
static void cuda_touch(VIA6522 *v, const char *what)
{
	v->cuda_touches++;
	if (!v->cuda_warned) {
		v->cuda_warned = true;
		v->cuda_warn_what = what;   // static string; pending until taken
	}
}

// --- M3b Task 3: Cuda attachment seam (full contract in the header) -------------
// Apply seam flags to the IFR DIRECTLY (M6: every seam call already runs under
// the non-recursive bus region lock — locked_call would deadlock). Clear before
// raise: CudaSRRead/Written return CLEAR, CudaSettle's consume-once latch
// returns RAISE; the two never arrive together today, but the order is safe
// if they ever do (a raise must not be lost to a stale clear).
// Timing (plan rev 2 M4, revised by CV-10): lazy-only — dev_cuda arms no
// scheduler one-shots.  Raise delivery is DEFERRED to CudaSettle on the R_IFR
// read surface ONLY (the lazy analogue of QEMU's 20us cuda_delay_set_sr_int);
// mutators and ORB reads never deliver.  No allocation happens on fault paths.
static inline void cuda_apply(VIA6522 *v, uint8_t flags)
{
	if (flags & CUDA_SEAM_CLEAR_SR_INT) v->ifr_latched &= ~IFR_SR;
	if (flags & CUDA_SEAM_RAISE_SR_INT) {
		v->ifr_latched |= IFR_SR;
		ns_m18_irq_trace("SRC-apply-raise", IFR_SR, v->ifr_latched);  // S37 Instr B (i)
	}
}

void VIABindCuda(VIA6522 *v, CudaDevice *c)
{
	v->cuda = c;
	if (c)
		v->pmu = NULL;
}

void VIABindPmu(VIA6522 *v, PmuDevice *p)
{
	v->pmu = p;
	if (p)
		v->cuda = NULL;
}

static inline void pmu_apply(VIA6522 *v, uint8_t flags)
{
	if (flags & PMU_SEAM_CLEAR_SR_INT) v->ifr_latched &= ~IFR_SR;
	if (flags & PMU_SEAM_RAISE_SR_INT) {
		v->ifr_latched |= IFR_SR;
		ns_m18_irq_trace("SRC-apply-raise", IFR_SR, v->ifr_latched);
	}
}

// --- Wave-2 W2-3: summary interrupt output (predicate + contract in header) ---
// Recompute the 6522 IRQ-pin summary from the LATCHED state (no lazy timer
// re-poll here — the mutating entry point that just ran already settled any
// relevant timer; re-polling would recurse into timer_fire). Fires the seam
// on transitions only, under the caller's lock. No malloc/stdio (§2g).
//
// The (ifr_latched & ier & 0x7F) gate is the 6522's documented IRQ rule: the
// IRQ output is asserted while any enabled flag in IFR bits 0-6 is set, and
// IFR bit 7 = the composite IRQ to the CPU.  DingusPPC ViaCuda::update_irq
// (devices/common/viacuda.cpp @ b2660e29201730efc2179a43ec6a0a5fb22ad120) applies
// the same rule; it was consulted as a behavioural reference only (GPL-3.0), no
// code copied.  The S4 fix is NOT this gate (already
// correct) but the DELIVERY TIMING — see VIALatchIFRBits + dev_cuda's
// CudaBindTimerDelivery (M14-FINDINGS §3/§4b).
static void via_update_irq(VIA6522 *v)
{
	uint8_t out = ((v->ifr_latched & v->ier & 0x7F) != 0) ? 1 : 0;
	if (out == v->irq_out)
		return;
	v->irq_out = out;
	if (out) v->irq_raises++;
	else     v->irq_lowers++;
	ns_m18_irq_trace(out ? "PIC-raise" : "PIC-lower",                // S37 Instr B (ii)
	                 v->ifr_latched, v->ier);
	if (v->irq_fn)
		v->irq_fn(v->irq_opaque, out != 0);
}

// S4: out-of-band IFR latch (contract in header). The delivery surface for the
// timer-delayed Cuda SR int — it sets the IFR bit and recomputes the IRQ summary
// WITHOUT a register read, so the int reaches the CPU even though the NewWorld NK
// never polls IFR (M14 wall). Same behaviour as DingusPPC assert_sr_int + update_irq,
// viacuda.cpp @ b2660e29201730efc2179a43ec6a0a5fb22ad120 (behavioural reference only,
// no code copied) (PROSPECTIVE — needs live-S4 validation).
void VIALatchIFRBits(VIA6522 *v, uint8_t bits)
{
	const uint8_t before = v->ifr_latched;
	v->ifr_latched |= (bits & 0x7F);
	if (bits & IFR_SR)
		via_sr_order_record(v, VIA_SR_ORDER_LATCH, before, v->ifr_latched,
		                    bits & 0x7f);
	ns_m18_irq_trace("SRC-latch", bits & 0x7F, v->ifr_latched);      // S37 Instr B (i)
	via_update_irq(v);
}

// S4: is the SR interrupt enabled in IER (bit 2)?  The Cuda timer-delivery seam
// binds this as its reschedule-until-IER.SR gate (CudaBindIERReady).  Returns
// nonzero when IER.SR is set.  Runs under the VIA region lock (called from the
// timer fire adapter).
int VIAIERHasSR(VIA6522 *v)
{
	return (v->ier & IFR_SR) != 0;
}

void VIABindIRQOutput(VIA6522 *v, void (*fn)(void *opaque, bool asserted), void *opaque)
{
	v->irq_fn = fn;
	v->irq_opaque = opaque;
}

const char *VIATakePendingWarning(VIA6522 *v)
{
	const char *w = v->cuda_warn_what;
	v->cuda_warn_what = 0;
	return w;
}

// --- M6a Wave 2 #4: read-histogram diagnostics (design rationale in the header) ---
static const char *via_reg_names[16] = {
	"ORB", "ORA", "DDRB", "DDRA", "T1CL", "T1CH", "T1LL", "T1LH",
	"T2CL", "T2CH", "SR", "ACR", "PCR", "IFR", "IER", "ORAnh"
};

size_t VIAFormatReadHistogram(const VIA6522 *v, char *buf, size_t buflen)
{
	size_t n = 0;
	for (int i = 0; i < 16 && n < buflen; i++) {
		if (!v->reg_reads[i]) continue;
		n += (size_t)snprintf(buf + n, buflen - n, "%s%s=%llu", n ? " " : "",
		                      via_reg_names[i], (unsigned long long)v->reg_reads[i]);
	}
	return n;
}

size_t VIAFormatOrbTrace(const VIA6522 *v, char *buf, size_t buflen)
{
	if (!v->orb_write_count) return 0;
	size_t n = (size_t)snprintf(buf, buflen, "ddrb=%02X writes=%llu trace=",
	                            v->ddrb, (unsigned long long)v->orb_write_count);
	for (uint32_t i = 0; i < v->orb_wtrace_n && n < buflen; i++)
		n += (size_t)snprintf(buf + n, buflen - n, "%s%02X", i ? "," : "",
		                      v->orb_wtrace[i]);
	return n < buflen ? n : buflen - 1;
}

size_t VIAFormatState(const VIA6522 *v, char *buf, size_t buflen)
{
	if (!buflen) return 0;
	return (size_t)snprintf(buf, buflen,
	                       "orb=%02X ddrb=%02X sr=%02X acr=%02X pcr=%02X "
	                       "ifr=%02X ier=%02X irq=%u raises=%llu lowers=%llu "
	                       "sr_order_events=%llu cpu_ext=%d msr=%08x ee=%u "
	                       "depth=%u ppc=%08x r24=%08x pic19=%08x pic_arb=%08x "
	                       "inta2=%08x k674=%08x k678=%08x k8d4=%08x ktask64=%08x",
	                       v->orb, v->ddrb, v->sr, v->acr, v->pcr,
	                       v->ifr_latched, v->ier, (unsigned)v->irq_out,
	                       (unsigned long long)v->irq_raises,
	                       (unsigned long long)v->irq_lowers,
	                       (unsigned long long)v->sr_order_total,
	                       ns_m18_cpu_ext_pending(), ns_m18_guest_msr_ppc(),
	                       (unsigned)((ns_m18_guest_msr_ppc() >> 15) & 1u),
	                       ns_m18_cpu_execute_depth(), ns_m18_guest_pc_ppc(),
	                       ns_m18_guest_pc_68k(), ns_m18_pic_cuda_state(),
	                       ns_m18_pic_arb_state(), ns_m18_pci_inta2_state(),
	                       ns_m18_v0213_irq_cell(0), ns_m18_v0213_irq_cell(1),
	                       ns_m18_v0213_irq_cell(2), ns_m18_v0213_irq_cell(3));
}

void VIAEnableSROrderTrace(VIA6522 *v, bool enabled)
{
	v->sr_order_enabled = enabled;
	v->sr_order_total = 0;
	memset(v->sr_order, 0, sizeof(v->sr_order));
}

size_t VIAFormatSROrderTrace(const VIA6522 *v, char *buf, size_t buflen)
{
	if (!v->sr_order_enabled || !buflen)
		return 0;
	const uint64_t capacity = sizeof(v->sr_order) / sizeof(v->sr_order[0]);
	const uint64_t retained = v->sr_order_total < capacity ?
	    v->sr_order_total : capacity;
	const uint64_t first = v->sr_order_total - retained;
	size_t n = (size_t)snprintf(buf, buflen,
	    "events=%llu retained=%llu overwritten=%llu",
	    (unsigned long long)v->sr_order_total,
	    (unsigned long long)retained,
	    (unsigned long long)(v->sr_order_total - retained));
	for (uint64_t sequence = first; sequence < v->sr_order_total && n < buflen;
	     ++sequence) {
		const VIASROrderRecord &record = v->sr_order[sequence % capacity];
		const char *event = record.event == VIA_SR_ORDER_LATCH ? "latch" :
		    record.event == VIA_SR_ORDER_READ_SR ? "read-sr" : "read-ifr";
		n += (size_t)snprintf(buf + n, buflen - n,
		    "\n  #%llu %-8s before=%02x after=%02x value=%02x pc68k=%08x",
		    (unsigned long long)record.sequence, event, record.before,
		    record.after, record.value, record.pc68k);
	}
	return n < buflen ? n : buflen - 1;
}

static VIA6522 *g_diag_via;   // heartbeat telemetry instance (prod bring-up registers it)

void VIARegisterDiagInstance(VIA6522 *v)
{
	g_diag_via = v;
}

size_t VIAFormatTopReads(char *buf, size_t buflen)
{
	VIA6522 *v = g_diag_via;
	if (!v) return 0;
	// Unlocked aligned 64-bit loads (single-copy-atomic on AArch64; header note).
	int top1 = -1, top2 = -1;
	for (int i = 0; i < 16; i++) {
		uint64_t c = v->reg_reads[i];
		if (!c) continue;
		if (top1 < 0 || c > v->reg_reads[top1]) { top2 = top1; top1 = i; }
		else if (top2 < 0 || c > v->reg_reads[top2]) { top2 = i; }
	}
	if (top1 < 0) return 0;
	if (top2 < 0)
		return (size_t)snprintf(buf, buflen, "(%s=%llu)", via_reg_names[top1],
		                        (unsigned long long)v->reg_reads[top1]);
	return (size_t)snprintf(buf, buflen, "(%s=%llu,%s=%llu)",
	                        via_reg_names[top1], (unsigned long long)v->reg_reads[top1],
	                        via_reg_names[top2], (unsigned long long)v->reg_reads[top2]);
}

static inline uint64_t via_ticks_to_ns(uint64_t ticks)
{
	return (uint64_t)((unsigned __int128)ticks * 1000000000u / VIA_CLOCK_HZ);
}

// RUNNING -> FIRED transition: latch the IFR bit exactly once. Idempotent under
// the device lock; both the lazy poll (reads) and the scheduler event call it.
static void timer_fire(VIA6522 *v, bool t1)
{
	uint8_t *state = t1 ? &v->t1_state : &v->t2_state;
	if (*state != VIA_TIMER_RUNNING) return;
	*state = VIA_TIMER_FIRED;
	v->ifr_latched |= (t1 ? IFR_T1 : IFR_T2);
}

// Lazy poll: fire if the deadline passed. N7: hardware expiry is at N+1 ticks.
static void timer_poll(VIA6522 *v, bool t1)
{
	uint8_t state = t1 ? v->t1_state : v->t2_state;
	if (state != VIA_TIMER_RUNNING) return;
	uint64_t dt = v->now_ticks(v->clock_opaque) - (t1 ? v->t1_load_time : v->t2_load_time);
	if (dt > (t1 ? (uint64_t)v->t1_count : (uint64_t)v->t2_count))
		timer_fire(v, t1);
}

// #1938: see VIASetPostExpiryCount in the header.  Written once before guest code runs.
static bool g_via_post_expiry_count = false;
void VIASetPostExpiryCount(bool on) { g_via_post_expiry_count = on; }

// Does the gated post-expiry count apply to this timer in the current ACR mode?  Only the
// one-shot modes: T1 free-run (ACR6) reloads from its latch on hardware and is owned by
// the NS_M18_VIA_T1_FREERUN re-arm; T2 pulse counting (ACR5) counts PB6 edges, not clocks.
// Both keep their old read-back so this switch changes nothing outside one-shot timing.
static inline bool post_expiry_applies(const VIA6522 *v, bool t1)
{
	if (!g_via_post_expiry_count) return false;
	return t1 ? !(v->acr & 0x40) : !(v->acr & 0x20);
}

// Counter value `dt` ticks after load for a timer programmed with `cnt`, past the point
// where the lazy predicate may already have fired it.  Hardware sequence (N7): cnt, ...,
// 1, 0 at dt == cnt, then 0xFFFF at dt == cnt+1 (the tick the IRQ flag sets), 0xFFFE, ...
// wrapping modulo 2^16 for as long as nobody reloads it.  dt <= cnt with state FIRED is
// the relative eager arm's up-to-one-tick-early fire (#1998 note in the header): the
// counter has not reached zero yet, so the plain down-count is returned (monotone, no jump).
static inline uint16_t post_expiry_value(uint64_t dt, uint16_t cnt)
{
	if (dt <= cnt) return (uint16_t)(cnt - dt);
	return (uint16_t)(0xFFFFu - ((dt - cnt - 1u) & 0xFFFFu));
}

// Live count for RUNNING; 0 otherwise (fence: no S3 consumer reads after expiry) unless
// NS_VIA_TIMER_POSTEXPIRY is armed, which lifts that fence for the one-shot modes (#1938:
// the Trampoline calibration at MacOS.elf 0x20fea0 IS a post-expiry consumer).
// Samples now_ticks() exactly ONCE: deciding (fire?) and computing (count) from
// separate clock reads is a TOCTOU — time advancing between them makes
// cnt - dt underflow to 0xFFFF near expiry (guest sees the counter jump UP).  The
// post-expiry path keeps that rule: one sample decides fire AND computes the wrap, so the
// 0xFFFF it returns is always paired with IFR already latched (MAME makes the same point
// for T2: "Do not wrap before t2_tick sets IFR", Mac OS reads T2CH then IFR).
static uint16_t timer_count_now(VIA6522 *v, bool t1)
{
	uint8_t state = t1 ? v->t1_state : v->t2_state;
	const bool wrap = post_expiry_applies(v, t1);
	if (state == VIA_TIMER_IDLE) return 0;       // never armed: unchanged in both modes
	if (state != VIA_TIMER_RUNNING && !wrap) return 0;
	uint64_t dt = v->now_ticks(v->clock_opaque) - (t1 ? v->t1_load_time : v->t2_load_time);
	uint16_t cnt = t1 ? v->t1_count : v->t2_count;
	if (state == VIA_TIMER_FIRED)                // wrap only (checked above)
		return post_expiry_value(dt, cnt);
	if (dt > cnt) {
		timer_fire(v, t1);                        // latches IFR exactly once (state guard)
		return wrap ? post_expiry_value(dt, cnt) : 0;
	}
	if (dt == cnt) return 0;            // counter at 0, fires next tick (N7)
	return (uint16_t)(cnt - dt);
}

// Compute live IFR value: poll lazy timers, merge latched bits, apply bit7 master.
static uint8_t ifr_now(VIA6522 *v)
{
	timer_poll(v, false);
	timer_poll(v, true);
	uint8_t ifr = v->ifr_latched & 0x7F;
	if (ifr & v->ier & 0x7F) ifr |= 0x80;
	return ifr;
}

// #317: T1 free-run (ACR bit6). A real 6522 reloads T1 from its latch on timeout
// and keeps firing, giving the periodic 60Hz VBL interrupt the NewWorld ROM's VBL
// task queue (and Ticks) depend on. The one-shot model fired T1 ONCE, so the 68k
// VBL never fired periodically and the boot-screen VBL-task clearer (low-mem 0x172)
// starved. Gated (default-off) for a clean A/B; the faithful path retires the
// synthetic-tick pokes (#14/#62) when on. timer_arm is defined below.
static void timer_arm(VIA6522 *v, bool t1, uint16_t count);
static bool via_t1_freerun_on(void) {
	static int cached = -1;
	if (cached < 0) { const char *e = getenv("NS_M18_VIA_T1_FREERUN"); cached = (e && *e && *e != '0') ? 1 : 0; }
	return cached;
}

// Scheduler expiry events. The event captures {via, t1, gen}; it must run under
// the device's lock (locked_call -> MMIOBusWithRegion in prod, direct in tests)
// and no-op if the timer was re-armed/cleared since (generation guard).
struct VIATimerEvent { VIA6522 *v; bool t1; uint32_t gen; };
static void via_expiry_locked(void *opaque)
{
	VIATimerEvent *ev = (VIATimerEvent *)opaque;
	VIA6522 *v = ev->v;
	uint32_t cur = ev->t1 ? v->t1_gen : v->t2_gen;
	if (cur == ev->gen) {
		timer_fire(v, ev->t1);
		// #317: T1 free-run — reload from the T1 latch and keep the 60Hz VBL IRQ
		// periodic (a real 6522 does this when ACR bit6 is set). Without it T1 fires
		// once, so the 68k VBL never fires periodically. timer_arm's gen++ supersedes
		// THIS event; the RUNNING->FIRED state guard keeps IFR latched exactly once.
		if (ev->t1 && via_t1_freerun_on() && (v->acr & 0x40))
			timer_arm(v, true, (uint16_t)(((uint16_t)v->t1l_h << 8) | v->t1l_l));
		// W2-3: the eager expiry latches IFR outside any VIARead/VIAWrite —
		// recompute the summary output here too (runs under the region lock
		// via locked_call, same contract).
		via_update_irq(v);
	}
}

// #1998: see VIASetExactEagerExpiry in the header.  Written once before guest code runs.
static bool g_via_exact_eager_expiry = false;
void VIASetExactEagerExpiry(bool on) { g_via_exact_eager_expiry = on; }

// The smallest ns whose tick sample floor(ns x VIA_CLOCK_HZ / 1e9) reaches `ticks`: the
// ceil inverse of that floor, so an event due at this ns never precedes the lazy predicate.
static inline uint64_t via_ticks_to_ns_ceil(uint64_t ticks)
{
	return (uint64_t)(((unsigned __int128)ticks * 1000000000u + (VIA_CLOCK_HZ - 1u)) /
	                  VIA_CLOCK_HZ);
}

static void timer_arm(VIA6522 *v, bool t1, uint16_t count)
{
	if (t1) { v->t1_count = count; v->t1_load_time = v->now_ticks(v->clock_opaque);
	          v->t1_state = VIA_TIMER_RUNNING; v->t1_gen++; }
	else    { v->t2_count = count; v->t2_load_time = v->now_ticks(v->clock_opaque);
	          v->t2_state = VIA_TIMER_RUNNING; v->t2_gen++; }
	if (v->sched && v->locked_call) {
		VIA6522 *vv = v; bool is_t1 = t1;
		uint32_t gen = t1 ? v->t1_gen : v->t2_gen;
		auto fire = [vv, is_t1, gen]() {
			VIATimerEvent ev = { vv, is_t1, gen };
			vv->locked_call(vv->base, via_expiry_locked, &ev);
		};
		if (g_via_exact_eager_expiry) {
			// #1998: due exactly when timer_poll's `dt > count` first holds (N7: count+1).
			const uint64_t load = t1 ? v->t1_load_time : v->t2_load_time;
			v->sched->schedule_at(via_ticks_to_ns_ceil(load + (uint64_t)count + 1u), 0,
			                      fire);
		} else {
			// N7: deadline is count+1 ticks from load.
			uint64_t ns = via_ticks_to_ns((uint64_t)count + 1);
			v->sched->schedule_in(ns, fire);
		}
	}
}

static uint64_t via_read_inner(VIA6522 *v, uint32_t addr, unsigned size)
{
	(void)size;   // consumers are byte-wide; wider reads return the low byte
	unsigned reg = ((addr - v->base) >> 9) & 0xF;
	v->reg_reads[reg]++;   // M6a Wave 2 #4: read histogram (under the bus lock)
	switch (reg) {
	case R_ORB:
		if (v->pmu)
			return PmuDeriveORB(v->pmu, v->orb);
		if (v->cuda)
			// C1: bit 3 recomputed.  NO CudaSettle here (CV-10): TREQ derivation
			// is synchronous, but raise delivery is IFR-read-only — settling on
			// ORB reads can deliver the post-edge raise into IFR.2 before the
			// guest's SR read, which then clears it (the ROM 0x9584 sync park).
			return CudaDeriveORB(v->cuda, v->orb);
		return v->orb;
	case R_ORA:
	case R_ORA_NH:    return v->ora;
	case R_DDRB:      return v->ddrb;
	case R_DDRA:      return v->ddra;
	case R_T1CL:      { uint16_t r = timer_count_now(v, true);
	                    v->ifr_latched &= ~IFR_T1;          // (rev 2 S9) T1CL read acks T1, like T2's N6
	                    return r & 0xFF; }
	case R_T1CH:      { uint16_t r = timer_count_now(v, true); return r >> 8; }
	case R_T1LL:      return v->t1l_l;
	case R_T1LH:      return v->t1l_h;
	case R_T2CL:      { uint16_t r = timer_count_now(v, false);
	                    v->ifr_latched &= ~IFR_T2;          // N6: T2CL read acknowledges T2
	                    return r & 0xFF; }
	case R_T2CH:      { uint16_t r = timer_count_now(v, false); return r >> 8; }
	case R_SR:
		if (v->pmu) {
			uint8_t val = 0;
			const uint8_t before = v->ifr_latched;
			pmu_apply(v, PmuSRRead(v->pmu, &val));
			via_sr_order_record(v, VIA_SR_ORDER_READ_SR, before,
			                    v->ifr_latched, val);
			return val;
		}
		if (v->cuda) {
			uint8_t val;
			const uint8_t before = v->ifr_latched;
			cuda_apply(v, CudaSRRead(v->cuda, &val));  // M4: SR access clears IFR.2
			via_sr_order_record(v, VIA_SR_ORDER_READ_SR, before,
			                    v->ifr_latched, val);
			return val;                                // Cuda's SR replaces stored sr
		}
		cuda_touch(v, "SR read");  return v->sr;
	case R_ACR:       return v->acr;
	case R_PCR:       return v->pcr;
	case R_IFR: {
		const uint8_t before = v->ifr_latched;
		if (v->pmu)
			pmu_apply(v, PmuSettle(v->pmu));
		else if (v->cuda)
			cuda_apply(v, CudaSettle(v->cuda));   // CV-10: the ONE delivery surface
		const uint8_t value = ifr_now(v);
		via_sr_order_record(v, VIA_SR_ORDER_READ_IFR, before,
		                    v->ifr_latched, value);
		return value;
	}
	case R_IER:       return 0x80 | v->ier;   // bit7 always set on reads (6522 spec)
	}
	return 0;
}

void (*g_via_time_read_observer)(unsigned reg, uint8_t value) = NULL;

uint64_t VIARead(void *opaque, uint32_t addr, unsigned size)
{
	VIA6522 *v = (VIA6522 *)opaque;
	uint64_t r = via_read_inner(v, addr, size);
	if (__builtin_expect(g_via_time_read_observer != NULL, 0)) {
		// #1953: only the registers whose value is a host-time sample (contract in the
		// header).  SR/ORB are Cuda protocol state, not a clock read, and are not reported.
		const unsigned reg = ((addr - v->base) >> 9) & 0xF;
		if (reg == R_T1CL || reg == R_T1CH || reg == R_T2CL || reg == R_T2CH || reg == R_IFR)
			g_via_time_read_observer(reg, (uint8_t)r);
	}
	// W2-3: reads mutate IFR (timer-count acks, Cuda settle/SR clear, lazy
	// timer polls) — recompute the summary output after every access.
	via_update_irq(v);
	return r;
}

/* #284 (NS_VIA_TRACE=1, default-OFF): log every guest VIA register WRITE.
 *
 * The falsifier for a load-bearing, never-checked premise. POKE #14's comment
 * asserts "Enable60HzInts is skipped on NewWorld so T1 is never armed in IER" --
 * and the whole synthetic-60Hz scaffold rests on it. The aggregate counters
 * cannot settle it (they show reads, and reads=0 for a register the guest never
 * touches is indistinguishable from a register it writes but never reads).
 *
 * To ARM a 60Hz T1 tick a 6522 guest must: ACR bit6=1 (T1 free-run/continuous),
 * write T1LL/T1CH (T1CH starts the counter), and IER = 0xC0 (set-bit | T1). If
 * this trace shows those writes, the premise is REFUTED and the VIA path is live.
 * If it shows none of them, the premise holds and T1 genuinely is never armed. */
/* #3161: access-time guest PC lives in mmio_bus.cpp. Weak fallback so standalone
 * unit tests (test_dev_via6522) still link without mmio_bus.cpp; the strong
 * definition wins in the emulator binary. */
extern "C" __attribute__((weak)) uint32_t ns_device_access_guest_pc(const char **out_kind)
{
	if (out_kind) *out_kind = "none";
	return 0;
}
extern "C" __attribute__((weak)) void ns_device_access_pc_16b_consumer_acquire(void)
{
}
static bool via_trace_on()
{
	static int cached = -1;
	if (cached < 0) {
		const char *e = getenv("NS_VIA_TRACE");
		cached = (e && *e && strcmp(e, "0") != 0) ? 1 : 0;
		if (cached) ns_device_access_pc_16b_consumer_acquire();
	}
	return cached != 0;
}
static const char *via_regname(unsigned r)
{
	static const char *n[16] = { "ORB","ORA","DDRB","DDRA","T1CL","T1CH","T1LL","T1LH",
	                             "T2CL","T2CH","SR","ACR","PCR","IFR","IER","ORA_NH" };
	return n[r & 0xF];
}

void VIAWrite(void *opaque, uint32_t addr, unsigned size, uint64_t value)
{
	VIA6522 *v = (VIA6522 *)opaque;
	(void)size;
	uint8_t b = (uint8_t)value;
	if (via_trace_on()) {
		unsigned r = ((addr - v->base) >> 9) & 0xF;
		const char *note = "";
		/* Call out the three writes that would ARM a 60Hz T1 tick. */
		if (r == R_ACR && (b & 0x40))          note = "  <== T1 FREE-RUN enabled (ACR bit6)";
		else if (r == R_T1CH)                  note = "  <== T1 counter STARTED";
		else if (r == R_IER && (b & 0x40))     note = (b & 0x80) ? "  <== T1 IRQ ENABLED (IER set|T1)"
		                                                         : "  <== T1 IRQ DISABLED (IER clr|T1)";
		const char *pc_kind = "none";
		const uint32_t pc = ns_device_access_guest_pc(&pc_kind);
		fprintf(stderr, "[VIA-TRACE] W %-6s = 0x%02x  pc=0x%08x (%s)%s\n",
		        via_regname(r), b, pc, pc_kind, note);
	}
	switch (((addr - v->base) >> 9) & 0xF) {
	case R_ORB:
		// Cuda handshake lines live in ORB bits 3/4/5 (M3b C3: TREQ=3 input,
		// TACK=4, TIP=5, active-LOW — donor study §3.2 prose had 3/4; corrected).
		// Loud stub only while UNBOUND (M1 behavior); bound forwards to the model.
		if (!v->cuda && !v->pmu && ((v->orb ^ b) & 0x38)) cuda_touch(v, "ORB handshake bits 3/4/5");
		// C3 polarity forensics: trace value TRANSITIONS (capture-only, §2g;
		// runs in both bound and unbound modes).
		v->orb_write_count++;
		if (v->orb_wtrace_n < sizeof(v->orb_wtrace) &&
		    (v->orb_wtrace_n == 0 || v->orb_wtrace[v->orb_wtrace_n - 1] != b))
			v->orb_wtrace[v->orb_wtrace_n++] = b;
		v->orb = b;
		if (v->pmu)
			pmu_apply(v, PmuORBWritten(v->pmu, b, v->acr));
		else if (v->cuda)
			cuda_apply(v, CudaORBWritten(v->cuda, b, v->acr));
		break;
	case R_ORA:
	case R_ORA_NH:    v->ora = b; break;
	case R_DDRB:      v->ddrb = b; break;
	case R_DDRA:      v->ddra = b; break;
	// T1C-L write / T1 latch-L: just stores the low byte latch.
	case R_T1CL:
	case R_T1LL:      v->t1l_l = b; break;
	// T1 latch-H: stores latch only (does NOT start/reload the counter).
	case R_T1LH:      v->t1l_h = b; break;
	// T1C-H write: load counter from latch+b, start, clear IFR.T1.
	case R_T1CH:
		v->t1l_h = b;
		timer_arm(v, true, (uint16_t)((b << 8) | v->t1l_l));
		v->ifr_latched &= ~IFR_T1;
		break;
	// T2C-L write: latch the low byte (counter not yet loaded).
	case R_T2CL:      v->t2l_l = b; break;
	// T2C-H write: load counter from {b, t2l_l}, start, clear IFR.T2.
	case R_T2CH:
		timer_arm(v, false, (uint16_t)((b << 8) | v->t2l_l));
		v->ifr_latched &= ~IFR_T2;
		break;
	case R_SR:
		if (v->pmu) {
			pmu_apply(v, PmuSRWritten(v->pmu, b));
			if (v->acr & 0x10) PmuSRShiftOutStarted(v->pmu);
			break;
		}
		if (v->cuda) {
			cuda_apply(v, CudaSRWritten(v->cuda, b));
			// 6522 shift-OUT (ACR.4): writing SR starts an 8-bit shift; IFR.SR
			// latches on completion.  The ROM send routine (0x50009c50) polls IFR.2
			// for this with the ORB handshake at idle.  CudaSRShiftOutStarted no-ops
			// unless the timer seam is bound (NS_CUDA_SR_TIMER) — gate-off byte-
			// identical.  (M14 wall / s379 frontier 0x50009c9c.)
			if (v->acr & 0x10) CudaSRShiftOutStarted(v->cuda);
			break;
		}
		cuda_touch(v, "SR write"); v->sr = b; break;
	case R_ACR:
		v->acr = b;
		// s381: clearing ACR.4 (shift-out -> shift-in) is the Cuda driver's
		// SEND->RECEIVE turnaround — commit the shifted-out command + queue the
		// response.  No-op unless the timer seam is bound (NS_CUDA_SR_TIMER).
		if (v->pmu) PmuACRWritten(v->pmu, b);
		else if (v->cuda) CudaACRWritten(v->cuda, b);
		break;
	case R_PCR:       v->pcr = b; break;
	case R_IFR:
		// N8: write-1-to-clear clears flags ONLY; a RUNNING timer keeps running
		// (its eventual RUNNING->FIRED still latches once), a FIRED one stays
		// consumed. But first settle any deadline that already passed (the flag
		// must exist before it can be cleared; without this, a blind clear is
		// "resurrected" by the next poll — on hardware the flag was set at the
		// deadline, so that clear is permanent).
		if (b & IFR_T1) timer_poll(v, true);
		if (b & IFR_T2) timer_poll(v, false);
		v->ifr_latched &= ~(b & 0x7F);
		break;
	case R_IER:
		// Bit 7 = 1: set (enable) the masked bits. Bit 7 = 0: clear (disable).
		if (b & 0x80) v->ier |= (b & 0x7F);
		else          v->ier &= ~(b & 0x7F);
		break;
	}
	// W2-3: writes mutate IFR/IER (W1C, timer loads, IER enables, Cuda seam)
	// — recompute the summary output after every access.
	via_update_irq(v);
}

static const uint32_t kViaStateTag = 0x31414956u; /* "VIA1" */
static const uint16_t kViaStateVersion = 1u;

bool VIA6522::SaveState(DeviceStateWriter &w) const
{
	const uint64_t cur_ticks = this->now_ticks ? this->now_ticks(this->clock_opaque) : 0;
	const uint64_t t1_elapsed = (this->t1_state != VIA_TIMER_IDLE) ? (cur_ticks - this->t1_load_time) : 0;
	const uint64_t t2_elapsed = (this->t2_state != VIA_TIMER_IDLE) ? (cur_ticks - this->t2_load_time) : 0;
	const uint64_t t1_rem_ticks = (this->t1_state == VIA_TIMER_RUNNING && t1_elapsed <= (uint64_t)this->t1_count)
	    ? ((uint64_t)this->t1_count + 1ull - t1_elapsed) : 0ull;
	const uint64_t t2_rem_ticks = (this->t2_state == VIA_TIMER_RUNNING && t2_elapsed <= (uint64_t)this->t2_count)
	    ? ((uint64_t)this->t2_count + 1ull - t2_elapsed) : 0ull;
	const uint64_t t1_rem_ns = (this->t1_state == VIA_TIMER_RUNNING) ? via_ticks_to_ns(t1_rem_ticks) : 0ull;
	const uint64_t t2_rem_ns = (this->t2_state == VIA_TIMER_RUNNING) ? via_ticks_to_ns(t2_rem_ticks) : 0ull;

	if (!w.BeginBlock(kViaStateTag, kViaStateVersion))
		return false;
	if (!w.WriteU32(this->base) ||
	    !w.WriteU8(this->ora) ||
	    !w.WriteU8(this->orb) ||
	    !w.WriteU8(this->ddra) ||
	    !w.WriteU8(this->ddrb) ||
	    !w.WriteU8(this->acr) ||
	    !w.WriteU8(this->pcr) ||
	    !w.WriteU8(this->sr) ||
	    !w.WriteU8(this->ier) ||
	    !w.WriteU8(this->ifr_latched) ||
	    !w.WriteU8(this->t1l_l) ||
	    !w.WriteU8(this->t1l_h) ||
	    !w.WriteU8(this->t2l_l) ||
	    !w.WriteU16(this->t1_count) ||
	    !w.WriteU16(this->t2_count) ||
	    !w.WriteU8(this->t1_state) ||
	    !w.WriteU8(this->t2_state) ||
	    !w.WriteU32(this->t1_gen) ||
	    !w.WriteU32(this->t2_gen) ||
	    !w.WriteU64(t1_elapsed) ||
	    !w.WriteU64(t2_elapsed) ||
	    !w.WriteU64(t1_rem_ns) ||
	    !w.WriteU64(t2_rem_ns) ||
	    !w.WriteU8(this->irq_out) ||
	    !w.WriteU64(this->cuda_touches) ||
	    !w.WriteBool(this->cuda_warned) ||
	    !w.WriteBytes(this->orb_wtrace, sizeof(this->orb_wtrace)) ||
	    !w.WriteU32(this->orb_wtrace_n) ||
	    !w.WriteU64(this->orb_write_count) ||
	    !w.WriteU64(this->irq_raises) ||
	    !w.WriteU64(this->irq_lowers))
		return false;
	for (int i = 0; i < 16; ++i) {
		if (!w.WriteU64(this->reg_reads[i]))
			return false;
	}
	return w.EndBlock();
}

bool VIA6522::LoadState(DeviceStateReader &r)
{
	DeviceStateReader sub;
	if (!r.ReadBlock(kViaStateTag, kViaStateVersion, &sub))
		return false;

	VIA6522 tmp;
	memset(&tmp, 0, sizeof(tmp));
	uint64_t t1_elapsed = 0, t2_elapsed = 0;
	uint64_t t1_rem_ns = 0, t2_rem_ns = 0;

	if (!sub.ReadU32(&tmp.base) ||
	    !sub.ReadU8(&tmp.ora) ||
	    !sub.ReadU8(&tmp.orb) ||
	    !sub.ReadU8(&tmp.ddra) ||
	    !sub.ReadU8(&tmp.ddrb) ||
	    !sub.ReadU8(&tmp.acr) ||
	    !sub.ReadU8(&tmp.pcr) ||
	    !sub.ReadU8(&tmp.sr) ||
	    !sub.ReadU8(&tmp.ier) ||
	    !sub.ReadU8(&tmp.ifr_latched) ||
	    !sub.ReadU8(&tmp.t1l_l) ||
	    !sub.ReadU8(&tmp.t1l_h) ||
	    !sub.ReadU8(&tmp.t2l_l) ||
	    !sub.ReadU16(&tmp.t1_count) ||
	    !sub.ReadU16(&tmp.t2_count) ||
	    !sub.ReadU8(&tmp.t1_state) ||
	    !sub.ReadU8(&tmp.t2_state) ||
	    !sub.ReadU32(&tmp.t1_gen) ||
	    !sub.ReadU32(&tmp.t2_gen) ||
	    !sub.ReadU64(&t1_elapsed) ||
	    !sub.ReadU64(&t2_elapsed) ||
	    !sub.ReadU64(&t1_rem_ns) ||
	    !sub.ReadU64(&t2_rem_ns) ||
	    !sub.ReadU8(&tmp.irq_out) ||
	    !sub.ReadU64(&tmp.cuda_touches) ||
	    !sub.ReadBool(&tmp.cuda_warned) ||
	    !sub.ReadBytes(tmp.orb_wtrace, sizeof(tmp.orb_wtrace)) ||
	    !sub.ReadU32(&tmp.orb_wtrace_n) ||
	    !sub.ReadU64(&tmp.orb_write_count) ||
	    !sub.ReadU64(&tmp.irq_raises) ||
	    !sub.ReadU64(&tmp.irq_lowers))
		return false;
	for (int i = 0; i < 16; ++i) {
		if (!sub.ReadU64(&tmp.reg_reads[i]))
			return false;
	}
	if (!sub.ExpectEOF())
		return false;

	if (tmp.t1_state > VIA_TIMER_FIRED || tmp.t2_state > VIA_TIMER_FIRED ||
	    tmp.irq_out > 1u || tmp.orb_wtrace_n > sizeof(tmp.orb_wtrace))
		return false;

	/* Preserve wired host callbacks, clock source, scheduler, and sub-devices. */
	tmp.now_ticks = this->now_ticks;
	tmp.clock_opaque = this->clock_opaque;
	tmp.sched = this->sched;
	tmp.locked_call = this->locked_call;
	tmp.cuda = this->cuda;
	tmp.pmu = this->pmu;
	tmp.irq_fn = this->irq_fn;
	tmp.irq_opaque = this->irq_opaque;
	tmp.cuda_warn_what = NULL;
	tmp.sr_order_enabled = this->sr_order_enabled;

	const uint64_t fresh_ticks = tmp.now_ticks ? tmp.now_ticks(tmp.clock_opaque) : 0;
	tmp.t1_load_time = (tmp.t1_state != VIA_TIMER_IDLE) ? (fresh_ticks - t1_elapsed) : 0;
	tmp.t2_load_time = (tmp.t2_state != VIA_TIMER_IDLE) ? (fresh_ticks - t2_elapsed) : 0;

	*this = tmp;

	/* Single timer ownership: re-arm any RUNNING timer freshly on the bound scheduler. */
	if (this->sched && this->locked_call) {
		if (this->t1_state == VIA_TIMER_RUNNING) {
			VIA6522 *vv = this;
			const uint32_t gen = this->t1_gen;
			auto fire = [vv, gen]() {
				VIATimerEvent ev = { vv, true, gen };
				vv->locked_call(vv->base, via_expiry_locked, &ev);
			};
			this->sched->schedule_in(t1_rem_ns, fire);
		}
		if (this->t2_state == VIA_TIMER_RUNNING) {
			VIA6522 *vv = this;
			const uint32_t gen = this->t2_gen;
			auto fire = [vv, gen]() {
				VIATimerEvent ev = { vv, false, gen };
				vv->locked_call(vv->base, via_expiry_locked, &ev);
			};
			this->sched->schedule_in(t2_rem_ns, fire);
		}
	}
	return true;
}
