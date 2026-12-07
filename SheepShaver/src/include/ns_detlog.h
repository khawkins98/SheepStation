/*
 *  ns_detlog.h -- run-to-run determinism event log (NS_DETLOG, #1938 Stage A)
 *
 *  WHY (technical): #1938 needs to know WHERE two quiet boots of one binary on one medium
 *  stop executing the same guest path.  Every timing input on this tree is paced by host
 *  time (TB/DEC via VirtClock, the 60 Hz tick, host threads writing guest memory), so the
 *  first place the runs split should be a guest read of one of those inputs, or an
 *  interrupt consumed at a different point.  This log records exactly those events, keyed
 *  by counters that advance with the executed path rather than with wall time, and
 *  SheepShaver/tools/ss-determinism-diff aligns two logs and names the first difference.
 *
 *  WHY (plain): "the heap diverged between two quiet runs" (#1937) says nothing about the
 *  cause.  Two logs that agree record-for-record up to one read of the timebase, and then
 *  disagree about its value, do.
 *
 *  DESIGN CONSTRAINTS (the #1938 design review, D4): an instrument can change the run it
 *  measures (#1351).  So:
 *    - one binary, runtime switch; unset => ns_detlog_on is 0 and every call site is a
 *      single predicted-not-taken load/branch;
 *    - records go into PREALLOCATED rings (mmap at init), fixed 64-byte records, with NO
 *      syscall, allocation, lock, fprintf or clock read on the CPU thread per record;
 *    - the file is written once, at exit (atexit, the NS_TERM_DUMP drain, the off-main-thread
 *      fatal exit, and SIGABRT), by an async-signal-safe writer (open/write/close only);
 *    - a full ring DROPS AND COUNTS; the header carries seen/stored/dropped for both rings.
 *
 *  THE ORDINAL (what the records are keyed by).  Each record carries a snapshot of four
 *  EXISTING per-lane counters, read at the moment of the record:
 *    ord[0] legacy-jit   sum of rgn_jit_blocks[]   (legacy AArch64 JIT dispatcher returns)
 *    ord[1] cached-interp sum of rgn_interp_blocks[] (cached decode-block interpreter blocks)
 *    ord[2] ijit         ns_arena_work LANE_IJIT    (do_instruction_jit sessions)
 *    ord[3] interp-insn  ns_arena_work LANE_INTERP_INSN (do_interpret instructions)
 *  No new hot-path counter was added.  Units differ per lane and are never summed as work.
 *  A record's `lane` byte is the lane whose counter advanced most since the previous CPU
 *  record (0xFF if none did): a reading aid, NOT an attribution of which engine executed
 *  the recorded instruction.
 *
 *  WHAT THE ORDINAL DOES NOT ESTABLISH:
 *    - It is not a retired-instruction count (only ord[3] is per-instruction).  Two records
 *      inside one chained JIT sequence can carry the same ordinal; the diff tool therefore
 *      aligns on the (kind, pc) PATH and reports ordinal differences as annotations only.
 *    - ord[0] counts dispatcher RETURNS.  Chained blocks do not return, and an asynchronous
 *      spcflags bit set by a host thread forces a chain exit.  So a host flag landing at a
 *      different point can move ord[0] even when the guest never observes it; the diff tool
 *      never treats an ordinal difference alone as a divergence.
 *    - Host-thread records (ticks at 0x16a, Time at 0x20c, SetInterruptFlag, the 0x3f00
 *      vector byte) carry an APPROXIMATE ordinal: a relaxed read of CPU-thread counters from
 *      another thread.  They are context, never an alignment key.
 *
 *  Sites (call sites own the WHY for each): execute_mftbr (TB value returned), the mfspr DEC
 *  read, the check_spcflags HANDLE-interrupt arm (the consuming poll), the pownap_wait exit
 *  in execute_mtmsr, tick_func's 0x16a / 0x20c writes, SetInterruptFlag and its 0x3f00 write.
 *  Under NS_VIRT_TB=icount (#1950 increment 2) the DEC expiry is a CPU-ring VDEC record at the
 *  work deadline instead of a HOST_SCHED_FIRE, and MFTB/DEC_READ values derive from the work
 *  counter rather than host time.
 *  Under NS_VIRT_TICK=icount (#1950) the 0x16a / 0x20c writes move to the CPU thread and are
 *  recorded as one CPU-ring VTICK record per deadline instead of HOST_TICKS/HOST_TIME;
 *  SetInterruptFlag still writes its HOST_INTFLAG / HOST_VEC3F00 records (then from the CPU
 *  thread, with an exact rather than approximate ordinal, but in the host ring).
 *  The JIT never compiles mftb or mfspr DEC natively (ppc-jit.cpp returns false for them, so
 *  the word runs through ppc_jit_interp_one -> the interpreter handler); those two sites
 *  therefore see every execution in every lane.
 *
 *  #1953 item 3 added the remaining guest-visible host-time inputs the #1938 inventory named:
 *    VIA_TIME_READ  (CPU ring) a guest read of VIA T1CL/T1CH/T2CL/T2CH or IFR, the registers
 *                   whose value comes from mmio_via_now_ticks (host time; guest work under
 *                   NS_VIRT_CLOCK=icount, #1998).  Recorded by the
 *                   dispatcher of the guest's MMIO load: the CPU thread, or the Mach exception
 *                   thread while the CPU thread is SUSPENDED at the faulting JIT load (the only
 *                   other producer, and never concurrent with a CPU-thread record).
 *    MICROSECONDS   (CPU ring) the OP_MICROSECONDS EmulOp's returned 64-bit microseconds.
 *    TM_PRIME / TM_RMV / TM_INTERRUPT (CPU ring) the HLE Time Manager: PrimeTime (value = the
 *                   guest's own delay argument, NOT a clock sample), RmvTime (value = remaining
 *                   time written back to tmCount, host-derived) and TimerInterrupt (value =
 *                   tasks whose wakeup had passed at entry, host-derived).
 *    HOST_SCHED_FIRE (host ring) the EventScheduler pump fired a device timer callback (VIA
 *                   T1/T2 expiry, VBL, USB frame, ATI vblank, Cuda SR byte, DEC expiry...).
 *  Already recorded before #1953, so NOT given a second kind: the tick thread's 0x20c write
 *  (HOST_TIME_20C; under NS_VIRT_TICK=icount it is a VTICK aux bit instead), and timer_func's expiry on the Time Manager thread, which is the
 *  HOST_INTFLAG record with value 0x20 (INTFLAG_TIMER; timer_func is its only setter in the
 *  tree).  ss-determinism-diff counts HOST_INTFLAG per flag, so that record is separable.
 *
 *  WHAT THOSE DO NOT ESTABLISH:
 *    - pc on VIA_TIME_READ / MICROSECONDS / TM_* is the PPC pc() the CPU object holds.  In the
 *      JIT lanes that is block-entry granular, and for the EmulOps it is the PPC side of the
 *      68k emulator, not the 68k caller.  It is deterministic for one binary on one path, which
 *      is all the (kind, pc) alignment needs; it is not an instruction address to disassemble.
 *    - VIA_TIME_READ carries reghash 0: on the Mach-fault path the JIT's live registers are in
 *      host registers, so the in-memory GPR file would be a stale hash, not a witness.
 *    - HOST_SCHED_FIRE identifies the timer by scheduler id (aux) and re-arm interval (value),
 *      not by device name; ids are assigned in registration order.  It says the callback
 *      RAN, not that the device raised an interrupt or that the guest saw it.
 *    - HOST_INTFLAG(0x20) says the Time Manager thread set the flag; TM_INTERRUPT says when
 *      the CPU consumed it and how many tasks had expired.  Neither names which TMTask's
 *      callback then ran (aux carries only the first expired task).
 *  #1999/#2000 (NS_VIRT_EVENTS=cpu): the host-thread writers above stop writing; their records
 *  become CPU-ring records with exact ordinals.  HOST_TICKS / HOST_TIME / HOST_INTFLAG /
 *  HOST_VEC3F00 are replaced by one VEVENT (kind 12) per applied write, and HOST_SCHED_FIRE by
 *  SCHED_FIRE (kind 13), written by the CPU thread at the poll that applied or fired it.  A
 *  VEVENT for a host-originated event is a PATH element, so a host event applied at a different
 *  point in two runs shows up as a path divergence at that record.  NOT established by it: when
 *  the host thread produced the event (only when the CPU took it).
 *  Still NOT recorded: Cuda/RTC reads other than through Time at 0x20c, ADB/USB input timing,
 *  audio/ethernet interrupts other than via the consuming poll, and host-side disk latency.
 */
