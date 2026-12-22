/*
 *  dev_cuda.cpp - Cuda (Apple MCU) protocol state machine + command dispatcher
 *  (Machine Layer M3b Wave 1, Task 1).  Pure module behind the VIA's SR/ORB
 *  surface — see dev_cuda.h for the full seam contract and design notes.
 *
 *  PROVENANCE: the handshake engine and command framing are adapted from QEMU (MIT,
 *  Fabrice Bellard and Jocelyn Mayer; notice in the top-level COPYRIGHT file).
 *  DingusPPC (GPL-3.0) was a behavioural reference only.  What each one informed:
 *    - QEMU hw/misc/macio/cuda.c @ de5d8bfd6105d3dd3ae668df9762df244a6d1506:
 *      the handshake engine below follows cuda_update() — edge-triggered byte
 *      capture/load on TACK/TIP transitions while TIP is asserted, the
 *      TIP-negated sync branch (TREQ mirrors TACK), packet commit + inline
 *      processing at the TIP-negate edge, command table + packet/error framing.
 *    - DingusPPC devices/common/viacuda.cpp @ 92bb6d10549529f9f4031a85c2bc136149535bdc:
 *      PRAM/MCU_MEM command semantics (window 0x100..0x1FF, FW-ROM blob),
 *      GET_AUTOPOLL_RATE / GET_DEVICE_BITMAP, error codes 1-4, and the
 *      end-of-transaction discard of a partially-read response.
 *
 *  §2g: every function here is reachable from the Mach exception-handler
 *  thread under the bus region lock — no stdio (snprintf-into-buffer only in
 *  CudaFormatStats, never on seam paths), no malloc, no locks.  Warnings are
 *  latched (CudaTakePendingWarning) for emission by safe threads, same pattern
 *  as the VIA's cuda_touch loud stub.
 *
 *  All handshake bits active-LOW: TREQ=ORB.3 (Cuda->host), TACK=ORB.4,
 *  TIP=ORB.5 (host outputs; DDRB=0x30).  "Asserted" = electrical low = bit 0.
 */

#include "dev_cuda.h"
#include "device_state_codec.h"
#include <stdio.h>    // snprintf only (CudaFormatStats; no FILE* I/O)
#include <string.h>
#include <time.h>
#include <stdlib.h>   // getenv (NS_CUDA_SR_LAT)

static void cuda_srlat_note_latch(void);   // NS_CUDA_SR_LAT, defined below

#define HSK  ((uint8_t)(CUDA_TACK | CUDA_TIP))   // host-driven handshake bits
#define ACR_SR_OUT 0x10                          // ACR bit 4: shift OUT (host->Cuda)
#define IFR_SR_BIT 0x04                          // VIA IFR bit 2 (shift-register int)

static uint8_t take_pending(CudaDevice *c);      // fwd (defined below w/ CudaSettle)
static void process_packet(CudaDevice *c);       // fwd (defined below; used by the
                                                 // s381 shift-register commit path)

void CudaReset(CudaDevice *c, uint32_t (*now_mac)(void *), void *now_opaque)
{
	memset(c, 0, sizeof(*c));
	c->last_b = HSK;            // idle: TACK+TIP negated (boot writes 0x38 first)
	c->autopoll_rate = 11;      // ms; DingusPPC viacuda.h default
	c->device_list = 0xffff;    // QEMU ADB bus reset default: poll every address
	c->now_mac = now_mac;
	c->now_opaque = now_opaque;
}

void CudaBindADB(CudaDevice *c, CudaADBHandler fn, void *opaque)
{
	c->adb_fn = fn;
	c->adb_opaque = opaque;
}

void CudaBindSystemControl(CudaDevice *c, CudaSystemControlHandler fn, void *opaque)
{
	c->system_control_fn = fn;
	c->system_control_opaque = opaque;
}

void CudaSyncADBFromHLE(CudaDevice *c, int enabled, uint16_t device_list)
{
	c->autopoll_on = enabled ? 1 : 0;
	c->device_list = enabled ? device_list : 0xffff;
	c->autopoll_index = 0;
	c->hle_adb_syncs++;
}

void CudaBindTimerDelivery(CudaDevice *c, CudaScheduleFn schedule, void *sched_opaque,
                           CudaLatchFn latch, void *via_opaque)
{
	c->sr_schedule = schedule;
	c->sr_sched_opaque = sched_opaque;
	c->sr_latch = latch;
	c->sr_via_opaque = via_opaque;
}

void CudaSetTimerDeliveryPassive(CudaDevice *c, int passive)
{
	c->sr_timer_passive = passive ? 1 : 0;
}

void CudaBindIERReady(CudaDevice *c, CudaIERReadyFn ready)
{
	c->sr_ier_ready = ready;
}
void CudaBindVIAState(CudaDevice *c, CudaVIAStateFn fn)
{
	if (!c) return;
	c->sr_via_state = fn;
}


// S4 timer-delivery callback (DingusPPC schedule_sr_int fire site, viacuda.cpp
// @ b2660e29201730efc2179a43ec6a0a5fb22ad120. Live NewWorld validation now
// covers scheduled solicited traffic through authentic Cuda POWERDOWN.
// Runs when the one-shot armed by arm_sr_int() expires (prod: under the VIA region
// lock via the scheduling adapter).  Consume-once via take_pending: if the raise
// hasn't already been delivered/cleared, set IFR.SR on the VIA — independent of any
// guest IFR read.  This is the M14 wall fix: the NK waits for an interrupt-driven SR
// int, never polling IFR, so lazy CudaSettle never fired (M14-FINDINGS §3/§4b).
static void cuda_sr_timer_fire(void *opaque)
{
	CudaDevice *c = (CudaDevice *)opaque;
	if (!c->sr_int_pending)
		return;   // already delivered/cleared (consume-once, or lazy CudaSettle won the race)
	// M14 Smoke H reschedule-until-IER.SR: if the guest has not yet enabled the SR
	// interrupt in IER, delivering IFR.SR now would be cleared by its follow-up SR
	// read (int lost — the ROM 0x9584 sync ordering).  Defer by rescheduling another
	// one-shot; the pending latch survives.  NULL ready-fn => always deliver.
	if (c->sr_ier_ready && !c->sr_ier_ready(c->sr_via_opaque)) {
		c->sr_timer_reschedules++;
		if (c->sr_schedule)
			c->sr_schedule(c->sr_sched_opaque, CUDA_SR_DELAY_NS, cuda_sr_timer_fire, c);
		return;
	}
	c->sr_int_pending = 0;   // consume-once
	c->sr_timer_fires++;
	if (c->sr_latch) {
		cuda_srlat_note_latch();
		c->sr_latch(c->sr_via_opaque, IFR_SR_BIT);
	}
}

// Latch the SR-int-pending raise AND (if the timer seam is bound) arm a one-shot
// to deliver IFR.SR ~CUDA_SR_DELAY_NS later (DingusPPC assert_sr_int + schedule_sr_int).
// Unbound (default/lazy-only): only the latch is set — delivery stays deferred to
// CudaSettle on the guest's IFR read (byte-identical to the pre-S4 model).
static inline void arm_sr_int(CudaDevice *c)
{
	c->sr_int_pending = 1;
	if (c->sr_schedule &&
	    (!c->sr_timer_passive || c->sr_xfer_state == CUDA_SR_RX)) {
		c->sr_timer_arms++;
		c->sr_schedule(c->sr_sched_opaque, CUDA_SR_DELAY_NS, cuda_sr_timer_fire, c);
	}
}

// Model the 6522 shift-register-OUT completion (contract in the header).  The VIA
// calls this when the guest writes SR with ACR.4 (shift-out) set: on real hardware
// the byte shifts out over ~8 clocks and IFR.SR latches on completion.  The ROM send
// routine at 0x50009c50 writes SR then busy-polls IFR.2 (0x50009c9c) with the ORB
// handshake bits at idle — so CudaORBWritten produces no edge and never arms; without
// this the poll spins forever (M14 wall re-measured at s379).  Gated: no-op unless the
// timer seam is bound (NS_CUDA_SR_TIMER), so gate-off is byte-identical.
void CudaSRShiftOutStarted(CudaDevice *c)
{
	if (!c->sr_schedule || c->sr_timer_passive)
		return;
	c->sr_shift_arms++;
	// s381 shift-register transport: this is a command byte being shifted OUT to
	// Cuda.  On the transition into TX (new command) reset the packet buffers and
	// take the bus (TREQ negated — the host owns it while transmitting).  Then
	// capture the byte just written to SR (the VIA set c->sr before calling us).
	c->sr_transport_engaged = 1;   // select bound SR-TX / edge-RX phases
	if (c->sr_xfer_state != CUDA_SR_TX) {
		c->sr_xfer_state = CUDA_SR_TX;
		c->in_count = 0;
		c->out_size = c->out_pos = 0;
		c->sr_rx_latched = 0;
		c->treq_asserted = 0;
		// #2565 witness (observation only): a command send ends any open RX tail
		// and discards whatever packet was queued, so neither can be stolen later.
		if (c->rx_tail_open) {
			c->rx_tail_open = 0;
			c->rx_tail_closed_by_tx++;
		}
		c->rx_tail_posted = 0;
		c->rx_attn_deferred = 0;   // #2959: the queued packet was just discarded
	}
	if (c->in_count < CUDA_IN_BUF_SIZE) {
		c->in_buf[c->in_count++] = c->sr;
		c->bytes_in++;
		c->sr_captures++;
	} else {
		c->in_overflows++;
	}
	arm_sr_int(c);   // sets sr_int_pending + arms the delivery one-shot (IFR.2)
}

// s381: ACR shift-direction write.  Clearing ACR.4 (shift-out -> shift-in) while
// in TX is the driver's SEND->RECEIVE turnaround: commit the captured command,
// run it synchronously (process_packet queues the response + asserts TREQ), and
// arm IFR.2 so the first response byte is ready to shift in.  Gate-off (unbound
// timer seam) => no-op, byte-identical.
void CudaACRWritten(CudaDevice *c, uint8_t acr)
{
	if (!c->sr_schedule || c->sr_timer_passive)
		return;
	if (c->sr_xfer_state == CUDA_SR_TX && !(acr & ACR_SR_OUT)) {
		if (c->in_count > 0) {
			process_packet(c);        // out_buf/out_size + treq_asserted = 1
			c->in_count = 0;
			c->sr_commits++;
		}
		c->out_pos = 0;
		c->sr_rx_latched = 0;
		c->sr_xfer_state = CUDA_SR_RX;
		arm_sr_int(c);                // receive attention; SR still holds old byte
	}
}

