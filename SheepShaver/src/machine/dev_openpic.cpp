/*
 *  dev_openpic.cpp - OpenPIC (KeyLargo MPIC) model implementation.
 *  Adapted from QEMU hw/intc/openpic.c + include/hw/ppc/openpic.h
 *  @ de5d8bfd6105d3dd3ae668df9762df244a6d1506 (MIT, Jocelyn Mayer and Alexander
 *  Graf; notice in the top-level COPYRIGHT file).  Scope, divergences, and the §2g rules are
 *  documented in dev_openpic.h.
 *
 *  Oracle cross-reference map (openpic.c line numbers @ the pinned SHA):
 *    openpic_reset            :1254  -> reset_registers()
 *    openpic_gbl_read/write   :623/562 -> glb_read()/glb_write()
 *    openpic_src_read/write   :853/828 -> src_read()/src_write()
 *    openpic_cpu_read/write_internal :1109/965 -> cpu_read()/cpu_write()
 *    openpic_iack             :1056  -> do_iack()
 *    openpic_set_irq          :388   -> set_input()
 *    openpic_update_irq       :325   -> update_irq()
 *    IRQ_local_pipe           :238   -> local_pipe()
 *    IRQ_check/IRQ_get_next   :205/230 -> queue_next()
 *    write_IRQreg_ivpr/idr    :503/445 -> write_ivpr()/write_idr()
 */

#include "dev_openpic.h"
#include "device_state_codec.h"

#include <stdio.h>    // snprintf — formatters only (safe threads, never bus paths)
#include <string.h>
#include <stdlib.h>   // getenv — read ONCE at init (OpenPICReset), never on a bus path

#ifdef MACHINE_PROFILE_STANDALONE_TEST
extern "C" uint32_t ns_m18_guest_pc_ppc(void) { return 0; }
extern "C" void ns_ext_eoi_chain_event(uint32_t, uint32_t, uint32_t) {}
extern "C" uint64_t ns_ext_slot4_audit_count(void) { return 0; }
#else
extern "C" uint32_t ns_m18_guest_pc_ppc(void);
extern "C" void ns_ext_eoi_chain_event(uint32_t stage, uint32_t a, uint32_t b);
extern "C" uint64_t ns_ext_slot4_audit_count(void);
#endif

// S57 diagnostic (NS_PIC_FORCE_EOI_CLEAR): force servicing_bits=0 after each EOI to
// test the stuck-in-service hypothesis. Read once at init; checked on the bus path.
static int g_force_eoi_clear = 0;
static int g_ext_eoi_audit = 0;
static int g_ext_eoi_ring = 0;
static uint64_t g_display_audit_iacks = 0;
static uint64_t g_display_audit_eois = 0;
static uint64_t g_display_last_iack_slot4 = 0;
static uint64_t g_display_last_eoi_slot4 = 0;

#define IVPR_PRIO(x) ((int)(((x) & OPENPIC_IVPR_PRIO_MASK) >> OPENPIC_IVPR_PRIO_SHIFT))

// Sub-bank offsets within the region (oracle: OPENPIC_*_REG_START/SIZE)
#define GLB_START 0x0u
#define GLB_END   0x10F0u
#define TMR_START 0x10F0u
#define TMR_END   0x1310u
#define SRC_START 0x10000u
#define SRC_END   0x12000u
#define CPU_START 0x20000u

// ---------------------------------------------------------------------------
// §2g warning latch (one pending at a time; taking it re-arms — VIA pattern)

static void latch_warn(OpenPICDevice *p, const char *what)
{
	p->warned = 1;
	if (!p->warn_what)
		p->warn_what = what;
}

const char *OpenPICTakePendingWarning(OpenPICDevice *p)
{
	const char *w = p->warn_what;
	p->warn_what = NULL;
	return w;
}

// ---------------------------------------------------------------------------
// Queues.  64 sources fit one uint64_t.  queue_next mirrors IRQ_check
// (openpic.c:205): scan ascending, strictly-greater priority wins, so the
// lowest source number wins priority ties.  Returns -1 / *prio_out = -1 when
// the queue is empty (the oracle's empty-queue priority).

static int queue_next(const OpenPICDevice *p, uint64_t bits, int *prio_out)
{
	int irq = -1, priority = -1;
	for (int i = 0; i < OPENPIC_NUM_SRC; i++) {
		if (!(bits & (1ull << i)))
			continue;
		if (IVPR_PRIO(p->ivpr[i]) > priority) {
			irq = i;
			priority = IVPR_PRIO(p->ivpr[i]);
		}
	}
	if (prio_out)
		*prio_out = priority;
	return irq;
}

// Output line: transitions only (QEMU's redundant qemu_irq_raise/lower calls
// are level-idempotent — the transition is the observable behavior).
static void set_output(OpenPICDevice *p, bool asserted)
{
	if (p->out_asserted == (asserted ? 1 : 0))
		return;
	p->out_asserted = asserted ? 1 : 0;
	if (asserted)
		p->out_raises++;
	else
		p->out_lowers++;
	if (p->out_fn)
		p->out_fn(p->out_opaque, asserted);
}

