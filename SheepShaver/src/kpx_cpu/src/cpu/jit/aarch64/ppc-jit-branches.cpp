#include "ppc-jit-internal.h"

#ifdef __aarch64__
/* The not-taken exit.  Caller: decision already made (this code runs only on the not-taken
 * path), LR/CTR already architecturally final, lazy CR0 flushed.  Uses RTMP1/RTMP3, then the
 * ordinary exits (RTMP0).  Both exits charge the #1951 instruction count once each. */
void emit_indirect_not_taken_exit(JitCompilerState &jit, uint32_t next_pc)
{
	a64_ldr_w_imm(jit.emit, RTMP1, RSTATE, PPCR_SPCFLAGS);
	emit_and_imm32(jit, RTMP1, RTMP1, ~JIT_SPCFLAG_JIT_EXEC_RETURN, RTMP3);
	uint32_t *pending = jit.emit.code_ptr;
	const uint8_t r24_nt_saved = gs_r24_save();
	emit32(jit, 0);                                   /* placeholder CBNZ RTMP1, pending */
	emit_epilogue_with_pc(jit, next_pc, 0);           /* nothing pending: chain like bc */
	const int32_t off = (int32_t)((uint8_t *)jit.emit.code_ptr - (uint8_t *)pending);
	*pending = 0x35000000u | (((off >> 2) & 0x7FFFF) << 5) | RTMP1;   /* CBNZ */
	gs_r24_restore(jit, r24_nt_saved);
	emit_unchained_epilogue_with_pc(jit, next_pc);    /* pending: today's exit, same PC */
}

/* ---- #2927 C4 stage 2: inline lookup of TAKEN bclr/bcctr targets in ROM ----------------
 *
 * WHAT: the taken arm of bclr, and of an even-CTR unconditional or condition-only bcctr,
 * looks its target up in g_direct_rom[] (the dispatcher's own collision-free PC -> entry
 * table, filled only by jit_bc_insert, cleared by jit_bc_flush) and, on a hit, branches to
 * the target block's chain entry instead of returning to the C dispatcher.  A miss takes
 * exactly today's exit: bclr stores PC = LR & ~3 and returns, bcctr runs the interpreter
 * bridge.  Switch NS_JIT_JUMP_CACHE (the design's name): 1 on, 0 off, unset = the default,
 * JIT_JUMP_CACHE_DEFAULT, which is ON (latched at first use; NS_JIT_JUMP_CACHE=0 is the
 * rollback, and restores main's pre-stage-2 emitted code byte for byte).
 *
 * WHY (technical): bclr returns to C after every taken branch and bcctr is always bridged,
 * so each call into ROM through a TVector (CFM glue `bctr`) and each ROM-internal return
 * costs a full dispatcher round trip (H1 exit matrix, #2927: bcctr RAM->ROM 28.76M,
 * bclr ROM->ROM 9.90M, bcctr ROM->ROM 9.61M).  WHY (plain): when the code we are jumping to
 * is already translated, jump to it directly.
 *
 * SCOPE (deliberate limits; widening any of them is stage 3 or needs its own review):
 *  - TARGETS: ROM only, [0x50000000, 0x50000000 + min(4 MiB, registered ROM size)).  The
 *    OldWorld DR-emulator window (ROM+0x460000) lies above that range, so it is never a
 *    target.  RAM targets are refused because RAM blocks are keyed by (frame, mode) through
 *    xlate_prepare, so a PC-only probe could run another frame's code after a remap.  Arena
 *    targets are stage 3.
 *  - SOURCES: not the arena and not the DR-emulator window (jit_indirect_lookup_site_ok).
 *    The memory base RMEMBASE is loaded in the prologue, BEFORE chain_code, so a chain must
 *    join blocks with the same base: arena blocks use NATMEM_EMU, ROM and RAM blocks
 *    JIT_MEM_BASE (emit_load_mem_base).  RAM sources compiled under XLATE (s_xl_jit_emit)
 *    are ALLOWED only while the target range lies inside the registered "rom-area" aperture
 *    and NS_JIT_JUMP_CACHE_RAM_SRC is not 0 (see "RAM SOURCES UNDER XLATE" below); otherwise
 *    refused and counted (refused_xlate_ram_src).  RAM sources compiled before XLATE arms are
 *    allowed: arming flushes every block.
 *  - RAM SOURCES UNDER XLATE (#2927 C4, the RAM-to-ROM lift).  WHY (technical): RAM-PC
 *    blocks under XLATE are keyed by (frame page, mode), so an edge INTO one must pass
 *    xlate_prepare or the cross-page guard; that is the stated reason for the direct-chain
 *    rule (emit_epilogue_with_pc, xl_chain_forbidden: "no edge into or out of such a block
 *    chains", #2876), and its "out of" half carries no reason in the code or its history.
 *    An edge OUT of RAM into the ROM area needs no check: "rom-area" is an XLATE aperture
 *    from arming on and is never removed, and guest_xlate_fetch_pa answers APERTURE for it
 *    whatever the guest's map says (fills refuse apertures), so ns_xlate_jit_fetch_class
 *    returns 0 for every ROM PC at IR=0 and IR=1 and both dispatch sites then pick the ROM
 *    block by PC alone (lookup_fast) -- the dispatcher's choice does not depend on the source
 *    block, the source's (frame, mode) key, or MSR.  RAM and ROM blocks load the same
 *    RMEMBASE and the same callee-saved frame, and every XLATE/S1 data access tests MSR at
 *    run time, so a ROM block is entered correctly from any mode.  The only state-changing
 *    work a hit skips is latch consumption (XLATE arm, alias re-check, MMIO mirror, S1a,
 *    VM-shadow, NK-split, vec-gate, flat-map census), and bit 11 returns the probe to the
 *    dispatcher while any latch is pending; the rest (region counters, heartbeat, trace ring,
 *    arena-PC hooks) is accounting that ROM-to-ROM hits already skip.  WHY (plain): where a
 *    jump into ROM lands never depends on where it came from, so the C dispatcher has nothing
 *    to check that the probe does not.  Measured before bit 11 existed (#2966 round 1, three
 *    installed-target boots and SimpleText with RAM sources probed under XLATE): all clean.
 *    HOLDS ONLY while the probe span lies inside the registered aperture (checked here at
 *    compile time against ns_xlate_rom_area_base/size, written by the registration itself);
 *    says nothing about arena or RAM targets, about direct chains (still refused out of RAM),
 *    or about a ROM PC the guest maps elsewhere (none can: the aperture wins).
 *    NS_JIT_JUMP_CACHE_RAM_SRC=0 restores the refusal without turning stage 2 off.
 *  - KEY FOR A ROM TARGET: XLATE registers the whole ROM area as an aperture at arming
 *    (ppc-execute.cpp ns_xlate_try_arm "rom-area"), so ns_xlate_jit_fetch_class answers 0
 *    (plain PC-keyed lookup) for every ROM PC at IR=0 and IR=1, armed or not, and the
 *    dispatcher's lookup keys on the PC alone (ppc_jit_aarch64_lookup_fast; its nks gap
 *    refusal applies to the NanoKernel window in RAM, checked below at compile time).
 *  - NewClassic: refused (PkCountHook, its per-dispatch witness, is not behind the mask).
 *  - NOT EMITTED (compile time): canonical lane (no chaining), NS_JIT_NO_CHAIN, the #1951
 *    icount verify oracle, a chain-break or VM-activation-ledger split (those need every entry
 *    to cross the dispatcher), the 68k dispatcher observers and the input-edge trace, the
 *    canonical instruction route (NS_GUEST_INSTRUCTION_A64 or a published
 *    VM shadow), an NK gap overlapping ROM, and any branch with the indirect-profile,
 *    gap-target or passive-caller observer armed.  The interpreter (NS_USE_JIT=0) never runs
 *    generated code and is unaffected.
 *
 * THE KEY.  The probe compares nothing but the PC, because the table is indexed by PC with
 * one slot per word (no aliasing) and is the very table the dispatcher reads for ROM PCs.
 * Validity is the dispatcher's: an entry is used only if its `code` is non-null (a range or
 * single-PC invalidation nulls it in place, jit_bc_invalidate_pc / invalidate_victim) and its
 * `chain_code` is non-null (jit_bc_insert stores it only for a complete block, matching
 * lookup_fast's `complete` test).  Full flushes (FlushCodeCache, pool reset, metadata
 * rollover, XLATE arming, arena alias move) memset the table in jit_bc_flush.  Every revival
 * (retry tail, SC certificate, content reuse) re-enters through jit_bc_insert.  So a probe can
 * follow an entry only when the dispatcher's lookup would return the same code.
 *
 * DISPATCHER WORK SKIPPED ON A HIT, and why each is safe (fast-edge list pinned by
 * tools/test_dispatch_observe_mask_source.py FAST_EDGE_INLINE_CALLS):
 *  - spcflags service: tested here (every bit but JIT_EXEC_RETURN, as stage 1), and the ROM
 *    target's own chain entry polls again; a pending flag takes today's exit at the same PC.
 *  - deferred JIT flush latches (XLATE arming, alias re-check, MMIO-registry mirror clear,
 *    NK-split arm/disarm, vec-gate disarm, flat-map census, VM-shadow publish, S1a): several
 *    can be set under generated code (interp-data arming inside a bridge, the DEC seam,
 *    EMUL_OPs).  Every one is set through ns_jit_flush_latch_request(), which raises
 *    SPCFLAG_JIT_FLUSH_REQUEST, and check_spcflags keeps that bit set while any latch is
 *    pending (ns_jit_flush_latch.h), so the flags test here misses (reason "flush") until
 *    the dispatcher has consumed the latch.  Direct chains do not test bit 11: their exposure
 *    is pre-existing on main and unchanged here.
 *  - every default-off dispatcher observer: g_dispatch_observe_mask is read at RUN time on
 *    every probe (one load), so an observer armed after this block was compiled still sees
 *    every dispatch.  Cheaper than invalidating sites at arming (arming can happen inside
 *    generated code, where a flush would unmap the running block) and needs no site registry.
 *  - default-on items: the MRT token, selector census and first-DR marker act only on arena
 *    PCs.  PROGRESS-HWM's Ticks producer latch (ns_guest_ticks_record) is NOT arena-only: the
 *    published producer is always a plausible low-ROM 68k PC, so it accepts any C-dispatched
 *    entry with r24 == producer; that is why the probe reads the mask word, which holds
 *    NS_DOBS_GUEST_TICKS until the latch fires (#2927 C4 step 3a).  The NK copy audit (ROM 500f4e40/500f4f44) requires NS_JIT_NO_CHAIN=1,
 *    which emits no probe.  [READY-WORK] blocks and the region counters no longer count a hit:
 *    they become "C dispatches"; s_ilk_hits + s_ilk_hits_xl_ram count the hits, so blocks +
 *    hits is the old count.
 *    The trace ring and NS_JIT_TRACE file lose hit transitions, as they already do for chains.
 *  - NS_JIT_VERIFY arms the observer mask (NS_DOBS_JIT_VERIFY), so under verify every probe
 *    misses: verify never checks the probe's hit path.
 * WHAT THIS DOES NOT ESTABLISH: anything about RAM or arena targets, about a ROM that is not
 * registered at 0x50000000 (no probe is emitted then), or about direct chains. */
int s_ilk_enabled = -1;
uint64_t s_ilk_sites_bclr = 0, s_ilk_sites_bcctr = 0;
/* Dynamic counters, written by generated code: hits, then misses by reason (index =
 * JIT_ILK_MISS_*).  Kept together so one address covers all misses.  The hit word is stored in
 * front of g_direct_rom (#3174, jit_direct_rom_block), still exact and still zero at start. */
uint64_t &s_ilk_hits = s_direct_rom_block.hits;
/* Hits from RAM sources compiled under XLATE (the RAM-to-ROM lift).  A separate counter, not a
 * second increment: such a site bumps this word INSTEAD of s_ilk_hits (same instruction count),
 * so the lift's gain is visible and the receipt's hits= is the sum (jit_ilk_hits_total). */
uint64_t &s_ilk_hits_xl_ram = s_direct_rom_block.hits_xl_ram;
uint64_t s_ilk_miss[5] = {0, 0, 0, 0, 0};
/* #2927 C4 3a follow-up: probe misses with reason "mask", for the Ticks latch WARN receipt.
 * Stage 3b: the arena probe's mask misses are added (defined below; the same reason, the same
 * route bit), so the WARN's probe_miss_mask= stays "every probe the route bit sent to C". */
uint64_t s_ilk_arena_miss[5] = {0, 0, 0, 0, 0};   /* index = JIT_ILK_MISS_*, arena probe */
/* Stage 3c: the arena bcctr probe's own misses (same reasons, same route bit), kept apart from
 * the arena bclr probe's so each stage's receipt reads on its own. */
uint64_t s_ilk_arena_bcctr_miss[5] = {0, 0, 0, 0, 0};
/* #2927 C4 stage 4: the RAM-target stub's mask misses and hits (defined with the stub below). */
static uint64_t jit_ilk_ram_mask_misses(void);
static uint64_t jit_ilk_ram_hits(void);
extern "C" uint64_t ppc_jit_aarch64_ilk_miss_mask(void)
{
	/* Stage 4: a RAM-target stub mask miss is a probe the mask sent to C as well (it is reached
	 * only after a ROM range miss, which is not counted as a mask miss), so it belongs here. */
	return s_ilk_miss[JIT_ILK_MISS_MASK] + s_ilk_arena_miss[JIT_ILK_MISS_MASK] +
	       s_ilk_arena_bcctr_miss[JIT_ILK_MISS_MASK] + jit_ilk_ram_mask_misses();
}
uint64_t s_ilk_refused_xl_ram = 0;   /* compile time: RAM source under XLATE refused */
/* NS_JIT_JUMP_CACHE_RAM_SRC: the RAM-to-ROM lift's own rollback (1 on, 0 off, unset = the
 * default below), latched at first use.  0 restores stage 2's refusal of RAM sources under
 * XLATE and leaves the rest of the jump cache as it is.  Default: see JIT_JUMP_CACHE_RAM_SRC_DEFAULT. */
int s_ilk_ram_src_enabled = -1;
/* Default ON: #2927 C4 RAM-to-ROM lift, proposed default on with its evidence in the PR
 * (fixture and mutants, installed-target ON/OFF boots, SimpleText, golden path). */
/* The switch's default: ON (#2927 C4 stage 2, flipped in the same PR after the default-on
 * evidence: fixtures and mutants, installed-target boots, golden path, app lifecycle).
 * Guest VM on: since #3451 the guest's VM request is honoured by default on exact v02.28
 * Coherent at 128/256/512 MiB. Coherent DECLINES the host VM shadow ([XLATE] VM-SHADOW
 * DECLINED), so ns_m18_vm_shadow_active_flag stays 0 and the probe stays live there (11-28
 * default VM-on installed-target: [JIT-ILOOKUP-ARENA] hits=293M, [JIT-ILOOKUP-RAM] hits=62M).
 * Only a published VM shadow (the legacy Routed lane, #2982) stops new probe sites: after
 * that publish none is compiled (jit_indirect_lookup_site_ok) and every block is flushed.
 * NS_JIT_JUMP_CACHE=0 opts out.  Consequence for every default boot: the
 * [READY-WORK]/[HB] blocks= and [RATE-HEALTH] block counts are C dispatches only; the
 * probe's hits are in [JIT-ILOOKUP] hits= and HB ilk_hits=, so blocks + hits is the
 * pre-stage-2 count. */
static_assert(offsetof(jit_bc_entry, code) % 8 == 0 && offsetof(jit_bc_entry, code) < 32760 &&
              offsetof(jit_bc_entry, chain_code) % 8 == 0 && offsetof(jit_bc_entry, chain_code) < 32760,
              "the inline lookup loads code/chain_code with scaled 64-bit LDR immediates");
static_assert(sizeof(g_direct_rom[0]) == 8, "the inline lookup indexes g_direct_rom with LSL #3");

/* ---- #3174: shared pieces of the probe and RAM-stub HIT paths ------------------------------
 * The jump-cache probes run about 2.9 G times per 9.2.2 install copy (#3174 transfer map), so
 * every instruction on their hit path is worth about 0.2% of the copy's host instructions.
 * These two helpers remove four of them without changing what a hit tests or counts. */

/* x<code> = entry->code, x<chain> = entry->chain_code, both from x<entry> with ONE LDP (the two
 * fields are adjacent, jit_bc_entry).  The caller then tests code before chain_code, exactly as
 * the two LDRs this replaces did, so a miss is attributed to the same reason.  `chain` may equal
 * `entry` (non-writeback LDP permits Rt2 == Rn); `code` must differ from both. */
static void emit_ldp_code_chain(JitCompilerState &jit, int code, int chain, int entry)
{
	static_assert(offsetof(jit_bc_entry, chain_code) == offsetof(jit_bc_entry, code) + 8 &&
	              offsetof(jit_bc_entry, code) % 8 == 0 && offsetof(jit_bc_entry, code) / 8 < 64,
	              "LDP code, chain_code needs adjacent 8-aligned fields within the signed imm7 range");
	emit32(jit, 0xA9400000u | ((uint32_t)(offsetof(jit_bc_entry, code) / 8) << 15) |
	       ((uint32_t)chain << 10) | ((uint32_t)entry << 5) | (uint32_t)code);   /* LDP xc, xch, [xe, #code] */
}

/* Count one probe hit in *ctr, exactly as before (64-bit load, +1, store).  WHY: the counters
 * ([JIT-ILOOKUP*] hits=, HB ilk_*hits=, [JIT-FASTPATH] LIVE) are the project's liveness witness
 * for the jump cache, so they must stay exact; what is removed is only the MOVZ/MOVK sequence
 * that rebuilt the counter's address on every hit.  Each table now carries its counters directly
 * in front of it (jit_direct_rom_block, jit_direct_arena_block, jit_bc_front_block), and the
 * caller passes the register that still holds that table's address, so the counter is one
 * LDUR/STUR offset away.  Falls back to the full address (into `addr`) whenever the counter is
 * outside LDUR's signed 9-bit reach -- e.g. the #3218 verify counters, which do not live there --
 * so a layout change can only cost the old three instructions, never a wrong count.
 * Clobbers `rt` (and `addr` on the fallback). */
void emit_ilk_hit_count(JitCompilerState &jit, uint64_t *ctr, int base_reg, const void *base, int rt, int addr)
{
	const intptr_t off = (intptr_t)(uintptr_t)ctr - (intptr_t)(uintptr_t)base;
	if (off >= -256 && off <= 255) {
		const uint32_t imm9 = ((uint32_t)off & 0x1FFu) << 12;
		emit32(jit, 0xF8400000u | imm9 | ((uint32_t)base_reg << 5) | (uint32_t)rt);   /* LDUR xt, [xb, #off] */
		emit32(jit, 0x91000400u | ((uint32_t)rt << 5) | (uint32_t)rt);               /* ADD xt, xt, #1 */
		emit32(jit, 0xF8000000u | imm9 | ((uint32_t)base_reg << 5) | (uint32_t)rt);   /* STUR xt, [xb, #off] */
	} else {
		emit_load_imm64(jit, addr, (uint64_t)(uintptr_t)ctr);
		emit32(jit, 0xF9400000u | ((uint32_t)addr << 5) | (uint32_t)rt);             /* LDR xt, [xa] */
		emit32(jit, 0x91000400u | ((uint32_t)rt << 5) | (uint32_t)rt);               /* ADD xt, xt, #1 */
		emit32(jit, 0xF9000000u | ((uint32_t)addr << 5) | (uint32_t)rt);             /* STR xt, [xa] */
	}
}
#if defined(PPC_JIT_STANDALONE_HARNESS)
static uint64_t s_ilk_harness_mask = 0;
extern "C" __attribute__((weak)) const volatile uint64_t *ns_dispatch_observe_mask_addr(void)
{ return &s_ilk_harness_mask; }
#else
#endif
/* Exclusive end of the target range: 0 = no probe (ROM not registered at the table base). */
/* Site-independent compile-time decision.  Every input is latched from the environment or
 * fixed before the first compile, except the VM-shadow flag (a publish also flushes every
 * block and raises SPCFLAG_JIT_FLUSH_REQUEST, so a site compiled earlier never outlives it)
 * and the NK gap geometry (checked against the ROM range each time). */

/* ---- #2927 C4 stage 3b: inline lookup of TAKEN bclr targets in the 68k ARENA -----------
 *
 * WHAT: a taken bclr (the exact-blr shortcut and the general case-16 form) compiled from an
 * ARENA source looks its target up in g_direct_arena[] and, on a hit, branches to the target
 * block's chain entry instead of returning to the C dispatcher.  Same probe as stage 2
 * (emit_indirect_lookup_in, below): range, full observer mask, flags, table, hit.  A miss takes
 * exactly today's exit (PC = LR & ~3, return).  Switch NS_JIT_JUMP_CACHE_ARENA (1 on, 0 off,
 * unset = JIT_JUMP_CACHE_ARENA_DEFAULT, ON), latched at first use; NS_JIT_JUMP_CACHE=0 turns
 * stage 2 and 3b off together.  With the arena switch off, every arena bclr emits main's
 * pre-3b exit byte for byte (the BTB fast path that used to sit ahead of it is deleted in the
 * same PR, so that arm differs from main only by the deleted fast path).
 *
 * WHY (technical): the ROM's 68LC040 interpreter, relocated to the arena at 0x68000000, ends
 * each 68k instruction with a taken `bgelr cr2`/`blr` into the next handler, a megamorphic
 * target (MEASURED, main 30086ca34, 3 boots, NS_EXITHIST: 198.3-199.0M of ~278M C dispatches
 * to READY are arena->arena taken bclr; 246 sites with >16 targets carry 91%).  Each was a
 * full dispatcher round trip.  WHY (plain): the next 68k instruction's handler is usually
 * already translated; jump straight to it.
 *
 * SCOPE (deliberate limits; widening any of them needs its own review):
 *  - SOURCES and TARGETS: both in the arena [0x68000000, 0x68100000).  A target outside it
 *    takes today's exit (range miss).  Arena blocks load RMEMBASE = NATMEM_EMU in the prologue,
 *    before chain_code, so only an arena->arena edge keeps the base right; ROM->arena,
 *    arena->ROM and anything into RAM stay in C.  bclr here; arena bcctr is stage 3c (below).
 *  - The arena must be the HEAVY one (jit_pc_in_arena_emulator with ns_m18_natmem_emu_base
 *    set).  NewClassic's arena-on-the-ordinary-base (#2851 PK-13) is refused: PkCountHook is
 *    a per-dispatch witness not behind the mask.
 *  - NOT EMITTED (compile time, each counted by reason in [JIT-ILOOKUP-ARENA] refused_*): the
 *    switches off or the canonical instruction route (switch); no chaining (canonical lane,
 *    NS_JIT_NO_CHAIN, a retry-tail leader, runtime chain disable) (no_chain); the #1951 icount
 *    verify oracle (icount_verify); a chain-break or VM-activation-ledger split, the 68k
 *    dispatcher observers, the input-edge trace (dispatch_observer); the indirect-profile,
 *    gap-target or passive-caller observer on this branch (site_observer); a published VM
 *    shadow (vm_shadow: #2982, guest VM on, keeps ns_mrt_vec_dispatch/ns_mrt_arena_resume on
 *    every arena entry); NewClassic (newclassic); not the HEAVY arena (not_heavy); an NK
 *    fetch gap overlapping the arena (nk_gap).  Each mirrors a stage-2 refusal whose reason
 *    also holds for an arena source; stage 2's XLATE RAM-source rule and its ROM span do not
 *    apply (the source is never RAM and the arena table is fixed at 1 MiB).
 *
 * KEY AND VALIDITY: as stage 2.  g_direct_arena[] has one slot per word (no aliasing) and is
 * the table the dispatcher's lookup_fast/jit_bc_lookup reads for arena PCs; filled only by
 * jit_bc_insert, entries nulled in place by range/PC kills (code == NULL), chain_code NULL
 * until complete, the whole table cleared by jit_bc_flush (FlushCodeCache, pool reset,
 * metadata rollover, XLATE arming, an arena alias move).
 *  COHERENT MEMORY: at IR=1 the dispatcher admits an arena PC only while the guest maps that
 *    page onto the alias 0x68000000 -> 0x00f00000 (ppc-execute.cpp ns_xlate_jit_fetch_class,
 *    asked per C dispatch).  A hit skips that per-page question.  What keeps it answered:
 *    BAT and SDR1 changes (ns_xlate_flush) request the alias re-check through
 *    ns_jit_flush_latch_request, which raises SPCFLAG_JIT_FLUSH_REQUEST (bit 11); the flags
 *    test below sees bit 11, so every probe misses (reason flush) until the dispatcher has
 *    re-checked the alias and, if it moved, flushed the tables.  SR changes cannot move a
 *    BAT translation (a BAT match is by EA alone).  A PAGE-TABLE change (a PTE edit, tlbie)
 *    requests nothing, so a hit stays exact only while the alias is BAT-served: MEASURED for
 *    this PR on 9.2.2/v02.28 (throwaway census, lead-20261114-arena-probe): every IR=1 arena
 *    fetch fill resolved by IBAT onto the alias, none by PTE.  WHAT THIS DOES NOT ESTABLISH:
 *    a ROM or OS release that maps the arena through the page table; for such a page a hit
 *    could run a block after a PTE remap that the dispatcher would have sent to the decode
 *    cache.  That exposure already exists for arena direct chains (a `b` between arena
 *    blocks is never re-checked either); 3b widens it to taken bclr edges, it adds no new kind.
 *  SELF-MODIFICATION: unchanged from main (icbi/range kills null the entry; whether an icbi
 *    on the physical name reaches the arena alias is the pre-existing open question of the
 *    design note, identical for the dispatcher and for today's arena direct chains).
 *
 * POLLING (the bound this PR relies on): arena blocks have no entry poll
 * (jit_pc_skips_entry_poll: a mid-68k-instruction poll would let HandleInterrupt clobber the
 * cr field the handlers carry across blocks).  Before 3b every taken arena bclr returned to
 * C, which serviced spcflags; now the probe's flags test is the only interrupt/flush bound
 * between 68k instructions.  It tests every bit but JIT_EXEC_RETURN (stage 1's mask, bit 11
 * included), and the full 64-bit observer mask, BEFORE the BR, at every site it is emitted;
 * a pending bit takes today's exit with PC = the target, so check_spcflags runs at the same
 * PC as before and the probe itself delivers nothing inside a handler.  (EXCEPTION, opt-in
 * only: the #3256 bounded arena-poll trial, NS_WP4_ARENA_POLL=1 with NS_WP4_EXT_TRIAL=sustained
 * on exact v02.28 with guest VM off, gives 13 listed arena block starts -- several of them
 * inside 68k handlers -- the ordinary entry poll; see jit_pc_wp4_arena_poll_site and
 * wp4_ext_trial.h.  Unarmed, this paragraph holds as written.)  Resulting bound: a flag raised
 * while arena code runs is seen at the next taken arena bclr (the end of the current 68k
 * instruction) or at the next C exit, whichever comes first -- the same instruction boundary
 * as before 3b (stage 3c adds the taken arena bcctr probe, the same test).  NOT bounded by this: arena->arena DIRECT chains (#1952 skip-poll chains, no
 * flags test, pre-existing and unchanged) and a handler loop that never reaches a taken bclr
 * (as before: the old exit was at the same bclr).
 *
 * DISPATCHER WORK SKIPPED ON A HIT, beyond stage 2's list (fast edge pinned by
 * tools/test_dispatch_observe_mask_source.py FAST_EDGE_INLINE_CALLS), for arena entries:
 *  - ns_guest_ticks_record (Ticks producer latch): the route bit NS_DOBS_GUEST_TICKS is in the
 *    mask word until the latch fires, so every arena probe misses (reason mask) and the
 *    latch sees every entry, as on main.  After the 100M-C-dispatch route bound the bit is
 *    given up and later arena entries are hits: see NS_GUEST_TICKS_ROUTE_BOUND (ppc-cpu.cpp).
 *  - ns_ui_auth_observe (NS_UI_AUTH=1, armed by the installed-target product gate): NOT behind
 *    the mask on purpose (that would turn the probe off in the gate that certifies it).  Its
 *    samples and exit snapshot are also served from check_spcflags, which every probe reaches
 *    when an interrupt flag is pending (at least the 60 Hz tick); see ppc-cpu.cpp
 *    ns_ui_auth_service.
 *  - PROGRESS-HWM counts distinct r24 at C-DISPATCHED arena entries only (a sample now).
 *  - ns_mrt_arena_resume / ns_mrt_vec_dispatch (6806d7e0): live only after a VM-shadow
 *    publish, which refuses the probe (vm_shadow) and flushes every block.
 *  - the first-DR-68k marker: one-shot, fires at the first arena C dispatch, before any hit
 *    can exist (no arena block is compiled before it).
 * [READY-WORK] blocks= and jARN count C dispatches only; [JIT-ILOOKUP-ARENA] hits= counts the
 * arena bclr hits and bcctr_hits= the arena bcctr hits (stage 3c), so blocks + [JIT-ILOOKUP]
 * hits + [JIT-ILOOKUP-ARENA] hits + bcctr_hits is the pre-C4 count.
 *
 * ---- STAGE 3c (#2927 C4): the taken arm of an arena-source bcctr probes the same table ------
 * WHAT: case 528 (bcctr) compiled from an arena source, for exactly the forms stage 2 probes
 * (branch always BO=1x1xx, condition only BO=0x1xx; CTR-decrementing forms stay on the
 * interpreter bridge), with CTR even: emit_indirect_lookup_arena(..., bcctr = true), the probe
 * above with its own hit and miss words.  A miss, an odd CTR, and the not-taken arm without
 * stage 1 run today's bridge, which executes the whole bcctr in the interpreter (PC = CTR & ~3,
 * LR = pc+4 for LK) and returns to C: the dispatcher sees PC = target and the guest state
 * exactly as before 3c (the probe writes LR and PC only on its hit path).
 * WHY (technical): MEASURED on main 5dcc5a76a (3b landed; throwaway NS_EXITHIST census,
 * lead-20261115-arena-bcctr/s0-census): 11.69M of 89.9M C dispatches to READY are arena->arena
 * taken bcctr through the bridge, all with even CTR, 75 sites, 863 targets (59% into the
 * 0x6806xxxx handlers, the rest into the opcode table): the 68k emulator's dispatch `bctr` and
 * `bgectr cr2` at the end of an opcode fetch.  WHY (plain): the 68k instructions that dispatch
 * through CTR rather than LR still took a full trip through the C dispatcher; same fix.
 * EVERY RULE OF 3b HOLDS UNCHANGED, because the emitted probe is the same code:
 *  - mask (full 64-bit, run time) and flags (every bit but JIT_EXEC_RETURN, bit 11 included)
 *    before the BR; range = the arena; table = g_direct_arena[] with its validity (nulled
 *    entries, chain_code NULL, flushes, the bit-11 alias re-check latch); arena source and
 *    target only (cross-base stays in C);
 *  - compile-time refusals: jit_indirect_lookup_arena_site_ok with bcctr = true, the same nine
 *    reasons counted in their own array (bcctr_refused_*), plus this switch.  Each reason is
 *    about the arena SOURCE, none about LR versus CTR, so none needs a bcctr variant: switch,
 *    no_chain (canonical lane, NS_JIT_NO_CHAIN, retry-tail leaders, runtime chain disable),
 *    icount_verify, dispatch_observer (chain break / VM-activation ledger / 68k dispatcher
 *    observers incl. NS_PROBE_68K and the r24 ring / input-edge trace), site_observer (the
 *    indirect-profile, gap-target and passive-caller observers: !site_clean), vm_shadow (#2982
 *    keeps ns_mrt_vec_dispatch at 6806d7e0, itself a bcctr TARGET, per entry once the shadow
 *    publishes), newclassic, not_heavy, nk_gap;
 *  - r24/x21: ra_flush_all() precedes the condition test when the probe is emitted, so r24 is
 *    in the register file before the BR and before the bridge (the fixture checks both);
 *  - guest-clock latch: the Ticks producer latch keys on r24 at a C-dispatched arena entry.
 *    Whether the producer's 68k instruction can be entered through a bcctr edge does not need
 *    deciding: while the latch is unseen the route bit NS_DOBS_GUEST_TICKS is in the mask word,
 *    so every arena bcctr probe misses (reason mask) exactly as every bclr probe does, and the
 *    entry reaches ns_progress_hwm_record.  The fixture's bcctr clock case drives that edge;
 *  - UI-AUTH: served from check_spcflags (3b), so fewer arena C dispatches change nothing there;
 *  - polling bound: a flag raised while arena code runs is now seen at the next taken arena bclr
 *    OR bcctr probe, the end of the current 68k instruction either way; arena direct chains stay
 *    unpolled as on main.
 * Switch NS_JIT_JUMP_CACHE_ARENA_BCCTR (default on; 0 = rollback of 3c alone, the arena bcctr
 * then emits main's words, fixture word comparison); NS_JIT_JUMP_CACHE_ARENA=0 turns both arena
 * probes off.  WHAT THIS DOES NOT ESTABLISH: anything for odd CTR (never probed), for arena
 * sources with ROM/RAM targets or other sources with arena targets (cross-base), or the CTR
 * forms the interpreter keeps (BO[2] = 0). */
int s_ilk_arena_enabled = -1;
/* Default ON: #2927 C4 stage 3b, proposed default on with its evidence in the PR (fixture and
 * mutants, installed-target ON / ARENA=0 / cache-off boots, SimpleText, make e2e, the 9.2.1
 * heavy-finder and e2e-oldworld lanes).  NS_JIT_JUMP_CACHE_ARENA=0 is the rollback. */
/* The hit words are stored in front of g_direct_arena (#3174, jit_direct_arena_block),
 * and mirrored in jit_direct_arena_chain_block when NS_JIT_JUMP_CACHE_ARENA_FLAT=1 (#3493). */
uint64_t &s_ilk_arena_hits = s_direct_arena_block.hits;
uint64_t s_ilk_arena_sites_bclr = 0;
/* #2927 C4 stage 3c (see "STAGE 3c" below): the arena bcctr probe's sites and hits. */
uint64_t &s_ilk_arena_bcctr_hits = s_direct_arena_block.bcctr_hits;
uint64_t s_ilk_arena_sites_bcctr = 0;
int s_ilk_arena_flat_enabled = -1;
#ifndef JIT_JUMP_CACHE_ARENA_FLAT_DEFAULT
#endif
int s_ilk_arena_bcctr_enabled = -1;
uint64_t s_ilk_arena_refused[JIT_ILK_AREFUSE_COUNT];
uint64_t s_ilk_arena_bcctr_refused[JIT_ILK_AREFUSE_COUNT];   /* stage 3c, same reasons */
/* NS_JIT_JUMP_CACHE_ARENA_BCCTR (1 on, 0 off, unset = JIT_JUMP_CACHE_ARENA_BCCTR_DEFAULT, ON),
 * latched at first use: stage 3c's own switch, so one binary can boot with the arena bclr probe
 * on and the arena bcctr probe off (the A/B that isolates 3c).  It needs NS_JIT_JUMP_CACHE_ARENA
 * on as well: NS_JIT_JUMP_CACHE_ARENA=0 turns both arena probes off, NS_JIT_JUMP_CACHE=0 every
 * probe. */
/* Compile-time decision for an arena-source taken bclr, or (`bcctr`, stage 3c) for the taken
 * arm of an arena-source bcctr form that stage 2 accepts.  `site_observed`: the indirect-profile,
 * gap-target or passive-caller observer is armed on this branch.  Counts each refusal by its
 * first reason (one count per compiled arena site) in the bclr or the bcctr array.  The same
 * refusals bind both branch kinds: each is about the arena SOURCE (its chaining, its observers,
 * its base, the VM shadow), none about which register holds the target.  Says nothing about
 * non-arena sources (jit_indirect_lookup_site_ok) or about the CTR value (tested at run time:
 * odd CTR never reaches the probe). */
/* Which probe a taken bclr at `pc` gets: none, ROM targets (stage 2, non-arena sources) or
 * arena targets (stage 3b, arena sources).  The stage-2 predicate is evaluated first and
 * unchanged for non-arena PCs, so its refusal counters and receipts are as on main. */
/* The same choice for the taken arm of a bcctr form stage 2 accepts (branch always, or
 * condition only).  Stage 3c: an arena source probes arena targets.  A non-arena source keeps
 * stage 2's predicate, evaluated only when no site observer is armed (main's order, so its
 * refused_xlate_ram_src count is unchanged). */
/* What the probe reads: the target range [base, base + span), its table, and its counters. */
static_assert(sizeof(g_direct_arena[0]) == 8, "the inline lookup indexes g_direct_arena with LSL #3");
static_assert((JIT_DIRECT_ARENA_SIZE << 2) == 0x00100000u, "the arena probe span is the 1 MiB table");

