/*
 *  dev_cuda.h - Cuda (Apple MCU) protocol state machine + command dispatcher
 *  (Machine Layer M3b Wave 1, Task 1).  Pure module: NOT an MMIO device — it sits
 *  behind the VIA 6522's shift-register/port-B surface via narrow seam functions
 *  (Task 3 binds it with VIABindCuda; this module has no VIA dependency).
 *
 *  PROVENANCE: the handshake engine and command framing are adapted from QEMU
 *  (MIT; notice in the top-level COPYRIGHT file).  DingusPPC (GPL-3.0) was a
 *  behavioural reference only.  Protocol constants and register values shared
 *  with both are hardware facts.  Sources:
 *    - QEMU hw/misc/macio/cuda.c + include/hw/misc/macio/cuda.h
 *      @ de5d8bfd6105d3dd3ae668df9762df244a6d1506 (cuda_update() handshake/sync
 *      semantics, command table, packet/error framing, RTC offset model)
 *    - DingusPPC devices/common/viacuda.cpp + viacuda.h
 *      @ 92bb6d10549529f9f4031a85c2bc136149535bdc (PRAM/MCU_MEM commands,
 *      GET_AUTOPOLL_RATE/GET_DEVICE_BITMAP, error codes, end-of-transaction
 *      discard semantics)
 *
 *  Handshake lines (M3b plan rev 2, BINDING C3 — donor study §3.2 prose was wrong;
 *  ROM-verified + boot polarity probe 2026-06-11):
 *    ORB bit 3 = TREQ  (Cuda -> host, INPUT to host)   } all
 *    ORB bit 4 = TACK / BYTEACK (host output)          } active
 *    ORB bit 5 = TIP   (host output)                   } LOW
 *    Observed DDRB = 0x30 (bits 4/5 outputs, bit 3 input).
 *
 *  Seam contract (C1/C2/M4/M6):
 *    - The VIA derives ORB bit 3 from Cuda state on EVERY ORB read
 *      (CudaDeriveORB) — never echoes a stored bit 3 (the ROM does RMW on ORB).
 *    - Command processing is SYNCHRONOUS at packet commit (TIP negated with
 *      captured bytes): the response is queued and TREQ asserted before
 *      CudaORBWritten returns.
 *    - All seam calls run under the VIA's bus region lock; this module is
 *      lock-free and NEVER takes locks or calls locked_call (M6). "Raise/clear
 *      IFR.2" is communicated back via CUDA_SEAM_* return flags — the VIA owns
 *      the IFR.  Raise delivery is DEFERRED (CV-10): mutators latch
 *      sr_int_pending but return no raise; CudaSettle — called from the VIA's
 *      R_IFR read path ONLY — is the single delivery point, consume-once (no
 *      double-raise).  SR accesses clear the latched IFR.2 but never consume
 *      an undelivered pending raise.
 *    - §2g: no stdio, no malloc on any seam path (fault-thread reachable).
 *      Unknown commands latch a one-shot warning (CudaTakePendingWarning),
 *      same pattern as the VIA's cuda_touch loud stub.
 *
 *  Timing (m10, revised by CV-10 and #336): the device supports both lazy IFR
 *  settlement and EventScheduler one-shots. NewWorld production binds the
 *  20 us completion scheduler by default so solicited ROM Cuda traffic and
 *  interrupt-driven waits complete; Classic remains lazy unless explicitly
 *  enabled. State transitions remain synchronous inside the seam call except
 *  SR-int delivery. m10's original claim that QEMU's 20 us SR_INT delay
 *  ("MacOS 9 is racy", cuda.h) cannot matter on a poll-only profile was WRONG:
 *  ROM 9.0.1's startup sync (68k @ 0x9584) reads SR between the TACK-negate
 *  edge and its 15000-budget IFR.2 wait — eager delivery lets that SR read
 *  clear the int before the wait starts, and the boot parks at 0x9754
 *  (M3b Wave-1 acceptance root cause).  Deferred-to-IFR-read delivery is the
 *  deterministic lazy equivalent of QEMU's delay.  The byte timing constants
 *  (71/88/61/13 us, donor study §3.2) remain unmodeled.
 *
 *  RTC (m8): GET_TIME returns Mac-epoch (1904) seconds in the LOCAL-time
 *  convention of macos_util.cpp:TimeToMacTime().  The time source is an
 *  injected callback so the module stays clock-free and testable; prod binds
 *  a wrapper that returns TimeToMacTime(time(NULL)).  SET_TIME keeps a delta
 *  against the injected source (QEMU tick_offset model).
 *
 *  PRAM (m9): 256-byte in-memory zero-init scratch.  READ_PRAM/READ_MCU_MEM
 *  replies are well-formed FULL-LENGTH (addr..0xFF) — the ROM caches all 256
 *  bytes at init and malformed short replies wedge its read loop.  Persistence
 *  is M4's NVRAM scope (deliberate dual-PRAM window until then; see M3b Task 5).
 *
 *  ADB packets route through an injected handler (no compile-time dependency on
 *  adb_stub.h — Task 2 builds in parallel; Task 3 binds the real stub).
 *  Reply framing (QEMU cuda_receive_packet_from_host + M3b pinned encodings):
 *    success -> [ADB_PACKET, 0x00, cmd, data...]
 *    absent  -> [ADB_PACKET, 0x02, cmd]            (timeout status, no data)
 *  Autopoll-generated packets carry status flag 0x40 ("polled data", both
 *  oracles) and are emitted only for fresh Talk-R0 data; an idle poll stays
 *  silent (CV-4).  ONE_SECOND_MODE is deliberately absent (plan m2);
 *  it lands in cmd_unknown telemetry if the boot asks for it.
 */