// IRQ_local_pipe (openpic.c:238), single CPU, INT output only.
static void local_pipe(OpenPICDevice *p, int n, bool active)
{
	int priority = IVPR_PRIO(p->ivpr[n]);
	int raised_prio, servicing_prio;

	// S57 DECISIVE EXPERIMENT (NS_PIC_FORCE_EOI_CLEAR): drop the in-service mask
	// at the point where it would hide a new raise. iacks=2/eois=1 leaves a stuck
	// servicing bit; if that masking is the root, clearing it here lets the raise
	// reach set_output -> irq_fired climbs past 2 + blue leaves PwrIdle. If it does
	// NOT climb, the masking is NOT the bottleneck (re-root). Diagnostic, not a fix.
	if (g_force_eoi_clear)
		p->servicing_bits = 0;

	if (active)
		p->raised_bits |= 1ull << n;
	else
		p->raised_bits &= ~(1ull << n);

	if (active && priority <= p->ctpr) {
		active = false;          // gated by task priority (line stays raised)
		p->lp_ctpr_gated++;      // S57 diag
	}

	if (active) {
		queue_next(p, p->servicing_bits, &servicing_prio);
		if (servicing_prio >= 0 && priority <= servicing_prio) {
			// hidden behind the in-service interrupt: no output change
			p->lp_svc_masked++;  // S57 diag
		} else {
			set_output(p, true);
			p->lp_out_set++;     // S57 diag
		}
	} else {
		queue_next(p, p->raised_bits, &raised_prio);
		queue_next(p, p->servicing_bits, &servicing_prio);
		if (raised_prio > p->ctpr && raised_prio > servicing_prio) {
			// IRQ line stays asserted (something else is deliverable)
		} else {
			set_output(p, false);
		}
	}
}

// openpic_update_irq (openpic.c:325): registers for source n changed.
static void update_irq(OpenPICDevice *p, int n)
{
	bool active = p->pending[n] != 0;
	bool was_active;

	if (p->ivpr[n] & OPENPIC_IVPR_MASK)
		active = false;                       // source disabled

	was_active = (p->ivpr[n] & OPENPIC_IVPR_ACTIVITY) != 0;
	if (!active && !was_active)
		return;

	if (active)
		p->ivpr[n] |= OPENPIC_IVPR_ACTIVITY;
	else
		p->ivpr[n] &= ~OPENPIC_IVPR_ACTIVITY;

	if ((p->idr[n] & 1u) == 0) {
		p->lp_idr_notarget++;                 // S57 diag
		return;                               // no target (activity stays set)
	}

	local_pipe(p, n, active);
}

// openpic_set_irq (openpic.c:388), INT-output sources only.
static void set_input(OpenPICDevice *p, int n, int level)
{
	if (p->level[n]) {
		p->pending[n] = level ? 1 : 0;        // level-sensitive: track the line
		update_irq(p, n);
	} else if (level) {
		p->pending[n] = 1;                    // edge-sensitive: latch on raise
		update_irq(p, n);
	}
	// edge + lower: no-op (oracle)
}

// ---------------------------------------------------------------------------
// Register writes

// write_IRQreg_ivpr (openpic.c:503).  ACTIVITY read-only; MODE not writable
// (absent from the mask — any write clears it, oracle-exact); IRQ_TYPE_NORMAL
// => level tracks the SENSE bit.
static void write_ivpr(OpenPICDevice *p, int n, uint32_t val)
{
	const uint32_t mask = OPENPIC_IVPR_MASK | OPENPIC_IVPR_PRIO_MASK |
	                      OPENPIC_IVPR_SENSE | OPENPIC_IVPR_POLARITY |
	                      OPENPIC_VECTOR_MASK;
	p->ivpr[n] = (p->ivpr[n] & OPENPIC_IVPR_ACTIVITY) | (val & mask);
	p->level[n] = (p->ivpr[n] & OPENPIC_IVPR_SENSE) ? 1 : 0;
	update_irq(p, n);
}

// write_IRQreg_idr (openpic.c:445), no IDR_CRIT flag on KeyLargo:
// idr = val & ((1 << nb_cpus) - 1) = val & 1.  NOTE: no update_irq (oracle).
static void write_idr(OpenPICDevice *p, int n, uint32_t val)
{
	p->idr[n] = val & 1u;
}

// openpic_reset (openpic.c:1254) with the KeyLargo realize config
// (openpic.c:1570).  Resets register state ONLY — base, the output binding,
// telemetry, and the Q8 first-IACK record survive (documented divergence:
// QEMU's device reset has no such distinction; the register-visible state is
// identical, and a GCR soft reset preserving diagnostics is strictly more
// useful here).
// #284 fidelity fix (NS_M18_OPENPIC_RESET_CPU0, default-OFF for A/B): the real
// KeyLargo OpenPIC reset defaults are IDR=CPU0 / CTPR=0 (oracle-measured src-0x19:
// IDR=CPU0, CTPR=0, guest writes ONLY IVPR). Our historical idr=0/ctpr=15 is
// UNFAITHFUL -> a source unmasked by HardwareInit still has no CPU target and every
// raise is dropped (idr_notarget). Under the gate, reset IDR->CPU0 (bit0) + CTPR->0.
static int g_openpic_reset_cpu0 = -1;

static void reset_registers(OpenPICDevice *p)
{
	if (g_openpic_reset_cpu0 < 0) {
		const char *e = getenv("NS_M18_OPENPIC_RESET_CPU0");
		g_openpic_reset_cpu0 = (e && *e && *e != '0') ? 1 : 0;
	}
	const uint32_t idr_reset  = g_openpic_reset_cpu0 ? 1u : 0u;   // CPU0 target vs none
	const uint32_t ctpr_reset = g_openpic_reset_cpu0 ? 0u : 15u;  // accept all vs mask all
	p->gcr = 0;                               // reset completes synchronously
	p->spve = 0xFFFFFFFFu & OPENPIC_VECTOR_MASK;
	for (int i = 0; i < OPENPIC_NUM_SRC; i++) {
		p->ivpr[i] = OPENPIC_IVPR_RESET;      // masked, MODE set
		p->idr[i] = idr_reset;                // #284: CPU0 default under the gate
		p->pending[i] = 0;
		p->level[i] = 0;                      // reset SENSE = 0 => edge
	}
	p->ctpr = ctpr_reset;                     // #284: 0 (accept all) under the gate
	p->raised_bits = 0;
	p->servicing_bits = 0;
	set_output(p, false);
}