// Warning latch (loud-stub rule; emission on safe threads only).  Latch-if-
// empty: one pending warning at a time; taking it re-arms the latch (slightly
// richer than the VIA's once-per-lifetime cuda_touch — same §2g properties).
static void warn_latch(CudaDevice *c, const char *what)
{
	if (!c->warn_what) {
		c->warned = 1;
		c->warn_what = what;    // static string; pending until taken
	}
}

const char *CudaTakePendingWarning(CudaDevice *c)
{
	const char *w = c->warn_what;
	c->warn_what = 0;
	return w;
}

// Consume-once raise latch (header contract: delivered ONLY via CudaSettle on
// the IFR-read surface — CV-10 deferred-delivery model).
static uint8_t take_pending(CudaDevice *c)
{
	if (c->sr_int_pending) {
		c->sr_int_pending = 0;
		return CUDA_SEAM_RAISE_SR_INT;
	}
	return CUDA_SEAM_NONE;
}

uint8_t CudaSettle(CudaDevice *c)
{
	// CV-10 deferred delivery: this is the ONLY raise-delivery point, called
	// from the VIA's R_IFR read path (the guest's IFR.2 poll loops).  It is
	// the lazy-model analogue of QEMU's cuda_delay_set_sr_int (sr_delay_ns =
	// 20us): on hardware the post-edge SR int arrives AFTER the host's
	// follow-up SR read, so it must not be delivered (and then cleared) before
	// the guest starts polling IFR.  ROM 9.0.1 startup sync 0x9584 depends on
	// this ordering (root cause of the M3b Wave-1 acceptance park at 0x9754).
	return take_pending(c);
}

uint8_t CudaSRWritten(CudaDevice *c, uint8_t value)
{
	c->sr = value;
	c->sr_writes++;
	// M4 (rev: CV-10): SR access clears the LATCHED IFR.2 only.  An undelivered
	// pending raise survives — QEMU's sr_delay timer is not cancelled by SR
	// accesses either.
	return CUDA_SEAM_CLEAR_SR_INT;
}


/* ---- NS_CUDA_SR_LAT: SR byte-transfer latency instrument (default-OFF) ----
 * Diagnostic only; no timing, policy or delivery behaviour is changed.
 *
 * Measured 2026-07-27: a NewWorld mouse packet costs ~6 guest SR interrupt
 * services at ~7.5ms per byte, capping mouse delivery at ~24 packets/s and so
 * at ~1518 motion units/s -- 55% of a fast host sweep never arrives. Real Cuda
 * shifts a byte in tens of microseconds.
 *
 * This splits that 7.5ms into its two candidate halves:
 *   latch_to_read -- IFR.SR asserted (sr_latch) until the guest reads SR.
 *                    Large => interrupt-delivery round-trip per byte.
 *   read_to_latch -- guest SR read until the next SR assert.
 *                    Large => our own re-arm/scheduling, not the guest.
 * Whichever dominates names the fix; they imply different ones. */
static int      cuda_srlat_state = -1;
static uint64_t cuda_srlat_last_latch_us = 0;
static uint64_t cuda_srlat_last_read_us = 0;
static uint64_t cuda_srlat_l2r_n = 0, cuda_srlat_l2r_sum = 0, cuda_srlat_l2r_max = 0;
static uint64_t cuda_srlat_r2l_n = 0, cuda_srlat_r2l_sum = 0, cuda_srlat_r2l_max = 0;
static uint64_t cuda_srlat_hist_l2r[8], cuda_srlat_hist_r2l[8];
/* Upper edges in microseconds. */
static const uint64_t cuda_srlat_edges[] = { 50, 200, 500, 1000, 2000, 5000, 10000 };

static uint64_t cuda_srlat_now_us(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)(ts.tv_nsec / 1000);
}

static void cuda_srlat_dump(void)
{
	if (cuda_srlat_state != 1)
		return;
	if (cuda_srlat_l2r_n)
		fprintf(stderr, "[CUDA-SRLAT] latch_to_read n=%llu mean=%.3fms max=%.3fms  "
		        "hist(us) <50:%llu <200:%llu <500:%llu <1k:%llu <2k:%llu <5k:%llu <10k:%llu >=10k:%llu\n",
		        (unsigned long long)cuda_srlat_l2r_n,
		        (double)cuda_srlat_l2r_sum / (double)cuda_srlat_l2r_n / 1000.0,
		        (double)cuda_srlat_l2r_max / 1000.0,
		        (unsigned long long)cuda_srlat_hist_l2r[0], (unsigned long long)cuda_srlat_hist_l2r[1],
		        (unsigned long long)cuda_srlat_hist_l2r[2], (unsigned long long)cuda_srlat_hist_l2r[3],
		        (unsigned long long)cuda_srlat_hist_l2r[4], (unsigned long long)cuda_srlat_hist_l2r[5],
		        (unsigned long long)cuda_srlat_hist_l2r[6], (unsigned long long)cuda_srlat_hist_l2r[7]);
	if (cuda_srlat_r2l_n)
		fprintf(stderr, "[CUDA-SRLAT] read_to_latch n=%llu mean=%.3fms max=%.3fms  "
		        "hist(us) <50:%llu <200:%llu <500:%llu <1k:%llu <2k:%llu <5k:%llu <10k:%llu >=10k:%llu\n",
		        (unsigned long long)cuda_srlat_r2l_n,
		        (double)cuda_srlat_r2l_sum / (double)cuda_srlat_r2l_n / 1000.0,
		        (double)cuda_srlat_r2l_max / 1000.0,
		        (unsigned long long)cuda_srlat_hist_r2l[0], (unsigned long long)cuda_srlat_hist_r2l[1],
		        (unsigned long long)cuda_srlat_hist_r2l[2], (unsigned long long)cuda_srlat_hist_r2l[3],
		        (unsigned long long)cuda_srlat_hist_r2l[4], (unsigned long long)cuda_srlat_hist_r2l[5],
		        (unsigned long long)cuda_srlat_hist_r2l[6], (unsigned long long)cuda_srlat_hist_r2l[7]);
}

static inline bool cuda_srlat_on(void)
{
	if (cuda_srlat_state < 0) {
		const char *e = getenv("NS_CUDA_SR_LAT");
		cuda_srlat_state = (e && e[0] && e[0] != '0') ? 1 : 0;
		if (cuda_srlat_state) {
			memset(cuda_srlat_hist_l2r, 0, sizeof(cuda_srlat_hist_l2r));
			memset(cuda_srlat_hist_r2l, 0, sizeof(cuda_srlat_hist_r2l));
			atexit(cuda_srlat_dump);
			fprintf(stderr, "[CUDA-SRLAT] SR byte-latency instrument ENABLED "
			        "(diagnostic only; no behaviour change)\n");
		}
	}
	return cuda_srlat_state == 1;
}

static void cuda_srlat_bucket(uint64_t us, uint64_t *hist)
{
	int b = 7;
	for (int i = 0; i < 7; i++)
		if (us < cuda_srlat_edges[i]) { b = i; break; }
	hist[b]++;
}

static void cuda_srlat_note_latch(void)
{
	if (!cuda_srlat_on())
		return;
	uint64_t now = cuda_srlat_now_us();
	if (cuda_srlat_last_read_us) {
		uint64_t d = now - cuda_srlat_last_read_us;
		cuda_srlat_r2l_n++; cuda_srlat_r2l_sum += d;
		if (d > cuda_srlat_r2l_max) cuda_srlat_r2l_max = d;
		cuda_srlat_bucket(d, cuda_srlat_hist_r2l);
		cuda_srlat_last_read_us = 0;
	}
	cuda_srlat_last_latch_us = now;
}

static void cuda_srlat_note_read(void)
{
	if (!cuda_srlat_on())
		return;
	uint64_t now = cuda_srlat_now_us();
	if (cuda_srlat_last_latch_us) {
		uint64_t d = now - cuda_srlat_last_latch_us;
		cuda_srlat_l2r_n++; cuda_srlat_l2r_sum += d;
		if (d > cuda_srlat_l2r_max) cuda_srlat_l2r_max = d;
		cuda_srlat_bucket(d, cuda_srlat_hist_l2r);
		cuda_srlat_last_latch_us = 0;
	}
	cuda_srlat_last_read_us = now;
}
/* ---- end NS_CUDA_SR_LAT ------------------------------------------------- */

uint8_t CudaSRRead(CudaDevice *c, uint8_t *value)
{
	c->sr_reads++;
	cuda_srlat_note_read();
	// Active reads acknowledge the SR latch loaded by an ORB receive edge.
	// Passive Classic/HLE reads retain their existing queue-pop contract below.
	// An idle tail read acknowledges completion without consuming a new frame.

	if (!c->sr_schedule)
		c->sr_reads_nosched++;
	else if (c->sr_xfer_state != CUDA_SR_RX)
		c->sr_reads_notrx++;
	// #2565 witness (observation only; see the CudaDevice field comment). An SR
	// read that finds no receive in progress is the ROM's post-transaction read
	// (0x500092c6 on v02.28, not verified per read): the tail closes normally.
	if (c->rx_tail_open && (c->sr_xfer_state != CUDA_SR_RX ||
	    (c->sr_schedule && !c->sr_timer_passive && !c->sr_rx_latched))) {
		c->rx_tail_open = 0;
		c->rx_tail_closed_by_read++;
		// #2959: this read acknowledged the previous completion; the packet
		// posted inside the tail is announced now, as its own completion (WHY at
		// the post site in CudaAutopollTickGated). arm_sr_int, not a direct latch:
		// the raise must land after this read's CLEAR, like any shift completion.
		if (c->rx_attn_deferred) {
			c->rx_attn_deferred = 0;
			c->rx_attn_raised_at_read++;
			arm_sr_int(c);
		}
	}
	// Active RX follows QEMU cuda_update @ b574eaf640f0: the ORB edge
	// loads SR; a read only acknowledges that latch. The v02.28 ROM reads
	// SR twice before its first TIP fall (91fc discarded, 920a counted).
	// Popping here steals type0 and loses the counted pre-wire header slot.
	// Passive Classic/HLE delivery deliberately retains its read-driven seam.
	if (c->sr_schedule && !c->sr_timer_passive) {
		if (c->sr_rx_latched) {
			c->sr_reads_served++;
			c->sr_rx_latched = 0;
		}
		*value = c->sr;
		return CUDA_SEAM_CLEAR_SR_INT;
	}
	if (c->sr_schedule && c->sr_xfer_state == CUDA_SR_RX) {
		if (c->out_pos < c->out_size) {
			// #2565 witness: byte 0 of a packet posted inside the previous packet's
			// tail, served while that tail read is still outstanding. On the ROM
			// path this read is the tail read itself, so the ISR later sees the
			// packet one byte short (L2). Counted, never altered.
			if (c->out_pos == 0 && c->rx_tail_posted && c->rx_tail_open) {
				if (c->rx_byte0_stolen < 8)
					c->rx_byte0_stolen_first_pkt[c->rx_byte0_stolen] = c->autopoll_pkts;
				c->rx_byte0_stolen++;
				c->rx_tail_open = 0;
			}
			if (c->out_pos == 0)
				c->rx_tail_posted = 0;
			c->sr_reads_served++;
			*value = c->sr = c->out_buf[c->out_pos++];
			c->bytes_out++;
			c->sr_rx_bytes++;
			if (c->out_pos < c->out_size) {
				c->treq_asserted = 1;     // more bytes coming
			} else {
				c->treq_asserted = 0;     // last byte -> host ends the receive
			}
			// The shift that supplied this byte completes even when it was the
			// last byte.  Arm before leaving RX so the passive autopoll binding
			// observes the same final hardware completion.
			arm_sr_int(c);
			if (c->out_pos >= c->out_size) {
				c->sr_xfer_state = CUDA_SR_IDLE;
				// #2565 witness: the transport is idle for autopoll from here,
				// but the ROM has not finished this transaction yet.
				c->rx_tail_open = 1;
				c->rx_tail_opens++;
			}
		} else {
			c->sr_reads_overread++;
			// Over-read past the response (driver expected more than we queued):
			// hand back stale sr and end the receive so TREQ can't wedge the next
			// send-acquire (0x50009c28 spins while ORB.TREQ stays asserted).
			*value = c->sr;
			c->treq_asserted = 0;
			c->sr_xfer_state = CUDA_SR_IDLE;
		}
		return CUDA_SEAM_CLEAR_SR_INT;
	}
	*value = c->sr;
	return CUDA_SEAM_CLEAR_SR_INT;   // latched IFR.2 only; pending survives (CV-10)
}