#ifndef DEV_CUDA_H
#define DEV_CUDA_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>   // FILE* for CudaDumpPacketTrace (diagnostic dump only)

// ORB handshake bits (active-LOW; C3-corrected assignments)
#define CUDA_TREQ 0x08
#define CUDA_TACK 0x10
#define CUDA_TIP  0x20

// Packet types (1st byte of every host<->Cuda packet)
#define CUDA_PKT_ADB    0
#define CUDA_PKT_PSEUDO 1
#define CUDA_PKT_ERROR  2

// Error codes (2nd byte of an ERROR packet; DingusPPC viacuda.h values 1-4,
// QEMU cuda_receive_packet "bad parameters" = 5 for its strict-arg commands)
#define CUDA_ERR_BAD_PKT   1
#define CUDA_ERR_BAD_CMD   2
#define CUDA_ERR_BAD_SIZE  3
#define CUDA_ERR_BAD_PAR   4
#define CUDA_ERR_BAD_ARGS  5
// DingusPPC viacuda.h names the same value CUDA_ERR_I2C ("invalid I2C data or
// no acknowledge") — identical on the wire, kept distinct for readability.
#define CUDA_ERR_I2C       5

// Pseudo commands (2nd byte of a PSEUDO packet; QEMU cuda.h constants)
#define CUDA_CMD_AUTOPOLL          0x01
#define CUDA_CMD_READ_MCU_MEM      0x02
#define CUDA_CMD_GET_TIME          0x03
#define CUDA_CMD_READ_PRAM         0x07
#define CUDA_CMD_WRITE_MCU_MEM     0x08
#define CUDA_CMD_SET_TIME          0x09
#define CUDA_CMD_POWERDOWN         0x0A
#define CUDA_CMD_WRITE_PRAM        0x0C
#define CUDA_CMD_RESET_SYSTEM      0x11
#define CUDA_CMD_FILE_SERVER_FLAG  0x13
#define CUDA_CMD_SET_AUTO_RATE     0x14
#define CUDA_CMD_GET_AUTO_RATE     0x16
#define CUDA_CMD_SET_DEVICE_LIST   0x19
#define CUDA_CMD_GET_DEVICE_LIST   0x1A
#define CUDA_CMD_SET_POWER_MESSAGES 0x21
// I2C pseudo commands (DingusPPC viacuda.h; QEMU does NOT implement them):
//   READ_WRITE_I2C: [01 22 addr data...], addr = (7-bit dev addr << 1) | RW
//     (1 = read).
//   COMB_FMT_I2C:   [01 25 dev_addr sub_addr dev_addr1 data...]; dev_addr and
//     dev_addr1 must match in bits 7:1 (the live 9.0.1 boot issues this once
//     per I2C probe cycle).
// No I2C devices are modeled (M3b stop-rule) — every transaction answers
// "Unsupported I2C device" (error 5, DingusPPC's start_transaction-failed
// path); the probe map (i2c_addrs) records what the boot asked for.
#define CUDA_CMD_READ_WRITE_I2C    0x22
#define CUDA_CMD_COMB_FMT_I2C      0x25

#define CUDA_PRAM_SIZE 256
// MCU memory map (DingusPPC): PRAM window 0x100..0x1FF, Cuda FW ROM at 0xF00+.
#define CUDA_MCU_PRAM_START 0x100
#define CUDA_MCU_ROM_START  0xF00

#define CUDA_IN_BUF_SIZE  264   // host->Cuda packet (WRITE_PRAM worst case: 4+256)
#define CUDA_OUT_BUF_SIZE 264   // Cuda->host response (READ_PRAM: 3+256)

