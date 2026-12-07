/*
 *  ns_bootstate.h — boot-state DIFFERENTIAL capture (the #201-class detector), 2026-07-11
 *
 *  WHY THIS EXISTS (the marathon this prevents)
 *  --------------------------------------------
 *  #201 was a FAITHFUL dormant ROM bug (a real Figment/MemMgr coalesce-gap) that is asleep
 *  on real hardware but BITES us because our INCOMPLETE emulation keeps the guest in a STATE
 *  real HW is never in: a frozen ~86 KB System zone, because HEAVY never issues the populated
 *  CFM root-closure connect that would grow it to ~1.86 MB. We burned a marathon chasing the
 *  SYMPTOM (the park at PPC 0x50035fd0, ~6M trace records in) instead of the SOURCE (the early
 *  guest-STATE divergence — the un-issued connect + un-grown zone).
 *
 *  THE CLASS: a crash in FAITHFUL ROM code whose root is an EARLY guest-STATE divergence
 *  between HEAVY and a real/QEMU boot. The detector's whole job is to surface that early
 *  divergence — the SOURCE — long before it matures into a downstream park.
 *
 *  WHAT THIS MODULE DOES
 *  ---------------------
 *  It snapshots a fixed STATE-VECTOR (lowmem globals + System-zone header cells + boot-stage
 *  scalar counters) at named boot MILESTONES, and serializes them to JSON. A companion Python
 *  tool (SheepShaver/tools/ss-bootstate-diff.py) diffs that JSON against the QEMU reference
 *  corpus (SheepShaver/tools/oracle-corpus/heap-diff-901.json) and reports the EARLIEST
 *  milestone at which a MEASURED (non-OF-confounded) cell diverges. Run today against the
 *  live HEAVY boot it re-derives the #201 zone divergence automatically — i.e. it would have
 *  flagged #201 at the trampoline/pre-mount milestone, not at the ~6M-record park.
 *
 *  DECOUPLED by design (matches ns_interp_window / ns_trace_buffer): the core takes a
 *  read32(guest_addr) callback + a scalars struct and owns NO emulator/powerpc state, so it
 *  unit-tests standalone (test_ns_bootstate.cpp) with a fake memory and never needs a boot.
 *  Default-OFF and byte-identical when NS_M18_BOOTSTATE is unset — no allocation, no capture,
 *  no output until the gate is armed.
 *
 *  VBL-SAFE: capture is invoked from terminal/atexit and milestone hooks, never per-instruction;
 *  it does not fprintf+fflush on the hot path (the trap that hangs the Trampoline at the
 *  /chosen `mmu` getprop — see ns_trace_buffer.h). Output is written once, at drain.
 *
 *  Env:
 *    NS_M18_BOOTSTATE=1              capture to stderr ([BOOTSTATE-JSON ...] framed block) at drain
 *    NS_M18_BOOTSTATE=/path/x.json  ALSO write the JSON to that file at drain
 *
 *  CONFOUND DISCIPLINE (truth protocol): several cells are OF-INFIDEL between HEAVY (Trampoline
 *  boot) and the QEMU reference (OpenBIOS pre-loads the System) — notably zone EXTENT/placement.
 *  The diff tool (not this module) owns the confound classification; this module just emits the
 *  raw cells honestly. Keeping the confound policy in the Python tool means it can evolve without
 *  a recompile.
 */
#ifndef NS_BOOTSTATE_H
#define NS_BOOTSTATE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Boot-stage scalar counters captured alongside the memory cells. Pass a struct with
 * has_scalars=0 (or NULL) when the caller cannot supply them at this milestone. */
typedef struct ns_bootstate_scalars {
	uint32_t program_max;    /* highest NK PROGRAM# delivered (SheepExcMaxProgramSlot) */
	int32_t  dr68k;          /* 68k DR emulator entered? (SheepDR68KStarted) */
	uint64_t dec_expiries;   /* scheduler liveness (g_virt_clock.dec_expiries) */
	uint64_t irq_fired;      /* EXT interrupts injected to NK (exc_stat_delivered_ext) */
} ns_bootstate_scalars;

/* Parse-once arm check. Returns 1 if NS_M18_BOOTSTATE is set (non-empty, not "0"), else 0.
 * Caches a tri-state; never re-getenv. Gate-off => the capture path is a no-op. */
int ns_bootstate_armed(void);

/* Capture one milestone snapshot under `id` (a short stable name, e.g. "terminal-park").
 * `read32` reads a big-endian 32-bit guest word at a guest address (the caller supplies the
 * NATMEM_EMU-aware reader so lowmem cells in the 68k arena page resolve correctly). `sc` may
 * be NULL (scalars omitted). Snapshots accumulate in insertion order. No-op if not armed. */
void ns_bootstate_capture(const char *id,
                          uint32_t (*read32)(uint32_t guest_addr),
                          const ns_bootstate_scalars *sc);

/* Poll for the "zone-built" milestone: the EARLIEST comparable point. Cheap to call on a
 * per-instruction hook — a no-op once armed-and-captured (single latched branch). Reads the
 * SysZone pointer (*(0x2a6)); the first time it is a plausible RAM pointer, captures a
 * "zone-built" milestone and latches off. MEASURED finding this exists for: at dr68k-start
 * the System zone is not yet built (SysZone==0), so dr68k-start is UNCOMPARABLE for zone
 * cells — this catches the real first post-InitZone state. No-op if not armed. */
void ns_bootstate_poll(uint32_t (*read32)(uint32_t guest_addr));

/* Drain all accumulated milestones as one JSON document to stderr (framed by
 * [BOOTSTATE-JSON BEGIN]/[BOOTSTATE-JSON END] so a slot-boot log can be sliced), and, if
 * NS_M18_BOOTSTATE names a path, to that file too. Idempotent (a second call is a no-op).
 * Safe to register with atexit and to also call from a crash/terminal path. */
void ns_bootstate_drain(void);

/* Register the atexit drain exactly once (idempotent). No-op if not armed. */
void ns_bootstate_init(void);

/* Test-only: clear parse-once + accumulated snapshots so one process can exercise multiple
 * scenarios. NOT called on any production path. */
void ns_bootstate_reset_for_test(void);

/* Test-only introspection: number of milestones captured so far. */
int ns_bootstate_count_for_test(void);

#ifdef __cplusplus
}
#endif

#endif /* NS_BOOTSTATE_H */