/* ---- #2927 C4 stage 4: TAKEN bclr to IR=1 RAM targets under Coherent Memory ---------------
 * Design and evidence: docs/planning/2026-11-19-RAM-TARGET-JUMP-CACHE.md (stage 1 there).
 *
 * WHAT: on the stage-2 probe's range-miss path of a taken bclr (never bcctr) whose source got a
 * stage-2 probe (jit_indirect_lookup_site_ok: not arena, not the DR window, chaining allowed, no
 * dispatcher observer, not NewClassic, no VM shadow), the site calls ONE shared out-of-line stub
 * (emit_ilk_ram_stub, laid at the start of the code cache like the MMIO thunk and re-laid after
 * every full reset).  The stub asks, at run time, the question the C dispatcher asks for an IR=1
 * RAM PC under Coherent Memory (ppc-execute.cpp ns_xlate_jit_fetch_class, then
 * ppc_jit_aarch64_xlate_lookup), and on a full yes returns the target's chain entry; the site then
 * charges the #1951 count and branches there.  Any no returns 0 and the site takes today's exit
 * (miss_range, PC = target, return to C) unchanged.  Switch NS_JIT_JUMP_CACHE_RAM: 1 on, 0 off,
 * unset = JIT_JUMP_CACHE_RAM_DEFAULT; NS_JIT_JUMP_CACHE=0 or NS_JIT_BLOCK_FRONT_CACHE=0 also turn it
 * off.  Off emits no stub and no site words, so blocks are byte-identical to the pre-stage-4 code.
 *
 * WHY (technical): MEASURED (#3110 census, 9.2.2 copy-only install, n=1): 575.6M of 757.8M C
 * dispatches were stage-2 range misses and 500.2M of them targeted plain RAM, mostly returns into
 * RAM callers (ROM SynchronizeIO's blr alone 201.6M).  A PC-keyed probe cannot serve them: RAM
 * blocks are keyed by (frame page, mode), so another frame's code could run after a remap.  This
 * probe is keyed exactly as the dispatcher keys.  WHY (plain): when the Mac returns into RAM code
 * that is already translated and still mapped where it was, jump straight there instead of
 * asking C.
 *
 * THE CONTRACT: a hit must enter the block the dispatcher would have chosen, at the same PC, with
 * the same pending work.  The stub checks, in this order, failing closed with a counted reason:
 *  not_ram     target >= 0x50000000.  The dispatcher's RAM side is `pc < 0x50000000` (ram_pc in
 *              ns_xlate_jit_fetch_class); ROM and arena keep their own probes.
 *  mask        the observer mask word is non-zero (64-bit, read now): any armed dispatcher observer,
 *              armed even after this site was compiled, still sees every RAM dispatch.
 *  flags/flush spcflags has any bit but JIT_EXEC_RETURN (flush = bit 11, SPCFLAG_JIT_FLUSH_REQUEST).
 *              Every deferred flush latch (VM shadow, S1a, XLATE arm, XLATE alias re-check, MMIO
 *              mirror, NK split, vec gate, FL) is requested through ns_jit_flush_latch_request,
 *              which keeps bit 11 up until the dispatcher has consumed it (ns_jit_flush_latch.h),
 *              so the memo's pending side effects in ns_xlate_jit_fetch_class (MMIO TLB clear,
 *              flush) always run before a hit can skip them.
 *  xlate       ns_xlate_requested == 0 or ns_xlate_armed == 0: the dispatcher would not compute a
 *              fetch class (Routed memory is PC-keyed and out of scope here).
 *  gap         target inside either NanoKernel fetch gap (ns_nks_fetch_lo/span, ns_nks2_lo/
 *              fetch_span, read now).  STRICTER than C, which refuses only when
 *              ns_nk_split_fetch_refuse also says so: a gap target always goes to C.
 *  ir          MSR[IR] == 0.  IR=0 RAM fetch has its own key rule and S1's low-memory divert
 *              (ns_s1_fetch_phys_low diverts only IR=0 low PCs).  Since #3218 an IR=0 target goes
 *              to the IR=0 arm (block comment "#3218 RAM jump cache stage 2" and the arm's own
 *              comment in emit_ilk_ram_stub) when that arm is laid; miss_ir counts only the IR=0
 *              targets refused because it is not (switch off, v02.27).
 *  memo_tag    fetch-class memo slot (ppc-execute.cpp s_xl_fc, slot ((t>>12)^(t>>23))&2047; the
 *              16-byte entry, its slot formula and its packed epoch/class word are defined once in
 *              ns_xlate_fetch_memo.h, which the C writer packs through and this emitter takes its
 *              immediates from; jit_ilk_ram_memo_layout_ok round-trips writer-packed samples
 *              through the emitted decode at lay time, fail closed) does not hold tag = page |
 *              PR<<1 | 1: not the dispatcher's answer for this page at this privilege level.
 *  memo_epoch  its 48-bit epoch differs from g_guest_tlb_fetch_epoch: some TLB, aperture, BAT or
 *              SDR1 change since the answer was recorded (every such change bumps the epoch,
 *              guest_tlb.h), so the answer may be stale.  The memo is only READ here; a miss lets
 *              the dispatcher refresh it.
 *  memo_class  the answer is not class 2 (JIT with a key): class 1 = decode cache only (fault,
 *              unserved frame), class 0 = PC-keyed.  Class 2 yields key = frame page | mode.
 *  front_*     the block-front slot jit_bc_front[((t>>2)^(t>>16)) & 16383] is empty (front_empty),
 *              holds another PC (front_pc) or a block compiled under another key (front_key):
 *              the slot is a validated hint, so these are fall-backs, never a wrong block.
 *  incomplete/code/chain  entry->complete == 0, entry->code == NULL (icbi or range kill nulls
 *              it in place) or entry->chain_code == NULL: exactly xlate_lookup's hit condition
 *              (e->xl_key == key && e->complete && e->code) plus a live chain entry.
 * A full flush (capacity, pool, metadata rollover, XLATE arming) memsets jit_bc_front before any
 * pool slot is reused (jit_bc_flush), and a refreshed slot carries its new pc and xl_key, both
 * re-checked here.  Self-modifying code reaches the stub only through the same invalidation.
 *
 * WHAT A HIT SKIPS that a C dispatch does (the fast-edge statement list pinned by
 * tools/test_dispatch_observe_mask_source.py FAST_EDGE_INLINE_CALLS; that test also pins that
 * this comment names every item), and why each is acceptable for an IR=1 RAM target:
 *  - NS_PPC_LE_DIVERT: only BE blocks reach the native branch stub. A bclr cannot
 *    change MSR[LE], and an MSR change returns to the dispatcher before chaining.
 *  - ns_m18_vm_shadow_consume_jit_flush, ns_s1_fetch_phys_low (and the S1 cache flush flag): a
 *    pending flush keeps bit 11 up (flags test above); S1 diverts only IR=0 low PCs (IR=1 required).
 *  - ns_xlate_jit_fetch_class: read, not run.  Its side effects (MMIO TLB clear, deferred arm or
 *    alias flush, ns_xlate_try_arm while unarmed) are pending-latch or unarmed cases, both refused
 *    above; the memo refresh is left to the next C dispatch (a miss here).
 *  - ppc_jit_aarch64_xlate_lookup, ppc_jit_aarch64_xlate_prepare, ppc_jit_aarch64_lookup_fast,
 *    ppc_jit_aarch64_compile, ppc_jit_aarch64_xlate_done: on a hit xlate_lookup would return this
 *    entry (front path of jit_bc_lookup, same key, complete, code), so no lookup_fast or compile
 *    follows, and prepare/done change nothing for an equal key (the P1 equivalence argued at
 *    ppc_jit_aarch64_xlate_lookup).
 *  - ns_dispatch_observe_load, ns_dispatch_observe_cold, dobs_site2, ns_m18_ijit_owner_armed,
 *    force_exact, ns_fl_fetch_note, ns_q7_pc_note: behind the mask word or a test hook (mask
 *    test above).  (ns_test_native_ab_fast_route, a research-route fixture hook, was retired
 *    with that route by #2210.)
 *  - guest_instruction_jit_live_route_enabled: the one-way instruction-route latch; the same
 *    exposure as the stage-2 probe and every direct chain (refused at latch under
 *    NS_GUEST_INSTRUCTION_A64=1, and a VM-shadow publish refuses every probe and flushes).
 *  - ns_m18_instruction_arena_pc, ns_mrt_arena_resume, ns_mrt_vec_dispatch, ns_dr_r24_live,
 *    ns_dr68k_first_check: arena PCs only; never true for a RAM target.
 *  - ns_vm_selector_census_observe: acts only on arena PCs with the DR hook armed.
 *  - ns_progress_hwm_record: records arena entries only; its Ticks latch can fire on any entry, but
 *    while it is unseen NS_DOBS_GUEST_TICKS holds the mask word non-zero, so every stub misses.
 *  - ns_nk_copy_entry_audit: two ROM PCs only.
 *  - ppc_jit_invoke / fn: the block, which a hit enters at chain_code (prologue already run by the source).
 *  - ppc_jit_aarch64_ilk_verify_note: the #3218 shadow-verify grader (ns_ilk_verify.h); it acts
 *    only on a prediction the stub left pending, and in verify mode the stub takes no hit.
 *  - the per-dispatch counters after the block (jit_block_count, [READY-WORK]/[HB] blocks=, region
 *    counters, the 4096-C-dispatch cadence): hits are counted in [JIT-ILOOKUP-RAM] hits= instead;
 *    the cadence consumers are diagnostics or receipts (ppc-cpu.cpp ns_dispatch_clock_report).
 * WHAT AN IR=0 HIT SKIPS (#3218, the IR=0 arm; the list above, item by item, for an IR=0 RAM
 * target, which on the measured arm is NanoKernel code at 0x00fxxxxx):
 *  - ns_m18_vm_shadow_consume_jit_flush and the S1 cache-flush flag: bit 11 (shared flags test).
 *  - NS_PPC_LE_DIVERT: the same BE-only branch invariant applies with IR clear.
 *  - ns_s1_fetch_phys_low: replaced by the arm's LOW_END refusal (stricter: armed or not).
 *  - the ns_vector_route rejoin (retired with the research route, #2210; ns_vector_custody_latched
 *    retired in #3380): the lay-time v02.27 refusal is kept.
 *  - ns_xlate_jit_fetch_class: its IR=0 branch is a range test and a key, both made by the arm;
 *    its side effects are the MMIO clear and the level-1 flush (bit 11) and, never at IR=0, the
 *    alias re-check (level 2 waits for an IR=1 dispatch and holds bit 11 meanwhile, so every IR=0
 *    stub call misses on flush until then: the safe direction).  It also counts fetch_admit_ir0,
 *    which now undercounts by hits_ir0=.
 *  - ppc_jit_aarch64_xlate_lookup, ppc_jit_aarch64_xlate_prepare, ppc_jit_aarch64_lookup_fast,
 *    ppc_jit_aarch64_compile, ppc_jit_aarch64_xlate_done: as above (a hit is the entry
 *    xlate_lookup would return for key page | 0, so prepare and done change nothing).
 *  - ppc_jit_invoke / fn: the block, entered at chain_code as for an IR=1 hit.
 *  - ppc_jit_aarch64_ilk_verify_note: verify mode only, where the arm predicts and takes no hit.
 *  - ns_dispatch_observe_load, ns_dispatch_observe_cold, dobs_site2, ns_m18_ijit_owner_armed,
 *    force_exact, ns_fl_fetch_note, ns_q7_pc_note: the shared mask test.
 *  - guest_instruction_jit_live_route_enabled: the stage-1 exposure, unchanged.
 *  - ns_m18_instruction_arena_pc, ns_mrt_arena_resume, ns_mrt_vec_dispatch, ns_dr_r24_live,
 *    ns_dr68k_first_check, ns_vm_selector_census_observe, ns_progress_hwm_record (arena entries;
 *    its Ticks latch is held off by the mask): arena PCs only, and an IR=0 RAM target is not one.
 *  - ns_nk_copy_entry_audit: two ROM PCs only, never an IR=0 RAM target; the NK copy-access
 *    custody force (GATE 1, not on the fast edge) is refused for the whole stub, as in stage 1.
 *  - the after-block counters: rgn_jit_blocks[RGN_RAM] ([READY-WORK]/[HB] jRAM=; rgn_classify puts
 *    the NanoKernel's 0x00fxxxxx code in RAM, jNK= is the ROM) no longer counts the blocks entered
 *    by an IR=0 hit; they are in hits_ir0= instead.
 * WHAT THIS DOES NOT ESTABLISH: anything for bcctr sites, arena sources, the NK
 * window (refused), Routed memory, guest VM on (no site after the VM-shadow publish), or a
 * target whose memo entry or front slot is cold (it misses until a C dispatch refreshes them);
 * nor speed.  The direct chains' own exposure (no bit-11 test) is unchanged.
 *
 * COST: per site, BL stub (MOVZ/MOVK + BLR when the stub is out of BL range), CBZ x3, the #1951
 * charge (nothing unless NS_ICOUNT_EXACT is armed) and BR x3.  x30 is free inside block bodies
 * (the epilogue reloads it; emit_inline_interp_call and the MMIO thunk BL clobber it too), so the
 * stub returns with RET and the return predictor stays balanced on both hit and miss.
 * Stub ABI: in w2 = target (low two bits clear), x20 = RSTATE, x30 = return; clobbers x0, x1,
 * x3, x16, x17, NZCV; out x3 = chain entry on a hit (PC already stored), 0 on a miss (w2 intact). */
#if !defined(PPC_JIT_STANDALONE_HARNESS)
/* Default ON with =0 as the rollback.  If the evidence says ship OFF, change this 1 to 0. */
#define JIT_JUMP_CACHE_RAM_DEFAULT 1
int s_ilk_ram_enabled = -1;
/* The stage-1 reasons, printed in their original place on the receipt line. */
#define JIT_ILK_RAM_MISS_STAGE1_COUNT JIT_ILK_RAM_MISS_IR0_LOW
static const char *const s_ilk_ram_miss_name[JIT_ILK_RAM_MISS_COUNT] = {
	"not_ram", "mask", "flags", "flush", "xlate", "gap", "ir", "memo_tag", "memo_epoch", "memo_class",
	"front_empty", "front_pc", "front_key", "incomplete", "code", "chain",
	"ir0_low", "ir0_range", "ir0_front_empty", "ir0_front_pc", "ir0_front_key",
	"ir0_incomplete", "ir0_code", "ir0_chain" };
/* Compile-time refusals of a stage-2 bclr site (one count per site, first reason): switch off,
 * NS_M18_NK_COPY_ACCESS custody requested (see jit_ilk_ram_nk_copy_refused), XLATE not armed when
 * the source was compiled (arming flushes every block, so such a site could never hit),
 * block-front cache off (its table stays empty), no stub this cache generation. */
static const char *const s_ilk_ram_refuse_name[JIT_ILK_RAM_REFUSE_COUNT] = {
	"switch", "nk_copy_access", "unarmed", "front_off", "no_stub" };
/* The hit words are stored in front of s_jit_bc_front_flat_block.slot (#3174 / #36 Item 10.1). */
uint64_t &s_ilk_ram_hits = s_jit_bc_front_flat_block.ram_hits;
uint64_t s_ilk_ram_sites = 0;
uint64_t &s_ilk_ram_hits_ir0 = s_jit_bc_front_flat_block.ram_hits_ir0;   /* #3218: IR=0 arm hits (not in hits=) */
/* #36 Item 10.1: flat 16B RAM front cache + ADRP globals + RAM-first probe (default ON; =0 rolls back). */
int s_ilk_ram_flat_enabled = -1;
uint64_t s_ilk_ram_miss[JIT_ILK_RAM_MISS_COUNT];
uint64_t s_ilk_ram_refused[JIT_ILK_RAM_REFUSE_COUNT];
/* Taken even-CTR bcctr to RAM targets through the same validated RAM stub
 * (NS_JIT_JUMP_CACHE_RAM_BCCTR, default ON; =0 is the rollback). */
#define JIT_JUMP_CACHE_RAM_BCCTR_DEFAULT 1
int s_ilk_ram_bcctr_enabled = -1;
uint64_t s_ilk_ram_sites_bcctr = 0;
uint64_t s_ilk_ram_bcctr_refused[JIT_ILK_RAM_REFUSE_COUNT];
uint32_t *s_ilk_ram_stub = NULL;          /* NULL = no stub in this cache generation */
uint64_t s_ilk_ram_stub_words = 0;
static bool s_ilk_ram_stub_selfcheck_failed = false;
/* #3218: did THIS generation's stub get the IR=0 arm, and if not, why (index into
 * s_ilk_ram_ir0_refuse_name; 0 = laid).  Host words on the straight-line hit paths (stub start
 * through the hit RET, no branch taken), recorded at lay time for the fixture and the PR. */
bool s_ilk_ram_ir0_laid = false;
int s_ilk_ram_ir0_why = 0;
static const char *const s_ilk_ram_ir0_refuse_name[] = { "none", "switch", "v0227", "no_stub" };
uint32_t s_ilk_ram_hit_words[2] = { 0, 0 };   /* [0] IR=1 hit, [1] IR=0 hit */
/* Each emitted check, for the fixture's mutation controls (indirect-lookup-fixture.inc,
 * NS_TEST_JIT_ILK_RAM_MUTANT): s_ilk_ram_test_drop names ONE check the next stub layout replaces
 * with a NOP, so the fixture can show that check's negative control turns red without it.
 * Written only by that fixture (which restores -1); production never sets it, and it is read
 * once per stub layout, not per probe. */
/* Further fixture-only mutants (same knob, values past the checks): the stub decodes the memo
 * word with its class field one bit off, so writer and stub disagree.  MEMO_DECODE keeps the lay-time
 * round-trip check, which must refuse to lay the stub; MEMO_DECODE_UNCHECKED also skips that check,
 * so the fixture's real-writer case must catch the disagreement in generated code.  NK_COPY drops
 * the lay-time and site-time NS_M18_NK_COPY_ACCESS refusal (jit_ilk_ram_nk_copy_refused), so the
 * fixture's nk-copy-access case must turn red. */
int s_ilk_ram_test_drop = -1;
bool jit_ilk_ram_flat_mut_admit_incomplete(uint32_t xl_key)
{
	if (__builtin_expect(s_ilk_ram_test_drop < 0, 1))
		return false;
	const bool is_ir0 = (xl_key & 3u) == 0u;
	return is_ir0 ? (s_ilk_ram_test_drop == JIT_ILK_RAM_CHK_IR0_INCOMPLETE)
	              : (s_ilk_ram_test_drop == JIT_ILK_RAM_CHK_INCOMPLETE);
}
bool jit_ilk_ram_flat_mut_drop_forget(uint32_t xl_key)
{
	if (__builtin_expect(s_ilk_ram_test_drop < 0, 1))
		return false;
	const bool is_ir0 = (xl_key & 3u) == 0u;
	return is_ir0 ? (s_ilk_ram_test_drop == JIT_ILK_RAM_CHK_IR0_FRONT_EMPTY)
	              : (s_ilk_ram_test_drop == JIT_ILK_RAM_CHK_FRONT_EMPTY);
}
bool jit_ilk_ram_flat_mut_drop_inval_range(uint32_t xl_key)
{
	if (__builtin_expect(s_ilk_ram_test_drop < 0, 1))
		return false;
	const bool is_ir0 = (xl_key & 3u) == 0u;
	return is_ir0 ? (s_ilk_ram_test_drop == JIT_ILK_RAM_CHK_IR0_CODE)
	              : (s_ilk_ram_test_drop == JIT_ILK_RAM_CHK_CODE);
}
/* NS_M18_NK_COPY_ACCESS (#1170 copy-access fault chain, default off).  WHY (technical): while one
 * of its custody frames is open the C dispatcher forces the interpreter
 * (ppc-cpu.cpp: jit_enabled = jit_runtime_enabled() && !ns_nk_copy_access_active(...)), and that
 * force has no dispatch-observer mask bit, so the stub, which tests the mask word but not custody,
 * would enter a cached block the dispatcher would have refused.  Rather than teach the stub
 * custody, the feature refuses to exist in such a process: no stub is laid, so no site is emitted,
 * and every taken bclr takes today's exit to C (refused_nk_copy_access=, policy line ram_tgt=0).
 * WHY THE ORDERING IS SOUND: ns_nk_copy_access_active() is false unless NsNkCopyAccessRequested(),
 * a function-static latch of the environment variable and the gate's only arming input (nothing
 * in this process setenv()s it; no pref, profile or preset maps to it).  The value read here is
 * THAT latch (ppc-execute.cpp ns_nk_copy_access_requested_latched), not a second getenv, so
 * reading it first at JIT init (before the dispatcher's first use) fixes the one value both sides
 * see: the dispatcher cannot later arm custody that this check did not see.  Plain terms: if the
 * copy-access chain is switched on at all, the RAM jump cache is off for the whole run.  Resolved
 * once (the fixture may preset s_ilk_ram_nk_copy to drive the refusal without the env).  What this
 * does NOT cover: any other dispatcher force that lacks a mask bit; a new one needs the same treatment. */
#ifdef SHEEPSHAVER
#else
#endif
int s_ilk_ram_nk_copy = -1;   /* -1 unresolved, 0 off, 1 custody requested */
/* NS_JIT_JUMP_CACHE_RAM (1 on, 0 off, unset = JIT_JUMP_CACHE_RAM_DEFAULT), latched at first use
 * (the first code-cache layout, at JIT init).  Prints the policy line with the effective value:
 * effective = switch && NS_JIT_JUMP_CACHE && NS_JIT_BLOCK_FRONT_CACHE && !NS_M18_NK_COPY_ACCESS,
 * plus refused=<first reason> when the switch is on but the feature is not. */
static inline bool jit_indirect_lookup_ram_tgt_enabled(void)
{
	if (__builtin_expect(s_ilk_ram_enabled < 0, 0)) {
		const char *e = getenv("NS_JIT_JUMP_CACHE_RAM");
		s_ilk_ram_enabled = JIT_JUMP_CACHE_RAM_DEFAULT;
		if (e && strcmp(e, "1") == 0)
			s_ilk_ram_enabled = 1;
		else if (e && strcmp(e, "0") == 0)
			s_ilk_ram_enabled = 0;
		else if (e && strcmp(e, "verify") == 0)
			s_ilk_ram_enabled = 2;   /* #3218 shadow verify: predict, never jump (ns_ilk_verify.h) */
		else if (e && *e)
			fprintf(stderr, "[JIT-ILOOKUP-RAM] ignoring NS_JIT_JUMP_CACHE_RAM='%s' (expected 0, 1 or verify; "
			        "default %d)\n", e, JIT_JUMP_CACHE_RAM_DEFAULT);
		const bool nk_copy = jit_ilk_ram_nk_copy_refused();
		const int effective = s_ilk_ram_enabled >= 1 && jit_indirect_lookup_enabled() && jit_bc_front_enabled &&
		                      !nk_copy;
		const char *why = s_ilk_ram_enabled < 1 ? "" : !jit_indirect_lookup_enabled() ? " refused=jump_cache_off"
		                : !jit_bc_front_enabled ? " refused=front_off" : nk_copy ? " refused=nk_copy_access" : "";
		fprintf(stderr, "[JIT-ILOOKUP-RAM] ram_tgt=%d%s%s (NS_JIT_JUMP_CACHE_RAM=%d default %d, #2927 C4 stage 4: "
		        "taken bclr to IR=1 RAM targets keyed by the XLATE fetch-class memo; 1 = on, 0 = off; "
		        "NS_JIT_JUMP_CACHE=0, NS_JIT_BLOCK_FRONT_CACHE=0 or NS_M18_NK_COPY_ACCESS=1 also turn it off)\n",
		        effective, why, (effective && s_ilk_ram_enabled == 2) ? " mode=verify" : "", s_ilk_ram_enabled,
		        JIT_JUMP_CACHE_RAM_DEFAULT);
	}
	return s_ilk_ram_enabled >= 1;
}
static inline bool jit_indirect_lookup_ram_bcctr_enabled(void)
{
	if (__builtin_expect(s_ilk_ram_bcctr_enabled < 0, 0)) {
		const char *e = getenv("NS_JIT_JUMP_CACHE_RAM_BCCTR");
		s_ilk_ram_bcctr_enabled = JIT_JUMP_CACHE_RAM_BCCTR_DEFAULT;
		if (e && strcmp(e, "1") == 0)
			s_ilk_ram_bcctr_enabled = 1;
		else if (e && strcmp(e, "0") == 0)
			s_ilk_ram_bcctr_enabled = 0;
		else if (e && *e)
			fprintf(stderr, "[JIT-ILOOKUP-RAM] ignoring NS_JIT_JUMP_CACHE_RAM_BCCTR='%s' (expected 0 or 1; "
			        "default %d)\n", e, JIT_JUMP_CACHE_RAM_BCCTR_DEFAULT);
		const bool ram_on = jit_indirect_lookup_ram_tgt_enabled();
		const bool nk_copy = jit_ilk_ram_nk_copy_refused();
		const int effective = s_ilk_ram_bcctr_enabled == 1 && ram_on && jit_indirect_lookup_enabled() &&
		                      jit_bc_front_enabled && !nk_copy;
		const char *why = s_ilk_ram_bcctr_enabled != 1 ? ""
		                : !ram_on ? " refused=ram_off"
		                : !jit_indirect_lookup_enabled() ? " refused=jump_cache_off"
		                : !jit_bc_front_enabled ? " refused=front_off"
		                : nk_copy ? " refused=nk_copy_access" : "";
		fprintf(stderr, "[JIT-ILOOKUP-RAM] ram_bcctr=%d%s (NS_JIT_JUMP_CACHE_RAM_BCCTR=%d default %d: "
		        "taken even-CTR bcctr to RAM targets through the validated RAM stub; 1 = on, 0 = off; "
		        "needs ram_tgt=1)\n",
		        effective, why, s_ilk_ram_bcctr_enabled, JIT_JUMP_CACHE_RAM_BCCTR_DEFAULT);
	}
	return s_ilk_ram_bcctr_enabled == 1;
}
/* ---- #3218 RAM jump cache stage 2: the IR=0 arm (NS_JIT_JUMP_CACHE_RAM_IR0) --------------------
 * Design and evidence: docs/planning/2026-11-20-RAM-JUMP-CACHE-STAGE-2.md.  The switch is latched at
 * the first stub layout (JIT init): 1 on, 0 off, unset = JIT_JUMP_CACHE_RAM_IR0_DEFAULT.  It has
 * effect only while the stage-1 stub is laid (NS_JIT_JUMP_CACHE_RAM=0, NS_JIT_JUMP_CACHE=0,
 * NS_JIT_BLOCK_FRONT_CACHE=0 or NS_M18_NK_COPY_ACCESS=1 remove both arms).  Off lays the stage-1
 * stub exactly: the IR test branches to miss_ir, and miss_ir keeps its meaning (an IR=0 target the
 * stub refused because the arm is not laid). */
/* Default ON with =0 as the rollback.  If the evidence says ship OFF, change this 1 to 0. */
#define JIT_JUMP_CACHE_RAM_IR0_DEFAULT 1
int s_ilk_ram_ir0_enabled = -1;   /* -1 unresolved, 0 off, 1 on, 2 verify */
/* ---- #3218 review: shadow verify mode (NS_JIT_JUMP_CACHE_RAM[_IR0]=verify; ns_ilk_verify.h) ----
 * The stub records the hit it would take and exits to C; the dispatcher grades it here.  Classes:
 * agree (C is about to enter the same block), unmatched (C's next decision is for another PC: an
 * interrupt or exception was delivered at the exit, so nothing is graded), and the disagreements:
 * interp (C runs the PC without a JIT block: decode cache, class 1, forced-exact route, or no
 * block), s1 / vector / nkcopy (C diverted by that rule), other_route (the guest-instruction JIT
 * route), compiled (C's lookup missed and it will compile), different (C found another block).
 * Any disagreement means a hit would have entered a block C would not have run, which is a
 * contract failure the run must report.  The first 8 disagreements and the first 4 unmatched
 * print in full.  Plain terms: count how often the shortcut's guess matches the slow path. */
extern "C" { struct ns_ilk_verify_slot ns_ilk_verify = {}; }
static const char *const s_ilkv_name[ILKV_COUNT] = { "agree", "unmatched", "interp", "s1", "vector", "nkcopy",
                                                      "other_route", "compiled", "different" };
uint64_t s_ilkv_pred[2], s_ilkv_cls[2][ILKV_COUNT];   /* [0] IR=1 arm, [1] IR=0 arm */
static unsigned s_ilkv_printed_dis = 0, s_ilkv_printed_unm = 0;
extern "C" void ppc_jit_aarch64_ilk_verify_note(uint32_t pc, int how, const void *fn, int xl_class, uint32_t xl_key,
                                               int exact, uint32_t msr)
{
	const ns_ilk_verify_slot p = ns_ilk_verify;
	if (p.arm == 0)
		return;
	ns_ilk_verify.arm = 0;
	const int a = p.arm == 2 ? 1 : 0;
	int cls;
	if (pc != p.pc)
		cls = ILKV_UNMATCHED;
	else if (how == NS_ILKV_S1)
		cls = ILKV_S1;
	else if (how == NS_ILKV_VECTOR)
		cls = ILKV_VECTOR;
	else if (how == NS_ILKV_NKCOPY)
		cls = ILKV_NKCOPY;
	else if (how == NS_ILKV_OTHER_ROUTE)
		cls = ILKV_OTHER_ROUTE;
	else if (how != NS_ILKV_DISPATCH || exact || xl_class == 1)
		cls = ILKV_INTERP;
	else if (!fn)
		cls = ILKV_COMPILED;   /* the lookup missed: C compiles next (or interprets if that fails) */
	else
		cls = (uint64_t)(uintptr_t)fn == p.code ? ILKV_AGREE : ILKV_DIFFERENT;
	++s_ilkv_cls[a][cls];
	const bool dis = cls != ILKV_AGREE && cls != ILKV_UNMATCHED;
	if ((dis && s_ilkv_printed_dis < 8) || (cls == ILKV_UNMATCHED && s_ilkv_printed_unm < 4)) {
		++(dis ? s_ilkv_printed_dis : s_ilkv_printed_unm);
		fprintf(stderr, "[JIT-ILOOKUP-RAM-VERIFY] %s arm=%s class=%s pred_pc=%08x c_pc=%08x pred_key=%08x "
		        "c_xl_class=%d c_xl_key=%08x key_differs=%d pred_code=%p c_fn=%p code_differs=%d pred_chain=%p "
		        "pred_msr=%08x c_msr=%08x how=%d exact=%d\n", dis ? "DISAGREE" : "UNMATCHED", a ? "ir0" : "ir1",
		        s_ilkv_name[cls], p.pc, pc, p.key, xl_class, xl_key, (xl_class == 2 && xl_key != p.key) ? 1 : 0,
		        (void *)(uintptr_t)p.code, fn, (fn && (uint64_t)(uintptr_t)fn != p.code) ? 1 : 0,
		        (void *)(uintptr_t)p.chain, p.msr, msr, how, exact);
	}
}
/* Printed by jit_ilk_ram_report beside [JIT-ILOOKUP-RAM] whenever an arm ran in verify mode.
 * Reconciliation: predictions = sum of the classes + pending (one prediction not yet graded). */
static void jit_ilkv_report(const char *when)
{
	for (int a = 0; a < 2; ++a) {
		const bool on = a ? s_ilk_ram_ir0_enabled == 2 : s_ilk_ram_enabled == 2;
		if (!on && !s_ilkv_pred[a])
			continue;
		uint64_t dis = 0;
		for (int c = ILKV_INTERP; c < ILKV_COUNT; ++c)
			dis += s_ilkv_cls[a][c];
		char buf[512];
		int n = snprintf(buf, sizeof buf, "[JIT-ILOOKUP-RAM-VERIFY] phase=%s arm=%s predictions=%llu agree=%llu "
		                 "unmatched=%llu disagree=%llu", when, a ? "ir0" : "ir1", (unsigned long long)s_ilkv_pred[a],
		                 (unsigned long long)s_ilkv_cls[a][ILKV_AGREE], (unsigned long long)s_ilkv_cls[a][ILKV_UNMATCHED],
		                 (unsigned long long)dis);
		for (int c = ILKV_INTERP; c < ILKV_COUNT && n > 0 && (size_t)n < sizeof buf; ++c)
			n += snprintf(buf + n, sizeof buf - n, " %s=%llu", s_ilkv_name[c], (unsigned long long)s_ilkv_cls[a][c]);
		fprintf(stderr, "%s pending=%d\n", buf, (int)(ns_ilk_verify.arm == (uint32_t)(a ? 2 : 1)));
	}
}
/* #3218 lay-time v02.27 refusal for the IR=0 arm.  WHY (technical): #2210 retired the research
 * vector route and #3380 retired its always-zero ns_vector_custody_latched word from the stub,
 * but this lay-time refusal is KEPT: removing it would lay the IR=0 arm on v02.27 boots, a
 * behaviour change on that (advanced, unmeasured) path.  At every stub layout, no IR=0 arm is
 * laid while the ROM is COMMITTED as v02.27 or a v02.27 opcode-test scope is open.  Plain terms:
 * on a v02.27 boot the IR=0 shortcut is not laid.  The fixture may preset s_ilk_ram_ir0_rom_preset
 * (1 = treat as v02.27) instead of committing a ROM.  What this does NOT establish: any
 * measurement on v02.27 (none was made). */
#ifdef SHEEPSHAVER
extern bool RomCompatIsV0227(void);                          /* rom_patches.cpp */
#else
static inline bool RomCompatIsV0227(void) { return false; }
#endif
int s_ilk_ram_ir0_rom_preset = -1;   /* fixture only: -1 read the ROM, 0 not v02.27, 1 v02.27 */
static inline bool jit_ilk_ram_ir0_v0227(void)
{
	if (s_ilk_ram_test_drop == JIT_ILK_RAM_MUT_IR0_V0227)
		return false;   /* fixture mutation control only: the refusal removed */
	if (s_ilk_ram_ir0_rom_preset >= 0)
		return s_ilk_ram_ir0_rom_preset == 1;
	return RomCompatIsV0227() || ns_opcode_test_v0227_data_mmu_scope_active();
}
static inline bool jit_indirect_lookup_ram_ir0_enabled(void)
{
	if (__builtin_expect(s_ilk_ram_ir0_enabled < 0, 0)) {
		const char *e = getenv("NS_JIT_JUMP_CACHE_RAM_IR0");
		s_ilk_ram_ir0_enabled = JIT_JUMP_CACHE_RAM_IR0_DEFAULT;
		if (e && strcmp(e, "1") == 0)
			s_ilk_ram_ir0_enabled = 1;
		else if (e && strcmp(e, "0") == 0)
			s_ilk_ram_ir0_enabled = 0;
		else if (e && strcmp(e, "verify") == 0)
			s_ilk_ram_ir0_enabled = 2;   /* #3218 shadow verify: predict, never jump (ns_ilk_verify.h) */
		else if (e && *e)
			fprintf(stderr, "[JIT-ILOOKUP-RAM] ignoring NS_JIT_JUMP_CACHE_RAM_IR0='%s' (expected 0, 1 or verify; "
			        "default %d)\n", e, JIT_JUMP_CACHE_RAM_IR0_DEFAULT);
	}
	return s_ilk_ram_ir0_enabled >= 1;
}
/* The IR=0 policy line, once, at the first layout that decides it: ram_ir0= is the effective state
 * (switch on, stage-1 stub laid, not v02.27), refused= the first reason when the switch is on but
 * the arm is not laid. */
static bool s_ilk_ram_ir0_policy_printed = false;
static void jit_ilk_ram_ir0_policy(bool laid, int why)
{
	if (s_ilk_ram_ir0_policy_printed)
		return;
	s_ilk_ram_ir0_policy_printed = true;
	fprintf(stderr, "[JIT-ILOOKUP-RAM] ram_ir0=%d%s%s%s (NS_JIT_JUMP_CACHE_RAM_IR0=%d default %d, #3218 stage 2: "
	        "taken bclr to IR=0 RAM targets keyed by page, the dispatcher's IR=0 rule; 1 = on, 0 = off; "
	        "needs ram_tgt=1, refused on v02.27)\n", laid ? 1 : 0,
	        (!laid && why > 1) ? " refused=" : "", (!laid && why > 1) ? s_ilk_ram_ir0_refuse_name[why] : "",
	        (laid && s_ilk_ram_ir0_enabled == 2) ? " mode=verify" : "",
	        s_ilk_ram_ir0_enabled, JIT_JUMP_CACHE_RAM_IR0_DEFAULT);
}
/* The memo as the stub decodes it.  Every field position comes from ns_xlate_fetch_memo.h, the
 * header the C writer (ppc-execute.cpp ns_xlate_jit_fetch_class -> ns_xl_fc_record) packs through,
 * and emit_ilk_ram_stub builds its immediates from THIS struct, so the lay-time check below tests
 * the very values the emitted instructions carry.  WHY (plain): the stub reads a note the C
 * dispatcher wrote; if they disagreed on its format the stub would read garbage, so it checks the
 * format before it is laid and is not laid at all if the check fails (every site then refused
 * no_stub, today's exit).  What it does NOT check: the AND #0xfffff000 / ORR #1 logical immediates,
 * which are pinned by the static_asserts at the emitter instead. */
JitIlkRamMemoDecode jit_ilk_ram_memo_decode(void)
{
	const JitIlkRamMemoDecode d = { NS_XL_FC_SLOT_SHIFT_LO, NS_XL_FC_SLOT_SHIFT_HI, NS_XL_FC_SLOTS,
	                                NS_XL_FC_TAG_PR_MSR_BIT, NS_XL_FC_TAG_PR_BIT, NS_XL_FC_EPOCH_BITS,
	                                NS_XL_FC_CLS_SHIFT, NS_XL_FC_CLS_BITS };
	return d;
}
static inline uint32_t jit_ilk_ram_memo_slot(const JitIlkRamMemoDecode &d, uint32_t t)
{
	return ((t >> d.slot_lo) ^ (t >> d.slot_hi)) & (d.slots - 1u);
}
/* The emitted memo checks (memo_tag, memo_epoch, memo_class, then the key load), instruction for
 * instruction: true = all three pass, *key = the loaded key.  The epoch is compared against the
 * full 64-bit value, as the stub's CMP x3, x17 does. */
static bool jit_ilk_ram_memo_model(const JitIlkRamMemoDecode &d, const ns_xl_fc_entry &e, uint32_t t,
                                   uint32_t msr, uint64_t epoch, uint32_t *key)
{
	const uint32_t tag = (t & 0xfffff000u) | (((msr >> d.pr_msr_bit) & 1u) << d.pr_tag_bit) | 1u;
	if (e.tag != tag)
		return false;
	if ((e.epoch_cls_ctr & ((UINT64_C(1) << d.epoch_bits) - 1u)) != epoch)
		return false;
	if ((uint32_t)((e.epoch_cls_ctr >> d.cls_shift) & ((UINT64_C(1) << d.cls_bits) - 1u)) != NS_XL_FC_CLS_JIT_KEY)
		return false;
	*key = e.key;
	return true;
}
/* Lay-time check, fail closed.  (1) The slot: the decode's formula against the authoritative
 * ns_xlate_jit_fetch_memo_entry on sample PCs.  (2) The packed word: entries packed by the real
 * writer helper ns_xl_fc_record (both privilege levels, every class and counter index, epochs with
 * the high 16 bits set) must decode to "hit, this key" exactly when the writer recorded class 2, and
 * must miss for the other privilege level, the next epoch and an epoch past the 48 bits held. */
