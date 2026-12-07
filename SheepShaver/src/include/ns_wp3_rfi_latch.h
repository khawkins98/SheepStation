/*
 *  ns_wp3_rfi_latch.h - #3116/#3220 WP3 latched real-mode RFI fast path
 *  (NS_WP3=rfi-latch; opt-in, default OFF).
 *
 *  WHY (technical).  In-process PC sampling (#3174/#3220) measured execute_rfi
 *  at 2.9% of total on-CPU emulation-thread time (~26.5M rfis per standard
 *  install, ~6.6M per installed-disk boot):
 *   - K6 ns_m18_ipl_mirror_ext_rfi (~19.9M calls/install, 91.9% equal) does
 *     two vm_read_memory_2 -> pml_live_consult_ea -> DBAT walk calls on every
 *     ext_rfi_pc return even though MSR[DR]==0 (real mode, PA==EA).
 *   - K8 ns_m18_swi_mailbox_deliver (~10.7M calls/install, 99.65% no-op with
 *     live[+0x1d0]==0 && forge[+0x1d0]==0) does 4x ReadMacInt32 + 1x
 *     WriteMacInt32(0) -> 5x pml_live_consult_ea + DBAT walks on every arena
 *     return even when both mailbox level words are zero.
 *   - 8+ cross-TU default-off observer calls and redundant PagedMmuEnabled /
 *     NsNativeTransitionCapture checks run on every rfi.
 *
 *  DESIGN.  Header-only pure state machine shared between the emulator and
 *  test_ns_wp3_rfi_latch:
 *   1. Before sealing (or whenever any diagnostic/experiment/v02.13/redirect
 *      flag interlocks it off), latched_sdr1 stays 0 and execute_rfi runs the
 *      exact unmodified slow path (a single not-taken load + branch).
 *   2. Once SDR1 is non-zero, ext_rfi_pc is non-zero, MSR[DR]==0, and PML
 *      certifies that neither live_edp nor forge_edp overlaps any OF /mmu map
 *      (and verify_identity / identity_page_profile are off), the latch seals
 *      direct host pointers to live_edp+{0x70,0x1d0} and forge_edp+{0x70,0x1d0}
 *      computed once via vm_do_get_real_address_width() in real mode.
 *   3. On every sealed real-mode (MSR[DR]==0) rfi whose SDR1, reload_end, and
 *      PML real-mode-identity generation still match (and no dynamic observer
 *      is active):
 *        - At ext_rfi_pc, K6 IPL sync compares raw big-endian halfwords via
 *          direct host pointers and writes only on difference (emitting the
 *          first 16 [IPL-MIRROR-RFI] lines identically).
 *        - At ext_rfi_pc returning to the 68k arena, K8 SWI checks
 *          (*live_swi_host | *forge_swi_host); when zero it skips the 5x MMU
 *          consults (proven no-op), and when non-zero it delegates to the
 *          exact unmodified ns_m18_swi_mailbox_deliver(sdr1).
 *        - Computes next_pc / next_msr identically to ExcRfi(), updates MSR
 *          (+ pml_live_notify_msr if armed) and PC, retires ns_ext_gen_active,
 *          and invokes represent_msr_irq/present_exact_msr_irq on EE 0->1.
 *   4. Any mtsdr1 (execute_mtspr SPR_SDR1) or boot-latch reset invalidates
 *      latched_sdr1 back to 0. Any DR=1 rfi, reload_end change, PML OF-map /
 *      reset / verify change, or active dynamic observer (wp4_ext_trial,
 *      ext_eoi_rfi_sample_budget, edp_redirect_live_edp, split/xlate/fl HLE
 *      scope, vector_restart_armed, copy_call_observer_on) falls back cleanly
 *      to the unmodified slow path.
 */
#ifndef NS_WP3_RFI_LATCH_H
#define NS_WP3_RFI_LATCH_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

