/*
 *  ns_wp3_trap_latch.h - #3116/#3220 WP3 change-driven program-trap arm
 *  (enabled by default, or selected in an explicit NS_WP3 stage list).
 *
 *  WHY (technical).  The 2026-11-21 trap-arm write census (#3220/#3174,
 *  VERIFIED across 6 boots: installer + 4 installed-disk lifecycles) showed
 *  that every boot-publication piece on the NanoKernel program-trap leg
 *  (K1 ConfigInfo mirror, K2 IRP/InfoRecord alias, K3 ECB republish, K7 SWI
 *  mailbox layout, K9 DTBASE/HWINFO/SYSINFO/PROCINFO, K10 launch-CB copy +
 *  NATMEM_EMU top-up + lowmem alias, MMCB DBAT slot 2, relocated-V2P and
 *  VM-page-coord patches, and [live_KDP+0x37c] program-vector lookup) stops
 *  changing within ~3 s of the first NanoKernel program trap and never changes
 *  after READY.  On main, every one of ~18M program traps per install copy
 *  still pays ~11-13 paged-MMU consults, a getenv lock, and two unconditional
 *  slot-1 guest stores (~940 host cycles / ~4.4k host instructions per trap).
 *
 *  The sole trap-leg cell that still changes after the initial latch is guest
 *  low-memory word [0] (4-5 rewrites up to 1-3 s in, from the ROM's own
 *  post-reset producer copying ROMBase+0x10000 to [0]/[4]; #1858/#1909).
 *
 *  DESIGN.  Header-only pure state machine shared between the emulator and
 *  test_ns_wp3_trap_latch:
 *   1. Before every required piece has completed for the active SDR1 (all 12
 *      bits of NS_TRAP_LATCH_ALL_MASK set, and no diagnostic/experiment flag
 *      interlocks sealing), latched_sdr1 stays 0 and the trap arm runs the
 *      exact unmodified slow path.
 *   2. Once sealed, latched_sdr1 holds the active SDR1, program_vec holds the
 *      resolved live [KDP+0x37c] handler, and lowmem0_host holds the direct
 *      host address of guest [0] when S1a is active (NATMEM_EMU+0).  Arena
 *      traps still check [0] on every fast hit via a single big-endian load
 *      against pre-swapped rom_value_be and immediately apply the #1858
 *      canonical 0xFFC10000 rewrite if the ROM producer rewrote it.
 *   3. Any mtsdr1 write (execute_mtspr SPR_SDR1), guest boot-latch reset
 *      (SheepResetNewWorldBootLatches / ns_m18_guest_memory_accounting_reset),
 *      or unit-62 canonical-zero suspension (ns_lowmem_zero_suspended != 0)
 *      invalidates latched_sdr1 back to 0 so the full slow path runs again.
 *   4. An explicit stage list omitting trap-latch keeps latched_sdr1 at zero
 *      so the guard continues to use the slow path.
 */
#ifndef NS_WP3_TRAP_LATCH_H
#define NS_WP3_TRAP_LATCH_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

enum NsWp3TrapLatchBit : uint32_t {
	NS_TRAP_LATCH_ECB_REPUBLISH = 1u << 0,   /* K3: ns_nk_republish_ecb_live */
	NS_TRAP_LATCH_SWI_LAYOUT    = 1u << 1,   /* K7: ns_m18_swi_mailbox_publish_layout */
	NS_TRAP_LATCH_DTBASE        = 1u << 2,   /* K9: ns_m18_dtbase_propagate (+UIT if armed) */
	NS_TRAP_LATCH_HWINFO        = 1u << 3,   /* K9: ns_m18_hwinfo_publish */
	NS_TRAP_LATCH_LAUNCH_CB     = 1u << 4,   /* K10: launch CB propagation (edp->live +0x184) */
	NS_TRAP_LATCH_S1_LOW        = 1u << 5,   /* S1a: !ns_s1_requested || ns_s1_low_armed */
	NS_TRAP_LATCH_LOWMEM_ZERO   = 1u << 6,   /* K10: #1858 lowmem_zero armed && latched */
	NS_TRAP_LATCH_ALIASES       = 1u << 7,   /* K10/K2/K9: topup, lowmem/irp/inforec/sysinfo/procinfo */
	NS_TRAP_LATCH_PATCHES       = 1u << 8,   /* shim: relocated-V2P + vm-page-coord */
	NS_TRAP_LATCH_CFGINFO       = 1u << 9,   /* K1 (poke #7): ConfigInfo mirror synced */
	NS_TRAP_LATCH_MMCB_DBAT     = 1u << 10,  /* shim: slot-1 MMCB DBAT slot 2 written */
	NS_TRAP_LATCH_VECTOR        = 1u << 11,  /* live [KDP+0x37c] resolved non-zero */
	NS_TRAP_LATCH_ALL_MASK      = (1u << 12) - 1u
};

static const uint32_t NS_WP3_TRAP_LATCH_ROM_ZERO_OFFSET = 0x00010000u;

static inline uint32_t ns_wp3_trap_bswap32(uint32_t v)
{
	return __builtin_bswap32(v);
}

