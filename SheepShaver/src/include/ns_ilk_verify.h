/*
 *  ns_ilk_verify.h - shadow verify mode of the RAM-target jump-cache stub (#3218 review)
 *
 *  NS_JIT_JUMP_CACHE_RAM_IR0=verify (the IR=0 arm) and NS_JIT_JUMP_CACHE_RAM=verify (the IR=1 arm),
 *  both default off.  In verify mode the stub, at the point where it would take a hit, does NOT
 *  jump: it writes its prediction (the block's code and chain entry, target PC, key, MSR, arm) into
 *  the one slot below and takes the ordinary exit to the C dispatcher.  The dispatcher, at its next
 *  decision for that PC, calls ppc_jit_aarch64_ilk_verify_note, which compares what C is about to
 *  run with the prediction and counts agree / disagree by class.
 *  WHY (technical): the stub's contract is "enter the block the dispatcher would have chosen"; the
 *  fixture checks each condition against forged and real states, but only a real run can show the
 *  stub's predictions and the dispatcher's choices agree over every one of ~65 M (IR=0) and ~488 M
 *  (IR=1) real decisions.  WHY (plain): before letting the shortcut jump, let it guess and let the
 *  slow path grade every guess.
 *  The mode arms no dispatch-observer bit (the stub's own mask test stays the stage-1 one, so the
 *  run is the product configuration in every other respect); the dispatcher's only cost when it
 *  is off is one load of `arm` per C dispatch.  What it does NOT establish: anything about hits
 *  the stub refused (those are ordinary misses), or about a run with verify off.
 */
#ifndef NS_ILK_VERIFY_H
#define NS_ILK_VERIFY_H

#include <stddef.h>
#include <stdint.h>

struct ns_ilk_verify_slot {
	uint64_t code;    /* entry->code the stub would have used (xlate_lookup's return) */
	uint64_t chain;   /* entry->chain_code it would have branched to */
	uint32_t pc;      /* the target */
	uint32_t key;     /* the key the stub required */
	uint32_t msr;     /* MSR when the stub decided */
	uint32_t arm;     /* 0 = nothing pending, 1 = IR=1 arm, 2 = IR=0 arm */
};
/* How the dispatcher handled the PC (the `how` argument). */
enum {
	NS_ILKV_DISPATCH = 0,   /* after the lookup, before any compile: fn/xl_class/exact say what */
	NS_ILKV_INTERP,         /* do_interpret / skip_jit without a more specific reason */
	NS_ILKV_S1,             /* the #1621 S1 low-memory divert */
	NS_ILKV_VECTOR,         /* v02.27 vector custody; never produced since #2210 retired it (kept for receipt schema) */
	NS_ILKV_NKCOPY,         /* #1170 NK copy-access custody force (GATE 1) */
	NS_ILKV_OTHER_ROUTE,    /* the guest-instruction JIT route */
};

#ifdef __cplusplus
extern "C" {
#endif
extern struct ns_ilk_verify_slot ns_ilk_verify;
void ppc_jit_aarch64_ilk_verify_note(uint32_t pc, int how, const void *fn, int xl_class, uint32_t xl_key,
                                     int exact, uint32_t msr);
#ifdef __cplusplus
}
#endif

#endif /* NS_ILK_VERIFY_H */
