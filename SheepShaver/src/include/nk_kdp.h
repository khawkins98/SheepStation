/*
 *  nk_kdp.h - NanoKernel live KDP-base follow mechanism (S3 A1, reusable for S4).
 *
 *  The real NanoKernel relocates its kernel-data page (KDP) to RAM-top and
 *  self-publishes its exception vectors / ECB there, then OVERRIDES the
 *  Trampoline's initial base. The NK places KDP by its own Init.s formula
 *
 *      KDP_base = (SDR1 & 0xFFFF0000) - 0x2000
 *
 *  (e.g. live HTAB 0x0fe00000 -> KDP 0x0fdfe000) and then FINDS it through
 *  SPRG0 (EWA), never through SDR1 again. The forge's KERNEL_DATA_BASE
 *  (0x68ffe000) is stale + dead-to-guest once the real NK runs, so any newworld
 *  supervisor-path read of a KDP-relative cell (exception vectors, ECB, ...) must
 *  follow the LIVE base, not the constant.
 *
 *  The live base is the per-boot NanoKernel identity (nk_kdp_identity.h), not
 *  the CURRENT SDR1: supervisor code may install its own HTAB without moving
 *  KDP (Virtual PC 6.1 does, 2026-12-12). The identity is established at the
 *  kernel's first SDR1 install and only moves on a relocation the kernel's own
 *  SPRG0 vouches for; the `sdr1` argument below is used only before the
 *  identity exists or under the NS_NK_KDP_FROM_SDR1=1 A/B escape.
 *
 *  This is the single shared accessor for that mechanism. It recurs: S4's disk
 *  `krnl 0` was recorded as relocating the KDP AGAIN (old -> new KDP). That
 *  install writes SDR1 before SPRG0, so the identity first sees it as foreign
 *  and promotes it only by late reconciliation (nk_kdp_identity.h, NAMED
 *  RISK). Route ALL newworld-reachable KDP reads through here rather than
 *  duplicating the formula.
 *
 *  Gating / safety:
 *   - Only reached on the newworld supervisor path (callers are gated).
 *   - Opt-out NS_M18_NK_KDP_LIVE=0 reverts to the forge base for A/B bisection.
 *   - SDR1-sanity: if HTAB is unset (htab==0) fall back to the forge base.
 *   - With the env opt-out OR htab==0 the result is byte-identical to the legacy
 *     KERNEL_DATA_BASE (0x68ffe000), preserving the paravirtual path exactly.
 */

#ifndef NK_KDP_H
#define NK_KDP_H

#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include "machine_profile.h"
#include "nk_kdp_identity.h"

/* The forge / Trampoline-initial kernel-data base. Equal to KERNEL_DATA_BASE
 * (cpu_emulation.h); kept as a literal here so this header stays dependency-free
 * and usable from the pure-ish CPU core as well as the glue.
 *
 * ⚠ DEAD-END PATH (analogous to the LIGHT-vs-HEAVY 68k split): the forge base is the
 * Trampoline's INITIAL placeholder. Once the real NanoKernel runs it relocates its KDP to
 * the LIVE base (the per-boot identity, below) and builds its vectors/ECB/ConfigInfo THERE — the
 * forge base is then STALE + dead-to-guest. The LIVE base is the default for every
 * supervisor-path KDP read (ns_nk_live_kdp_base below; default-ON). The forge page itself
 * is NOT removable yet — it is still load-bearing for (a) trampoline-era setup that runs
 * before SDR1/the live KDP is knowable (KernelDataAddr writes: emul_op.cpp DR-activation,
 * main.cpp XLM_KERNEL_DATA, ROM patches) and (b) hardcoded guest reads baked to 0x68ffe000
 * (the 'pwpc' ConfigInfo read), bridged by the CFGINFO_MIRROR poke (#7). Full removal =
 * KDP UNIFICATION (alias forge→live, or make all consumers SDR1-derive) — the #7 retire,
 * an M1-family milestone. */
#define NK_KDP_FORGE_BASE 0x68ffe000u