static const uint32_t NS_WP3_RFI_MSR_MASK = 0x0200FF77u; /* matches EXC_RFI_MSR_MASK */
static const uint32_t NS_WP3_RFI_S1_LOW_BOUND = 0x00c00000u;
static const uint32_t NS_WP3_RFI_IPL_OFF = 0x70u;
static const uint32_t NS_WP3_RFI_SWI_LEVEL_OFF = 0x1d0u;
static const uint32_t NS_WP3_RFI_MSR_DR = 0x10u;
static const uint32_t NS_WP3_RFI_MSR_EE = 0x8000u;

static inline uint16_t ns_wp3_rfi_be16_to_host(uint16_t v)
{
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
	return v;
#else
	return __builtin_bswap16(v);
#endif
}

/* Exact ExcRfi transition math (verified against exc_core.h EXC_RFI_MSR_MASK). */
static inline void ns_wp3_rfi_compute(uint32_t srr0, uint32_t srr1, uint32_t old_msr,
                                      uint32_t *out_pc, uint32_t *out_msr)
{
	*out_pc = srr0 & ~3u;
	*out_msr = (srr1 & NS_WP3_RFI_MSR_MASK) | (old_msr & ~NS_WP3_RFI_MSR_MASK);
}

struct NsWp3RfiLatchState {
	uint32_t latched_sdr1;                   /* 0 when unlatched/off; fast-path guard word */
	uint32_t ext_rfi_pc;                     /* cached ExcRelocatedNkRfiPC(sealed_reload_end) */
	uint32_t sealed_reload_end;              /* g_exc_riser_window.reload_end at seal */
	uint32_t sealed_pml_gen;                 /* g_pml_real_mode_identity_gen at seal */
	uint32_t sealed_edp_live;                /* 0 in two-page mode; live_edp in Stage 6 one-page mode */
	uint32_t live_ipl_addr;                  /* live_edp + 0x70 (cold [IPL-MIRROR-RFI] log) */
	uint32_t forge_ipl_addr;                 /* forge_edp + 0x70 (cold [IPL-MIRROR-RFI] log) */
	volatile uint16_t *live_ipl_host;        /* direct host ptr to live_edp + 0x70 (BE) */
	volatile uint16_t *forge_ipl_host;       /* direct host ptr to forge_edp + 0x70 (BE) */
	const volatile uint32_t *live_swi_host;  /* direct host ptr to live_edp + 0x1d0 */
	const volatile uint32_t *forge_swi_host; /* direct host ptr to forge_edp + 0x1d0 */
	bool ipl_mirror_enabled;                 /* MachineProfileIsNewWorld() && NS_M18_IPL_MIRROR */
	bool swi_mailbox_enabled;                /* ns_m18_swi_mailbox_is_enabled() */
	bool notify_pml_msr;                     /* mirrors set_msr_architectural PML notify */
	bool blocked;                            /* interlocked off by diagnostic/experiment flag */
	const char *blocked_reason;              /* NULL unless blocked */
	uint32_t ipl_fast_logged;                /* caps cold [IPL-MIRROR-RFI] logs at 16 */
	uint64_t fast_hits;
	uint64_t slow_calls;
	uint64_t ipl_copies;
	uint64_t swi_slow;
	uint64_t seal_count;
	uint64_t invalidations;
};

inline NsWp3RfiLatchState &ns_wp3_rfi_latch_state()
{
	static NsWp3RfiLatchState s = {};
	return s;
}

/* Fast-path eligibility guard.  Requires real mode (MSR[DR]==0) so that
 * live_edp and forge_edp are guaranteed PA==EA outside OF maps, and verifies
 * SDR1, reload_end, and the PML real-mode-identity generation have not changed. */
static inline bool ns_wp3_rfi_latch_fast_eligible(const NsWp3RfiLatchState &s,
                                                  uint32_t sdr1,
                                                  uint32_t old_msr,
                                                  uint32_t cur_reload_end,
                                                  uint32_t cur_pml_gen)
{
	return s.latched_sdr1 != 0 &&
	       sdr1 == s.latched_sdr1 &&
	       (old_msr & NS_WP3_RFI_MSR_DR) == 0 &&
	       cur_reload_end == s.sealed_reload_end &&
	       cur_pml_gen == s.sealed_pml_gen;
}