bool jit_ilk_ram_memo_layout_ok(const JitIlkRamMemoDecode &d)
{
	uint8_t *const base = (uint8_t *)ns_xlate_jit_fetch_memo_entry(0);
	for (uint32_t i = 0; i < 4096u; ++i) {
		const uint32_t t = i * 0x0013c004u;   /* walks every bit 2..31 over the samples */
		if ((uint8_t *)ns_xlate_jit_fetch_memo_entry(t) != base + (uint64_t)jit_ilk_ram_memo_slot(d, t) * 16u)
			return false;
	}
	static const uint64_t epochs[] = { 0, 1, 0xffffffffull, 0x100000000ull, 0x0000a5a5c3c3e1e1ull,
	                                   (1ull << NS_XL_FC_EPOCH_BITS) - 1u };
	static const uint32_t pcs[] = { 0x00000000u, 0x00321004u, 0x0ffff000u, 0x4ffffffcu };
	for (uint32_t pi = 0; pi < sizeof pcs / sizeof pcs[0]; ++pi)
		for (uint32_t pr = 0; pr < 2; ++pr)
			for (uint32_t ei = 0; ei < sizeof epochs / sizeof epochs[0]; ++ei)
				for (uint32_t cls = 0; cls < 3; ++cls)
					for (uint32_t ctr = 0; ctr < 4; ++ctr) {
						const uint32_t t = pcs[pi], msr = 0x20u | (pr ? 0x4000u : 0u);
						const uint32_t want_key = (t & 0xfffff000u) | (1u + (ctr & 1u));
						const uint64_t ep = epochs[ei];
						ns_xl_fc_entry e;
						ns_xl_fc_record(e, ns_xl_fc_tag(t, msr), want_key, ep, cls, ctr);
						uint32_t key = 0;
						const bool hit = jit_ilk_ram_memo_model(d, e, t, msr, ep, &key);
						if (hit != (cls == NS_XL_FC_CLS_JIT_KEY) || (hit && key != want_key))
							return false;
						if (jit_ilk_ram_memo_model(d, e, t, msr ^ 0x4000u, ep, &key) ||
						    jit_ilk_ram_memo_model(d, e, t, msr, ep + 1u, &key) ||
						    jit_ilk_ram_memo_model(d, e, t, msr, ep | (1ull << NS_XL_FC_EPOCH_BITS), &key))
							return false;
					}
	return true;
}
static_assert(offsetof(jit_bc_entry, pc) % 4 == 0 && offsetof(jit_bc_entry, pc) / 4 < 4096 &&
              offsetof(jit_bc_entry, xl_key) % 4 == 0 && offsetof(jit_bc_entry, xl_key) / 4 < 4096 &&
              offsetof(jit_bc_entry, code) % 8 == 0 && offsetof(jit_bc_entry, code) / 8 < 4096 &&
              offsetof(jit_bc_entry, complete) < 4096 && sizeof(((jit_bc_entry *)0)->complete) == 1 &&
              sizeof(((jit_bc_entry *)0)->pc) == 4 && sizeof(((jit_bc_entry *)0)->xl_key) == 4,
              "the RAM stub loads pc/xl_key/code with scaled LDR and complete with LDRB");

/* #36 Item 10.7: ROM/RAM -> 68k DR Arena ([0x68000000, 0x68100000)) fallback inside
 * s_ilk_ram_stub (NS_JIT_JUMP_CACHE_ARENA_CROSS=0 restores pure miss_not_ram). */
#ifndef JIT_JUMP_CACHE_ARENA_CROSS_DEFAULT
#define JIT_JUMP_CACHE_ARENA_CROSS_DEFAULT 1
#endif
int s_ilk_arena_cross_enabled = -1;
uint64_t s_ilk_ram_hits_arena = 0;
bool s_ilk_ram_arena_cross_laid = false;
static inline bool jit_indirect_lookup_arena_cross_enabled(void)
{
	if (__builtin_expect(s_ilk_arena_cross_enabled < 0, 0)) {
		const char *e = getenv("NS_JIT_JUMP_CACHE_ARENA_CROSS");
		s_ilk_arena_cross_enabled = (e && *e) ? (strcmp(e, "0") != 0 ? 1 : 0) : JIT_JUMP_CACHE_ARENA_CROSS_DEFAULT;
		fprintf(stderr, "[JIT-ILOOKUP-RAM] arena_cross=%d (NS_JIT_JUMP_CACHE_ARENA_CROSS, #36 Item 10.7; %s)\n",
		        s_ilk_arena_cross_enabled, (e && *e) ? "env" : "default");
	}
	return s_ilk_arena_cross_enabled == 1;
}
static_assert(sizeof(jit_bc_front[0]) == 8, "the RAM stub indexes jit_bc_front with LSL #3");
static_assert(JIT_BC_FRONT_SLOTS == 65536, "the RAM stub's UBFX width is 16 bits");
/* Lay the stub at jit_cache_wp (code-cache start, after the MMIO thunk) and advance the write
 * pointer.  Called at JIT init and after every full reset (jit_cache_full_reset), which is the
 * only place that rewinds jit_cache_wp; a metadata-only rollover keeps the bytes, so the stub
 * stays valid for the generation.  Not laid (s_ilk_ram_stub = NULL, no site is emitted) unless
 * the effective switch is on and the memo slot formula matches. */
void emit_ilk_ram_stub(JitCompilerState &jit)
{
	s_ilk_ram_stub = NULL;
	s_ilk_ram_ir0_laid = false;
	s_ilk_ram_arena_cross_laid = false;
	s_ilk_ram_hit_words[0] = s_ilk_ram_hit_words[1] = 0;
	/* #3218: the IR=0 arm's lay decision (switch, then v02.27), re-made at every layout. */
	const bool ir0_switch = jit_indirect_lookup_ram_ir0_enabled();
	s_ilk_ram_ir0_why = !ir0_switch ? 1 : jit_ilk_ram_ir0_v0227() ? 2 : 0;
	/* jit_ilk_ram_nk_copy_refused: the dispatcher's copy-access custody force is invisible to the
	 * stub, so a process that can arm it gets no stub (and so no site); see its definition. */
	if (!jit_indirect_lookup_ram_tgt_enabled() || !jit_indirect_lookup_enabled() || !jit_bc_front_enabled ||
	    jit_ilk_ram_nk_copy_refused()) {
		if (s_ilk_ram_ir0_why == 0)
			s_ilk_ram_ir0_why = 3;   /* no_stub */
		jit_ilk_ram_ir0_policy(false, s_ilk_ram_ir0_why);
		(void)jit_indirect_lookup_ram_bcctr_enabled();
		return;
	}
	JitIlkRamMemoDecode md = jit_ilk_ram_memo_decode();
	if (s_ilk_ram_test_drop == JIT_ILK_RAM_MUT_MEMO_DECODE ||
	    s_ilk_ram_test_drop == JIT_ILK_RAM_MUT_MEMO_DECODE_UNCHECKED)
		md.cls_shift += 1;   /* fixture mutation control only: the stub disagrees with the writer */
	if (s_ilk_ram_test_drop != JIT_ILK_RAM_MUT_MEMO_DECODE_UNCHECKED && !jit_ilk_ram_memo_layout_ok(md)) {
		if (!s_ilk_ram_stub_selfcheck_failed)
			fprintf(stderr, "[JIT-ILOOKUP-RAM] WARN memo layout check failed (slot formula or packed "
			        "epoch/class word differs from ns_xlate_fetch_memo.h's writer); no RAM-target stub laid "
			        "(every site refused no_stub)\n");
		s_ilk_ram_stub_selfcheck_failed = true;
		if (s_ilk_ram_ir0_why == 0)
			s_ilk_ram_ir0_why = 3;   /* no_stub */
		jit_ilk_ram_ir0_policy(false, s_ilk_ram_ir0_why);
		return;
	}
	if (!jit_cache_base || !jit_cache_wp ||
	    (uint8_t *)jit_cache_end - (uint8_t *)jit_cache_wp < 2048) {
		if (s_ilk_ram_ir0_why == 0)
			s_ilk_ram_ir0_why = 3;   /* no_stub */
		jit_ilk_ram_ir0_policy(false, s_ilk_ram_ir0_why);
		return;
	}
	const bool ir0 = s_ilk_ram_ir0_why == 0;
	const bool ram_flat = jit_indirect_lookup_ram_flat_enabled();
	const bool arena_cross = jit_indirect_lookup_arena_enabled() &&
	                         jit_indirect_lookup_arena_cross_enabled() &&
	                         s_ilk_ram_enabled == 1 && s_ilk_ram_ir0_enabled != 2;
	jit_cache_begin_write();
	jit.emit.code_ptr = jit_cache_wp;
	uint32_t *const stub = jit.emit.code_ptr;
	struct Fail { uint32_t *at; int reason; };
	Fail fails[40];
	int n_fail = 0;
	const int drop = s_ilk_ram_test_drop;   /* fixture mutation control only; -1 in production */
	auto fail = [&](uint32_t insn, int reason, int chk) {
		if (chk == drop) { emit32(jit, 0xD503201Fu); return; }              /* NOP: check removed */
		fails[n_fail++] = { jit.emit.code_ptr, reason }; emit32(jit, insn);
	};
	auto try_emit_adrp = [&](int rd, uintptr_t target) -> bool {
		const int64_t page_delta = ((int64_t)(target & ~(uintptr_t)0xfffu) -
		                            (int64_t)((uintptr_t)jit.emit.code_ptr & ~(uintptr_t)0xfffu)) >> 12;
		if (page_delta < -(1ll << 20) || page_delta >= (1ll << 20))
			return false;
		const uint32_t imm = (uint32_t)page_delta;
		emit32(jit, 0x90000000u | ((imm & 3u) << 29) | (((imm >> 2) & 0x7ffffu) << 5) | (uint32_t)rd);
		return true;
	};
	auto emit_load_global64 = [&](int rd, const void *addr) {
		const uintptr_t t = (uintptr_t)addr;
		const uintptr_t pgoff = t & 0xfffu;
		if (ram_flat && (pgoff & 7u) == 0 && try_emit_adrp(rd, t)) {
			emit32(jit, 0xF9400000u | ((uint32_t)(pgoff >> 3) << 10) | ((uint32_t)rd << 5) | (uint32_t)rd);
		} else {
			emit_load_imm64(jit, rd, (uint64_t)t);
			emit32(jit, 0xF9400000u | ((uint32_t)rd << 5) | (uint32_t)rd);
		}
	};
	auto emit_load_global32 = [&](int rd, const void *addr) {
		const uintptr_t t = (uintptr_t)addr;
		const uintptr_t pgoff = t & 0xfffu;
		if (ram_flat && (pgoff & 3u) == 0 && try_emit_adrp(rd, t)) {
			emit32(jit, 0xB9400000u | ((uint32_t)(pgoff >> 2) << 10) | ((uint32_t)rd << 5) | (uint32_t)rd);
		} else {
			emit_load_imm64(jit, rd, (uint64_t)t);
			emit32(jit, 0xB9400000u | ((uint32_t)rd << 5) | (uint32_t)rd);
		}
	};
	/* not_ram: target < NS_XL_RAM_PC_LIMIT (when arena_cross is laid, >= NS_XL_RAM_PC_LIMIT checks 0x680xxxxx
	 * out of line before joining miss_not_ram, adding zero instructions to the hot RAM hit path). */
	emit_load_imm32(jit, RTMP1, (int32_t)NS_XL_RAM_PC_LIMIT);
	emit32(jit, 0x6B00001Fu | (RTMP1 << 16) | (RTMP2 << 5));               /* CMP w2, w1 */
	uint32_t *not_ram_arena_bhs = NULL;
	if (arena_cross) {
		if (drop == JIT_ILK_RAM_CHK_NOT_RAM) {
			emit32(jit, 0xD503201Fu);                                      /* NOP: mutant */
		} else {
			not_ram_arena_bhs = jit.emit.code_ptr;
			emit32(jit, 0x54000002u);                                      /* B.HS not_ram_or_arena */
		}
	} else {
		fail(0x54000002u, JIT_ILK_RAM_MISS_NOT_RAM, JIT_ILK_RAM_CHK_NOT_RAM); /* B.HS */
	}
	/* mask: 64-bit, read now */
	emit_load_global64(RTMP0, (const void *)ns_dispatch_observe_mask_addr());
	fail(0xB5000000u | RTMP0, JIT_ILK_RAM_MISS_MASK, JIT_ILK_RAM_CHK_MASK);                  /* CBNZ x0 */
	/* flags: every bit but JIT_EXEC_RETURN; bit 11 is told apart in the shared miss tail */
	a64_ldr_w_imm(jit.emit, RTMP0, RSTATE, PPCR_SPCFLAGS);
	emit_and_imm32(jit, RTMP0, RTMP0, ~JIT_SPCFLAG_JIT_EXEC_RETURN, RTMP3);
	uint32_t *to_flags = jit.emit.code_ptr; emit32(jit, 0);                      /* CBNZ w0, flags tail */
	/* xlate: requested and armed (share one ADRP when on the same 4 KiB page) */
	{
		const uintptr_t req_a = (uintptr_t)&ns_xlate_requested;
		const uintptr_t arm_a = (uintptr_t)&ns_xlate_armed;
		if (ram_flat && ((req_a >> 12) == (arm_a >> 12)) && ((req_a & 3u) == 0) &&
		    ((arm_a & 3u) == 0) && try_emit_adrp(16, req_a)) {
			emit32(jit, 0xB9400000u | ((uint32_t)((req_a & 0xfffu) >> 2) << 10) | (16u << 5) | RTMP0);
			fail(0x34000000u | RTMP0, JIT_ILK_RAM_MISS_XLATE, JIT_ILK_RAM_CHK_XLATE_REQ);
			emit32(jit, 0xB9400000u | ((uint32_t)((arm_a & 0xfffu) >> 2) << 10) | (16u << 5) | RTMP0);
			fail(0x34000000u | RTMP0, JIT_ILK_RAM_MISS_XLATE, JIT_ILK_RAM_CHK_XLATE_ARMED);
		} else {
			emit_load_global32(RTMP0, (const void *)&ns_xlate_requested);
			fail(0x34000000u | RTMP0, JIT_ILK_RAM_MISS_XLATE, JIT_ILK_RAM_CHK_XLATE_REQ);   /* CBZ w0 */
			emit_load_global32(RTMP0, (const void *)&ns_xlate_armed);
			fail(0x34000000u | RTMP0, JIT_ILK_RAM_MISS_XLATE, JIT_ILK_RAM_CHK_XLATE_ARMED);
		}
	}
	/* ir: MSR[IR] (bit 5).  The IR=0 arm (#3218) stays unlaid on v02.27 (lay-time refusal in
	 * jit_ilk_ram_ir0_v0227); the retired research vector route's ns_vector_custody_latched
	 * run-time check was removed in #3380 once that route was deleted (#2210). */
	emit32(jit, 0xB9400000u | ((PPCR_MSR / 4u) << 10) | (RSTATE << 5) | 17u);   /* LDR w17, [MSR] */
	/* #3218: with the IR=0 arm laid the same TBZ branches to the arm (laid after the IR=1 hit, so
	 * the IR=1 path is the stage-1 instruction sequence); without it, to miss_ir as in stage 1. */
	uint32_t *ir0_tbz = NULL;
	if (!ir0)
		fail(0x36280011u, JIT_ILK_RAM_MISS_IR, JIT_ILK_RAM_CHK_IR);                             /* TBZ w17, #5 */
	else if (drop == JIT_ILK_RAM_CHK_IR)
		emit32(jit, 0xD503201Fu);                                          /* NOP: arm branch removed */
	else {
		ir0_tbz = jit.emit.code_ptr; emit32(jit, 0x36280011u);                  /* TBZ w17, #5, ir0 arm */
	}
	/* memo entry: x16 = base + slot * 16; single LDP loads {tag, key} -> x0 and epoch_cls_ctr -> x1 */
	emit32(jit, 0x53007C00u | (md.slot_lo << 16) | (RTMP2 << 5) | RTMP0);                /* LSR w0, w2, #12 */
	emit32(jit, 0x4A400000u | (RTMP2 << 16) | (md.slot_hi << 10) | (RTMP0 << 5) | RTMP0); /* EOR w0,w0,w2,LSR #23 */
	emit32(jit, 0x53000000u | ((uint32_t)(__builtin_ctz(md.slots) - 1) << 10) | (RTMP0 << 5) | RTMP0); /* UBFX w0,w0,#0,#11 */
	{
		const uintptr_t memo_base = (uintptr_t)ns_xlate_jit_fetch_memo_entry(0);
		if (ram_flat && (memo_base & 0xfffu) == 0 && try_emit_adrp(16, memo_base)) {
			/* 1-insn ADRP for 4 KiB-aligned s_xl_fc */
		} else {
			emit_load_imm64(jit, 16, (uint64_t)memo_base);
		}
	}
	emit32(jit, 0x8B000000u | (RTMP0 << 16) | (4u << 10) | (16u << 5) | 16u);          /* ADD x16, x16, x0, LSL #4 */
	emit32(jit, 0xA9400000u | (RTMP1 << 10) | (16u << 5) | RTMP0);                     /* LDP x0, x1, [x16] */
	/* memo_tag: ns_xl_fc_tag(t, msr) = (t & 0xfffff000) | PR << 1 | 1 (ns_xlate_fetch_memo.h). */
	static_assert(NS_XL_FC_TAG_PAGE_MASK == 0xfffff000u && NS_XL_FC_TAG_VALID == 1u,
	              "the RAM stub's AND #0xfffff000 / ORR #1 encodings");
	emit32(jit, 0x53000000u | (md.pr_msr_bit << 16) | (md.pr_msr_bit << 10) | (17u << 5) | 17u); /* UBFX w17, w17, #14, #1 */
	emit32(jit, 0x12000000u | (20u << 16) | (19u << 10) | (RTMP2 << 5) | RTMP3);      /* AND w3, w2, #0xfffff000 */
	emit32(jit, 0x2A000000u | (17u << 16) | (md.pr_tag_bit << 10) | (RTMP3 << 5) | RTMP3); /* ORR w3, w3, w17, LSL #1 */
	emit32(jit, 0x32000000u | (RTMP3 << 5) | RTMP3);                                   /* ORR w3, w3, #1 */
	emit32(jit, 0x6B00001Fu | (RTMP3 << 16) | (RTMP0 << 5));                           /* CMP w0, w3 */
	fail(0x54000001u, JIT_ILK_RAM_MISS_MEMO_TAG, JIT_ILK_RAM_CHK_MEMO_TAG);                                  /* B.NE */
	/* memo_epoch: (epoch_cls_ctr & 0xffffffffffff) == g_guest_tlb_fetch_epoch */
	emit32(jit, 0x92400000u | ((md.epoch_bits - 1u) << 10) | (RTMP1 << 5) | RTMP3);    /* AND x3, x1, #0xffffffffffff */
	emit_load_global64(17, (const void *)&g_guest_tlb_fetch_epoch);
	emit32(jit, 0xEB00001Fu | (17u << 16) | (RTMP3 << 5));                             /* CMP x3, x17 */
	fail(0x54000001u, JIT_ILK_RAM_MISS_MEMO_EPOCH, JIT_ILK_RAM_CHK_MEMO_EPOCH);                                /* B.NE */
	/* memo_class: UBFX(epoch_cls_ctr, cls_shift, cls_bits) == 2 */
	emit32(jit, 0xD3400000u | (md.cls_shift << 16) | ((md.cls_shift + md.cls_bits - 1u) << 10) |
	       (RTMP1 << 5) | RTMP1);                                                 /* UBFX x1, x1, #48, #8 */
	emit32(jit, 0x7100001Fu | (NS_XL_FC_CLS_JIT_KEY << 10) | (RTMP1 << 5));           /* CMP w1, #2 */
	fail(0x54000001u, JIT_ILK_RAM_MISS_MEMO_CLASS, JIT_ILK_RAM_CHK_MEMO_CLASS);                                /* B.NE */
	emit32(jit, 0xD360FC11u);                                                          /* LSR x17, x0, #32 (key) */
	uint32_t *flat_pc_key_branch[2] = { NULL, NULL };
	/* The block-front checks and the hit tail, emitted once per arm with that arm's reasons, checks
	 * and hit counter (w17 = the key the arm requires).  `base` 0 = the IR=1 (stage-1) reasons; the
	 * IR=0 copy's reasons and checks are the stage-1 front ones moved by a fixed distance. */
	auto emit_front_and_hit = [&](int r_off, int c_off, uint64_t *hits, uint32_t verify_arm) {
		/* front slot: ((t >> 2) ^ (t >> 18)) & 65535 (jit_bc_front_index) */
		emit32(jit, 0x53007C00u | (JIT_BC_FRONT_SHIFT_LO << 16) | (RTMP2 << 5) | RTMP0);   /* LSR w0, w2, #2 */
		emit32(jit, 0x4A400000u | (RTMP2 << 16) | (JIT_BC_FRONT_SHIFT_HI << 10) | (RTMP0 << 5) | RTMP0); /* EOR w0,w0,w2,LSR #18 */
		emit32(jit, 0x53000000u | ((uint32_t)(__builtin_ctz(JIT_BC_FRONT_SLOTS) - 1) << 10) | (RTMP0 << 5) | RTMP0); /* UBFX w0,w0,#0,#16 */
		if (ram_flat && verify_arm == 0) {
			/* #36 Item 10.1: flat 16B {pc, xl_key, chain_code} lookup, zero pointer chase. */
			const uintptr_t flat_base = (uintptr_t)&s_jit_bc_front_flat_block.slot[0];
			if ((flat_base & 0xfffu) == 0 && try_emit_adrp(16, flat_base)) {
				/* 1-insn ADRP; x16 stays at &slot[0] for LDUR/STUR hit count at [-16]/[-8] */
			} else {
				emit_load_imm64(jit, 16, (uint64_t)flat_base);
			}
			emit32(jit, 0x8B000000u | (RTMP0 << 16) | (4u << 10) | (16u << 5) | RTMP0);    /* ADD x0, x16, x0, LSL #4 */
			emit32(jit, 0xA9400000u | (RTMP3 << 10) | (RTMP0 << 5) | RTMP0);               /* LDP x0, x3, [x0] */
			if (drop == JIT_ILK_RAM_CHK_FRONT_PC + c_off) {
				/* Mutant: drop pc check (keep empty + xl_key check) -> killed by alias */
				fail(0xB4000000u | RTMP3, JIT_ILK_RAM_MISS_FRONT_EMPTY + r_off, -1);
				emit32(jit, 0xD360FC00u);                                                  /* LSR x0, x0, #32 */
				emit32(jit, 0x6B00001Fu | (17u << 16) | (RTMP0 << 5));                     /* CMP w0, w17 */
				fail(0x54000001u, JIT_ILK_RAM_MISS_FRONT_KEY + r_off, -1);
			} else if (drop == JIT_ILK_RAM_CHK_FRONT_KEY + c_off) {
				/* Mutant: drop xl_key check (keep empty + pc check) -> killed by remap / ir0-ir1-block */
				fail(0xB4000000u | RTMP3, JIT_ILK_RAM_MISS_FRONT_EMPTY + r_off, -1);
				emit32(jit, 0x6B00001Fu | (RTMP2 << 16) | (RTMP0 << 5));                   /* CMP w0, w2 */
				fail(0x54000001u, JIT_ILK_RAM_MISS_FRONT_PC + r_off, -1);
			} else {
				emit32(jit, 0xAA000000u | (17u << 16) | (32u << 10) | (RTMP2 << 5) | RTMP1); /* ORR x1, x2, x17, LSL #32 */
				emit32(jit, 0xEB00001Fu | (RTMP1 << 16) | (RTMP0 << 5));                   /* CMP x0, x1 */
				flat_pc_key_branch[r_off ? 1 : 0] = jit.emit.code_ptr;
				emit32(jit, 0x54000001u);                                                  /* B.NE cold_split */
				fail(0xB4000000u | RTMP3, JIT_ILK_RAM_MISS_CHAIN + r_off, JIT_ILK_RAM_CHK_CHAIN + c_off); /* CBZ x3 */
			}
			emit_ilk_hit_count(jit, hits, 16, &s_jit_bc_front_flat_block.slot[0], RTMP1, RTMP0);
			a64_str_w_imm(jit.emit, RTMP2, RSTATE, PPCR_PC);
			emit32(jit, 0xD65F03C0u);                                                      /* RET */
			return;
		}
		/* Legacy pointer-chasing path (NS_JIT_JUMP_CACHE_RAM_FLAT=0 or shadow verify mode). */
		emit_load_imm64(jit, 16, (uint64_t)(uintptr_t)&jit_bc_front[0]);
		emit32(jit, 0xF8607800u | (RTMP0 << 16) | (16u << 5) | RTMP3);                    /* LDR x3, [x16, x0, LSL #3] */
		fail(0xB4000000u | RTMP3, JIT_ILK_RAM_MISS_FRONT_EMPTY + r_off, JIT_ILK_RAM_CHK_FRONT_EMPTY + c_off); /* CBZ x3 */
		emit32(jit, 0xB9400000u | ((uint32_t)(offsetof(jit_bc_entry, pc) / 4) << 10) | (RTMP3 << 5) | RTMP0);
		emit32(jit, 0x6B00001Fu | (RTMP2 << 16) | (RTMP0 << 5));                           /* CMP w0, w2 */
		fail(0x54000001u, JIT_ILK_RAM_MISS_FRONT_PC + r_off, JIT_ILK_RAM_CHK_FRONT_PC + c_off);
		emit32(jit, 0xB9400000u | ((uint32_t)(offsetof(jit_bc_entry, xl_key) / 4) << 10) | (RTMP3 << 5) | RTMP0);
		emit32(jit, 0x6B00001Fu | (17u << 16) | (RTMP0 << 5));                             /* CMP w0, w17 */
		fail(0x54000001u, JIT_ILK_RAM_MISS_FRONT_KEY + r_off, JIT_ILK_RAM_CHK_FRONT_KEY + c_off);
		emit32(jit, 0x39400000u | ((uint32_t)offsetof(jit_bc_entry, complete) << 10) | (RTMP3 << 5) | RTMP0); /* LDRB */
		fail(0x34000000u | RTMP0, JIT_ILK_RAM_MISS_INCOMPLETE + r_off, JIT_ILK_RAM_CHK_INCOMPLETE + c_off); /* CBZ w0 */
		emit_ldp_code_chain(jit, RTMP0, RTMP3, RTMP3);                                     /* x0 = code, x3 = chain */
		fail(0xB4000000u | RTMP0, JIT_ILK_RAM_MISS_CODE + r_off, JIT_ILK_RAM_CHK_CODE + c_off);    /* CBZ x0 */
		fail(0xB4000000u | RTMP3, JIT_ILK_RAM_MISS_CHAIN + r_off, JIT_ILK_RAM_CHK_CHAIN + c_off);   /* CBZ x3 */
		if (verify_arm) {
			/* #3218 shadow verify (ns_ilk_verify.h): every check passed, so this IS the hit the stub
			 * would take; record it and take the miss exit instead (x3 = 0, w2 intact; no miss reason
			 * is counted: predictions are their own counter).  Here x0 = entry->code (the code check
			 * above), x3 = entry->chain_code, w17 = the required key. */
			static_assert(offsetof(ns_ilk_verify_slot, code) == 0 && offsetof(ns_ilk_verify_slot, chain) == 8 &&
			              offsetof(ns_ilk_verify_slot, pc) == 16 && offsetof(ns_ilk_verify_slot, key) == 20 &&
			              offsetof(ns_ilk_verify_slot, msr) == 24 && offsetof(ns_ilk_verify_slot, arm) == 28,
			              "the verify tail stores the slot at these offsets");
			emit_load_imm64(jit, RTMP1, (uint64_t)(uintptr_t)&ns_ilk_verify);
			emit32(jit, 0xF9000000u | (0u << 10) | (RTMP1 << 5) | RTMP0);          /* STR x0, [x1]      code */
			emit32(jit, 0xF9000000u | (1u << 10) | (RTMP1 << 5) | RTMP3);          /* STR x3, [x1, #8]  chain */
			emit32(jit, 0xB9000000u | (4u << 10) | (RTMP1 << 5) | RTMP2);          /* STR w2, [x1, #16] pc */
			emit32(jit, 0xB9000000u | (5u << 10) | (RTMP1 << 5) | 17u);            /* STR w17, [x1, #20] key */
			emit32(jit, 0xB9400000u | ((PPCR_MSR / 4u) << 10) | (RSTATE << 5) | 16u); /* LDR w16, [MSR] */
			emit32(jit, 0xB9000000u | (6u << 10) | (RTMP1 << 5) | 16u);            /* STR w16, [x1, #24] msr */
			emit32(jit, 0x52800000u | (verify_arm << 5) | 16u);                    /* MOVZ w16, #arm */
			emit32(jit, 0xB9000000u | (7u << 10) | (RTMP1 << 5) | 16u);            /* STR w16, [x1, #28] arm */
			emit_load_imm64(jit, RTMP0, (uint64_t)(uintptr_t)hits);                /* the prediction counter */
			emit32(jit, 0xF9400000u | (RTMP0 << 5) | RTMP1);                       /* LDR x1, [x0] */
			emit32(jit, 0x91000400u | (RTMP1 << 5) | RTMP1);                       /* ADD x1, x1, #1 */
			emit32(jit, 0xF9000000u | (RTMP0 << 5) | RTMP1);                       /* STR x1, [x0] */
			emit32(jit, 0xD2800000u | RTMP3);                                      /* MOVZ x3, #0 */
			emit32(jit, 0xD65F03C0u);                                              /* RET */
			return;
		}
		/* hit: count (exact), PC = target, return x3 = chain entry */
		emit_ilk_hit_count(jit, hits, 16, &jit_bc_front[0], RTMP1, RTMP0);
		a64_str_w_imm(jit.emit, RTMP2, RSTATE, PPCR_PC);
		emit32(jit, 0xD65F03C0u);                                              /* RET */
	};
	const bool v1 = s_ilk_ram_enabled == 2;
	emit_front_and_hit(0, 0, v1 ? &s_ilkv_pred[0] : &s_ilk_ram_hits, v1 ? 1u : 0u);
	s_ilk_ram_hit_words[0] = (uint32_t)(jit.emit.code_ptr - stub);
	/* ---- #3218: the IR=0 arm (only when laid; entered from the IR test's TBZ with w17 = MSR) ----
	 * The dispatcher's IR=0 rule (ppc-execute.cpp ns_xlate_jit_fetch_class, the (msr & 0x20) == 0
	 * branch): a RAM PC in [RAMBase, RAMBase + RAMSize) is class 2 with key ns_xl_ir0_key(pc) =
	 * page | 0 and host frame RAMBaseHost + page; no memo, epoch or PR bit.  Everything shared
	 * above (not_ram, mask, flags/flush, xlate requested and armed, both NK gaps) has already
	 * passed.  The arm adds, in order, failing closed:
	 *  ir0_low     target < s1::LOW_END (0x00c00000): the #1621 S1 low-memory view diverts IR=0
	 *              fetch below it to an uncached physical read (ns_s1_fetch_phys_low), and its
	 *              activation can come after layout.  Refused whether or not S1 is armed (stricter
	 *              than C when it is not, and the rule perf3's IR=0 cross-page guard keeps).
	 *  ir0_range   (target - RAMBase) >= RAMSize, both loaded now: C answers class 1 (decode cache
	 *              only) there.  A belt: a block keyed page | 0 at that PC can only have been
	 *              compiled while the PC was in range, and the range is fixed after init.
	 *  then key = target & 0xfffff000 (ns_xl_ir0_key) and the stage-1 front checks with the IR=0
	 *  reasons: same PC, xl_key == page | 0 (so an IR=1 block, keyed page | 1 or 2, never serves
	 *  an IR=0 fetch, and an IR=0 block is never served at IR=1, whose memo key carries mode 1/2),
	 *  complete, live code and chain entry.  Hits count in hits_ir0=. */
	uint32_t *ir0_arm = NULL;
	if (ir0) {
		ir0_arm = jit.emit.code_ptr;
		static_assert((s1::LOW_END & 0xfffu) == 0 && (s1::LOW_END >> 12) < 4096u,
		              "the IR=0 arm compares LOW_END as one shifted 12-bit immediate");
		emit32(jit, 0x7140001Fu | ((uint32_t)(s1::LOW_END >> 12) << 10) | (RTMP2 << 5));  /* CMP w2, #LOW_END */
		fail(0x54000003u, JIT_ILK_RAM_MISS_IR0_LOW, JIT_ILK_RAM_CHK_IR0_LOW);         /* B.LO */
		emit_load_imm64(jit, RTMP0, (uint64_t)(uintptr_t)&RAMBase);
		emit32(jit, 0xB9400000u | (RTMP0 << 5) | RTMP0);                       /* LDR w0, [RAMBase] */
		emit32(jit, 0x4B000000u | (RTMP0 << 16) | (RTMP2 << 5) | RTMP1);       /* SUB w1, w2, w0 */
		emit_load_imm64(jit, RTMP0, (uint64_t)(uintptr_t)&RAMSize);
		emit32(jit, 0xB9400000u | (RTMP0 << 5) | RTMP0);                       /* LDR w0, [RAMSize] */
		emit32(jit, 0x6B00001Fu | (RTMP0 << 16) | (RTMP1 << 5));               /* CMP w1, w0 */
		fail(0x54000002u, JIT_ILK_RAM_MISS_IR0_RANGE, JIT_ILK_RAM_CHK_IR0_RANGE);     /* B.HS */
		static_assert(NS_XL_IR0_KEY_PAGE_MASK == 0xfffff000u && NS_XL_IR0_KEY_MODE == 0u,
		              "the IR=0 arm's AND #0xfffff000 encodes ns_xl_ir0_key");
		emit32(jit, 0x12000000u | (20u << 16) | (19u << 10) | (RTMP2 << 5) | 17u);  /* AND w17, w2, #0xfffff000 */
		if (drop == JIT_ILK_RAM_MUT_IR0_KEY)
			emit32(jit, 0x32000000u | (17u << 5) | 17u);                       /* ORR w17, w17, #1 (mutant) */
		static_assert(JIT_ILK_RAM_MISS_IR0_FRONT_EMPTY - JIT_ILK_RAM_MISS_FRONT_EMPTY ==
		              JIT_ILK_RAM_MISS_IR0_CHAIN - JIT_ILK_RAM_MISS_CHAIN &&
		              JIT_ILK_RAM_CHK_IR0_FRONT_EMPTY - JIT_ILK_RAM_CHK_FRONT_EMPTY ==
		              JIT_ILK_RAM_CHK_IR0_CHAIN - JIT_ILK_RAM_CHK_CHAIN,
		              "the IR=0 front reasons and checks mirror the stage-1 ones in order");
		const bool v0 = s_ilk_ram_ir0_enabled == 2;
		emit_front_and_hit(JIT_ILK_RAM_MISS_IR0_FRONT_EMPTY - JIT_ILK_RAM_MISS_FRONT_EMPTY,
		                   JIT_ILK_RAM_CHK_IR0_FRONT_EMPTY - JIT_ILK_RAM_CHK_FRONT_EMPTY,
		                   v0 ? &s_ilkv_pred[1] : &s_ilk_ram_hits_ir0, v0 ? 2u : 0u);
		s_ilk_ram_hit_words[1] = (uint32_t)((ir0_tbz ? ir0_tbz - stub + 1 : 0) + (jit.emit.code_ptr - ir0_arm));
	}
	/* misses: w1 = reason; one shared counter update; x3 = 0; RET (w2 intact) */
	uint32_t *count = NULL, *entry[JIT_ILK_RAM_MISS_COUNT] = {};
	auto patch19 = [](uint32_t *b, uint32_t *to) {
		*b |= ((uint32_t)(((uint8_t *)to - (uint8_t *)b) >> 2) & 0x7ffffu) << 5;
	};
	uint32_t *to_count[JIT_ILK_RAM_MISS_COUNT];
	int n_to_count = 0;
	uint32_t *flags_tbnz = NULL;
	/* Without the IR=0 arm no IR=0 reason is referenced, and none is laid: the stub is then the
	 * stage-1 stub word for word (NS_JIT_JUMP_CACHE_RAM_IR0=0 is an exact rollback). */
	const int n_reasons = ir0 ? JIT_ILK_RAM_MISS_COUNT : JIT_ILK_RAM_MISS_STAGE1_COUNT;
	for (int r = 0; r < n_reasons; ++r) {
		entry[r] = jit.emit.code_ptr;
		if (r == JIT_ILK_RAM_MISS_FLAGS) {   /* reached with w0 = masked flags: bit 11 -> flush */
			flags_tbnz = jit.emit.code_ptr; emit32(jit, 0);
		}
		a64_movz(jit.emit, RTMP1, (uint16_t)r, 0);
		to_count[n_to_count++] = jit.emit.code_ptr; emit32(jit, 0);             /* B count */
	}
	count = jit.emit.code_ptr;
	emit_load_imm64(jit, RTMP0, (uint64_t)(uintptr_t)&s_ilk_ram_miss[0]);
	emit32(jit, 0xF8607800u | (RTMP1 << 16) | (RTMP0 << 5) | RTMP3);       /* LDR x3, [x0, x1, LSL #3] */
	emit32(jit, 0x91000400u | (RTMP3 << 5) | RTMP3);                       /* ADD x3, x3, #1 */
	emit32(jit, 0xF8207800u | (RTMP1 << 16) | (RTMP0 << 5) | RTMP3);       /* STR x3, [x0, x1, LSL #3] */
	emit32(jit, 0xD2800000u | RTMP3);                                      /* MOVZ x3, #0 */
	emit32(jit, 0xD65F03C0u);                                              /* RET */
	for (int i = 0; i < n_to_count; ++i) {
		const int32_t off = (int32_t)((uint8_t *)count - (uint8_t *)to_count[i]);
		*to_count[i] = 0x14000000u | (((uint32_t)off >> 2) & 0x03ffffffu);
	}
	if (drop == JIT_ILK_RAM_CHK_FLUSH_SPLIT) {
		*flags_tbnz = 0xD503201Fu;                                    /* NOP: bit 11 counted as flags */
	} else {   /* TBNZ w0, #11, flush */
		const uint32_t off = (uint32_t)(((uint8_t *)entry[JIT_ILK_RAM_MISS_FLUSH] - (uint8_t *)flags_tbnz) >> 2);
		*flags_tbnz = 0x37000000u | (11u << 19) | ((off & 0x3fffu) << 5) | RTMP0;
	}
	if (drop == JIT_ILK_RAM_CHK_FLAGS) {
		*to_flags = 0xD503201Fu;                                      /* NOP: check removed */
	} else {
		*to_flags = 0x35000000u | RTMP0;                              /* CBNZ w0, flags */
		patch19(to_flags, entry[JIT_ILK_RAM_MISS_FLAGS]);
	}
	if (ir0_tbz) {   /* TBZ w17, #5, ir0 arm (imm14) */
		const uint32_t off = (uint32_t)(((uint8_t *)ir0_arm - (uint8_t *)ir0_tbz) >> 2);
		*ir0_tbz |= (off & 0x3fffu) << 5;
	}
	for (int i = 0; i < n_fail; ++i) {
		uint32_t *b = fails[i].at;
		uint32_t *to = entry[fails[i].reason];
		const uint32_t off = (uint32_t)(((uint8_t *)to - (uint8_t *)b) >> 2);
		if ((*b & 0x7E000000u) == 0x36000000u)        /* TBZ/TBNZ imm14 */
			*b |= (off & 0x3fffu) << 5;
		else                                          /* B.cond / CBZ / CBNZ imm19 */
			*b |= (off & 0x7ffffu) << 5;
	}
	/* Cold 4-insn miss attribution split for flat 64-bit {pc, xl_key} mismatch:
	 * distinguishes empty/invalidated (x3 == NULL), pc mismatch (w0 != w2), and xl_key mismatch. */
	for (int a = 0; a < 2; ++a) {
		if (!flat_pc_key_branch[a]) continue;
		const int r_off = a ? (JIT_ILK_RAM_MISS_IR0_FRONT_EMPTY - JIT_ILK_RAM_MISS_FRONT_EMPTY) : 0;
		uint32_t *split = jit.emit.code_ptr;
		patch19(flat_pc_key_branch[a], split);
		uint32_t *b_empty = jit.emit.code_ptr; emit32(jit, 0xB4000000u | RTMP3);      /* CBZ x3, miss_front_empty */
		emit32(jit, 0x6B00001Fu | (RTMP2 << 16) | (RTMP0 << 5));                 /* CMP w0, w2 */
		uint32_t *b_pc = jit.emit.code_ptr; emit32(jit, 0x54000001u);                 /* B.NE miss_front_pc */
		uint32_t *b_key = jit.emit.code_ptr; emit32(jit, 0x14000000u);                /* B miss_front_key */
		patch19(b_empty, entry[JIT_ILK_RAM_MISS_FRONT_EMPTY + r_off]);
		patch19(b_pc, entry[JIT_ILK_RAM_MISS_FRONT_PC + r_off]);
		const int32_t koff = (int32_t)((uint8_t *)entry[JIT_ILK_RAM_MISS_FRONT_KEY + r_off] - (uint8_t *)b_key);
		*b_key = 0x14000000u | (((uint32_t)koff >> 2) & 0x03ffffffu);
	}
	if (not_ram_arena_bhs) {
		/* #36 Item 10.7: ROM/RAM -> 68k DR Arena ([0x68000000, 0x68100000)) fallback.
		 * Non-arena targets >= 0x50000000 branch immediately to miss_not_ram.
		 * Arena hits NEVER enter chain_code (ROM/RAM callers lack RMEMBASE=NATMEM_EMU and
		 * pinned arena GPRs W21..W24): return x1 = entry->code (ABI entry) and x3 = tramp,
		 * which pops the caller's 96-byte frame, moves RSTATE -> x0, and tail-calls BR x1
		 * after emit_ilk_ram_site writes LR (if lk) and charges icount (x16/x17 only). */
		uint32_t *arena_arm = jit.emit.code_ptr;
		patch19(not_ram_arena_bhs, arena_arm);
		emit32(jit, 0x53007C00u | (20u << 16) | (RTMP2 << 5) | RTMP1);     /* LSR w1, w2, #20 */
		emit32(jit, 0x7100001Fu | (0x680u << 10) | (RTMP1 << 5));          /* CMP w1, #0x680 */
		uint32_t *b_not_arena = jit.emit.code_ptr; emit32(jit, 0x54000001u);    /* B.NE miss_not_ram */
		emit_load_global64(RTMP0, (const void *)ns_dispatch_observe_mask_addr());
		uint32_t *b_amask = jit.emit.code_ptr; emit32(jit, 0xB5000000u | RTMP0); /* CBNZ x0, miss_mask */
		a64_ldr_w_imm(jit.emit, RTMP0, RSTATE, PPCR_SPCFLAGS);
		emit_and_imm32(jit, RTMP0, RTMP0, ~JIT_SPCFLAG_JIT_EXEC_RETURN, RTMP3);
		uint32_t *b_aflags = jit.emit.code_ptr; emit32(jit, 0x35000000u | RTMP0); /* CBNZ w0, miss_flags */
		emit_load_global32(RTMP0, (const void *)&ns_m18_vm_shadow_active_flag);
		uint32_t *b_ashadow = jit.emit.code_ptr; emit32(jit, 0x35000000u | RTMP0); /* CBNZ w0, miss_not_ram */
		emit_load_global64(RTMP0, (const void *)&ns_m18_natmem_emu_base);
		uint32_t *b_aemu = jit.emit.code_ptr; emit32(jit, 0xB4000000u | RTMP0); /* CBZ x0, miss_not_ram */
		/* slot = (target & 0x000fffff) >> 2 = UBFX w0, w2, #2, #18 */
		emit32(jit, 0x53000000u | (2u << 16) | (19u << 10) | (RTMP2 << 5) | RTMP0);
		{
			const uintptr_t tbl = (uintptr_t)&g_direct_arena[0];
			const uint32_t pgoff = (uint32_t)(tbl & 0xfffu);
			if (try_emit_adrp(16, tbl)) {
				if (pgoff != 0)
					emit32(jit, 0x91000000u | (pgoff << 10) | (16u << 5) | 16u);
			} else {
				emit_load_imm64(jit, 16, (uint64_t)tbl);
			}
		}
		emit32(jit, 0xF8607800u | (RTMP0 << 16) | (16u << 5) | RTMP3);     /* LDR x3, [x16, x0, LSL #3] */
		uint32_t *b_aempty = jit.emit.code_ptr; emit32(jit, 0xB4000000u | RTMP3); /* CBZ x3, miss_not_ram */
		emit32(jit, 0x39400000u | ((uint32_t)offsetof(jit_bc_entry, complete) << 10) | (RTMP3 << 5) | RTMP0); /* LDRB w0,[x3,#complete] */
		uint32_t *b_ainc = jit.emit.code_ptr; emit32(jit, 0x34000000u | RTMP0); /* CBZ w0, miss_not_ram */
		emit32(jit, 0xF9400000u | ((uint32_t)(offsetof(jit_bc_entry, code) / 8) << 10) | (RTMP3 << 5) | RTMP1); /* LDR x1,[x3,#code] */
		uint32_t *b_acode = jit.emit.code_ptr; emit32(jit, 0xB4000000u | RTMP1); /* CBZ x1, miss_not_ram */
		{
			const uintptr_t ha = (uintptr_t)&s_ilk_ram_hits_arena;
			const uint32_t pgoff = (uint32_t)(ha & 0xfffu);
			if ((pgoff & 7u) == 0 && try_emit_adrp(16, ha)) {
				emit32(jit, 0xF9400000u | ((pgoff >> 3) << 10) | (16u << 5) | RTMP0);
				emit32(jit, 0x91000400u | (RTMP0 << 5) | RTMP0);
				emit32(jit, 0xF9000000u | ((pgoff >> 3) << 10) | (16u << 5) | RTMP0);
			} else {
				emit_load_imm64(jit, 16, (uint64_t)ha);
				emit32(jit, 0xF9400000u | (16u << 5) | RTMP0);
				emit32(jit, 0x91000400u | (RTMP0 << 5) | RTMP0);
				emit32(jit, 0xF9000000u | (16u << 5) | RTMP0);
			}
		}
		a64_str_w_imm(jit.emit, RTMP2, RSTATE, PPCR_PC);
		uint32_t *adr_tramp = jit.emit.code_ptr; emit32(jit, 0);                /* ADR x3, arena_abi_tail_tramp */
		emit32(jit, 0xD65F03C0u);                                          /* RET */

		uint32_t *arena_tramp = jit.emit.code_ptr;
		const int64_t adr_off = (int64_t)((uint8_t *)arena_tramp - (uint8_t *)adr_tramp);
		*adr_tramp = 0x10000000u | (((uint32_t)adr_off & 3u) << 29) |
		             ((((uint32_t)adr_off >> 2) & 0x7ffffu) << 5) | RTMP3;
		if (jit_pin_r1_r2_enabled()) {
			/* Caller is non-arena (pinned r1->W6, r2->W7); flush before arena ABI
			 * entry which clobbers X6/X7 for s_arena_disp_opt_active. */
			a64_str_w_imm(jit.emit, RA_R1_HOST, RSTATE, PPCR_GPR(1));
			a64_str_w_imm(jit.emit, RA_R2_HOST, RSTATE, PPCR_GPR(2));
		}
		emit32(jit, 0xAA0003E0u | (RSTATE << 16) | A64_X0);                /* MOV x0, x20 (RSTATE) */
		a64_ldp_post(jit.emit, 27, 28, A64_SP, 16);
		a64_ldp_post(jit.emit, 25, 26, A64_SP, 16);
		a64_ldp_post(jit.emit, 23, 24, A64_SP, 16);
		a64_ldp_post(jit.emit, 21, 22, A64_SP, 16);
		a64_ldp_post(jit.emit, 19, RSTATE, A64_SP, 16);
		a64_ldp_post(jit.emit, A64_FP, A64_LR, A64_SP, 16);
		emit32(jit, 0xD61F0000u | (RTMP1 << 5));                           /* BR x1 (arena entry->code) */

		patch19(b_not_arena, entry[JIT_ILK_RAM_MISS_NOT_RAM]);
		patch19(b_amask,     entry[JIT_ILK_RAM_MISS_MASK]);
		patch19(b_aflags,    entry[JIT_ILK_RAM_MISS_FLAGS]);
		patch19(b_ashadow,   entry[JIT_ILK_RAM_MISS_NOT_RAM]);
		patch19(b_aemu,      entry[JIT_ILK_RAM_MISS_NOT_RAM]);
		patch19(b_aempty,    entry[JIT_ILK_RAM_MISS_NOT_RAM]);
		patch19(b_ainc,      entry[JIT_ILK_RAM_MISS_NOT_RAM]);
		patch19(b_acode,     entry[JIT_ILK_RAM_MISS_NOT_RAM]);
		s_ilk_ram_arena_cross_laid = true;
	}
	s_ilk_ram_stub_words = (uint64_t)(jit.emit.code_ptr - stub);
	jit_cache_wp = jit.emit.code_ptr;
	guest_probe_note_stub(stub, jit.emit.code_ptr, 0xFFFFFF02u);
	jit_cache_flush(stub, s_ilk_ram_stub_words * 4u);
	jit_cache_end_write(stub, s_ilk_ram_stub_words * 4u);
	s_ilk_ram_stub = stub;
	s_ilk_ram_ir0_laid = ir0;
	jit_ilk_ram_ir0_policy(ir0, s_ilk_ram_ir0_why);
	(void)jit_indirect_lookup_ram_bcctr_enabled();
}
static_assert(sizeof(ns_edp_redirect_count[0]) == 16,
              "s_xl_legacy_stub indexes ns_edp_redirect_count with LSL #4");
