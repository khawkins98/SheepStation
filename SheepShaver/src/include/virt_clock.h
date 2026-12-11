/*
 *  virt_clock.h - Machine Layer M2 virtual clock (MACHINE-LAYER-PLAN.md §2c).
 *
 *  Guest-visible TB (timebase) and DEC (decrementer) backed by an injected host
 *  monotonic-ns source at a fixed ratio (tb_freq_hz = TimebaseSpeed). DEC expiry
 *  raises an exception CONDITION (latch + telemetry) only — delivery is M3.
 *  DEC is a CPU-internal exception (vector 0x900); it never passes through the
 *  PIC (§2c). Threading: WriteDEC/ReadDEC run on the CPU thread; the scheduler
 *  pump thread may call VirtClockDECExpire() — generation-guarded, atomics only.
 *
 *  M2 scope note (rev 2 finding S7): both live OEA conditions are modeled:
 *  count-through-zero after an MSB-clear mtspr DEC write (fires at v+1 ticks),
 *  and mtspr DEC itself writing an MSB-set value over an MSB-clear current
 *  value (signals immediately). Only the cold free-running counter's wrap
 *  through the MSB transition remains deliberately unmodeled.
 */

#ifndef VIRT_CLOCK_H
#define VIRT_CLOCK_H

#include <stdint.h>
#include <stdio.h>

enum { VIRT_CLOCK_DEC_LIFECYCLE_CAP = 64 };

enum VirtClockDECExpirySource {
	VIRT_CLOCK_DEC_EXPIRY_NONE = 0,
	VIRT_CLOCK_DEC_EXPIRY_WRITE_EDGE = 1,
	VIRT_CLOCK_DEC_EXPIRY_LAZY_READ = 2,
	VIRT_CLOCK_DEC_EXPIRY_ONESHOT = 3
};

enum VirtClockDECDeliveryChoice {
	VIRT_CLOCK_DEC_CHOICE_NONE = 0,
	VIRT_CLOCK_DEC_CHOICE_DEC = 1,
	VIRT_CLOCK_DEC_CHOICE_OTHER = 2,
	VIRT_CLOCK_DEC_CHOICE_UNKNOWN = 3
};

struct VirtClockDECLifecycleEpisode {
	uint64_t fe06_generation;
	uint64_t write_tb;
	uint64_t write_seq, latch_seq, kick_seq, handle_seq, delivery_seq, clear_seq;
	uint32_t dec_generation, write_value, write_pc;
	uint32_t handle_pc, handle_msr, handle_attempts;
	uint8_t valid, adopted, armed_at_auth, expiry_source;
	uint8_t pending_latched, kick_requested, kick_returned, handle_seen;
	uint8_t choice, delivered, pending_cleared, reserved;
};

struct VirtClockDECLifecycleLedger {
	VirtClockDECLifecycleEpisode rows[VIRT_CLOCK_DEC_LIFECYCLE_CAP];
	uint64_t fe06_generation;
	uint64_t writes, expiries, kicks, handles, deliveries, clears;
	uint64_t event_seq, provider_resume_seq, fe06_return_seq;
	uint32_t base_generation, pending_generation;
	uint32_t provider_tcb, provider_resume_pc;
	uint16_t count;
	uint8_t lock, configured, authenticated, overflow;
	uint8_t ownership_lost, partial, invalid_config, reserved;
};

class DeviceStateWriter;
class DeviceStateReader;

struct VirtClock {
	uint64_t (*now_ns)(void *opaque);   // injected host monotonic nanoseconds
	void    *opaque;
	uint32_t tb_freq_hz;                // TB/DEC tick rate (TimebaseSpeed)
	uint64_t tb_offset;                 // guest mttbl/mttbu adjustment (tb units, arithmetic mod 2^64)

	// DEC state (CPU-thread-owned)
	uint32_t dec_set_value;             // last mtspr DEC value (0 = cold: free-run from 0)
	uint64_t dec_set_tb;                // TB at that write (0 = cold)

	// Expiry condition (cross-thread: atomics only).
	// (rev 2 finding C1) generation and armed-flag are FUSED into one word so the
	// "is this event current" check and the "consume the arm" step are a single CAS
	// - a stale scheduler event can never steal a fresh generation's arm
	// (spurious pending + permanently lost expiry). dec_arm_word = (gen << 1) | armed.
	uint64_t dec_arm_word;
	uint32_t dec_pending;               // the M2 deliverable: the exception CONDITION latch
	uint32_t dec_pending_generation;    // diagnostic ownership tag; never gates delivery