// Seam return flags: the VIA (which owns the IFR) must apply these on return.
enum {
	CUDA_SEAM_NONE         = 0,
	CUDA_SEAM_CLEAR_SR_INT = 1,   // clear IFR bit 2 (SR access, M4)
	CUDA_SEAM_RAISE_SR_INT = 2,   // set IFR bit 2 (shift complete / attention)
};

// --- S4 timer-delayed SR-int delivery seam (Operation NewSheep) -----------------
// Independent implementation of the interrupt-delivery behaviour that DingusPPC's
// ViaCuda models (devices/common/viacuda.cpp @ b2660e29201730efc2179a43ec6a0a5fb22ad120;
// GPL-3.0, consulted as a behavioural reference only, no code copied).  Its model:
//   assert_sr_int()  -> sets VIA IFR.SR
//   schedule_sr_int(timeout_ns) -> posts a one-shot that LATER raises the SR int
//   update_irq()     -> IRQ asserted iff IFR & IER & 0x7F != 0 (the IFR&IER gate our
//                       via_update_irq already implements)
// The lazy-only CudaSettle model (delivery on the guest's IFR read) was M14's wall:
// the NewWorld NK enables IER.SR and waits for an INTERRUPT-driven SR int — it does
// NOT poll IFR — so the latched sr_int_pending was never converted to IFR.SR (65,539
// IER reads vs 2 IFR reads; M14-FINDINGS §3/§4b). This seam gives the same behaviour
// as DingusPPC's schedule_sr_int: each Cuda edge that latches sr_int_pending arms a one-shot
// CUDA_SR_DELAY_NS later; the callback delivers IFR.SR via the VIA latch callback,
// independent of any guest IFR read. The 20µs delay matches QEMU's cuda_delay_set_sr_int
// (sr_delay_ns) and preserves CV-10 (the int lands AFTER the guest's follow-up SR read).
//
// Live-verified: NewWorld binds this seam by default; NS_CUDA_SR_TIMER=0 is the
// recovery A/B. Classic remains unbound/lazy unless explicitly enabled.
// dev_cuda stays lock-free (§2g):
// the scheduling adapter (prod: main_unix) is responsible for running the delivery
// callback under the VIA bus region lock, exactly like the VIA's own timer_arm.
#define CUDA_SR_DELAY_NS 20000u   // QEMU cuda.h sr_delay_ns; DingusPPC schedule_sr_int

// Preserved bound TX shortcut: SR writes capture command bytes; ACR.4
// turnaround commits them. This does not require TIP to stay high. Active RX latches bytes on TIP/TACK edges,
// and SR reads acknowledge the stored latch without consuming queued bytes.
// Passive Classic/HLE delivery retains the historical read-driven RX contract.
#define CUDA_SR_IDLE 0
#define CUDA_SR_TX   1   // host shifting a command out to Cuda (ACR.4 set)
#define CUDA_SR_RX   2   // Cuda shifting a response in to host (ACR.4 clear)

// Schedule a one-shot `delay_ns` in the future that invokes cb(cb_opaque). Prod wraps
// EventScheduler::schedule_in (+ locked_call); tests inject a fake scheduler.
typedef void (*CudaScheduleFn)(void *sched_opaque, uint64_t delay_ns,
                               void (*cb)(void *), void *cb_opaque);
// Set the given IFR bits on the bound VIA and recompute its IRQ summary output.
// Prod binds VIALatchIFRBits; runs under the VIA region lock (via the adapter).
typedef void (*CudaLatchFn)(void *via_opaque, uint8_t ifr_bits);
// Query whether the guest has enabled the SR interrupt in IER (bit 2).  Prod binds
// a VIA accessor.  When bound and the one-shot fires with IER.SR still DISABLED, the
// timer RESCHEDULES instead of delivering (M14 Smoke H "reschedule-until-IER.SR"):
// latching IFR.SR before the guest enables it lets the guest's follow-up SR read
// clear it, losing the int (the ROM 0x9584 sync ordering).  NULL => always ready
// (byte-identical to the pre-reschedule model; the unit-test fake leaves it NULL).
typedef int (*CudaIERReadyFn)(void *via_opaque);
/* #1128: format the bound VIA's interrupt/shift-register state into buf, for the
 * one-shot stall report. Kept as a hook rather than a direct call because the VIA
 * header already includes this one, so calling into it from here would be circular.
 * The implementation must be read-only -- in particular it must not read IFR
 * through the guest-visible path, because that settles Cuda and would change the
 * very state the report exists to observe. */
typedef size_t (*CudaVIAStateFn)(void *via_opaque, char *buf, size_t buflen);

// ADB handler (Task 2's adb_stub binds here in Task 3; tests bind a mock).
// cmd byte = [addr:4][cmd:2][reg:2]; listen_data/listen_len = Listen payload.
// Fills reply[] with DATA bytes only (no Cuda framing).  Returns:
//   >=0  data length (0 = success, no data)
//   -1   no device at address (framed as timeout status 0x02)
typedef int (*CudaADBHandler)(void *opaque, uint8_t cmd,
                              const uint8_t *listen_data, int listen_len,
                              uint8_t *reply, int reply_max);

