/*
 *  ns_lowmem_zero_canonical.h - #1858 low-memory word $0 as real hardware holds it
 *  (NS_LOWMEM_ZERO_CANONICAL, NewWorld DEFAULT-ON since the #1858 flip; =0 off, and off
 *  whenever NS_EXTFS_DISK_UNIT62 resolves off).  Pure decision, header-only so the
 *  emulator seam and the standalone machine-layer test share one definition.
 *
 *  WHY (technical).  After the 68k reset, the ROM's 68k boot code at decoded
 *  offset 0x389ee (identical in v02.27 and v02.28) runs
 *      move.l $2ae.w,d0 ; addi.l #$10000,d0 ; move.l d0,$0.w ; move.l d0,$4.w
 *  i.e. [$0] = [$4] = ROMBase + 0x10000.  On real NewWorld hardware and on QEMU
 *  mac99 ROMBase ($2AE) is 0xFFC00000, so [$0] = 0xFFC10000 (QEMU q1858-14,
 *  VERIFIED).  We place the ROM at 0x50000000, so the same code stores
 *  0x50010000, and the HEAVY resume seam then overwrites [$0] with the 68k reset
 *  SSP 0x00100000 on every arena PROGRAM trap (~600k per boot), long after the
 *  one reset continuation (0x6806e9b4 `lwz r1,0(r24)`) that reads it has run.
 *  Code that dereferences a NULL struct pointer reads this word.  Ultra Pinball's
 *  quit runs its C library's fclose(NULL) (#1858): it tests bit 0x80 of the
 *  halfword at $0.  FFC1 has it set (heap-FILE path, ends in free(NULL), harmless);
 *  5001 and 0010 both clear it, so it takes the static-FILE re-init path and
 *  writes buffer pointers over the 68k exception vectors $0c-$18, $28/$2c, $1c.
 *
 *  WHY (plain).  A game that quits by "closing" a file it never opened survives
 *  on a real Mac only because the ROM's own address happens to sit at address 0.
 *  Ours sits somewhere else, so the same harmless bug wipes the interrupt table
 *  and the machine freezes.  Armed, this puts the real Mac's word back.
 *
 *  WHY $4 IS LEFT AS THE ROM WROTE IT (measured, not assumed).  With $0 fixed,
 *  fclose(NULL) takes the heap path, and because FFC1 also has bit 0x40 set it
 *  first calls free(fp->buf), i.e. free([$4]).  Hardware: free(0xFFC10000) reads
 *  the size word at 0xFFC0FFFC = ROM offset 0xFFFC = 0x65725043 ("erPC", decoded
 *  v02.27 and v02.28): odd, so free returns.  Our historical reseed leaves
 *  [$4] = ROMBase+0x2a, whose size word (ROM offset 0x26, 0x4efa4618) is even, so
 *  free links a ROM "block" into the heap free list and the next walk faults
 *  (armed run A1 of the #1858 A/B, before this rule: SIGSEGV in free at guest
 *  0x0e81f2b0, $28/$2c intact).  The ROM's own [$4] = ROMBase+0x10000 reads the
 *  SAME ROM offset 0xFFFC as hardware, so post-latch the seam stops re-seeding
 *  $4 and leaves the ROM's value.  It is NOT rewritten to 0xFFC10000: keeping the
 *  ROM's own word needs no claim about what the 0xFFC00000 views serve (below).
 *
 *  WHAT THIS DOES AND DOES NOT DO (deliberate limits):
 *   - $0 is rewritten ONLY when it holds exactly the ROM's own ROMBase+0x10000
 *     (the producer above, or a later RAM copy of the same sequence).  The value
 *     written is derived the same way from the canonical base: 0xFFC00000 +
 *     0x10000.  Any other guest write to $0 is left alone.
 *   - Once armed and latched (first sighting of the ROM's value at $0), the seam
 *     stops re-seeding $0 and $4 with the reset SSP/PC.  That is safe only because
 *     the reset continuation reads them once per boot (2026-08-22 DR-stack census,
 *     docs/planning/newsheep/2026-08-22-1084-dr-stack-writer-census.md: one hit
 *     each at 6806e9b4/e9b8).  It does NOT establish that no later path
 *     re-enters that continuation; if one does, it would load SSP 0xFFC10000.
 *     One such path is known and handled: a same-PID guest Restart (NS_NEWWORLD_RESTART)
 *     re-runs the continuation after the cold Trampoline has put PPC vector code at
 *     [$4].  A latch kept from boot 1 then sent the 68k emulator to NATMEM_EMU+0x7c3342a6
 *     (host SIGSEGV), so the emulator clears the latch per guest boot
 *     (SheepResetNewWorldBootLatches, sheepshaver_glue.cpp).  Other re-entry paths
 *     remain unmeasured.
 *   - It maps nothing new.  0xFFC00000 IS already mapped on the HEAVY NewWorld
 *     lanes where this runs (corrected 2026-09-26, #2075 design review): the 68k
 *     view (NATMEM_EMU) has a 4 MiB alias of our ROM there (main_unix.cpp HEAVY
 *     ROM shadow, receipt `[HEAVY-68K] NATMEM_EMU ROM shadow mapped`), serving the
 *     bytes hardware returns ("Entr" at +0x10000, "erPC" at +0xFFFC); the PPC view
 *     is the guest's DBAT0 alias of PA 0x00C00000 (the Trampoline's staged ROM
 *     copy; on VM off that range can hold heap, #1882).  So a NIL chase through
 *     [$0] READS here as on hardware.  The #1909 .EDisk walk still faults, one
 *     level further: it reads "Entr" (0x456e7472) as a DCE pointer and faults at
 *     0x456e7484 -- an address hardware would fault on too, reached only because
 *     our unit 62 is empty.  Hence the NS_EXTFS_DISK_UNIT62 dependency.
 *   - It is not a relocation of ROMBase and does not change $2AE or any other
 *     ROM-derived low-memory word (vectors, trap tables).
 */
