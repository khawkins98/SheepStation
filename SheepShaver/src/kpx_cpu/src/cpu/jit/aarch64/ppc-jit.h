/*
 *  ppc-jit.h — PPC → AArch64 direct codegen JIT interface
 */

#ifndef PPC_JIT_H
#define PPC_JIT_H

#include <stdint.h>
#include <stddef.h>
#include <stdio.h>

#ifdef __aarch64__

struct powerpc_registers;

namespace newsheep {
namespace nkdr {
namespace internal {
class GuestInstructionJitLiveSession;
}
}
}

/* One bound owns both compiler storage/iteration and the predecessor window
 * used by range invalidation. Keeping it public to the native harness prevents
 * a larger future block from silently escaping indexed overlap discovery. */
enum { PPC_JIT_AARCH64_MAX_BLOCK_INSNS = 512 };

struct ppc_jit_block {
	uint32_t *code;       /* normal ABI entry point (with prologue) */
	uint32_t *chain_code; /* chain entry point (after prologue) */
	size_t    code_size;
	uint32_t  ppc_start_pc;
	uint32_t  ppc_end_pc;
	int       n_insns;
	bool      complete;
};

/* The canonical compiler never infers authority or fault state from a missing
 * host pointer.  These are the complete outcomes of consuming the private,
 * sealed instruction-fetch session.  A block is executable only for Complete
 * or AuthenticatedPrefix; the latter returns unchained at ppc_end_pc so the
 * now-current instruction can be fetched and faulted by the dispatcher. */
enum class PpcJitAarch64CanonicalCompileStatus : uint8_t {
	Invalid = 0,
	Complete,
	AuthenticatedPrefix,
	ArchitecturalFaultAtEntry,
	Rejected,
	Fatal,
};

struct ppc_jit_aarch64_canonical_compile_result {
	PpcJitAarch64CanonicalCompileStatus status;
	ppc_jit_block block;

	ppc_jit_aarch64_canonical_compile_result()
		: status(PpcJitAarch64CanonicalCompileStatus::Invalid), block{}
	{
	}
};

bool ppc_jit_aarch64_init(size_t cache_size_kb);
void ppc_jit_aarch64_exit(void);
void ppc_jit_aarch64_flush(void);
void ppc_jit_aarch64_invalidate_pc(uint32_t pc);
struct ppc_jit_invalidation_effect {
	uint32_t chain_sites_scanned;
	uint32_t blocks_scanned;
	uint32_t chains_reverted;
	uint32_t blocks_invalidated;
	uint32_t write_windows;
	uint64_t flushed_bytes;
	uint32_t patch_pages;
	uint32_t patch_page_runs;
	uint64_t projected_page_flush_bytes;
	uint32_t owner_live_reverted;
	uint32_t owner_stale_reverted;
	uint32_t owner_live_at_patch_reverted;
	uint32_t owner_stale_at_patch_reverted;
};
void ppc_jit_aarch64_invalidate_range(uint32_t start, uint64_t end);
/* #2017 (e): the latched NS_JIT_INVALIDATION_INDEXED mode (0, 1 or 2) exactly as the
 * invalidation path uses it.  Selftests and fixtures must read the mode through this
 * rather than re-parse the env: a private parser diverged on unrecognised values
 * (atoi("abc") == 0, production mode 1), so a fixture could check the wrong path. */
int ppc_jit_aarch64_invalidation_mode(void);
/* Coupled stale-owner/recycling policy; not an execution or reuse witness. */
bool ppc_jit_aarch64_chain_recycle_stale_owner_enabled(void);
void ppc_jit_aarch64_invalidate_range_profiled(uint32_t start, uint64_t end,
	ppc_jit_invalidation_effect *effect);