void OpenPICReset(OpenPICDevice *p, uint32_t base)
{
	memset(p, 0, sizeof(*p));
	p->base = base;
	reset_registers(p);
	// S57 diagnostic flag, read once here (safe init thread, never the bus path).
	const char *e = getenv("NS_PIC_FORCE_EOI_CLEAR");
	g_force_eoi_clear = (e && *e && *e != '0') ? 1 : 0;
	e = getenv("NS_M18_EXT_EOI_AUDIT");
	g_ext_eoi_audit = (e && *e && *e != '0') ? 1 : 0;
	e = getenv("NS_M18_EXT_EOI_RING");
	g_ext_eoi_ring = (e && *e && *e != '0') ? 1 : 0;
	g_display_audit_iacks = 0;
	g_display_audit_eois = 0;
	g_display_last_iack_slot4 = 0;
	g_display_last_eoi_slot4 = 0;
}

void OpenPICBindOutput(OpenPICDevice *p, OpenPICOutputFn fn, void *opaque)
{
	p->out_fn = fn;
	p->out_opaque = opaque;
}

bool OpenPICOutputAsserted(const OpenPICDevice *p)
{
	return p->out_asserted != 0;
}

// ---------------------------------------------------------------------------
// Input lines

void OpenPICRaiseInput(OpenPICDevice *p, unsigned n)
{
	if (n >= OPENPIC_NUM_SRC) {
		p->bad_inputs++;
		latch_warn(p, "openpic: Raise/LowerInput source out of range (>= 64)");
		return;
	}
	p->raises[n]++;
	set_input(p, (int)n, 1);
}

void OpenPICLowerInput(OpenPICDevice *p, unsigned n)
{
	if (n >= OPENPIC_NUM_SRC) {
		p->bad_inputs++;
		latch_warn(p, "openpic: Raise/LowerInput source out of range (>= 64)");
		return;
	}
	p->lowers++;
	set_input(p, (int)n, 0);
}

bool OpenPICSourcePending(const OpenPICDevice *p, unsigned n)
{
	if (!p || n >= OPENPIC_NUM_SRC)
		return false;
	return p->pending[n] != 0;
}

bool OpenPICSourceServicing(const OpenPICDevice *p, unsigned n)
{
	if (!p || n >= OPENPIC_NUM_SRC)
		return false;
	return (p->servicing_bits & (1ull << n)) != 0;
}

bool OpenPICTryRaiseEdge(OpenPICDevice *p, unsigned n)
{
	if (!p)
		return false;
	if (n >= OPENPIC_NUM_SRC) {
		p->bad_inputs++;
		latch_warn(p, "openpic: TryRaiseEdge source out of range (>= 64)");
		return false;
	}
	// Edge pacing is invalid for level-triggered sources (SENSE=1), whose
	// pending latch tracks the physical line until OpenPICLowerInput instead of
	// clearing on IACK. Refuse level sources and already-pending edge sources
	// without incrementing raises[n].
	if (p->level[n] || p->pending[n])
		return false;
	OpenPICRaiseInput(p, n);
	return true;
}

// ---------------------------------------------------------------------------
// IACK / EOI / CTPR (openpic_iack :1056, openpic_cpu_write_internal :965)

static uint32_t do_iack(OpenPICDevice *p)
{
	uint32_t retval;
	int irq, prio;

	p->iacks_total++;
	set_output(p, false);                     // oracle lowers unconditionally

	irq = queue_next(p, p->raised_bits, &prio);
	if (irq < 0) {
		p->iacks_spurious++;
		return p->spve;                       // nothing pending
	}

	if (!(p->ivpr[irq] & OPENPIC_IVPR_ACTIVITY) || !(IVPR_PRIO(p->ivpr[irq]) > p->ctpr)) {
		// "bad raised IRQ": raised but not deliverable (e.g. gated by CTPR).
		// Oracle error_report path — we latch instead (§2g) and return SPVE.
		p->iacks_bad++;
		latch_warn(p, "openpic: IACK found a raised-but-undeliverable source");
		update_irq(p, irq);
		retval = p->spve;
	} else {
		p->servicing_bits |= 1ull << irq;     // enter servicing
		retval = p->ivpr[irq] & OPENPIC_VECTOR_MASK;
		p->iacks[irq]++;
		if (g_ext_eoi_audit && irq == 0x1d) {
			g_display_audit_iacks++;
			g_display_last_iack_slot4 = ns_ext_slot4_audit_count();
		}
		if (g_ext_eoi_ring)
			ns_ext_eoi_chain_event(2, (uint32_t)irq, ns_m18_guest_pc_ppc());
		if (!(p->first_iack_seen & (1ull << irq))) {   // Q8 tripwire record
			p->first_iack_seen |= 1ull << irq;
			p->first_iack_vec[irq] = (uint8_t)retval;
		}
	}

	if (!p->level[irq]) {
		// edge-sensitive: consumed by IACK (runs on the bad path too, oracle)
		p->ivpr[irq] &= ~OPENPIC_IVPR_ACTIVITY;
		p->pending[irq] = 0;
		p->raised_bits &= ~(1ull << irq);
	}
	// (IPI/timer multicast block: absent on this model)

	return retval;
}

