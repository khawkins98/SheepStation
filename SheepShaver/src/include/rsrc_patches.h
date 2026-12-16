/*
 *  rsrc_patches.h - Resource patches
 *
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig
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

#ifndef RSRC_PATCHES_H
#define RSRC_PATCHES_H
#include <stdint.h>

/* size is the LOGICAL resource length (ns_checkload_logical_size) and bounds
 * every access; declared_size is the raw block size, used only for upstream
 * identity comparisons recorded in that convention. */
extern void CheckLoad(uint32 type, int16 id, uint16 *p, uint32 size, uint32 declared_size,
	uint32 resource_ea, uint32 handle_ea, uint64_t vm_attempt=0);
extern void CheckLoad(uint32 type, const char *name, uint16 *p, uint32 size);
extern void PatchNativeResourceManager(void);

/* Replacement .AppleSoundInput driver (DRVR code trapping into shared/audio.cpp). */
extern const void *ns_sound_input_driver_bytes(uint32_t *out_size);

// Only CPU-thread-owned load attempts may grant the display short-defer guard.
extern uint64_t NsVMHybridLoadBegin(uint32 type, int16 id);
extern void NsVMHybridLoadUnknown(uint32 type,const char *why="unpaired",int16 id=0);
extern void NsVMHybridLoadAbandon(uint64_t attempt);
extern void NsVMHybridInstallReset();
extern uint64_t NsVMHybridInstallToken();
extern bool NsVMHybridShortDeferRequested();
extern void NsVMHybridThunkBefore(uint32 type,int16 id,uint32 frame,uintptr_t owner,bool indexed);
extern void NsVMHybridThunkAfter(uint32 type,int16 id,uint32 handle,uint32 frame,uintptr_t owner);
extern void check_load_invoc_with_vm_attempt(uint32 type, int16 id, uint32 h, uint64_t attempt);
struct NSVMHybridLoadScope {
 const uint64_t attempt;
 NSVMHybridLoadScope(uint32 type,int16 id):attempt(NsVMHybridLoadBegin(type,id)) {}
 ~NSVMHybridLoadScope() { NsVMHybridLoadAbandon(attempt); }
};

/* #1695/#1954: the CheckLoad guest-span funnel under NS_M18_HLE_GUEST_BUFFER_XLATE
 * (vm_guest_buffer.h).  Two callers, each with its own bounded [RSRC-CHECKLOAD]
 * witness budget: the native Resource-Manager stubs (check_load_invoc /
 * named_check_load_invoc, #1772) and the 68k OP_CHECKLOAD EmulOp (#1954).  The
 * refusal contract, and what a refusal does NOT establish, is at the definitions
 * in rsrc_patches.cpp.  `unsigned char`, not uint8: stand-alone tests include
 * this header without defining uint8. */
#include "vm_guest_buffer.h"
enum {
	NS_CHECKLOAD_SITE_NATIVE = 0,
	NS_CHECKLOAD_SITE_EMULOP = 1,
	NS_CHECKLOAD_SITE_COUNT
};
/* Host pointer for [addr, addr+len), or NULL; prints the bounded witness. */
extern unsigned char *ns_check_load_span(int site, const char *what, uint32 type,
	uint32 addr, uint32 len);
/* true: every span resolved and the outputs are set.  false: skip patching this
 * resource.  The caller must already have checked h != 0 and the gate. */
/* #2847 B-prime: write a staged CheckLoad payload back (no-op unless one was staged). */
extern void ns_check_load_stage_commit(void);
extern bool ns_check_load_resolve(int site, uint32 type, uint32 h,
	uint32 *p_out, uint32 *size_out, uint32 *declared_out, unsigned char **payload_out);
/* Logical payload length from the header words at p-12 (flags; low byte is the
 * size correction) and p-8 (block size including header).  0 when inconsistent. */
extern uint32 ns_checkload_logical_size(uint32 flags_word, uint32 size_word, uint32 *declared_out);

/* #1451: bounded boot-3 OP_FIX_BOOTSTACK producer/consumer contract. */
extern void NsBootStackResourceWriter(uint32 type, int16 id, uint32 site,
	uint32 resource_ea, uint32 handle_ea, uint32 match_offset, uint32 header_size,
	uint16 original0, uint16 original1, uint16 original2);
extern bool NsBootStackResourceObserve(uint32 fault_pc, uint16 opcode, bool postpublish);
extern uint32 NsBootStackResourceHandleAddress(void);
extern void NsBootStackResourceHandleSlot(bool measured, uint32 value, uint32 fault_pc);
extern int NsBootStackResourceEnter(uint32 resume_pc, uint32 a1, uint32 a7);
extern void NsBootStackResourceLeave(uint32 a1, uint32 a7);
extern void NsBootStackResourceHandle(uint32 resume_pc, uint32 ram_base, uint32 ram_size,
	uint32 *a1, uint32 *a7);

#endif
