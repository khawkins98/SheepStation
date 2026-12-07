/*
 *  ns_dispatch_observe.h - the dispatch observer mask (#2927 WP5 C1)
 *
 *  One word, g_dispatch_observe_mask, answers "could any default-off observer
 *  in the AArch64 JIT block dispatcher act on this dispatch?".  The dispatcher
 *  (powerpc_cpu::execute in ppc-cpu.cpp) loads it once per block dispatch; zero
 *  means it runs only the default-on items and the block, and non-zero sends
 *  it to a cold out-of-line copy of the original observer sequence.
 *
 *  Why: with every observer off, the inline "is X armed?" tests cost about 310
 *  host instructions per dispatch, 23.4% of host instructions retired to READY
 *  (MEASURED, n=2 per arm, #2927 WP5 pre-measurements).
 *
 *  Invariant: a bit is set whenever its observer could act.  Bits start set
 *  (NS_DOBS_INITIAL), so every lazily latched gate is still evaluated at the
 *  dispatch where the original code evaluated it.  Only the dispatcher clears
 *  a bit (ns_dispatch_observe_settle in ppc-cpu.cpp), and only after reading,
 *  without side effects, that the observer's own state is resolved and off.
 *  Any code that turns an observer on after that must call
 *  ns_dispatch_observe_arm() with its bit, AFTER writing the observer's state.
 *  Plain terms: clearing late costs speed only; setting late makes an armed
 *  observer silently blind, so every arming site sets its bit.
 *
 *  What it does not establish: a set bit does not mean the observer is
 *  armed or will fire (an unresolved latch counts as "could act"); the mask
 *  covers only the observer tests moved out of the two JIT dispatch sites,
 *  not observers elsewhere in execute(), the interpreter lanes or the JIT.
 *
 *  Adding an observer to the dispatch sites: put its call in the cold lambdas
 *  in execute() (never on the inline fast path), give it a bit below, add its
 *  side-effect-free "could act" test to ns_dispatch_observe_peek(), add every
 *  state write that can turn it on (other than its own lazy latch) to
 *  ns_dispatch_observe_arm(), and add the row to
 *  SheepShaver/tools/test_dispatch_observe_mask_source.py.  That test fails
 *  until all four exist.
 *
 *  One bit is a ROUTE request, not an observer: NS_DOBS_GUEST_TICKS (#2927 C4
 *  step 3a).  The guest Ticks producer latch (ns_guest_ticks_record) is a
 *  default-on item that runs inline on every C dispatch; it hands Ticks to the
 *  guest when a C-dispatched block entry sees r24 == the published producer PC.
 *  Generated code that skips the C dispatcher (the jump-cache probe today, the
 *  arena probe of stage 3) reads this word and falls back to C while it is
 *  non-zero, so the bit keeps every such entry visible to the latch until the
 *  latch fires.  The C dispatcher itself does NOT go cold for this bit alone
 *  (ns_dispatch_observe_cold in ppc-cpu.cpp): its inline path already runs the
 *  latch, so the observer copy would only add cost.  It is cleared by settle,
 *  called by the latch when it fires, or abandoned (with a WARN receipt) after
 *  NS_GUEST_TICKS_ROUTE_BOUND C dispatches on an arm whose producer is never
 *  reached, so such an arm cannot run with the jump cache off for the whole run.  What it does not establish: direct
 *  chains and stage-1 not-taken exits never read this word, so entries by
 *  those routes stay invisible to the latch, exactly as on main before it.  (The
 *  v02.27 BTB fast path, a third such route, was deleted with stage 3b; the stage-3b
 *  arena probe reads this word like the stage-2 probe.)
 */
#ifndef NS_DISPATCH_OBSERVE_H
#define NS_DISPATCH_OBSERVE_H

#include <stdint.h>