static void do_eoi(OpenPICDevice *p)
{
	int s_irq, s_prio, n_irq, n_prio;

	s_irq = queue_next(p, p->servicing_bits, &s_prio);
	if (s_irq < 0) {
		p->eois_empty++;                      // EOI with nothing in service
		return;
	}

	p->servicing_bits &= ~(1ull << s_irq);
	p->eois[s_irq]++;
	if (g_ext_eoi_audit && s_irq == 0x1d) {
		g_display_audit_eois++;
		g_display_last_eoi_slot4 = ns_ext_slot4_audit_count();
	}
	if (g_ext_eoi_ring)
		ns_ext_eoi_chain_event(3, (uint32_t)s_irq, ns_m18_guest_pc_ppc());

	/* Level-sensitive source: EOI must NOT clear the pending/ACTIVITY state.
	 * On real KeyLargo MPIC hardware (and the QEMU openpic.c oracle) a level
	 * source's active bit reflects the physical line: it is cleared only when
	 * the *device* deasserts (OpenPICLowerInput -> set_input(...,0)), never by
	 * IACK or EOI.  If the line is still held high at EOI, the interrupt
	 * re-asserts — that is the defining behavior of a level interrupt, and the
	 * OS is responsible for quiescing the source (e.g. reading VIA IFR) before
	 * EOI.  A prior revision (#59) force-cleared ACTIVITY here to paper over a
	 * synthetic source that was never lowered; that diverged from the oracle,
	 * broke the level-sensitive unit test (section H, re-assert after EOI), and
	 * was itself dead on the HEAVY boot path (HOST=edge, VIA=masked).  The
	 * correct contract is: the device model that raises the input owns lowering
	 * it — the PIC does not silently drop a still-asserted level line.  See
	 * issue #139. */

	// S57 DECISIVE EXPERIMENT (reviewer check 3, gated NS_PIC_FORCE_EOI_CLEAR):
	// force ALL in-service bits clear after this EOI. The hypothesis is that the
	// NK drains a 2nd IACK in one handler (iacks=2) but issues only 1 EOI (eois=1),
	// leaving servicing_bits stuck so local_pipe() hides every subsequent raise
	// (irq_fired capped at 2). If forcing servicing_bits=0 makes irq_fired climb
	// past 2 AND blue leaves PwrIdle -> confirmed PIC-model bug (fix it here). If
	// blue still parks -> the wake needs drivers. DIAGNOSTIC ONLY, not the fix.
	queue_next(p, p->servicing_bits, &s_prio);          // next in service
	n_irq = queue_next(p, p->raised_bits, &n_prio);     // queued interrupts
	if (n_irq >= 0 && n_prio > s_prio) {
		// NOTE: the oracle's EOI re-raise does NOT re-check CTPR — matched.
		set_output(p, true);
	}
}

/* CTPR write (oracle: openpic_cpu_write_internal :965, the 0x80 case).
 *
 * RECOMPUTE DIVERGENCE NOTE (the b86449c9 review minor, owed to W2-3 — the
 * equivalence analysis, written down): QEMU's CTPR path consults the CACHED
 * queue priorities it maintains incrementally (dst->raised.priority /
 * dst->servicing.priority, kept current by IRQ_check after every queue
 * mutation):
 *     if (dst->raised.priority <= dst->ctpr)        -> lower output
 *     else if (dst->raised.priority > dst->servicing.priority) -> raise
 * This model keeps no cached priorities; it RECOMPUTES both via queue_next()
 * (a full scan of raised_bits/servicing_bits). Equivalent by analysis:
 * queue_next computes exactly the value IRQ_check caches — the highest IVPR
 * priority over the same membership bits (and -1 when empty, matching the
 * oracle's reset/empty priority) — and every mutation of raised_bits/
 * servicing_bits in this file goes through paths that leave the bits
 * authoritative. So cached-vs-recomputed cannot diverge unless the bit sets
 * themselves diverge, which would be a bug in BOTH representations. The
 * comparison chain below is then literal: raised <= ctpr lowers, else
 * raised > servicing raises, else no change — oracle-exact. */
static void write_ctpr(OpenPICDevice *p, uint32_t val)
{
	int raised_prio, servicing_prio;

	p->ctpr = (int32_t)(val & 0xFu);
	queue_next(p, p->raised_bits, &raised_prio);
	queue_next(p, p->servicing_bits, &servicing_prio);
	if (raised_prio <= p->ctpr)
		set_output(p, false);
	else if (raised_prio > servicing_prio)
		set_output(p, true);
}

// ---------------------------------------------------------------------------
// CPU bank (CPU0 only; reg = offset & 0xFF0 within the per-CPU window)

static uint32_t cpu_read(OpenPICDevice *p, uint32_t reg)
{
	switch (reg) {
	case 0x80:  return (uint32_t)p->ctpr;     // CTPR
	case 0x90:  return 0;                     // WHOAMI (CPU0)
	case 0xA0:  return do_iack(p);            // IACK
	case 0xB0:  return 0;                     // EOI reads as 0
	case 0x40: case 0x50: case 0x60: case 0x70:   // IPIDR: absent device
		p->ipi_touches++;
		latch_warn(p, "openpic: IPI register touched (absent device)");
		return 0xFFFFFFFFu;
	default:
		p->unknown_accesses++;
		latch_warn(p, "openpic: unknown CPU-bank register");
		return 0xFFFFFFFFu;
	}
}

static void cpu_write(OpenPICDevice *p, uint32_t reg, uint32_t val)
{
	switch (reg) {
	case 0x80:  write_ctpr(p, val); break;    // CTPR
	case 0x90:  break;                        // WHOAMI read-only
	case 0xA0:  break;                        // IACK read-only
	case 0xB0:  do_eoi(p); break;         // EOI
	case 0x40: case 0x50: case 0x60: case 0x70:   // IPIDR: absent device
		p->ipi_touches++;
		latch_warn(p, "openpic: IPI register touched (absent device)");
		break;
	default:
		p->unknown_accesses++;
		latch_warn(p, "openpic: unknown CPU-bank register");
		break;
	}
}