	// Eager-expiry hook (wired to the event scheduler by main_unix; may be NULL).
	// Called from VirtClockWriteDEC with the ns-until-expiry and the new generation.
	void (*on_dec_write)(void *cb_opaque, uint64_t ns_until_expiry, uint32_t gen);
	void *cb_opaque;

	// Telemetry (DoD observed-traffic asserts; dumped at exit)
	uint64_t mfspr_dec_reads, mtspr_dec_writes, tb_writes, dec_expiries;

	// W2-4 DEC-cadence capture (CPU-thread-only, appended LAST per struct-offset
	// rule): last-8 written DEC values + value-class buckets. Capture-only,
	// no stdio on the hot path; dumped by VirtClockDumpStats.
	uint32_t dec_write_ring[8];         // last 8 mtspr DEC values (ring)
	uint32_t dec_write_pc_ring[8];      // guest PC of each (set by the mtspr caller
	                                    // via VirtClockNoteDECWritePC before WriteDEC)
	uint32_t dec_write_note_pc;         // staging slot for the next write's PC
	uint32_t dec_write_ring_pos;
	uint64_t dec_w_zero;                // v == 0
	uint64_t dec_w_tiny;                // 0 < v < 0x1000 (<164us @25MHz)
	uint64_t dec_w_small;               // 0x1000 <= v < 0x40000 (<10.5ms)
	uint64_t dec_w_mid;                 // 0x40000 <= v < 0x80000000
	uint64_t dec_w_msb;                 // MSB set (negative write)

	// Diagnostic guest-time dilation. Appended to preserve all established
	// field offsets. Written once before worker threads start.
	uint32_t time_scale;                // 1 = exact injected-clock behavior
	uint64_t host_anchor_ns;
	uint64_t guest_anchor_ns;

	// Strict default-off, passive FE06-owned DEC lifecycle census. Appended so
	// established machine fields retain their offsets; it never controls DEC.
	VirtClockDECLifecycleLedger dec_lifecycle;

	// #1950 increment 2 (NS_VIRT_TB=icount, default off): the WORK TIMEBASE.
	// When work_src is non-NULL, raw TB = floor(*work_src * work_tb_num / work_tb_den)
	// instead of now_ns x tb_freq, DEC counts down on that raw TB (tb_offset
	// excluded: OEA DEC and TB are separate registers, so a guest mttb does not
	// move a pending DEC), and a DEC write reports a WORK deadline through
	// on_dec_work instead of arming the host one-shot on_dec_write.  now_ns,
	// VirtClockNowNS and everything below it (VIA, pump timers, Microseconds,
	// 0x20c, NS_TIME_SCALE) are untouched.  CPU-thread-only, like the DEC state.
	const uint64_t *work_src;
	uint64_t work_tb_num, work_tb_den;
	void (*on_dec_work)(void *cb_opaque, uint64_t work_deadline, uint32_t gen);
	uint64_t tb_reads;                  // VirtClockTB calls (incl. DEC paths): the
	                                    // "has anything observed TB yet" witness

	bool SaveState(DeviceStateWriter &w) const;
	bool LoadState(DeviceStateReader &r, uint64_t fresh_host_now_ns);
	bool LoadState(DeviceStateReader &r);
};

extern void     VirtClockInit(VirtClock *c, uint32_t tb_freq_hz,
                              uint64_t (*now_ns)(void *), void *opaque);
static inline bool VirtClockReady(const VirtClock *c) { return c->now_ns != 0; }

extern uint32_t VirtClockParseTimeScale(const char *value); // invalid/unset => 1; valid range 1..16
extern void     VirtClockSetTimeScale(VirtClock *c, uint32_t scale);
extern uint64_t VirtClockNowNS(VirtClock *c);   // any thread: shared guest nanosecond domain
// CPU THREAD ONLY (they touch the plain-field DEC/TB state — pump-side callers
// must use VirtClockNowNS / VirtClockDECExpire instead):
extern uint64_t VirtClockTB(VirtClock *c);      // 64-bit TB = ns*freq/1e9 + tb_offset
extern uint32_t VirtClockReadDEC(VirtClock *c); // also performs the lazy expiry check
extern void     VirtClockWriteDEC(VirtClock *c, uint32_t v); // also latches a write-driven 0->1 MSB edge
// W2-4 capture aid: note the guest PC of the upcoming WriteDEC (CPU thread only).
static inline void VirtClockNoteDECWritePC(VirtClock *c, uint32_t pc) { c->dec_write_note_pc = pc; }
extern void     VirtClockWriteTBL(VirtClock *c, uint32_t v);
extern void     VirtClockWriteTBU(VirtClock *c, uint32_t v);