void emit_xl_legacy_load_global(JitCompilerState &jit, int rd, const void *addr)
{
	const uintptr_t target = (uintptr_t)addr;
	const int64_t page_delta = (int64_t)(target >> 12) - (int64_t)((uintptr_t)jit.emit.code_ptr >> 12);
	if (page_delta >= -(1ll << 20) && page_delta < (1ll << 20)) {
		const uint32_t imm = (uint32_t)page_delta & 0x1fffffu;
		emit32(jit, 0x90000000u | ((imm & 3u) << 29) | ((imm >> 2) << 5) | (uint32_t)rd); /* ADRP Xrd,page */
		const uint32_t pageoff = (uint32_t)(target & 0xfffu);
		if (pageoff != 0)
			emit32(jit, 0x91000000u | (pageoff << 10) | ((uint32_t)rd << 5) | (uint32_t)rd); /* ADD Xrd,Xrd,#off */
	} else {
		emit_load_imm64(jit, rd, (uint64_t)target);
	}
}
/* Lay the shared out-of-line legacy base-selection stub at jit_cache_wp (code-cache start,
 * right after emit_ilk_ram_stub).  Pure AArch64 leaf stub: uses only X9/X10/X11/X16/X17,
 * restores NZCV from X9, and returns X10 = selected base (no C call except the fatal
 * [[noreturn]] ns_edp_stage6_reject_span). */
void emit_xl_legacy_stub(JitCompilerState &jit)
{
	s_xl_legacy_stub = NULL;
	s_xl_legacy_stub_words = 0;
	if (!jit_cache_base || !jit_cache_wp ||
	    (uint8_t *)jit_cache_end - (uint8_t *)jit_cache_wp < 768)
		return;
	auto off19 = [](uint32_t *from, uint32_t *to) -> uint32_t {
		return ((uint32_t)(to - from) & 0x7ffffu) << 5;
	};
	auto off14 = [](uint32_t *from, uint32_t *to) -> uint32_t {
		return ((uint32_t)(to - from) & 0x3fffu) << 5;
	};
	jit_cache_begin_write();
	jit.emit.code_ptr = jit_cache_wp;
	uint32_t *stub = jit.emit.code_ptr;

	/* 1. VM shadow selection (exact match to emit_shadow_base inline predicate). */
	emit_xl_legacy_load_global(jit, RSHADOW_TMP, (const void *)&ns_m18_vm_shadow_active_flag);
	emit32(jit, 0xB9400000u | (RSHADOW_TMP << 5) | RSHADOW_TMP);                    /* LDR W11,[X11] */
	uint32_t *inactive = jit.emit.code_ptr; emit32(jit, 0);                              /* CBZ W11,fallback */
	emit32(jit, 0xB9400000u | ((PPCR_MSR / 4u) << 10) | (RSTATE << 5) | RSHADOW_TMP); /* LDR W11,[RSTATE,#MSR] */
	uint32_t *dr0 = jit.emit.code_ptr; emit32(jit, 0);                                   /* TBZ W11,#4,fallback */
	emit32(jit, 0x12001C00u | (17u << 5) | RSHADOW_BASE);                           /* AND W10,W17,#0xff (width) */
	emit32(jit, 0x8B000000u | (RSHADOW_BASE << 16) | (16u << 5) | RSHADOW_BASE);    /* ADD X10,X16,X10 (ea+w) */
	emit_xl_legacy_load_global(jit, RSHADOW_TMP, (const void *)&ns_m18_vm_shadow_geometry);
	emit32(jit, 0xB9400000u | (RSHADOW_TMP << 5) | RSHADOW_TMP);                    /* LDR W11,[geom+0] (ea) */
	emit32(jit, 0xEB00001Fu | (RSHADOW_TMP << 16) | (RSHADOW_BASE << 5));           /* CMP X10,X11 */
	uint32_t *below = jit.emit.code_ptr; emit32(jit, 0);                                 /* B.LS fallback */
	emit_xl_legacy_load_global(jit, RSHADOW_TMP, (const void *)&ns_m18_vm_shadow_geometry);
	emit32(jit, 0xB9400000u | (3u << 10) | (RSHADOW_TMP << 5) | RSHADOW_TMP);       /* LDR W11,[geom+12] (union_end) */
	emit32(jit, 0x6B00001Fu | (RSHADOW_TMP << 16) | (16u << 5));                    /* CMP W16,W11 */
	uint32_t *above = jit.emit.code_ptr; emit32(jit, 0);                                 /* B.HS fallback */
	emit_xl_legacy_load_global(jit, RSHADOW_TMP, (const void *)&ns_m18_natmem_emu_base);
	emit32(jit, 0xF9400000u | (RSHADOW_TMP << 5) | RSHADOW_BASE);                   /* LDR X10,[X11] */
	uint32_t *selected = jit.emit.code_ptr; emit32(jit, 0);                              /* B after_shadow */

	uint32_t *fallback = jit.emit.code_ptr;
	emit32(jit, 0xAA0003E0u | (RMEMBASE << 16) | RSHADOW_BASE);                     /* MOV X10,X19 */

	/* 1b. S1a low-memory view (when bit 12 of W17 is set; exact match to emit_shadow_base). */
	uint32_t *after_shadow = jit.emit.code_ptr;
	uint32_t *s1_off = jit.emit.code_ptr; emit32(jit, 0);                                /* TBZ W17,#12,after_s1 */
	emit_load_imm32(jit, RSHADOW_TMP, (int32_t)s1::LOW_END);
	emit32(jit, 0x6B00001Fu | (RSHADOW_TMP << 16) | (16u << 5));                    /* CMP W16,W11 */
	uint32_t *s1_high = jit.emit.code_ptr; emit32(jit, 0);                               /* B.HS after_s1 */
	emit32(jit, 0xB9400000u | ((PPCR_MSR / 4u) << 10) | (RSTATE << 5) | RSHADOW_TMP); /* LDR W11,[RSTATE,#MSR] */
	uint32_t *s1_dr0 = jit.emit.code_ptr; emit32(jit, 0);                                /* TBZ W11,#4,s1_phys */
	emit_xl_legacy_load_global(jit, RSHADOW_TMP, (const void *)&ns_m18_natmem_emu_base);
	emit32(jit, 0xF9400000u | (RSHADOW_TMP << 5) | RSHADOW_BASE);                   /* LDR X10,[X11] */
	uint32_t *s1_alias_done = jit.emit.code_ptr; emit32(jit, 0);                         /* B after_s1 */
	uint32_t *s1_phys = jit.emit.code_ptr;
	emit_load_imm64(jit, RSHADOW_BASE, (uint64_t)JIT_MEM_BASE);

	/* 2. W-J EDP redirect + Stage 6 edge-crossing reject (when bit 10 of W17 is set). */
	uint32_t *after_s1 = jit.emit.code_ptr;
	uint32_t *edp_off = jit.emit.code_ptr; emit32(jit, 0);                               /* TBZ W17,#10,done_restore */
	emit_load_imm32(jit, RSHADOW_TMP, (int32_t)NS_EDP_REDIRECT_FORGE_EDP);
	emit32(jit, 0x4B000000u | (RSHADOW_TMP << 16) | (16u << 5) | RSHADOW_TMP);      /* SUB W11,W16,W11 */
	/* 64-bit unsigned (uint32_t)(ea - 0x68fff000) + width <= 0x1000 iff in [0, 0x1000 - width]. */
	emit32(jit, 0x8B200000u | (17u << 16) | (RSHADOW_TMP << 5) | RSHADOW_TMP);      /* ADD X11,X11,W17,UXTB */
	emit32(jit, 0xF140041Fu | (RSHADOW_TMP << 5));                                  /* CMP X11,#0x1000 */
	uint32_t *edp_outside = jit.emit.code_ptr; emit32(jit, 0);                           /* B.HI outside */
	emit_xl_legacy_load_global(jit, RSHADOW_TMP, (const void *)&ns_edp_redirect_jit_base);
	emit32(jit, 0xF9400000u | (RSHADOW_TMP << 5) | RSHADOW_TMP);                    /* LDR X11,[X11] */
	uint32_t *edp_inactive = jit.emit.code_ptr; emit32(jit, 0);                          /* CBZ X11,done_restore */
	emit32(jit, 0xAA0003E0u | (RSHADOW_TMP << 16) | RSHADOW_BASE);                  /* MOV X10,X11 */
	emit32(jit, 0xD51B4200u | RSHADOW_NZCV);                                        /* MSR NZCV,X9 */
	emit32(jit, 0x53082400u | (17u << 5) | 17u);                                    /* UBFX W17,W17,#8,#2 (lane) */
	emit_xl_legacy_load_global(jit, RSHADOW_TMP,
	        (const void *)&ns_edp_redirect_count[NS_EDP_REDIRECT_W_J_LEGACY_NATMEM][0]);
	emit32(jit, 0x8B000000u | (17u << 16) | (4u << 10) | (RSHADOW_TMP << 5) | RSHADOW_TMP); /* ADD X11,X11,X17,LSL #4 */
	emit32(jit, 0xF9400000u | (RSHADOW_TMP << 5) | RSHADOW_NZCV);                   /* LDR X9,[X11] */
	emit32(jit, 0x91000400u | (RSHADOW_NZCV << 5) | RSHADOW_NZCV);                  /* ADD X9,X9,#1 */
	emit32(jit, 0xF9000000u | (RSHADOW_TMP << 5) | RSHADOW_NZCV);                   /* STR X9,[X11] */
	a64_ret(jit.emit);

	/* outside: Stage 6 edge-crossing check (exact match to emit_stage6_edp_edge_tail). */
	uint32_t *outside = jit.emit.code_ptr;
	uint32_t *no_stage6 = jit.emit.code_ptr; emit32(jit, 0);                             /* TBZ W17,#11,done_restore */
	emit32(jit, 0x12001C00u | (17u << 5) | 17u);                                    /* AND W17,W17,#0xff (width) */
	emit32(jit, 0x51000400u | (RSHADOW_TMP << 5) | RSHADOW_TMP);                    /* SUB W11,W11,#1 */
	emit32(jit, 0x7140041Fu | (RSHADOW_TMP << 5));                                  /* CMP W11,#0x1000 */
	uint32_t *lower_edge = jit.emit.code_ptr; emit32(jit, 0);                            /* B.CC edp_reject */
	emit32(jit, 0x51400400u | (RSHADOW_TMP << 5) | RSHADOW_TMP);                    /* SUB W11,W11,#0x1000 */
	emit32(jit, 0x11000400u | (RSHADOW_TMP << 5) | RSHADOW_TMP);                    /* ADD W11,W11,#1 */
	emit32(jit, 0x6B00001Fu | (17u << 16) | (RSHADOW_TMP << 5));                    /* CMP W11,W17 */
	uint32_t *not_crossing = jit.emit.code_ptr; emit32(jit, 0);                          /* B.CS done_restore */
	uint32_t *edp_reject = jit.emit.code_ptr;
	emit_xl_legacy_load_global(jit, RSHADOW_TMP, (const void *)&ns_edp_redirect_jit_base);
	emit32(jit, 0xF9400000u | (RSHADOW_TMP << 5) | RSHADOW_TMP);                    /* LDR X11,[X11] */
	uint32_t *reject_inactive = jit.emit.code_ptr; emit32(jit, 0);                       /* CBZ X11,done_restore */
	emit32(jit, 0x2A0003E0u | (16u << 16) | 0u);                                    /* MOV W0,W16 (ea) */
	emit32(jit, 0x2A0003E0u | (17u << 16) | 1u);                                    /* MOV W1,W17 (width) */
	emit_load_imm64(jit, RSHADOW_TMP, (uint64_t)(uintptr_t)&ns_edp_stage6_reject_span);
	emit32(jit, 0xD63F0000u | (RSHADOW_TMP << 5));                                  /* BLR X11 (never returns) */

	uint32_t *done_restore = jit.emit.code_ptr;
	emit32(jit, 0xD51B4200u | RSHADOW_NZCV);                                        /* MSR NZCV,X9 */
	a64_ret(jit.emit);

	*inactive        = 0x34000000u | off19(inactive, fallback) | RSHADOW_TMP;
	*dr0             = 0x36000000u | (4u << 19) | off14(dr0, fallback) | RSHADOW_TMP;
	*below           = 0x54000000u | off19(below, fallback) | A64_CC_LS;
	*above           = 0x54000000u | off19(above, fallback) | A64_CC_CS;
	*selected        = 0x14000000u | ((uint32_t)(after_shadow - selected) & 0x03ffffffu);
	*s1_off          = 0x36000000u | (12u << 19) | off14(s1_off, after_s1) | 17u;
	*s1_high         = 0x54000000u | off19(s1_high, after_s1) | A64_CC_CS;
	*s1_dr0          = 0x36000000u | (4u << 19) | off14(s1_dr0, s1_phys) | RSHADOW_TMP;
	*s1_alias_done   = 0x14000000u | ((uint32_t)(after_s1 - s1_alias_done) & 0x03ffffffu);
	*edp_off         = 0x36000000u | (10u << 19) | off14(edp_off, done_restore) | 17u;
	*edp_outside     = 0x54000000u | off19(edp_outside, outside) | A64_CC_HI;
	*edp_inactive    = 0xB4000000u | off19(edp_inactive, done_restore) | RSHADOW_TMP;
	*no_stage6       = 0x36000000u | (11u << 19) | off14(no_stage6, done_restore) | 17u;
	*lower_edge      = 0x54000000u | off19(lower_edge, edp_reject) | A64_CC_CC;
	*not_crossing    = 0x54000000u | off19(not_crossing, done_restore) | A64_CC_CS;
	*reject_inactive = 0xB4000000u | off19(reject_inactive, done_restore) | RSHADOW_TMP;

	s_xl_legacy_stub_words = (uint64_t)(jit.emit.code_ptr - stub);
	jit_cache_wp = jit.emit.code_ptr;
	guest_probe_note_stub(stub, jit.emit.code_ptr, 0xFFFFFF03u);
	jit_cache_flush(stub, s_xl_legacy_stub_words * 4u);
	jit_cache_end_write(stub, s_xl_legacy_stub_words * 4u);
	s_xl_legacy_stub = stub;
}
/* Compile-time: may this stage-2 bclr site (already admitted by jit_indirect_lookup_site_ok)
 * call the RAM stub?  Counts one refusal reason per refused site. */
static bool jit_indirect_lookup_ram_tgt_site(void)
{
	int why = -1;
	if (!jit_indirect_lookup_ram_tgt_enabled())
		why = JIT_ILK_RAM_REFUSE_SWITCH;
	else if (jit_ilk_ram_nk_copy_refused())   /* belt: the stub is not laid either (no_stub) */
		why = JIT_ILK_RAM_REFUSE_NK_COPY;
	else if (!s_xl_jit_emit)
		why = JIT_ILK_RAM_REFUSE_UNARMED;
	else if (!jit_bc_front_enabled)
		why = JIT_ILK_RAM_REFUSE_FRONT_OFF;
	else if (!s_ilk_ram_stub)
		why = JIT_ILK_RAM_REFUSE_NO_STUB;
	if (why >= 0) {
		++s_ilk_ram_refused[why];
		return false;
	}
	return true;
}
static bool jit_indirect_lookup_ram_bcctr_site(void)
{
	int why = -1;
	if (!jit_indirect_lookup_ram_bcctr_enabled() || !jit_indirect_lookup_ram_tgt_enabled())
		why = JIT_ILK_RAM_REFUSE_SWITCH;
	else if (jit_ilk_ram_nk_copy_refused())
		why = JIT_ILK_RAM_REFUSE_NK_COPY;
	else if (!s_xl_jit_emit)
		why = JIT_ILK_RAM_REFUSE_UNARMED;
	else if (!jit_bc_front_enabled)
		why = JIT_ILK_RAM_REFUSE_FRONT_OFF;
	else if (!s_ilk_ram_stub)
		why = JIT_ILK_RAM_REFUSE_NO_STUB;
	if (why >= 0) {
		++s_ilk_ram_bcctr_refused[why];
		return false;
	}
	return true;
}
#endif
/* ---- #36 Wave 2: default-off RAS match-rate & bclr/bcctr split census ----
 * Upstream inspirations:
 *   - Dolphin Emulator Project (Source/Core/Core/PowerPC/JitArm64/Jit.cpp
 *     WriteBLRExit / JosJuice, GPL-2.0-or-later)
 *   - Box64 (BOX64_DYNAREC_CALLRET / ptitSeb & ksco, MIT)
 *   - Ptolemy (tests/ras-jit.c / dadanobel, GPL-2.0 test matrix reference)
 *
 * Activated only by NS_JIT_RAS_CENSUS=1 (default 0: zero emitted instructions,
 * zero runtime cost, zero output lines). Splits s_ilk_ram_hits and s_ilk_hits
 * into bclr vs bcctr, and maintains a 64-entry shadow ring of non-arena bl/bcl
 * return PCs (excluding bcl 20,31,.+4 PIC LR-grabs) to report both global and
 * within-ppc_jit_invoke LR == top_bl_pc + 4 match rates on live workloads. */
static_assert(offsetof(JitRasCensus, top) == 0 &&
              offsetof(JitRasCensus, depth) == 4 &&
              offsetof(JitRasCensus, jit_depth) == 8 &&
              offsetof(JitRasCensus, pushes_bl) == 16 &&
              offsetof(JitRasCensus, pushes_bcl) == 24 &&
              offsetof(JitRasCensus, skipped_pic_bcl) == 32 &&
              offsetof(JitRasCensus, bclr_total) == 40 &&
              offsetof(JitRasCensus, bclr_match_global) == 48 &&
              offsetof(JitRasCensus, bclr_mismatch_global) == 56 &&
              offsetof(JitRasCensus, bclr_empty_global) == 64 &&
              offsetof(JitRasCensus, bclr_match_injit) == 72 &&
              offsetof(JitRasCensus, bclr_mismatch_injit) == 80 &&
              offsetof(JitRasCensus, bclr_empty_injit) == 88 &&
              offsetof(JitRasCensus, ram_hits_bclr) == 96 &&
              offsetof(JitRasCensus, ram_hits_bcctr) == 104 &&
              offsetof(JitRasCensus, rom_hits_bclr) == 112 &&
              offsetof(JitRasCensus, rom_hits_bcctr) == 120 &&
              offsetof(JitRasCensus, stack) == 128,
              "JitRasCensus offsets are hardcoded by emit_ras_census_*");
JitRasCensus s_ras_census = {};
int s_ras_census_enabled = -1;
/* Clobbers only x16, x17; preserves x0..x15 and NZCV. */
static void emit_ras_census_inc(JitCompilerState &jit, uint64_t *ctr)
{
	emit_load_imm64(jit, 16, (uint64_t)(uintptr_t)ctr);
	emit32(jit, 0xF9400000u | (16u << 5) | 17u);   /* LDR x17, [x16] */
	emit32(jit, 0x91000400u | (17u << 5) | 17u);   /* ADD x17, x17, #1 */
	emit32(jit, 0xF9000000u | (16u << 5) | 17u);   /* STR x17, [x16] */
}
/* Reset in-JIT shadow depth on ABI prologue entry (x16 only, preserves NZCV). */
void emit_ras_census_prologue_reset(JitCompilerState &jit)
{
	emit_load_imm64(jit, 16, (uint64_t)(uintptr_t)&s_ras_census.jit_depth);
	emit32(jit, 0xB9000000u | (16u << 5) | 31u);   /* STR wzr, [x16] */
}
/* Push non-arena bl/bcl ret_pc onto census shadow ring. Clobbers RTMP0, RTMP1, x16, x17, NZCV. */
void emit_ras_census_push(JitCompilerState &jit, uint32_t ret_pc, bool is_bcl, bool is_pic_grab)
{
	if (is_pic_grab) {
		emit_ras_census_inc(jit, &s_ras_census.skipped_pic_bcl);
		return;
	}
	emit_load_imm64(jit, 16, (uint64_t)(uintptr_t)&s_ras_census);
	emit32(jit, 0xB9400000u | (16u << 5) | 17u);                              /* LDR w17, [x16, #0] (top) */
	emit32(jit, 0x91000000u | (128u << 10) | (16u << 5) | RTMP0);             /* ADD x0, x16, #128 (stack) */
	emit_load_imm32(jit, RTMP1, (int32_t)ret_pc);
	emit32(jit, 0xB8207800u | (17u << 16) | (RTMP0 << 5) | RTMP1);            /* STR w1, [x0, x17, LSL #2] */
	emit32(jit, 0x11000400u | (17u << 5) | 17u);                              /* ADD w17, w17, #1 */
	emit32(jit, 0x12001400u | (17u << 5) | 17u);                              /* AND w17, w17, #63 */
	emit32(jit, 0xB9000000u | (16u << 5) | 17u);                              /* STR w17, [x16, #0] */
	/* Saturating depth++ (offset 4) */
	emit32(jit, 0xB9400000u | (1u << 10) | (16u << 5) | 17u);                 /* LDR w17, [x16, #4] */
	emit32(jit, 0x7101001Fu | (17u << 5));                                    /* CMP w17, #64 */
	emit32(jit, 0x1A802400u | (17u << 16) | (17u << 5) | 17u);                /* CSINC w17, w17, w17, HS */
	emit32(jit, 0xB9000000u | (1u << 10) | (16u << 5) | 17u);                 /* STR w17, [x16, #4] */
	/* Saturating jit_depth++ (offset 8) */
	emit32(jit, 0xB9400000u | (2u << 10) | (16u << 5) | 17u);                 /* LDR w17, [x16, #8] */
	emit32(jit, 0x7101001Fu | (17u << 5));                                    /* CMP w17, #64 */
	emit32(jit, 0x1A802400u | (17u << 16) | (17u << 5) | 17u);                /* CSINC w17, w17, w17, HS */
	emit32(jit, 0xB9000000u | (2u << 10) | (16u << 5) | 17u);                 /* STR w17, [x16, #8] */
	/* pushes_bl (offset 16) or pushes_bcl (offset 24) */
	const uint32_t ctr_idx = is_bcl ? 3u : 2u;
	emit32(jit, 0xF9400000u | (ctr_idx << 10) | (16u << 5) | 17u);            /* LDR x17, [x16, #off] */
	emit32(jit, 0x91000400u | (17u << 5) | 17u);                              /* ADD x17, x17, #1 */
	emit32(jit, 0xF9000000u | (ctr_idx << 10) | (16u << 5) | 17u);            /* STR x17, [x16, #off] */
}
/* Probe census shadow ring on taken non-arena bclr (!lk). RTMP2 holds LR & ~3 and is preserved.
 * Clobbers RTMP0, RTMP1, RTMP3, x16, x17, NZCV. */
void emit_ras_census_bclr_probe(JitCompilerState &jit)
{
	auto emit_bump64 = [&](uint32_t byte_off) {
		const uint32_t idx = byte_off / 8u;
		emit32(jit, 0xF9400000u | (idx << 10) | (16u << 5) | RTMP1);          /* LDR x1, [x16, #off] */
		emit32(jit, 0x91000400u | (RTMP1 << 5) | RTMP1);                      /* ADD x1, x1, #1 */
		emit32(jit, 0xF9000000u | (idx << 10) | (16u << 5) | RTMP1);          /* STR x1, [x16, #off] */
	};
	auto patch_cbz = [](uint32_t *at, uint32_t *to, int rt) {
		const int32_t off = (int32_t)((uint8_t *)to - (uint8_t *)at);
		*at = 0x34000000u | (((off >> 2) & 0x7FFFFu) << 5) | (uint32_t)rt;
	};
	auto patch_b = [](uint32_t *at, uint32_t *to) {
		const int32_t off = (int32_t)((uint8_t *)to - (uint8_t *)at);
		*at = 0x14000000u | ((off >> 2) & 0x03FFFFFFu);
	};
	emit_load_imm64(jit, 16, (uint64_t)(uintptr_t)&s_ras_census);
	emit_bump64(40u);                                                    /* bclr_total++ */
	emit32(jit, 0xB9400000u | (16u << 5) | RTMP0);                            /* LDR w0, [x16, #0] (top) */
	emit32(jit, 0x51000400u | (RTMP0 << 5) | RTMP3);                          /* SUB w3, w0, #1 */
	emit32(jit, 0x12001400u | (RTMP3 << 5) | RTMP3);                          /* AND w3, w3, #63 */
	emit32(jit, 0x91000000u | (128u << 10) | (16u << 5) | 17u);               /* ADD x17, x16, #128 */
	emit32(jit, 0xB8607800u | (RTMP3 << 16) | (17u << 5) | RTMP1);            /* LDR w1, [x17, x3, LSL #2] */
	emit32(jit, 0x6B00001Fu | (RTMP2 << 16) | (RTMP1 << 5));                  /* CMP w1, w2 */
	emit32(jit, 0x1A9F17E0u | RTMP0);                                         /* CSET w0, EQ (1=match) */
	/* Global depth check (offset 4) */
	emit32(jit, 0xB9400000u | (1u << 10) | (16u << 5) | 17u);                 /* LDR w17, [x16, #4] */
	uint32_t *b_gempty = jit.emit.code_ptr; emit32(jit, 0);                        /* CBZ w17, g_empty */
	uint32_t *b_gmis = jit.emit.code_ptr; emit32(jit, 0);                          /* CBZ w0, g_mis */
	emit_bump64(48u);                                                    /* bclr_match_global++ */
	emit32(jit, 0x51000400u | (17u << 5) | 17u);                              /* SUB w17, w17, #1 */
	emit32(jit, 0xB9000000u | (1u << 10) | (16u << 5) | 17u);                 /* STR w17, [x16, #4] */
	emit32(jit, 0xB9000000u | (16u << 5) | RTMP3);                            /* STR w3, [x16, #0] (pop top) */
	uint32_t *b_gdone1 = jit.emit.code_ptr; emit32(jit, 0);                        /* B injit */
	uint32_t *l_gmis = jit.emit.code_ptr;
	emit_bump64(56u);                                                    /* bclr_mismatch_global++ */
	uint32_t *b_gdone2 = jit.emit.code_ptr; emit32(jit, 0);                        /* B injit */
	uint32_t *l_gempty = jit.emit.code_ptr;
	emit_bump64(64u);                                                    /* bclr_empty_global++ */
	/* In-JIT depth check (offset 8) */
	uint32_t *l_injit = jit.emit.code_ptr;
	emit32(jit, 0xB9400000u | (2u << 10) | (16u << 5) | 17u);                 /* LDR w17, [x16, #8] */
	uint32_t *b_jempty = jit.emit.code_ptr; emit32(jit, 0);                        /* CBZ w17, j_empty */
	uint32_t *b_jmis = jit.emit.code_ptr; emit32(jit, 0);                          /* CBZ w0, j_mis */
	emit_bump64(72u);                                                    /* bclr_match_injit++ */
	emit32(jit, 0x51000400u | (17u << 5) | 17u);                              /* SUB w17, w17, #1 */
	emit32(jit, 0xB9000000u | (2u << 10) | (16u << 5) | 17u);                 /* STR w17, [x16, #8] */
	uint32_t *b_jdone1 = jit.emit.code_ptr; emit32(jit, 0);                        /* B done */
	uint32_t *l_jmis = jit.emit.code_ptr;
	emit_bump64(80u);                                                    /* bclr_mismatch_injit++ */
	uint32_t *b_jdone2 = jit.emit.code_ptr; emit32(jit, 0);                        /* B done */
	uint32_t *l_jempty = jit.emit.code_ptr;
	emit_bump64(88u);                                                    /* bclr_empty_injit++ */
	uint32_t *l_done = jit.emit.code_ptr;
	patch_cbz(b_gempty, l_gempty, 17);
	patch_cbz(b_gmis, l_gmis, RTMP0);
	patch_b(b_gdone1, l_injit);
	patch_b(b_gdone2, l_injit);
	patch_cbz(b_jempty, l_jempty, 17);
	patch_cbz(b_jmis, l_jmis, RTMP0);
	patch_b(b_jdone1, l_done);
	patch_b(b_jdone2, l_done);
}
void jit_ras_census_report(const char *when)
{
	if (s_ras_census_enabled != 1)
		return;
	const uint64_t tot = s_ras_census.bclr_total;
	const double g_pct = tot ? (100.0 * (double)s_ras_census.bclr_match_global / (double)tot) : 0.0;
	const double j_pct = tot ? (100.0 * (double)s_ras_census.bclr_match_injit / (double)tot) : 0.0;
	fprintf(stderr,
	        "[JIT-RAS-CENSUS] phase=%s pushes_bl=%llu pushes_bcl=%llu skipped_pic_bcl=%llu "
	        "bclr_total=%llu global_match=%llu global_mismatch=%llu global_empty=%llu global_match_pct=%.2f "
	        "injit_match=%llu injit_mismatch=%llu injit_empty=%llu injit_match_pct=%.2f "
	        "ilk_ram_bclr=%llu ilk_ram_bcctr=%llu ilk_rom_bclr=%llu ilk_rom_bcctr=%llu\n",
	        when,
	        (unsigned long long)s_ras_census.pushes_bl,
	        (unsigned long long)s_ras_census.pushes_bcl,
	        (unsigned long long)s_ras_census.skipped_pic_bcl,
	        (unsigned long long)tot,
	        (unsigned long long)s_ras_census.bclr_match_global,
	        (unsigned long long)s_ras_census.bclr_mismatch_global,
	        (unsigned long long)s_ras_census.bclr_empty_global, g_pct,
	        (unsigned long long)s_ras_census.bclr_match_injit,
	        (unsigned long long)s_ras_census.bclr_mismatch_injit,
	        (unsigned long long)s_ras_census.bclr_empty_injit, j_pct,
	        (unsigned long long)s_ras_census.ram_hits_bclr,
	        (unsigned long long)s_ras_census.ram_hits_bcctr,
	        (unsigned long long)s_ras_census.rom_hits_bclr,
	        (unsigned long long)s_ras_census.rom_hits_bcctr);
}