enum : uint64_t {
	NS_DOBS_IJIT          = 1ull << 0,   /* NS_M18 ijit owner forced-exact route */
	NS_DOBS_IWIN          = 1ull << 1,   /* NS_M18_INTERP_WINDOW force-interp */
	NS_DOBS_RAGE128PS     = 1ull << 2,   /* NS_M18_RAGE128PS_PRODUCER_TRACE force-interp */
	NS_DOBS_V0213         = 1ull << 3,   /* NS_M18_V0213_ATA_REQUEST_TRACE force-interp */
	NS_DOBS_POST_MR       = 1ull << 4,   /* NS_M18_POST_MAKEREADY_JOIN force-interp + boundary */
	NS_DOBS_JIT_VERIFY    = 1ull << 5,   /* NS_JIT_VERIFY pre/post differential */
	NS_DOBS_FL_FETCH      = 1ull << 6,   /* #1621 S0 flat-fetch lane note */
	NS_DOBS_Q7            = 1ull << 7,   /* #1621 Q7 MemRetry census PC note */
	NS_DOBS_CHAIN_LOG     = 1ull << 8,   /* NS_JIT_CHAIN_LOG dispatch ring */
	NS_DOBS_SEED          = 1ull << 9,   /* NS_SEED_MEM PC-triggered seeds */
	NS_DOBS_SNAPSHOT      = 1ull << 10,  /* NS_M18_SNAPSHOT_AT */
	NS_DOBS_FE06          = 1ull << 11,  /* C5 FE06 helper receipt / segment digest poll */
	NS_DOBS_PAYLOAD       = 1ull << 12,  /* VM payload outcome poll */
	NS_DOBS_BLOCK_OBS     = 1ull << 13,  /* ns_m18_block_observers_armed() banks */
	NS_DOBS_PK            = 1ull << 14,  /* #2847 PkBlockHook */
	NS_DOBS_BOMBPC        = 1ull << 15,  /* bomb-PC ring */
	NS_DOBS_MIXEDMODE     = 1ull << 16,  /* MixedMode resume join (XCUR pairing) */
	NS_DOBS_XCUR          = 1ull << 17,  /* NS_M18_XCUR_TRACE first-68k join */
	NS_DOBS_PROBE68K      = 1ull << 18,  /* NS_PROBE_68K / systraj recorder */
	NS_DOBS_NM_TRACE      = 1ull << 19,  /* NS_NM_TRACE */
	NS_DOBS_F2043         = 1ull << 20,  /* #2043 fetch check */
	NS_DOBS_JSRL          = 1ull << 21,  /* NS_M18_JSR_LEDGER */
	NS_DOBS_FW            = 1ull << 22,  /* NS_M18_FRAME_WATCH */
	NS_DOBS_DW            = 1ull << 23,  /* NS_M18_DWELL_WORK */
	NS_DOBS_VH            = 1ull << 24,  /* NS_M18_VECTOR_HIST */
	NS_DOBS_VMCS          = 1ull << 25,  /* NS_M18_VM_CS_BRACKET */
	NS_DOBS_BOOT_PHASE    = 1ull << 26,  /* NS_BOOT_PHASES 68k landmarks */
	/* bit 27 retired (#3161): was NS_DOBS_TRACK_PC; device diagnostics now read
	 * exact access-time guest PC via ns_device_access_guest_pc() (mmio_access_pc.h). */
	NS_DOBS_IRING         = 1ull << 28,  /* NS_INTERP_RING JIT block capture */
	NS_DOBS_ATA_ACCEPT    = 1ull << 29,  /* NS_M18_ATA_ACCEPT */
	NS_DOBS_RUNTIME_PC    = 1ull << 30,  /* NS_RUNTIME_PC_PROBE (site 1) */
	NS_DOBS_PROBE_PC      = 1ull << 31,  /* NS_PROBE_PC */
	/* bit 32 retired (#3380): was NS_DOBS_NATIVE_AB (unused DATA_MMU native A/B fixture). */
	NS_DOBS_JIT_PROFILE   = 1ull << 33,  /* B1 block profiler (site 1) */
	NS_DOBS_ICOUNT_VERIFY = 1ull << 34,  /* #1951 NS_ICOUNT_EXACT=verify */
	NS_DOBS_GUEST_TICKS   = 1ull << 35,  /* route: Ticks producer latch unseen (see above) */
	NS_DOBS_WP4_EXT       = 1ull << 36,  /* bounded external interrupt witness */
	NS_DOBS_WP4_DEC_FRAME = 1ull << 38,  /* raw DEC entry/immediate RFI witness; 37 owned by program */
	NS_DOBS_WP4_PROGRAM   = 1ull << 37,  /* one-attempt program entry/interval witness */
	NS_DOBS_FORCED        = 1ull << 63,  /* NS_DISPATCH_OBSERVE_FORCE=1 self-check */
	NS_DOBS_INITIAL       = ~0ull,
};

/* Arming: call AFTER the observer's own state write.  The dispatcher's settle
 * step re-reads that state after it clears, so this order cannot lose an arm.
 * Arming sites run on the CPU thread today (env latches, CPU-thread device
 * callbacks, the C5 receipt); the atomic OR is for safety, not a contract.
 * Defined (strong) in ppc-cpu.cpp, which owns the mask word.  A translation
 * unit that test binaries link without ppc-cpu.cpp (dev_via6522.cpp) carries a
 * weak no-op definition of this function, never of the mask: two weak mask
 * definitions with different initial values could let a zero win and blind
 * every lazily latched observer. */
extern "C" void ns_dispatch_observe_arm(uint64_t bits);

#ifdef NS_DISPATCH_OBSERVE_OWNER
/* Only ppc-cpu.cpp reads or owns the word itself.  One exception reads it: code generated
 * for the #2927 C4 stage-2 inline indirect lookup (ppc-jit.cpp emit_indirect_lookup) loads it
 * through ns_dispatch_observe_mask_addr() and takes the dispatcher exit while it is non-zero,
 * so every armed observer still sees every dispatch.  Nothing outside ppc-cpu.cpp writes it. */
extern "C" volatile uint64_t g_dispatch_observe_mask;

static inline uint64_t ns_dispatch_observe_load(void)
{
	return __atomic_load_n(&g_dispatch_observe_mask, __ATOMIC_RELAXED);
}
#endif

#endif /* NS_DISPATCH_OBSERVE_H */