static inline void ns_wp3_rfi_latch_invalidate(NsWp3RfiLatchState &s)
{
	if (s.latched_sdr1 != 0)
		s.invalidations++;
	s.latched_sdr1 = 0;
	s.ext_rfi_pc = 0;
	s.sealed_reload_end = 0;
	s.sealed_edp_live = 0;
	s.live_ipl_host = nullptr;
	s.forge_ipl_host = nullptr;
	s.live_swi_host = nullptr;
	s.forge_swi_host = nullptr;
}

static inline void ns_wp3_rfi_latch_reset_boot(NsWp3RfiLatchState &s)
{
	ns_wp3_rfi_latch_invalidate(s);
	s.ipl_fast_logged = 0;
}

static inline void ns_wp3_rfi_latch_set_blocked(NsWp3RfiLatchState &s, const char *reason)
{
	s.blocked = true;
	s.blocked_reason = reason;
	if (s.latched_sdr1 != 0)
		ns_wp3_rfi_latch_invalidate(s);
}

/* Seal the RFI fast path for the active SDR1.  Caller must have already
 * verified startup/diagnostic interlocks and PML real-mode identity for both
 * live_edp and forge_edp, and computed live_edp_host / forge_edp_host while
 * MSR[DR]==0. */
static inline bool ns_wp3_rfi_latch_try_seal(NsWp3RfiLatchState &s,
                                             uint32_t sdr1,
                                             uint32_t old_msr,
                                             uint32_t ext_rfi_pc,
                                             uint32_t reload_end,
                                             uint32_t pml_gen,
                                             uint32_t live_edp,
                                             uint32_t forge_edp,
                                             uint8_t *live_edp_host,
                                             uint8_t *forge_edp_host,
                                             bool ipl_mirror_enabled,
                                             bool swi_mailbox_enabled,
                                             bool notify_pml_msr)
{
	if (s.blocked || sdr1 == 0 || ext_rfi_pc == 0)
		return false;
	if ((old_msr & NS_WP3_RFI_MSR_DR) != 0)
		return false;
	if (live_edp < NS_WP3_RFI_S1_LOW_BOUND || forge_edp < NS_WP3_RFI_S1_LOW_BOUND)
		return false;
	if (live_edp == forge_edp)
		return false;
	if ((live_edp & 0xfffu) != 0 || (forge_edp & 0xfffu) != 0)
		return false;
	if (!live_edp_host || !forge_edp_host)
		return false;

	s.ext_rfi_pc = ext_rfi_pc;
	s.sealed_reload_end = reload_end;
	s.sealed_pml_gen = pml_gen;
	s.sealed_edp_live = 0;
	s.live_ipl_addr = live_edp + NS_WP3_RFI_IPL_OFF;
	s.forge_ipl_addr = forge_edp + NS_WP3_RFI_IPL_OFF;
	s.live_ipl_host = reinterpret_cast<volatile uint16_t *>(live_edp_host + NS_WP3_RFI_IPL_OFF);
	s.forge_ipl_host = reinterpret_cast<volatile uint16_t *>(forge_edp_host + NS_WP3_RFI_IPL_OFF);
	s.live_swi_host = reinterpret_cast<const volatile uint32_t *>(live_edp_host + NS_WP3_RFI_SWI_LEVEL_OFF);
	s.forge_swi_host = reinterpret_cast<const volatile uint32_t *>(forge_edp_host + NS_WP3_RFI_SWI_LEVEL_OFF);
	s.ipl_mirror_enabled = ipl_mirror_enabled;
	s.swi_mailbox_enabled = swi_mailbox_enabled;
	s.notify_pml_msr = notify_pml_msr;
	s.latched_sdr1 = sdr1;
	s.seal_count++;
	return true;
}