static inline uint32_t ns_nk_live_kdp_base(uint32_t sdr1)
{
	static int s_live = -1;
	if (s_live < 0) {
		s_live = MachineFrontierGate("NS_M18_NK_KDP_LIVE") ? 1 : 0;
		/* ⚠ LOUD WARNING when the DEAD-END forge path is invoked by hand. NS_M18_NK_KDP_LIVE=0
		 * reverts the supervisor-path KDP reads from the LIVE base (where the real NK builds)
		 * to the STALE forge base (dead-to-guest once the NK runs). It exists ONLY for A/B
		 * bisection; it is NOT a viable boot path. */
		if (s_live == 0)
			fprintf(stderr, "[NK-KDP] ⚠⚠ NS_M18_NK_KDP_LIVE=0 — supervisor KDP reads reverted to the "
			        "STALE FORGE base 0x%08x. This is the DEAD-END path (the real NK builds at the "
			        "LIVE SDR1-derived base); A/B-bisection ONLY, NOT a viable boot. I hope you know "
			        "what you're doing.\n", NK_KDP_FORGE_BASE);
	}
	if (!s_live)
		return NK_KDP_FORGE_BASE;
	/* Identity KDP once the kernel has installed SDR1; before that (and under
	 * the NS_NK_KDP_FROM_SDR1=1 escape) the historical derivation from `sdr1`,
	 * with htab==0 still meaning "no SDR1 yet" -> forge. */
	const uint32_t kdp = ns_nk_identity_kdp_for(sdr1);
	return kdp ? kdp : NK_KDP_FORGE_BASE;
}

/* S3 ECB re-publish (write-side use of the KDP-follow mechanism; impl in
 * sheepshaver_glue.cpp). The producer builds the ECB at the forge KDP at trampoline
 * time — before the NK sets SDR1, so the live KDP isn't knowable then. Call this from
 * the PROGRAM-trap seam (the NK's slot-0 service trap): it is post-NK-KDP-init (the NK
 * has already self-published +0x37c) yet before the slot-0 handler consumes the ECB on
 * the same invocation — publish-before-consume. (First-SDR1-set is too early: the NK's
 * own KDP self-publish runs after SDR1 and clobbers an early write.) It re-publishes the
 * ECB at the live KDP so the NK's slot-0 service finds it. One-shot, gated
 * newworld+NK-supervisor, opt-out NS_M18_ECB_REPUBLISH_OFF=1. */
void ns_nk_republish_ecb_live(uint32_t sdr1);

/* NS_M18 S2 attempt-3 — EARLY LIGHT resume-PC redirect. NS_M18_LIVE_KDP is
 * default-on for NewWorld; the redirect itself arms only when the centralized
 * HEAVY-default selector explicitly chooses the LIGHT contingency.
 * Primary seam for the LIGHT first-launch fix: call ns_nk_republish_ecb_live from a
 * decode-cache block-entry hook that spans the NK CB-init seam (0x503109ec / reloc
 * 0x00f109ec) — AFTER the NK writes [KDP+0x648] (0x503107fc) and BEFORE the scheduler reads
 * it (lwz r10,0x648 @0x503113fc) — so the arena→static redirect of the scheduler-launch
 * resume PC wins the race and the first launch never traps. ns_m18_light_early_armed()
 * mirrors ns_checkpoint_snapshot_armed() (cache -1->0/1). ns_m18_light_early_redirect() is a
 * one-shot block-span check. impl in glue. */
int  ns_m18_light_early_armed(void);
void ns_m18_light_early_redirect(uint32_t block_pc, int block_size, uint32_t sdr1);

/* Capture the Trampoline-produced InfoRecord pointers from NKBuiltinInit's
 * r4/r9 arguments at the exact staged NanoKernel entry. Older ROMs do not
 * necessarily copy these records into the later SDR1-derived IRP, so consumers
 * that bridge Trampoline outputs must retain producer addresses rather than
 * infer fixed live-KDP offsets. The implementation independently validates
 * ProcessorInfo and Hnfo before retaining either pointer. */
void ns_m18_capture_trampoline_hwinfo(uint32_t block_pc,
					  uint32_t r3_config_info,
                                      uint32_t r4_processor_info,
					  uint32_t r5_system_info,
                                      uint32_t r9_hwinfo);

/* #1523: observer-only custody for the relocated v02.27 continuation.  Arm is
 * resolved at the first outer execute() prologue, before either supported lane;
 * a process that never reaches that prologue has no entry packet and is incomplete.
 * Observe is called with materialized architectural registers immediately
 * before either native-JIT or cached-interpreter block execution. */
enum NsChrpRelocatedLane {
	NS_CHRP_RELOCATED_LEGACY_NATIVE_JIT = 1,
	NS_CHRP_RELOCATED_CACHED_INTERPRETER = 2
};
void ns_chrp_relocated_entry_arm(int canonical_route);
void ns_chrp_relocated_entry_observe(uint32_t block_pc,
                                     uint32_t r4_processor_info,
                                     uint32_t r9_hwinfo,
                                     enum NsChrpRelocatedLane lane);