// #1950 increment 2: switch TB/DEC to the work timebase (see the struct fields).
// Allowed ONLY before anything has observed the clock (no TB read, DEC read or
// write, TB write); returns false and changes nothing otherwise.  That is how TB
// stays monotone across the switch: there is no earlier value to be behind, and
// TB starts at 0 (a deterministic origin, like a power-on reset) instead of at
// host uptime x freq, which would differ run to run.  NOT a mid-run switch.
extern bool     VirtClockUseWorkTimebase(VirtClock *c, const uint64_t *work_src,
                                         uint64_t num, uint64_t den,
                                         void (*on_dec_work)(void *, uint64_t, uint32_t));
static inline bool VirtClockWorkTimebase(const VirtClock *c) { return c->work_src != 0; }
// Raw (offset-free) TB: the DEC's count base.  CPU thread only.
extern uint64_t VirtClockRawTB(VirtClock *c);

// Scheduler-side expiry (pump thread). Latches dec_pending iff gen is current
// and the arm is still outstanding. Safe from any thread.
extern bool     VirtClockDECExpire(VirtClock *c, uint32_t gen);

// M3 will consume these; M2 only reports them.
extern bool     VirtClockDECPending(const VirtClock *c);
extern void     VirtClockClearDECPending(VirtClock *c);
extern uint32_t VirtClockDECPendingGeneration(const VirtClock *c);

// Passive diagnostics only. These calls never alter timer, pending, delivery,
// vector or guest state. Producer/consumer call sites are normal thread context;
// none is admitted from a signal handler.
extern void VirtClockDECLifecycleConfigure(VirtClock *c);
extern void VirtClockDECLifecycleRefuse(VirtClock *c);
extern void VirtClockDECLifecycleAuthenticate(VirtClock *c, uint64_t fe06_generation);
extern void VirtClockDECLifecycleNoteKick(VirtClock *c, uint32_t generation,
                                          bool returned);
extern void VirtClockDECLifecycleNoteHandle(VirtClock *c, uint32_t generation,
                                            uint32_t pc, uint32_t msr,
                                            uint8_t choice, bool delivered);
extern void VirtClockDECLifecycleNoteProviderResume(VirtClock *c,
                                                    uint64_t fe06_generation,
                                                    uint32_t provider_tcb,
                                                    uint32_t resume_pc);
extern void VirtClockDECLifecycleNoteFE06Return(VirtClock *c,
                                                uint64_t fe06_generation);
extern bool VirtClockDECLifecycleEdgeMeasured(const VirtClock *c,
                                              uint64_t provider_resumes,
                                              uint32_t provider_tcb);
extern void VirtClockDumpDECLifecycle(const VirtClock *c, FILE *f,
                                      uint64_t fe06_entries,
                                      uint64_t fe06_returns,
                                      uint64_t provider_resumes,
                                      uint32_t provider_tcb);

extern void     VirtClockDumpStats(const VirtClock *c, FILE *f);

// NS_M18 S3 T3 (Operation NewSheep): YIELD the synthetic supervisor's host-side
// decrementer. When suppressed, VirtClockWriteDEC still updates the virtual clock
// (the NK reads it via mfspr) but does NOT fire the host on_dec_write arming — the
// NK's own DEC loop (0x50313200) is the live rescheduler. Default OFF (false) =>
// byte-identical to the legacy host-armed behavior. Set ONLY by the gated glue
// retirement path (NkSupervisorEnabled()); the pure module keeps no gate symbol so
// the standalone unit tests link without ppc-cpu.o.
extern void     VirtClockSuppressHostDEC(bool on);

// The emulator's single instance (defined in virt_clock.cpp; init'd by main_unix).
extern VirtClock g_virt_clock;

#endif