uint8_t CudaDeriveORB(const CudaDevice *c, uint8_t stored_orb)
{
	// C1: bit 3 (TREQ) is recomputed from Cuda state on EVERY read; the host's
	// stored bits (4/5 and the non-Cuda bits) pass through untouched.
	return (uint8_t)((stored_orb & ~CUDA_TREQ) |
	                 (c->treq_asserted ? 0 : CUDA_TREQ));
}

// --- response builders (QEMU obuf framing / DingusPPC response_header) --------

static void resp_begin(CudaDevice *c, uint8_t type, uint8_t status, uint8_t cmd)
{
	c->out_buf[0] = type;
	c->out_buf[1] = status;
	c->out_buf[2] = cmd;
	c->out_size = 3;
	c->out_pos = 0;
}

static void resp_append(CudaDevice *c, const uint8_t *data, int len)
{
	if (len > CUDA_OUT_BUF_SIZE - c->out_size)
		len = CUDA_OUT_BUF_SIZE - c->out_size;   // never overflow (full-length
	                                             // PRAM is the sizing case, fits)
	memcpy(c->out_buf + c->out_size, data, (size_t)len);
	c->out_size += len;
}

static void resp_append_byte(CudaDevice *c, uint8_t b) { resp_append(c, &b, 1); }

// Error packet [ERROR, code, pkt_type, cmd] (QEMU cuda_receive_packet /
// DingusPPC error_response — identical layout).
static void resp_error(CudaDevice *c, uint8_t code, uint8_t type, uint8_t cmd)
{
	c->out_buf[0] = CUDA_PKT_ERROR;
	c->out_buf[1] = code;
	c->out_buf[2] = type;
	c->out_buf[3] = cmd;
	c->out_size = 4;
	c->out_pos = 0;
}

// --- pseudo command dispatcher (QEMU handlers[] + DingusPPC pseudo_command) ---

static uint32_t cuda_now(CudaDevice *c)
{
	return c->now_mac ? c->now_mac(c->now_opaque) : 0;
}

uint32_t CudaCurrentMacTime(CudaDevice *c)
{
	return cuda_now(c) + __atomic_load_n(&c->time_delta, __ATOMIC_RELAXED);
}

// Capture-only I2C probe map (§2g): latch distinct raw addr bytes so the
// stats dump names what the boot asked for over I2C.
static void i2c_latch_addr(CudaDevice *c, uint8_t addr)
{
	for (int i = 0; i < c->i2c_addr_count; i++)
		if (c->i2c_addrs[i] == addr) return;
	if (c->i2c_addr_count < (int)sizeof(c->i2c_addrs))
		c->i2c_addrs[c->i2c_addr_count++] = addr;
}

static void pseudo_command(CudaDevice *c, uint8_t cmd, const uint8_t *a, int n)
{
	switch (cmd) {
	case CUDA_CMD_AUTOPOLL:                      // QEMU cuda_cmd_autopoll
		if (n != 1) goto bad_args;
		c->autopoll_on = (a[0] != 0);
		c->cmd_autopoll++;
		resp_begin(c, CUDA_PKT_PSEUDO, 0, cmd);
		break;
	case CUDA_CMD_SET_AUTO_RATE:                 // QEMU: rate 0 = bad parameter
		if (n != 1 || a[0] == 0) goto bad_args;
		c->autopoll_rate = a[0];
		c->cmd_set_auto_rate++;   // does the GUEST ever program the rate? (#421)
		c->cmd_acked++;
		resp_begin(c, CUDA_PKT_PSEUDO, 0, cmd);
		break;
	case CUDA_CMD_GET_AUTO_RATE:                 // DingusPPC GET_AUTOPOLL_RATE
		if (n != 0) goto bad_args;
		c->cmd_acked++;
		resp_begin(c, CUDA_PKT_PSEUDO, 0, cmd);
		resp_append_byte(c, c->autopoll_rate);
		break;
	case CUDA_CMD_SET_DEVICE_LIST:               // QEMU: 2-byte BE mask
		if (n != 2) goto bad_args;
		c->device_list = (uint16_t)((a[0] << 8) | a[1]);
		c->cmd_acked++;
		resp_begin(c, CUDA_PKT_PSEUDO, 0, cmd);
		break;
	case CUDA_CMD_GET_DEVICE_LIST:               // DingusPPC GET_DEVICE_BITMAP
		if (n != 0) goto bad_args;
		c->cmd_acked++;
		resp_begin(c, CUDA_PKT_PSEUDO, 0, cmd);
		resp_append_byte(c, (uint8_t)(c->device_list >> 8));
		resp_append_byte(c, (uint8_t)c->device_list);
		break;
	case CUDA_CMD_FILE_SERVER_FLAG:
		if (n != 1) goto bad_args;
		c->file_server_flag = (a[0] != 0);
		c->cmd_acked++;
		resp_begin(c, CUDA_PKT_PSEUDO, 0, cmd);
		break;
	case CUDA_CMD_SET_POWER_MESSAGES:
		if (n != 1) goto bad_args;
		c->cmd_acked++;
		resp_begin(c, CUDA_PKT_PSEUDO, 0, cmd);
		break;
	case CUDA_CMD_GET_TIME: {                    // m8: Mac-epoch LOCAL seconds
		if (n != 0) goto bad_args;
		uint32_t t = CudaCurrentMacTime(c);
		c->cmd_get_time++;
		resp_begin(c, CUDA_PKT_PSEUDO, 0, cmd);
		resp_append_byte(c, (uint8_t)(t >> 24));
		resp_append_byte(c, (uint8_t)(t >> 16));
		resp_append_byte(c, (uint8_t)(t >> 8));
		resp_append_byte(c, (uint8_t)t);
		break; }
	case CUDA_CMD_SET_TIME: {                    // QEMU tick_offset model
		if (n != 4) goto bad_args;
		uint32_t t = ((uint32_t)a[0] << 24) | ((uint32_t)a[1] << 16) |
		             ((uint32_t)a[2] << 8) | a[3];
		__atomic_store_n(&c->time_delta, t - cuda_now(c), __ATOMIC_RELAXED);
		c->cmd_set_time++;
		resp_begin(c, CUDA_PKT_PSEUDO, 0, cmd);
		break; }
	case CUDA_CMD_POWERDOWN:                     // acknowledge + optional host notification
		if (n != 0) goto bad_args;
		c->powerdowns_latched++;
		warn_latch(c, "Cuda: POWERDOWN requested");
		resp_begin(c, CUDA_PKT_PSEUDO, 0, cmd);
		if (c->system_control_fn)
			c->system_control_fn(c->system_control_opaque, cmd);
		break;
	case CUDA_CMD_RESET_SYSTEM:                  // acknowledge + optional host notification
		if (n != 0) goto bad_args;
		c->resets_latched++;
		warn_latch(c, "Cuda: RESET_SYSTEM requested");
		resp_begin(c, CUDA_PKT_PSEUDO, 0, cmd);
		if (c->system_control_fn)
			c->system_control_fn(c->system_control_opaque, cmd);
		break;
	case CUDA_CMD_READ_PRAM: {                   // DingusPPC: addr16, <= 0xFF
		if (n != 2) goto bad_args;
		uint16_t addr = (uint16_t)((a[0] << 8) | a[1]);
		if (addr > 0xFF) {
			c->cmd_bad_param++;
			resp_error(c, CUDA_ERR_BAD_PAR, CUDA_PKT_PSEUDO, cmd);
			break;
		}
		c->cmd_pram_read++;
		resp_begin(c, CUDA_PKT_PSEUDO, 0, cmd);
		// m9: well-formed FULL-LENGTH reply (addr..0xFF) — the ROM caches all
		// 256 bytes at init; short replies wedge its read loop.
		resp_append(c, c->pram + addr, CUDA_PRAM_SIZE - addr);
		break; }
	case CUDA_CMD_WRITE_PRAM: {
		if (n < 2) goto bad_args;
		uint16_t addr = (uint16_t)((a[0] << 8) | a[1]);
		if (addr > 0xFF) {
			c->cmd_bad_param++;
			resp_error(c, CUDA_ERR_BAD_PAR, CUDA_PKT_PSEUDO, cmd);
			break;
		}
		for (int i = 0; i < n - 2; i++)
			c->pram[(addr + i) & 0xFF] = a[2 + i];
		c->cmd_pram_write++;
		resp_begin(c, CUDA_PKT_PSEUDO, 0, cmd);
		break; }
	case CUDA_CMD_READ_MCU_MEM: {                // DingusPPC: PRAM at 0x100..0x1FF
		if (n != 2) goto bad_args;
		uint16_t addr = (uint16_t)((a[0] << 8) | a[1]);
		c->cmd_pram_read++;
		resp_begin(c, CUDA_PKT_PSEUDO, 0, cmd);
		if (addr < 0x100) {
			// MCU internal RAM: the boot's probe cycle reads 0x00A1 (and
			// writes/re-reads it) every cycle — the previous header-only ack
			// here was the probe-cycle loop-ender (NS_CUDA_TRACE root cause;
			// DingusPPC serves open-ended zeros, never an empty reply).
			resp_append(c, c->mcu_ram + addr, 0x100 - addr);
		} else if (addr >= CUDA_MCU_PRAM_START && addr < CUDA_MCU_PRAM_START + CUDA_PRAM_SIZE) {
			resp_append(c, c->pram + (addr - CUDA_MCU_PRAM_START),
			            CUDA_PRAM_SIZE - (addr - CUDA_MCU_PRAM_START));
		} else if (addr >= CUDA_MCU_ROM_START) {
			// DingusPPC's faked Cuda FW blob: empty (c) string + 0x0019 +
			// version major/minor 0x0002/0x0029 (7 bytes).
			static const uint8_t fw[7] = { 0x00, 0x00, 0x19, 0x00, 0x02, 0x00, 0x29 };
			resp_append(c, fw, (int)sizeof(fw));
		} else {
			// Unmapped middle window (the boot reads 0x0B00): finite run of
			// zeros — never an empty reply (DingusPPC: open-ended zeros; the
			// abandon-discard at TIP-negate handles any over-read).
			static const uint8_t zeros[64] = { 0 };
			resp_append(c, zeros, (int)sizeof(zeros));
		}
		break; }
	case CUDA_CMD_WRITE_MCU_MEM: {
		if (n < 2) goto bad_args;
		uint16_t addr = (uint16_t)((a[0] << 8) | a[1]);
		if (addr < 0x100) {
			for (int i = 0; i < n - 2; i++)
				c->mcu_ram[(addr + i) & 0xFF] = a[2 + i];
		} else if (addr >= CUDA_MCU_PRAM_START && addr < CUDA_MCU_PRAM_START + CUDA_PRAM_SIZE) {
			for (int i = 0; i < n - 2; i++)
				c->pram[(addr - CUDA_MCU_PRAM_START + i) & 0xFF] = a[2 + i];
		}
		c->cmd_pram_write++;
		resp_begin(c, CUDA_PKT_PSEUDO, 0, cmd);
		break; }
	case CUDA_CMD_READ_WRITE_I2C:
		// DingusPPC viacuda.cpp @ 92bb6d1 i2c_simple_transaction: a[0] =
		// (7-bit dev addr << 1) | RW (1 = read), a[1..] = write data.  No I2C
		// devices are modeled (M3b stop-rule: attach a device only if the boot
		// demonstrably needs its data) — every transaction takes the oracle's
		// start_transaction-failed path: error_response(CUDA_ERR_I2C).
		// (QEMU @ de5d8bfd does not implement 0x22/0x25 at all — unknown cmd,
		// error 2 — which is what the boot retried 9108x against; the
		// DingusPPC framing names the real condition.)
		if (n < 1) goto bad_args;
		c->cmd_i2c++;
		i2c_latch_addr(c, a[0]);
		c->i2c_absent++;
		warn_latch(c, "Cuda: I2C transaction to absent device (see i2c counters)");
		resp_error(c, CUDA_ERR_I2C, CUDA_PKT_PSEUDO, cmd);
		break;
	case CUDA_CMD_COMB_FMT_I2C:
		// DingusPPC i2c_comb_transaction: a[0] = dev_addr, a[1] = sub_addr,
		// a[2] = dev_addr1 (bits 7:1 must match a[0], bit 0 = RW of the
		// repeated-start phase), a[3..] = write data.  Mismatch errors BEFORE
		// the bus lookup; otherwise the absent-device path as above.  The
		// live 9.0.1 boot issues this once per I2C probe cycle (686x in the
		// first post-0x22 acceptance boot) — boot-demanded, plan rev-2 m2.
		// Deliberate divergence (4e544aff review): the oracle lets a runt 0x25
		// fall through its n>=5 guard to a plain ACK header; we reject as
		// BAD_ARGS (same wire error byte 5, saner semantics).
		if (n < 3) goto bad_args;
		c->cmd_i2c++;
		i2c_latch_addr(c, a[0]);
		if ((a[0] & 0xFE) != (a[2] & 0xFE)) {
			c->cmd_bad_param++;
			resp_error(c, CUDA_ERR_I2C, CUDA_PKT_PSEUDO, cmd);
			break;
		}
		c->i2c_absent++;
		warn_latch(c, "Cuda: I2C transaction to absent device (see i2c counters)");
		resp_error(c, CUDA_ERR_I2C, CUDA_PKT_PSEUDO, cmd);
		break;
	default:
		// Unknown command (ONE_SECOND_MODE 0x1B lands here deliberately, plan
		// m2): well-formed error per both oracles + counter + latched warning.
		c->cmd_unknown++;
		c->last_unknown_type = CUDA_PKT_PSEUDO;
		c->last_unknown_cmd = cmd;
		warn_latch(c, "Cuda: unknown pseudo command (see cmd_unknown counter)");
		resp_error(c, CUDA_ERR_BAD_CMD, CUDA_PKT_PSEUDO, cmd);
		break;
	}
	return;

bad_args:
	// QEMU cuda_receive_packet: handler rejected parameters -> error 0x5.
	c->cmd_bad_param++;
	resp_error(c, CUDA_ERR_BAD_ARGS, CUDA_PKT_PSEUDO, cmd);
}