/* NS_M18 B2 step 2 (HEAVY/LLE) - per-twi-trap launch-CB propagation: copy e904's
 * continuation/R3/R4 from the EDP CB into the live CB ReturnFromException reads, gated on
 * the EDP CB being populated. Does NOT touch the universal save base [KDP-0x14]. Gated
 * NS_M18_HEAVY_68K + arena window; impl in glue; called from the twi-trap handler. */
void ns_m18_heavy_resume_redirect(uint32_t sdr1, uint32_t trap_pc);

/* #336: surgical software-interrupt mailbox coherence for the arena-relocated
 * 68k emulator. The ROM producer and NanoKernel own every transported value;
 * these helpers only bridge the producer-derived table offset and active
 * level/EventGroup ID across NewSheep's split forge/live EmulatorData pages. */
void ns_m18_swi_mailbox_publish_layout(uint32_t sdr1);
void ns_m18_swi_mailbox_deliver(uint32_t sdr1);
void ns_m18_swi_mailbox_deliver_v0213(uint32_t sdr1);

/* NS_M18 dr68k=0 fix — Part-1 (the EDP VALUE), gated NS_M18_LIVE_KDP
 * (default-ON for NewWorld via MachineFrontierGate; `=0` opts out).
 * At the live mtspr-SDR1 seam — which the producer-register evidence proves runs
 * BEFORE the guest producer InitEmulator (0x50310960) reads ConfigInfo.LA_EmulatorData
 * (runtime ConfigInfo @ guest 0x3000, +0xa4 = guest [0x30a4]) — repin that input from
 * the host FORGE EDP (KERNEL_DATA_BASE+0x1000 = 0x68fff000) to the LIVE EDP
 * (live_kdp+0x1000). InitEmulator's own `stw r12,0x94(r11)` then lands the LIVE EDP in
 * blue's LIVE CB (ECB+0x194 = CB.FaultSrcR3 = the exception-return launch r3 read at
 * 0x50313c5c). The honest input-correction half of the dr68k=0 fix: the GUEST does its
 * own write. Derived from SDR1, never hardcoded (Stop-rule #6). impl in glue. */
void ns_m18_configinfo_repin_edp(uint32_t sdr1);
/* NS_M18_EDP_PAGEMAP (default-OFF) — MEASURED NO-GO Option-B for the EmulatorData forge/live
 * split. Our paged MMU does NOT walk the NK PageMap for EA 0x68fff000 (pml classifies it IDENTITY;
 * the DR emulator direct-addresses through NATMEM_EMU, bypassing the pml consult), so the intended
 * faithful equivalent of the missing PageMap PTE was a HOST page alias (forge EDP 0x68fff000 ->
 * shared backing with live EDP live_kdp+0x1000, both NATMEM views, at the pre-launch mtsdr1 seam).
 * The same-cell ACCEPTANCE passes but the boot REGRESSES (delivered_ext 15->0): a whole-page alias
 * collapses the DELIBERATE forge-vs-live CB divergence (forge FaultSrcPC=6806e8b0 arena entry vs
 * live 6806e964 producer continuation) that the arena-relocation machinery relies on. Kept
 * default-OFF as a recorded negative + reusable same-cell probe. See the full verdict + evidence in
 * the impl comment (glue). */
void ns_m18_edp_pagemap_alias(uint32_t sdr1);
/* DIAGNOSTIC (default-OFF, gated NS_DIAG_SEED_DISPATCH): causal test for dr68k=0 —
 * seeds live dispatch-context fields (+0x5a0/+0x5a4/+0x5a8) from the forge KDP. */
void ns_diag_seed_dispatch_live(uint32_t sdr1);

/* NS_M18 Leg-C (Operation NewSheep) — the gated System-task firmware shim. Default-OFF
 * (NS_M18_SYSTASK_SHIM), co-gated to the three-gate LLE config (NK_SUPERVISOR ∧ PAGED_MMU,
 * trampoline implied at the seam). At the republish seam it causes the GUEST to run the
 * real relocated NK MakeUnready/MakeReady on the pre-existing System task ([live_KDP-8]),
 * setting the prio-2 bit so the NK dispatches the 68k System task (dr68k→1). Firmware not
 * forge: the real NK routines do the queue work; the shim never writes the links itself.
 * Spec: docs/archive/2026-06/newsheep-dr68k/2026-06-17-legc-systask-shim-implementation.md §9. */
void ns_m18_systask_shim(uint32_t sdr1);

/* #3116/#3220 WP3 (NS_WP3=rfi-latch): read-only status query so the latched
 * RFI fast path can resolve SWI mailbox enablement once at seal time. (Its
 * vector-restart test observer flag went with that retired fixture, #2210.) */
int ns_m18_swi_mailbox_is_enabled(void);

#endif /* NK_KDP_H */