// System-control notification for valid RESET_SYSTEM / POWERDOWN commands.
// The Cuda seam invokes this synchronously under the VIA bus-region lock, after
// response framing and telemetry have been committed.  Implementations must be
// lock-free and nonblocking (for example, latch an atomic host-exit request).
// NULL leaves the historical acknowledge + telemetry behavior intact.
typedef void (*CudaSystemControlHandler)(void *opaque, uint8_t command);

class DeviceStateWriter;
class DeviceStateReader;

struct CudaDevice {
	// --- handshake state ---
	uint8_t  sr;             // shift-register byte in flight (the VIA forwards SR
	                         // accesses here; its own stored sr goes unused)
	uint8_t  last_b;         // last host-written ORB image (TACK/TIP bits)
	uint8_t  treq_asserted;  // 1 => TREQ low => derived ORB bit 3 reads 0
	uint8_t  sr_int_pending; // consume-once raise latch; delivered ONLY by
	                         // CudaSettle on the IFR-read surface (CV-10)
	// --- host->Cuda packet capture ---
	uint8_t  in_buf[CUDA_IN_BUF_SIZE];
	int      in_count;
	// --- Cuda->host response ---
	uint8_t  out_buf[CUDA_OUT_BUF_SIZE];
	int      out_size, out_pos;
	// --- device state ---
	uint8_t  autopoll_on;
	uint8_t  autopoll_rate;      // ms (default 11, DingusPPC)
	uint16_t device_list;        // ADB autopoll device bitmap
	uint8_t  file_server_flag;
	uint32_t time_delta;         // SET_TIME adjustment vs injected now_mac
	uint8_t  pram[CUDA_PRAM_SIZE];
	// --- injected services ---
	uint32_t (*now_mac)(void *opaque);   // Mac-epoch LOCAL seconds (m8); may be NULL
	void     *now_opaque;
	CudaADBHandler adb_fn;               // may be NULL (=> all devices absent)
	void     *adb_opaque;
	// --- telemetry (plain counters; §2g capture-only) ---
	uint64_t orb_writes, sr_reads, sr_writes;
	uint64_t syncs;              // TACK-toggle attention sequences answered
	uint64_t bytes_in, bytes_out;
	uint64_t packets, responses;
	uint64_t in_overflows;       // host packet exceeded in_buf (bytes dropped)
	uint64_t cmd_adb, adb_absent;
	uint64_t cmd_get_time, cmd_set_time, cmd_autopoll;
	uint64_t cmd_pram_read, cmd_pram_write;
	uint64_t cmd_acked;          // other known commands acked (file server etc.)
	uint64_t cmd_bad_param;      // known command, wrong arg count/value
	uint64_t cmd_unknown;        // unknown pseudo command / packet type
	uint8_t  last_unknown_type;  // packet type of the most recent unknown
	uint8_t  last_unknown_cmd;   // command byte of the most recent unknown
	uint64_t resets_latched, powerdowns_latched;   // loud-log + optional notification
	// warning latch (unknown command / RESET / POWERDOWN; §2g latch-if-empty:
	// one pending at a time, taking it re-arms — VIATakePendingWarning pattern)
	uint8_t  warned;             // any warning ever latched (telemetry)
	const char *warn_what;       // static string, pending until taken
	// --- I2C telemetry (APPENDED LAST per the struct-layout rule: dev_cuda.h
	// is included by main_unix/sheepshaver_glue/dev_via6522 and the Unix build
	// has no header dep tracking — mid-struct inserts shift offsets in stale
	// .o files; see the 4e544aff review + the powerdowns=6114308096 incident) ---
	uint64_t cmd_i2c;            // READ_WRITE_I2C/COMB_FMT_I2C transactions
	uint64_t i2c_absent;         // ... answered "no such device" (currently all)
	// capture-only probe map (§2g telemetry): distinct raw I2C addr bytes seen.
	// Saturates at 16 — a sweep wider than that drops the tail (the stats line
	// shows what fit, not necessarily every probed address).
	uint8_t  i2c_addrs[16];
	int      i2c_addr_count;
	// MCU internal RAM 0x00..0xFF (APPENDED LAST per the struct-layout rule).
	// The 9.0.1 boot's probe cycle does READ_MCU_MEM 0x00A1 / WRITE / re-read
	// every cycle (NS_CUDA_TRACE evidence) — empty replies for sub-0x100
	// addresses were the probe-cycle loop-ender (the "boot never reads them"
	// assumption falsified).  Zero-init; distinct from the PRAM array.
	uint8_t  mcu_ram[256];
	// --- S4 timer-delayed SR-int delivery (APPENDED LAST; gated, default unbound
	// = lazy-only byte-identical).  See the seam contract above + CudaBindTimerDelivery. ---
	CudaScheduleFn sr_schedule;     // NULL => lazy-only (CudaSettle on IFR read)
	void          *sr_sched_opaque;
	CudaLatchFn    sr_latch;        // sets IFR bits + recomputes the VIA IRQ summary
	void          *sr_via_opaque;
	uint64_t       sr_timer_arms;   // telemetry: one-shots scheduled
	uint64_t       sr_timer_fires;  // telemetry: timer deliveries that raised IFR.SR
	// --- reschedule-until-IER.SR + 6522 shift-out-complete arming (APPENDED LAST
	// per the struct-layout rule; all gated behind CudaBindTimerDelivery binding) ---
	CudaIERReadyFn sr_ier_ready;    // NULL => always ready (no reschedule gate)
	CudaVIAStateFn sr_via_state;    // NULL => stall report omits the VIA half
	uint64_t       sr_timer_reschedules;  // telemetry: fires deferred (IER.SR off)
	uint64_t       sr_shift_arms;   // telemetry: SR-write-in-shift-out-mode arms
	// --- s381 shift-register transport (APPENDED LAST per the struct-layout rule;
	// all gated behind the timer-seam binding, so unbound => byte-identical). ---
	uint8_t  sr_xfer_state;         // CUDA_SR_IDLE / _TX / _RX
	uint8_t  sr_transport_engaged;  // latched once the first shift-out byte is seen;
	                                // selects the bound TX/RX phase engine
	uint64_t sr_captures;           // telemetry: command bytes captured via shift-out
	uint64_t sr_commits;            // telemetry: packets committed at the ACR turnaround
	uint64_t sr_rx_bytes;           // telemetry: response bytes served via shift-in
	// --- #317/#334 data-driven ADB autopoll (APPENDED LAST) ---
	uint64_t autopoll_ticks;        // telemetry: legacy name; non-empty reports delivered
	uint64_t autopoll_skips;        // telemetry: poll opportunities that emitted no packet
	// Split of autopoll_skips by REASON. The aggregate is unattributable on its
	// own: "no device had data" is the normal idle case, while a transport-busy
	// stall is a real service limit, and the two were previously indistinguishable
	// (transport-busy was not counted at all).
	uint64_t autopoll_skip_unbound; // SR seam not bound yet
	uint64_t autopoll_skip_ier;     // guest has not enabled the SR interrupt
	uint64_t autopoll_skip_off;     // guest has not enabled autopoll
	uint64_t autopoll_skip_busy;    // transport not clear (guest has not drained)
	/* #1126/#1128: which of the three busy conditions held. The aggregate cannot
	 * distinguish "a transfer is mid-flight" from "the guest never took TREQ down",
	 * and those have different producers; a frozen-cursor run shows a posted packet
	 * with zero bytes read, so the distinction is the next question, not a detail. */
	uint64_t autopoll_skip_busy_state;   // sr_xfer_state != CUDA_SR_IDLE
	uint64_t autopoll_skip_busy_in;      // in_count != 0
	uint64_t autopoll_skip_busy_treq;    // treq_asserted
	/* #1126/#1128 stall onset. A frozen run ends with a polled-data packet posted,
	 * TREQ held and out_pos stuck at 0, while the guest's SR interrupt is enabled
	 * the whole time. Two very different defects produce that: the interrupt never
	 * reaches the guest, or the guest takes it and our handshake never serves the
	 * byte. Latching sr_reads at the moment the transport wedges separates them
	 * without coupling this device to the VIA -- if the guest reads SR after the
	 * stall began, it is running its service routine and the fault is on our side
	 * of the handshake; if that count never moves again, the interrupt is not being
	 * delivered. Recorded once per run. */
	/* #1128: what each guest SR read actually did. "The guest still reads SR while
	 * the transport is wedged" is ambiguous on its own -- the read may have served a
	 * byte of a later packet that then wedged again. Splitting the outcomes says
	 * which, and a read that reaches neither service branch is our defect rather
	 * than the guest's, because the RX path is gated on sr_schedule and on the
	 * transfer state and silently degrades to a plain stored-sr read. */
	uint64_t sr_reads_served;      // active: fresh latch read; passive: queue pop
	uint64_t sr_reads_overread;    // RX but the response was already exhausted
	uint64_t sr_reads_nosched;     // no schedule hook: RX service impossible
	uint64_t sr_reads_notrx;       // transfer state was not RX at the read
	uint64_t busy_streak;          // consecutive busy skips, reset by any progress
	uint64_t stall_at_polls;       // autopoll_polls when the wedge was declared
	uint64_t stall_at_sr_reads;    // sr_reads at that moment
	uint64_t stall_at_served;      // sr_reads_served at that moment
	uint64_t stall_at_notrx;       // sr_reads_notrx at that moment
	int      stall_reported;
	uint64_t autopoll_skip_empty;   // polled every enabled address, none had data
	uint64_t cmd_set_auto_rate;     // times the GUEST programmed the autopoll rate
	// --- #334 Cuda autopoll RX packets (APPENDED LAST
	// per the struct-layout rule: dev_cuda.h has no header dep tracking in the Unix
	// build, so mid-struct inserts shift offsets in stale .o files) ---
	uint64_t autopoll_pkts;         // unsolicited RX packets queued+delivered
	uint8_t  autopoll_index;        // next ADB address to scan (round-robin)
	uint64_t autopoll_polls;        // telemetry: Talk-R0 device polls attempted
	uint8_t  sr_timer_passive;      // bound for autopoll RX only; solicited traffic
	                                // keeps the historical lazy transport
	// --- #334 classic-HLE state boundary (APPENDED LAST) ---
	uint64_t hle_adb_syncs;         // HLE enumeration state changes consumed
	// --- #336 native system-control notification (APPENDED LAST per the
	// stale-.o struct-layout rule; callback must be lock-free/nonblocking) ---
	CudaSystemControlHandler system_control_fn;
	void                    *system_control_opaque;
	// --- #2565 post-last-byte tail witness (APPENDED LAST per the stale-.o
	// struct-layout rule). Observation only: nothing here is read by any
	// decision, so behaviour is unchanged.
	//
	// Passive Classic/HLE behavior: CudaSRRead drops to IDLE when the last byte is
	// served, but the v02.28 ROM is still inside that receive transaction: it
	// waits for the final SR completion and then makes one more SR read
	// (0x500092c6 tst.b $1400(a1)) before retiring the request and running the
	// completion. CudaAutopollTick's busy gate does not see that tail, so with a
	// backlog it can post packet N+1 inside it; the ROM's tail read would then
	// pop N+1's first byte (#2565 L2). Plainly: a key edge can be counted as
	// "delivered" and still never reach the guest's KeyMap.
	//
	// Active edge RX instead opens its tail at the completed TIP-negate edge;
	// a queued next packet cannot be popped by the old tail read without an edge.
	// The passive tail is "open" from the last served RX byte until the next SR read
	// that finds the transport idle (or a TX start). What these counters do NOT
	// establish: that the read closing the tail, or the read counted as a steal,
	// came from 0x500092c6 -- the device cannot see the guest PC. A steal is a
	// read of byte 0 of a packet that was posted while the tail was open; if the
	// ROM ever skipped its tail read, the ISR's own first read would be counted
	// here too. tail_opens == closed_by_read + closed_by_tx + stolen + (open now)
	// is the liveness/conservation check that the tail model matched the run.
	uint8_t  rx_tail_open;           // last RX byte served, tail read not yet seen
	uint8_t  rx_tail_posted;         // current RX packet was posted with the tail open
	uint64_t rx_tail_opens;          // tails opened (one per fully served RX packet)
	uint64_t rx_tail_closed_by_read; // closed by an idle SR read (the expected path)
	uint64_t rx_tail_closed_by_tx;   // closed by a command shift-out starting (active
	                                 // timer binding only; passive skips shift-out)
	uint64_t apoll_tail_checked;     // autopoll posts examined (liveness: checked=)
	uint64_t apoll_dequeue_in_tail;  // autopoll posts made while the tail was open
	uint64_t rx_byte0_stolen;        // byte 0 of such a post served while still in tail
	uint64_t rx_byte0_stolen_first_pkt[8]; // autopoll_pkts ordinals of the first 8 steals
	uint64_t apoll_in_tail_first_pkt[8];   // autopoll_pkts ordinals of the first 8 in-tail posts
	// --- #2565 retire hold (APPENDED LAST, stale-.o rule). Polls withheld by
	// CudaAutopollTickGated because the bridge saw the previous report's request
	// still unretired; printed as [CUDA-TAIL] deferred=. Counts only idle-transport
	// holds: a hold on a busy transport is the ordinary busy skip.
	uint64_t apoll_retire_deferred;
	// Active RX telemetry only: a freshly edge-loaded latch has not been read.
	// Appended to preserve offsets; never gates an edge or packet byte.
	uint8_t sr_rx_latched;
	// --- #2959 deferred attention (APPENDED LAST, stale-.o rule). Active edge RX
	// only. An autopoll packet posted while the previous packet's tail is open has
	// its IFR.SR announcement held until the SR read that closes that tail, so the
	// guest's acknowledging read cannot erase it. Full WHY at CudaAutopollTickGated.
	// tail_attn_immediate: 1 restores the pre-#2959 immediate latch (A/B and unit
	// negative controls). NS_CUDA_TAIL_ATTN=0 does the same process-wide (read once
	// in dev_cuda.cpp). CudaReset leaves it 0 = the corrected default.
	uint8_t  tail_attn_immediate;
	uint8_t  rx_attn_deferred;        // a posted packet's IFR.SR is waiting for the tail read
	uint32_t rx_attn_wait;            // busy ticks spent waiting (bounded backstop)
	uint64_t rx_attn_deferrals;       // posts whose announcement was deferred
	uint64_t rx_attn_raised_at_read;  // ...and raised when the tail read arrived
	uint64_t rx_attn_superseded;      // ...guest started the packet first (edge latched)
	uint64_t rx_attn_timeouts;        // ...raised by the backstop (tail read never came)
	uint64_t test_tail_polls;         // NS_CUDA_TEST_TAIL_POST forced polls (test knob)