// ---------------------------------------------------------------------------
// Global bank

static uint32_t glb_read(OpenPICDevice *p, uint32_t off)
{
	if (off & 0xFu) {
		p->unknown_accesses++;
		latch_warn(p, "openpic: unaligned global-bank access");
		return 0xFFFFFFFFu;
	}
	switch (off) {
	case 0x00:    return 0xFFFFFFFFu;         // BRR1 (KeyLargo brr1 = -1)
	case 0x80: case 0x90: case 0xA0: case 0xB0:
	case 0x40: case 0x50: case 0x60: case 0x70:
		return cpu_read(p, off);              // per-CPU alias (current = CPU0)
	case 0x1000:  return OPENPIC_FRR_VALUE;   // FRR
	case 0x1020:  return p->gcr;              // GCR
	case 0x1080:  return 0;                   // VIR (VIR_GENERIC)
	case 0x1090:  return 0;                   // PIR reads as 0
	case 0x10A0: case 0x10B0: case 0x10C0: case 0x10D0:   // IPI_IVPR: absent
		p->ipi_touches++;
		latch_warn(p, "openpic: IPI register touched (absent device)");
		return 0xFFFFFFFFu;
	case 0x10E0:  return p->spve;             // SPVE
	default:
		p->unknown_accesses++;
		latch_warn(p, "openpic: unknown global-bank register");
		return 0xFFFFFFFFu;
	}
}

static void glb_write(OpenPICDevice *p, uint32_t off, uint32_t val)
{
	if (off & 0xFu) {
		p->unknown_accesses++;
		latch_warn(p, "openpic: unaligned global-bank access");
		return;
	}
	switch (off) {
	case 0x00:    break;                      // BRR1 read-only
	case 0x80: case 0x90: case 0xA0: case 0xB0:
	case 0x40: case 0x50: case 0x60: case 0x70:
		cpu_write(p, off, val);               // per-CPU alias (current = CPU0)
		break;
	case 0x1000:  break;                      // FRR read-only
	case 0x1020:                              // GCR
		if (val & OPENPIC_GCR_RESET) {
			reset_registers(p);
			p->gcr_resets++;
		} else {
			p->gcr = (p->gcr & ~OPENPIC_GCR_MODE_MIXED) |
			         ((uint32_t)val & OPENPIC_GCR_MODE_MIXED);
		}
		break;
	case 0x1080:  break;                      // VIR read-only
	case 0x1090:                              // PIR: CPU-reset output unmodeled
		p->pir_writes++;
		latch_warn(p, "openpic: PIR write (CPU soft-reset unmodeled)");
		break;
	case 0x10A0: case 0x10B0: case 0x10C0: case 0x10D0:   // IPI_IVPR: absent
		p->ipi_touches++;
		latch_warn(p, "openpic: IPI register touched (absent device)");
		break;
	case 0x10E0:                              // SPVE
		p->spve = (uint32_t)val & OPENPIC_VECTOR_MASK;
		break;
	default:
		p->unknown_accesses++;
		latch_warn(p, "openpic: unknown global-bank register");
		break;
	}
}

// ---------------------------------------------------------------------------
// Source bank: idx = (off - SRC_START) >> 5; reg = off & 0x1F
// (0x00 IVPR, 0x10 IDR; 0x18 ILR is FSL-only — unknown here)

static uint32_t src_read(OpenPICDevice *p, uint32_t off)
{
	uint32_t idx = (off - SRC_START) >> 5;
	uint32_t reg = off & 0x1Fu;

	if (idx >= OPENPIC_NUM_SRC) {
		// QEMU stores these inertly (src[] spans 264); absent here (header note)
		if (idx < OPENPIC_NUM_SRC + 4) {      // the 4 KeyLargo IPI sources
			p->ipi_touches++;
			latch_warn(p, "openpic: IPI register touched (absent device)");
		} else {
			p->unknown_accesses++;
			latch_warn(p, "openpic: source index out of range (>= 64)");
		}
		return 0xFFFFFFFFu;
	}
	switch (reg) {
	case 0x00:  return p->ivpr[idx];
	case 0x10:  return p->idr[idx];
	default:
		p->unknown_accesses++;
		latch_warn(p, "openpic: unknown source-bank register");
		return 0xFFFFFFFFu;
	}
}

static void src_write(OpenPICDevice *p, uint32_t off, uint32_t val)
{
	uint32_t idx = (off - SRC_START) >> 5;
	uint32_t reg = off & 0x1Fu;

	if (idx >= OPENPIC_NUM_SRC) {
		if (idx < OPENPIC_NUM_SRC + 4) {
			p->ipi_touches++;
			latch_warn(p, "openpic: IPI register touched (absent device)");
		} else {
			p->unknown_accesses++;
			latch_warn(p, "openpic: source index out of range (>= 64)");
		}
		return;
	}
	switch (reg) {
	case 0x00:  write_ivpr(p, (int)idx, val); break;
	case 0x10:  write_idr(p, (int)idx, val); break;
	default:
		p->unknown_accesses++;
		latch_warn(p, "openpic: unknown source-bank register");
		break;
	}
}

// ---------------------------------------------------------------------------
// MMIODevice-shaped entry points