struct ppc_jit_chain_owner_stats {
	/* Lifecycle recycled/reused totals are always available. Other fields need
	 * NS_JIT_CHAIN_OWNER_PROFILE; zero without it is not a live-owner census. */
	uint64_t patch_attempts_live;
	uint64_t patch_attempts_stale;
	uint64_t patches_live;
	uint64_t patches_stale;
	uint64_t patches_stale_skipped;
	uint64_t sites_stale_recycled;
	uint64_t sites_reused;
	uint32_t registered_live;
	uint32_t registered_stale;
	uint32_t patched_live;
	uint32_t patched_stale;
};
void ppc_jit_aarch64_get_chain_owner_stats(ppc_jit_chain_owner_stats *out);
/* Native behavioral-test injection: negative restores the production limit. */
void ppc_jit_aarch64_test_set_block_pool_limit(int limit);
/* Per-vector NS_TEST_HEX_FILE batch isolation helpers. */
bool ppc_jit_aarch64_is_inited(void);
void ppc_jit_aarch64_set_debug_pc_for_test(uint32_t pc);
void ppc_jit_aarch64_reset_debug_pc_for_test(void);
void ppc_jit_aarch64_set_dump_arm64_for_test(const char *pcs);
void ppc_jit_aarch64_reset_dump_arm64_for_test(void);
void ppc_jit_aarch64_reset_skips_for_test(void);
bool ppc_jit_aarch64_set_skip_for_test(const char *key, const char *csv);
void ppc_jit_aarch64_reset_batch_flags_for_test(void);
bool ppc_jit_aarch64_set_batch_flag_for_test(const char *key, const char *val);
void ppc_jit_aarch64_batch_vector_end_for_test(void);
bool ppc_jit_aarch64_test_retry_tail_reuse(uint8_t *ram, size_t size,
    powerpc_registers *regs, ppc_jit_block *last);
/* The active retry-tail leader table (depends on NS_JIT_NATIVE_SYSREG, #2927), so the
 * glue's full-state check replays exactly the words the certificates name. Returns the
 * leader count; i >= count returns false. */
unsigned ppc_jit_aarch64_retry_tail_leader_count(void);
bool ppc_jit_aarch64_retry_tail_leader(unsigned i, uint32_t *pc, unsigned *n, uint32_t words[6]);
bool ppc_jit_aarch64_test_retry_sc_reuse(uint8_t *ram, size_t size,
    powerpc_registers *regs, ppc_jit_block *last,
    ppc_jit_block *last_caller);
bool ppc_jit_aarch64_test_content_reuse(uint8_t *ram, size_t size,
    powerpc_registers *regs);
bool ppc_jit_aarch64_test_xl_cross_chain(uint8_t *ram, size_t size,
    powerpc_registers *regs);   /* #2871 perf3, NS_TEST_JIT_XL_CROSS_CHAIN=1 */
bool ppc_jit_aarch64_test_chain_veneer(uint8_t *ram, size_t size,
    powerpc_registers *regs);   /* #275, NS_TEST_JIT_CHAIN_VENEER=1 */
bool ppc_jit_aarch64_test_xl_high_va_handoff(uint8_t *ram, size_t size,
    powerpc_registers *regs);   /* NS_TEST_JIT_XL_HIGH_VA_HANDOFF=1 */
bool ppc_jit_aarch64_test_wp4_context_native(uint8_t *ram, size_t size,
    powerpc_registers *regs);
bool ppc_jit_aarch64_test_xlate_fast_hit(uint8_t *ram, size_t size,
    powerpc_registers *regs);   /* #3174 WP6, NS_TEST_JIT_XLATE_FAST_HIT=1 */
struct ppc_jit_xlate_stwcx_host {
    void *ctx;
    uint8_t *low_ram;
    uint32_t low_size;
    uint32_t ea;
    uint32_t pa;
    uint32_t kdp;
    uint32_t pte0_pa;
    uint32_t pte1_pa;
    uint32_t pte0_base;
    void (*exec)(void *ctx, uint32_t pc);
    void (*inv_cache)(void *ctx);
    void (*set_pte_rw)(void *ctx, bool rw);
    void (*clear_fault_regs)(void *ctx);
    void (*read_fault_regs)(void *ctx, uint32_t *dsisr, uint32_t *dar, uint32_t *srr0, uint32_t *srr1);
};
bool ppc_jit_aarch64_test_xlate_stwcx(uint8_t *ram, size_t size,
    powerpc_registers *regs, const ppc_jit_xlate_stwcx_host *host);
bool ppc_jit_aarch64_test_indirect_fallthrough(uint8_t *ram, size_t size,
    powerpc_registers *regs);   /* #2927 C4 stage 1, NS_TEST_JIT_INDIRECT_FALLTHROUGH=1 */
