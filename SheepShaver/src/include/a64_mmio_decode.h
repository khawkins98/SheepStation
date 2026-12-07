/*
 *  a64_mmio_decode.h - decoder for the JIT's guest-memory access forms (SPIKE-S2 §4.1).
 *  The JIT emits exactly one form family: LDR/STR{B,H,,X} Rt, [Xn, Wm, UXTW]
 *  ({0x38,0x78,0xB8,0xF8} {60=load,20=store} 4800, fixed-bits mask 0xFFE0FC00) —
 *  see ppc-codegen-aarch64.h:150-181. Anything else is NOT a JIT guest access.
 */

#ifndef A64_MMIO_DECODE_H
#define A64_MMIO_DECODE_H

#include <stdint.h>

struct A64MemAccess {
	bool     is_load;
	unsigned size_log2;   // 0=B 1=H 2=W 3=X
	unsigned rt, rn, rm;
};

// Returns true iff insn is one of the 8 JIT-emitted register-offset UXTW forms.
extern bool A64DecodeMMIOAccess(uint32_t insn, A64MemAccess *out);

// Returns true iff insn is the REV/REV16 the JIT pairs with a width-size_log2
// access on register rt (REV16 W for H, REV W for W, REV X for X). Byte accesses
// have no swap insn; callers must not ask (size_log2==0 returns false).
// Matches only source==dest swaps (the load-path form); store-side REVs use a
// distinct source register and are never verified through this function.
extern bool A64IsPairedSwap(uint32_t insn, unsigned size_log2, unsigned rt);

// Byte-swap an architectural value to/from raw memory order for a given width.
extern uint64_t A64SwapForWidth(uint64_t v, unsigned size_log2);

// Replay a backpatched MMIO site's ORIGINAL access raw against guest memory
// (used when the thunk's EA is NOT device space — backpatched code locations are
// shared by guest paths with different base registers). frame[0..28] = x0..x28
// as banked by the thunk; guest EA = (uint32)frame[acc->rm]; host_base is the
// host address of guest 0 (caller passes its addressing-model base — kept as a
// parameter so this stays pure and standalone-testable, no NATMEM knowledge here).
// Semantics are byte-identical to the patched LDR/STR (see .cpp for the
// endianness reasoning).
extern void mmio_thunk_raw_access(uint64_t *frame, const A64MemAccess *acc,
                                  uint8_t *host_base);

/* ---- Hot-site backpatch contract between mmio_machfault.cpp and the JIT ----
 * mmio_machfault.cpp counts Mach faults per native site and, at the threshold,
 * asks the JIT to rewrite the site into a call to an MMIO thunk.  The JIT
 * (ppc-jit.cpp, NS_MMIO_BACKPATCH builds) provides strong definitions; every
 * other build links inert weak stubs in mmio_machfault.cpp.  The declarations
 * live here so both sides are compiled against one signature: these are
 * extern "C" and a mismatch would otherwise link silently.
 *
 * Refusal reasons are reported per fault in the [MMIO-SITE-PATCH] exit line so
 * a run whose sites stay on the host-fault path says why (#3174). */
enum MMIOPatchRefusal {
	MMIO_PATCH_REFUSED_NONE = 0,
	MMIO_PATCH_REFUSED_UNAVAILABLE,    // no JIT backpatcher linked (weak stub)
	MMIO_PATCH_REFUSED_NO_THUNK,       // thunk not laid (init failed / before init)
	MMIO_PATCH_REFUSED_REGISTRY_FULL,  // patched-site registry at capacity this generation
	MMIO_PATCH_REFUSED_OUT_OF_RANGE,   // no thunk within direct BL range of the site
	MMIO_PATCH_REFUSED_SWAP_CONTRACT,  // load site not followed by its paired REV (raw-load patching off)
	MMIO_PATCH_REFUSED_COUNT
};