uint64_t OpenPICRead(void *opaque, uint32_t addr, unsigned size)
{
	OpenPICDevice *p = (OpenPICDevice *)opaque;
	uint32_t off = addr - p->base;

	p->reads++;
	if (size != 4 || off >= OPENPIC_REGION_SPAN) {
		p->unknown_accesses++;
		latch_warn(p, "openpic: non-32-bit or out-of-span access");
		return 0xFFFFFFFFu;
	}
	if (off < GLB_END)
		return glb_read(p, off);
	if (off < TMR_END) {                      // timer bank: absent device
		p->timer_touches++;
		latch_warn(p, "openpic: timer-bank register touched (absent device)");
		return 0xFFFFFFFFu;
	}
	if (off >= SRC_START && off < SRC_END)
		return src_read(p, off);
	if (off >= CPU_START) {
		uint32_t idx = (off & 0x1F000u) >> 12;    // per-CPU window
		if (idx != 0) {                       // CPU1+ invalid (single CPU)
			p->unknown_accesses++;
			latch_warn(p, "openpic: non-CPU0 per-CPU bank access");
			return 0xFFFFFFFFu;
		}
		if (off & 0xFu) {
			p->unknown_accesses++;
			latch_warn(p, "openpic: unaligned CPU-bank access");
			return 0xFFFFFFFFu;
		}
		return cpu_read(p, off & 0xFF0u);
	}

	p->unknown_accesses++;                    // inter-bank hole
	latch_warn(p, "openpic: access into an unmapped hole");
	return 0xFFFFFFFFu;
}

void OpenPICWrite(void *opaque, uint32_t addr, unsigned size, uint64_t value)
{
	OpenPICDevice *p = (OpenPICDevice *)opaque;
	uint32_t off = addr - p->base;
	uint32_t val = (uint32_t)value;

	p->writes++;
	if (size != 4 || off >= OPENPIC_REGION_SPAN) {
		p->unknown_accesses++;
		latch_warn(p, "openpic: non-32-bit or out-of-span access");
		return;
	}
	if (off < GLB_END) {
		glb_write(p, off, val);
		return;
	}
	if (off < TMR_END) {                      // timer bank: absent device
		p->timer_touches++;
		latch_warn(p, "openpic: timer-bank register touched (absent device)");
		return;
	}
	if (off >= SRC_START && off < SRC_END) {
		src_write(p, off, val);
		return;
	}
	if (off >= CPU_START) {
		uint32_t idx = (off & 0x1F000u) >> 12;
		if (idx != 0) {
			p->unknown_accesses++;
			latch_warn(p, "openpic: non-CPU0 per-CPU bank access");
			return;
		}
		if (off & 0xFu) {
			p->unknown_accesses++;
			latch_warn(p, "openpic: unaligned CPU-bank access");
			return;
		}
		cpu_write(p, off & 0xFF0u, val);
		return;
	}

	p->unknown_accesses++;                    // inter-bank hole
	latch_warn(p, "openpic: access into an unmapped hole");
}

// ---------------------------------------------------------------------------
// Formatters (safe threads only — never bus paths)

size_t OpenPICFormatStats(const OpenPICDevice *p, char *buf, size_t buflen)
{
	uint64_t raises_total = 0, iacks_src = 0, eois_total = 0;
	for (int i = 0; i < OPENPIC_NUM_SRC; i++) {
		raises_total += p->raises[i];
		iacks_src += p->iacks[i];
		eois_total += p->eois[i];
	}
	int n = snprintf(buf, buflen,
	    "reads=%llu writes=%llu raises=%llu lowers=%llu "
	    "iacks=%llu/%llu spurious=%llu bad=%llu eois=%llu eoi_empty=%llu "
	    "out=%u out_raises=%llu out_lowers=%llu gcr_resets=%llu "
	    "bad_inputs=%llu tmr=%llu ipi=%llu pir_w=%llu unknown=%llu "
	    "lp[ctpr_gated=%llu svc_masked=%llu out_set=%llu idr_notarget=%llu]",
	    (unsigned long long)p->reads, (unsigned long long)p->writes,
	    (unsigned long long)raises_total, (unsigned long long)p->lowers,
	    (unsigned long long)iacks_src, (unsigned long long)p->iacks_total,
	    (unsigned long long)p->iacks_spurious, (unsigned long long)p->iacks_bad,
	    (unsigned long long)eois_total, (unsigned long long)p->eois_empty,
	    (unsigned)p->out_asserted,
	    (unsigned long long)p->out_raises, (unsigned long long)p->out_lowers,
	    (unsigned long long)p->gcr_resets, (unsigned long long)p->bad_inputs,
	    (unsigned long long)p->timer_touches, (unsigned long long)p->ipi_touches,
	    (unsigned long long)p->pir_writes, (unsigned long long)p->unknown_accesses,
	    (unsigned long long)p->lp_ctpr_gated, (unsigned long long)p->lp_svc_masked,
	    (unsigned long long)p->lp_out_set, (unsigned long long)p->lp_idr_notarget);
	return (n < 0) ? 0 : (size_t)n;
}

/* #284: per-source state at exit.  The aggregate line above collapses 64 sources
 * into one raises= total, which cannot answer the only question that matters when
 * raises climb but the output line never asserts: WHICH source raised, and was it
 * deliverable at the time?  A masked source (IVPR_MASK) is dropped in update_irq
 * BEFORE local_pipe runs, so it increments no lp[] counter -- it vanishes without
 * a trace.  Printing ivpr/idr/pending/level per source makes that drop visible
 * instead of inferable.  Diagnostic only: no register or delivery state is read
 * back into the model. */