#ifndef NS_DETLOG_H
#define NS_DETLOG_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NS_DETLOG_MAGIC        "NSDETLG1"
#define NS_DETLOG_VERSION      1u
#define NS_DETLOG_HEADER_BYTES 256u
#define NS_DETLOG_REC_BYTES    64u
#define NS_DETLOG_NORD         4u
#define NS_DETLOG_LANE_NONE    0xFFu
/* Host-ring capacity, in records (keep-first; overflow drops and counts).  Was 1<<16 before
 * #1953.  WHY raised: HOST_SCHED_FIRE reports every EventScheduler fire, and a 1 kHz cyclic
 * timer alone filled 65,536 slots about halfway through a 300 s early-boot smoke run
 * (2026-09-23), silently cutting off every later tick/Time/SetInterruptFlag record.  1<<20 is
 * 64 MiB of address space, touched only as used.  NOT a guarantee: a long enough run still
 * overflows, and ss-determinism-diff then refuses a host cause past the last stored record. */
#define NS_DETLOG_HOST_CAP     (1ull << 20)

/* Record kinds.  CPU-thread kinds < 16, host-thread kinds >= 16.  The numbering is part of
 * the file format read by ss-determinism-diff; append, never renumber. */
enum ns_detlog_kind {
	NS_DETLOG_K_MFTB       = 1,   /* value = TB word returned, aux = TBR (268 lower, 269 upper) */
	NS_DETLOG_K_DEC_READ   = 2,   /* value = DEC returned by mfspr 22                          */
	NS_DETLOG_K_IRQ_POLL   = 3,   /* consuming check_spcflags HANDLE arm: value = InterruptFlags<<32
	                                 | raw spcflags; aux bit0 DEC pending, bit1 EXT pending,
	                                 bit2 host-IRQ pending                                      */
	NS_DETLOG_K_POWNAP     = 4,   /* pownap_wait returned: value = woke_pending (1) or cap (0) */
	NS_DETLOG_K_VTICK      = 5,   /* #1950 NS_VIRT_TICK=icount: a 60 Hz deadline taken on the CPU
	                                 thread.  value = virtual work counter; aux = low 24 bits of
	                                 the deadline ordinal | what ran << 24 (bit24 0x20c written,
	                                 bit25 INTFLAG_VIA raised, bit26 synthetic PIC tick, bit27
	                                 0x16a bumped, bit28 inhibited: no body ran)               */
	/* #1953 kinds.  Numbered after #1950's VTICK=5 (they landed second); CPU kinds stay < 16. */
	NS_DETLOG_K_VIA_TIME_READ = 6,/* guest VIA T1C/T2C/IFR read: value = byte returned, aux = reg */
	NS_DETLOG_K_MICROSECONDS = 7, /* OP_MICROSECONDS: value = (hi << 32) | lo returned          */
	NS_DETLOG_K_TM_PRIME   = 8,   /* PrimeTime: value = delay argument (guest), aux = TMTask     */
	NS_DETLOG_K_TM_RMV     = 9,   /* RmvTime: value = tmCount written back, aux = TMTask         */
	NS_DETLOG_K_TM_INTERRUPT = 10,/* TimerInterrupt entry: value = expired tasks, aux = first one */
	NS_DETLOG_K_VDEC       = 11,  /* #1950 increment 2, NS_VIRT_TB=icount: a DEC work deadline
	                                 taken on the CPU thread (replaces the pump one-shot, whose
	                                 fire was a HOST_SCHED_FIRE).  value = work counter; aux =
	                                 low 24 bits of the taken-deadline ordinal | what << 24
	                                 (bit24 this poll latched the condition, bit25 DEC pending
	                                 after it, bit26 CPU kicked)                               */
	/* #1999/#2000 NS_VIRT_EVENTS=cpu kinds (CPU ring). */
	NS_DETLOG_K_VEVENT     = 12,  /* a guest-visible write applied ON THE CPU THREAD: a record
	                                 drained from the ns_virt_events ring, or (bit8 of aux) a
	                                 CPU-thread caller's direct SetInterruptFlag.  value =
	                                 payload (INTFLAG: flag; TICKS_16A: new 0x16a value; TIME_20C:
	                                 Mac seconds; PIC kinds: 0); aux = ns_virt_events kind (low 8
	                                 bits) | bit8 CPU-direct (not queued) | bit9 coalesced from
	                                 ring overflow | bit10 0x3f00 vector byte written | bit11
	                                 host-IRQ assert edge taken | bit12 skipped (Ticks owned by
	                                 the guest at apply time)                                  */
	NS_DETLOG_K_SCHED_FIRE = 13,  /* an EventScheduler callback fired ON THE CPU THREAD (armed
	                                 NS_VIRT_EVENTS): value = interval ns (0 = one-shot), aux =
	                                 scheduler timer id.  The CPU-ordinal-keyed replacement for
	                                 HOST_SCHED_FIRE; same fields                              */
	NS_DETLOG_K_HOST_TICKS = 16,  /* tick_func wrote Ticks (0x16a): value = new value           */
	NS_DETLOG_K_HOST_TIME  = 17,  /* tick_func wrote Time (0x20c): value = Mac seconds          */
	NS_DETLOG_K_HOST_INTFLAG = 18,/* SetInterruptFlag(flag): value = flag                       */
	NS_DETLOG_K_HOST_VEC3F00 = 19,/* SetInterruptFlag wrote 0x3f00+vector: value = byte, aux = vector */
	NS_DETLOG_K_HOST_SCHED_FIRE = 20 /* EventScheduler fired a callback: value = interval ns
	                                    (0 = one-shot), aux = scheduler timer id             */
};