// --- capture-only packet telemetry (diagnostic; M3b root-cause work) ----------
// NS_CUDA_TRACE=1 latches the first CUDA_TRACE_MAX packets (in + response bytes,
// truncated to 24 each) into a static ring.  §2g-safe on the capture side (no
// stdio/malloc/locks; getenv once, lazily).  CudaDumpPacketTrace prints it from
// the crash/term-dump path only (same contract as CudaFormatStatsRegistered).
#include <stdlib.h>   // getenv only (lazy one-shot read on the capture path)
#define CUDA_TRACE_MAX  64
#define CUDA_TRACE_BYTES 24
static struct cuda_trace_ent {
	uint8_t in[CUDA_TRACE_BYTES];  uint8_t in_len;   // truncated copy; real len below
	uint8_t out[CUDA_TRACE_BYTES]; uint8_t out_len;
	uint16_t in_full, out_full;                       // untruncated lengths
} g_cuda_trace[CUDA_TRACE_MAX];
static int g_cuda_trace_n = -2;   // -2 = env unread, -1 = off, >=0 = count captured

static void trace_capture(CudaDevice *c)
{
	if (g_cuda_trace_n == -2)
		g_cuda_trace_n = getenv("NS_CUDA_TRACE") ? 0 : -1;
	if (g_cuda_trace_n < 0 || g_cuda_trace_n >= CUDA_TRACE_MAX)
		return;
	struct cuda_trace_ent *t = &g_cuda_trace[g_cuda_trace_n++];
	int il = c->in_count  < CUDA_TRACE_BYTES ? c->in_count  : CUDA_TRACE_BYTES;
	int ol = c->out_size  < CUDA_TRACE_BYTES ? c->out_size  : CUDA_TRACE_BYTES;
	memcpy(t->in,  c->in_buf,  (size_t)(il > 0 ? il : 0));
	memcpy(t->out, c->out_buf, (size_t)(ol > 0 ? ol : 0));
	t->in_len = (uint8_t)(il > 0 ? il : 0);  t->out_len = (uint8_t)(ol > 0 ? ol : 0);
	t->in_full = (uint16_t)c->in_count;      t->out_full = (uint16_t)c->out_size;
}

void CudaDumpPacketTrace(FILE *f)   // crash/term-dump thread only — never seam
{
	if (g_cuda_trace_n <= 0) return;
	for (int i = 0; i < g_cuda_trace_n; i++) {
		struct cuda_trace_ent *t = &g_cuda_trace[i];
		fprintf(f, "[CUDA-TRACE %02d] in(%u):", i, t->in_full);
		for (int j = 0; j < t->in_len; j++) fprintf(f, " %02x", t->in[j]);
		fprintf(f, "%s -> out(%u):", t->in_full > t->in_len ? " ..." : "", t->out_full);
		for (int j = 0; j < t->out_len; j++) fprintf(f, " %02x", t->out[j]);
		fprintf(f, "%s\n", t->out_full > t->out_len ? " ..." : "");
	}
}

// --- packet commit (synchronous, C2) ------------------------------------------

static void process_packet(CudaDevice *c)
{
	const uint8_t *p = c->in_buf;
	int len = c->in_count;

	c->packets++;
	if (len < 2) {                               // runt (DingusPPC BAD_SIZE)
		resp_error(c, CUDA_ERR_BAD_SIZE, len ? p[0] : 0, 0);
		goto queued;
	}
	switch (p[0]) {
	case CUDA_PKT_ADB: {
		// QEMU cuda_receive_packet_from_host ADB_PACKET branch + M3b pinned
		// encodings: success [00 00 cmd data...], absent [00 02 cmd].
		uint8_t reply[CUDA_OUT_BUF_SIZE - 3];
		uint8_t cmd = p[1];
		int rlen = -1;
		c->cmd_adb++;
		if (c->adb_fn)
			rlen = c->adb_fn(c->adb_opaque, cmd, p + 2, len - 2,
			                 reply, (int)sizeof(reply));
		if (rlen >= 0) {
			resp_begin(c, CUDA_PKT_ADB, 0x00, cmd);
			resp_append(c, reply, rlen);
		} else {
			c->adb_absent++;
			resp_begin(c, CUDA_PKT_ADB, 0x02, cmd);   // timeout status
		}
		break; }
	case CUDA_PKT_PSEUDO:
		pseudo_command(c, p[1], p + 2, len - 2);
		break;
	default:
		c->cmd_unknown++;
		c->last_unknown_type = p[0];
		c->last_unknown_cmd = p[1];
		warn_latch(c, "Cuda: unsupported packet type");
		resp_error(c, CUDA_ERR_BAD_PKT, p[0], p[1]);
		break;
	}
queued:
	c->responses++;
	trace_capture(c);           // capture-only telemetry (no-op unless NS_CUDA_TRACE)
	c->treq_asserted = 1;       // C2: TREQ asserted before the seam call returns
}

