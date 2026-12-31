/*
 *  ppc-registers.hpp - PowerPC registers definition
 *
 *  Kheperix (C) 2003-2005 Gwenole Beauchesne
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

#ifndef PPC_REGISTERS_H
#define PPC_REGISTERS_H

#include <cstddef>
#include "cpu/ppc/ppc-bitfields.hpp"

/**
 *		Condition Register
 **/

class powerpc_cr_register
{
	uint32 cr;
public:
	bool test(int condition) const;
	void set(uint32 v);
	uint32 get() const;
	void clear(int crfd);
	void set(int crfd, uint32 v);
	uint32 get(int crfd) const;
	void set_so(int crfd, bool v);
	void compute(int crfd, int32 v);
};

inline void
powerpc_cr_register::clear(int crfd)
{
	cr &= ~(0xf << (28 - 4 * crfd));
}

inline void
powerpc_cr_register::set(int crfd, uint32 v)
{
	clear(crfd);
	cr |= v << (28 - 4 * crfd);
}

inline uint32
powerpc_cr_register::get(int crfd) const
{
	return (cr >> (28 - 4 * crfd)) & 0xf;
}

inline void
powerpc_cr_register::set_so(int crfd, bool v)
{
	const uint32 m = standalone_CR_SO_field::mask() << (28 - 4 * crfd);
	cr = (cr & ~m) | (v ? m : 0);
}

inline void
powerpc_cr_register::compute(int crfd, int32 v)
{
	const uint32 m = (standalone_CR_LT_field::mask() |
					  standalone_CR_GT_field::mask() |
					  standalone_CR_EQ_field::mask() ) << (28 - 4 * crfd);
	cr = (cr & ~m);
	if (v < 0)
		cr |= standalone_CR_LT_field::mask() << (28 - 4 * crfd);
	else if (v > 0)
		cr |= standalone_CR_GT_field::mask() << (28 - 4 * crfd);
	else
		cr |= standalone_CR_EQ_field::mask() << (28 - 4 * crfd);
}

inline void
powerpc_cr_register::set(uint32 v)
{
	cr = v;
}

inline uint32
powerpc_cr_register::get() const
{
	return cr;
}

inline bool
powerpc_cr_register::test(int condition) const
{
	return (cr << condition) & 0x80000000;
}


/**
 *		XER register (SPR1)
 **/

/* #3249: XER[16-23] (the POWER lscbx compare byte) is stored and read back.
 * WHY (technical): the MPC7400 User's Manual, section 2.1, "Implementation Note -- To
 * allow emulation of the lscbx instruction defined by the POWER architecture, XER[16-23]
 * are implemented so that they can be read with mfspr[XER] and written with mtspr[XER]
 * instructions."  The v02.28 NanoKernel writes XER 0x100 on its external-interrupt
 * return (00f244e8..00f244f4) and its lscbx-style emulation (00f16728) reads the byte.
 * WHY (plain): the emulated G4 used to forget a value software wrote and real hardware
 * keeps.
 * DELIBERATE LIMIT: the remaining reserved bits (3-15, 24) are still dropped and read 0.
 * PEM 2.1 allows that ("reading the reserved bit returns 0 if the value last written to
 * the bit was 0 and returns an undefined value (may be 0 or 1) otherwise") and the 7400
 * names no other reserved XER bit as implemented.  QEMU 11.0.2 keeps bits 14-15 as well;
 * that is QEMU's model, not a 7400 statement, and is not copied.
 * LAYOUT: the AArch64 JIT addresses so/ov/ca/byte_count/compare_byte as single bytes at
 * PPCR_XER_SO..PPCR_XER_CMP (1028..1032), pinned by static_asserts in ppc-cpu.cpp.  The
 * class is 8 bytes; vscr (not JIT-addressed) moved to the tail of powerpc_registers so
 * that vrsave/fpscr/lr/ctr/pc keep their offsets. */
class powerpc_xer_register
{
	uint8 so;
	uint8 ov;
	uint8 ca;
	uint8 byte_count;
	uint8 compare_byte;
	uint8 unused_pad[3];
public:
	static constexpr size_t compare_byte_offset();
	powerpc_xer_register();
	void set(uint32 xer);
	uint32 get() const;
	void set_so(int v)			{ so = v; }
	int get_so() const			{ return so; }
	void set_ov(int v)			{ ov = v; so |= v; }
	int get_ov() const			{ return ov; }
	void set_ca(int v)			{ ca = v; }
	int get_ca() const			{ return ca; }
	void set_count(int v)		{ byte_count = v; }
	int get_count() const		{ return byte_count; }
	void set_compare(int v)		{ compare_byte = v; }
	int get_compare() const		{ return compare_byte; }
};