	bool SaveState(DeviceStateWriter &w) const;
	bool LoadState(DeviceStateReader &r);
};

// #2959 backstop: busy autopoll ticks (~11 ms each) a deferred announcement waits
// for the tail read before it is raised anyway. The v02.28 ROM makes the tail read
// a few instructions after its end-of-transfer IFR poll, so this only fires for a
// guest that never reads SR after a receive; then it restores the old behaviour.
enum { CUDA_TAIL_ATTN_BOUND = 32 };

extern void CudaReset(CudaDevice *c,
                      uint32_t (*now_mac)(void *opaque), void *now_opaque);
extern uint32_t CudaCurrentMacTime(CudaDevice *c);
extern void CudaBindADB(CudaDevice *c, CudaADBHandler fn, void *opaque);

// Bind the optional RESET_SYSTEM / POWERDOWN notification seam. Passing NULL
// unbinds it. CudaReset clears the binding; callers must explicitly rebind
// after reset, like the other injected services.
extern void CudaBindSystemControl(CudaDevice *c,
                                  CudaSystemControlHandler fn, void *opaque);

/* #317/#334: poll for ONE pending ADB report and, when data exists, deliver it
 * as an unsolicited Cuda RX transaction. Called at ~60Hz from the host tick
 * under the VIA region lock.
 * Requires the guest to have enabled Cuda autopoll and VIA IER.SR, an idle
 * transport, and the timer seam bound.
 *
 * A tick polls the enabled ADB device mask round-robin. Fresh
 * Talk-R0 data becomes a real unsolicited RX packet and the guest's normal
 * receive handshake shifts it in, exactly like a solicited response (active
 * ORB-edge latching; passive SR-read delivery). No device data means no packet and no interrupt, matching the oracle.
 * This code never invents a zero-delta report or raises a bare SR interrupt. */