// #317/#334: autonomous ADB autopoll service. The first implementation raised a
// bare IFR.SR at 60Hz, with no transaction behind it; a second version replaced
// that with a fabricated zero-delta mouse packet every tick. Both are refuted:
// QEMU's cuda_adb_poll sends only when adb_poll returns a positive-length report,
// and DingusPPC likewise sends only when its bus poll returns a command. Both
// default autopoll OFF. Live HEAVY measurements agree on the consequence: the
// fabricated stream drains correctly, then corrupts the 68k world.
//
// This implementation polls at the host cadence but emits only a real, non-empty
// ADB report after the guest has enabled autopoll. It scans the guest-selected
// address mask round-robin; mouse and keyboard events enter through the injected
// adb_fn seam. Behavioral reference (validated live; no code imported):
// QEMU hw/input/adb.c::adb_poll + hw/misc/macio/cuda.c::cuda_adb_poll at
// de5d8bfd6105d3dd3ae668df9762df244a6d1506.
// #2959 A/B switch: NS_CUDA_TAIL_ATTN=0 restores the pre-#2959 immediate latch of
// a packet posted inside an open tail (WHY at the post site below). Read once,
// lazily, like NS_CUDA_TRACE; no stdio here (the [CUDA-TAIL] exit line names the
// mode). Default (unset or anything but "0"): the announcement is deferred.
static int g_cuda_tail_attn_env = -1;
static bool cuda_tail_attn_immediate(const CudaDevice *c)
{
	if (c->tail_attn_immediate)
		return true;
	if (g_cuda_tail_attn_env < 0) {
		const char *e = getenv("NS_CUDA_TAIL_ATTN");
		g_cuda_tail_attn_env = (e && strcmp(e, "0") == 0) ? 1 : 0;
	}
	return g_cuda_tail_attn_env == 1;
}

// NS_CUDA_TEST_TAIL_POST=1: test-only knob, see its use in CudaORBWritten.
static int g_cuda_test_tail_post = -1;
static bool cuda_test_tail_post_on(void)
{
	if (g_cuda_test_tail_post < 0) {
		const char *e = getenv("NS_CUDA_TEST_TAIL_POST");
		g_cuda_test_tail_post = (e && e[0] && strcmp(e, "0") != 0) ? 1 : 0;
	}
	return g_cuda_test_tail_post == 1;
}

void CudaAutopollTick(CudaDevice *c)
{
	(void)CudaAutopollTickGated(c, 0);
}

// #2565: retire_hold is the NewWorld bridge's "the guest has not yet retired the
// previous report" verdict (adb_retire_gate.h owns the WHY). It is honoured only
// AFTER the busy gate, so a busy transport is still a counted busy skip and the
// [CUDA-STALL] detector is unchanged, and BEFORE the address scan, because the scan
// calls adb_fn, which dequeues the edge. Plainly: a held tick leaves the key in the
// ring instead of posting it into the window where the ROM's tail SR read would eat
// its first byte. Returns 1 only when the hold actually withheld a poll.
int CudaAutopollTickGated(CudaDevice *c, int retire_hold)
{
	/* Any tick that is not a busy skip means the transport is moving again, so the
	 * streak must not accumulate across unrelated quiet periods. */
	if (c->sr_xfer_state == CUDA_SR_IDLE && c->in_count == 0 && !c->treq_asserted)
		c->busy_streak = 0;
	if (!c->sr_latch || !c->sr_via_opaque) { c->autopoll_skips++; c->autopoll_skip_unbound++; return 0; }
	if (c->sr_ier_ready && !c->sr_ier_ready(c->sr_via_opaque)) { c->autopoll_skips++; c->autopoll_skip_ier++; return 0; }
	if (!c->autopoll_on) { c->autopoll_skips++; c->autopoll_skip_off++; return 0; }

	if (c->sr_xfer_state != CUDA_SR_IDLE || c->in_count != 0 || c->treq_asserted) {
		// Transport busy: the guest has not drained the previous packet. Counted
		// so a service-rate limit is distinguishable from an idle bus -- this case
		// previously fell through with NO counter at all.
		c->autopoll_skips++;
		c->autopoll_skip_busy++;
		if (c->sr_xfer_state != CUDA_SR_IDLE) c->autopoll_skip_busy_state++;
		if (c->in_count != 0) c->autopoll_skip_busy_in++;
		if (c->treq_asserted) c->autopoll_skip_busy_treq++;
		/* #2959 backstop (WHY at the post site below): the deferred announcement
		 * waits for the tail read, which the v02.28 ROM makes within its ISR. If
		 * it has not come after CUDA_TAIL_ATTN_BOUND busy ticks, raise anyway:
		 * that is the pre-#2959 behaviour, counted, never a silent hang. */
		if (c->rx_attn_deferred && ++c->rx_attn_wait >= CUDA_TAIL_ATTN_BOUND) {
			c->rx_attn_deferred = 0;
			c->rx_attn_timeouts++;
			cuda_srlat_note_latch();
			c->sr_latch(c->sr_via_opaque, IFR_SR_BIT);
		}
		/* 64 consecutive busy ticks is about 0.7s at the ~91Hz autopoll rate: far
		 * longer than any real drain, short enough to catch the onset rather than
		 * the aftermath. One report per run; the exit line carries the comparison. */
		if (++c->busy_streak == 64 && !c->stall_reported) {
			c->stall_reported = 1;
			c->stall_at_polls = c->autopoll_polls;
			c->stall_at_sr_reads = c->sr_reads;
			/* Latch the OUTCOMES too, not just the total. Without these the
			 * post-stall reads cannot be attributed: "the guest kept reading"
			 * is compatible both with reads the wedged transfer refused to
			 * serve and with reads that drained a later packet which then
			 * wedged again, and those are different defects. */
			c->stall_at_served = c->sr_reads_served;
			c->stall_at_notrx = c->sr_reads_notrx;
			fprintf(stderr, "[CUDA-STALL] transport wedged: state=%u out=%d/%d sr=%02X "
			        "treq=%u in=%d ier_ready=%d pkts=%llu polls=%llu sr_reads=%llu\n",
			        (unsigned)c->sr_xfer_state, c->out_pos, c->out_size, c->sr,
			        (unsigned)c->treq_asserted, c->in_count,
			        c->sr_ier_ready ? (int)c->sr_ier_ready(c->sr_via_opaque) : -1,
			        (unsigned long long)c->autopoll_pkts,
			        (unsigned long long)c->autopoll_polls,
			        (unsigned long long)c->sr_reads);
			/* The decisive half: whether the interrupt we latched when posting is
			 * still pending and unmasked at the VIA while the guest is not
			 * reading. If it is gone without the guest having read SR, the
			 * interrupt was lost on our side and the wedge is ours; if it is
			 * still asserted, the guest is being told and is not servicing. */
			if (c->sr_via_state) {
				char vbuf[256];
				vbuf[0] = 0;
				if (c->sr_via_state(c->sr_via_opaque, vbuf, sizeof(vbuf)) && vbuf[0])
					fprintf(stderr, "[CUDA-STALL] via: %s\n", vbuf);
			}
			fflush(stderr);
		}
		return 0;
	}
	if (retire_hold) {
		// Not counted in autopoll_skips: that total keeps its pre-#2565 meaning
		// (device-side reasons), and the hold is reported on [CUDA-TAIL] deferred=.
		c->apoll_retire_deferred++;
		return 1;
	}
	{
		// Transport clear: poll enabled ADB addresses round-robin. QEMU leaves the
		// index on a device that returned data (so a backlog drains promptly) and
		// advances past empty/absent devices.
		uint8_t reply[CUDA_OUT_BUF_SIZE - 3];
		int rlen = 0;
		uint8_t adb_cmd = 0;
		bool found = false;
		for (int scanned = 0; scanned < 16; scanned++) {
			uint8_t addr = c->autopoll_index & 0x0f;
			if (c->device_list & (uint16_t)(1u << addr)) {
				adb_cmd = (uint8_t)((addr << 4) | 0x0c);
				c->autopoll_polls++;
				rlen = c->adb_fn
				    ? c->adb_fn(c->adb_opaque, adb_cmd, NULL, 0,
				                reply, (int)sizeof(reply))
				    : -1;
				if (rlen > 0) {
					found = true;
					break;
				}
			}
			c->autopoll_index = (uint8_t)((addr + 1) & 0x0f);
		}
		if (!found) {
			// Normal idle: every enabled address was polled and none had data.
			// NOT a service limit -- do not read this as a dropped poll.
			c->autopoll_skips++;
			c->autopoll_skip_empty++;
			return 0;
		}
		resp_begin(c, CUDA_PKT_ADB, 0x40, adb_cmd);   // 0x40 = polled data
		resp_append(c, reply, rlen);
		// Select the bound transport: active RX latches on ORB edges, while
		// passive Classic/HLE delivery retains its read-driven contract.
		c->sr_transport_engaged = 1;
		c->out_pos = 0;
		c->sr_rx_latched = 0;
		c->sr_xfer_state = CUDA_SR_RX;
		c->treq_asserted = 1;
		c->autopoll_ticks++;
		c->autopoll_pkts++;
		// #2565 witness (observation only): was this post made inside the
		// previous packet's tail? The busy gate above cannot see the tail, so
		// this is the dequeue the hypothesis says can lose a packet. Every post
		// is counted in apoll_tail_checked so a zero is a measured zero.
		c->apoll_tail_checked++;
		c->rx_tail_posted = c->rx_tail_open;
		if (c->rx_tail_open) {
			if (c->apoll_dequeue_in_tail < 8)
				c->apoll_in_tail_first_pkt[c->apoll_dequeue_in_tail] = c->autopoll_pkts;
			c->apoll_dequeue_in_tail++;
		}
		// #2959: an announcement must not be raised before the guest has
		// acknowledged the previous completion.
		//
		// Technical: on the 6522 one IFR.SR bit reports "a shift completed", and the
		// host acknowledges it by reading SR, which clears the bit. Inside the tail
		// (active edge RX: TIP/TACK negated after the last byte, 0x500092b2 on v02.28)
		// the end-of-transfer completion is still unacknowledged: the ROM polls
		// IFR.SR with no timeout (0x500092b8) and then reads SR (0x500092c6). Latching
		// this packet's announcement now sets the SAME bit, so that one read clears
		// both, and nothing announces this packet again: TREQ stays asserted, no byte
		// is ever shifted, and the ROM's polled Cuda loops wait on IFR.SR forever (the
		// 2026-11-12 shutdown stall: state=2 out=0/5 treq=1, ifr=60). SUSPECTED, no
		// oracle (QEMU does not model this window; DingusPPC gates autopoll on TIP only):
		// on hardware the new packet's attention is a separate shift, and a 6522 SR read
		// clears IFR.SR and restarts the shift count, so the host can only see it as a
		// separate completion after its acknowledging read. Holding the raise until that
		// read (CudaSRRead, where the tail closes) models that ordering. The packet itself
		// is posted now, so dequeue order, TREQ and the #2565 witness counters are
		// unchanged.
		//
		// Plain terms: the "you have mail" flag for the Power-key release was
		// wiped by the guest tidying up after the press, so the guest never came for it.
		//
		// Scope and limits: active edge RX only, for every ROM on that transport (v02.27
		// has the same ISR tail; only v02.28 was booted with this change). The passive (read-driven) path has
		// a different tail hazard (the tail read pops byte 0, #2565 L2) which the
		// retire gate owns, and its announcement is re-armed by that pop. This does
		// not touch the retire gate's "inert until armed" rule, does not delay any
		// dequeue, and is bounded: a guest that never makes the tail read gets the
		// raise after CUDA_TAIL_ATTN_BOUND busy ticks (the busy branch above). It
		// does NOT establish which ROM loop the 2026-11-12 guest was spinning in.
		if (c->rx_tail_open && !c->sr_timer_passive && !cuda_tail_attn_immediate(c)) {
			c->rx_attn_deferred = 1;
			c->rx_attn_wait = 0;
			c->rx_attn_deferrals++;
			return 0;
		}
		cuda_srlat_note_latch();
		c->sr_latch(c->sr_via_opaque, IFR_SR_BIT);
		return 0;
	}

	// TX in flight, RX queued/mid-read, in_count > 0, or TREQ held: never
	// clobber or re-signal a live transaction. The original IFR.SR level stays
	// asserted until the guest reads SR.
	c->autopoll_skips++;
	return 0;
}

