/*
 *  pseudo_kernel.h - New Classic's host-side PseudoKernel (#2851, part of #2847)
 *
 *  EXPERIMENTAL, OPT-IN. The `newclassic` machine profile runs the retail v02.28
 *  ROM's 68k emulator with NO NanoKernel: the host builds the kernel data the
 *  emulator reads (KDP/EDP/ECB, interrupt masks, low-memory init) and serves
 *  its kernel calls (the emulator's `twi 31,r31,N` trap table and `sc`) from
 *  the CPU core's existing trap/syscall exit seam. This is the Apple Classic
 *  (Blue Box) shape: TruBlueEnvironment's PseudoKernel answered the same
 *  trap table from user mode. Design history and evidence: issue #2851 (PK-0
 *  .. PK-14). Sources and licensing: the header of machine/pseudo_kernel.cpp.
 *
 *  Nothing here runs on the paravirtual or newworld profiles, except the
 *  default-off, read-only NS_PK_REF_DUMP reference capture, which only reads
 *  guest state and prints it.
 */

#ifndef PSEUDO_KERNEL_H
#define PSEUDO_KERNEL_H

#include "sysdeps.h"

struct powerpc_registers;

/* Fixed retail v02.28 geometry, all VERIFIED from the ROM's own ConfigInfo at
 * decoded 0x30d000 (+0x9c..+0xac, +0x78/+0x7c/+0x80/+0x84) and the emulator
 * bytes at decoded 0x36e8b0..0x36e960. The newclassic profile refuses to start
 * if the loaded ROM's ConfigInfo disagrees, so these are checks, not guesses. */
enum {
	PK_LA_EMULATOR_CODE   = 0x68060000u,  /* ConfigInfo+0xac */
	PK_LA_DISPATCH_TABLE  = 0x68080000u,  /* ConfigInfo+0xa8 */
	PK_LA_KERNEL_DATA     = 0x68ffe000u,  /* ConfigInfo+0xa0 (== KERNEL_DATA_BASE) */
	PK_LA_EMULATOR_DATA   = 0x68fff000u,  /* ConfigInfo+0xa4 */
	PK_ECB_OFFSET         = 0x100u,       /* ConfigInfo+0x78 */
	PK_IPL_VALUE_OFFSET   = 0x70u,        /* ConfigInfo+0x7c */
	PK_ENTRY_OFFSET       = 0xe8b0u,      /* ConfigInfo+0x80 EmulatorEntryOffset */
	PK_TRAP_TABLE_OFFSET  = 0xe8c0u,      /* ConfigInfo+0x84 KernelTrapTableOffset */
	PK_ARENA_BASE         = 0x68000000u,  /* arena = decoded ROM 0x300000..0x400000 */
	PK_ARENA_SIZE         = 0x00100000u,
	PK_ARENA_ROM_OFFSET   = 0x300000u
};

/* NS_PK_REF_DUMP (step 0, default off, read-only, any profile): one-shot
 * register + KDP/EDP/low-memory dumps at the emulator's cold entry (e8b0), its
 * first KCall (e8c0), its reset continuation (e964) and the first arena block
 * with a ROM 68k r24. Also raises the always-on `sc` selector census from 16
 * to 160 distinct selectors (glue exc_sc_sel_counts). */
extern bool PkRefDumpArmed(void);

/* Block-entry hook. ppc-cpu.cpp calls it from the DR dispatch hook only while
 * g_pk_block_hook_state != 0 (-1 = not yet decided; first call decides). */
extern int g_pk_block_hook_state;
extern void PkBlockHook(powerpc_registers *r, uint32 bpc);

/* newclassic witness, called from the SAME two sites that increment the
 * heartbeat's per-region block counters (jit: after the block ran; interp:
 * at the decode-cache block). Run 1/2 showed the observer hook above is not
 * on the path these arena blocks take on this profile, so the scored token
 * lives where jARN is counted. g_pk_count_hook_state: -1 undecided, 0 off. */
extern int g_pk_count_hook_state;
/* #2871/#2882 NS_READY_CPU: New Classic PK work counters at [READY] ([PK-HB] ready +
 * [PK-K]); called from emul_op.cpp's receipt. Prints nothing on other profiles. */
extern void PkReadyWork(void);
extern void PkCountHook(const powerpc_registers *r, uint32 bpc);

/* newclassic crash path (glue sigsegv_handler): prints the final counters
 * and the block trail before the normal fatal dump. No-op elsewhere. */
extern void PkHostFaultReport(uint64 host_ea);

/* Safe non-RAM/DT/arena guest-range check for host RPC readers on NewClassic. */
extern bool PkGuestRangeMapped(uint32 addr, uint32 len);