/* End reasons written into the header. */
enum ns_detlog_end {
	NS_DETLOG_END_UNKNOWN = 0,
	NS_DETLOG_END_BUDGET  = 1,    /* NS_DETLOG_BUDGET reached; recording froze at that record */
	NS_DETLOG_END_EXIT    = 2,    /* atexit (normal exit, NS_TERM_DUMP drain, fatal off-main exit) */
	NS_DETLOG_END_ABORT   = 3,    /* SIGABRT or controlled CPU fatal rescue */
	NS_DETLOG_END_BUDGET_WORK = 4 /* #2003 work budget reached: recording froze at the first CPU
	                                 record whose work counter was >= NS_DETLOG_BUDGET_WORK */
};

/* Header flag bits. */
#define NS_DETLOG_FLAG_BUDGET_RECORDS 1u   /* NS_DETLOG_BUDGET (records) armed */
#define NS_DETLOG_FLAG_BUDGET_WORK    2u   /* #2003 NS_DETLOG_BUDGET_WORK armed */

/* #2003 WORK BUDGET.  NS_DETLOG_BUDGET counts CPU records, and a host-timed spin records at
 * host speed: in the #1938 armed-tick matrix arm U2 spent 799,902 of its 800,000 records in
 * the Trampoline DEC spin at 0x20fed4 and never left the Trampoline (#1953), so two arms'
 * windows ended at different guest points.  NS_DETLOG_BUDGET_WORK=<units> (or
 * NS_DETLOG_BUDGET=work:<units>) instead ends the window at the first CPU record whose #1950
 * work counter (ns_virt_tick_state()->work) is >= units, so both arms stop after the same
 * amount of guest work if their paths have not diverged.
 *   PRECONDITION: the counter counts only under NS_VIRT_TICK=icount (#1978) or
 *   NS_GUEST_CLOCK=work (#1994, count-only: no deadlines).  main_unix.cpp calls
 *   ns_detlog_require_work_counter(ns_virt_tick_counting()) once both are resolved (after
 *   VirtClockInitHost) and exits 2 when the work budget is set without either: an idle counter would never reach the budget and the arm
 *   would end by EXIT (or the wall backstop) while its launcher believed it ran a budget.
 *   NOT established by the stop: that the work unit is equal guest work across lanes (it is
 *   not; ns_virt_tick.h), only that it is a deterministic function of the executed path.
 *   Both budgets may be armed together; whichever is reached first ends the window, and the
 *   header's end_reason says which. */