/* ---- #36 GO #3: Host Return-Address Stack (RAS) for bl/blr -----------------
 * Zero-SP-drift software RAS ring in RSTATE + native ARM64 BL/RET using Apple
 * Silicon's hardware Return Stack Buffer (RSB) predictor.
 *
 * Upstream inspirations:
 *   - Dolphin Emulator Project (Source/Core/Core/PowerPC/JitArm64/Jit.cpp
 *     WriteBLRExit / JosJuice, GPL-2.0-or-later)
 *   - Box64 (BOX64_DYNAREC_CALLRET / ptitSeb & ksco, MIT)
 *   - Ptolemy (tests/ras-jit.c / dadanobel, GPL-2.0 edge test reference)
 *
 * CRITICAL ABI INVARIANT: Never pushes onto host SP, preserving the fixed
 * 96-byte JIT stack frame expected by s_bare_epilogue_stub, s_xl_slow_exit_stub,
 * arena_abi_tail_tramp, and emit_epilogue_with_pc. Instead:
 *   1. A 64-entry software ring lives in RSTATE (ras_top + ras_ring[64]), reset
 *      to ras_top = 0 on every ppc_jit_invoke() exit (ppc-jit.h) and
 *      jit_cache_full_reset() (ppc-jit.cpp).
 *   2. Eligible non-arena bl sites (excluding bl .+4, bcl 20,31,.+4, 68k DR
 *      arena, and XLATE page-straddling bl at offset 0xffc) push
 *      {pc+4, cont_patch_loc, xl_epoch_mode} and execute BL callee->chain_code,
 *      with cont_patch_loc = patch_loc + 1 registered in chain_site_pool for
 *      pc+4 so icbi on pc+4 reverts cont_patch_loc to JIT_EPILOGUE_FIRST_LDP.
 *   3. Eligible non-arena blr/bclr sites validate ras_top > 0, LR == guest_ret_pc,
 *      (fetch_epoch, MSR[IR|PR]) == xl_epoch_mode, g_dispatch_observe_mask == 0,
 *      and (spcflags & ~JIT_SPCFLAG_JIT_EXEC_RETURN) == 0, then pop ras_top,
 *      publish PPCR_PC = LR, charge icount, load x30 = host_x30, and execute
 *      ARM64 RET. Any mismatch leaves SP untouched and falls straight through
 *      to emit_indirect_lookup_bclr / emit_ilk_ram_site / standard exit.
 *
 * Rollback knob: NS_JIT_HOST_RAS (default 1 = ON; 0 = exact rollback). */
/* Page-align s_host_ras so ADRP+LDR/STR/ADD page offsets (+0 pushes, +8 hits,
 * +16 miss[0]) are linker-layout-invariant for check_jit_codegen.py. */
JitHostRasStats s_host_ras = {};

static inline uint64_t jit_host_ras_hits(void)
{
	return s_host_ras.hits;
}

#if defined(SHEEPSHAVER) && !defined(PPC_JIT_STANDALONE_HARNESS)
int s_host_ras_enabled = -1;




/* Helper: try ADRP to target address (within +/-4 GiB). */
static inline bool host_ras_try_adrp(JitCompilerState &jit, int rd, uintptr_t target)
{
	const int64_t page_delta = ((int64_t)(target & ~(uintptr_t)0xfffu) -
	                            (int64_t)((uintptr_t)jit.emit.code_ptr & ~(uintptr_t)0xfffu)) >> 12;
	if (page_delta < -(1ll << 20) || page_delta >= (1ll << 20))
		return false;
	const uint32_t imm = (uint32_t)page_delta;
	emit32(jit, 0x90000000u | ((imm & 3u) << 29) | (((imm >> 2) & 0x7ffffu) << 5) | (uint32_t)rd);
	return true;
}

/* Increment a 64-bit RAS counter using only scratch registers `addr_x` and `val_x`. */
static void emit_host_ras_inc64(JitCompilerState &jit, uint64_t *ctr, int addr_x, int val_x)
{
	const uintptr_t t = (uintptr_t)ctr;
	const uintptr_t pgoff = t & 0xfffu;
	if ((pgoff & 7u) == 0 && host_ras_try_adrp(jit, addr_x, t)) {
		const uint32_t idx = (uint32_t)(pgoff >> 3);
		emit32(jit, 0xF9400000u | (idx << 10) | ((uint32_t)addr_x << 5) | (uint32_t)val_x);
		emit32(jit, 0x91000400u | ((uint32_t)val_x << 5) | (uint32_t)val_x);
		emit32(jit, 0xF9000000u | (idx << 10) | ((uint32_t)addr_x << 5) | (uint32_t)val_x);
	} else {
		emit_load_imm64(jit, addr_x, (uint64_t)t);
		emit32(jit, 0xF9400000u | ((uint32_t)addr_x << 5) | (uint32_t)val_x);
		emit32(jit, 0x91000400u | ((uint32_t)val_x << 5) | (uint32_t)val_x);
		emit32(jit, 0xF9000000u | ((uint32_t)addr_x << 5) | (uint32_t)val_x);
	}
}

/* Pack current (g_guest_tlb_fetch_epoch << 16) | (MSR & 0x4020u) into `dst_x` when
 * s_xl_jit_emit is true, or 0 when flat/unarmed. Uses ONLY `dst_x` and `scratch_x`. */
static void emit_host_ras_pack_epoch_mode(JitCompilerState &jit, int dst_x, int scratch_x)
{
	if (!s_xl_jit_emit) {
		emit32(jit, 0xD2800000u | (uint32_t)dst_x); /* MOVZ Xdst, #0 */
		return;
	}
	a64_ldr_w_imm(jit.emit, dst_x, RSTATE, PPCR_MSR);
	emit32(jit, 0x12120000u | ((uint32_t)dst_x << 5) | (uint32_t)scratch_x);       /* AND Wscr, Wdst, #0x4000 (PR) */
	emit32(jit, 0x121B0000u | ((uint32_t)dst_x << 5) | (uint32_t)dst_x);           /* AND Wdst, Wdst, #0x20 (IR) */
	emit32(jit, 0x2A000000u | ((uint32_t)scratch_x << 16) | ((uint32_t)dst_x << 5) | (uint32_t)dst_x); /* ORR Wdst, Wdst, Wscr */
	const uintptr_t ep = (uintptr_t)&g_guest_tlb_fetch_epoch;
	const uintptr_t pgoff = ep & 0xfffu;
	if ((pgoff & 7u) == 0 && host_ras_try_adrp(jit, scratch_x, ep)) {
		emit32(jit, 0xF9400000u | ((uint32_t)(pgoff >> 3) << 10) | ((uint32_t)scratch_x << 5) | (uint32_t)scratch_x);
	} else {
		emit_load_imm64(jit, scratch_x, (uint64_t)ep);
		emit32(jit, 0xF9400000u | ((uint32_t)scratch_x << 5) | (uint32_t)scratch_x);
	}
	emit32(jit, 0xAA004000u | ((uint32_t)scratch_x << 16) | ((uint32_t)dst_x << 5) | (uint32_t)dst_x); /* ORR Xdst, Xdst, Xscr, LSL #16 */
}

/* Push {ret_pc, cont_patch_loc, xl_epoch_mode} onto RSTATE->ras_ring without modifying SP.
 * Clobbers RTMP0, RTMP1, RTMP3, x16, x17. */
static void emit_host_ras_push(JitCompilerState &jit, uint32_t ret_pc, uint32_t **adr_patch_out)
{
	emit_host_ras_pack_epoch_mode(jit, RTMP3, RTMP0);                               /* X3 = xl_epoch_mode */
	a64_ldr_w_imm(jit.emit, 17, RSTATE, PPC_JIT_PPCR_RAS_TOP);                           /* W17 = ras_top */
	emit32(jit, 0x12001400u | (17u << 5) | RTMP0);                                  /* AND W0, W17, #63 */
	emit32(jit, 0x11000400u | (17u << 5) | 17u);                                    /* ADD W17, W17, #1 */
	a64_str_w_imm(jit.emit, 17, RSTATE, PPC_JIT_PPCR_RAS_TOP);                           /* ras_top = W17 */
	emit32(jit, 0x91000000u | (PPC_JIT_PPCR_RAS_RING << 10) | (RSTATE << 5) | 16u); /* ADD X16, RSTATE, #RAS_RING */
	emit32(jit, 0x8B001400u | (RTMP0 << 16) | (16u << 5) | 16u);                    /* ADD X16, X16, X0, LSL #5 */
	emit_load_imm32(jit, RTMP0, (int32_t)ret_pc);                                   /* X0 = {ret_pc, 0} */
	*adr_patch_out = jit.emit.code_ptr;
	emit32(jit, 0);                                                                 /* placeholder ADR X1, cont_patch_loc */
	emit32(jit, 0xA9000000u | (RTMP1 << 10) | (16u << 5) | RTMP0);                  /* STP X0, X1, [X16] */
	emit32(jit, 0xF9000800u | (16u << 5) | RTMP3);                                  /* STR X3, [X16, #16] */
	emit_host_ras_inc64(jit, &s_host_ras.pushes, 16, RTMP0);
}

/* Emit a Host RAS bl call site (zero SP drift):
 *   [guard if XLATE cross-page] -> [RAS push] ->
 *   patch_loc+0: BL target->chain_code (or B +8 -> target_epilogue)
 *   patch_loc+1: B (pc+4)->chain_code  (or LDP x27,x28 -> shared epilogue tail, PC=pc+4)
 *   patch_loc+2..7: LDP x25..x30 ; RET (shared epilogue tail)
 *   patch_loc+8..9: LDP x27,x28 ; B patch_loc+2 (target_epilogue, PC=target) [+ key lit at +10] */
void emit_ras_call_epilogue(JitCompilerState &jit, uint32_t pc, uint32_t target)
{
	const uint32_t ret_pc = pc + 4u;
	emit_flush_live_ca(jit);
	XlCrossGuard xl_cross = {};
	xl_cross.kind = ns_xl_cross_guard_kind(chain_site_compile_owner_pc, target);
	if (xl_cross.kind)
		lazy_flush_cr0(jit);
	if (s_arena_pin_active || s_r1r2_pin_active) {
		ra_flush_nonpinned(jit);
		ra_fp_flush_all(jit);
	} else {
		ra_flush_all(jit);
	}
	emit_load_imm32(jit, RTMP0, (int32_t)target);
	a64_str_w_imm(jit.emit, RTMP0, RSTATE, PPCR_PC);
	emit_icount_exit(jit);

	bool xl_chain_intrapage = false, xl_chain_deferred = false;
	if (__builtin_expect(s_xl_jit_emit, false) && s_xl_compile_key != 0xffffffffu &&
	    ns_xl_is_ram_pc(chain_site_compile_owner_pc) && ns_xl_is_ram_pc(target) &&
	    (chain_site_compile_owner_pc & 0xfffff000u) == (target & 0xfffff000u)) {
		const struct jit_bc_entry *t = ns_xl_chain_key_probe(target);
		xl_chain_intrapage = t && t->complete && t->chain_code && t->xl_key == s_xl_compile_key;
		xl_chain_deferred = !xl_chain_intrapage;
	}
	bool xl_cross_direct_ok = false;
	uint32_t xl_cross_key = 0xffffffffu;
	if (xl_cross.kind) {
		const struct jit_bc_entry *t = ns_xl_chain_key_probe(target);
		if (t && t->complete && t->chain_code &&
		    ns_xl_cross_target_key_ok(xl_cross.kind, target, t->xl_key)) {
			xl_cross_direct_ok = true;
			xl_cross_key = t->xl_key;
		}
		if (xl_cross.kind == 1) ++s_xl_cross_sites_ir1; else ++s_xl_cross_sites_ir0;
	}
	if (xl_chain_intrapage) ++s_xl_chain_intrapage;
	if (xl_chain_deferred) ++s_xl_chain_deferred;

	if (xl_cross.kind)
		emit_xl_cross_chain_guard(jit, xl_cross, target);

	uint32_t *adr_patch = NULL;
	emit_host_ras_push(jit, ret_pc, &adr_patch);

	/* patch_loc + 0: BL target->chain_code (or JIT_RAS_CALL_UNPATCHED_B -> patch_loc + 8) */
	uint32_t *patch_loc = jit.emit.code_ptr;
	const struct jit_bc_entry *chain_target = jit_bc_lookup(target);
	bool emit_direct_call = false;
	uint32_t direct_call_word = JIT_RAS_CALL_UNPATCHED_B;
	bool reg_attempted = false;
	const bool xl_cross_blocks_direct = xl_cross.kind != 0 && !xl_cross_direct_ok;
	if (!xl_chain_deferred && !xl_cross_blocks_direct &&
	    chain_target && chain_target->complete && chain_target->chain_code &&
	    !jit_chain_arena_mismatch(chain_site_compile_owner_pc, target) &&
	    !jit_chain_refuse_skip_poll_cycle(chain_site_compile_owner_pc, target)) {
		ptrdiff_t off = 0;
		if (jit_b_imm26_reachable(patch_loc, chain_target->chain_code, &off)) {
			reg_attempted = true;
			struct jit_chain_site *site = record_chain_site(target, patch_loc);
			if (site) {
				site->patched = true;
				site->is_call = true;
				site->xl_guard = xl_cross.kind;
				if (xl_cross.kind)
					++s_xl_cross_direct;
				jit_chain_owner_note_patch(site, true, true);
				chain_sites_patched++;
				jit_chain_note_skip_poll_edge(chain_site_compile_owner_pc, target);
				jit_chain_watch_patched(target);
				emit_direct_call = true;
				direct_call_word = jit_encode_bl_imm26(off);
			}
		} else {
			++jit_b_imm26_reach_misses;
		}
	}
	if (!emit_direct_call && !reg_attempted) {
		struct jit_chain_site *deferred = record_chain_site(target, patch_loc);
		if (deferred) {
			deferred->is_call = true;
			deferred->xl_guard = xl_cross.kind;
		}
	}
	emit32(jit, direct_call_word);

	/* patch_loc + 1: host_after_bl (cont_patch_loc) for ret_pc = pc + 4.
	 * Registered in chain_site_pool (is_call = false, xl_guard = 0) so icbi on pc+4
	 * reverts this word to JIT_EPILOGUE_FIRST_LDP (LDP x27,x28) and returns cleanly
	 * to the C dispatcher with PPCR_PC == pc + 4. */
	uint32_t *cont_patch_loc = jit.emit.code_ptr;
	{
		const int64_t adr_off = (int64_t)((uint8_t *)cont_patch_loc - (uint8_t *)adr_patch);
		*adr_patch = 0x10000000u | (((uint32_t)adr_off & 3u) << 29) |
		             ((((uint32_t)adr_off >> 2) & 0x7ffffu) << 5) | RTMP1; /* ADR X1, cont_patch_loc */
	}
	bool cont_xl_ok = true;
	if (__builtin_expect(s_xl_jit_emit, false) && ns_xl_is_ram_pc(ret_pc)) {
		const struct jit_bc_entry *ct = ns_xl_chain_key_probe(ret_pc);
		cont_xl_ok = ct && ct->complete && ct->chain_code && ct->xl_key == s_xl_compile_key;
	}
	const struct jit_bc_entry *cont_target = jit_bc_lookup(ret_pc);
	bool emit_direct_cont = false;
	uint32_t direct_cont_word = JIT_EPILOGUE_FIRST_LDP;
	bool cont_reg_attempted = false;
	if (cont_xl_ok && cont_target && cont_target->complete && cont_target->chain_code &&
	    !jit_chain_arena_mismatch(chain_site_compile_owner_pc, ret_pc) &&
	    !jit_chain_refuse_skip_poll_cycle(chain_site_compile_owner_pc, ret_pc)) {
		ptrdiff_t off = 0;
		if (jit_b_imm26_reachable(cont_patch_loc, cont_target->chain_code, &off)) {
			cont_reg_attempted = true;
			struct jit_chain_site *csite = record_chain_site(ret_pc, cont_patch_loc);
			if (csite) {
				csite->patched = true;
				jit_chain_owner_note_patch(csite, true, true);
				chain_sites_patched++;
				jit_chain_note_skip_poll_edge(chain_site_compile_owner_pc, ret_pc);
				jit_chain_watch_patched(ret_pc);
				emit_direct_cont = true;
				direct_cont_word = jit_encode_b_imm26(off);
			}
		} else {
			++jit_b_imm26_reach_misses;
		}
	}
	if (!emit_direct_cont && !cont_reg_attempted)
		(void)record_chain_site(ret_pc, cont_patch_loc);
	emit32(jit, direct_cont_word);

	/* patch_loc + 2..7: shared 6-word epilogue tail.
	 * When s_r1r2_pin_active, keep patch_loc + 8 exact by placing the 2 pin stores
	 * at +2..3 and branching around target_epilogue after LDP x21,x22 at +7. */
	uint32_t *ras_end_b = NULL;
	if (s_r1r2_pin_active) {
		emit_r1r2_pin_flush_raw(jit);
		a64_ldp_post(jit.emit, 25, 26, A64_SP, 16);
		a64_ldp_post(jit.emit, 23, 24, A64_SP, 16);
		a64_ldp_post(jit.emit, 21, 22, A64_SP, 16);
		ras_end_b = jit.emit.code_ptr;
		emit32(jit, 0); /* patched B ras_end after target_epilogue */
	} else {
		a64_ldp_post(jit.emit, 25, 26, A64_SP, 16);
		a64_ldp_post(jit.emit, 23, 24, A64_SP, 16);
		a64_ldp_post(jit.emit, 21, 22, A64_SP, 16);
		a64_ldp_post(jit.emit, 19, RSTATE, A64_SP, 16);
		gs_r24_set(jit, GS_R24_FIXED_REGS);
		a64_ldp_post(jit.emit, A64_FP, A64_LR, A64_SP, 16);
		a64_ret(jit.emit);
	}

	/* patch_loc + 8..9 (+10 key lit if xl_cross): target_epilogue (returns with PPCR_PC = target) */
	assert(jit.emit.code_ptr == patch_loc + 8);
	if (xl_cross.kind) {
		emit_xl_cross_chain_tail(jit, xl_cross, patch_loc, xl_cross_key, true);
	} else {
		emit32(jit, JIT_EPILOGUE_FIRST_LDP);
		const int32_t back = (int32_t)((uint8_t *)(patch_loc + 2) - (uint8_t *)jit.emit.code_ptr);
		emit32(jit, 0x14000000u | (((uint32_t)back >> 2) & 0x03ffffffu)); /* B patch_loc+2 */
	}
	if (ras_end_b) {
		const int32_t end_off = (int32_t)((uint8_t *)jit.emit.code_ptr - (uint8_t *)ras_end_b);
		*ras_end_b = 0x14000000u | (((uint32_t)end_off >> 2) & 0x03ffffffu);
		a64_ldp_post(jit.emit, 19, RSTATE, A64_SP, 16);
		gs_r24_set(jit, GS_R24_FIXED_REGS);
		a64_ldp_post(jit.emit, A64_FP, A64_LR, A64_SP, 16);
		a64_ret(jit.emit);
	}
	++s_host_ras.sites_bl;
}

/* Probe RSTATE->ras_ring on a taken non-arena blr/bclr (!lk).
 * Input: RTMP2 (W2) = LR & ~3 (preserved on all miss paths), lazy CR0 + RA flushed.
 * On hit: pops ras_top, stores PPCR_PC = W2, bumps hits, charges icount, loads
 * X30 = host_x30, and executes native ARM64 RET (Apple Silicon hardware RSB!).
 * On miss: counts exact miss reason and falls straight through with W2 intact and SP untouched. */
void emit_host_ras_blr_probe(JitCompilerState &jit, uint32_t pc, int charge)
{
	(void)pc;
	auto patch_cbz_w = [](uint32_t *at, uint32_t *to, int rt, bool nz) {
		const int32_t off = (int32_t)((uint8_t *)to - (uint8_t *)at);
		*at = (nz ? 0x35000000u : 0x34000000u) | (((off >> 2) & 0x7FFFFu) << 5) | (uint32_t)rt;
	};
	auto patch_cbz_x = [](uint32_t *at, uint32_t *to, int rt, bool nz) {
		const int32_t off = (int32_t)((uint8_t *)to - (uint8_t *)at);
		*at = (nz ? 0xB5000000u : 0xB4000000u) | (((off >> 2) & 0x7FFFFu) << 5) | (uint32_t)rt;
	};
	auto patch_bne = [](uint32_t *at, uint32_t *to) {
		const int32_t off = (int32_t)((uint8_t *)to - (uint8_t *)at);
		*at = 0x54000001u | (((off >> 2) & 0x7FFFFu) << 5);
	};
	auto patch_b = [](uint32_t *at, uint32_t *to) {
		const int32_t off = (int32_t)((uint8_t *)to - (uint8_t *)at);
		*at = 0x14000000u | ((off >> 2) & 0x03FFFFFFu);
	};

	/* 1. Check ras_top != 0 */
	a64_ldr_w_imm(jit.emit, 17, RSTATE, PPC_JIT_PPCR_RAS_TOP);
	uint32_t *b_empty = jit.emit.code_ptr; emit32(jit, 0);                               /* CBZ W17, L_miss_empty */

	/* 2. Load top entry: W17 = ras_top - 1; X16 = &ras_ring[W17 & 63]; LDP X0, X1, [X16] */
	emit32(jit, 0x51000400u | (17u << 5) | 17u);                                    /* SUB W17, W17, #1 */
	emit32(jit, 0x12001400u | (17u << 5) | RTMP0);                                  /* AND W0, W17, #63 */
	emit32(jit, 0x91000000u | (PPC_JIT_PPCR_RAS_RING << 10) | (RSTATE << 5) | 16u); /* ADD X16, RSTATE, #RAS_RING */
	emit32(jit, 0x8B001400u | (RTMP0 << 16) | (16u << 5) | 16u);                    /* ADD X16, X16, X0, LSL #5 */
	emit32(jit, 0xA9400000u | (RTMP1 << 10) | (16u << 5) | RTMP0);                  /* LDP X0, X1, [X16] */
	emit32(jit, 0x6B00001Fu | (RTMP2 << 16) | (RTMP0 << 5));                        /* CMP W0, W2 */
	uint32_t *b_lr = jit.emit.code_ptr; emit32(jit, 0);                                  /* B.NE L_miss_lr */

	/* 3. Validate xl_epoch_mode (preserves X1=host_x30, W2=LR, W17=new ras_top) */
	emit32(jit, 0xF9400800u | (16u << 5) | RTMP3);                                  /* LDR X3, [X16, #16] */
	uint32_t *b_epoch = NULL;
	bool b_epoch_cbnz = false;
	if (s_xl_jit_emit) {
		emit_host_ras_pack_epoch_mode(jit, RTMP0, 16);
		emit32(jit, 0xEB00001Fu | (RTMP0 << 16) | (RTMP3 << 5));                    /* CMP X3, X0 */
		b_epoch = jit.emit.code_ptr; emit32(jit, 0);                                     /* B.NE L_miss_epoch */
	} else {
		b_epoch = jit.emit.code_ptr; emit32(jit, 0);                                     /* CBNZ X3, L_miss_epoch */
		b_epoch_cbnz = true;
	}

	/* 4. Check g_dispatch_observe_mask == 0 and actionable spcflags == 0 (incl. bit 11 flush) */
	{
		const uintptr_t ma = (uintptr_t)ns_dispatch_observe_mask_addr();
		const uintptr_t pgoff = ma & 0xfffu;
		if ((pgoff & 7u) == 0 && host_ras_try_adrp(jit, 16, ma)) {
			emit32(jit, 0xF9400000u | ((uint32_t)(pgoff >> 3) << 10) | (16u << 5) | RTMP0);
		} else {
			emit_load_imm64(jit, 16, (uint64_t)ma);
			emit32(jit, 0xF9400000u | (16u << 5) | RTMP0);
		}
	}
	uint32_t *b_mask = jit.emit.code_ptr; emit32(jit, 0);                                /* CBNZ X0, L_miss_flags */
	a64_ldr_w_imm(jit.emit, RTMP0, RSTATE, PPCR_SPCFLAGS);
	emit_and_imm32(jit, RTMP0, RTMP0, ~JIT_SPCFLAG_JIT_EXEC_RETURN, 16);
	uint32_t *b_flags = jit.emit.code_ptr; emit32(jit, 0);                               /* CBNZ W0, L_miss_flags */

	/* 5. Commit hit: pop ras_top, publish PPCR_PC, bump hits, charge icount, MOV X30, X1; RET */
	a64_str_w_imm(jit.emit, 17, RSTATE, PPC_JIT_PPCR_RAS_TOP);
	a64_str_w_imm(jit.emit, RTMP2, RSTATE, PPCR_PC);
	emit_host_ras_inc64(jit, &s_host_ras.hits, 16, RTMP0);
	emit_icount_charge(jit, charge);                                                /* clobbers X16/X17 only */
	emit32(jit, 0xAA0003E0u | (RTMP1 << 16) | 30u);                                 /* MOV X30, X1 */
	emit32(jit, 0xD65F03C0u);                                                       /* RET */

	/* Cold miss attribution tail (preserves W2 = LR & ~3) */
	uint32_t *l_empty = jit.emit.code_ptr;
	a64_movz(jit.emit, RTMP1, JIT_HOST_RAS_MISS_EMPTY, 0);
	uint32_t *b_c0 = jit.emit.code_ptr; emit32(jit, 0);
	uint32_t *l_lr = jit.emit.code_ptr;
	a64_movz(jit.emit, RTMP1, JIT_HOST_RAS_MISS_LR, 0);
	uint32_t *b_c1 = jit.emit.code_ptr; emit32(jit, 0);
	uint32_t *l_epoch = jit.emit.code_ptr;
	a64_movz(jit.emit, RTMP1, JIT_HOST_RAS_MISS_EPOCH, 0);
	uint32_t *b_c2 = jit.emit.code_ptr; emit32(jit, 0);
	uint32_t *l_flags = jit.emit.code_ptr;
	a64_movz(jit.emit, RTMP1, JIT_HOST_RAS_MISS_FLAGS, 0);
	uint32_t *l_count = jit.emit.code_ptr;
	{
		const uintptr_t mp = (uintptr_t)&s_host_ras.miss[0];
		const uint32_t pgoff = (uint32_t)(mp & 0xfffu);
		if (host_ras_try_adrp(jit, 16, mp)) {
			if (pgoff != 0)
				emit32(jit, 0x91000000u | (pgoff << 10) | (16u << 5) | 16u);
		} else {
			emit_load_imm64(jit, 16, (uint64_t)mp);
		}
	}
	emit32(jit, 0xF8607800u | (RTMP1 << 16) | (16u << 5) | RTMP0);                  /* LDR X0, [X16, X1, LSL #3] */
	emit32(jit, 0x91000400u | (RTMP0 << 5) | RTMP0);                                /* ADD X0, X0, #1 */
	emit32(jit, 0xF8207800u | (RTMP1 << 16) | (16u << 5) | RTMP0);                  /* STR X0, [X16, X1, LSL #3] */

	patch_cbz_w(b_empty, l_empty, 17, false);
	patch_bne(b_lr, l_lr);
	if (b_epoch_cbnz)
		patch_cbz_x(b_epoch, l_epoch, RTMP3, true);
	else
		patch_bne(b_epoch, l_epoch);
	patch_cbz_x(b_mask, l_flags, RTMP0, true);
	patch_cbz_w(b_flags, l_flags, RTMP0, true);
	patch_b(b_c0, l_count);
	patch_b(b_c1, l_count);
	patch_b(b_c2, l_count);
	++s_host_ras.sites_blr;
}

void jit_host_ras_report(const char *when)
{
	const int armed = jit_host_ras_enabled() ? 1 : 0;
	const uint64_t total_probes = s_host_ras.hits +
	    s_host_ras.miss[JIT_HOST_RAS_MISS_EMPTY] +
	    s_host_ras.miss[JIT_HOST_RAS_MISS_LR] +
	    s_host_ras.miss[JIT_HOST_RAS_MISS_EPOCH] +
	    s_host_ras.miss[JIT_HOST_RAS_MISS_FLAGS];
	const double hit_pct = total_probes ? (100.0 * (double)s_host_ras.hits / (double)total_probes) : 0.0;
	fprintf(stderr,
	        "[JIT-HOST-RAS] phase=%s armed=%d sites_bl=%llu sites_blr=%llu pushes=%llu hits=%llu "
	        "misses_empty=%llu misses_lr=%llu misses_epoch=%llu misses_flags=%llu hit_pct=%.2f\n",
	        when, armed,
	        (unsigned long long)s_host_ras.sites_bl,
	        (unsigned long long)s_host_ras.sites_blr,
	        (unsigned long long)s_host_ras.pushes,
	        (unsigned long long)s_host_ras.hits,
	        (unsigned long long)s_host_ras.miss[JIT_HOST_RAS_MISS_EMPTY],
	        (unsigned long long)s_host_ras.miss[JIT_HOST_RAS_MISS_LR],
	        (unsigned long long)s_host_ras.miss[JIT_HOST_RAS_MISS_EPOCH],
	        (unsigned long long)s_host_ras.miss[JIT_HOST_RAS_MISS_FLAGS],
	        hit_pct);
}
#else
void emit_ras_call_epilogue(JitCompilerState &jit, uint32_t, uint32_t) {}
void emit_host_ras_blr_probe(JitCompilerState &jit, uint32_t, int) {}
void jit_host_ras_report(const char *) {}
#endif
#if !defined(PPC_JIT_STANDALONE_HARNESS)
/* The site, at the stage-2 probe's miss_range.  Returns the CBZ placeholder the caller patches to
 * its range-miss counting code (the stub's miss); a hit leaves here.  For bcctrl (`lk`), LR = pc+4
 * is written ONLY on the hit path (after CBZ x3, miss); on a miss or shadow-verify prediction, LR
 * stays untouched so the bridge executes the whole instruction architecturally. */
static uint32_t *emit_ilk_ram_site(JitCompilerState &jit, uint32_t pc, bool lk, int charge, bool bcctr_site = false)
{
	const int64_t off = (int64_t)((uint8_t *)s_ilk_ram_stub - (uint8_t *)jit.emit.code_ptr);
	if (off >= -(int64_t)0x08000000 && off < (int64_t)0x08000000) {
		emit32(jit, 0x94000000u | (((uint32_t)(off >> 2)) & 0x03ffffffu));   /* BL stub */
	} else {
		emit_load_imm64(jit, 16, (uint64_t)(uintptr_t)s_ilk_ram_stub);
		emit32(jit, 0xD63F0200u);                                           /* BLR x16 */
	}
	uint32_t *to_miss = jit.emit.code_ptr; emit32(jit, 0);                       /* CBZ x3, miss */
	if (jit_ras_census_enabled())
		emit_ras_census_inc(jit, bcctr_site ? &s_ras_census.ram_hits_bcctr : &s_ras_census.ram_hits_bclr);
	if (lk) {
		emit_load_imm32(jit, RTMP0, (int32_t)(pc + 4));
		a64_str_w_imm(jit.emit, RTMP0, RSTATE, PPCR_LR);
	}
	if (s_ilk_ram_test_drop != JIT_ILK_RAM_MUT_ICOUNT_HIT)
		emit_icount_charge(jit, charge);                                /* #1951: x16/x17 only */
	emit32(jit, 0xD61F0000u | (RTMP3 << 5));                               /* BR x3 */
	if (bcctr_site)
		++s_ilk_ram_sites_bcctr;
	else
		++s_ilk_ram_sites;
	return to_miss;
}
static uint64_t jit_ilk_ram_mask_misses(void) { return s_ilk_ram_miss[JIT_ILK_RAM_MISS_MASK]; }
/* All arms: every stub hit is a probe hit for [JIT-FASTPATH] (#3218 IR=0 + #36 10.7 arena cross). */
static uint64_t jit_ilk_ram_hits(void) { return s_ilk_ram_hits + s_ilk_ram_hits_ir0 + s_ilk_ram_hits_arena; }
/* [JIT-ILOOKUP-RAM] phase=ready|exit: sites, hits, misses by reason, refusals by reason.
 * armed = the effective switch.  Reconciliations a reader can check: hits + hits_ir0 + sum(miss_*)
 * (stage-1 and miss_ir0_* fields) = stub calls; the stage-2 line's sites_bclr = sites +
 * sum(refused_*) (one decision per ROM-kind bclr site); miss_* are also inside the stage-2 line's
 * miss_range= (the site then took today's exit), hits= and hits_ir0= are in neither its hits= nor
 * its miss_range=, nor in [READY-WORK]/[HB] blocks= (nor in jRAM=: the NanoKernel at
 * 0x00fxxxxx is a RAM PC to rgn_classify; jNK= counts ROM blocks).
 * #3218 fields come after stub_words= so every stage-1 field keeps its place: hits_ir0= (IR=0 arm
 * hits; hits= stays IR=1 only), miss_ir0_<reason>= (the arm's misses), ir0= (the arm laid in the
 * current stub generation) and ir0_refused= (none, switch, v0227 or no_stub).  miss_ir= keeps its
 * meaning: IR=0 targets refused because the arm was not laid. */
static void jit_ilk_ram_report(const char *when)
{
	char buf[1536];
	int n = snprintf(buf, sizeof buf, "[JIT-ILOOKUP-RAM] phase=%s armed=%d sites_bclr=%llu hits=%llu", when,
	                 (s_ilk_ram_enabled >= 1 && s_ilk_enabled == 1 && jit_bc_front_enabled &&
	                  s_ilk_ram_nk_copy != 1) ? 1 : 0,
	                 (unsigned long long)s_ilk_ram_sites, (unsigned long long)s_ilk_ram_hits);
	for (int r = 0; r < JIT_ILK_RAM_MISS_STAGE1_COUNT && n > 0 && (size_t)n < sizeof buf; ++r)
		n += snprintf(buf + n, sizeof buf - n, " miss_%s=%llu", s_ilk_ram_miss_name[r],
		              (unsigned long long)s_ilk_ram_miss[r]);
	for (int r = 0; r < JIT_ILK_RAM_REFUSE_COUNT && n > 0 && (size_t)n < sizeof buf; ++r)
		n += snprintf(buf + n, sizeof buf - n, " refused_%s=%llu", s_ilk_ram_refuse_name[r],
		              (unsigned long long)s_ilk_ram_refused[r]);
	n += snprintf(buf + n, sizeof buf - n, " stub_words=%llu hits_ir0=%llu",
	              (unsigned long long)(s_ilk_ram_stub ? s_ilk_ram_stub_words : 0),
	              (unsigned long long)s_ilk_ram_hits_ir0);
	for (int r = JIT_ILK_RAM_MISS_STAGE1_COUNT; r < JIT_ILK_RAM_MISS_COUNT && n > 0 && (size_t)n < sizeof buf; ++r)
		n += snprintf(buf + n, sizeof buf - n, " miss_%s=%llu", s_ilk_ram_miss_name[r],
		              (unsigned long long)s_ilk_ram_miss[r]);
	n += snprintf(buf + n, sizeof buf - n, " ir0=%d ir0_refused=%s bcctr_armed=%d sites_bcctr=%llu",
	              (s_ilk_ram_stub && s_ilk_ram_ir0_laid) ? 1 : 0, s_ilk_ram_ir0_refuse_name[s_ilk_ram_ir0_why],
	              (s_ilk_ram_bcctr_enabled == 1 && s_ilk_ram_enabled >= 1 && s_ilk_enabled == 1 &&
	               jit_bc_front_enabled && s_ilk_ram_nk_copy != 1) ? 1 : 0,
	              (unsigned long long)s_ilk_ram_sites_bcctr);
	for (int r = 0; r < JIT_ILK_RAM_REFUSE_COUNT && n > 0 && (size_t)n < sizeof buf; ++r)
		n += snprintf(buf + n, sizeof buf - n, " bcctr_refused_%s=%llu", s_ilk_ram_refuse_name[r],
		              (unsigned long long)s_ilk_ram_bcctr_refused[r]);
	n += snprintf(buf + n, sizeof buf - n, " arena_cross=%d hits_arena=%llu",
	              (s_ilk_ram_stub && s_ilk_ram_arena_cross_laid) ? 1 : 0,
	              (unsigned long long)s_ilk_ram_hits_arena);
	fprintf(stderr, "%s note=hits-are-not-in-READY-WORK-blocks-nor-JIT-ILOOKUP-hits\n", buf);
	jit_ilkv_report(when);   /* #3218 review: only when an arm ran in verify mode */
}
#else
static uint64_t jit_ilk_ram_mask_misses(void) { return 0; }
static uint64_t jit_ilk_ram_hits(void) { return 0; }
extern "C" { struct ns_ilk_verify_slot ns_ilk_verify = {}; }
extern "C" void ppc_jit_aarch64_ilk_verify_note(uint32_t, int, const void *, int, uint32_t, int, uint32_t) {}
#endif

/* The probe.  Caller: taken arm already decided, LR/CTR architecturally final, lazy CR0
 * flushed, ra_flush_all() emitted, target PC (low two bits clear) in RTMP2.  On a hit: LR =
 * pc+4 if `lk` (bcctrl), PC = target, the #1951 charge, BR to the target's chain entry.  On a
 * miss: counts the reason and FALLS THROUGH with RTMP2 intact, so the caller emits today's
 * exit right after.  `charge` is the #1951 instruction count the caller's own exit would
 * charge (jit_icount_pos, or n_compiled + 1 on the exact-blr shortcut).  Clobbers RTMP0, RTMP1, RTMP3,
 * x16 (the table address, #3174; every caller's miss path ends in an exit or a bridge BLR, which
 * clobber x16 anyway), NZCV and (charge only) x17.
 * Order: range first (most RAM/arena targets leave there cheaply), then the observer mask
 * and the flags word, then the table; a hit runs all of it.
 * #3174 hit-path trim (same tests, same order, same counts; four to six fewer instructions):
 *  - range: when the span is a power of two and the base is aligned to it (the arena's 1 MiB;
 *    the ROM's 4 MiB whenever the ROM fills its table), "target - base < span" is the same
 *    predicate as "target >> log2(span) == base >> log2(span)", which needs no materialised
 *    base or span; the table index is then a UBFX of the target.  Any other span keeps the
 *    SUB/CMP form.
 *  - table: its address is built in x16 instead of x3 and kept, so the hit counter in front of
 *    the table is one LDUR/STUR away (emit_ilk_hit_count); the count stays exact.
 *  - code and chain_code: one LDP (emit_ldp_code_chain), then the same two null tests.
 * NOT changed (each considered for #3174 and kept on purpose):
 *  - the observer-mask test and the flags test stay two tests of two words.  The mask is a
 *    process-wide word written by ns_dispatch_observe_arm/settle (ppc-cpu.cpp, pinned by
 *    tools/test_dispatch_observe_mask_source.py); spcflags is this CPU's word, raised by other
 *    threads.  One test of one word would need one of them mirrored into the other, which either
 *    changes the poll contract (a mask bit in spcflags would make every entry poll return to C)
 *    or adds a window where the mirror is stale.  Folding the two loads with ORR + one CBNZ saves
 *    no instruction.  So both stay, before the BR, read at run time, bit 11 included.
 *  - the PC store before the BR: every other way into a block (the dispatcher, a direct chain:
 *    emit_epilogue_with_pc stores next_pc before the patched B) leaves regs.pc = the block's
 *    start, and C paths reached from inside a block (bridges, MMIO, fault recovery) may read it;
 *    proving none does is not a micro-optimisation, so the store stays.
 *  - for `!t.flat_chain` (`g_direct_rom[]` and `NS_JIT_JUMP_CACHE_ARENA_FLAT=0`), entry ->
 *    chain_code stays a dependent load (range kills null only code; the retry-SC/tail
 *    certificates in `0x00f1xxxx` rely on a dormant entry keeping chain_code).  For arena
 *    (`t.flat_chain`, #3493 Step 1), `s_direct_arena_chain_block.chain_table[]` stores direct
 *    `chain_code` pointers kept in step at all arena writers while leaving `jit_bc_entry` intact. */