/* newclassic only. Called from InitAll after the legacy KernelData forge:
 * authors every kernel word the emulator reads, each with a [PK-FORGE]
 * receipt, and prints the [PK] ... built token. Returns false (and the boot
 * stops) on any ConfigInfo mismatch. */
extern bool PkBuildKernelState(void);

/* newclassic only. Maps the 1 MiB arena at 0x68000000 and copies decoded ROM
 * 0x300000..0x400000 into it (after PatchROM), the placement the Trampoline
 * gives the product boot. Returns the cold entry PC (0x6806e8b0) or 0. */
extern uint32 PkPrepareArena(void);

/* newclassic only: the 32 GPRs for the cold entry, as the live NK's
 * InitEmulator hands them over (step-0 reference: r3 = EDP, r4 =
 * DispatchTable, every other GPR, including r1 and r31, zero). The glue
 * copies them with the public gpr() accessor (regs_ptr() is private there). */
extern void PkColdEntryGprs(uint32 gpr[32]);

/* newclassic only: the trap-taken (`twi`/`tw`) and `sc` seams. Return true
 * when the PseudoKernel consumed the event (registers already updated, or a
 * clean halt requested). */
extern bool PkHandleTrap(powerpc_registers *r, uint32 opcode);
extern bool PkHandleSyscall(powerpc_registers *r);
/* newclassic only (PK-2 item 2): the host interrupt poll (glue HandleInterrupt,
 * CPU thread, block boundary). Fires due MP timers and ORs queued software-
 * interrupt CR bits into blue's 68k context; posts no hardware 68k level. */
extern void PkHandleInterrupt(powerpc_registers *r);

/* newclassic only (PK-10): the 60 Hz VBL rail. OP_IRQ calls this from the
 * level-1 stub the PK installs at the ROM's 68k level-1 dispatcher entry
 * (rom_patches.cpp). Retires the PK-posted level; returns 1 when a VBL tick is
 * due (the ROM 60 Hz body then runs Ticks++ and the VBL queue), else 0. */
extern uint32 PkVblIrqService(void);
extern bool PkVblRailEnabled(void);
/* newclassic only (#3739): paravirtual Ethernet NDRV + level-1 IRQ rail,
 * active when an `ether` pref is configured and not disabled (`nonet` /
 * NS_PK_ETHER=0). Kept false on diskless/no-net profiles. */
extern bool PkEthernetEnabled(void);
/* newclassic only (#2851): run the cursor task (JCrsrTask, $08EE) for a due
 * VBL tick, standing in for the display VBL interrupt New Classic lacks. Call
 * from OP_IRQ after PkVblIrqService returned 1. See pseudo_kernel.cpp. */
extern void PkVblCursorService(void);
/* newclassic only: bring Ticks ($16A) up to the wall clock now (it only moves
 * forward). Called by the host poll and before each ADB drain so input events
 * are stamped with a current Ticks. */
extern void PkTicksRefresh(void);

/* newclassic only (PK-1 item 1): registers the mac-io latch region on the
 * MMIO bus and activates the bus. No-op (true) on other profiles. */
extern bool PkRegisterDevices(void);

/* PK-1 item 6: NS_PK_KTRACE kernel-boundary trace (default off, read-only,
 * any profile). kind = "SC" | "KCALL" | "DEC" | "EXT"; code = selector r0 /
 * slot / count; g = r0..r31; kdp/ecb = live KDP base and ECB address (0 =
 * keep the previous). The block hook prints the sc result at srr0+4. */
extern bool PkKtraceArmed(void);
extern "C" void PkKtraceEvent(const char *kind, uint32 code, uint32 srr0, uint32 lr,
                              const uint32 *g, uint32 kdp, uint32 ecb);
extern "C" void PkKtraceSummary(void);
extern "C" void PkKtraceMark(const char *what);
/* Member-context helper for the CPU core (needs gpr()/lr()/sdr1_reg()). */
#define PK_KT_FROM_CPU(kind, code, srr0)                                          \
	do {                                                                         \
		if (__builtin_expect(PkKtraceArmed(), false)) {                          \
			uint32 pk_kt_g_[32];                                                 \
			for (int pk_kt_i_ = 0; pk_kt_i_ < 32; pk_kt_i_++)                     \
				pk_kt_g_[pk_kt_i_] = gpr(pk_kt_i_);                              \
			PkKtraceEvent((kind), (code), (srr0), lr(), pk_kt_g_,                \
			              ns_nk_live_kdp_base(sdr1_reg()), 0);                     \
		}                                                                        \
	} while (0)

#endif
