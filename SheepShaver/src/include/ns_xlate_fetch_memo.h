/*
 *  ns_xlate_fetch_memo.h - the XLATE fetch-class memo entry: layout and packing (#2871, #2927)
 *
 *  ONE definition of the 16-byte memo entry that ppc-execute.cpp ns_xlate_jit_fetch_class
 *  writes and reads, and that two pieces of generated code read too: the cross-page chain
 *  guard (ppc-jit.cpp emit_xl_cross_chain_guard, #2871 perf3) and the RAM-target jump-cache
 *  stub (ppc-jit.cpp emit_ilk_ram_stub, #2927 C4 stage 4).
 *
 *  WHY (technical): generated code decodes the packed 64-bit word `epoch_cls_ctr` with immediate
 *  shifts and masks.  Before this header the C writer packed it with its own literals and the emitters
 *  hard-coded theirs, and only the field OFFSETS were pinned, so a change to the packing would
 *  have left every fixture green (they hand-encoded entries the emitters' way) while the
 *  stub read garbage.  Now the writer packs through ns_xl_fc_record() and the emitters take
 *  their immediates from the constants below; emit_ilk_ram_stub also round-trips sample
 *  entries packed by ns_xl_fc_record() through its decode at lay time and lays no stub if
 *  they disagree.  WHY (plain): the code that writes the "is this page still mapped?" note
 *  and the code that reads it must agree on its format; this file is the one place it lives.
 *
 *  Layout (16 bytes, contiguous 64-bit epoch_cls_ctr for single-load ARM64 decode):
 *    tag              page (pc & 0xfffff000) | MSR[PR] << 1 | 1 (valid)
 *    key              class 2: frame page | mode; otherwise 0
 *    epoch_cls_ctr    bits 0..47: g_guest_tlb_fetch_epoch (48 bits)
 *                     bits 48..55: class (8 bits)
 *                     bits 56..63: admission-counter index (8 bits)
 *  The memo keeps 48 epoch bits: the epoch moves ~1.6 M times per boot, so it cannot wrap
 *  within a session; a reader that compares against the full 64-bit epoch would only miss.
 *  NOT established here: anything about WHEN an entry is valid (the epoch rule lives with
 *  ns_xlate_jit_fetch_class and guest_tlb.h).
 */
#ifndef NS_XLATE_FETCH_MEMO_H
#define NS_XLATE_FETCH_MEMO_H

#include <stddef.h>
#include <stdint.h>

struct ns_xl_fc_entry { uint32_t tag, key; uint64_t epoch_cls_ctr; };
static_assert(sizeof(ns_xl_fc_entry) == 16, "JIT readers index 16-byte memo entries");
static_assert(offsetof(ns_xl_fc_entry, tag) == 0 && offsetof(ns_xl_fc_entry, key) == 4 &&
              offsetof(ns_xl_fc_entry, epoch_cls_ctr) == 8,
              "JIT readers load tag@0 key@4 epoch_cls_ctr@8");

/* Slot: ((pc >> 12) ^ (pc >> 23)) & 2047 */
#define NS_XL_FC_SLOTS 2048u
#define NS_XL_FC_SLOT_SHIFT_LO 12
#define NS_XL_FC_SLOT_SHIFT_HI 23
/* Tag */
#define NS_XL_FC_TAG_PAGE_MASK 0xfffff000u
#define NS_XL_FC_TAG_PR_MSR_BIT 14   /* MSR[PR] */
#define NS_XL_FC_TAG_PR_BIT 1        /* its position in the tag */
#define NS_XL_FC_TAG_VALID 1u
/* epoch_cls_ctr (64-bit: epoch[47:0] | cls[7:0]<<48 | ctr[7:0]<<56) */
#define NS_XL_FC_EPOCH_BITS 48
#define NS_XL_FC_CLS_SHIFT 48
#define NS_XL_FC_CLS_BITS 8
#define NS_XL_FC_CTR_SHIFT 56
#define NS_XL_FC_CTR_BITS 8
/* The class whose key names a JIT block (ns_xlate_jit_fetch_class's return 2). */
#define NS_XL_FC_CLS_JIT_KEY 2u
static_assert(NS_XL_FC_EPOCH_BITS == 48 && NS_XL_FC_CLS_SHIFT == 48 &&
              NS_XL_FC_CLS_SHIFT + NS_XL_FC_CLS_BITS == NS_XL_FC_CTR_SHIFT &&
              NS_XL_FC_CTR_SHIFT + NS_XL_FC_CTR_BITS == 64,
              "memo 64-bit word fields must partition bits 0..63 without overlap");
static_assert((NS_XL_FC_SLOTS & (NS_XL_FC_SLOTS - 1u)) == 0, "memo slot index is a mask");