// --- the handshake engine (QEMU cuda_update, restated for our seam) -----------

uint8_t CudaORBWritten(CudaDevice *c, uint8_t orb, uint8_t acr)
{
	uint8_t b = orb & HSK;             // host-driven TACK/TIP image
	uint8_t last = c->last_b & HSK;

	c->orb_writes++;
	// Preserve SR-driven TX capture/ACR commit; the ROM also changes TIP.
	// RX instead follows QEMU cuda_update @ b574eaf640f0 advances on TIP/TACK edges,
	// not SR reads. Keep these phases separate so the turnaround reads see
	// the old latch and the final wire byte stays readable through completion.
	if (c->sr_schedule && c->sr_transport_engaged) {
		if (!c->sr_timer_passive && !(acr & ACR_SR_OUT) &&
		    c->sr_xfer_state == CUDA_SR_RX) {
			if (!(b & CUDA_TIP) && b != last && c->out_pos < c->out_size) {
				// #2959: the guest started this packet without the deferred
				// announcement (it read TREQ itself); raising it now would be a
				// phantom completion, so drop it.
				if (c->rx_attn_deferred) {
					c->rx_attn_deferred = 0;
					c->rx_attn_superseded++;
				}
				c->sr = c->out_buf[c->out_pos++];
				c->sr_rx_latched = 1;
				c->bytes_out++;
				c->sr_rx_bytes++;
				c->treq_asserted = c->out_pos < c->out_size;
				arm_sr_int(c); // includes the final byte's shift completion
			} else if (b == HSK && !(last & CUDA_TIP)) {
				// Dingus ViaCuda::write @ 92bb6d105495: host TIP/TACK high
				// ends an open-ended PRAM read even with output remaining.
				// Preserve the initial TX-turn rise (no RX byte latched yet),
				// but release a real receive so the next send can acquire TREQ.
				// TIP-high/TACK-low is sync, not this host-end contract.
				if (c->out_pos > 0) {
					if (c->out_pos < c->out_size)
						c->out_pos = c->out_size = 0; // abandon unread tail only
					c->treq_asserted = 0;
					c->sr_xfer_state = CUDA_SR_IDLE;
					c->rx_tail_open = 1;
					c->rx_tail_opens++;
				}
				arm_sr_int(c); // end-of-transfer IRQ for ROM92b8..92c6
				// #2959 TEST KNOB (default off): poll once, right now, so a
				// queued report is posted inside the tail that just opened. The
				// natural window is the ROM's ~15 us delay before its IFR poll,
				// hit by the ~11 ms host autopoll tick only rarely (1 stall in
				// ~552 retire-gated boots scanned, on the unmerged #2950 build;
				// 0 seen on main builds; the natural rate on main is unknown);
				// this makes it deterministic for an A/B against
				// NS_CUDA_TAIL_ATTN=0. It bypasses the bridge's request arm and
				// #2565 retire gate by design (on a session's first pair they
				// are inert anyway). Not for product use.
				if (c->rx_tail_open && cuda_test_tail_post_on()) {
					c->test_tail_polls++;
					(void)CudaAutopollTickGated(c, 0);
				}
			}
		}
		c->last_b = b;
		return CUDA_SEAM_NONE;
	}
	if (!(b & CUDA_TIP)) {
		// TIP asserted: transfer in progress.  Byte capture/load is
		// edge-triggered on any TACK/TIP change (M4; QEMU cuda_update
		// "(ms->b & (TACK|TIP)) != (s->last_b & (TACK|TIP))").
		if (b != last) {
			if (acr & ACR_SR_OUT) {
				// host -> Cuda: capture the SR byte
				if (c->in_count < CUDA_IN_BUF_SIZE) {
					c->in_buf[c->in_count++] = c->sr;
					c->bytes_in++;
				} else {
					c->in_overflows++;
				}
				arm_sr_int(c);
			} else if (c->out_pos < c->out_size) {
				// Cuda -> host: load the next response byte into SR;
				// TREQ negates as the LAST byte loads (QEMU lines 138-147).
				c->sr = c->out_buf[c->out_pos++];
				c->bytes_out++;
				if (c->out_pos >= c->out_size)
					c->treq_asserted = 0;
				arm_sr_int(c);
			}
		}
	} else if (last & CUDA_TIP) {
		// TIP negated, was negated: the sync/attention branch (QEMU lines
		// 150-159 — THE CV-0 semantics).  Each TACK change while TIP stays
		// negated mirrors onto TREQ (TACK asserted-low => TREQ asserted-low)
		// and raises the SR int.  This is what terminates the boot's
		// ORB=18338 bit-3 poll.
		if ((b & CUDA_TACK) != (last & CUDA_TACK)) {
			if (b & CUDA_TACK) {
				c->treq_asserted = 0;
			} else {
				c->treq_asserted = 1;
				c->syncs++;
			}
			arm_sr_int(c);
		} else if (c->out_size > 0 && c->out_pos == 0) {
			// idle write with an untouched queued response: keep signalling
			// (QEMU "signal if there is data to read")
			c->treq_asserted = 1;
		}
	} else {
		// TIP negate edge: end of transfer (QEMU lines 161-170).
		if (c->in_count > 0) {
			// Packet commit: process synchronously, queue the response and
			// assert TREQ before returning (C2).
			process_packet(c);
			c->in_count = 0;
		} else if (c->out_pos > 0) {
			// Host finished (or abandoned) reading the response: drop the
			// remainder and negate TREQ (DingusPPC end-of-transaction; QEMU
			// would re-assert TREQ on leftovers, which wedges abandoned
			// open-ended reads).
			c->out_pos = c->out_size = 0;
			c->treq_asserted = 0;
		} else if (c->out_size > 0) {
			// Untouched response still queued: host must come back for it.
			c->treq_asserted = 1;
		}
		arm_sr_int(c);             // QEMU: "always an IRQ at the end of transfer"
	}

	c->last_b = b;
	// CV-10: raises are NOT delivered at the write edge.  sr_int_pending stays
	// latched for CudaSettle on the IFR-read surface — delivering here lets the
	// guest's follow-up SR read consume the int before its IFR poll loop starts
	// (the ROM 0x9584 sync park).  QEMU delays these ints 20us for the same
	// reason (cuda_delay_set_sr_int).
	return CUDA_SEAM_NONE;
}

// --- telemetry formatter (house style: snprintf into caller buffer) -----------

size_t CudaFormatStats(const CudaDevice *c, char *buf, size_t buflen)
{
	if (!buflen) return 0;
	char unk[40];
	if (c->cmd_unknown)
		// carried review follow-up: name the most recent unknown (type:cmd, hex)
		snprintf(unk, sizeof(unk), "%llu(last=%X:%02X)",
		         (unsigned long long)c->cmd_unknown,
		         c->last_unknown_type, c->last_unknown_cmd);
	else
		snprintf(unk, sizeof(unk), "0");
	// i2c_absent=N(addrs=AA,BB,...) — the capture-only probe map (what the
	// boot asked for over I2C; all answered absent until a device is modeled)
	char i2c[64];
	{
		int p = snprintf(i2c, sizeof(i2c), "%llu",
		                 (unsigned long long)c->i2c_absent);
		for (int i = 0; i < c->i2c_addr_count && p < (int)sizeof(i2c) - 5; i++)
			p += snprintf(i2c + p, sizeof(i2c) - (size_t)p, "%s%02X%s",
			              i ? "," : "(addrs=", c->i2c_addrs[i],
			              i == c->i2c_addr_count - 1 ? ")" : "");
	}
	int n = snprintf(buf, buflen,
	    "packets=%llu responses=%llu syncs=%llu bytes_in=%llu bytes_out=%llu "
	    "adb=%llu adb_absent=%llu get_time=%llu set_time=%llu autopoll=%llu "
	    "pram_rd=%llu pram_wr=%llu i2c=%llu i2c_absent=%s "
	    "acked=%llu bad_param=%llu unknown=%s "
	    "resets=%llu powerdowns=%llu overflows=%llu "
	    "sr_arms=%llu sr_fires=%llu sr_reads=%llu sr_reschd=%llu sr_shift=%llu "
	    "sr_cap=%llu sr_commits=%llu sr_rx=%llu apoll=%llu apoll_skip=%llu "
	    "apoll_pkts=%llu apoll_polls=%llu hle_syncs=%llu apoll_on=%u devmask=%04x "
	    "apoll_skipsplit=unbound:%llu/ier:%llu/off:%llu/busy:%llu/empty:%llu "
	    "busycause=state:%llu/in:%llu/treq:%llu "
	    "stall=%d@polls:%llu/sr_reads_then:%llu "
	    "srread=served:%llu/over:%llu/nosched:%llu/notrx:%llu "
	    "srread_at_stall=served:%llu/notrx:%llu "
	    "arate=%ums set_arate=%llu "
	    "state=%u pending=%u in=%d out=%d/%d sr=%02X treq=%u passive=%u",
	    (unsigned long long)c->packets, (unsigned long long)c->responses,
	    (unsigned long long)c->syncs, (unsigned long long)c->bytes_in,
	    (unsigned long long)c->bytes_out, (unsigned long long)c->cmd_adb,
	    (unsigned long long)c->adb_absent, (unsigned long long)c->cmd_get_time,
	    (unsigned long long)c->cmd_set_time, (unsigned long long)c->cmd_autopoll,
	    (unsigned long long)c->cmd_pram_read, (unsigned long long)c->cmd_pram_write,
	    (unsigned long long)c->cmd_i2c, i2c,
	    (unsigned long long)c->cmd_acked, (unsigned long long)c->cmd_bad_param,
	    unk, (unsigned long long)c->resets_latched,
	    (unsigned long long)c->powerdowns_latched, (unsigned long long)c->in_overflows,
	    (unsigned long long)c->sr_timer_arms, (unsigned long long)c->sr_timer_fires,
	    (unsigned long long)c->sr_reads,
	    (unsigned long long)c->sr_timer_reschedules, (unsigned long long)c->sr_shift_arms,
	    (unsigned long long)c->sr_captures, (unsigned long long)c->sr_commits,
	    (unsigned long long)c->sr_rx_bytes,
	    (unsigned long long)c->autopoll_ticks, (unsigned long long)c->autopoll_skips,
	    (unsigned long long)c->autopoll_pkts, (unsigned long long)c->autopoll_polls,
	    (unsigned long long)c->hle_adb_syncs, (unsigned)c->autopoll_on,
	    (unsigned)c->device_list,
	    (unsigned long long)c->autopoll_skip_unbound,
	    (unsigned long long)c->autopoll_skip_ier,
	    (unsigned long long)c->autopoll_skip_off,
	    (unsigned long long)c->autopoll_skip_busy,
	    (unsigned long long)c->autopoll_skip_empty,
	    (unsigned long long)c->autopoll_skip_busy_state,
	    (unsigned long long)c->autopoll_skip_busy_in,
	    (unsigned long long)c->autopoll_skip_busy_treq,
	    c->stall_reported, (unsigned long long)c->stall_at_polls,
	    (unsigned long long)c->stall_at_sr_reads,
	    (unsigned long long)c->sr_reads_served,
	    (unsigned long long)c->sr_reads_overread,
	    (unsigned long long)c->sr_reads_nosched,
	    (unsigned long long)c->sr_reads_notrx,
	    (unsigned long long)c->stall_at_served,
	    (unsigned long long)c->stall_at_notrx,
	    (unsigned)c->autopoll_rate, (unsigned long long)c->cmd_set_auto_rate,
	    (unsigned)c->sr_xfer_state, (unsigned)c->sr_int_pending,
	    c->in_count, c->out_pos, c->out_size, c->sr,
	    (unsigned)c->treq_asserted, (unsigned)c->sr_timer_passive);
	if (n < 0) return 0;
	return (size_t)n < buflen ? (size_t)n : buflen - 1;
}