#ifndef NS_LOWMEM_ZERO_CANONICAL_H
#define NS_LOWMEM_ZERO_CANONICAL_H

#include <stdint.h>

/* ROMBase ($2AE) on NewWorld hardware and QEMU mac99 (q1858-14 row #1:
 * mem@0x000002ae=ffc00000). */
static const uint32_t NS_LOWMEM_CANONICAL_ROMBASE = 0xFFC00000u;
/* The ROM producer's offset: addi.l #$10000,d0 at decoded ROM 0x389ee. */
static const uint32_t NS_LOWMEM_ZERO_ROM_OFFSET = 0x00010000u;

struct NsLowmemZeroAction {
	bool write;      /* store `value` to [$0] at this seam visit */
	uint32_t value;
	bool rewrote;    /* the store replaces the ROM's non-canonical value */
	bool reseed4;    /* store the reset PC to [$4] (false once latched: keep the ROM's word) */
};

/* Decide what the resume seam stores to [$0] and whether it re-seeds [$4].
 *   armed     - NS_LOWMEM_ZERO_CANONICAL
 *   latched   - in/out: set on the first sighting of the ROM producer's value;
 *               after it the reset continuation has already consumed $0/$4.
 *   old0      - [$0] as read at this seam visit
 *   rombase   - our ROMBase
 *   reset_ssp - the seam's reset-SSP seed (0x00100000)
 * Unarmed: always the historical reseed of both words, byte-identical. */
static inline NsLowmemZeroAction NsLowmemZeroDecide(bool armed, bool *latched,
                                                    uint32_t old0, uint32_t rombase,
                                                    uint32_t reset_ssp)
{
	NsLowmemZeroAction a = { true, reset_ssp, false, true };
	if (!armed)
		return a;
	const uint32_t rom_value = rombase + NS_LOWMEM_ZERO_ROM_OFFSET;
	if (!*latched && old0 == rom_value)
		*latched = true;
	if (!*latched)
		return a;                    /* pre-producer: the continuation may still read $0/$4 */
	a.reseed4 = false;
	if (old0 == rom_value && rom_value != NS_LOWMEM_CANONICAL_ROMBASE + NS_LOWMEM_ZERO_ROM_OFFSET) {
		a.value = NS_LOWMEM_CANONICAL_ROMBASE + NS_LOWMEM_ZERO_ROM_OFFSET;
		a.rewrote = true;
		return a;
	}
	a.write = false;                 /* leave any other value as the guest wrote it */
	return a;
}

#endif /* NS_LOWMEM_ZERO_CANONICAL_H */
