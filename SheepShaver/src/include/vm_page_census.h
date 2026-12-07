/*
 *  vm_page_census.h - #1151 diag: measure the GUEST's own page tables on a VM-ON boot.
 *
 *  WHY THIS EXISTS (the unasked question)
 *  --------------------------------------
 *  Our emulator is DIRECT_ADDRESSING: guest EA + NATMEM_OFFSET = host address, a flat
 *  window in which effective address == physical address.  That is sound ONLY IF, for
 *  every access, the guest's own translation of an EA is that same EA (V=P), and no page
 *  the guest considers non-resident is ever touched.  Turning Mac OS 9's Virtual Memory ON
 *  is precisely the moment a guest may stop satisfying that.
 *
 *  Nobody had ever measured the guest's page tables on a VM-ON boot.  The only prior
 *  datum (main_unix.cpp: "the boot measured ZERO such PTEs") was taken 2026-06-20 on a
 *  boot with NO DISK and NO VM, so it does not generalise.
 *
 *  Two independent, EXECUTION-PATH-INDEPENDENT censuses live here, so neither depends on
 *  whether a given access happened to run through the interpreter (which consults
 *  pml_live_consult_ea) or through a JIT block (which does not):
 *
 *    1. NsVmHtabCensus       - walk the live PPC hashed page table (SDR1) and count every
 *                              valid PTE whose physical frame differs from the virtual
 *                              page it maps.  Reads guest PHYSICAL memory only.
 *    2. NsVmFlatPageCensus   - walk the NanoKernel's FlatPageList (KDP+0x6b0), whose
 *                              entries are 68k (68040) Page Descriptors, and count
 *                              non-identity / non-resident logical pages.
 *
 *  ENTRY LAYOUT IS LOAD-BEARING - get it right before masking anything.
 *  A FlatPageList entry is a 68040 Page Descriptor (elliotnunn/NanoKernel Defines.s:200-231,
 *  big-endian bit numbering, bit 31 == LSB == 0x1), NOT a PPC PTE:
 *      0x00000001  M68pdResident
 *      0x00000020  M68pdCacheNotIO
 *      0x00000800  M68pdInHTAB     <- bits 0..19 are then a PTE INDEX, not a frame
 *      0x00010000  M68pdInited     (only meaningful on a non-resident backing-marked page)
 *  The kernel's own decode (VirtualMem.s:1013-1032 == NKVMCalls.s:1674-1691):
 *      resident = d & 1
 *      if !resident:    no frame; M68pdInited says the page is backing-marked
 *      elif d & 0x800:  pte = HTABORG + ((d >> 12) << 3); frame = load32(pte+4) & 0xfffff000
 *      else:            frame = d & 0xfffff000
 *  A narrower 0x1ffff000 frame mask is CONTRADICTED by the kernel's own reads/writes.
 *  Consecutive InHTAB rows step 0x8000 in the descriptor, which LOOKS like a backing-store
 *  sector locator (8 x 512B per 4K page) but is really an HTAB index one PTEG apart; the
 *  stride does not discriminate - PTEG containment and frame recovery do.
 *
 *  IDENTITY WITHOUT ASSUMING A BASE.  The post-VMInit array is indexed by LOGICAL page, and
 *  the numbering base of "logical page 0" is exactly the kind of convention that has
 *  produced two wrong mechanisms on this project already.  So the census does NOT hardcode
 *  one: it computes delta = frame - (index << 12) for every decoded row, finds the MODAL
 *  delta, and reports rows deviating from it.  If the array is a linear identity map under
 *  some base B, the modal delta IS B and the deviant count is the true non-identity count.
 *  Both fixed conventions (base 0 and a caller-supplied ram_base) are counted alongside, so
 *  a reader can see all three and judge.
 *
 *  Pure, allocation-free, guest-independent: memory is reached only through a caller
 *  supplied physical reader, so the whole thing is unit-testable off-target.
 */

#ifndef VM_PAGE_CENSUS_H
#define VM_PAGE_CENSUS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Reader for one aligned 32-bit big-endian guest word at PHYSICAL address `pa`.
 * Returns 0 on success and stores the value; non-zero means "unreadable" and the
 * census fails closed for that row rather than admitting a fabricated value. */
typedef int (*NsVmPhysRead32Fn)(uint32_t pa, uint32_t *out, void *ctx);

/* ---- 1. PPC hashed page table census ------------------------------------ */

typedef struct NsVmHtabCensus {
	uint32_t htaborg;          /* SDR1 & 0xffff0000                              */
	uint32_t htabmask;         /* SDR1 & 0x1ff                                   */
	uint32_t htab_bytes;       /* (htabmask + 1) << 16                           */
	uint32_t ptegs;            /* htab_bytes / 64                                */
	uint32_t read_failures;    /* PTE words the reader refused                   */
	uint32_t valid_ptes;       /* PTEW0 bit31 set                                */
	uint32_t valid_ptes_v0;    /* ... of those, VSID == 0 (unused-segment noise) */
	uint32_t secondary_ptes;   /* ... of those, H bit (PTEW0 bit 1) set          */
	/* A PTE only pins the low 16 bits of the VPN's page index (API) plus the VSID;
	 * the full EA is recoverable ONLY for a known segment register set, which this
	 * census does not have.  So "non-identity" here is answered in the form that
	 * needs no SR: how many DISTINCT physical frames the table maps, and whether the
	 * table is populated at all.  The per-EA identity question is answered by the
	 * live NS_PML_VERIFY_IDENTITY arm and by the FlatPageList census below. */
	uint32_t distinct_frames_sampled;   /* capped population estimate            */
	uint32_t min_frame;
	uint32_t max_frame;
} NsVmHtabCensus;