extern void CudaAutopollTick(CudaDevice *c);
// #2565: CudaAutopollTick with the NewWorld bridge's retire hold (see
// adb_retire_gate.h). retire_hold != 0 withholds the poll on an idle transport
// (no adb_fn call, so nothing is dequeued) and returns 1; a busy transport skips
// exactly as CudaAutopollTick does and returns 0. CudaAutopollTick(c) is
// CudaAutopollTickGated(c, 0).
extern int CudaAutopollTickGated(CudaDevice *c, int retire_hold);

/*
 * Synchronize the Cuda state whose authentic guest producer is inside the ROM
 * ADB manager replaced by SheepShaver's classic ADB HLE. This is deliberately
 * device-internal: it queues no response, asserts no handshake/interrupt, and
 * does not increment guest-command telemetry. Disabled restores the hardware
 * reset mask; enabled uses the HLE's live enumerated device bitmap.
 */
extern void CudaSyncADBFromHLE(CudaDevice *c, int enabled, uint16_t device_list);

// S4: bind the timer-delayed SR-int delivery seam (NewWorld production binds
// by default; an unbound device retains the lazy CudaSettle fallback).
// schedule/sched_opaque post one-shots; latch/via_opaque deliver IFR.SR on fire.
// Pass NULLs (or never call) to keep the byte-identical lazy CudaSettle path.
extern void CudaBindTimerDelivery(CudaDevice *c,
                                  CudaScheduleFn schedule, void *sched_opaque,
                                  CudaLatchFn latch, void *via_opaque);