size_t OpenPICFormatSources(const OpenPICDevice *p, char *buf, size_t buflen)
{
	int n = snprintf(buf, buflen, "ctpr=%u raised=0x%llx servicing=0x%llx",
	                 (unsigned)p->ctpr,
	                 (unsigned long long)p->raised_bits,
	                 (unsigned long long)p->servicing_bits);
	if (n < 0)
		return 0;
	size_t pos = (size_t)n;

	for (int i = 0; i < OPENPIC_NUM_SRC && pos < buflen; i++) {
		if (!p->raises[i] && !p->iacks[i] && !p->eois[i])
			continue;             // never touched: nothing to say about it
		n = snprintf(buf + pos, buflen - pos,
		    "\n[PIC]   src=0x%02x raises=%llu iacks=%llu eois=%llu "
		    "ivpr=0x%08x%s prio=%u idr=%u pending=%u sense=%s",
		    i,
		    (unsigned long long)p->raises[i],
		    (unsigned long long)p->iacks[i],
		    (unsigned long long)p->eois[i],
		    (unsigned)p->ivpr[i],
		    (p->ivpr[i] & OPENPIC_IVPR_MASK) ? "(MASKED)" : "(enabled)",
		    (unsigned)IVPR_PRIO(p->ivpr[i]),
		    (unsigned)p->idr[i],
		    (unsigned)p->pending[i],
		    p->level[i] ? "level" : "edge");
		if (n < 0)
			break;
		/* snprintf returns the WOULD-HAVE-WRITTEN length: advancing pos by it
		 * unclamped would push pos past buflen and make the next (buflen - pos)
		 * underflow. Clamp, and say so rather than truncating silently. */
		if ((size_t)n >= buflen - pos) {
			pos = buflen - 1;
			snprintf(buf + (pos > 16 ? pos - 16 : 0), 17, " ...TRUNCATED");
			break;
		}
		pos += (size_t)n;
	}
	if (g_ext_eoi_audit && pos < buflen) {
		n = snprintf(buf + pos, buflen - pos,
		    "\n[PIC-EOI-CHAIN] display_iacks=%llu last_iack_slot4=%llu "
		    "display_eois=%llu last_eoi_slot4=%llu final_slot4=%llu",
		    (unsigned long long)g_display_audit_iacks,
		    (unsigned long long)g_display_last_iack_slot4,
		    (unsigned long long)g_display_audit_eois,
		    (unsigned long long)g_display_last_eoi_slot4,
		    (unsigned long long)ns_ext_slot4_audit_count());
		if (n > 0)
			pos += ((size_t)n < buflen - pos) ? (size_t)n : buflen - pos - 1;
	}
	return pos;
}

// --- Wave-2 W2-3: registered-diag-instance formatters (header contract) ----

static OpenPICDevice *g_diag_pic;   // prod bring-up registers it (gated on NS_NW_PIC)

void OpenPICRegisterDiagInstance(OpenPICDevice *p)
{
	g_diag_pic = p;
}

size_t OpenPICFormatStatsRegistered(char *buf, size_t buflen)
{
	return g_diag_pic ? OpenPICFormatStats(g_diag_pic, buf, buflen) : 0;
}

size_t OpenPICFormatFirstIACKsRegistered(char *buf, size_t buflen)
{
	return g_diag_pic ? OpenPICFormatFirstIACKs(g_diag_pic, buf, buflen) : 0;
}

bool OpenPICSourceRetiredRegistered(unsigned source)
{
	const OpenPICDevice *p = g_diag_pic;
	return p && source < OPENPIC_NUM_SRC && p->iacks[source] != 0 &&
	       p->eois[source] == p->iacks[source] &&
	       !(p->servicing_bits & (1ull << source));
}

bool OpenPICSourceCountsRegistered(unsigned source, uint64_t *raises,
                                   uint64_t *iacks, uint64_t *eois)
{
	const OpenPICDevice *p = g_diag_pic;
	if (!p || source >= OPENPIC_NUM_SRC)
		return false;
	*raises = p->raises[source];
	*iacks = p->iacks[source];
	*eois = p->eois[source];
	return true;
}

size_t OpenPICFormatBriefRegistered(char *buf, size_t buflen)
{
	const OpenPICDevice *p = g_diag_pic;
	if (!p)
		return 0;
	uint64_t raises_total = 0, iacks_src = 0;
	for (int i = 0; i < OPENPIC_NUM_SRC; i++) {
		raises_total += p->raises[i];
		iacks_src += p->iacks[i];
	}
	int n = snprintf(buf, buflen, " pic=out:%u/r:%llu/i:%llu",
	                 (unsigned)p->out_asserted,
	                 (unsigned long long)raises_total,
	                 (unsigned long long)iacks_src);
	return (n < 0) ? 0 : (size_t)n;
}

size_t OpenPICFormatFirstIACKs(const OpenPICDevice *p, char *buf, size_t buflen)
{
	size_t pos = 0;
	for (int i = 0; i < OPENPIC_NUM_SRC && pos + 1 < buflen; i++) {
		if (!(p->first_iack_seen & (1ull << i)))
			continue;
		int n = snprintf(buf + pos, buflen - pos, "%ssrc=0x%02x vec=0x%02x",
		                 pos ? " " : "", i, p->first_iack_vec[i]);
		if (n < 0)
			break;
		pos += (size_t)n;
		if (pos >= buflen)
			pos = buflen - 1;
	}
	return pos;
}

static const uint32_t kOpenPicStateTag = 0x4349504Fu; /* "OPIC" */
static const uint16_t kOpenPicStateVersion = 1u;

