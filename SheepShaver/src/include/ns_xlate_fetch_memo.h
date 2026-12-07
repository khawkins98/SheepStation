/*
 *  ns_xlate_fetch_memo.h - the XLATE fetch-class memo entry: layout and packing (#2871, #2927)
 *
 *  ONE definition of the 16-byte memo entry that ppc-execute.cpp ns_xlate_jit_fetch_class
 *  writes and reads, and that two pieces of generated code read too: the cross-page chain
 *  guard (ppc-jit.cpp emit_xl_cross_chain_guard, #2871 perf3) and the RAM-target jump-cache
 *  stub (ppc-jit.cpp emit_ilk_ram_stub, #2927 C4 stage 4).
 *
 *  WHY (technical): generated code decodes the packed word `epoch_hi_cls_ctr` with immediate
 *  shifts.  Before this header the C writer packed it with its own literals and the emitters
 *  hard-coded theirs, and only the field OFFSETS were pinned, so a change to the packing would
 *  have left every fixture green (they hand-encoded entries the emitters' way) while the
 *  stub read garbage.  Now the writer packs through ns_xl_fc_record() and the emitters take
 *  their immediates from the constants below; emit_ilk_ram_stub also round-trips sample
 *  entries packed by ns_xl_fc_record() through its decode at lay time and lays no stub if
 *  they disagree.  WHY (plain): the code that writes the "is this page still mapped?" note
 *  and the code that reads it must agree on its format; this file is the one place it lives.
 *
 *  Layout (unchanged from #2871 perf2/perf3):
 *    tag              page (pc & 0xfffff000) | MSR[PR] << 1 | 1 (valid)
 *    key              class 2: frame page | mode; otherwise 0
 *    epoch_lo         g_guest_tlb_fetch_epoch bits 0..31
 *    epoch_hi_cls_ctr epoch bits 32..47 << 16 | class << 8 | admission-counter index
 *  The memo keeps 48 epoch bits: the epoch moves ~1.6 M times per boot, so it cannot wrap
 *  within a session; a reader that compares against the full 64-bit epoch would only miss.
 *  NOT established here: anything about WHEN an entry is valid (the epoch rule lives with
 *  ns_xlate_jit_fetch_class and guest_tlb.h).
 */
#ifndef NS_XLATE_FETCH_MEMO_H
#define NS_XLATE_FETCH_MEMO_H

#include <stddef.h>
#include <stdint.h>

struct ns_xl_fc_entry { uint32_t tag, key; uint32_t epoch_lo, epoch_hi_cls_ctr; };
static_assert(sizeof(ns_xl_fc_entry) == 16, "JIT readers index 16-byte memo entries");
static_assert(offsetof(ns_xl_fc_entry, tag) == 0 && offsetof(ns_xl_fc_entry, key) == 4 &&
              offsetof(ns_xl_fc_entry, epoch_lo) == 8 && offsetof(ns_xl_fc_entry, epoch_hi_cls_ctr) == 12,
              "JIT readers load tag@0 key@4 epoch_lo@8 epoch_hi_cls_ctr@12");

/* Slot: ((pc >> 12) ^ (pc >> 23)) & 2047 */
#define NS_XL_FC_SLOTS 2048u
#define NS_XL_FC_SLOT_SHIFT_LO 12
#define NS_XL_FC_SLOT_SHIFT_HI 23
/* Tag */
#define NS_XL_FC_TAG_PAGE_MASK 0xfffff000u
#define NS_XL_FC_TAG_PR_MSR_BIT 14   /* MSR[PR] */
#define NS_XL_FC_TAG_PR_BIT 1        /* its position in the tag */
#define NS_XL_FC_TAG_VALID 1u
/* epoch_hi_cls_ctr */
#define NS_XL_FC_EPOCH_HI_SHIFT 16
#define NS_XL_FC_EPOCH_HI_BITS 16
#define NS_XL_FC_CLS_SHIFT 8
#define NS_XL_FC_CLS_BITS 8
#define NS_XL_FC_CTR_BITS 8
#define NS_XL_FC_EPOCH_BITS (32 + NS_XL_FC_EPOCH_HI_BITS)
/* The class whose key names a JIT block (ns_xlate_jit_fetch_class's return 2). */
#define NS_XL_FC_CLS_JIT_KEY 2u
/* The generated readers extract the high epoch with a bare LSR (no mask), which is exact only
 * while that field is the word's top bits; the fields must not overlap. */
static_assert(NS_XL_FC_EPOCH_HI_SHIFT + NS_XL_FC_EPOCH_HI_BITS == 32, "epoch hi is the top field (LSR decode)");
static_assert(NS_XL_FC_CLS_SHIFT + NS_XL_FC_CLS_BITS <= NS_XL_FC_EPOCH_HI_SHIFT &&
              NS_XL_FC_CTR_BITS <= NS_XL_FC_CLS_SHIFT, "memo word fields overlap");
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
	return (uint64_t)e.epoch_lo | ((uint64_t)(e.epoch_hi_cls_ctr >> NS_XL_FC_EPOCH_HI_SHIFT) << 32);
}
static inline uint32_t ns_xl_fc_cls(const ns_xl_fc_entry &e)
{
	return (e.epoch_hi_cls_ctr >> NS_XL_FC_CLS_SHIFT) & ((1u << NS_XL_FC_CLS_BITS) - 1u);
}
static inline uint32_t ns_xl_fc_ctr(const ns_xl_fc_entry &e)
{
	return e.epoch_hi_cls_ctr & ((1u << NS_XL_FC_CTR_BITS) - 1u);
}
/* The one writer of an entry (ns_xlate_jit_fetch_class's memo, and the fixtures). */
static inline void ns_xl_fc_record(ns_xl_fc_entry &e, uint32_t tag, uint32_t key, uint64_t epoch,
                                   uint32_t cls, uint32_t ctr)
{
	e.tag = tag;
	e.key = key;
	e.epoch_lo = (uint32_t)epoch;
	e.epoch_hi_cls_ctr = (((uint32_t)(epoch >> 32) & ((1u << NS_XL_FC_EPOCH_HI_BITS) - 1u)) << NS_XL_FC_EPOCH_HI_SHIFT) |
	                     ((cls & ((1u << NS_XL_FC_CLS_BITS) - 1u)) << NS_XL_FC_CLS_SHIFT) |
	                     (ctr & ((1u << NS_XL_FC_CTR_BITS) - 1u));
}

/* The IR=0 key (#2927 C4 stage 4 part 2, #3218).  At MSR[IR]=0 ns_xlate_jit_fetch_class keys a
 * RAM block by its own page, mode 0: no memo, epoch or remap applies, because real-mode fetch is
 * the PC.  The C writer (its IR=0 branch) and the RAM-target stub's IR=0 arm (emit_ilk_ram_stub,
 * one AND with NS_XL_IR0_KEY_PAGE_MASK, pinned there by a static_assert) both use this one
 * definition, so a change to the rule cannot leave the stub keying another way.  Plain terms:
 * with address translation off, a code page is named by its own address.  NOT established
 * here: when the IR=0 key applies (only for a RAM PC; the range rule lives with the writer). */
#define NS_XL_IR0_KEY_PAGE_MASK 0xfffff000u
#define NS_XL_IR0_KEY_MODE 0u
static inline uint32_t ns_xl_ir0_key(uint32_t pc)
{
	return (pc & NS_XL_IR0_KEY_PAGE_MASK) | NS_XL_IR0_KEY_MODE;
}

#endif /* NS_XLATE_FETCH_MEMO_H */