constexpr size_t powerpc_xer_register::compare_byte_offset()
{
	return offsetof(powerpc_xer_register, compare_byte);
}

inline
powerpc_xer_register::powerpc_xer_register()
	: so(0), ov(0), ca(0), byte_count(0), compare_byte(0), unused_pad{0, 0, 0}
{ }

inline uint32
powerpc_xer_register::get() const
{
	return (so << 31) | (ov << 30) | (ca << 29) | ((uint32)compare_byte << 8) | byte_count;
}

inline void
powerpc_xer_register::set(uint32 xer)
{
	so = XER_SO_field::extract(xer);
	ov = XER_OV_field::extract(xer);
	ca = XER_CA_field::extract(xer);
	byte_count = XER_COUNT_field::extract(xer);
	compare_byte = XER_CMP_field::extract(xer);
}


/**
 *		Special CPU flags
 **/

#include "cpu/spcflags.hpp"
typedef basic_spcflags powerpc_spcflags;


/**
 *		Floating point register
 **/

union powerpc_fpr {
	uint64 j;
	double d;
};


/**
 *		Vector Status and Control Register
 **/

class powerpc_vscr
{
	uint32 vscr;
public:
	powerpc_vscr() : vscr(0)	{ }
	void set(uint32 v)			{ vscr = v; }
	uint32 get() const			{ return vscr; }
	uint32 get_nj() const		{ return vscr & VSCR_NJ_field::mask(); }
	void set_nj(bool v)			{ VSCR_NJ_field::insert(vscr, v); }
	uint32 get_sat() const		{ return vscr & VSCR_SAT_field::mask(); }
	void set_sat(bool v)		{ VSCR_SAT_field::insert(vscr, v); }
};


/**
 *		Vector register
 **/

union powerpc_vr
{
	uint8	b[16];
	uint16	h[8];
	uint32	w[4];
	uint64	j[2];
	float	f[4];
};


/**
 *		User Environment Architecture (UEA) Register Set
 **/

struct powerpc_registers
{
	enum {
		GPR_BASE	= 0,
		FPR_BASE	= 32,
		CR			= 64,
		FPSCR,
		XER,
		LR,  CTR,
		PC,
		SP			= GPR_BASE + 1
	};

	enum {
		SPR_XER		= 1,
		SPR_LR		= 8,
		SPR_CTR		= 9,
		SPR_DSISR	= 18,
		SPR_DAR		= 19,
		SPR_SDR1	= 25,
		SPR_SRR0	= 26,
		SPR_SRR1	= 27,
		SPR_PVR		= 287,
		SPR_VRSAVE	= 256,
		SPR_SPRG0	= 272,
		SPR_SPRG3	= 275,
		SPR_IBAT0U	= 528,
		SPR_DBAT3L	= 543,
		SPR_HID0	= 1008,
		SPR_THRM1	= 1020,
		SPR_THRM2	= 1021,
		SPR_THRM3	= 1022,
	};

	// MPC7400 RISC Microprocessor User's Manual Section 2.1.5.4 (Tables 2-12..2-14)
	// & Section 10.5 (Thermal Assist Unit). IBM bit numbering (0 = MSB, 31 = LSB).
	static const uint32 TAU_THRM_TIN          = 0x80000000u; // bit 0 (RO): threshold crossed
	static const uint32 TAU_THRM_TIV          = 0x40000000u; // bit 1 (RO): TIN is valid
	static const uint32 TAU_THRM_THRESH_MASK  = 0x3F800000u; // bits 2..8: 7-bit temp (0..127 C)
	static const uint32 TAU_THRM_THRESH_SHIFT = 23u;
	static const uint32 TAU_THRM_TID          = 0x00000004u; // bit 29: 0=temp>thresh, 1=temp<thresh
	static const uint32 TAU_THRM_TIE          = 0x00000002u; // bit 30: thermal interrupt enable
	static const uint32 TAU_THRM_V            = 0x00000001u; // bit 31: threshold valid
	static const uint32 TAU_THRM_RW_MASK      = TAU_THRM_THRESH_MASK | TAU_THRM_TID |
	                                            TAU_THRM_TIE | TAU_THRM_V; // 0x3F800007u