static inline uint32_t ns_xl_fc_slot(uint32_t pc)
{
	return ((pc >> NS_XL_FC_SLOT_SHIFT_LO) ^ (pc >> NS_XL_FC_SLOT_SHIFT_HI)) & (NS_XL_FC_SLOTS - 1u);
}
static inline uint32_t ns_xl_fc_tag(uint32_t pc, uint32_t msr)
{
	return (pc & NS_XL_FC_TAG_PAGE_MASK) | (((msr >> NS_XL_FC_TAG_PR_MSR_BIT) & 1u) << NS_XL_FC_TAG_PR_BIT) |
	       NS_XL_FC_TAG_VALID;
}
/* The epoch as the memo can hold it (the low NS_XL_FC_EPOCH_BITS bits). */
static inline uint64_t ns_xl_fc_epoch_held(uint64_t epoch)
{
	return epoch & ((UINT64_C(1) << NS_XL_FC_EPOCH_BITS) - 1u);
}
static inline uint64_t ns_xl_fc_epoch(const ns_xl_fc_entry &e)
{
	return e.epoch_cls_ctr & ((UINT64_C(1) << NS_XL_FC_EPOCH_BITS) - 1u);
}
static inline uint32_t ns_xl_fc_cls(const ns_xl_fc_entry &e)
{
	return (uint32_t)((e.epoch_cls_ctr >> NS_XL_FC_CLS_SHIFT) & ((UINT64_C(1) << NS_XL_FC_CLS_BITS) - 1u));
}
static inline uint32_t ns_xl_fc_ctr(const ns_xl_fc_entry &e)
{
	return (uint32_t)((e.epoch_cls_ctr >> NS_XL_FC_CTR_SHIFT) & ((UINT64_C(1) << NS_XL_FC_CTR_BITS) - 1u));
}
/* The one writer of an entry (ns_xlate_jit_fetch_class's memo, and the fixtures). */
static inline void ns_xl_fc_record(ns_xl_fc_entry &e, uint32_t tag, uint32_t key, uint64_t epoch,
                                   uint32_t cls, uint32_t ctr)
{
	e.tag = tag;
	e.key = key;
	e.epoch_cls_ctr = ns_xl_fc_epoch_held(epoch) |
	                  (((uint64_t)cls & ((UINT64_C(1) << NS_XL_FC_CLS_BITS) - 1u)) << NS_XL_FC_CLS_SHIFT) |
	                  (((uint64_t)ctr & ((UINT64_C(1) << NS_XL_FC_CTR_BITS) - 1u)) << NS_XL_FC_CTR_SHIFT);
}

/* The IR=0 key (#2927 C4 stage 4 part 2, #3218).  At MSR[IR]=0 ns_xlate_jit_fetch_class keys a
 * RAM block by its own page, mode 0: no memo, epoch or remap applies, because real-mode fetch is
 * the PC.  The C writer (its IR=0 branch) and the RAM-target stub's IR=0 arm (emit_ilk_ram_stub,
 * one AND with NS_XL_IR0_KEY_PAGE_MASK, pinned there by a static_assert) both use this one
 * definition, so a change to the rule cannot leave the stub keying another way.  Plain terms:
 * with address translation off, a code page is named by its own address (for RAM PCs; see
 * ns_xl_is_ram_pc below). */
#define NS_XL_IR0_KEY_PAGE_MASK 0xfffff000u
#define NS_XL_IR0_KEY_MODE 0u
static inline uint32_t ns_xl_ir0_key(uint32_t pc)
{
	return (pc & NS_XL_IR0_KEY_PAGE_MASK) | NS_XL_IR0_KEY_MODE;
}

/* The XLATE RAM-PC domain ceiling (ROMBase = 0x50000000).  Guest virtual PCs below
 * NS_XL_RAM_PC_LIMIT (including high-VA CFM pages mapped above physical RAMSize under
 * Virtual Memory) are keyed by (frame page, mode) through ns_xlate_jit_fetch_class,
 * while PCs >= NS_XL_RAM_PC_LIMIT belong to the ROM, SheepMem, or 68k-arena windows.
 * Centralised here so the C fetch classifier, the decode-cache -> JIT handoff
 * predicates, chain/RAS guards, content-reuse, and the RAM-target jump-cache stub
 * read one threshold instead of repeating raw 0x50000000 literals. */
#define NS_XL_RAM_PC_LIMIT 0x50000000u
static inline constexpr bool ns_xl_is_ram_pc(uint32_t pc)
{
	return pc < NS_XL_RAM_PC_LIMIT;
}

#endif /* NS_XLATE_FETCH_MEMO_H */