bool ppc_jit_aarch64_test_indirect_lookup(uint8_t *ram, size_t size,
    powerpc_registers *regs);   /* #2927 C4 stage 2, NS_TEST_JIT_INDIRECT_LOOKUP=1 */
bool ppc_jit_aarch64_test_ras_edge(uint8_t *ram, size_t size,
    powerpc_registers *regs);   /* #36 Wave 2, NS_TEST_JIT_RAS_EDGE=1 */
bool ppc_jit_aarch64_test_xlate_straddle(uint8_t *ram, size_t size,
    powerpc_registers *regs, const ppc_jit_xlate_stwcx_host *host);
bool ppc_jit_aarch64_test_self_loop_sink_cr_mem(uint8_t *ram, size_t size,
    powerpc_registers *regs, const ppc_jit_xlate_stwcx_host *host);
bool ppc_jit_aarch64_test_guest_clock_latch(uint8_t *ram, size_t size,
    powerpc_registers *regs);   /* #2927 C4 step 3a, NS_TEST_JIT_GUEST_CLOCK_LATCH=1 */
bool ppc_jit_aarch64_test_arena_lookup(uint8_t *ram, size_t size, powerpc_registers *regs,
    bool (*check_spcflags)(int depth));   /* #2927 C4 stage 3b, NS_TEST_JIT_ARENA_LOOKUP=1 */
bool ppc_jit_aarch64_test_flush_wake(uint8_t *ram, size_t size, powerpc_registers *regs,
    bool (*check_at_depth)(int depth));   /* #2967, NS_TEST_JIT_FLUSH_WAKE=1 */
bool ppc_jit_aarch64_test_flush_gap(uint8_t *ram, size_t size,
    powerpc_registers *regs);   /* #2967 census, NS_TEST_JIT_FLUSH_GAP=1 */
int ppc_jit_aarch64_test_entry_poll_flag(uint8_t *ram, size_t size,
    powerpc_registers *regs, uint32_t flag);   /* #2975, NS_TEST_HOST_QUIT_DEPTH=1 */
bool ppc_jit_aarch64_test_installer_psn_fix(uint8_t *ram, size_t size,
    powerpc_registers *regs);   /* #3245, NS_TEST_JIT_INSTALLER_PSN_FIX=1 */
bool ppc_jit_aarch64_test_access_pc(uint8_t *ram, size_t size,
    powerpc_registers *regs);   /* #3161, NS_MMIO_THUNK_SELFTEST=access_pc */
bool ppc_jit_aarch64_test_skip_poll_cycle(uint8_t *ram, size_t size,
    powerpc_registers *regs);   /* #1952, NS_TEST_JIT_SKIP_POLL_CYCLE=1 */
void ppc_jit_aarch64_test_fail_next_insert(void);
/* Cheap query: does a complete native block exist for this PC? */
bool ppc_jit_aarch64_has_block(uint32_t pc);
/* Cheap query: is this PC in the JIT's compilable domain (RAM or registered ROM)?
 * Used by the interpreter inner loop to hand execution back to the dispatcher. */
bool ppc_jit_aarch64_is_compilable(uint32_t pc);
/* Coherent-Memory (XLATE) high-VA decode-cache -> JIT handoff (default ON;
 * NS_JIT_XLATE_HIGH_VA_HANDOFF=0 restores the static range-only handoff and
 * outer-loop redecode edge).
 *  - ppc_jit_aarch64_xlate_handoff_active(): true iff the native code cache is
 *    live, Coherent Memory (ns_xlate_armed) is active, and the switch is enabled.
 *  - ppc_jit_aarch64_is_compilable_at(pc, msr): extends ppc_jit_aarch64_is_compilable(pc)
 *    with a pure read-only peek of the 2048-entry XLATE fetch-class memo for mapped
 *    guest VAs in [0, 0x50000000) backed by physical frames in [RAMBase, RAMBase+RAMSize).
 *    Never calls guest_xlate_fetch_pa (zero PTE R-bit or TLB fault side effects).
 *  - ppc_jit_aarch64_is_xlate_mapped_compilable(pc, msr, xl_pa): cold/evicted-memo
 *    companion called only after skip_jit's ns_xlate_dcache_gate() has already validated
 *    an existing NS_XL_IR1_MAPPED decode-cache block at `pc` with physical address `xl_pa`. */