static int cuda_fmt_pkts(char *buf, size_t buflen, const uint64_t *pkts, uint64_t n)
{
	int p = 0;
	const uint64_t shown = n < 8 ? n : 8;
	if (shown == 0)
		return snprintf(buf, buflen, "-");
	for (uint64_t i = 0; i < shown && p >= 0 && (size_t)p < buflen; i++)
		p += snprintf(buf + p, buflen - (size_t)p, "%s%llu", i ? "," : "",
		              (unsigned long long)pkts[i]);
	return p;
}

size_t CudaFormatTailWitness(const CudaDevice *c, char *buf, size_t buflen)
{
	char in_tail[200], stolen[200];
	cuda_fmt_pkts(in_tail, sizeof(in_tail), c->apoll_in_tail_first_pkt,
	              c->apoll_dequeue_in_tail);
	cuda_fmt_pkts(stolen, sizeof(stolen), c->rx_byte0_stolen_first_pkt,
	              c->rx_byte0_stolen);
	int n = snprintf(buf, buflen,
	    "checked=%llu in_tail=%llu stolen=%llu opens=%llu "
	    "closed=read:%llu/tx:%llu open=%u in_tail_pkts=%s stolen_pkts=%s "
	    "deferred=%llu attn=deferred:%llu/read:%llu/superseded:%llu/timeout:%llu "
	    "attn_mode=%s test_tail_polls=%llu",
	    (unsigned long long)c->apoll_tail_checked,
	    (unsigned long long)c->apoll_dequeue_in_tail,
	    (unsigned long long)c->rx_byte0_stolen,
	    (unsigned long long)c->rx_tail_opens,
	    (unsigned long long)c->rx_tail_closed_by_read,
	    (unsigned long long)c->rx_tail_closed_by_tx,
	    (unsigned)c->rx_tail_open, in_tail, stolen,
	    (unsigned long long)c->apoll_retire_deferred,
	    (unsigned long long)c->rx_attn_deferrals,
	    (unsigned long long)c->rx_attn_raised_at_read,
	    (unsigned long long)c->rx_attn_superseded,
	    (unsigned long long)c->rx_attn_timeouts,
	    cuda_tail_attn_immediate(c) ? "immediate" : "deferred",
	    (unsigned long long)c->test_tail_polls);
	if (n < 0) return 0;
	return (size_t)n < buflen ? (size_t)n : buflen - 1;
}

// Crash-path telemetry instance (M3b Task 3; VIARegisterDiagInstance pattern).
static CudaDevice *g_diag_cuda;

void CudaRegisterDiagInstance(CudaDevice *c)
{
	g_diag_cuda = c;
}

size_t CudaFormatStatsRegistered(char *buf, size_t buflen)
{
	if (!g_diag_cuda) return 0;
	return CudaFormatStats(g_diag_cuda, buf, buflen);
}

static const uint32_t kCudaStateTag = 0x41445543u; /* "CUDA" */
static const uint16_t kCudaStateVersion = 1u;

bool CudaDevice::SaveState(DeviceStateWriter &w) const
{
	if (!w.BeginBlock(kCudaStateTag, kCudaStateVersion))
		return false;
	if (!w.WriteU8(this->sr) ||
	    !w.WriteU8(this->last_b) ||
	    !w.WriteU8(this->treq_asserted) ||
	    !w.WriteU8(this->sr_int_pending) ||
	    !w.WriteI32(this->in_count) ||
	    !w.WriteBytes(this->in_buf, sizeof(this->in_buf)) ||
	    !w.WriteI32(this->out_size) ||
	    !w.WriteI32(this->out_pos) ||
	    !w.WriteBytes(this->out_buf, sizeof(this->out_buf)) ||
	    !w.WriteU8(this->autopoll_on) ||
	    !w.WriteU8(this->autopoll_rate) ||
	    !w.WriteU16(this->device_list) ||
	    !w.WriteU8(this->file_server_flag) ||
	    !w.WriteU32(this->time_delta) ||
	    !w.WriteBytes(this->pram, sizeof(this->pram)) ||
	    !w.WriteBytes(this->mcu_ram, sizeof(this->mcu_ram)) ||
	    !w.WriteU8(this->sr_xfer_state) ||
	    !w.WriteU8(this->sr_transport_engaged) ||
	    !w.WriteU8(this->autopoll_index) ||
	    !w.WriteU8(this->sr_timer_passive) ||
	    !w.WriteU8(this->rx_tail_open) ||
	    !w.WriteU8(this->rx_tail_posted) ||
	    !w.WriteU8(this->sr_rx_latched) ||
	    !w.WriteU8(this->tail_attn_immediate) ||
	    !w.WriteU8(this->rx_attn_deferred) ||
	    !w.WriteU32(this->rx_attn_wait) ||
	    !w.WriteU64(this->orb_writes) ||
	    !w.WriteU64(this->sr_reads) ||
	    !w.WriteU64(this->sr_writes) ||
	    !w.WriteU64(this->syncs) ||
	    !w.WriteU64(this->bytes_in) ||
	    !w.WriteU64(this->bytes_out) ||
	    !w.WriteU64(this->packets) ||
	    !w.WriteU64(this->responses) ||
	    !w.WriteU64(this->in_overflows) ||
	    !w.WriteU64(this->cmd_adb) ||
	    !w.WriteU64(this->adb_absent) ||
	    !w.WriteU64(this->cmd_get_time) ||
	    !w.WriteU64(this->cmd_set_time) ||
	    !w.WriteU64(this->cmd_autopoll) ||
	    !w.WriteU64(this->cmd_pram_read) ||
	    !w.WriteU64(this->cmd_pram_write) ||
	    !w.WriteU64(this->cmd_acked) ||
	    !w.WriteU64(this->cmd_bad_param) ||
	    !w.WriteU64(this->cmd_unknown) ||
	    !w.WriteU8(this->last_unknown_type) ||
	    !w.WriteU8(this->last_unknown_cmd) ||
	    !w.WriteU64(this->resets_latched) ||
	    !w.WriteU64(this->powerdowns_latched) ||
	    !w.WriteU8(this->warned) ||
	    !w.WriteU64(this->cmd_i2c) ||
	    !w.WriteU64(this->i2c_absent) ||
	    !w.WriteBytes(this->i2c_addrs, sizeof(this->i2c_addrs)) ||
	    !w.WriteI32(this->i2c_addr_count) ||
	    !w.WriteU64(this->sr_timer_arms) ||
	    !w.WriteU64(this->sr_timer_fires) ||
	    !w.WriteU64(this->sr_timer_reschedules) ||
	    !w.WriteU64(this->sr_shift_arms) ||
	    !w.WriteU64(this->sr_captures) ||
	    !w.WriteU64(this->sr_commits) ||
	    !w.WriteU64(this->sr_rx_bytes) ||
	    !w.WriteU64(this->autopoll_ticks) ||
	    !w.WriteU64(this->autopoll_skips) ||
	    !w.WriteU64(this->autopoll_skip_unbound) ||
	    !w.WriteU64(this->autopoll_skip_ier) ||
	    !w.WriteU64(this->autopoll_skip_off) ||
	    !w.WriteU64(this->autopoll_skip_busy) ||
	    !w.WriteU64(this->autopoll_skip_busy_state) ||
	    !w.WriteU64(this->autopoll_skip_busy_in) ||
	    !w.WriteU64(this->autopoll_skip_busy_treq) ||
	    !w.WriteU64(this->sr_reads_served) ||
	    !w.WriteU64(this->sr_reads_overread) ||
	    !w.WriteU64(this->sr_reads_nosched) ||
	    !w.WriteU64(this->sr_reads_notrx) ||
	    !w.WriteU64(this->busy_streak) ||
	    !w.WriteU64(this->stall_at_polls) ||
	    !w.WriteU64(this->stall_at_sr_reads) ||
	    !w.WriteU64(this->stall_at_served) ||
	    !w.WriteU64(this->stall_at_notrx) ||
	    !w.WriteI32(this->stall_reported) ||
	    !w.WriteU64(this->autopoll_skip_empty) ||
	    !w.WriteU64(this->cmd_set_auto_rate) ||
	    !w.WriteU64(this->autopoll_pkts) ||
	    !w.WriteU64(this->autopoll_polls) ||
	    !w.WriteU64(this->hle_adb_syncs) ||
	    !w.WriteU64(this->rx_tail_opens) ||
	    !w.WriteU64(this->rx_tail_closed_by_read) ||
	    !w.WriteU64(this->rx_tail_closed_by_tx) ||
	    !w.WriteU64(this->apoll_tail_checked) ||
	    !w.WriteU64(this->apoll_dequeue_in_tail) ||
	    !w.WriteU64(this->rx_byte0_stolen) ||
	    !w.WriteU64(this->apoll_retire_deferred) ||
	    !w.WriteU64(this->rx_attn_deferrals) ||
	    !w.WriteU64(this->rx_attn_raised_at_read) ||
	    !w.WriteU64(this->rx_attn_superseded) ||
	    !w.WriteU64(this->rx_attn_timeouts) ||
	    !w.WriteU64(this->test_tail_polls))
		return false;
	for (int i = 0; i < 8; ++i) {
		if (!w.WriteU64(this->rx_byte0_stolen_first_pkt[i]) ||
		    !w.WriteU64(this->apoll_in_tail_first_pkt[i]))
			return false;
	}
	return w.EndBlock();
}