	static const uint32 TAU_THRM3_SITV_MASK   = 0x00003FFEu; // bits 18..30: sample interval cycles
	static const uint32 TAU_THRM3_SITV_SHIFT  = 1u;
	static const uint32 TAU_THRM3_E           = 0x00000001u; // bit 31: TAU enable
	static const uint32 TAU_THRM3_RW_MASK     = TAU_THRM3_SITV_MASK | TAU_THRM3_E; // 0x00003FFFu

	static inline int GPR(int r) { return GPR_BASE + r; }
	static inline int FPR(int r) { return FPR_BASE + r; }
	static void interrupt_copy(powerpc_registers &oregs, powerpc_registers const &iregs);
	
	uint32 gpr[32];				// General-Purpose Registers
	uint32 gpr_hi[32];			// Upper 32 bits for 64-bit GPR mode (G5)
	powerpc_fpr fpr[32];		// Floating-Point Registers
	powerpc_vr vr[32];			// Vector Registers
	powerpc_cr_register cr;		// Condition Register
	powerpc_xer_register xer;	// XER Register (SPR 1); 8 bytes, see the class comment (#3249)
	uint32 vrsave;				// AltiVec Save Register
	uint32 fpscr;				// Floating-Point Status and Control Register
	uint32 lr;					// Link Register (SPR 8)
	uint32 ctr;					// Count Register (SPR 9)
	uint32 pc;					// Program Counter
	powerpc_spcflags spcflags;	// Special CPU flags
	// lwarx/stwcx. reservation: one per vCPU at every KPX_MAX_CPUS (#334). The JIT addresses
	// both words through RSTATE (PPCR_RESERVE_VALID=1060). They used to be static members
	// when KPX_MAX_CPUS != 1, which shared one reservation between CPUs and moved every
	// later field 8 bytes down, under the offsets the JIT hardcodes.
	uint32 reserve_valid;
	uint32 reserve_addr;
	// The JIT hardcodes byte offsets from here through ras_ring (PPCR_* in ppc-jit-internal.h).
	// Add new state after ras_ring, and never make this prefix depend on KPX_MAX_CPUS.
	uint32 sprg[4];				// SPRG0-3 (SPR 272-275) — OS scratch / per-CPU data pointers.
								// Previously dropped; the New World parcels nanokernel stashes its
								// per-CPU/KernelData pointer in SPRG0 (mtspr) and reads it back (mfspr),
								// so dropping them left it reading 0 -> garbage KDP -> spinlock deadlock.
								// #2927: the AArch64 JIT loads/stores SPRG natively at PPCR_SPRG0 (1068),
								// as it does srr0/srr1, sr[] and msr; ppc-cpu.cpp static_asserts pin them.
	uint32 sdr1;				// SDR1 (SPR 25) — HTAB base/mask. Previously returned a sentinel
								// (0xdead001f); the nanokernel reads SDR1 to locate and zero the HTAB.
	uint32 bat[16];				// BAT registers (SPR 528-543): IBAT0U/L..IBAT3U/L, DBAT0U/L..DBAT3U/L.
								// Previously dropped; the nanokernel sets up BATs to map logical→physical
								// address ranges, then uses those logical addresses for page tables/free lists.
	uint32 srr0;				// SRR0 (SPR 26) — Save/Restore Register 0 (exception return PC).
	uint32 srr1;				// SRR1 (SPR 27) — Save/Restore Register 1 (exception return MSR).
	uint32 sr[16];				// Segment registers SR0-15 (mtsr/mtsrin/mfsr/mfsrin). Previously
								// dropped via execute_illegal; the NK's MMU/segment-fault service
								// routines (ROM 0x325c00-0x326160) write an SR and READ IT BACK
								// (mfsrin after mtsrin) - dropped writes made that read garbage.
								// Stored state only: nothing consults SRs for translation (V=P).
	uint32 msr;					// MSR. Previously absent (mfmsr hardcoded 0xf072, mtmsr dropped).
								// Stored state only in Wave 0 - MSR[DR/EE] semantics land in M3a.
								// COLD VALUE MUST BE 0xf072 (init in powerpc_cpu init/reset) so
								// mfmsr-before-any-mtmsr is byte-identical to the old hardcode.
	uint32 high_bat[16];		// High BAT registers (SPR 560-575): IBAT4U/L..IBAT7U/L,
								// DBAT4U/L..DBAT7U/L. DEAD-CODE INSURANCE for SPR 560-575: the NK's
								// 24 high-BAT writes are feature-gated off on every PVR SheepShaver can
								// present (gate bit 0x20 never set for SS PVR 0x000c0000; see plan AD-2),
								// so this is never read in production — kept as cheap harmless state
								// so the dropped writes are captured rather than silently discarded.
								// Must remain after the JIT-addressed prefix (see ppc-cpu.cpp). Stored state
								// only; JIT mtspr/mfspr for these SPRs fall back to the interpreter,
								// so its exact offset is irrelevant to codegen.
	uint32 dsisr;              // DSISR (SPR 18), appended after every JIT-addressed field.
	uint32 dar;                // DAR (SPR 19), effective address of the last data fault.
	uint32 hid0;               // HID0 (SPR 1008), stored state only (#2927). Reset 0, every bit
	                           // writable, read back as written; nothing in main consults it
	                           // (MSR[POW] naps regardless). See execute_mtspr for why.
	powerpc_vscr vscr;         // Vector Status and Control Register. #3249: moved here from
	                           // after xer when XER grew to 8 bytes. #3239: native saturating
	                           // NEON emitters update sticky VSCR[SAT] at PPCR_VSCR (1304),
	                           // pinned by static_asserts in ppc-cpu.cpp.
	// #36 GO #3: Host Return-Address Stack (RAS) software ring in RSTATE.
	// Zero host SP drift: never modifies ARM64 SP, preserving fixed 96-byte JIT
	// stack frames (s_bare_epilogue_stub, s_xl_slow_exit_stub, arena_abi_tail_tramp,
	// emit_epilogue_with_pc). Upstream inspirations: Dolphin Emulator Project
	// (JitArm64 WriteBLRExit / JosJuice, GPL-2.0-or-later) and Box64
	// (BOX64_DYNAREC_CALLRET / ptitSeb & ksco, MIT).
	// Non-architectural JIT scratch: reset ras_top = 0 on ppc_jit_invoke exit
	// (ppc-jit.h) and jit_cache_full_reset (ppc-jit.cpp).
	struct jit_ras_entry {
		uint32 guest_ret_pc;    // +0:  expected LR & ~3
		uint32 pad0;            // +4:  0
		uint64 host_x30;        // +8:  host continuation address right after BL
		uint64 xl_epoch_mode;   // +16: packed (fetch_epoch << 16) | (MSR & 0x4020), 0 when flat
		uint64 pad1;            // +24: pad to 32 bytes for LSL #5 ring indexing
	};
	uint32 ras_top;             // offset 1308: 0 = empty; top slot = (ras_top - 1) & 63
	jit_ras_entry ras_ring[64]; // offset 1312..3359 (64 x 32B = 2048B)
	// Per-CPU MPC7400 Thermal Assist Unit (TAU) state (#323). Placed strictly
	// after ras_ring so no JIT-addressed offset (0..3359) shifts.
	uint32 thrm1;               // SPR 1020 (THRM1)
	uint32 thrm2;               // SPR 1021 (THRM2)
	uint32 thrm3;               // SPR 1022 (THRM3)
	uint32 tau_pad0;
	uint64 tau_sample_start_tb[2]; // guest TB at sample arm for THRM1 [0], THRM2 [1]
	uint8  tau_sample_armed[2];    // 1 while interval timer is counting down
	uint8  tau_irq_pending;        // 1 while TIE=1 && TIV=1 && TIN=1 thermal IRQ pending
	uint8  tau_pad1[5];
#if KPX_MAX_CPUS != 1
	// Word read by the interpreter's lwarx, compared by its stwcx. Kept behind every
	// JIT-addressed field so the CPU count cannot move one. This is not a coherence
	// mechanism: the JIT never writes it, and a value compare cannot see a store that
	// restores the original value. Replace it before a second CPU runs (#334).
	uint32 reserve_data;
#endif

	bool tau_needs_poll(uint32 cur_msr, int cur_execute_depth) const {
		if ((thrm3 & TAU_THRM3_E) != 0u &&
		    ((tau_sample_armed[0] && (thrm1 & (TAU_THRM_TIE | TAU_THRM_V)) == (TAU_THRM_TIE | TAU_THRM_V)) ||
		     (tau_sample_armed[1] && (thrm2 & (TAU_THRM_TIE | TAU_THRM_V)) == (TAU_THRM_TIE | TAU_THRM_V))))
			return true;
		return tau_irq_pending != 0u && (cur_msr & 0x8000u) != 0u && cur_execute_depth == 1;
	}
};

#endif /* PPC_REGISTERS_H */