struct NsWp3TrapLatchState {
	uint32_t latched_sdr1;               /* 0 when unlatched/off; fast-path guard word */
	uint32_t active_sdr1;                /* SDR1 for which ready_bits are accumulating */
	uint32_t ready_bits;                 /* NsWp3TrapLatchBit completion mask */
	uint32_t program_vec;                /* cached live [KDP+0x37c] handler */
	uint32_t rom_value_be;               /* big-endian (ROMBase + 0x10000) for [0] watch */
	const volatile uint32_t *lowmem0_host; /* direct NATMEM_EMU+0 host ptr when S1a armed */
	bool blocked;                        /* interlocked off by diagnostic/experiment flag */
	const char *blocked_reason;          /* NULL unless blocked */
	uint64_t fast_hits;
	uint64_t slow_calls;
	uint64_t seal_count;
	uint64_t invalidations;
	uint64_t lowmem0_rewrites;
};

inline NsWp3TrapLatchState &ns_wp3_trap_latch_state()
{
	static NsWp3TrapLatchState s = {};
	return s;
}

/* Single hot-path guard.  When NS_WP3=trap-latch is off, latched_sdr1 is
 * permanently 0, so the check short-circuits on one load and branch. */
static inline bool ns_wp3_trap_latch_fast_eligible(uint32_t sdr1)
{
	const uint32_t latched = ns_wp3_trap_latch_state().latched_sdr1;
	return latched != 0 && sdr1 == latched;
}

static inline void ns_wp3_trap_latch_note_sdr1(NsWp3TrapLatchState &s, uint32_t sdr1)
{
	if (sdr1 != s.active_sdr1) {
		if (s.latched_sdr1 != 0)
			s.invalidations++;
		s.latched_sdr1 = 0;
		s.ready_bits = 0;
		s.program_vec = 0;
		s.lowmem0_host = nullptr;
		s.active_sdr1 = sdr1;
	}
}

static inline void ns_wp3_trap_latch_mark(NsWp3TrapLatchState &s, uint32_t sdr1, uint32_t bit)
{
	if (sdr1 == 0)
		return;
	ns_wp3_trap_latch_note_sdr1(s, sdr1);
	s.ready_bits |= bit;
}

static inline void ns_wp3_trap_latch_invalidate(NsWp3TrapLatchState &s)
{
	if (s.latched_sdr1 != 0)
		s.invalidations++;
	s.latched_sdr1 = 0;
	s.ready_bits = 0;
	s.program_vec = 0;
	s.lowmem0_host = nullptr;
}

static inline void ns_wp3_trap_latch_reset_boot(NsWp3TrapLatchState &s)
{
	ns_wp3_trap_latch_invalidate(s);
	s.active_sdr1 = 0;
}

static inline void ns_wp3_trap_latch_set_blocked(NsWp3TrapLatchState &s, const char *reason)
{
	s.blocked = true;
	s.blocked_reason = reason;
	if (s.latched_sdr1 != 0)
		ns_wp3_trap_latch_invalidate(s);
}

static inline bool ns_wp3_trap_latch_try_seal(NsWp3TrapLatchState &s,
                                              uint32_t sdr1,
                                              uint32_t program_vec,
                                              uint32_t rombase,
                                              const volatile uint32_t *lowmem0_host)
{
	if (s.blocked || sdr1 == 0 || program_vec == 0)
		return false;
	if (sdr1 != s.active_sdr1)
		return false;
	if ((s.ready_bits & NS_TRAP_LATCH_ALL_MASK) != NS_TRAP_LATCH_ALL_MASK)
		return false;
	s.program_vec = program_vec;
	s.rom_value_be = ns_wp3_trap_bswap32(rombase + NS_WP3_TRAP_LATCH_ROM_ZERO_OFFSET);
	s.lowmem0_host = lowmem0_host;
	s.latched_sdr1 = sdr1;
	s.seal_count++;
	return true;
}

/* Check whether guest low-memory word [0] matches ROMBase+0x10000.
 * When lowmem0_host is non-null, reads directly in big-endian without an MMU consult. */
static inline bool ns_wp3_trap_latch_lowmem0_is_rom(const NsWp3TrapLatchState &s,
                                                    uint32_t fallback_word_be)
{
	const uint32_t raw_be = s.lowmem0_host ? *s.lowmem0_host : fallback_word_be;
	return raw_be == s.rom_value_be;
}

static inline void ns_wp3_trap_latch_report_exit()
{
	const NsWp3TrapLatchState &s = ns_wp3_trap_latch_state();
	fprintf(stderr,
	        "[WP3-TRAP-LATCH] fast_hits=%llu slow_calls=%llu sealed=%llu "
	        "invalidations=%llu lowmem0_rewrites=%llu bits=0x%x vec=%08x blocked=%s\n",
	        (unsigned long long)s.fast_hits,
	        (unsigned long long)s.slow_calls,
	        (unsigned long long)s.seal_count,
	        (unsigned long long)s.invalidations,
	        (unsigned long long)s.lowmem0_rewrites,
	        (unsigned)s.ready_bits,
	        (unsigned)s.program_vec,
	        s.blocked ? (s.blocked_reason ? s.blocked_reason : "yes") : "none");
}

#endif /* NS_WP3_TRAP_LATCH_H */