// A passive timer binding leaves the historical solicited/lazy Cuda transport
// untouched and activates one-shots only while an unsolicited RX packet is live.
// Used when only the HLE autopoll lane needs scheduling; an active
// NS_CUDA_SR_TIMER binding applies to every transfer.
extern void CudaSetTimerDeliveryPassive(CudaDevice *c, int passive);

// S4: bind the reschedule-until-IER.SR gate (optional; pairs with the timer seam).
// When bound, a one-shot that fires while IER.SR is disabled reschedules instead of
// delivering (M14 Smoke H).  Unbound => the timer delivers unconditionally.
extern void CudaBindIERReady(CudaDevice *c, CudaIERReadyFn ready);
extern void CudaBindVIAState(CudaDevice *c, CudaVIAStateFn fn);

// S4: model the 6522 shift-register-out completion.  The VIA calls this when the
// guest writes SR while ACR is in shift-OUT mode (ACR.4): the byte shifts out over
// ~8 clocks and IFR.SR latches on completion.  The ROM send routine at 0x50009c50
// writes SR then polls IFR.2 with the ORB handshake bits at idle (no Cuda edge, so
// CudaORBWritten never arms) — this is the missing shift-complete arm.  No-op unless
// the timer seam is bound (gated: byte-identical when unbound / NS_CUDA_SR_TIMER off).
extern void CudaSRShiftOutStarted(CudaDevice *c);