/* On-disk record, little-endian (host order on arm64/x86_64). 64 bytes. */
struct ns_detlog_rec {
	uint8_t  kind;      /* 0 in a host-ring slot means reserved-but-never-committed (torn) */
	uint8_t  lane;
	uint16_t reserved;
	uint32_t pc;        /* guest PC at the event (host records: CPU pc is NOT sampled; 0) */
	uint64_t seq;       /* per-ring sequence: nth record ATTEMPTED on this ring (drops included) */
	uint64_t ord[NS_DETLOG_NORD];
	uint64_t value;
	uint32_t reghash;   /* FNV-1a of GPR0..31 (CPU records); 0 for host records */
	uint32_t aux;
};

/* On-disk header, 256 bytes. */
struct ns_detlog_header {
	char     magic[8];
	uint32_t version;
	uint32_t header_bytes;
	uint32_t rec_bytes;
	uint32_t end_reason;
	uint32_t pid;
	uint32_t flags;          /* bit0 record budget armed, bit1 work budget armed (#2003) */
	uint64_t budget;         /* NS_DETLOG_BUDGET, in CPU records */
	uint64_t cpu_capacity, cpu_stored, cpu_seen, cpu_dropped, cpu_after_stop;
	uint64_t host_capacity, host_stored, host_seen, host_dropped;
	uint64_t final_ord[NS_DETLOG_NORD];
	uint64_t exe_fnv64;      /* FNV-1a 64 of the executable file, read once at init */
	uint64_t exe_size;
	uint64_t init_unix_s;    /* wall clock at init; identity cross-check only, never compared */
	char     build[32];      /* fixed "no-build-date (#1957)"; older logs: compile date/time */
	/* #2003, carved from the zero pad so older readers and older files stay compatible (an
	 * older file reads budget_work 0 and flags bit1 clear: "no work budget"). */
	uint64_t budget_work;    /* NS_DETLOG_BUDGET_WORK, in #1950 work units (0 = none) */
	uint64_t final_work;     /* work counter at the stop (or at the flush when not stopped);
	                            0 when NS_VIRT_TICK was not counting */
	uint8_t  pad[256 - 8 - 6*4 - 8 - 5*8 - 4*8 - NS_DETLOG_NORD*8 - 3*8 - 32 - 2*8];
};