void emit_indirect_lookup_in(JitCompilerState &jit, uint32_t pc, bool lk, int charge, const JitIlkTable &t,
                                    bool ram_tgt, bool ram_bcctr, bool ram_first,
                                    bool is_bcctr)
{
	const uint32_t span = t.span;
	uint32_t *to_range = NULL, *to_rom = NULL, *ram_first_miss = NULL;
	uint32_t *to_mask = NULL, *to_flags = NULL, *to_mask_or_flags = NULL, *to_tag[3] = { NULL, NULL, NULL };
	auto cbz_x = [](uint32_t *at, uint32_t *to, int rt, bool nz) {
		const int32_t off = (int32_t)((uint8_t *)to - (uint8_t *)at);
		*at = (nz ? 0xB5000000u : 0xB4000000u) | (((off >> 2) & 0x7FFFF) << 5) | (uint32_t)rt;
	};
	auto try_emit_adrp = [&](int rd, uintptr_t target) -> bool {
		const int64_t page_delta = ((int64_t)(target & ~(uintptr_t)0xfffu) -
		                            (int64_t)((uintptr_t)jit.emit.code_ptr & ~(uintptr_t)0xfffu)) >> 12;
		if (page_delta < -(1ll << 20) || page_delta >= (1ll << 20))
			return false;
		const uint32_t imm = (uint32_t)page_delta;
		emit32(jit, 0x90000000u | ((imm & 3u) << 29) | (((imm >> 2) & 0x7ffffu) << 5) | (uint32_t)rd);
		return true;
	};
	/* range (see the #3174 note above): aligned power-of-two span -> compare the high bits */
	const bool range_pow2 = span >= 8u && (span & (span - 1u)) == 0 && (t.base & (span - 1u)) == 0 &&
	                        (t.base >> __builtin_ctz(span)) < 4096u;
	const uint32_t span_log2 = range_pow2 ? (uint32_t)__builtin_ctz(span) : 0;
#if !defined(PPC_JIT_STANDALONE_HARNESS)
	const bool do_ram_first = ram_first && ram_tgt && range_pow2;
#else
	const bool do_ram_first = false;
	(void)ram_first;
#endif
	const bool arena_disp_fast = t.flat_chain && s_arena_disp_opt_active && range_pow2 &&
	                             t.base == 0x68000000u && !do_ram_first;
	uint32_t range_cond = 0x1u;
	uint32_t *rom_probe = NULL;
	if (arena_disp_fast) {
		/* #36 Wave 3 W3-C (NS_JIT_ARENA_DISPATCH_OPT):
		 * 1. Speculatively issue UBFX + LDR X3 from hoisted X8 (&chain_table[0]) FIRST:
		 *    UBFX #2, #18 clamps X1 to [0, 262143] unconditionally inside chain_table[262144],
		 *    hiding the 12-14 cycle L2 load latency behind range/mask/flags checks.
		 * 2. Use hoisted X7 (&g_dispatch_observe_mask) and fuse (mask | masked_spcflags)
		 *    into a single ORR+CBNZ (cold tail preserves exact miss_mask/miss_flags/miss_flush).
		 * 3. For bclr (!is_bcctr), accumulate hits in X6 (ADD X6,X6,#1; flushed on arena exit)
		 *    instead of a 3-insn LDUR/ADD/STUR serial RMW loop on chain_table[-16]. */
		emit32(jit, 0x53000000u | (2u << 16) | ((span_log2 - 1u) << 10) | (RTMP2 << 5) | RTMP1);   /* UBFX w1, w2, #2, #18 */
		emit32(jit, 0xF8607800u | (RTMP1 << 16) | (RSHADOW_ARENA_TBL << 5) | RTMP3);               /* LDR x3, [x8, x1, LSL #3] */
		emit32(jit, 0x53007C00u | (span_log2 << 16) | (RTMP2 << 5) | RTMP1);                       /* LSR w1, w2, #20 */
		emit32(jit, 0x7100001Fu | ((t.base >> span_log2) << 10) | (RTMP1 << 5));                   /* CMP w1, #0x680 */
		range_cond = 0x1u;                                                                    /* B.NE miss_range */
		to_range = jit.emit.code_ptr; emit32(jit, 0);
		emit32(jit, 0xF9400000u | (RSHADOW_ARENA_MASK << 5) | RTMP0);                              /* LDR x0, [x7] */
		a64_ldr_w_imm(jit.emit, RTMP1, RSTATE, PPCR_SPCFLAGS);                                          /* LDR w1, [x20, #SPCFLAGS] */
		emit_and_imm32(jit, RTMP1, RTMP1, ~JIT_SPCFLAG_JIT_EXEC_RETURN, 16);                       /* AND w1, w1, #~0x10 */
		emit32(jit, 0xAA000000u | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0);                           /* ORR x0, x0, x1 */
		to_mask_or_flags = jit.emit.code_ptr; emit32(jit, 0);                                           /* CBNZ x0, miss_mask_or_flags */
		to_tag[0] = jit.emit.code_ptr; emit32(jit, 0);                                                  /* CBZ x3, miss_tag */
		if (!is_bcctr)
			emit32(jit, 0x91000400u | (RSHADOW_ARENA_HITS << 5) | RSHADOW_ARENA_HITS);             /* ADD x6, x6, #1 */
		else
			emit_ilk_hit_count(jit, t.hits, RSHADOW_ARENA_TBL, t.table, RTMP1, RTMP0);             /* bcctr_hits at [x8, #-8] */
		if (lk) {
			emit_load_imm32(jit, RTMP0, (int32_t)(pc + 4));
			a64_str_w_imm(jit.emit, RTMP0, RSTATE, PPCR_LR);
		}
		a64_str_w_imm(jit.emit, RTMP2, RSTATE, PPCR_PC);
		emit_icount_charge(jit, charge);                                                           /* #1951: x16/x17 only */
		emit32(jit, 0xD61F0000u | (RTMP3 << 5));                                                   /* BR x3 */
	} else {
	if (do_ram_first) {
		/* #36 Item 10.1: RAM sources return to RAM ~13x more often than ROM; branch B.EQ to the
		 * cold ROM probe and fall straight through into BL s_ilk_ram_stub (0 taken branches). */
		emit32(jit, 0x53007C00u | (span_log2 << 16) | (RTMP2 << 5) | RTMP1);          /* LSR w1, w2, #log2(span) */
		emit32(jit, 0x7100001Fu | ((t.base >> span_log2) << 10) | (RTMP1 << 5));      /* CMP w1, #(base >> log2) */
		to_rom = jit.emit.code_ptr; emit32(jit, 0);                                        /* B.EQ rom_probe */
#if !defined(PPC_JIT_STANDALONE_HARNESS)
		ram_first_miss = emit_ilk_ram_site(jit, pc, lk, charge, ram_bcctr);           /* CBZ x3, miss_range */
#endif
		rom_probe = jit.emit.code_ptr;
	} else if (range_pow2) {
		emit32(jit, 0x53007C00u | (span_log2 << 16) | (RTMP2 << 5) | RTMP1);          /* LSR w1, w2, #log2(span) */
		emit32(jit, 0x7100001Fu | ((t.base >> span_log2) << 10) | (RTMP1 << 5));      /* CMP w1, #(base >> log2) */
		range_cond = 0x1u;                                                        /* B.NE miss_range */
		to_range = jit.emit.code_ptr; emit32(jit, 0);
	} else {
		/* w1 = target - table base; unsigned >= span -> miss */
		emit_load_imm32(jit, RTMP1, (int32_t)t.base);
		emit32(jit, 0x4B000000u | (RTMP1 << 16) | (RTMP2 << 5) | RTMP1);   /* SUB w1, w2, w1 */
		emit_load_imm32(jit, RTMP3, (int32_t)span);
		emit32(jit, 0x6B00001Fu | (RTMP3 << 16) | (RTMP1 << 5));           /* CMP w1, w3 */
		range_cond = 0x2u;                                             /* B.HS miss_range */
		to_range = jit.emit.code_ptr; emit32(jit, 0);
	}
	/* observer mask (64-bit, read now, not at compile time) */
	{
		const uintptr_t mask_addr = (uintptr_t)ns_dispatch_observe_mask_addr();
		const uintptr_t pgoff = mask_addr & 0xfffu;
		if ((pgoff & 7u) == 0 && try_emit_adrp(RTMP0, mask_addr)) {
			emit32(jit, 0xF9400000u | ((uint32_t)(pgoff >> 3) << 10) | (RTMP0 << 5) | RTMP0); /* LDR x0, [x0, #pgoff] */
		} else {
			emit_load_imm64(jit, RTMP0, (uint64_t)mask_addr);
			emit32(jit, 0xF9400000u | (RTMP0 << 5) | RTMP0);               /* LDR x0, [x0] */
		}
	}
	to_mask = jit.emit.code_ptr; emit32(jit, 0);                             /* CBNZ x0, miss_mask */
	/* flags: every bit but JIT_EXEC_RETURN, as the stage-1 not-taken exit.
	 * ORDER (review M15a, an equivalent mutant): the test must precede the BR (moving it after
	 * the BR is killed by the fixture), but its place relative to the table load is NOT
	 * required for correctness.  Nothing between here and the BR writes spcflags or the
	 * table on this thread; a deferred flush is requested on this thread only from bridges
	 * and EMUL_OPs (never inside this sequence), and a bit another thread raises after the
	 * test is equivalent to one raised just after the BR, which the target's chain-entry
	 * poll or the next dispatch services, exactly as for a direct chain.  It sits before the
	 * table load only so a flags miss skips the load.  Plain terms: reordering would not
	 * break anything, so it is not pinned; do not read the order as a safety fence. */
	a64_ldr_w_imm(jit.emit, RTMP0, RSTATE, PPCR_SPCFLAGS);
	emit_and_imm32(jit, RTMP0, RTMP0, ~JIT_SPCFLAG_JIT_EXEC_RETURN, RTMP3);
	to_flags = jit.emit.code_ptr; emit32(jit, 0);                            /* CBNZ w0, miss_flags */
	/* table: x3 = table[index]; then code and chain_code must both be live */
	if (range_pow2)   /* index = (target - base) >> 2 = target bits [2, log2(span)) */
		emit32(jit, 0x53000000u | (2u << 16) | ((span_log2 - 1u) << 10) | (RTMP2 << 5) | RTMP1);   /* UBFX w1, w2, #2, #(log2-2) */
	else
		emit32(jit, 0x53027C00u | (RTMP1 << 5) | RTMP1);               /* LSR w1, w1, #2 */
	if (t.flat_chain && (((uintptr_t)t.table & 0xfffu) == 0) && try_emit_adrp(16, (uintptr_t)t.table)) {
		/* x16 = 4 KiB-aligned chain_table via single ADRP */
	} else {
		emit_load_imm64(jit, 16, (uint64_t)(uintptr_t)t.table);        /* x16 = table, kept for the hit count */
	}
	emit32(jit, 0xF8607800u | (RTMP1 << 16) | (16u << 5) | RTMP3);     /* LDR x3, [x16, x1, LSL #3] */
	to_tag[0] = jit.emit.code_ptr; emit32(jit, 0);                           /* CBZ x3 */
	if (!t.flat_chain) {
		emit_ldp_code_chain(jit, RTMP0, RTMP3, RTMP3);                  /* x0 = code, x3 = chain_code */
		to_tag[1] = jit.emit.code_ptr; emit32(jit, 0);                       /* CBZ x0 (range-killed) */
		to_tag[2] = jit.emit.code_ptr; emit32(jit, 0);                       /* CBZ x3 (incomplete) */
	}
	/* hit (the counter word was chosen by the caller: emit_indirect_lookup; exact, #3174) */
	emit_ilk_hit_count(jit, t.hits, 16, t.table, RTMP1, RTMP0);
	if (t.base == 0x50000000u && jit_ras_census_enabled())
		emit_ras_census_inc(jit, is_bcctr ? &s_ras_census.rom_hits_bcctr : &s_ras_census.rom_hits_bclr);
	if (lk) {
		emit_load_imm32(jit, RTMP0, (int32_t)(pc + 4));
		a64_str_w_imm(jit.emit, RTMP0, RSTATE, PPCR_LR);
	}
	a64_str_w_imm(jit.emit, RTMP2, RSTATE, PPCR_PC);
	emit_icount_charge(jit, charge);                                    /* #1951: x16/x17 only */
	emit32(jit, 0xD61F0000u | (RTMP3 << 5));                           /* BR x3 */
	}
	/* misses: w1 = reason, then one shared counter update; falls through to the caller */
	uint32_t *to_count[3];
	uint32_t *miss_range = jit.emit.code_ptr;
#if !defined(PPC_JIT_STANDALONE_HARNESS)
	/* #2927 C4 stage 4 + RAM bcctr: a range miss first asks the RAM-target stub;
	 * its miss joins the range-miss count below with w2 intact, so miss_range=
	 * keeps meaning "range misses that took today's exit". */
	if (ram_tgt && !do_ram_first) {
		uint32_t *ram_miss = emit_ilk_ram_site(jit, pc, lk, charge, ram_bcctr);
		const int32_t off = (int32_t)((uint8_t *)jit.emit.code_ptr - (uint8_t *)ram_miss);
		*ram_miss = 0xB4000000u | (((off >> 2) & 0x7FFFF) << 5) | RTMP3;   /* CBZ x3 */
	}
#else
	(void)ram_tgt;
	(void)ram_bcctr;
#endif
	uint32_t *miss_range_count = jit.emit.code_ptr;
	a64_movz(jit.emit, RTMP1, JIT_ILK_MISS_RANGE, 0); to_count[0] = jit.emit.code_ptr; emit32(jit, 0);
	uint32_t *miss_mask_or_flags = NULL;
	uint32_t *mof_to_flags = NULL;
	if (to_mask_or_flags) {
		/* Cold disambiguator for fused (observe_mask | masked_spcflags):
		 * observe_mask takes strict priority over spcflags, matching legacy order. */
		miss_mask_or_flags = jit.emit.code_ptr;
		emit32(jit, 0xF9400000u | (RSHADOW_ARENA_MASK << 5) | RTMP0);   /* LDR x0, [x7] */
		mof_to_flags = jit.emit.code_ptr; emit32(jit, 0);                    /* CBZ x0, mof_flags */
		/* fall through to miss_mask */
	}
	uint32_t *miss_mask = jit.emit.code_ptr;
	a64_movz(jit.emit, RTMP1, JIT_ILK_MISS_MASK, 0); to_count[1] = jit.emit.code_ptr; emit32(jit, 0);
	if (mof_to_flags) {
		uint32_t *mof_flags = jit.emit.code_ptr;
		cbz_x(mof_to_flags, mof_flags, RTMP0, false);
		emit32(jit, 0x2A0003E0u | (RTMP1 << 16) | RTMP0);               /* MOV w0, w1 (masked flags, bit 11 intact) */
	}
	uint32_t *miss_flags = jit.emit.code_ptr;
	a64_movz(jit.emit, RTMP1, JIT_ILK_MISS_FLUSH, 0);
	uint32_t *flush_tbnz = jit.emit.code_ptr; emit32(jit, 0);                /* TBNZ w0, #11, count */
	a64_movz(jit.emit, RTMP1, JIT_ILK_MISS_FLAGS, 0); to_count[2] = jit.emit.code_ptr; emit32(jit, 0);
	uint32_t *miss_tag = jit.emit.code_ptr;
	a64_movz(jit.emit, RTMP1, JIT_ILK_MISS_TAG, 0);
	uint32_t *count = jit.emit.code_ptr;
	emit_load_imm64(jit, RTMP0, (uint64_t)(uintptr_t)t.miss);
	emit32(jit, 0xF8607800u | (RTMP1 << 16) | (RTMP0 << 5) | RTMP3);   /* LDR x3, [x0, x1, LSL #3] */
	emit32(jit, 0x91000400u | (RTMP3 << 5) | RTMP3);                   /* ADD x3, x3, #1 */
	emit32(jit, 0xF8207800u | (RTMP1 << 16) | (RTMP0 << 5) | RTMP3);   /* STR x3, [x0, x1, LSL #3] */
	for (int i = 0; i < 3; ++i) {
		const int32_t off = (int32_t)((uint8_t *)count - (uint8_t *)to_count[i]);
		*to_count[i] = 0x14000000u | ((off >> 2) & 0x03FFFFFFu);   /* B count */
	}
	{   /* w0 still holds the masked flags word: bit 11 = SPCFLAG_JIT_FLUSH_REQUEST */
		const int32_t off = (int32_t)((uint8_t *)count - (uint8_t *)flush_tbnz);
		*flush_tbnz = 0x37000000u | (11u << 19) | (((off >> 2) & 0x3FFF) << 5) | RTMP0;
	}
	if (do_ram_first) {
		const int32_t rom_off = (int32_t)((uint8_t *)rom_probe - (uint8_t *)to_rom);
		*to_rom = 0x54000000u | (((rom_off >> 2) & 0x7FFFF) << 5) | 0x0u;   /* B.EQ rom_probe */
		const int32_t m_off = (int32_t)((uint8_t *)miss_range_count - (uint8_t *)ram_first_miss);
		*ram_first_miss = 0xB4000000u | (((m_off >> 2) & 0x7FFFF) << 5) | RTMP3; /* CBZ x3, miss_range_count */
	} else {
		const int32_t off = (int32_t)((uint8_t *)miss_range - (uint8_t *)to_range);
		*to_range = 0x54000000u | (((off >> 2) & 0x7FFFF) << 5) | range_cond;   /* B.NE or B.HS */
	}
	if (to_mask_or_flags) {
		cbz_x(to_mask_or_flags, miss_mask_or_flags, RTMP0, true);
	} else {
		cbz_x(to_mask, miss_mask, RTMP0, true);
		const int32_t off = (int32_t)((uint8_t *)miss_flags - (uint8_t *)to_flags);
		*to_flags = 0x35000000u | (((off >> 2) & 0x7FFFF) << 5) | RTMP0;  /* CBNZ w0 */
	}
	cbz_x(to_tag[0], miss_tag, RTMP3, false);
	if (to_tag[1]) cbz_x(to_tag[1], miss_tag, RTMP0, false);
	if (to_tag[2]) cbz_x(to_tag[2], miss_tag, RTMP3, false);
}
/* Stage 2: ROM targets [0x50000000, +span).  A RAM source compiled under XLATE counts its hits
 * in its own word (same instructions), so the RAM-to-ROM lift's gain stays visible. */
void emit_indirect_lookup(JitCompilerState &jit, uint32_t pc, bool lk, int charge, bool bclr_site)
{
#if !defined(PPC_JIT_STANDALONE_HARNESS)
	const bool xl_ram_src = s_xl_jit_emit && ns_xl_is_ram_pc(pc);
	/* #2927 C4 stage 4 + RAM bcctr: bclr and even-CTR bcctr sites may call the RAM-target stub. */
	const bool ram_tgt = bclr_site ? (!lk && jit_indirect_lookup_ram_tgt_site())
	                               : jit_indirect_lookup_ram_bcctr_site();
	const bool ram_bcctr = !bclr_site;
	const bool ram_first = xl_ram_src && ram_tgt && jit_indirect_lookup_ram_flat_enabled();
#else
	const bool xl_ram_src = false;
	const bool ram_tgt = false;
	const bool ram_bcctr = false;
	const bool ram_first = false;
	(void)bclr_site;
#endif
	const JitIlkTable rom = { 0x50000000u, jit_indirect_lookup_span(), &g_direct_rom[0],
	                          xl_ram_src ? &s_ilk_hits_xl_ram : &s_ilk_hits, &s_ilk_miss[0], false };
	emit_indirect_lookup_in(jit, pc, lk, charge, rom, ram_tgt, ram_bcctr, ram_first, !bclr_site);
}
/* Stage 3b: arena targets [0x68000000, 0x68100000) from an arena source (see the block above).
 * Stage 3c (`bcctr`): the same table and range, its own hit and miss words. */
void emit_indirect_lookup_arena(JitCompilerState &jit, uint32_t pc, bool lk, int charge, bool bcctr)
{
	const bool flat = jit_indirect_lookup_arena_flat_enabled();
	const JitIlkTable arena = {
		0x68000000u, JIT_DIRECT_ARENA_SIZE << 2,
		flat ? (const void *)&s_direct_arena_chain_block.chain_table[0] : (const void *)&g_direct_arena[0],
		flat ? (bcctr ? &s_direct_arena_chain_block.bcctr_hits : &s_direct_arena_chain_block.hits)
		     : (bcctr ? &s_ilk_arena_bcctr_hits : &s_ilk_arena_hits),
		bcctr ? &s_ilk_arena_bcctr_miss[0] : &s_ilk_arena_miss[0],
		flat
	};
	emit_indirect_lookup_in(jit, pc, lk, charge, arena, false, false, false, bcctr);
}
/* A taken-bclr site of kind JIT_ILK_ROM or JIT_ILK_ARENA: emit its probe and count the site. */
void emit_indirect_lookup_bclr(JitCompilerState &jit, uint32_t pc, int kind, int charge)
{
	if (kind == JIT_ILK_ARENA) {
		emit_indirect_lookup_arena(jit, pc, false, charge);
		s_ilk_arena_sites_bclr++;
	} else {
		emit_indirect_lookup(jit, pc, false, charge, true);
		s_ilk_sites_bclr++;
	}
}

/* Receipt: compile-time sites and dynamic hits/misses since start.  READY and exit. */
/* hits= is every hit; ram_src_hits= the part from RAM sources compiled under XLATE (the
 * RAM-to-ROM lift, 0 when it is off or XLATE never armed); ram_src_lift= its switch. */
extern "C" void ppc_jit_aarch64_indirect_lookup_report(const char *when)
{
	const int armed = jit_indirect_lookup_enabled() ? 1 : 0;
	const int lift = jit_indirect_lookup_ram_src_enabled() ? 1 : 0;
	fprintf(stderr, "[JIT-ILOOKUP] phase=%s armed=%d sites_bclr=%llu sites_bcctr=%llu "
	        "refused_xlate_ram_src=%llu hits=%llu ram_src_hits=%llu ram_src_lift=%d miss_range=%llu "
	        "miss_mask=%llu miss_flags=%llu "
	        "miss_flush=%llu miss_tag=%llu note=hits-are-not-in-READY-WORK-blocks\n", when,
	        armed, (unsigned long long)s_ilk_sites_bclr,
	        (unsigned long long)s_ilk_sites_bcctr, (unsigned long long)s_ilk_refused_xl_ram,
	        (unsigned long long)jit_ilk_hits_total(), (unsigned long long)s_ilk_hits_xl_ram, lift,
	        (unsigned long long)s_ilk_miss[JIT_ILK_MISS_RANGE],
	        (unsigned long long)s_ilk_miss[JIT_ILK_MISS_MASK],
	        (unsigned long long)s_ilk_miss[JIT_ILK_MISS_FLAGS],
	        (unsigned long long)s_ilk_miss[JIT_ILK_MISS_FLUSH],
	        (unsigned long long)s_ilk_miss[JIT_ILK_MISS_TAG]);
	/* #2927 C4 stage 3b sibling line: arena probe sites, hits, misses by reason, and arena bclr
	 * sites refused at compile time by first reason.  armed = both switches on. */
	const uint64_t *rf = s_ilk_arena_refused, *rc = s_ilk_arena_bcctr_refused;
	fprintf(stderr, "[JIT-ILOOKUP-ARENA] phase=%s armed=%d sites_bclr=%llu hits=%llu miss_range=%llu "
	        "miss_mask=%llu miss_flags=%llu miss_flush=%llu miss_tag=%llu refused_switch=%llu "
	        "refused_no_chain=%llu refused_icount_verify=%llu refused_dispatch_observer=%llu "
	        "refused_site_observer=%llu refused_vm_shadow=%llu refused_newclassic=%llu "
	        "refused_not_heavy=%llu refused_nk_gap=%llu bcctr_armed=%d sites_bcctr=%llu bcctr_hits=%llu "
	        "bcctr_miss_range=%llu bcctr_miss_mask=%llu bcctr_miss_flags=%llu bcctr_miss_flush=%llu "
	        "bcctr_miss_tag=%llu bcctr_refused_switch=%llu bcctr_refused_no_chain=%llu "
	        "bcctr_refused_icount_verify=%llu bcctr_refused_dispatch_observer=%llu "
	        "bcctr_refused_site_observer=%llu bcctr_refused_vm_shadow=%llu bcctr_refused_newclassic=%llu "
	        "bcctr_refused_not_heavy=%llu bcctr_refused_nk_gap=%llu "
	        "disp_opt=%d bcctr_ft_armed=%d bcctr_ft_sites=%llu "
	        "note=hits-are-not-in-READY-WORK-blocks\n", when,
	        (armed && jit_indirect_lookup_arena_enabled()) ? 1 : 0,
	        (unsigned long long)s_ilk_arena_sites_bclr, (unsigned long long)jit_ilk_arena_hits_total(),
	        (unsigned long long)s_ilk_arena_miss[JIT_ILK_MISS_RANGE],
	        (unsigned long long)s_ilk_arena_miss[JIT_ILK_MISS_MASK],
	        (unsigned long long)s_ilk_arena_miss[JIT_ILK_MISS_FLAGS],
	        (unsigned long long)s_ilk_arena_miss[JIT_ILK_MISS_FLUSH],
	        (unsigned long long)s_ilk_arena_miss[JIT_ILK_MISS_TAG],
	        (unsigned long long)rf[JIT_ILK_AREFUSE_SWITCH], (unsigned long long)rf[JIT_ILK_AREFUSE_NO_CHAIN],
	        (unsigned long long)rf[JIT_ILK_AREFUSE_ICOUNT_VERIFY],
	        (unsigned long long)rf[JIT_ILK_AREFUSE_DISPATCH_OBSERVER],
	        (unsigned long long)rf[JIT_ILK_AREFUSE_SITE_OBSERVER], (unsigned long long)rf[JIT_ILK_AREFUSE_VM_SHADOW],
	        (unsigned long long)rf[JIT_ILK_AREFUSE_NEWCLASSIC], (unsigned long long)rf[JIT_ILK_AREFUSE_NOT_HEAVY],
	        (unsigned long long)rf[JIT_ILK_AREFUSE_NK_GAP],
	        (armed && jit_indirect_lookup_arena_enabled() && jit_indirect_lookup_arena_bcctr_enabled()) ? 1 : 0,
	        (unsigned long long)s_ilk_arena_sites_bcctr, (unsigned long long)jit_ilk_arena_bcctr_hits_total(),
	        (unsigned long long)s_ilk_arena_bcctr_miss[JIT_ILK_MISS_RANGE],
	        (unsigned long long)s_ilk_arena_bcctr_miss[JIT_ILK_MISS_MASK],
	        (unsigned long long)s_ilk_arena_bcctr_miss[JIT_ILK_MISS_FLAGS],
	        (unsigned long long)s_ilk_arena_bcctr_miss[JIT_ILK_MISS_FLUSH],
	        (unsigned long long)s_ilk_arena_bcctr_miss[JIT_ILK_MISS_TAG],
	        (unsigned long long)rc[JIT_ILK_AREFUSE_SWITCH], (unsigned long long)rc[JIT_ILK_AREFUSE_NO_CHAIN],
	        (unsigned long long)rc[JIT_ILK_AREFUSE_ICOUNT_VERIFY],
	        (unsigned long long)rc[JIT_ILK_AREFUSE_DISPATCH_OBSERVER],
	        (unsigned long long)rc[JIT_ILK_AREFUSE_SITE_OBSERVER], (unsigned long long)rc[JIT_ILK_AREFUSE_VM_SHADOW],
	        (unsigned long long)rc[JIT_ILK_AREFUSE_NEWCLASSIC], (unsigned long long)rc[JIT_ILK_AREFUSE_NOT_HEAVY],
	        (unsigned long long)rc[JIT_ILK_AREFUSE_NK_GAP],
	        jit_arena_dispatch_opt_enabled() ? 1 : 0,
	        jit_arena_bcctr_ft_enabled() ? 1 : 0,
	        (unsigned long long)s_arena_bcctr_ft_sites);
#if !defined(PPC_JIT_STANDALONE_HARNESS)
	jit_ilk_ram_report(when);   /* #2927 C4 stage 4 sibling line */
#endif
	jit_host_ras_report(when);
	jit_ras_census_report(when);
}
/* HB suffix: the hits the heartbeat's blocks= no longer contains.  Empty when off. */
extern "C" int ppc_jit_aarch64_indirect_lookup_hb(char *buf, size_t n)
{
	if (s_ilk_enabled != 1 || !buf || n == 0)
		return 0;
	/* #2927 C4 stage 3b/3c: arena hits are not in blocks= either; ilk_arena_hits= is every arena
	 * probe hit (bclr + bcctr: the receipt splits them, the HB line only reads liveness) */
	/* #2927 C4 stage 4: RAM-target stub hits are in neither blocks= nor ilk_hits=; printed as
	 * ilk_ram_hits= only while the stub is laid, after the existing fields so a parser that knows
	 * only ilk_hits=/ilk_arena_hits= still reads them (ss-fastpath.py reads all three). */
	char ram[96] = "";
#if !defined(PPC_JIT_STANDALONE_HARNESS)
	/* #3218: ilk_ram_hits= stays the IR=1 count; the IR=0 arm's follow as ilk_ram_ir0_hits= while
	 * that arm is laid (ss-fastpath.py adds both). */
	if (s_ilk_ram_stub && s_ilk_ram_ir0_laid)
		snprintf(ram, sizeof ram, " ilk_ram_hits=%llu ilk_ram_ir0_hits=%llu", (unsigned long long)s_ilk_ram_hits,
		         (unsigned long long)s_ilk_ram_hits_ir0);
	else if (s_ilk_ram_stub)
		snprintf(ram, sizeof ram, " ilk_ram_hits=%llu", (unsigned long long)s_ilk_ram_hits);
#endif
	if (s_ilk_arena_enabled == 1)
		return snprintf(buf, n, " ilk_hits=%llu ilk_arena_hits=%llu%s(blocks=C-dispatches)",
		                (unsigned long long)jit_ilk_hits_total(),
		                (unsigned long long)(jit_ilk_arena_hits_total() + jit_ilk_arena_bcctr_hits_total()), ram);
	return snprintf(buf, n, " ilk_hits=%llu%s(blocks=C-dispatches)", (unsigned long long)jit_ilk_hits_total(), ram);
}

/* ---- [JIT-FASTPATH]: say in plain words when the dispatch fast path is off (#3110) ----
 * WHY (technical): every inline jump-cache probe (emit_indirect_lookup, the arena probes) loads
 * g_dispatch_observe_mask and returns to the C dispatcher while it is non-zero, so that an armed
 * observer still sees every block.  One env-armed diagnostic therefore turns the jump cache off
 * for the whole run and sends every dispatch down the cold observer path.  The only signs were
 * hits=0 and a large miss_mask= on the [JIT-ILOOKUP] exit lines, which nobody reads: the #3110
 * install baseline profiled that state for two days because the packaged runner armed
 * NS_M18_ATA_ACCESS_RING (then a block-PC tracker) on every boot.
 * WHY (plain): a run that is slow because a diagnostic is switched on must say so itself.
 * WHAT: a state word derived from probe counters only -- LIVE (hits outnumber mask misses), OFF
 * (mask misses outnumber hits), UNMEASURED (fewer than JIT_FASTPATH_MIN_PROBES probes, too few
 * to call) or DISABLED (NS_JIT_JUMP_CACHE=0).  The heartbeat judges the interval since the last
 * heartbeat check and appends ` fastpath=OFF(<bits>)` when it is off and a bit is still held; a
 * WARN line prints the first time and again whenever the set of held bits changes.  The check
 * runs more often than [HB] lines print (MEASURED: 121 off checks, 14 printed lines, one
 * 9.2.2 install), so off_checks= counts checks, not printed lines.  The exit line judges the
 * whole run.
 * What it does NOT establish: how much slower the run was (compare matched arms for that); that
 * a LIVE run had no observer armed for part of it; or anything about probes that miss for other
 * reasons (range, flags, flush, tag), which are normal traffic.  A boot's first seconds are OFF
 * by design while NS_DOBS_GUEST_TICKS holds the route (ppc-cpu.cpp), and say so by that name.
 * Runs on the CPU thread (the heartbeat and the exit report); reads counters, changes nothing. */
#define JIT_FASTPATH_MIN_PROBES 1000000ull
static const struct { uint64_t bit; const char *name; } s_jit_fastpath_bits[] = {
	{ NS_DOBS_IJIT, "IJIT" }, { NS_DOBS_IWIN, "IWIN" },
	{ NS_DOBS_JIT_VERIFY, "JIT_VERIFY" },
	{ NS_DOBS_FL_FETCH, "FL_FETCH" }, { NS_DOBS_Q7, "Q7" }, { NS_DOBS_CHAIN_LOG, "CHAIN_LOG" },
	{ NS_DOBS_SEED, "SEED" }, { NS_DOBS_SNAPSHOT, "SNAPSHOT" },
	{ NS_DOBS_BLOCK_OBS, "BLOCK_OBS" }, { NS_DOBS_PK, "PK" },
	{ NS_DOBS_BOMBPC, "BOMBPC" }, { NS_DOBS_MIXEDMODE, "MIXEDMODE" }, { NS_DOBS_XCUR, "XCUR" },
	{ NS_DOBS_PROBE68K, "PROBE68K" }, { NS_DOBS_NM_TRACE, "NM_TRACE" },
	{ NS_DOBS_JSRL, "JSRL" }, { NS_DOBS_FW, "FW" }, { NS_DOBS_DW, "DW" }, { NS_DOBS_VH, "VH" },
	{ NS_DOBS_VMCS, "VMCS" }, { NS_DOBS_BOOT_PHASE, "BOOT_PHASE" },
	{ NS_DOBS_IRING, "IRING" }, { NS_DOBS_ATA_ACCEPT, "ATA_ACCEPT" }, { NS_DOBS_RUNTIME_PC, "RUNTIME_PC" },
	{ NS_DOBS_PROBE_PC, "PROBE_PC" }, { NS_DOBS_JIT_PROFILE, "JIT_PROFILE" },
	{ NS_DOBS_ICOUNT_VERIFY, "ICOUNT_VERIFY" }, { NS_DOBS_GUEST_TICKS, "GUEST_TICKS" },
	{ NS_DOBS_WP4_EXT, "WP4_EXT" }, { NS_DOBS_WP4_PROGRAM, "WP4_PROGRAM" },
	{ NS_DOBS_WP4_DEC_FRAME, "WP4_DEC_FRAME" }, { NS_DOBS_FORCED, "FORCED" },
};
/* Names of the set bits, comma separated ("none" for zero); unknown bits print as hex. */
static void jit_fastpath_bit_names(uint64_t mask, char *buf, size_t n)
{
	size_t used = 0;
	if (!buf || n == 0) return;
	buf[0] = 0;
	for (size_t i = 0; i < sizeof s_jit_fastpath_bits / sizeof s_jit_fastpath_bits[0]; ++i) {
		if (!(mask & s_jit_fastpath_bits[i].bit)) continue;
		mask &= ~s_jit_fastpath_bits[i].bit;
		const int w = snprintf(buf + used, n - used, "%s%s", used ? "," : "", s_jit_fastpath_bits[i].name);
		if (w < 0 || (size_t)w >= n - used) return;
		used += (size_t)w;
	}
	if (mask)
		snprintf(buf + used, n - used, "%s0x%llx", used ? "," : "", (unsigned long long)mask);
	else if (!used)
		snprintf(buf, n, "none");
}
uint64_t jit_fastpath_hits(void)
{
	/* #2927 C4 stage 4: RAM-target stub hits are probe hits too (their mask misses are in
	 * ppc_jit_aarch64_ilk_miss_mask), so the LIVE/OFF comparison stays like for like. */
	return jit_ilk_hits_total() + jit_ilk_arena_hits_total() + jit_ilk_arena_bcctr_hits_total() + jit_ilk_ram_hits() + jit_host_ras_hits();
}
static const char *jit_fastpath_state(uint64_t hits, uint64_t miss_mask)
{
	if (s_ilk_enabled != 1) return "DISABLED";
	if (hits + miss_mask < JIT_FASTPATH_MIN_PROBES) return "UNMEASURED";
	return miss_mask > hits ? "OFF" : "LIVE";
}
#define JIT_FASTPATH_ADVICE "a dispatch observer is armed, so every JIT block returns to the C " \
	"dispatcher and the inline jump cache cannot hit; the guest runs slower than the product " \
	"does.  Do not use this run as a speed baseline.  Bit names: ns_dispatch_observe.h; see " \
	"SheepShaver/docs/DIAGNOSTICS.md \"JIT fast path\""