/* Walk the whole HTAB described by `sdr1`.  Returns 0 on success, -1 if sdr1 describes
 * no table.  `cap_ptegs` bounds the walk (0 = no bound) so a diagnostic can stay cheap. */
int NsVmHtabCensusRun(uint32_t sdr1, NsVmPhysRead32Fn read32, void *ctx,
                      uint32_t cap_ptegs, NsVmHtabCensus *out);

/* ---- 2. NanoKernel FlatPageList census ---------------------------------- */

enum { NS_VM_FLATPAGE_SAMPLES = 8, NS_VM_FLATPAGE_TOPK = 12 };

typedef struct NsVmFlatPageCensus {
	uint32_t entries;              /* KDP+0x6a8 VMLogicalPages, as walked          */
	uint32_t read_failures;
	uint32_t resident;
	uint32_t nonresident;          /* (c) rows marked non-resident                 */
	uint32_t nonresident_inited;   /* ... of those, backing-marked (M68pdInited)   */
	uint32_t inhtab;               /* resident and M68pdInHTAB                     */
	uint32_t inhtab_bad_index;     /* InHTAB row whose PTE index leaves the HTAB   */
	uint32_t inhtab_invalid_pte;   /* InHTAB row whose PTE is not V - fail closed  */
	uint32_t direct;               /* resident, not InHTAB (frame is in the row)   */

	/* Base-agnostic identity result (see header comment). */
	uint32_t decoded;              /* rows with a recovered frame (direct+InHTAB-ok) */
	uint32_t modal_delta;          /* most common frame - (index << 12)            */
	uint32_t modal_delta_count;
	uint32_t nonidentity_modal;    /* decoded rows whose delta != modal_delta      */
	/* (a) non-identity DIRECT rows and (b) non-identity InHTAB rows, split out. */
	uint32_t nonidentity_direct_modal;
	uint32_t nonidentity_inhtab_modal;
	/* The two fixed conventions, for cross-reading. */
	uint32_t nonidentity_base0;    /* frame != (index << 12)                       */
	uint32_t nonidentity_rambase;  /* frame != ram_base + (index << 12)            */

	/* Approximate top-K delta histogram (space-saving sketch, no allocation).  The modal
	 * delta alone cannot distinguish "one linear map plus a few strays" from "several
	 * linear regions", and that distinction decides whether a single index-origin
	 * convention could explain the deltas away.  Counts are lower bounds for the deltas
	 * that survive in the sketch; a delta absent here was not frequent. */
	uint32_t topk_count;
	uint32_t topk_delta[NS_VM_FLATPAGE_TOPK];
	uint32_t topk_hits[NS_VM_FLATPAGE_TOPK];

	/* First few deviating rows, verbatim, so a reader can check the decode by hand. */
	uint32_t sample_count;
	uint32_t sample_index[NS_VM_FLATPAGE_SAMPLES];
	uint32_t sample_desc[NS_VM_FLATPAGE_SAMPLES];
	uint32_t sample_frame[NS_VM_FLATPAGE_SAMPLES];
} NsVmFlatPageCensus;

/* `flat_ptr`   = KDP+0x6b0 FlatPageListPtr (physical)
 * `entries`    = KDP+0x6a8 VMLogicalPages
 * `htaborg`    = KDP+0x6a4 (== SDR1 & 0xffff0000); used to resolve InHTAB rows
 * `htab_bytes` = HTAB size, to reject an out-of-table PTE index (fail closed)
 * `ram_base`   = for the nonidentity_rambase cross-read only; may be 0
 * Returns 0 on success, -1 if the descriptor arguments are not walkable. */
int NsVmFlatPageCensusRun(uint32_t flat_ptr, uint32_t entries, uint32_t htaborg,
                          uint32_t htab_bytes, uint32_t ram_base,
                          NsVmPhysRead32Fn read32, void *ctx,
                          NsVmFlatPageCensus *out);

/* Decode one FlatPageList row exactly as the kernel does.
 * Returns: 0 = non-resident (no frame), 1 = frame recovered, -1 = fail closed
 * (InHTAB row with an out-of-table index or a non-valid PTE). */
int NsVmFlatPageDecode(uint32_t desc, uint32_t htaborg, uint32_t htab_bytes,
                       NsVmPhysRead32Fn read32, void *ctx, uint32_t *out_frame);

/* Live wiring (emulator binary only; defined in ppc-execute.cpp).  Arms the atexit
 * census under NS_VM_PAGE_CENSUS, and the interpreter-path touched-page bitmap under
 * NS_VM_PAGE_CENSUS_TOUCH. */
void ns_vm_page_census_arm(void);

/* Emulator binary only (defined in ppc-cpu.cpp). Registers the [VM-CENSUS VERIFY]
 * printer on its own, for runs that arm NS_PML_VERIFY_IDENTITY without
 * NS_VM_PAGE_CENSUS (#1605); stands down at exit if the census dump prints it. */
void ns_vm_verify_register_standalone(void);

/* Pre-barrier companion for the SDL Unix launch path. It declares the exact exit-printer
 * expectation and registers the same callback before [DUMP-DONE]'s barrier, while the
 * NS_PML_VERIFY_IDENTITY env decision is known but the measured access lane need not run.
 * Only an exit that enters the atexit/DUMP-DONE chain can render its refusal. */
void ns_vm_verify_expect_and_register_standalone(void);

#ifdef __cplusplus
}
#endif

#endif /* VM_PAGE_CENSUS_H */