/* Hot-path gate.  Written once by ns_detlog_init_from_env() before the CPU runs guest code. */
extern int ns_detlog_on;

static inline int ns_detlog_armed(void)
{
	return __builtin_expect(ns_detlog_on != 0, 0);
}

/* FNV-1a over the 32 GPRs: a cheap "did the register file differ" witness, not a checksum
 * anyone should rely on for equality proofs. */
static inline uint32_t ns_detlog_reghash(const uint32_t *gpr)
{
	uint32_t h = 2166136261u;
	for (int i = 0; i < 32; i++) {
		uint32_t w = gpr[i];
		for (int b = 0; b < 4; b++) {
			h ^= (w >> (8 * b)) & 0xffu;
			h *= 16777619u;
		}
	}
	return h;
}

/* Parse NS_DETLOG / NS_DETLOG_BUDGET / NS_DETLOG_CAP, allocate the rings, register the exit
 * flush and the SIGABRT flush.  `home` resolves a relative NS_DETLOG path (the slot wrapper
 * sets HOME=<rundir>).  Prints one [DETLOG] ARMED line, or nothing when unset.  Returns 1 if
 * armed.  Safe to call once; later calls are ignored. */
int  ns_detlog_init_from_env(void);

/* Called once, on the CPU thread, when NS_DETLOG_BUDGET is reached (after the file is
 * written).  main_unix.cpp installs a hook that requests the existing clean CPU unwind. */