bool ppc_jit_aarch64_xlate_handoff_enabled(void);
bool ppc_jit_aarch64_xlate_handoff_active(void);
void ppc_jit_aarch64_xlate_handoff_reload(void);
bool ppc_jit_aarch64_is_compilable_at(uint32_t pc, uint32_t msr);
bool ppc_jit_aarch64_is_xlate_mapped_compilable(uint32_t pc, uint32_t msr, uint32_t xl_pa);
void ppc_jit_aarch64_note_dcache_handoff_reuse(void);
void ppc_jit_aarch64_xlate_handoff_counts(uint64_t *out_memo_hits,
                                          uint64_t *out_gate_hits,
                                          uint64_t *out_dcache_reused);
extern "C" void ppc_jit_aarch64_xlate_handoff_report(void);
bool ppc_jit_aarch64_test_seed_xl_deferred_decline(uint32_t pc,
                                                   uint32_t real_frame_pa,
                                                   uint32_t fake_frame_pa);

typedef void (*ppc_jit_entry_fn)(void *regs);

/* #36 GO #3: Host RAS software ring offsets inside powerpc_registers (RSTATE).
 * Pinned by static_asserts in ppc-cpu.cpp. */
#define PPC_JIT_PPCR_RAS_TOP  1308u
#define PPC_JIT_PPCR_RAS_RING 1312u
#define PPC_JIT_RAS_ENTRIES   64u

/* C->JIT entry boundary helper (#36 Item #9):
 * Compiled JIT blocks allocate the full unified 24-register FP/VR pool
 * (V8..V31) without emitting per-block prologue/epilogue STP/LDP D8..D15
 * (~10.8% code-cache bloat). Listing v8..v15 in the asm clobber set tells
 * the C++ compiler to preserve AAPCS64 callee-saved D8..D15 ONCE in the
 * enclosing C function's prologue/epilogue, adding zero instructions to
 * compiled JIT blocks and zero instructions to the inner dispatch loop.
 * Every C->JIT invocation must go through ppc_jit_invoke(). */
static __attribute__((always_inline)) inline void
ppc_jit_invoke(ppc_jit_entry_fn fn, void *regs)
{
#if defined(__aarch64__)
	register void *x0_regs __asm__("x0") = regs;
	register ppc_jit_entry_fn x16_fn __asm__("x16") = fn;
	__asm__ __volatile__(
		"blr %[fn]\n"
		: [regs] "+r"(x0_regs), [fn] "+r"(x16_fn)
		:
		: "x1", "x2", "x3", "x4", "x5", "x6", "x7",
		  "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15",
		  "x17",
#if !defined(__APPLE__)
		  "x18",
#endif
		  "x30",
		  "v0", "v1", "v2", "v3", "v4", "v5", "v6", "v7",
		  "v8", "v9", "v10", "v11", "v12", "v13", "v14", "v15",
		  "v16", "v17", "v18", "v19", "v20", "v21", "v22", "v23",
		  "v24", "v25", "v26", "v27", "v28", "v29", "v30", "v31",
		  "cc", "memory"
	);
#if defined(SHEEPSHAVER) && !defined(PPC_JIT_STANDALONE_HARNESS)
	/* #36 GO #3: clear Host RAS ring depth on every C->JIT exit so stale
	 * host_x30 pointers never survive C dispatches, EMUL_OPs, or exceptions. */
	*(uint32_t *)((uint8_t *)regs + PPC_JIT_PPCR_RAS_TOP) = 0u;
#endif
#else
	fn(regs);
#endif
}

/* Dispatch fast path: return the native entry point for an already-compiled
 * complete block, or NULL.  Hash lookup only — never compiles. */
ppc_jit_entry_fn ppc_jit_aarch64_lookup_fast(uint32_t pc);
/* Return the PPC instruction count for an already-compiled block, or 0.
 * Used by NS_JIT_VERIFY to re-run the same number of interpreter steps. */
int ppc_jit_aarch64_lookup_n_insns(uint32_t pc);
/* CPU-thread-only observation of an existing profiler slot. Never allocates,
 * resets, enables profiling or changes generated code; false means unavailable. */