static uint64_t s_jit_fastpath_prev_hits = 0, s_jit_fastpath_prev_miss = 0;
static uint64_t s_jit_fastpath_warned_mask = 0, s_jit_fastpath_off_masks = 0, s_jit_fastpath_off_hbs = 0;
/* HB suffix, called right after ppc_jit_aarch64_indirect_lookup_hb.  Empty unless OFF. */
extern "C" int ppc_jit_aarch64_fastpath_hb(char *buf, size_t n)
{
	const uint64_t hits = jit_fastpath_hits(), miss = ppc_jit_aarch64_ilk_miss_mask();
	const uint64_t dh = hits - s_jit_fastpath_prev_hits, dm = miss - s_jit_fastpath_prev_miss;
	s_jit_fastpath_prev_hits = hits;
	s_jit_fastpath_prev_miss = miss;
	if (!buf || n == 0 || strcmp(jit_fastpath_state(dh, dm), "OFF") != 0)
		return 0;
	const uint64_t mask = __atomic_load_n(ns_dispatch_observe_mask_addr(), __ATOMIC_RELAXED);
	/* Mask already clear: the interval was held by a bit that has since been released (the
	 * boot's GUEST_TICKS route).  Nothing is holding it now, so say nothing.
	 * GUEST_TICKS alone: the route is held by design until the guest's Ticks producer is first
	 * reached (ppc-cpu.cpp), on every boot, so warning "not a speed baseline" there would cry
	 * wolf on healthy runs.  A producer that is never reached has its own bounded WARN
	 * ([GUEST-CLOCK] WARN latch-unfired), and the exit verdict still counts those misses. */
	if (mask == 0 || mask == NS_DOBS_GUEST_TICKS)
		return 0;
	char names[512];
	jit_fastpath_bit_names(mask, names, sizeof names);
	++s_jit_fastpath_off_hbs;
	s_jit_fastpath_off_masks |= mask;
	if (mask != 0 && mask != s_jit_fastpath_warned_mask) {
		s_jit_fastpath_warned_mask = mask;
		fprintf(stderr, "[JIT-FASTPATH] WARN state=OFF when=hb held=%s mask=0x%016llx "
		        "interval_probe_hits=%llu interval_probe_miss_mask=%llu: " JIT_FASTPATH_ADVICE "\n",
		        names, (unsigned long long)mask, (unsigned long long)dh, (unsigned long long)dm);
	}
	return snprintf(buf, n, " fastpath=OFF(%s)", names);
}
/* Whole-run verdict, printed at exit beside the [JIT-ILOOKUP] lines. */
extern "C" void ppc_jit_aarch64_fastpath_report(const char *when)
{
	const uint64_t hits = jit_fastpath_hits(), miss = ppc_jit_aarch64_ilk_miss_mask();
	const char *state = jit_fastpath_state(hits, miss);
	const uint64_t mask = __atomic_load_n(ns_dispatch_observe_mask_addr(), __ATOMIC_RELAXED);
	char now_names[512], seen_names[512];
	jit_fastpath_bit_names(mask, now_names, sizeof now_names);
	jit_fastpath_bit_names(s_jit_fastpath_off_masks, seen_names, sizeof seen_names);
	fprintf(stderr, "[JIT-FASTPATH] when=%s state=%s probe_hits=%llu probe_miss_mask=%llu "
	        "mask_miss_pct=%.1f held_now=%s held_while_off=%s off_checks=%llu%s%s\n",
	        when, state, (unsigned long long)hits, (unsigned long long)miss,
	        hits + miss ? 100.0 * (double)miss / (double)(hits + miss) : 0.0,
	        now_names, seen_names, (unsigned long long)s_jit_fastpath_off_hbs,
	        strcmp(state, "OFF") == 0 ? ": " : "",
	        strcmp(state, "OFF") == 0 ? JIT_FASTPATH_ADVICE : "");
}

/* NS_M18_PC_SAMPLE — nested-68k gpr(24) statistical sampler (Operation NewSheep).
 *
 * The chain-entry spcflags poll (emit_entry_spcflags_poll, below) is the ONE code
 * path that executes inside CHAINED codegen.execute blocks — the per-block
 * interrupt-safety poll. The outer DR-dispatcher block-entry hooks (r24-ring /
 * probe68k / NS_M18_NESTED_TRACE) never run inside a chain (block→block B's bypass
 * the C dispatcher), so they are BLIND to a nested-68k spin. Sampling gpr(24) (the
 * DR emulator's live 68k PC) here reaches inside the chain and pins the spin PC.
 *
 * When enabled we emit, at the top of every block's entry poll: a free-running
 * counter increment + power-of-2 decimation, and every DECIM-th entry a call to
 * ns_m18_pc_sample(gpr24, block_start_pc) (C side: ring + atexit histogram). The
 * call is safe here for the same reason emit_inline_interp_call is: at the chain
 * entry the prologue has run (SP 16-aligned) and no register-allocator state exists
 * yet; the BLR clobbers x0-x17/NZCV but preserves RSTATE(x20)/RMEMBASE(x19), and the
 * poll below reloads RTMP0. Default-OFF -> ZERO emitted code (byte-identical build).
 *
 * env NS_M18_PC_SAMPLE[=DECIM]: DECIM = power-of-2 decimation (default 256; =1 means
 * sample EVERY entry — used for the positive-control "is the hook blind?" check). */
#if !defined(PPC_JIT_STANDALONE_HARNESS)
/* E1d: arm the default-off census and sampler (first armed RAM-PC dispatch, CPU thread). */
#if !defined(PPC_JIT_STANDALONE_HARNESS)
int s_xl_seq_ext = -1;
uint64_t s_xl_seq_ext_runs = 0, s_xl_seq_ext_rmw_runs = 0,
         s_xl_seq_ext_update_runs = 0, s_xl_seq_ext_ops_saved = 0;
int s_seq_cold_count = 0;
size_t s_seq_cold_est_bytes = 0;
size_t s_seq_last_tail_bytes = 0, s_seq_last_tail_budget = 0;

static inline bool seq_span_decode(uint32_t op, uint32_t pc, SeqSpanItem &it)
{
	const uint32_t opc = op >> 26;
	const uint32_t ra = PPC_RA(op);
	if (ra == 0) return false;
	it = {};
	it.op = op;
	it.pc = pc;
	it.opc = opc;
	it.rd = PPC_RD(op);
	it.ra = ra;
	it.simm = (int32_t)(int16_t)(op & 0xffffu);
	switch (opc) {
	case 32: it.width = 4; it.is_store = false; it.is_update = false; return true; /* lwz */
	case 33: it.width = 4; it.is_store = false; it.is_update = true;  return true; /* lwzu */
	case 34: it.width = 1; it.is_store = false; it.is_update = false; return true; /* lbz */
	case 35: it.width = 1; it.is_store = false; it.is_update = true;  return true; /* lbzu */
	case 40: it.width = 2; it.is_store = false; it.is_update = false; return true; /* lhz */
	case 41: it.width = 2; it.is_store = false; it.is_update = true;  return true; /* lhzu */
	case 42: it.width = 2; it.is_store = false; it.is_update = false; it.sign_ext = true; return true; /* lha */
	case 43: it.width = 2; it.is_store = false; it.is_update = true;  it.sign_ext = true; return true; /* lhau */
	case 36: it.width = 4; it.is_store = true;  it.is_update = false; return true; /* stw */
	case 37: it.width = 4; it.is_store = true;  it.is_update = true;  return true; /* stwu */
	case 38: it.width = 1; it.is_store = true;  it.is_update = false; return true; /* stb */
	case 39: it.width = 1; it.is_store = true;  it.is_update = true;  return true; /* stbu */
	case 44: it.width = 2; it.is_store = true;  it.is_update = false; return true; /* sth */
	case 45: it.width = 2; it.is_store = true;  it.is_update = true;  return true; /* sthu */
	case 48: case 49: case 50: case 51:
	case 52: case 53: case 54: case 55:
		/* Scalar FP loads/stores: refuse when NS_JIT_SCALAR_FP_FAST=0, or when
		 * NS_FP_GATE / NS_VEC_GATE is armed (coalesce runs before compile_one's
		 * unavailable-gate check), or when NS_FP_TBSTORE_WATCH is armed so
		 * emit_fptb_native_note / decline hooks are never bypassed. */
		if (!jit_scalar_fp_fast_enabled()) return false;
		if (__builtin_expect(ns_vec_gate::any_enabled(), false)) return false;
		if (__builtin_expect(ns_fptb_force_interp != 0 || ns_fptb_hook_jit != 0 ||
		                     ns_fptb_tag_bridge != 0, false))
			return false;
		it.is_fp = true;
		it.is_store = (opc >= 52);
		it.is_update = ((opc & 1u) != 0);
		it.width = ((opc & 2u) != 0) ? 8u : 4u; /* lfd/lfdu/stfd/stfdu=8B, lfs/lfsu/stfs/stfsu=4B */
		return true;
	default: return false;
	}
}

/* Decode pure, non-flag-writing, non-memory integer ALU ops that can safely bridge gaps
 * between same-base loads/stores without touching base_ra, CR0, XER, or NZCV. */
static inline bool seq_span_decode_alu(uint32_t op, uint32_t pc, uint32_t base_ra, SeqSpanItem &it,
                                       bool allow_ext = false)
{
	const uint32_t opc = op >> 26;
	it = {};
	it.op = op;
	it.pc = pc;
	it.opc = opc;
	switch (opc) {
	case 14: /* addi rD, rA, simm (rA==0 -> li) */
		it.alu_kind = SEQ_ALU_ADDI;
		it.rd = PPC_RD(op);
		it.ra = PPC_RA(op);
		it.simm = (int32_t)(int16_t)(op & 0xffffu);
		return it.rd != base_ra;
	case 15: /* addis rD, rA, simm (rA==0 -> lis) */
		it.alu_kind = SEQ_ALU_ADDIS;
		it.rd = PPC_RD(op);
		it.ra = PPC_RA(op);
		it.simm = (int32_t)(int16_t)(op & 0xffffu);
		return it.rd != base_ra;
	case 21: /* rlwinm rA, rS, SH, MB, ME (Rc=0 only; gated by allow_ext) */
		if (!allow_ext || (op & 1u) != 0) return false;
		it.alu_kind = SEQ_ALU_RLWINM;
		it.rd = PPC_RA(op);
		it.ra = PPC_RS(op);
		return it.rd != base_ra;
	case 24: /* ori rA, rS, uimm */
	case 25: /* oris rA, rS, uimm */
	case 26: /* xori rA, rS, uimm */
	case 27: /* xoris rA, rS, uimm */
		it.alu_kind = (opc == 24) ? SEQ_ALU_ORI : (opc == 25) ? SEQ_ALU_ORIS :
		              (opc == 26) ? SEQ_ALU_XORI : SEQ_ALU_XORIS;
		it.rd = PPC_RA(op); /* destination is rA */
		it.ra = PPC_RS(op); /* source is rS */
		it.simm = (int32_t)(op & 0xffffu);
		return it.rd != base_ra;
	case 31: {
		if ((op & 1u) != 0) return false; /* Rc=1 writes CR0 */
		const uint32_t xo = (op >> 1) & 0x3ffu;
		switch (xo) {
		case 266: /* add rD, rA, rB (OE=0 because xo=266, not 778) */
			it.alu_kind = SEQ_ALU_ADD;
			it.rd = PPC_RD(op); it.ra = PPC_RA(op); it.rb = PPC_RB(op);
			return it.rd != base_ra;
		case 40:  /* subf rD, rA, rB (OE=0; computes rB - rA) */
			it.alu_kind = SEQ_ALU_SUBF;
			it.rd = PPC_RD(op); it.ra = PPC_RA(op); it.rb = PPC_RB(op);
			return it.rd != base_ra;
		case 28:  /* and rA, rS, rB */
		case 444: /* or rA, rS, rB */
		case 316: /* xor rA, rS, rB */
			it.alu_kind = (xo == 28) ? SEQ_ALU_AND : (xo == 444) ? SEQ_ALU_OR : SEQ_ALU_XOR;
			it.rd = PPC_RA(op); it.ra = PPC_RS(op); it.rb = PPC_RB(op);
			return it.rd != base_ra;
		default:
			return false;
		}
	}
	default:
		return false;
	}
}

static inline bool seq_span_alu_reads_reg(const SeqSpanItem &it, uint32_t reg)
{
	switch (it.alu_kind) {
	case SEQ_ALU_ADDI:
	case SEQ_ALU_ADDIS:
		return it.ra != 0 && it.ra == reg;
	case SEQ_ALU_ORI:
	case SEQ_ALU_ORIS:
	case SEQ_ALU_XORI:
	case SEQ_ALU_XORIS:
	case SEQ_ALU_RLWINM:
		return it.ra == reg;
	case SEQ_ALU_ADD:
	case SEQ_ALU_SUBF:
	case SEQ_ALU_AND:
	case SEQ_ALU_OR:
	case SEQ_ALU_XOR:
		return it.ra == reg || it.rb == reg;
	default:
		return true;
	}
}

/* Emit a bridged pure ALU op using only RTMP1/RTMP2/RTMP3 (preserving X10/RSHADOW_BASE,
 * hA, RA cache layout, and hardware NZCV).  If flush_for_later_mem is true (on keep: before
 * a subsequent memory op that could slow-exit), also stores dirty cached hD to RSTATE. */
static void emit_seq_span_alu(JitCompilerState &jit, const SeqSpanItem &it, bool flush_for_later_mem, bool direct_dst = false)
{
	if (it.op == 0x60000000u) /* nop (ori 0,0,0) */
		return;
	auto read_gpr_to = [&](uint32_t ppc_r, int tmp_reg) -> int {
		int h = ra_ppc_to_host[ppc_r];
		if (h >= 0) return h;
		a64_ldr_w_imm(jit.emit, tmp_reg, RSTATE, PPCR_GPR(ppc_r));
		return tmp_reg;
	};
	const int hD = ra_ppc_to_host[it.rd];
	const int dst = (direct_dst && hD >= 0) ? hD : RTMP1;
	switch (it.alu_kind) {
	case SEQ_ALU_ADDI:
		if (it.ra == 0) {
			emit_load_imm32(jit, dst, it.simm);
		} else {
			int hs = read_gpr_to(it.ra, RTMP1);
			emit_add_imm32(jit, dst, hs, it.simm);
		}
		break;
	case SEQ_ALU_ADDIS: {
		const int32_t imm = (int32_t)((uint32_t)it.simm << 16);
		if (it.ra == 0) {
			emit_load_imm32(jit, dst, imm);
		} else {
			int hs = read_gpr_to(it.ra, RTMP1);
			emit_add_imm32(jit, dst, hs, imm);
		}
		break;
	}
	case SEQ_ALU_ORI:
	case SEQ_ALU_ORIS:
	case SEQ_ALU_XORI:
	case SEQ_ALU_XORIS: {
		int hs = read_gpr_to(it.ra, RTMP1);
		const uint32_t uimm = (it.alu_kind == SEQ_ALU_ORIS || it.alu_kind == SEQ_ALU_XORIS)
			? ((uint32_t)(it.simm & 0xffff) << 16) : (uint32_t)(it.simm & 0xffff);
		if (uimm == 0u) {
			if (hs != dst) a64_mov_reg(jit.emit, dst, hs);
		} else {
			emit_load_imm32(jit, RTMP2, (int32_t)uimm);
			const uint32_t base_op = (it.alu_kind == SEQ_ALU_ORI || it.alu_kind == SEQ_ALU_ORIS)
				? 0x2A000000u : 0x4A000000u; /* ORR / EOR */
			emit32(jit, base_op | ((uint32_t)RTMP2 << 16) | ((uint32_t)hs << 5) | (uint32_t)dst);
		}
		break;
	}
	case SEQ_ALU_RLWINM: {
		const uint32_t sh = (it.op >> 11) & 0x1Fu;
		const uint32_t mb = (it.op >> 6) & 0x1Fu;
		const uint32_t me = (it.op >> 1) & 0x1Fu;
		int hs = read_gpr_to(it.ra, RTMP1);
		if (sh == 0 && mb == 0 && me == 31) {
			if (dst != hs) a64_mov_reg(jit.emit, dst, hs);
		} else if (me == 31 && (((32u - sh) & 31u) + (32u - mb) <= 32u)) {
			const uint32_t lsb = (32u - sh) & 31u;
			const uint32_t w = 32u - mb;
			emit32(jit, 0x53000000u | (lsb << 16) | ((lsb + w - 1u) << 10) | ((uint32_t)hs << 5) | (uint32_t)dst); /* UBFX */
		} else if (sh >= 1 && sh <= 31 && mb <= me && me == 31u - sh) {
			const uint32_t immr = 32u - sh;
			const uint32_t imms = me - mb;
			emit32(jit, 0x53000000u | (immr << 16) | (imms << 10) | ((uint32_t)hs << 5) | (uint32_t)dst); /* UBFIZ */
		} else {
			uint32_t mask = 0;
			if (mb <= me) {
				for (uint32_t i = mb; i <= me; ++i) mask |= (0x80000000u >> i);
			} else {
				for (uint32_t i = 0; i <= me; ++i) mask |= (0x80000000u >> i);
				for (uint32_t i = mb; i <= 31; ++i) mask |= (0x80000000u >> i);
			}
			int and_src = hs;
			if (sh != 0) {
				const uint32_t ror_amt = (32u - sh) & 0x1Fu;
				emit32(jit, 0x13800000u | ((uint32_t)hs << 16) | (ror_amt << 10) | ((uint32_t)hs << 5) | RTMP1); /* EXTR */
				and_src = RTMP1;
			}
			emit_load_imm32(jit, RTMP2, (int32_t)mask);
			emit32(jit, 0x0A000000u | ((uint32_t)RTMP2 << 16) | ((uint32_t)and_src << 5) | (uint32_t)dst); /* AND */
		}
		break;
	}
	case SEQ_ALU_ADD:
	case SEQ_ALU_SUBF:
	case SEQ_ALU_AND:
	case SEQ_ALU_OR:
	case SEQ_ALU_XOR: {
		int h1 = read_gpr_to(it.ra, RTMP1);
		int h2 = read_gpr_to(it.rb, RTMP2);
		if (it.alu_kind == SEQ_ALU_ADD)
			emit32(jit, 0x0B000000u | ((uint32_t)h2 << 16) | ((uint32_t)h1 << 5) | (uint32_t)dst);
		else if (it.alu_kind == SEQ_ALU_SUBF)
			/* PPC subf rD, rA, rB = rB - rA -> SUB Wdst, h2(rB), h1(rA) */
			emit32(jit, 0x4B000000u | ((uint32_t)h1 << 16) | ((uint32_t)h2 << 5) | (uint32_t)dst);
		else if (it.alu_kind == SEQ_ALU_AND)
			emit32(jit, 0x0A000000u | ((uint32_t)h2 << 16) | ((uint32_t)h1 << 5) | (uint32_t)dst);
		else if (it.alu_kind == SEQ_ALU_OR)
			emit32(jit, 0x2A000000u | ((uint32_t)h2 << 16) | ((uint32_t)h1 << 5) | (uint32_t)dst);
		else
			emit32(jit, 0x4A000000u | ((uint32_t)h2 << 16) | ((uint32_t)h1 << 5) | (uint32_t)dst);
		break;
	}
	default:
		return;
	}
	if (hD >= 0) {
		if (dst != hD)
			a64_mov_reg(jit.emit, hD, dst);
		if (flush_for_later_mem)
			a64_str_w_imm(jit.emit, hD, RSTATE, PPCR_GPR(it.rd));
	} else {
		a64_str_w_imm(jit.emit, dst, RSTATE, PPCR_GPR(it.rd));
	}
}


static bool seq_span_skip_env_armed(void)
{
	static int cached = -1;
	if (__builtin_expect(cached < 0, 0)) {
		const char *eo = getenv("NS_JIT_SKIP_OPC");
		const char *ex = getenv("NS_JIT_SKIP_XO");
		cached = ((eo && *eo) || (ex && *ex)) ? 1 : 0;
	}
	return cached != 0;
}

struct SeqSpanColdEntry {
	SeqSpanItem run[32];
	int run_len;
	uint32_t ra;
	int hA;
	bool ext;
	uint32_t saved_xl_op;
	uint32_t saved_xl_pc;
	int saved_icount;
	uint8_t r24_state;
	bool cur_cold_flush;
	bool arena_pin_active;
	bool vscr_sat_qc_armed;
	bool msr_hoisted;
	bool tlb_ld_hoisted;
	bool tlb_st_hoisted;
	int8_t sl_cur_ctr_host;
	int ra_map[32];
	int ra_host_map[RA_NUM_REGS];
	bool ra_dirty_map[RA_NUM_REGS];
	int fp_map[32];
	int vr_map[32];
	ra_vec_kind_t vec_kind[RA_VEC_NUM_REGS];
	int vec_host_map[RA_VEC_NUM_REGS];
	bool vec_dirty[RA_VEC_NUM_REGS];
	uint32_t *hot_start;
	uint32_t *stage6_straddle_br;
	uint32_t *to_keep[2];
	uint32_t *keep_beq[2];
	uint32_t *hot_done;
};
static const int SEQ_COLD_MAX = 16;
static SeqSpanColdEntry s_seq_cold[SEQ_COLD_MAX];

static void emit_seq_span_keep_body(JitCompilerState &jit,
	const SeqSpanItem *out_run, int run_len, uint32_t ra, int hA, bool ext,
	uint32_t saved_xl_op, uint32_t saved_xl_pc, int saved_icount,
	uint32_t *stage6_straddle_br, uint32_t *to_keep0, uint32_t *to_keep1,
	uint32_t *keep_beq0, uint32_t *keep_beq1)
{
	uint32_t *keep_from_miss = jit.emit.code_ptr;
	if (__builtin_expect(s_xl_seq_coalesce_mutant != SEQ_COAL_MUT_DROP_KEEP_NZCV, 1))
		emit32(jit, 0xD51B4200u | RSHADOW_NZCV); /* MSR NZCV, X9 (restore before fallback) */
	uint32_t *keep = jit.emit.code_ptr;
	if (stage6_straddle_br)
		*stage6_straddle_br |= (((uint32_t)(keep - stage6_straddle_br)) & 0x7ffffu) << 5;
	if (to_keep0) {
		const ptrdiff_t d = keep - to_keep0;
		if (d < -8192 || d >= 8192) abort();
		*to_keep0 |= (((uint32_t)d) & 0x3fffu) << 5;
	}
	if (to_keep1)
		*to_keep1 |= (((uint32_t)(keep - to_keep1)) & 0x7ffffu) << 5;
	if (keep_beq0)
		*keep_beq0 |= (((uint32_t)(keep_from_miss - keep_beq0)) & 0x7ffffu) << 5;
	if (keep_beq1)
		*keep_beq1 |= (((uint32_t)(keep_from_miss - keep_beq1)) & 0x7ffffu) << 5;
	const uint32_t prev_xl_op = s_xl_cur_op;
	const uint32_t prev_xl_pc = s_xl_cur_pc;
	const int prev_icount = jit_icount_pos;
	for (int k = 0; k < run_len; ++k) {
		const SeqSpanItem &it = out_run[k];
		if (it.alu_kind != SEQ_ALU_NONE) {
			/* Flush cached hD to RSTATE because out_run[run_len-1] is always a later mem op. */
			emit_seq_span_alu(jit, it, true, ext);
			continue;
		}
		jit_mmio_source_scope mmio_source_scope(it.pc);
		/* Advance per-insn XLATE/icount metadata so any slow exit on k >= 1
		 * re-executes out_run[k] (not out_run[0]) with accurate icount. */
		s_xl_cur_op = it.op;
		s_xl_cur_pc = it.pc;
		jit_icount_pos = saved_icount + k;
		emit_add_imm32(jit, RTMP0, hA, it.simm);
		if (it.is_fp) {
			if (!it.is_store) {
				int hF = ra_fp_ppc_to_host[it.rd];
				if (it.width == 8) {
					emit_guest_ldr_x_rev(jit, RTMP1, RTMP0);
					if (hF >= 0) {
						emit32(jit, 0x9E670000u | (RTMP1 << 5) | (uint32_t)hF);
						if (k + 1 < run_len)
							emit32(jit, 0xF9000000u | ((PPCR_FPR(it.rd) / 8u) << 10) | (RSTATE << 5) | RTMP1);
					} else {
						emit32(jit, 0xF9000000u | ((PPCR_FPR(it.rd) / 8u) << 10) | (RSTATE << 5) | RTMP1);
					}
				} else {
					emit_guest_ldr_w_rev(jit, RTMP1, RTMP0);
					if (hF >= 0) {
						emit_fp_load_single_convert(jit, hF);
						if (k + 1 < run_len)
							emit_store_fpr_raw(jit, hF, (int)it.rd);
					} else {
						emit_fp_load_single_convert(jit, 0);
						emit_store_fpr_raw(jit, 0, (int)it.rd);
					}
				}
			} else {
				int hS = ra_fp_ppc_to_host[it.rd];
				if (it.width == 8) {
					if (hS >= 0) emit32(jit, 0x9E660000u | ((uint32_t)hS << 5) | RTMP1);
					else emit32(jit, 0xF9400000u | ((PPCR_FPR(it.rd) / 8u) << 10) | (RSTATE << 5) | RTMP1);
					emit32(jit, 0xDAC00C00u | (RTMP1 << 5) | RTMP1);
					emit_guest_str_x(jit, RTMP1, RTMP0);
				} else {
					if (hS >= 0) {
						emit_fp_store_single_convert(jit, hS);
					} else {
						emit_load_fpr_raw(jit, 0, (int)it.rd);
						emit_fp_store_single_convert(jit, 0);
					}
					emit32(jit, 0x5AC00800u | (RTMP1 << 5) | RTMP1);
					emit_guest_str_w(jit, RTMP1, RTMP0);
				}
			}
			if (ext && it.is_update) {
				if (it.simm != 0)
					emit_add_imm32(jit, hA, hA, it.simm);
				if (k + 1 < run_len)
					a64_str_w_imm(jit.emit, hA, RSTATE, PPCR_GPR(ra));
			}
			continue;
		}
		if (!it.is_store) {
			if (it.width == 4) {
				emit_guest_ldr_w_rev(jit, RTMP1, RTMP0);
			} else if (it.width == 2) {
				emit_guest_ldrh_rev(jit, RTMP1, RTMP0);
				if (it.sign_ext) emit32(jit, 0x13003C00u | (RTMP1 << 5) | RTMP1);
			} else {
				emit_guest_ldrb(jit, RTMP1, RTMP0);
			}
			int hR = ra_ppc_to_host[it.rd];
			if (hR >= 0) {
				a64_mov_reg(jit.emit, hR, RTMP1);
				/* Flush to RSTATE before k+1 can take a slow exit to the interpreter. */
				if (k + 1 < run_len)
					a64_str_w_imm(jit.emit, hR, RSTATE, PPCR_GPR(it.rd));
			} else {
				a64_str_w_imm(jit.emit, RTMP1, RSTATE, PPCR_GPR(it.rd));
			}
		} else {
			int hR = ra_ppc_to_host[it.rd];
			if (hR >= 0) {
				if (it.width == 4) emit32(jit, 0x5AC00800u | (hR << 5) | RTMP1);
				else if (it.width == 2) emit32(jit, 0x5AC00400u | (hR << 5) | RTMP1);
				else a64_mov_reg(jit.emit, RTMP1, hR);
			} else {
				a64_ldr_w_imm(jit.emit, RTMP1, RSTATE, PPCR_GPR(it.rd));
				if (it.width == 4) emit32(jit, 0x5AC00800u | (RTMP1 << 5) | RTMP1);
				else if (it.width == 2) emit32(jit, 0x5AC00400u | (RTMP1 << 5) | RTMP1);
			}
			if (it.width == 4) emit_guest_str_w(jit, RTMP1, RTMP0);
			else if (it.width == 2) emit_guest_strh(jit, RTMP1, RTMP0);
			else emit_guest_strb(jit, RTMP1, RTMP0);
		}
		if (ext && it.is_update) {
			if (it.simm != 0)
				emit_add_imm32(jit, hA, hA, it.simm);
			if (k + 1 < run_len)
				a64_str_w_imm(jit.emit, hA, RSTATE, PPCR_GPR(ra));
		}
	}
	s_xl_cur_op = prev_xl_op;
	s_xl_cur_pc = prev_xl_pc;
	jit_icount_pos = prev_icount;
	(void)saved_xl_op; (void)saved_xl_pc;
}

uint32_t *seq_cold_first_hot_start(void)
{
	return (s_seq_cold_count > 0) ? s_seq_cold[0].hot_start : NULL;
}

void emit_seq_span_cold_tails(JitCompilerState &jit)
{
	s_seq_last_tail_budget = s_seq_cold_est_bytes;
	s_seq_last_tail_bytes = 0;
	if (s_seq_cold_count == 0)
		return;
	const uint32_t *tail_start = jit.emit.code_ptr;
	const bool saved_active = s_xl_cold_active;
	const bool saved_flushed = s_xl_cur_flushed;
	const bool saved_cold_flush = s_xl_cur_cold_flush;
	const bool saved_arena_pin = s_arena_pin_active;
	const bool saved_vscr_qc = s_vscr_sat_qc_armed;
	const bool saved_msr_hoist = s_xl_msr_hoisted;
	const bool saved_tlb_ld_hoist = s_xl_tlb_ld_hoisted;
	const bool saved_tlb_st_hoist = s_xl_tlb_st_hoisted;
	const int8_t saved_sl_ctr = s_sl_cur_ctr_host;
	const uint8_t saved_r24 = gs_r24_save();
	int saved_ra[32], saved_ra_host[RA_NUM_REGS];
	bool saved_dirty[RA_NUM_REGS];
	int saved_fp[32], saved_vr[32], saved_vec_host[RA_VEC_NUM_REGS];
	ra_vec_kind_t saved_vec_kind[RA_VEC_NUM_REGS];
	bool saved_vec_dirty[RA_VEC_NUM_REGS];
	memcpy(saved_ra, ra_ppc_to_host, sizeof(saved_ra));
	memcpy(saved_ra_host, ra_host_to_ppc, sizeof(saved_ra_host));
	memcpy(saved_dirty, ra_dirty, sizeof(saved_dirty));
	memcpy(saved_fp, ra_fp_ppc_to_host, sizeof(saved_fp));
	memcpy(saved_vr, ra_vr_ppc_to_host, sizeof(saved_vr));
	memcpy(saved_vec_kind, ra_vec_kind, sizeof(saved_vec_kind));
	memcpy(saved_vec_host, ra_vec_host_to_ppc, sizeof(saved_vec_host));
	memcpy(saved_vec_dirty, ra_vec_dirty, sizeof(saved_vec_dirty));
	s_xl_cold_active = false;
	s_xl_cur_flushed = true;
	for (int idx = 0; idx < s_seq_cold_count; ++idx) {
		SeqSpanColdEntry &ce = s_seq_cold[idx];
		gs_r24_set(jit, ce.r24_state);
		s_xl_cur_cold_flush = ce.cur_cold_flush;
		s_arena_pin_active = ce.arena_pin_active;
		s_vscr_sat_qc_armed = ce.vscr_sat_qc_armed;
		s_xl_msr_hoisted = ce.msr_hoisted;
		s_xl_tlb_ld_hoisted = ce.tlb_ld_hoisted;
		s_xl_tlb_st_hoisted = ce.tlb_st_hoisted;
		s_sl_cur_ctr_host = ce.sl_cur_ctr_host;
		memcpy(ra_ppc_to_host, ce.ra_map, sizeof(ce.ra_map));
		memcpy(ra_host_to_ppc, ce.ra_host_map, sizeof(ce.ra_host_map));
		memcpy(ra_dirty, ce.ra_dirty_map, sizeof(ce.ra_dirty_map));
		memcpy(ra_fp_ppc_to_host, ce.fp_map, sizeof(ce.fp_map));
		memcpy(ra_vr_ppc_to_host, ce.vr_map, sizeof(ce.vr_map));
		memcpy(ra_vec_kind, ce.vec_kind, sizeof(ce.vec_kind));
		memcpy(ra_vec_host_to_ppc, ce.vec_host_map, sizeof(ce.vec_host_map));
		memcpy(ra_vec_dirty, ce.vec_dirty, sizeof(ce.vec_dirty));
		emit_seq_span_keep_body(jit,
			ce.run, ce.run_len, ce.ra, ce.hA, ce.ext,
			ce.saved_xl_op, ce.saved_xl_pc, ce.saved_icount,
			ce.stage6_straddle_br, ce.to_keep[0], ce.to_keep[1],
			ce.keep_beq[0], ce.keep_beq[1]);
		int32_t ret_off = (int32_t)(ce.hot_done - jit.emit.code_ptr);
		emit32(jit, 0x14000000u | ((uint32_t)ret_off & 0x03ffffffu)); /* B hot_done */
	}
	memcpy(ra_ppc_to_host, saved_ra, sizeof(saved_ra));
	memcpy(ra_host_to_ppc, saved_ra_host, sizeof(saved_ra_host));
	memcpy(ra_dirty, saved_dirty, sizeof(saved_dirty));
	memcpy(ra_fp_ppc_to_host, saved_fp, sizeof(saved_fp));
	memcpy(ra_vr_ppc_to_host, saved_vr, sizeof(saved_vr));
	memcpy(ra_vec_kind, saved_vec_kind, sizeof(saved_vec_kind));
	memcpy(ra_vec_host_to_ppc, saved_vec_host, sizeof(saved_vec_host));
	memcpy(ra_vec_dirty, saved_vec_dirty, sizeof(saved_vec_dirty));
	gs_r24_restore(jit, saved_r24);
	s_sl_cur_ctr_host = saved_sl_ctr;
	s_xl_tlb_st_hoisted = saved_tlb_st_hoist;
	s_xl_tlb_ld_hoisted = saved_tlb_ld_hoist;
	s_xl_msr_hoisted = saved_msr_hoist;
	s_vscr_sat_qc_armed = saved_vscr_qc;
	s_arena_pin_active = saved_arena_pin;
	s_xl_cur_cold_flush = saved_cold_flush;
	s_xl_cur_flushed = saved_flushed;
	s_xl_cold_active = saved_active;
	s_seq_cold_count = 0;
	s_seq_last_tail_bytes = (size_t)(jit.emit.code_ptr - tail_start) * sizeof(*tail_start);
	s_seq_cold_est_bytes = 0;
}