/* #3398: Seal the RFI fast path in WP3-K Stage 6 one-page EDP mode.
 * WHY (technical): Once Stage 6 activates (ns_edp_stage6_armed &&
 * ns_edp_redirect_live_edp == live_edp), live EDP and forge EDP resolve to the
 * exact same host page, so K6 (ns_m18_ipl_mirror_ext_rfi: live == forge) and
 * K8 (ns_m18_swi_mailbox_deliver: early return on ns_edp_redirect_live_edp != 0)
 * are proven no-ops. Disabling both on the fast path avoids redundant MMU
 * consults on every ext_rfi_pc while execute_rfi() checks
 * ns_edp_redirect_live_edp == sealed_edp_live so any Stage 6 reset or mismatch
 * immediately falls back to the slow path.
 * WHY (plain): With one shared EDP page there is nothing to copy between two
 * EDP copies on interrupt return, so the RFI fast path can run under Coherent
 * VM-on without sealing two distinct host page pointers. */
static inline bool ns_wp3_rfi_latch_try_seal_one_page(NsWp3RfiLatchState &s,
                                                      uint32_t sdr1,
                                                      uint32_t old_msr,
                                                      uint32_t ext_rfi_pc,
                                                      uint32_t reload_end,
                                                      uint32_t pml_gen,
                                                      uint32_t live_edp,
                                                      bool notify_pml_msr)
{
	if (s.blocked || sdr1 == 0 || ext_rfi_pc == 0)
		return false;
	if ((old_msr & NS_WP3_RFI_MSR_DR) != 0)
		return false;
	if (live_edp < NS_WP3_RFI_S1_LOW_BOUND || (live_edp & 0xfffu) != 0)
		return false;

	s.ext_rfi_pc = ext_rfi_pc;
	s.sealed_reload_end = reload_end;
	s.sealed_pml_gen = pml_gen;
	s.sealed_edp_live = live_edp;
	s.live_ipl_addr = 0;
	s.forge_ipl_addr = 0;
	s.live_ipl_host = nullptr;
	s.forge_ipl_host = nullptr;
	s.live_swi_host = nullptr;
	s.forge_swi_host = nullptr;
	s.ipl_mirror_enabled = false;
	s.swi_mailbox_enabled = false;
	s.notify_pml_msr = notify_pml_msr;
	s.latched_sdr1 = sdr1;
	s.seal_count++;
	return true;
}

/* Direct-pointer K6 IPL halfword sync.  Compares raw big-endian halfwords;
 * writes only when they differ and returns true with the host-order value
 * copied for cold logging. */
static inline bool ns_wp3_rfi_latch_ipl_sync(NsWp3RfiLatchState &s,
                                             uint16_t *out_copied_host = nullptr)
{
	const uint16_t live_be = *s.live_ipl_host;
	const uint16_t forge_be = *s.forge_ipl_host;
	if (live_be == forge_be)
		return false;
	*s.forge_ipl_host = live_be;
	s.ipl_copies++;
	if (out_copied_host)
		*out_copied_host = ns_wp3_rfi_be16_to_host(live_be);
	return true;
}

/* Direct-pointer K8 SWI mailbox zero check.  When both +0x1d0 level words are
 * zero (endian-independent), ns_m18_swi_mailbox_deliver is a proven no-op. */
static inline bool ns_wp3_rfi_latch_swi_nonzero(const NsWp3RfiLatchState &s)
{
	return ((*s.live_swi_host) | (*s.forge_swi_host)) != 0u;
}

static inline void ns_wp3_rfi_latch_report_exit()
{
	const NsWp3RfiLatchState &s = ns_wp3_rfi_latch_state();
	fprintf(stderr,
	        "[WP3-RFI-LATCH] fast_hits=%llu slow_calls=%llu ipl_copies=%llu "
	        "swi_slow=%llu sealed=%llu invalidations=%llu ext_rfi=%08x blocked=%s\n",
	        (unsigned long long)s.fast_hits,
	        (unsigned long long)s.slow_calls,
	        (unsigned long long)s.ipl_copies,
	        (unsigned long long)s.swi_slow,
	        (unsigned long long)s.seal_count,
	        (unsigned long long)s.invalidations,
	        (unsigned)s.ext_rfi_pc,
	        s.blocked ? (s.blocked_reason ? s.blocked_reason : "yes") : "none");
}

#endif /* NS_WP3_RFI_LATCH_H */