bool ppc_jit_aarch64_profile_counts(uint32_t pc, uint64_t *generated, uint64_t *dispatch);
/* Register the (immutable) Mac ROM as a second JIT-compilable range. */
void ppc_jit_aarch64_set_rom_range(uint32_t guest_base, uint32_t size, const uint8_t *host_base);
void ppc_jit_aarch64_register_boot_owned_range(uint32_t guest_base, uint32_t size);
void ppc_jit_aarch64_clear_boot_owned_ranges(void);

/* Compilation stats for heartbeat logging */
uint32_t ppc_jit_aarch64_blocks_compiled(void);
/* Live stats for status bar display */
void ppc_jit_aarch64_get_stats(int *out_blocks, int *out_pool_size,
                               size_t *out_cache_used, size_t *out_cache_total);

/* Snapshot the gated JIT store TraceDB at a host action boundary. `head` is
 * the next store sequence and therefore partitions the drained exact-writer
 * records without adding a second framebuffer-store hook. `generation`
 * distinguishes sequence numbers reused after reset_window(). */
extern "C" bool ppc_jit_tracedb_status(uint64_t *head, uint64_t *capacity,
                                        uint64_t *overflow, uint64_t *generation);
extern "C" bool ppc_jit_tracedb_reset_window(void);
extern "C" bool ppc_jit_tracedb_match(uint64_t begin, uint64_t end,
	uint32_t pc, uint32_t address, uint32_t value, uint32_t size,
	uint64_t *first_sequence, uint32_t *matches);
extern "C" bool ppc_jit_tracedb_range_count(uint64_t begin, uint64_t end,
	uint32_t address, uint32_t bytes, uint64_t *last_sequence,
	uint32_t *last_pc, uint32_t *last_value, uint32_t *matches);

/* Phase-local execution profile control. Requests may arrive from the SDL/RPC
 * thread; apply_pending() is called only by the emulation thread. */
enum {
	PPC_JIT_PROFILE_PHASE_START = 1,
	PPC_JIT_PROFILE_PHASE_STOP = 2,
};
bool ppc_jit_aarch64_profile_phase_request(int action, uint64_t *out_epoch);
void ppc_jit_aarch64_profile_phase_apply_pending(void);
void ppc_jit_aarch64_profile_phase_status(uint64_t *out_requested_epoch,
	uint64_t *out_applied_epoch, int *out_state, uint64_t *out_generation);
void ppc_jit_aarch64_profile_phase_get_json(char *buf, int bufsz, int top_n);

/* Capacity/saturation query for the end-of-session [SATURATION] report.
 * high_water values are peak occupancy, retained ACROSS cache flushes (which
 * reset the live pools), so a session that saturated and then recycled is still
 * reported as having bound. Any out_* pointer may be NULL. */
void ppc_jit_aarch64_saturation(int *out_chain_high_water, int *out_chain_limit,
                                unsigned long long *out_chain_dropped,
                                int *out_bc_high_water, int *out_bc_limit,
                                unsigned long long *out_cache_flushes);

/* #2601 code-arena occupancy for [SATURATION] and [HB]. peak_used survives full
 * resets (sampled at each reset and at query time, no per-block cost);
 * forced_flushes counts non-explicit full resets (capacity, pool, insert) and
 * pool_full counts "block metadata pool full" events on either flush path.
 * Any out_* pointer may be NULL. Observation only. */
void ppc_jit_aarch64_code_cache_occupancy(size_t *out_peak_used, size_t *out_used,
                                          size_t *out_capacity,
                                          unsigned long long *out_forced_flushes,
                                          unsigned long long *out_pool_full);

/* #2601: number of "[JIT-CACHE] warning:" flush-thrash advisories printed. */
unsigned long long ppc_jit_aarch64_thrash_warnings(void);

/* Resolve a faulting native address through the current live block registry.
 * This is crash-report metadata only; it never changes dispatch or codegen. */
extern "C" bool ppc_jit_aarch64_native_owner(
	const void *host_pc, uint32_t *out_guest_pc, uint32_t *out_guest_insns,
	size_t *out_native_offset, size_t *out_native_size);
/* Snapshot/lookup helpers for PT_PROF (NS_M18_PC_PROF): check whether a host PC
 * lies inside the JIT code cache and resolve chained-block host PCs to their
 * owning guest PPC block PC in O(log N). */