/* How a site is patched, and therefore which value convention the thunk uses.
 *
 * The JIT pairs every width>1 guest LOAD with a REV of the same register right
 * after it (raw little-endian register image -> architectural big-endian value),
 * EXCEPT the byte-reversed loads lwbrx/lhbrx: guest memory is big-endian, so a
 * byte-reversed load is exactly the host's little-endian LDR and the JIT emits no
 * swap (ppc-jit.cpp "case 534"/"case 790").
 *
 *  SINGLE     stores and byte loads: one word (LDR/STR -> BL).  Stores were always
 *             patched like this whatever preceded them: the thunk reads the RAW
 *             register image the STR would have written and swaps it to the
 *             architectural value, which is right for stw (REV ran first) and for
 *             stwbrx/sthbrx (no REV, the register IS the reversed image) alike.
 *  NOP_SWAP   width>1 load followed by its paired REV (the "swap contract"): BL +
 *             NOP over the REV; the thunk delivers the ARCHITECTURAL value.
 *  RAW_LOAD   width>1 load NOT followed by its paired REV (lwbrx/lhbrx shape):
 *             one word only; the next instruction is left to run; the thunk
 *             delivers exactly what the original LDR would have put in Xt (the
 *             raw little-endian image, zero-extended) -- the same value the cold
 *             fault path injects for every load.  #3174.
 *
 * What the swap contract protects, and why RAW_LOAD keeps it: delivering an
 * architectural value is only correct if the instruction after the LDR is the
 * REV that would have produced it, and NOPing that word is only safe if it is
 * that REV.  RAW_LOAD does neither: it rewrites no second word and delivers the
 * LDR's own result, so it does not depend on what follows. */
enum MMIOPatchMode {
	MMIO_PATCH_MODE_NONE = 0,   // refused (see *refusal)
	MMIO_PATCH_MODE_SINGLE,
	MMIO_PATCH_MODE_NOP_SWAP,
	MMIO_PATCH_MODE_RAW_LOAD
};
/* Pure classification of one decoded site and the word after it.  With
 * raw_load_allowed false (NS_JIT_MMIO_PATCH_RAW_LOAD=0) an unpaired width>1
 * load is refused SWAP_CONTRACT exactly as before #3174's raw-load change. */
extern int A64MMIOPatchModeFor(const A64MemAccess *acc, uint32_t next_insn,
                               bool raw_load_allowed, int *refusal);
/* The value a patched load site's thunk writes to Xt, from the architectural
 * value the device (or a big-endian memory read) produced: truncated to the
 * access width, and byte-reversed back to the raw LDR image for RAW_LOAD. */
extern uint64_t A64MMIOThunkLoadValue(uint64_t arch, unsigned size_log2, int mode);

extern "C" bool ppc_jit_pc_in_cache(const void *host_pc);
/* *mode (may be NULL) receives the MMIOPatchMode used when the patch succeeds. */
extern "C" bool ppc_jit_backpatch_mmio(uint32_t *site, const A64MemAccess *acc,
                                       int *refusal, int *mode);
/* Code-cache generation: changes whenever native addresses may be reused for
 * different code (full reset or metadata rollover).  Fault counts recorded in
 * an older generation describe code that no longer exists at that address. */
extern "C" uint64_t ppc_jit_mmio_code_generation(void);
/* Refusal census owner lookup (NS_JIT_MMIO_REFUSAL_CENSUS): the guest block
 * that owns a native site and the site's offset in it; with NS_JIT_FATAL_MAP=1
 * also the guest instruction whose native interval contains it.  Returns 0
 * (unknown), 1 (block) or 2 (block + source).  Mach thread, emulation suspended. */
extern "C" int ppc_jit_mmio_site_owner(const void *host_pc, uint32_t *block_pc,
                                       uint32_t *native_off, uint32_t *src_pc,
                                       uint32_t *src_op);
/* Thunk placement receipts for the exit line (all zero without the JIT). */
extern "C" void ppc_jit_mmio_patch_stats(uint64_t *thunks_laid, uint64_t *far_patches,
                                         unsigned *sites_live, unsigned *site_capacity);
/* #3242 site-id lookup receipts for [MMIO-SITE-ID] (mode -1 without the JIT). */
extern "C" void ppc_jit_mmio_site_id_stats(int *mode, uint64_t *lookups, uint64_t *hits,
                                           uint64_t *misses);
/* #3209/#3221 multi-reason refusal visibility: counts faults where a site failed
 * more than one backpatch refusal predicate at once, plus non-exclusive totals
 * per MMIOPatchRefusal bucket so fixed primary precedence cannot silently
 * undercount a later bucket. */
extern "C" void ppc_jit_mmio_refusal_overlap_stats(uint64_t *multi,
                                                   uint64_t per_reason[MMIO_PATCH_REFUSED_COUNT]);

#endif