bool CudaDevice::LoadState(DeviceStateReader &r)
{
	DeviceStateReader sub;
	if (!r.ReadBlock(kCudaStateTag, kCudaStateVersion, &sub))
		return false;

	CudaDevice tmp;
	memset(&tmp, 0, sizeof(tmp));
	int32_t in_count_v = 0, out_size_v = 0, out_pos_v = 0;
	int32_t i2c_addr_count_v = 0, stall_reported_v = 0;

	if (!sub.ReadU8(&tmp.sr) ||
	    !sub.ReadU8(&tmp.last_b) ||
	    !sub.ReadU8(&tmp.treq_asserted) ||
	    !sub.ReadU8(&tmp.sr_int_pending) ||
	    !sub.ReadI32(&in_count_v) ||
	    !sub.ReadBytes(tmp.in_buf, sizeof(tmp.in_buf)) ||
	    !sub.ReadI32(&out_size_v) ||
	    !sub.ReadI32(&out_pos_v) ||
	    !sub.ReadBytes(tmp.out_buf, sizeof(tmp.out_buf)) ||
	    !sub.ReadU8(&tmp.autopoll_on) ||
	    !sub.ReadU8(&tmp.autopoll_rate) ||
	    !sub.ReadU16(&tmp.device_list) ||
	    !sub.ReadU8(&tmp.file_server_flag) ||
	    !sub.ReadU32(&tmp.time_delta) ||
	    !sub.ReadBytes(tmp.pram, sizeof(tmp.pram)) ||
	    !sub.ReadBytes(tmp.mcu_ram, sizeof(tmp.mcu_ram)) ||
	    !sub.ReadU8(&tmp.sr_xfer_state) ||
	    !sub.ReadU8(&tmp.sr_transport_engaged) ||
	    !sub.ReadU8(&tmp.autopoll_index) ||
	    !sub.ReadU8(&tmp.sr_timer_passive) ||
	    !sub.ReadU8(&tmp.rx_tail_open) ||
	    !sub.ReadU8(&tmp.rx_tail_posted) ||
	    !sub.ReadU8(&tmp.sr_rx_latched) ||
	    !sub.ReadU8(&tmp.tail_attn_immediate) ||
	    !sub.ReadU8(&tmp.rx_attn_deferred) ||
	    !sub.ReadU32(&tmp.rx_attn_wait) ||
	    !sub.ReadU64(&tmp.orb_writes) ||
	    !sub.ReadU64(&tmp.sr_reads) ||
	    !sub.ReadU64(&tmp.sr_writes) ||
	    !sub.ReadU64(&tmp.syncs) ||
	    !sub.ReadU64(&tmp.bytes_in) ||
	    !sub.ReadU64(&tmp.bytes_out) ||
	    !sub.ReadU64(&tmp.packets) ||
	    !sub.ReadU64(&tmp.responses) ||
	    !sub.ReadU64(&tmp.in_overflows) ||
	    !sub.ReadU64(&tmp.cmd_adb) ||
	    !sub.ReadU64(&tmp.adb_absent) ||
	    !sub.ReadU64(&tmp.cmd_get_time) ||
	    !sub.ReadU64(&tmp.cmd_set_time) ||
	    !sub.ReadU64(&tmp.cmd_autopoll) ||
	    !sub.ReadU64(&tmp.cmd_pram_read) ||
	    !sub.ReadU64(&tmp.cmd_pram_write) ||
	    !sub.ReadU64(&tmp.cmd_acked) ||
	    !sub.ReadU64(&tmp.cmd_bad_param) ||
	    !sub.ReadU64(&tmp.cmd_unknown) ||
	    !sub.ReadU8(&tmp.last_unknown_type) ||
	    !sub.ReadU8(&tmp.last_unknown_cmd) ||
	    !sub.ReadU64(&tmp.resets_latched) ||
	    !sub.ReadU64(&tmp.powerdowns_latched) ||
	    !sub.ReadU8(&tmp.warned) ||
	    !sub.ReadU64(&tmp.cmd_i2c) ||
	    !sub.ReadU64(&tmp.i2c_absent) ||
	    !sub.ReadBytes(tmp.i2c_addrs, sizeof(tmp.i2c_addrs)) ||
	    !sub.ReadI32(&i2c_addr_count_v) ||
	    !sub.ReadU64(&tmp.sr_timer_arms) ||
	    !sub.ReadU64(&tmp.sr_timer_fires) ||
	    !sub.ReadU64(&tmp.sr_timer_reschedules) ||
	    !sub.ReadU64(&tmp.sr_shift_arms) ||
	    !sub.ReadU64(&tmp.sr_captures) ||
	    !sub.ReadU64(&tmp.sr_commits) ||
	    !sub.ReadU64(&tmp.sr_rx_bytes) ||
	    !sub.ReadU64(&tmp.autopoll_ticks) ||
	    !sub.ReadU64(&tmp.autopoll_skips) ||
	    !sub.ReadU64(&tmp.autopoll_skip_unbound) ||
	    !sub.ReadU64(&tmp.autopoll_skip_ier) ||
	    !sub.ReadU64(&tmp.autopoll_skip_off) ||
	    !sub.ReadU64(&tmp.autopoll_skip_busy) ||
	    !sub.ReadU64(&tmp.autopoll_skip_busy_state) ||
	    !sub.ReadU64(&tmp.autopoll_skip_busy_in) ||
	    !sub.ReadU64(&tmp.autopoll_skip_busy_treq) ||
	    !sub.ReadU64(&tmp.sr_reads_served) ||
	    !sub.ReadU64(&tmp.sr_reads_overread) ||
	    !sub.ReadU64(&tmp.sr_reads_nosched) ||
	    !sub.ReadU64(&tmp.sr_reads_notrx) ||
	    !sub.ReadU64(&tmp.busy_streak) ||
	    !sub.ReadU64(&tmp.stall_at_polls) ||
	    !sub.ReadU64(&tmp.stall_at_sr_reads) ||
	    !sub.ReadU64(&tmp.stall_at_served) ||
	    !sub.ReadU64(&tmp.stall_at_notrx) ||
	    !sub.ReadI32(&stall_reported_v) ||
	    !sub.ReadU64(&tmp.autopoll_skip_empty) ||
	    !sub.ReadU64(&tmp.cmd_set_auto_rate) ||
	    !sub.ReadU64(&tmp.autopoll_pkts) ||
	    !sub.ReadU64(&tmp.autopoll_polls) ||
	    !sub.ReadU64(&tmp.hle_adb_syncs) ||
	    !sub.ReadU64(&tmp.rx_tail_opens) ||
	    !sub.ReadU64(&tmp.rx_tail_closed_by_read) ||
	    !sub.ReadU64(&tmp.rx_tail_closed_by_tx) ||
	    !sub.ReadU64(&tmp.apoll_tail_checked) ||
	    !sub.ReadU64(&tmp.apoll_dequeue_in_tail) ||
	    !sub.ReadU64(&tmp.rx_byte0_stolen) ||
	    !sub.ReadU64(&tmp.apoll_retire_deferred) ||
	    !sub.ReadU64(&tmp.rx_attn_deferrals) ||
	    !sub.ReadU64(&tmp.rx_attn_raised_at_read) ||
	    !sub.ReadU64(&tmp.rx_attn_superseded) ||
	    !sub.ReadU64(&tmp.rx_attn_timeouts) ||
	    !sub.ReadU64(&tmp.test_tail_polls))
		return false;
	for (int i = 0; i < 8; ++i) {
		if (!sub.ReadU64(&tmp.rx_byte0_stolen_first_pkt[i]) ||
		    !sub.ReadU64(&tmp.apoll_in_tail_first_pkt[i]))
			return false;
	}
	if (!sub.ExpectEOF())
		return false;

	if (in_count_v < 0 || in_count_v > CUDA_IN_BUF_SIZE ||
	    out_size_v < 0 || out_size_v > CUDA_OUT_BUF_SIZE ||
	    out_pos_v < 0 || out_pos_v > out_size_v ||
	    i2c_addr_count_v < 0 || i2c_addr_count_v > 16 ||
	    tmp.sr_xfer_state > CUDA_SR_RX)
		return false;

	tmp.in_count = in_count_v;
	tmp.out_size = out_size_v;
	tmp.out_pos = out_pos_v;
	tmp.i2c_addr_count = i2c_addr_count_v;
	tmp.stall_reported = stall_reported_v;

	/* Preserve all wired host callbacks and injected services across restore. */
	tmp.now_mac = this->now_mac;
	tmp.now_opaque = this->now_opaque;
	tmp.adb_fn = this->adb_fn;
	tmp.adb_opaque = this->adb_opaque;
	tmp.sr_schedule = this->sr_schedule;
	tmp.sr_sched_opaque = this->sr_sched_opaque;
	tmp.sr_latch = this->sr_latch;
	tmp.sr_via_opaque = this->sr_via_opaque;
	tmp.sr_ier_ready = this->sr_ier_ready;
	tmp.sr_via_state = this->sr_via_state;
	tmp.system_control_fn = this->system_control_fn;
	tmp.system_control_opaque = this->system_control_opaque;
	tmp.warn_what = NULL;

	*this = tmp;

	/* Single timer ownership: re-arm SR delivery timer if pending and bound. */
	if (this->sr_int_pending && this->sr_schedule &&
	    (!this->sr_timer_passive || this->sr_xfer_state == CUDA_SR_RX)) {
		this->sr_schedule(this->sr_sched_opaque, CUDA_SR_DELAY_NS,
		                  cuda_sr_timer_fire, this);
	}
	return true;
}