/* Methodology inspired by Tony Samaritano (https://github.com/tonysamaritano/doom-cpu); no code was copied. */
int try_emit_seq_span_coalesce(JitCompilerState &jit, 
	uint32_t op0, uint32_t cur_pc, int cur_i, int max_insns, int max_insns_cap, int cur_n_compiled,
	const uint8_t *ram, size_t ramsize, SeqSpanItem *out_run)
{
	if (!s_xl_jit_emit || !ns_xl_fast_hit_enabled() || !jit_seq_span_coalesce_enabled() ||
	    !s_xl_cur_flushed)
		return 0;
	if (s_xl_msr_hoist_test_clobber_mid && cur_i == 0)
		return 0;
	const bool ext = jit_seq_span_ext_enabled();
	SeqSpanItem it0 = {};
	if (!seq_span_decode(op0, cur_pc, it0) || (!ext && it0.is_update))
		return 0;
	if (!it0.is_store && !it0.is_fp && it0.rd == it0.ra)
		return 0;
	const bool lanes = jit_xlate_multi_lanes_refused(it0.is_store) ||
	                   seq_span_skip_env_armed() ||
	                   jit_pointer_chase_armed;
	if (lanes) {
		++s_xl_seq_refused;
		return 0;
	}
	const uint32_t ra = it0.ra;
	const bool is_store = it0.is_store;
	bool any_store = it0.is_store;
	bool any_load = !it0.is_store;
	int64_t running_base_disp = it0.is_update ? (int64_t)it0.simm : 0;
	it0.eff_disp = it0.simm;
	int64_t d_min = it0.eff_disp;
	int64_t d_max_end = (int64_t)it0.eff_disp + (int64_t)it0.width;
	out_run[0] = it0;
	int run_len = 1;
	int last_mem_idx = 0;
	int mem_count = 1;
	int alu_gap = 0, alu_total = 0;
	bool has_update = it0.is_update;
	/* Bound run length when deferred hot/cold sites are already pending so the keep:
	 * per-op fallback loop cannot overshoot TBZ imm14 (+/-32 KiB) headroom. */
	const int max_run = (s_xl_cold_count > 0 || s_seq_cold_count > 0 || s_arena_bcctr_cold_n > 0) ? 16 : 32;
	for (int k = 1; k < max_run; ++k) {
		if (cur_i + k >= max_insns) break;
		if (insn_count + k > PPC_JIT_AARCH64_MAX_BLOCK_INSNS) break;
		if (max_insns_cap > 0 && cur_n_compiled + k >= max_insns_cap) break;
		const uint32_t npc = cur_pc + (uint32_t)k * 4u;
		if (s_xl_fetch_page != 0xffffffffu && (npc & 0xfffff000u) != s_xl_fetch_page) break;
		const uint8_t *p = jit_fetch_ptr(npc, ram, ramsize);
		if (!p) break;
		const uint32_t nop = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
		                     ((uint32_t)p[2] << 8) | p[3];
		if (nop == 0u) break;
		if (seq_span_pc_has_observer(npc, nop)) break;
		SeqSpanItem itk = {};
		if (seq_span_decode(nop, npc, itk) && itk.ra == ra) {
			const bool mut_sal = (__builtin_expect(s_xl_seq_coalesce_mutant == SEQ_COAL_MUT_STORE_AFTER_LOAD, 0) &&
			                      !is_store && itk.is_store && !itk.is_update);
			const bool store_ok = (itk.is_store == is_store) || mut_sal ||
			                      (ext && (!itk.is_store || !jit_xlate_multi_lanes_refused(true)));
			if (!store_ok) break;
			if (!itk.is_store && !itk.is_fp && itk.rd == ra) break;
			/* Storing rA itself after an earlier update in the run would see stale pre-update hA. */
			if (ext && running_base_disp != 0 && itk.is_store && !itk.is_fp && itk.rd == ra) break;
			const int64_t eff = running_base_disp + (int64_t)itk.simm;
			const int64_t next_base_disp = running_base_disp + (itk.is_update ? (int64_t)itk.simm : 0);
			if (eff < INT32_MIN || eff > INT32_MAX ||
			    next_base_disp < INT32_MIN || next_base_disp > INT32_MAX)
				break;
			const int64_t nd_min = (eff < d_min) ? eff : d_min;
			const int64_t nd_max_end = (eff + (int64_t)itk.width > d_max_end)
			                           ? (eff + (int64_t)itk.width) : d_max_end;
			const int64_t nspan = nd_max_end - nd_min;
			if (nspan <= 0 || nspan > 0x80) break;
			itk.eff_disp = (int32_t)eff;
			out_run[run_len++] = itk;
			last_mem_idx = run_len - 1;
			++mem_count;
			alu_gap = 0;
			d_min = nd_min;
			d_max_end = nd_max_end;
			if (itk.is_store) any_store = true;
			else any_load = true;
			if (itk.is_update) {
				has_update = true;
				running_base_disp = next_base_disp;
				if (!ext) break;
			}
		} else if (alu_gap < 2 && alu_total < 4 && seq_span_decode_alu(nop, npc, ra, itk, ext)) {
			if (ext && running_base_disp != 0 && seq_span_alu_reads_reg(itk, ra))
				break;
			out_run[run_len++] = itk;
			++alu_gap;
			++alu_total;
		} else {
			break;
		}
	}
	/* Trim any trailing bridged ALU ops after the final memory op. */
	run_len = last_mem_idx + 1;
	if (mem_count < 2) return 0;
	int alu_count = run_len - mem_count;
	const uint32_t span = (uint32_t)(d_max_end - d_min);
	if (ns_xl_overlay_forced_slow(RTMP0, span)) {
		++s_xl_seq_refused;
		return 0;
	}
	/* Deferred keep bodies disable XLATE deferral. Each wide access can
	 * emit both an inline translation miss and an inline wrap exit with
	 * the same dirty snapshot, plus address, access and guard code. */
	const uint32_t dirty = s_xl_cur_cold_flush ? xl_count_dirty_nonpinned_regs(s_arena_pin_active) : 0u;
	const size_t slow = xl_wrap_slow_cold_entry_max_bytes(jit, s_arena_pin_active,
	    s_r1r2_pin_active, true, dirty, s_sl_cur_ctr_host >= 0, s_vscr_sat_qc_armed);
	/* Allow 64 words for the fast lookup, guards, calls and register moves.
	 * Inlining legacy routing instead of calling its stub needs extra room. */
	const size_t routing = ns_xl_ool_legacy_enabled() && s_xl_legacy_stub ? 256u : 512u;
	const size_t seq_cold_est = (size_t)run_len * (2u * slow + routing) + 64u;
	/* Refusing deferral alone can put a long keep body inline in front of
	 * earlier TBZ targets. Decline the fusion before emitting either arm. */
	if (xl_or_seq_first_hot_start() && !xl_cold_fits(jit, seq_cold_est)) {
		++s_xl_seq_refused;
		return 0;
	}

	emit_flush_live_ca(jit);
	if (lazy_cr0_valid) {
		for (int k = 0; k < run_len; ++k) {
			if (out_run[k].alu_kind != SEQ_ALU_NONE || (!out_run[k].is_store && !out_run[k].is_fp)) {
				int hR = ra_ppc_to_host[out_run[k].rd];
				if (hR >= 0 && hR == lazy_cr0_reg) { emit_materialize_cr0(jit); break; }
			}
		}
		if (has_update && lazy_cr0_valid) {
			int hA0 = ra_ppc_to_host[ra];
			if (hA0 >= 0 && hA0 == lazy_cr0_reg) emit_materialize_cr0(jit);
		}
	}
	int hA = ra_load(jit, ra);
	if (any_load) {
		uint32_t fp_load_mask = 0;
		uint32_t fp_stored_first_mask = 0;
		int fp_load_distinct = 0;
		for (int k = 0; k < run_len; ++k) {
			if (out_run[k].alu_kind == SEQ_ALU_NONE && out_run[k].is_fp) {
				const uint32_t bit = 1u << (out_run[k].rd & 31u);
				if (out_run[k].is_store) {
					if ((fp_load_mask & bit) == 0)
						fp_stored_first_mask |= bit;
				} else if ((fp_load_mask & bit) == 0 && (fp_stored_first_mask & bit) == 0) {
					fp_load_mask |= bit;
					++fp_load_distinct;
				}
			}
		}
		/* Pre-allocate FP RA slots when all distinct load-first FPRs fit cleanly
		 * without self-eviction. Leave newly allocated slots clean (dirty=false)
		 * and preserve existing dirty bits until after done: so an XLATE slow
		 * exit under cold flush never flushes uninitialized host slots over
		 * RSTATE->fpr[]. */
		if (fp_load_distinct > 0 && fp_load_distinct <= 6) {
			uint32_t pin_mask = 0;
			int lo, hi;
			ra_fp_pool_range(lo, hi);
			for (int k = 0; k < run_len; ++k) {
				if (out_run[k].alu_kind == SEQ_ALU_NONE && !out_run[k].is_store && out_run[k].is_fp) {
					const int fn = (int)out_run[k].rd;
					if ((fp_load_mask & (1u << (fn & 31))) == 0) continue;
					int host = ra_fp_ppc_to_host[fn];
					if (host >= 0) {
						int slot = host - RA_VEC_FIRST_REG;
						ra_vec_lru[slot] = ++ra_vec_clock;
						pin_mask |= (1u << slot);
					} else {
						int slot = ra_vec_alloc_slot(jit, lo, hi, pin_mask);
						host = RA_VEC_FIRST_REG + slot;
						ra_fp_ppc_to_host[fn] = host;
						ra_vec_kind[slot] = RA_VEC_FPR;
						ra_vec_host_to_ppc[slot] = fn;
						ra_vec_dirty[slot] = false;
						ra_vec_lru[slot] = ++ra_vec_clock;
						pin_mask |= (1u << slot);
					}
				}
			}
		}
	}
	emit_add_imm32(jit, RTMP0, hA, (int32_t)d_min);
	uint32_t *stage6_straddle_br = NULL;
	if (ns_edp_stage6_armed != 0 && span > 1u &&
	    __builtin_expect(s_xl_seq_coalesce_mutant != SEQ_COAL_MUT_DROP_SPAN_PAGE, 1)) {
		/* Under Stage 6 EDP, never pass a page-straddling coalesced span to
		 * ns_xlate_jit_miss (two separate ops straddling 0x68fff000/0x69000000
		 * would falsely trigger ns_edp_stage6_reject_span).  Route any 4 KiB
		 * crossing (or 32-bit wrap) to per-op keep: without touching NZCV. */
		emit32(jit, 0x11000000u | ((span - 1u) << 10) | ((uint32_t)RTMP0 << 5) | RSHADOW_TMP); /* ADD W11,W0,#(span-1) */
		emit32(jit, 0x4A000000u | ((uint32_t)RTMP0 << 16) | (RSHADOW_TMP << 5) | RSHADOW_TMP); /* EOR W11,W11,W0 */
		emit32(jit, 0x530C7C00u | (RSHADOW_TMP << 5) | RSHADOW_TMP);                           /* LSR W11,W11,#12 */
		stage6_straddle_br = jit.emit.code_ptr;
		emit32(jit, 0x35000000u | RSHADOW_TMP);                                                /* CBNZ W11,keep */
	}
	const uint32_t probe_width =
		__builtin_expect(s_xl_seq_coalesce_mutant == SEQ_COAL_MUT_DROP_SPAN_PAGE, 0)
		? out_run[0].width : span;
	const bool probe_is_store =
		__builtin_expect(s_xl_seq_coalesce_mutant == SEQ_COAL_MUT_STORE_AFTER_LOAD, 0)
		? is_store : any_store;
	XlFastHitSite fh = {};
	emit_xlate_fast_hit(jit, RTMP0, probe_width, probe_is_store, fh);
	uint32_t *fast_path = jit.emit.code_ptr;
	for (int j = 0; j < 2; ++j)
		if (fh.to_done[j])
			*fh.to_done[j] = 0x14000000u | ((uint32_t)(fast_path - fh.to_done[j]) & 0x03ffffffu);
	/* ADD X10, X10, W0, UXTW: single host base for [EA_lo, EA_lo + span). */
	emit32(jit, 0x8B204000u | ((uint32_t)RTMP0 << 16) | (RSHADOW_BASE << 5) | RSHADOW_BASE);
	/* Track B3 (NS_JIT_REV_CANCEL): skip REV on fast_path for adjacent 4-byte
	 * non-FP load+store pairs (lwz/lwzu + stw/stwu) whose target rT is killed
	 * before any read later inside out_run[k+2 .. run_len-1]. */
	bool seq_rev_cancel[32] = {};
	if (jit_rev_cancel_enabled() && !rev_cancel_skip_env_armed() &&
	    __builtin_expect(s_xl_seq_coalesce_mutant == SEQ_COAL_MUT_NONE, 1)) {
		for (int k = 0; k + 2 < run_len; ++k) {
			const SeqSpanItem &l = out_run[k];
			const SeqSpanItem &s = out_run[k + 1];
			if (l.alu_kind != SEQ_ALU_NONE || s.alu_kind != SEQ_ALU_NONE) continue;
			if (l.is_fp || s.is_fp || l.is_store || !s.is_store) continue;
			if (l.width != 4 || s.width != 4 || l.rd != s.rd || l.rd == ra) continue;
			const uint32_t rT = l.rd;
			bool dead_in_run = false;
			for (int j = k + 2; j < run_len; ++j) {
				const SeqSpanItem &m = out_run[j];
				if (m.op == 0x60000000u) continue;
				if (m.alu_kind != SEQ_ALU_NONE) {
					if (seq_span_alu_reads_reg(m, rT)) break;
					if (m.rd == rT) { dead_in_run = true; break; }
				} else if (!m.is_fp) {
					if (m.is_store) {
						if (m.rd == rT || m.ra == rT) break;
					} else {
						if (m.ra == rT) break;
						if (m.rd == rT) { dead_in_run = true; break; }
					}
				}
			}
			if (dead_in_run) {
				seq_rev_cancel[k] = true;
				seq_rev_cancel[k + 1] = true;
				++s_rev_cancel_seq_pairs;
			}
		}
	}
	for (int k = 0; k < run_len; ++k) {
		const SeqSpanItem &it = out_run[k];
		if (it.alu_kind != SEQ_ALU_NONE) {
			emit_seq_span_alu(jit, it, false, ext);
			continue;
		}
		jit_mmio_source_scope mmio_source_scope(it.pc);
		const uint32_t off = (uint32_t)(it.eff_disp - (int32_t)d_min); /* 0..127 -> fits 9-bit LDUR/STUR */
		if (it.is_fp) {
			if (!it.is_store) {
				jit_mmio_site_pc_note(jit.emit.code_ptr);
				if (it.width == 8) {
					emit32(jit, 0xF8400000u | ((off & 0x1ffu) << 12) | (RSHADOW_BASE << 5) | RTMP1); /* LDUR X1,[X10,#off] */
					emit32(jit, 0xDAC00C00u | (RTMP1 << 5) | RTMP1);                                 /* REV X1, X1 */
					int hF = ra_fp_ppc_to_host[it.rd];
					if (hF >= 0) emit32(jit, 0x9E670000u | (RTMP1 << 5) | (uint32_t)hF);             /* FMOV D(hF), X1 */
					else emit32(jit, 0xF9000000u | ((PPCR_FPR(it.rd) / 8u) << 10) | (RSTATE << 5) | RTMP1);
				} else {
					emit32(jit, 0xB8400000u | ((off & 0x1ffu) << 12) | (RSHADOW_BASE << 5) | RTMP1); /* LDUR W1,[X10,#off] */
					emit32(jit, 0x5AC00800u | (RTMP1 << 5) | RTMP1);                                 /* REV W1, W1 */
					int hF = ra_fp_ppc_to_host[it.rd];
					if (hF >= 0) {
						emit_fp_load_single_convert(jit, hF);
					} else {
						emit_fp_load_single_convert(jit, 0);
						emit_store_fpr_raw(jit, 0, (int)it.rd);
					}
				}
			} else {
				int hS = ra_fp_ppc_to_host[it.rd];
				if (it.width == 8) {
					if (hS >= 0) emit32(jit, 0x9E660000u | ((uint32_t)hS << 5) | RTMP1);             /* FMOV X1, D(hS) */
					else emit32(jit, 0xF9400000u | ((PPCR_FPR(it.rd) / 8u) << 10) | (RSTATE << 5) | RTMP1);
					emit32(jit, 0xDAC00C00u | (RTMP1 << 5) | RTMP1);                                 /* REV X1, X1 */
					jit_mmio_site_pc_note(jit.emit.code_ptr);
					emit32(jit, 0xF8000000u | ((off & 0x1ffu) << 12) | (RSHADOW_BASE << 5) | RTMP1); /* STUR X1,[X10,#off] */
				} else {
					if (hS >= 0) {
						emit_fp_store_single_convert(jit, hS);
					} else {
						emit_load_fpr_raw(jit, 0, (int)it.rd);
						emit_fp_store_single_convert(jit, 0);
					}
					emit32(jit, 0x5AC00800u | (RTMP1 << 5) | RTMP1);                                 /* REV W1, W1 */
					jit_mmio_site_pc_note(jit.emit.code_ptr);
					emit32(jit, 0xB8000000u | ((off & 0x1ffu) << 12) | (RSHADOW_BASE << 5) | RTMP1); /* STUR W1,[X10,#off] */
				}
			}
			continue;
		}
		if (!it.is_store) {
			int hR = ra_ppc_to_host[it.rd];
			const int ldst_reg = (ext && hR >= 0) ? hR : RTMP1;
			jit_mmio_site_pc_note(jit.emit.code_ptr);
			const uint32_t ldur_base = (it.width == 4) ? 0xB8400000u :
			                           (it.width == 2) ? 0x78400000u : 0x38400000u;
			emit32(jit, ldur_base | ((off & 0x1ffu) << 12) | (RSHADOW_BASE << 5) | (uint32_t)ldst_reg);
			if (it.width == 4) {
				if (!seq_rev_cancel[k])
					emit32(jit, 0x5AC00800u | ((uint32_t)ldst_reg << 5) | (uint32_t)ldst_reg); /* REV */
			} else if (it.width == 2) {
				emit32(jit, 0x5AC00400u | ((uint32_t)ldst_reg << 5) | (uint32_t)ldst_reg); /* REV16 */
				if (it.sign_ext)
					emit32(jit, 0x13003C00u | ((uint32_t)ldst_reg << 5) | (uint32_t)ldst_reg); /* SXTH */
			}
			if (hR >= 0) {
				if (ldst_reg != hR) a64_mov_reg(jit.emit, hR, ldst_reg);
			} else {
				a64_str_w_imm(jit.emit, ldst_reg, RSTATE, PPCR_GPR(it.rd));
			}
		} else {
			int hR = ra_ppc_to_host[it.rd];
			int st_reg = RTMP1;
			if (hR >= 0) {
				if (seq_rev_cancel[k]) st_reg = hR;
				else if (it.width == 4) emit32(jit, 0x5AC00800u | (hR << 5) | RTMP1);
				else if (it.width == 2) emit32(jit, 0x5AC00400u | (hR << 5) | RTMP1);
				else if (ext) st_reg = hR;
				else a64_mov_reg(jit.emit, RTMP1, hR);
			} else {
				a64_ldr_w_imm(jit.emit, RTMP1, RSTATE, PPCR_GPR(it.rd));
				if (!seq_rev_cancel[k]) {
					if (it.width == 4) emit32(jit, 0x5AC00800u | (RTMP1 << 5) | RTMP1);
					else if (it.width == 2) emit32(jit, 0x5AC00400u | (RTMP1 << 5) | RTMP1);
				}
			}
			jit_mmio_site_pc_note(jit.emit.code_ptr);
			const uint32_t stur_base = (it.width == 4) ? 0xB8000000u :
			                           (it.width == 2) ? 0x78000000u : 0x38000000u;
			emit32(jit, stur_base | ((off & 0x1ffu) << 12) | (RSHADOW_BASE << 5) | (uint32_t)st_reg);
		}
	}
	if (ext && has_update && running_base_disp != 0)
		emit_add_imm32(jit, hA, hA, (int32_t)running_base_disp);
	const bool defer_keep = s_xl_cold_active && ns_xl_hot_cold_enabled() &&
	    s_seq_cold_count < SEQ_COLD_MAX && xl_cold_fits(jit, seq_cold_est);
	if (defer_keep) {
		SeqSpanColdEntry &ce = s_seq_cold[s_seq_cold_count++];
		memcpy(ce.run, out_run, (size_t)run_len * sizeof(SeqSpanItem));
		ce.run_len = run_len;
		ce.ra = ra;
		ce.hA = hA;
		ce.ext = ext;
		ce.saved_xl_op = s_xl_cur_op;
		ce.saved_xl_pc = s_xl_cur_pc;
		ce.saved_icount = jit_icount_pos;
		ce.r24_state = gs_r24_save();
		ce.cur_cold_flush = s_xl_cur_cold_flush;
		ce.arena_pin_active = s_arena_pin_active;
		ce.vscr_sat_qc_armed = s_vscr_sat_qc_armed;
		ce.msr_hoisted = s_xl_msr_hoisted;
		ce.tlb_ld_hoisted = s_xl_tlb_ld_hoisted;
		ce.tlb_st_hoisted = s_xl_tlb_st_hoisted;
		ce.sl_cur_ctr_host = s_sl_cur_ctr_host;
		memcpy(ce.ra_map, ra_ppc_to_host, sizeof(ce.ra_map));
		memcpy(ce.ra_host_map, ra_host_to_ppc, sizeof(ce.ra_host_map));
		memcpy(ce.ra_dirty_map, ra_dirty, sizeof(ce.ra_dirty_map));
		memcpy(ce.fp_map, ra_fp_ppc_to_host, sizeof(ce.fp_map));
		memcpy(ce.vr_map, ra_vr_ppc_to_host, sizeof(ce.vr_map));
		memcpy(ce.vec_kind, ra_vec_kind, sizeof(ce.vec_kind));
		memcpy(ce.vec_host_map, ra_vec_host_to_ppc, sizeof(ce.vec_host_map));
		memcpy(ce.vec_dirty, ra_vec_dirty, sizeof(ce.vec_dirty));
		ce.hot_start = fh.to_keep[0] ? fh.to_keep[0] : (stage6_straddle_br ? stage6_straddle_br : jit.emit.code_ptr);
		ce.stage6_straddle_br = stage6_straddle_br;
		ce.to_keep[0] = fh.to_keep[0];
		ce.to_keep[1] = fh.to_keep[1];
		ce.keep_beq[0] = fh.keep_beq[0];
		ce.keep_beq[1] = fh.keep_beq[1];
		ce.hot_done = jit.emit.code_ptr;
		s_seq_cold_est_bytes += seq_cold_est;
	} else {
		uint32_t *fast_done = jit.emit.code_ptr; emit32(jit, 0x14000000u); /* B done */
		emit_seq_span_keep_body(jit,
			out_run, run_len, ra, hA, ext,
			s_xl_cur_op, s_xl_cur_pc, jit_icount_pos,
			stage6_straddle_br, fh.to_keep[0], fh.to_keep[1],
			fh.keep_beq[0], fh.keep_beq[1]);
		uint32_t *done = jit.emit.code_ptr;
		*fast_done = 0x14000000u | ((uint32_t)(done - fast_done) & 0x03ffffffu);
	}
	for (int k = 0; k < run_len; ++k) {
		if (out_run[k].alu_kind == SEQ_ALU_NONE && !out_run[k].is_store && out_run[k].is_fp) {
			if (ra_fp_ppc_to_host[out_run[k].rd] >= 0)
				(void)ra_fp_store(jit, (int)out_run[k].rd);
			if (out_run[k].width == 4) jit_fpr_f32_mark(out_run[k].rd);
			else jit_fpr_f32_clear(out_run[k].rd);
		} else if (out_run[k].alu_kind != SEQ_ALU_NONE || !out_run[k].is_store) {
			if ((int)out_run[k].rd == s_lr_shadow_ppc)
				s_lr_shadow_ppc = -1;
			int hR = ra_ppc_to_host[out_run[k].rd];
			if (hR >= 0) {
				ra_mark_dirty(hR);
				gs_r24_note_store((int)out_run[k].rd, hR);
			}
		}
	}
	if (has_update) {
		if ((int)ra == s_lr_shadow_ppc)
			s_lr_shadow_ppc = -1;
		if (!ext) {
			/* Pattern 2 update: write rA = rA + d_last strictly AFTER done:. */
			emit_add_imm32(jit, hA, hA, out_run[run_len - 1].simm);
		}
		ra_mark_dirty(hA);
		gs_r24_note_store((int)ra, hA);
		++s_xl_seq_update_pairs;
	}
	++s_xl_seq_runs;
	s_xl_seq_ops_saved += (uint64_t)(mem_count - 1);
	s_xl_seq_alu_bridged += (uint64_t)alu_count;
	if (ext) {
		++s_xl_seq_ext_runs;
		if (any_load && any_store) ++s_xl_seq_ext_rmw_runs;
		if (has_update) ++s_xl_seq_ext_update_runs;
		s_xl_seq_ext_ops_saved += (uint64_t)(mem_count - 1);
	}
	return run_len;
}
#endif
#endif

/* NS_JIT_FUSE_IMM32 (default ON, =0 rollback): fuse PPC 32-bit immediate
 * materialization pairs into a single AArch64 constant load (1-2 insns instead of 3-4):
 *   1. lis rD, hi; ori  rD, rD, lo   -> rD = ((uint32_t)hi << 16) | lo
 *   2. lis rD, hi; addi rD, rD, simm -> rD = ((uint32_t)hi << 16) + (int32_t)simm (rD != 0)
 *
 * Deliberate bounds:
 *  - First op must be addis rD, 0, hi (lis: opc=15, rA=0).
 *  - Second op must overwrite the same rD so the intermediate hi<<16 value is dead,
 *    and addi requires rD != 0 because addi r0, 0, simm is li (ignores r0).
 *  - Neither op touches CR, XER, LR, or CTR, nor can fault or branch.
 *  - Refused across page boundaries (unless allow_cross_page, still bounded by s_xl_fetch_page),
 *    observers, chain-break targets, or NS_JIT_SKIP_OPC/XO.
 *  - MOVZ/MOVK/MOVN/STR preserve NZCV, keeping live host carry (s_live_ca) intact;
 *    ra_store(jit, rd) invalidates s_lr_shadow_ppc when rd aliases the shadowed LR GPR. */
static bool jit_fuse_imm32_enabled(void)
{
	static int cached = -1;
	if (__builtin_expect(cached < 0, 0)) {
		const char *e = getenv("NS_JIT_FUSE_IMM32");
		cached = (e && strcmp(e, "0") == 0) ? 0 : 1;
	}
	return cached != 0;
}

static bool jit_fuse_imm32_skip_env_armed(void)
{
	static int cached = -1;
	if (__builtin_expect(cached < 0, 0)) {
		const char *eo = getenv("NS_JIT_SKIP_OPC");
		const char *ex = getenv("NS_JIT_SKIP_XO");
		cached = ((eo && *eo) || (ex && *ex)) ? 1 : 0;
	}
	return cached != 0;
}

int try_emit_fuse_imm32(JitCompilerState &jit,
	uint32_t op0, uint32_t cur_pc, int cur_i, int max_insns, int max_insns_cap,
	const uint8_t *ram, size_t ramsize, bool allow_cross_page)
{
	if (!jit_fuse_imm32_enabled())
		return 0;
	if (PPC_OPC(op0) != 15 || PPC_RA(op0) != 0)
		return 0;
	if (jit_fuse_imm32_skip_env_armed())
		return 0;
#if !defined(PPC_JIT_STANDALONE_HARNESS)
	if (s_xl_msr_hoist_test_clobber_mid && cur_i == 0)
		return 0;
#endif
	if (cur_i + 1 >= max_insns)
		return 0;
	if (insn_count >= PPC_JIT_AARCH64_MAX_BLOCK_INSNS)
		return 0;
	if (max_insns_cap > 0 && cur_i + 1 >= max_insns_cap)
		return 0;
	const uint32_t npc = cur_pc + 4u;
	if (!allow_cross_page && (npc & 0xfffff000u) != (cur_pc & 0xfffff000u))
		return 0;
#if !defined(PPC_JIT_STANDALONE_HARNESS)
	if (s_xl_fetch_page != 0xffffffffu && (npc & 0xfffff000u) != s_xl_fetch_page)
		return 0;
#endif
	if (jit_chain_break_target(npc))
		return 0;
	const uint8_t *p1 = jit_fetch_ptr(npc, ram, ramsize);
	if (!p1)
		return 0;
	const uint32_t op1 = ((uint32_t)p1[0] << 24) | ((uint32_t)p1[1] << 16) |
	                     ((uint32_t)p1[2] << 8) | p1[3];
	if (op1 == 0u)
		return 0;
#if !defined(PPC_JIT_STANDALONE_HARNESS)
	if (seq_span_pc_has_observer(npc, op1))
		return 0;
#endif
	const uint32_t rd = PPC_RD(op0);
	const uint32_t hi_val = ((uint32_t)(uint16_t)(op0 & 0xFFFFu)) << 16;
	const uint32_t opc1 = PPC_OPC(op1);
	uint32_t val = 0;
	if (opc1 == 24) { /* ori rA, rS, uimm */
		if (PPC_RS(op1) != rd || PPC_RA(op1) != rd)
			return 0;
		val = hi_val | (uint32_t)PPC_UIMM(op1);
	} else if (opc1 == 14) { /* addi rD, rA, simm */
		if (rd == 0 || PPC_RD(op1) != rd || PPC_RA(op1) != rd)
			return 0;
		val = hi_val + (uint32_t)(int32_t)PPC_SIMM(op1);
	} else {
		return 0;
	}
	if (lazy_cr0_valid && ra_ppc_to_host[rd] >= 0 && ra_ppc_to_host[rd] == lazy_cr0_reg)
		emit_materialize_cr0(jit);
	const int hD = ra_store(jit, (int)rd);
	const uint16_t lo16 = (uint16_t)(val & 0xFFFFu);
	const uint16_t hi16 = (uint16_t)((val >> 16) & 0xFFFFu);
	if (lo16 == 0 && hi16 != 0) {
		a64_movz(jit.emit, hD, hi16, 1); /* MOVZ X(hD), #hi16, LSL #16 */
	} else {
		emit_load_imm32(jit, hD, (int32_t)val);
	}
	return 2;
}

/* Track B3 (NS_JIT_REV_CANCEL, default ON, =0 rollback):
 * Scalar byte-swap cancellation for adjacent (lwz|lwzu) rT, d1(rSrc) followed
 * immediately by (stw|stwu) rT, d2(rDst) when rT != rDst and rT is strictly dead
 * on all paths after the store (redefined before any read, branch, exit, or
 * slow-exit-capable instruction in the same block/page).
 * If stw/stwu takes an XLATE slow exit, emit_xl_slow_exit_with_snap /
 * emit_xlate_overlay REV-swaps the raw host register into RSTATE.gpr[rT] before
 * ppc_jit_interp_one replays stw/stwu or DSI handles a fault. */
bool s_rev_cancel_load_active = false;
bool s_rev_cancel_store_active = false;
bool s_rev_cancel_mutant_drop_slow_rev = false;
uint64_t s_rev_cancel_pairs = 0;
uint64_t s_rev_cancel_seq_pairs = 0;

bool jit_rev_cancel_enabled(void)
{
	static int cached = -1;
	if (__builtin_expect(cached < 0, 0)) {
		const char *e = getenv("NS_JIT_REV_CANCEL");
		cached = (e && strcmp(e, "0") == 0) ? 0 : 1;
	}
	return cached != 0;
}

bool rev_cancel_skip_env_armed(void)
{
	static int cached = -1;
	if (__builtin_expect(cached < 0, 0)) {
		const char *eo = getenv("NS_JIT_SKIP_OPC");
		const char *ex = getenv("NS_JIT_SKIP_XO");
		cached = ((eo && *eo) || (ex && *ex)) ? 1 : 0;
	}
	return cached != 0;
}

enum PpcGprLivenessEffect {
	PPC_GPR_LIVE_READ_OR_UNKNOWN = 0,
	PPC_GPR_LIVE_PASS = 1,
	PPC_GPR_LIVE_KILL = 2
};

static PpcGprLivenessEffect ppc_op_gpr_def_use(uint32_t op, uint32_t reg)
{
	if (op == 0u)
		return PPC_GPR_LIVE_READ_OR_UNKNOWN;
	if (op == 0x60000000u) /* nop (ori r0, r0, 0) */
		return PPC_GPR_LIVE_PASS;
	const uint32_t opc = op >> 26;
	const uint32_t rd = (op >> 21) & 31u;
	const uint32_t rs = rd;
	const uint32_t ra = (op >> 16) & 31u;
	const uint32_t rb = (op >> 11) & 31u;
	switch (opc) {
	case 14: /* addi / li */
	case 15: /* addis / lis */
		if (ra != 0u && ra == reg) return PPC_GPR_LIVE_READ_OR_UNKNOWN;
		return (rd == reg) ? PPC_GPR_LIVE_KILL : PPC_GPR_LIVE_PASS;
	case 7:  /* mulli */
	case 8:  /* subfic */
	case 12: /* addic */
	case 13: /* addic. */
		if (ra == reg) return PPC_GPR_LIVE_READ_OR_UNKNOWN;
		return (rd == reg) ? PPC_GPR_LIVE_KILL : PPC_GPR_LIVE_PASS;
	case 10: /* cmpli */
	case 11: /* cmpi */
		if (((op >> 21) & 1u) != 0u) return PPC_GPR_LIVE_READ_OR_UNKNOWN;
		return (ra == reg) ? PPC_GPR_LIVE_READ_OR_UNKNOWN : PPC_GPR_LIVE_PASS;
	case 24: /* ori */
	case 25: /* oris */
	case 26: /* xori */
	case 27: /* xoris */
	case 28: /* andi. */
	case 29: /* andis. */
	case 21: /* rlwinm */
		if (rs == reg) return PPC_GPR_LIVE_READ_OR_UNKNOWN;
		return (ra == reg) ? PPC_GPR_LIVE_KILL : PPC_GPR_LIVE_PASS;
	case 20: /* rlwimi */
		if (rs == reg || ra == reg) return PPC_GPR_LIVE_READ_OR_UNKNOWN;
		return PPC_GPR_LIVE_PASS;
	case 23: /* rlwnm */
		if (rs == reg || rb == reg) return PPC_GPR_LIVE_READ_OR_UNKNOWN;
		return (ra == reg) ? PPC_GPR_LIVE_KILL : PPC_GPR_LIVE_PASS;
	case 32: /* lwz */
	case 34: /* lbz */
	case 40: /* lhz */
	case 42: /* lha */
		/* Loads may only appear as the terminal KILL, never PASS, so no
		 * slow-exit or DSI between stw and k_def can observe raw rT. */
		if ((ra != 0u && ra == reg) || rd != reg) return PPC_GPR_LIVE_READ_OR_UNKNOWN;
		return PPC_GPR_LIVE_KILL;
	case 33: /* lwzu */
	case 35: /* lbzu */
	case 41: /* lhzu */
	case 43: /* lhau */
		if (ra == 0u || ra == rd || ra == reg || rd != reg)
			return PPC_GPR_LIVE_READ_OR_UNKNOWN;
		return PPC_GPR_LIVE_KILL;
	case 31: {
		const uint32_t xo = (op >> 1) & 0x3ffu;
		switch (xo) {
		case 0:  /* cmp */
		case 32: /* cmpl */
			if (((op >> 21) & 1u) != 0u) return PPC_GPR_LIVE_READ_OR_UNKNOWN;
			return (ra == reg || rb == reg) ? PPC_GPR_LIVE_READ_OR_UNKNOWN : PPC_GPR_LIVE_PASS;
		case 19: /* mfcr */
			return (rd == reg) ? PPC_GPR_LIVE_KILL : PPC_GPR_LIVE_PASS;
		case 339: { /* mfspr (safe user SPRs XER=1, LR=8, CTR=9 only) */
			const uint32_t spr = ra | (rb << 5);
			if (spr != 1u && spr != 8u && spr != 9u)
				return PPC_GPR_LIVE_READ_OR_UNKNOWN;
			return (rd == reg) ? PPC_GPR_LIVE_KILL : PPC_GPR_LIVE_PASS;
		}
		case 8:   /* subfc */
		case 10:  /* addc */
		case 11:  /* mulhwu */
		case 40:  /* subf */
		case 75:  /* mulhw */
		case 136: /* subfe */
		case 138: /* adde */
		case 235: /* mullw */
		case 266: /* add */
			if (ra == reg || rb == reg) return PPC_GPR_LIVE_READ_OR_UNKNOWN;
			return (rd == reg) ? PPC_GPR_LIVE_KILL : PPC_GPR_LIVE_PASS;
		case 104: /* neg */
		case 200: /* subfze */
		case 202: /* addze */
		case 232: /* subfme */
		case 234: /* addme */
			if (rb != 0u || ra == reg) return PPC_GPR_LIVE_READ_OR_UNKNOWN;
			return (rd == reg) ? PPC_GPR_LIVE_KILL : PPC_GPR_LIVE_PASS;
		case 24:  /* slw */
		case 28:  /* and */
		case 60:  /* andc */
		case 124: /* nor */
		case 284: /* eqv */
		case 316: /* xor */
		case 412: /* orc */
		case 444: /* or */
		case 476: /* nand */
		case 536: /* srw */
		case 792: /* sraw */
			if (rs == reg || rb == reg) return PPC_GPR_LIVE_READ_OR_UNKNOWN;
			return (ra == reg) ? PPC_GPR_LIVE_KILL : PPC_GPR_LIVE_PASS;
		case 26:  /* cntlzw */
		case 824: /* srawi */
		case 922: /* extsh */
		case 954: /* extsb */
			if (rs == reg) return PPC_GPR_LIVE_READ_OR_UNKNOWN;
			return (ra == reg) ? PPC_GPR_LIVE_KILL : PPC_GPR_LIVE_PASS;
		case 23:  /* lwzx */
		case 87:  /* lbzx */
		case 279: /* lhzx */
		case 343: /* lhax */
		case 534: /* lwbrx */
		case 790: /* lhbrx */
			if ((ra != 0u && ra == reg) || rb == reg || rd != reg)
				return PPC_GPR_LIVE_READ_OR_UNKNOWN;
			return PPC_GPR_LIVE_KILL;
		case 55:  /* lwzux */
		case 119: /* lbzux */
		case 311: /* lhzux */
		case 375: /* lhaux */
			if (ra == 0u || ra == rd || ra == reg || rb == reg || rd != reg)
				return PPC_GPR_LIVE_READ_OR_UNKNOWN;
			return PPC_GPR_LIVE_KILL;
		default:
			return PPC_GPR_LIVE_READ_OR_UNKNOWN;
		}
	}
	default:
		return PPC_GPR_LIVE_READ_OR_UNKNOWN;
	}
}

bool rev_cancel_is_gpr_dead_after(uint32_t gpr,
                                  int stw_i, uint32_t stw_pc,
                                  int max_insns, int max_insns_cap, int cur_n_compiled_at_op0,
                                  const uint8_t *ram, size_t ramsize,
                                  uint32_t xl_fetch_page,
                                  const SelfLoopPlan &sl_plan,
                                  int max_scan_steps,
                                  uint32_t *out_kill_pc)
{
	if (max_scan_steps < 1)
		return false;
	if (max_scan_steps > 8)
		max_scan_steps = 8;
	uint32_t scan_pc = stw_pc + 4u;
	for (int step = 1; step <= max_scan_steps; ++step, scan_pc += 4u) {
		const int scan_i = stw_i + step;
		if (scan_i >= max_insns)
			return false;
		/* op0 takes cur_n_compiled_at_op0, op1 takes +1, step 1 takes +2. */
		if (max_insns_cap > 0 && cur_n_compiled_at_op0 + 1 + step >= max_insns_cap)
			return false;
		if (jit_chain_break_target(scan_pc))
			return false;
		if (scan_pc >= 0x6806d700u && scan_pc < 0x6806d800u)
			return false;
#if !defined(PPC_JIT_STANDALONE_HARNESS)
		if (xl_fetch_page != 0xffffffffu && (scan_pc & 0xfffff000u) != xl_fetch_page)
			return false;
#else
		(void)xl_fetch_page;
#endif
		if (sl_plan.active) {
			if (scan_pc == sl_plan.branch_pc)
				return false;
			for (int f = 0; f < sl_plan.n_fwd; ++f) {
				if (scan_pc == sl_plan.fwd[f].pc || scan_pc == sl_plan.fwd[f].target_pc)
					return false;
			}
		}
		const uint8_t *sp = jit_fetch_ptr(scan_pc, ram, ramsize);
		if (!sp)
			return false;
		const uint32_t sop = ((uint32_t)sp[0] << 24) | ((uint32_t)sp[1] << 16) |
		                     ((uint32_t)sp[2] << 8) | sp[3];
#if !defined(PPC_JIT_STANDALONE_HARNESS)
		if (seq_span_pc_has_observer(scan_pc, sop))
			return false;
#endif
		if (wp4_native_site(scan_pc))
			return false;
		const PpcGprLivenessEffect eff = ppc_op_gpr_def_use(sop, gpr);
		if (eff == PPC_GPR_LIVE_KILL) {
			if (out_kill_pc)
				*out_kill_pc = scan_pc;
			return true;
		}
		if (eff == PPC_GPR_LIVE_READ_OR_UNKNOWN)
			return false;
	}
	return false;
}

bool rev_cancel_match_pair(uint32_t op0, uint32_t cur_pc,
                           int cur_i, int max_insns, int max_insns_cap, int cur_n_compiled,
                           const uint8_t *ram, size_t ramsize,
                           uint32_t xl_fetch_page,
                           const SelfLoopPlan &sl_plan,
                           int max_scan_steps,
                           uint32_t *out_op1,
                           uint32_t *out_kill_pc)
{
	if (!jit_rev_cancel_enabled() || rev_cancel_skip_env_armed())
		return false;
	if (cur_i + 2 >= max_insns)
		return false;
	if (max_insns_cap > 0 && cur_n_compiled + 2 >= max_insns_cap)
		return false;
	const uint32_t opc0 = op0 >> 26;
	if (opc0 != 32u && opc0 != 33u) /* lwz / lwzu */
		return false;
	const uint32_t rT0 = (op0 >> 21) & 31u;
	const uint32_t rSrc = (op0 >> 16) & 31u;
	if (opc0 == 33u && (rSrc == 0u || rSrc == rT0))
		return false;
	const uint32_t op1_pc = cur_pc + 4u;
	if (jit_chain_break_target(op1_pc))
		return false;
	if (op1_pc >= 0x6806d700u && op1_pc < 0x6806d800u)
		return false;
#if !defined(PPC_JIT_STANDALONE_HARNESS)
	if (xl_fetch_page != 0xffffffffu && (op1_pc & 0xfffff000u) != xl_fetch_page)
		return false;
#endif
	if (sl_plan.active) {
		if (cur_pc == sl_plan.branch_pc || op1_pc == sl_plan.branch_pc)
			return false;
		for (int f = 0; f < sl_plan.n_fwd; ++f) {
			if (cur_pc == sl_plan.fwd[f].pc || cur_pc == sl_plan.fwd[f].target_pc ||
			    op1_pc == sl_plan.fwd[f].pc || op1_pc == sl_plan.fwd[f].target_pc)
				return false;
		}
	}
	const uint8_t *p1 = jit_fetch_ptr(op1_pc, ram, ramsize);
	if (!p1)
		return false;
	const uint32_t op1 = ((uint32_t)p1[0] << 24) | ((uint32_t)p1[1] << 16) |
	                     ((uint32_t)p1[2] << 8) | p1[3];
	const uint32_t opc1 = op1 >> 26;
	if (opc1 != 36u && opc1 != 37u) /* stw / stwu */
		return false;
	const uint32_t rS1 = (op1 >> 21) & 31u;
	const uint32_t rDst = (op1 >> 16) & 31u;
	if (rS1 != rT0)
		return false;
	if (rDst == rT0)
		return false;
	if (opc1 == 37u && rDst == 0u)
		return false;
#if !defined(PPC_JIT_STANDALONE_HARNESS)
	if (seq_span_pc_has_observer(cur_pc, op0) || seq_span_pc_has_observer(op1_pc, op1))
		return false;
#endif
	if (!rev_cancel_is_gpr_dead_after(rT0, cur_i + 1, op1_pc,
	                                  max_insns, max_insns_cap, cur_n_compiled,
	                                  ram, ramsize, xl_fetch_page,
	                                  sl_plan, max_scan_steps, out_kill_pc))
		return false;
	if (out_op1)
		*out_op1 = op1;
	return true;
}


#endif /* __aarch64__ */