// s381: model the ACR shift-direction write.  The VIA calls this on every ACR
// write when a Cuda is bound.  Clearing ACR.4 (shift-out -> shift-in) while a
// command has been shifted out is the driver's SEND->RECEIVE turnaround (ISR
// 0x50009e22 / polled 0x50009cae): commit the captured command, run it, queue
// the response, and arm IFR.2 for receive attention before the first RX edge.
// No-op unless the timer seam is bound (gated: byte-identical when unbound / NS_CUDA_SR_TIMER off).
extern void CudaACRWritten(CudaDevice *c, uint8_t acr);

// --- VIA seam entry points (all run under the VIA's region lock) -------------

// Host wrote ORB.  orb = full written byte (bits 4/5 = TACK/TIP), acr = current
// ACR (bit 4 = shift direction: 1 = host->Cuda).  Edge-triggered: byte capture /
// load on TACK/TIP transitions; packet commit + synchronous command processing
// when TIP negates with captured bytes (C2).  Always returns CUDA_SEAM_NONE —
// raises are deferred to CudaSettle (CV-10).
extern uint8_t CudaORBWritten(CudaDevice *c, uint8_t orb, uint8_t acr);

// Host wrote / read the shift register.  Both clear the LATCHED IFR.2 (M4) —
// flags say so — but never an undelivered pending raise (CV-10).
extern uint8_t CudaSRWritten(CudaDevice *c, uint8_t value);
extern uint8_t CudaSRRead(CudaDevice *c, uint8_t *value);

// Derive the ORB value the host must read: stored_orb with bit 3 recomputed
// from Cuda state (C1 — idle => 1, response/sync pending => 0).  Pure; the
// ORB-read path uses this ALONE (no settle — CV-10 delivery is IFR-read-only).
extern uint8_t CudaDeriveORB(const CudaDevice *c, uint8_t stored_orb);

// Deferred raise delivery — call from the IFR-read surface ONLY (CV-10; the
// lazy analogue of QEMU cuda_delay_set_sr_int).  Returns any unconsumed
// CUDA_SEAM_RAISE_SR_INT.  Consume-once, idempotent.
extern uint8_t CudaSettle(CudaDevice *c);

// Return-and-clear the pending one-shot warning (static string), or NULL.
// Same emission contract as VIATakePendingWarning (safe threads only).
extern const char *CudaTakePendingWarning(CudaDevice *c);

// Format telemetry as "packets=N responses=N ..." for the stats dump (snprintf
// into caller buffer; no FILE*).  Returns chars written.
extern size_t CudaFormatStats(const CudaDevice *c, char *buf, size_t buflen);

// #2565: format the post-last-byte tail witness as one line
// ("checked=N in_tail=N stolen=N opens=N closed=read:N/tx:N open=N
// in_tail_pkts=... stolen_pkts=... deferred=N"). Kept off the [CUDA] line so that line's
// existing format and buffer budget are unchanged. Returns chars written.
extern size_t CudaFormatTailWitness(const CudaDevice *c, char *buf, size_t buflen);

// Register the prod Cuda instance for crash-path telemetry (M3b Task 3; same
// pattern as VIARegisterDiagInstance).  CudaFormatStatsRegistered formats the
// registered instance's counters — counters-read-only, snprintf into a caller
// buffer, safe on the SIGSEGV dump path; returns 0 when nothing is registered
// (paravirtual stays silent by construction).
extern void CudaRegisterDiagInstance(CudaDevice *c);
extern size_t CudaFormatStatsRegistered(char *buf, size_t buflen);

// Capture-only packet telemetry (NS_CUDA_TRACE=1): dump the first packets'
// raw in/out bytes.  Crash/term-dump thread only — never a seam path.
extern void CudaDumpPacketTrace(FILE *f);

#endif