void ns_detlog_set_stop_hook(void (*fn)(void));

/* Test seam: arm with explicit parameters (no env, no exit hooks). */
int  ns_detlog_init_explicit(const char *path, uint64_t cpu_capacity, uint64_t host_capacity,
                             uint64_t budget);
/* #2003 test seam: set the work budget after ns_detlog_init_explicit. */
void ns_detlog_set_budget_work_for_test(uint64_t budget_work);

/* #2003: resolve the two budget variables.  NS_DETLOG_BUDGET is "<n>" or "records:<n>" (CPU
 * records) or "work:<n>"; NS_DETLOG_BUDGET_WORK is "<n>" work units.  Returns 0 and fills
 * *records / *work (0 = that budget unset), or -1 with a static reason in *why when either is
 * malformed or both name a work budget (two spellings of one budget with possibly different
 * values: refused rather than picking one). */
int  ns_detlog_parse_budgets(const char *budget_env, const char *budget_work_env,
                             uint64_t *records, uint64_t *work, const char **why);

/* #2003: nonzero when a work budget is armed. */
uint64_t ns_detlog_budget_work(void);

/* #2003: called once by main_unix.cpp after NS_VIRT_TICK is resolved, with whether the work
 * counter counts.  A work budget without a counting counter prints [DETLOG] FATAL and exits
 * 2.  No-op when no work budget is armed. */
void ns_detlog_require_work_counter(int counting);

/* CPU thread only.  `ord` is the four-lane snapshot (see header comment).  Returns 1 when
 * this record reached the budget (the caller then requests a clean stop). */
int  ns_detlog_cpu(uint8_t kind, uint32_t pc, uint64_t value, uint32_t aux, uint32_t reghash,
                   const uint64_t ord[NS_DETLOG_NORD]);

/* Any non-CPU thread.  `approx_ord` is a relaxed cross-thread read and is labelled as such. */
void ns_detlog_host(uint8_t kind, uint64_t value, uint32_t aux,
                    const uint64_t approx_ord[NS_DETLOG_NORD]);

/* Write the file now (idempotent: the first call wins).  Async-signal-safe. */
void ns_detlog_flush(uint32_t end_reason);

/* Introspection for tests. */
uint64_t ns_detlog_cpu_stored(void);
uint64_t ns_detlog_cpu_dropped(void);
uint64_t ns_detlog_host_stored(void);
int      ns_detlog_stopped(void);
void     ns_detlog_reset_for_test(void);

/* Provided by ppc-cpu.cpp (the owner of the lane counters).  Relaxed reads. */
void ns_detlog_read_cpu_ordinals(uint64_t out[NS_DETLOG_NORD]);

/* Provided by sheepshaver_glue.cpp (the owner of the CPU object).  A CPU-ring record for a
 * site that has no CPU object in hand (device models, EmulOp/Time Manager code): samples
 * pc(), the ordinals and, when with_reghash, the GPR hash.  Caller contract: the CPU thread,
 * or a thread running while the CPU thread is suspended on this very access (the Mach MMIO
 * fault handler).  Any other thread would be a second concurrent producer on a
 * single-producer ring; use ns_detlog_host for those. */
void ns_detlog_cpu_here(uint8_t kind, uint64_t value, uint32_t aux, int with_reghash);

#ifdef __cplusplus
}
#endif

#endif /* NS_DETLOG_H */