bool OpenPICDevice::SaveState(DeviceStateWriter &w) const
{
	if (!w.BeginBlock(kOpenPicStateTag, kOpenPicStateVersion))
		return false;
	if (!w.WriteU32(this->base) ||
	    !w.WriteU32(this->gcr) ||
	    !w.WriteU32(this->spve))
		return false;
	for (int i = 0; i < OPENPIC_NUM_SRC; ++i) {
		if (!w.WriteU32(this->ivpr[i]) ||
		    !w.WriteU32(this->idr[i]) ||
		    !w.WriteU8(this->pending[i]) ||
		    !w.WriteU8(this->level[i]))
			return false;
	}
	if (!w.WriteI32(this->ctpr) ||
	    !w.WriteU64(this->raised_bits) ||
	    !w.WriteU64(this->servicing_bits) ||
	    !w.WriteU8(this->out_asserted) ||
	    !w.WriteU64(this->reads) ||
	    !w.WriteU64(this->writes) ||
	    !w.WriteU64(this->lowers) ||
	    !w.WriteU64(this->iacks_total) ||
	    !w.WriteU64(this->iacks_spurious) ||
	    !w.WriteU64(this->iacks_bad) ||
	    !w.WriteU64(this->eois_empty) ||
	    !w.WriteU64(this->out_raises) ||
	    !w.WriteU64(this->out_lowers) ||
	    !w.WriteU64(this->lp_ctpr_gated) ||
	    !w.WriteU64(this->lp_svc_masked) ||
	    !w.WriteU64(this->lp_out_set) ||
	    !w.WriteU64(this->lp_idr_notarget) ||
	    !w.WriteU64(this->gcr_resets) ||
	    !w.WriteU64(this->bad_inputs) ||
	    !w.WriteU64(this->timer_touches) ||
	    !w.WriteU64(this->ipi_touches) ||
	    !w.WriteU64(this->pir_writes) ||
	    !w.WriteU64(this->unknown_accesses) ||
	    !w.WriteU64(this->first_iack_seen) ||
	    !w.WriteBytes(this->first_iack_vec, sizeof(this->first_iack_vec)) ||
	    !w.WriteU8(this->warned))
		return false;
	for (int i = 0; i < OPENPIC_NUM_SRC; ++i) {
		if (!w.WriteU64(this->raises[i]) ||
		    !w.WriteU64(this->iacks[i]) ||
		    !w.WriteU64(this->eois[i]))
			return false;
	}
	return w.EndBlock();
}

bool OpenPICDevice::LoadState(DeviceStateReader &r)
{
	DeviceStateReader sub;
	if (!r.ReadBlock(kOpenPicStateTag, kOpenPicStateVersion, &sub))
		return false;

	OpenPICDevice tmp;
	memset(&tmp, 0, sizeof(tmp));
	if (!sub.ReadU32(&tmp.base) ||
	    !sub.ReadU32(&tmp.gcr) ||
	    !sub.ReadU32(&tmp.spve))
		return false;
	for (int i = 0; i < OPENPIC_NUM_SRC; ++i) {
		if (!sub.ReadU32(&tmp.ivpr[i]) ||
		    !sub.ReadU32(&tmp.idr[i]) ||
		    !sub.ReadU8(&tmp.pending[i]) ||
		    !sub.ReadU8(&tmp.level[i]))
			return false;
		if (tmp.pending[i] > 1u || tmp.level[i] > 1u)
			return false;
	}
	if (!sub.ReadI32(&tmp.ctpr) ||
	    !sub.ReadU64(&tmp.raised_bits) ||
	    !sub.ReadU64(&tmp.servicing_bits) ||
	    !sub.ReadU8(&tmp.out_asserted) ||
	    !sub.ReadU64(&tmp.reads) ||
	    !sub.ReadU64(&tmp.writes) ||
	    !sub.ReadU64(&tmp.lowers) ||
	    !sub.ReadU64(&tmp.iacks_total) ||
	    !sub.ReadU64(&tmp.iacks_spurious) ||
	    !sub.ReadU64(&tmp.iacks_bad) ||
	    !sub.ReadU64(&tmp.eois_empty) ||
	    !sub.ReadU64(&tmp.out_raises) ||
	    !sub.ReadU64(&tmp.out_lowers) ||
	    !sub.ReadU64(&tmp.lp_ctpr_gated) ||
	    !sub.ReadU64(&tmp.lp_svc_masked) ||
	    !sub.ReadU64(&tmp.lp_out_set) ||
	    !sub.ReadU64(&tmp.lp_idr_notarget) ||
	    !sub.ReadU64(&tmp.gcr_resets) ||
	    !sub.ReadU64(&tmp.bad_inputs) ||
	    !sub.ReadU64(&tmp.timer_touches) ||
	    !sub.ReadU64(&tmp.ipi_touches) ||
	    !sub.ReadU64(&tmp.pir_writes) ||
	    !sub.ReadU64(&tmp.unknown_accesses) ||
	    !sub.ReadU64(&tmp.first_iack_seen) ||
	    !sub.ReadBytes(tmp.first_iack_vec, sizeof(tmp.first_iack_vec)) ||
	    !sub.ReadU8(&tmp.warned))
		return false;
	for (int i = 0; i < OPENPIC_NUM_SRC; ++i) {
		if (!sub.ReadU64(&tmp.raises[i]) ||
		    !sub.ReadU64(&tmp.iacks[i]) ||
		    !sub.ReadU64(&tmp.eois[i]))
			return false;
	}
	if (!sub.ExpectEOF())
		return false;

	if (tmp.ctpr < 0 || tmp.ctpr > 15 || tmp.out_asserted > 1u)
		return false;

	const uint8_t prev_out_asserted = this->out_asserted;
	tmp.out_fn = this->out_fn;
	tmp.out_opaque = this->out_opaque;
	tmp.warn_what = NULL;
	*this = tmp;

	/* Synchronize downstream CPU INT wire to restored level without mutating
	 * transition telemetry counters (preserving save->restore->save identity). */
	if (this->out_fn && prev_out_asserted != this->out_asserted)
		this->out_fn(this->out_opaque, this->out_asserted != 0);
	return true;
}