extern "C" bool ppc_jit_aarch64_host_in_code_cache(uint64_t host_pc);
extern "C" void ppc_jit_aarch64_host_pc_map_capture(void);
extern "C" bool ppc_jit_aarch64_host_pc_lookup(uint64_t host_pc, uint32_t *out_guest_pc);
/* #15 CPU census (NS_JIT_EXIT_CENSUS, default off): why_before tags & exit counters. */
extern "C" volatile uint8_t ns_jit_exit_why_tag;
extern "C" volatile uint32_t ns_jit_exit_why_pc;
extern "C" int ns_jit_exit_census_armed(void);
extern "C" void ns_jit_exit_census_note_exit(
	uint8_t cause, const char *mnemo, uint32_t opcode, uint32_t pc_val, uint32_t why_sig);
extern "C" void ns_jit_exit_census_note_block_fallback(uint8_t reason);
extern "C" void ns_jit_exit_census_dump(void);
/* Default-off compile-time source/native interval receipt for a fatal JIT PC. */
extern "C" void ppc_jit_aarch64_fatal_map_dump(const void *host_pc, FILE *stream);
extern "C" void ppc_jit_aarch64_target_entry_fatal_dump(FILE *stream);
/* Optional exact integer-load site and base receipt from the native fault bank. */
extern "C" void ppc_jit_aarch64_fatal_operands_dump(
	const void *host_pc, const uint64_t *host_x, FILE *stream);

bool ppc_jit_aarch64_compile(
	uint32_t pc,
	const uint8_t *ram,
	size_t ramsize,
	ppc_jit_block *out
);
void ppc_jit_aarch64_chrp_test_reset(void);
unsigned ppc_jit_aarch64_chrp_test_hits(uint32_t *pc, uint32_t *r4,
	uint32_t *r9, uint32_t *lane);

/* Compile an immediate-use block whose every source word comes from the
 * private live instruction session.  This path performs no PC-only lookup,
 * publication, native-map registration, or chaining.  The caller must finalize
 * the consuming session once, after this returns at the last point immediately
 * before native entry. */
ppc_jit_aarch64_canonical_compile_result
ppc_jit_aarch64_compile_canonical(
	uint32_t pc,
	newsheep::nkdr::internal::GuestInstructionJitLiveSession *session
);

/* Fixture-only snapshot of the immediately published canonical block. It is
 * available only inside the authority-dispatch lexical scope and only when the
 * access-ledger callback shape is requested; it never exposes production code. */
bool ppc_jit_aarch64_canonical_fixture_copy_code(
	uint8_t *out, size_t capacity, size_t *out_size);

/* Shape/storage epoch for the #1151 canonical translation cache: it changes
 * whenever a retained canonical code pointer could stop being what this PC
 * would compile to today (full code-cache flush; VM-activation boundary
 * arming flip). */
extern "C" uint64_t ppc_jit_aarch64_canonical_shape_epoch(void);

extern "C" void * volatile gs_regs_ptr;
bool ppc_jit_aarch64_test_guest_cycle_sampler(uint8_t *ram, size_t size,
	powerpc_registers *regs);   /* #3040, NS_TEST_JIT_GUEST_SAMPLER=1|loop */

/* Bounded NS_TEST_HEX compile-only fixture, never a general cache mutator. */
bool ppc_jit_aarch64_test_retry_line_unlink(uint32_t pc);
int ppc_jit_routing_bound_mode();
extern bool ppc_jit_routing_bound_canonical;
uint32_t ppc_jit_routing_bound_word();
void ppc_jit_routing_bound_run(uint32_t pc,const uint8_t *ram,size_t size,
    newsheep::nkdr::internal::GuestInstructionJitLiveSession *session);
bool ppc_jit_aarch64_test_ea_wrap(uint8_t *ram, size_t size, powerpc_registers *regs,
    void (*interp_one)(void *ctx, uint32_t op, uint32_t pc), void *interp_ctx);
bool ppc_jit_aarch64_test_rev_cancel(uint8_t *ram, size_t size, powerpc_registers *regs,
    void (*interp_one)(void *ctx, uint32_t op, uint32_t pc), void *interp_ctx);
bool ppc_jit_aarch64_test_same_page_ebb(uint8_t *ram, size_t size, powerpc_registers *regs,
    void (*interp_one)(void *ctx, uint32_t op, uint32_t pc), void *interp_ctx);

#endif /* __aarch64__ */
#endif /* PPC_JIT_H */
