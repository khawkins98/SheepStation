/*
 *  ppc-jit-internal.h — Internal AArch64 JIT compiler context and cross-TU declarations
 */

#ifndef PPC_JIT_INTERNAL_H
#define PPC_JIT_INTERNAL_H

#include "ppc-codegen-aarch64.h"

struct JitCompilerState {
	A64EmitContext emit;

	inline uint32_t *cursor() const { return emit.code_ptr; }
	inline void set_cursor(uint32_t *p) { emit.code_ptr = p; }
	inline void emit32(uint32_t insn) { a64_emit32(emit, insn); }
};

static inline void emit32(JitCompilerState &jit, uint32_t insn)
{
	a64_emit32(jit.emit, insn);
}

#include "sysdeps.h"
#include "prefs.h"
#include "vm_shadow_map.h"
#include "vm_data_realm.h"
#include "ppc_legacy_jit_data_policy.h"
#include "core99_native_route.hpp"
#include "ns_loader_read_observer.h"
#include "paged_mmu_live.h"
#include "ns_memretry_token.h"   /* #1621 Option 1 (NS_MEMRETRY_TOKEN_ROUTE) */
#include "ns_virt_tick.h"        /* #1950 NS_VIRT_TICK=icount work counter (armed-only codegen) */
#include "ns_icount.h"           /* #1951 NS_ICOUNT_EXACT per-exit instruction charge (armed-only codegen) */
#include "guest_clock.h"         /* #1981 NS_GUEST_CLOCK=cpu checkpoint poll (armed-only codegen) */
#include "ns_virt_events.h"      /* #1999/#2000 NS_VIRT_EVENTS=cpu ring poll (armed-only codegen) */
#include "cpu_pace.h"            /* WB-2: armed-only 4 ms CPU speed pacer poll (TBNZ #12) */
#include "mmio_access_pc.h"      /* #3161 compile-time host-site -> guest-PC map */
#include "cpu_emulation.h"
#include "jit-target-entry-ring.hpp"
/* #1249: the pinned vector-custody site list gets exactly one owner. This
 * header is header-only for our use (ns_m18_vector::exact_instruction is inline
 * and calls nothing; the rest of the header is declarations), so the standalone
 * codegen harness -- which has no machine layer to link against -- compiles it
 * too. Including it instead of copying the (pc, opcode) pairs IS the fix: the
 * previous copy in this file carried two of the three pinned sites and nothing
 * in the source said so. */
#include "vector_unavailable.h"
#include "vec_unavailable_nk.h"   /* #1286 NS_VEC_GATE: compile_one refusal */
#if defined(SHEEPSHAVER) && !defined(PPC_JIT_STANDALONE_HARNESS)
#include "ns_cpu_model.h"         /* #3599: decline AltiVec ops natively on G3 */
#include "ns_detlog.h"            /* #15: skip native mftb when detlog observes execute_mftbr */
extern uint32 PVR;
extern "C" uint64_t pk_guest_tb(void);
extern "C" const void *ns_ppc_active_cache_range_ptr;
#endif
#if !defined(PPC_JIT_STANDALONE_HARNESS)
extern "C" int ns_cpu_state_snapshot_enabled(void);
#include "nk_integrity_observer.h"
extern "C" uint32_t ns_nk_usable_top; /* existing #1621 upper-RAM floor */
#endif

/* #1621 S1a (NS_M18_BLUE_VIEW=low, default off): the legacy JIT's emission gate
 * for the static low-memory alias (s1_lowmem_view.h).  Set once by main_unix.cpp
 * ns_s1_arm before any block is translated and never cleared, so every block
 * carries the S1 base swap or none does; 0 emits nothing (NS_JIT_EMIT_DIGEST). */
#include "s1_lowmem_view.h"
#include "ns_jit_flush_latch.h"   /* #2927 C4: receipt counts */
#include "ns_jit_exit_census.h"  /* #15 CPU census: why_before + FP slow + fallback accounting */
#if !defined(PPC_JIT_STANDALONE_HARNESS)
#include "guest_xlate.h"   /* B-prime XLATE JIT lane */
#include "ns_xlate_fetch_memo.h"   /* fetch-class memo entry, shared with ppc-execute.cpp */
#include "ns_ilk_verify.h"   /* #3218 review: shadow verify slot */
#include "wp4_ext_trial.h"   /* #3117 bounded arena-poll trial site list */
#endif

extern "C" {
extern volatile uint32_t ns_s1_jit_mode;
extern uint64_t ns_s1_jit_sites, ns_s1_jit_sites_refused, ns_s1_jit_chain_suppressed;

}
#if defined(PPC_JIT_STANDALONE_HARNESS)
extern "C" {
extern volatile uint32_t ns_m18_vm_shadow_active_flag;
extern volatile uint32_t ns_m18_vm_shadow_jit_flush_pending;
extern NsVmShadowActiveGeometry ns_m18_vm_shadow_geometry;
}
#endif
#ifdef __aarch64__

/* Pull in the build configuration so the guest-memory addressing model
 * (NATMEM_OFFSET / DIRECT_ADDRESSING / REAL_ADDRESSING) is visible here. The
 * JIT prologue loads JIT_MEM_BASE (derived below) into the memory-base
 * register; without this, NATMEM_OFFSET is invisible and the JIT would emit a
 * base of 0 and fault under DIRECT addressing. */
#if defined(HAVE_CONFIG_H) && defined(__has_include)
#  if __has_include("config.h")
#    include "config.h"
#  endif
#elif defined(HAVE_CONFIG_H)
#  include "config.h"
#endif

#include <stdint.h>
#include <stddef.h>
#include <errno.h>
#include <algorithm>
#include <atomic>
#include <mutex>
#include <unordered_map>
#include <string>
#include <vector>
#include <pthread.h>
#include <unistd.h>
#include <dlfcn.h>
#if defined(__APPLE__)
#include <mach/mach.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fenv.h>
#include <math.h>
#include <sys/mman.h>
#include <time.h>

extern double pjit_elapsed_s();
#define JIT_LOG(fmt, ...) fprintf(stderr, "[JIT %.2fs] " fmt "\n", pjit_elapsed_s(), ##__VA_ARGS__)
#include "ppc-jit.h"
extern NsJitExitCensusState s_jit_exit_census;
static inline bool jit_exit_census_armed(void) { return ns_jit_exit_census_armed() != 0; }
#include "wp4_context_native.h"
#include "wp4_path_census.h"
#include "nk_kdp.h"
#include "edp_redirect.h"   /* #1620 T1a forge EDP page redirect (W-B, W-J) */
#include "ppc-codegen-aarch64.h"
#include "ppc-logical-imm.hpp"
#include "ppc-rlwimi-bfi.hpp"
#include "ppc-fast-appletalk.hpp"
#include "ppc-installer-psn-fix.hpp"
#include "jit_phase_requested_state.h"
#include "jit_phase_work_state.h"
#include "jit_native_phase_map.h"
#include <new>
#include <unistd.h>
#include <pthread.h>
#include "jit_interp_ranges.h"
#include "jit_sfx_queue_probe.h"
#include "jit_phase_span_state.h"
#include "jit-target-cache.hpp"
#include "vm_alloc.h"
#include "cpu/vm.hpp"
#include "ns_wp3_arena_census.h"
#include "ns_wp3_bridge.h"
#include "arena_tracedb.h"   /* L3 trace DB: JIT-inline (arena) store capture, gated NS_M18_TRACEDB_JIT */
#include "../../../../guest_dsi_live.h"
#include "../../../../../include/nk_dr_boundary_observer.h"
#include "ns_fp_tbstore_watch.h" /* #1959 step 2: NS_FP_TBSTORE_WATCH declines double FP stores */
extern unsigned long long ns_fptb_jit_declined;
extern unsigned long long ns_fptb_jit_native_sites;
#if !defined(PPC_JIT_STANDALONE_HARNESS)
#include "machine_profile.h"
#include "../../../../guest_instruction_jit_live.h"
#include "../../../../opcode_test_authority.h"
#endif

/* ---- Shared JIT feature includes ---- */
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
#include "fmc_lanes_core.h"   /* #1621 S0: the JIT lane ids (emit_fmc_jit_lane) */

#endif
#if (defined(NS_MMIO_BACKPATCH) && !defined(PPC_JIT_STANDALONE_HARNESS))
#include "mmio_bus.h"

#endif
#include "ns_dispatch_observe.h"   /* NS_DOBS_* bit names for [JIT-FASTPATH] */
#if !((!defined(PPC_JIT_STANDALONE_HARNESS)))
#include "ns_ilk_verify.h"   /* the standalone harness has no RAM stub; the dispatcher still links these */

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
#include "ns_2337_shutdown_history.h"

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
#include "ns_contract_tripwire.h"   /* #2927 WP2: ns_contract_tripwire_wants_sysreg_bridge */

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
#include "ns_wp4_program_exc.h"     /* #3117: privileged trial keeps sysreg moves bridged */

#endif
#if defined(NS_MMIO_BACKPATCH)
#include "a64_mmio_decode.h"

#endif
#if defined(NS_MMIO_BACKPATCH)
#include "mmio_bus.h"   /* C++ linkage MMIOBusRead/Write/Count* — do NOT re-declare extern "C" */

#endif
#if defined(NS_MMIO_BACKPATCH)
#include <assert.h>     /* helper immediate-range insurance (compiled out under NDEBUG) */

#endif

/* ---- Shared defines, types, constexprs, and extern variables (source order) ---- */
extern uint8_t  *jit_cache_base;
extern size_t    jit_cache_size;
extern uint32_t *jit_cache_wp;
extern uint32_t *jit_cache_end;
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
static constexpr size_t JIT_STUB_ISLAND_OFFSET = 0x07fdc000u;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
static constexpr size_t JIT_STUB_ISLAND_SIZE   = 0x00004000u;

#endif
extern uint32_t *s_stub_island_start;
extern uint32_t *s_stub_island_end;
enum GsR24Loc : uint8_t {
	GS_R24_MEM_X0     = 0,
	GS_R24_MEM_X20    = 1,
	GS_R24_FIXED_REGS = 2,
	GS_R24_REG_BASE   = 0x10,
	GS_R24_NONE       = 0xFF
};
struct GsR24Span {
	uint32_t lo;
	uint32_t hi;
	uint8_t  loc;
	uint8_t  pad[3];
};
struct GsExtent { uint32_t lo, hi, pc, first_word, last_word, first_span, last_span; };
static constexpr unsigned GsBlockLimit = 524288, GsWordLimit = 4194304, GsSpanLimit = 4194304;
extern int gs_armed_state;
extern bool gs_r24_test_capture;
extern std::vector<GsR24Span> gs_r24_last_spans;
extern uint32_t gs_r24_last_code_bytes;
extern uint64_t gs_bad_spans;
extern GsExtent *gs_blocks;
extern unsigned gs_nr_blocks, gs_nr_spans;
extern uint64_t gs_dropped_blocks;
void gs_r24_block_begin(const uint32_t *code_start, bool in_arena);
void gs_r24_set(JitCompilerState &jit, uint8_t new_loc);
void gs_r24_note_evict(JitCompilerState &jit, int ppc_reg);
void gs_r24_note_load(JitCompilerState &jit, int ppc_reg, int host_reg);
void gs_r24_note_store(int ppc_reg, int host_reg);
void gs_r24_note_flush_all(JitCompilerState &jit);
void gs_r24_note_reset(void);
uint8_t gs_r24_save(void);
void gs_r24_restore(JitCompilerState &jit, uint8_t saved_loc);
void gs_r24_block_finish(const uint32_t *code_end);
bool gs_r24_spans_valid(const GsR24Span *spans, size_t n, uint32_t code_bytes);
void guest_probe_note_stub(const uint32_t *, const uint32_t *, uint32_t);
void gs_add_extent(uint32_t lo, uint32_t hi, uint32_t pc);
struct jit_compile_policy {
	bool canonical;
	bool allow_chaining;
	bool allow_publication;
};
extern const jit_compile_policy *s_jit_compile_policy;
struct jit_compile_policy_scope {
	explicit jit_compile_policy_scope(const jit_compile_policy *policy)
		: previous(s_jit_compile_policy)
	{
		s_jit_compile_policy = policy;
	}
	~jit_compile_policy_scope()
	{
		s_jit_compile_policy = previous;
	}
	const jit_compile_policy *previous;
};
#define JIT_BC_POOL     524288              /* physical capacity for same-binary large-working-set experiments (#36) */
extern uint32_t jit_chain_break_pc;
extern bool jit_chain_break_armed;
extern bool jit_vm_activation_boundaries_armed;
#define JIT_EPILOGUE_FIRST_LDP 0xA8C173FBU
#define JIT_RAS_CALL_UNPATCHED_B 0x14000008u
#define JIT_CHAIN_SITE_POOL 1048576
struct jit_chain_site {
	uint32_t  target_pc; /* PPC PC this site wants to chain to */
	uint32_t *patch_loc; /* ARM64 addr where B<chain_code> was (or will be) written */
	uint32_t  owner_pc;  /* PPC leader of the translation containing patch_loc */
	uint32_t *owner_code;/* exact ABI entry; distinguishes refreshed translations */
	bool      patched;   /* true = B<chain_code> is live at patch_loc */
	bool      active;    /* registered in a target bucket; false = reusable slot */
	bool      owner_live_when_patched; /* observer classification, no behavior */
	/* #2871 perf3: an XLATE cross-page RAM edge carries an inline guard before patch_loc
	 * (emit_xl_cross_chain_guard).  0 = no guard (every other site), 1 = IR=1 memo-key guard
	 * whose expected key literal sits at patch_loc[JIT_XL_CROSS_LIT_WORDS], 2 = IR=0 guard.
	 * Only ns_xl_repatch_refused reads it; a site recorded by any other path keeps 0, which
	 * that check refuses for a cross-page edge (fails closed). */
	uint8_t   xl_guard;
	bool      is_call;   /* #36 GO #3: true = Host RAS BL site (patches BL, reverts to B +8) */
	int       next;      /* next target-bucket site, or next reusable slot */
	int       page_prev; /* prev site in 4 KiB target-page bucket, -1 = head */
	int       page_next; /* next site in 4 KiB target-page bucket, -1 = end */
};
extern struct jit_chain_site chain_site_pool[JIT_CHAIN_SITE_POOL];
extern int chain_site_pool_next;
extern int chain_site_pool_limit;
extern uint64_t chain_sites_dropped;
extern uint64_t chain_sites_patched;
extern uint64_t jit_b_imm26_reach_misses;
extern uint32_t chain_site_compile_owner_pc;
extern uint32_t *chain_site_compile_owner_code;
struct jit_chain_owner_compile_scope {
	jit_chain_owner_compile_scope(uint32_t pc, uint32_t *code) {
		chain_site_compile_owner_pc = pc;
		chain_site_compile_owner_code = code;
	}
	~jit_chain_owner_compile_scope() {
		chain_site_compile_owner_pc = 0;
		chain_site_compile_owner_code = NULL;
	}
};
#define JIT_CHAIN_WATCH_MAX 8
struct jit_chain_watch {
	uint32_t pc;
	uint64_t recorded;   /* sites successfully registered for this target */
	uint64_t dropped;    /* registration attempts refused (pool saturated) */
	uint64_t patched;    /* cumulative transitions to a live direct branch */
	uint64_t reverted;   /* live branches reverted by range invalidation */
	int      live;       /* currently-live direct branches (patched - reverted) */
};
extern struct jit_chain_watch chain_watch[JIT_CHAIN_WATCH_MAX];
extern int chain_watch_n;
struct jit_bc_entry {
	uint32_t  pc;         /* PPC address this block was compiled from */
	uint32_t *code;       /* normal ABI entry point (with prologue) */
	/* #3174: chain_code directly follows code so the inline jump-cache probes and the RAM-target
	 * stub read both with ONE LDP (one fewer instruction per probe hit); a static_assert at
	 * emit_ldp_code_chain pins the adjacency.  No code depends on the field order otherwise
	 * (every access is by name or offsetof; no positional initializer exists). */
	uint32_t *chain_code; /* chain entry point (after prologue, for direct chaining) */
	uint32_t *code_end;   /* one past the generated native block */
	int       n_insns;    /* number of compiled PPC instructions */
	bool      complete;   /* true iff every instruction in block is native */
	int       next;       /* index of next entry in chain, -1 = end */
	struct jit_fatal_map *fatal_map; /* optional compile-time source/native intervals */
	uint32_t  xl_key;     /* B-prime XLATE (frame page | mode) this block was compiled under;
	                       * 0xffffffff = none recorded (every insert resets it) */
	int       page_next;  /* next entry in 4 KiB leader-page bucket, -1 = end (#3493) */
};
static constexpr uint32_t JIT_RETRY_SC_PC = 0x00f1591cu;
static constexpr uint32_t JIT_RETRY_SC_WORDS[2] = {0x3800fffdu, 0x44000002u};
extern bool jit_retry_sc_incoming_dispatch;
struct JitRetryScContext {
    uint64_t generation, emu_base;
    uint32_t s1, shadow, ea, pa, size, union_end, mode;
    uint64_t tail_base;
    bool activation, logging, routing, incoming_dispatch;
};
struct JitRetryScBody {
    jit_bc_entry *entry;
    uint32_t *code, *end, *chain;
    const uint8_t *ram;
    size_t ram_size;
    JitRetryScContext context;
    bool dormant, unchained;
    uint32_t xl_key;   /* #2871: XLATE (frame, mode) key at capture (jit_retry_cert_key) */
};
extern bool jit_retry_sc_enabled;
extern JitRetryScBody jit_retry_sc;
extern uint64_t jit_retry_sc_hits , jit_retry_sc_refused;
struct JitRetryScLedger { uint64_t constructors,revived,refused; bool saturated; };
extern JitRetryScLedger jit_retry_sc_total,jit_retry_sc_start;
struct JitRetainedBodyContext {
    uint64_t generation, emu_base;
    uint32_t s1, shadow, ea, pa, size, union_end, mode;
    uint64_t tail_base;
    bool activation, logging, routing;
};
struct JitRetainedBodyCertificate {
    jit_bc_entry *entry;
    uint32_t *code, *end, *chain;
    const uint8_t *ram;
    size_t ram_size;
    JitRetainedBodyContext context;
    bool dormant, unchained;
    uint32_t xl_key;   /* #2871: XLATE (frame, mode) key at capture (jit_retry_cert_key) */
};
extern bool jit_retry_tail_enabled;
struct JitRetryTailShape { uint32_t pc; unsigned n; uint32_t words[6]; };
extern const JitRetryTailShape JIT_RETRY_TAIL_BRIDGED_SPRG[4];
extern const JitRetryTailShape JIT_RETRY_TAIL_NATIVE_SPRG[2];
extern const JitRetryTailShape *jit_retry_tail_shape;
extern unsigned jit_retry_tail_count;
extern JitRetainedBodyCertificate jit_retry_tail[4];
struct JitRetryTailLedger { uint64_t constructors[4],revived[4],refused[4]; bool saturated; };
extern JitRetryTailLedger jit_retry_tail_total,jit_retry_tail_start;
extern uint64_t jit_retry_tail_captures,jit_retry_tail_dormant,jit_retry_tail_hits,jit_retry_tail_refused;
extern uint64_t jit_retry_tail_shape_misses;
struct jit_fatal_word {
	uint32_t native_begin, native_end; /* offsets from the live block's code */
	uint32_t guest_pc, source_op;
};
enum jit_fatal_load_form : uint8_t {
	JIT_FATAL_LOAD_D,
	JIT_FATAL_LOAD_X,
	JIT_FATAL_LOAD_UPDATE,
	JIT_FATAL_LOAD_MULTI
};
struct jit_fatal_load_site {
	uint32_t native_offset, native_word;
	uint32_t guest_pc, source_op;
	uint8_t width, ea_host, base_host, index_host;
	uint8_t form, base_ppc, index_ppc, reserved;
};
struct jit_fatal_map {
	uint64_t generation;
	uint32_t count;
	uint32_t bytes;
	uint32_t load_site_count;
	uint32_t load_site_unmeasured; /* 0=complete, 1=site cap, 2=heap cap */
	jit_fatal_word words[1];
};
static constexpr size_t JIT_FATAL_MAP_CAP = 64u * 1024u * 1024u;
extern bool jit_fatal_map_armed;
extern size_t jit_fatal_map_bytes;
extern uint64_t jit_fatal_map_unmeasured;
extern struct jit_bc_entry jit_bc_pool[JIT_BC_POOL];
extern int jit_bc_pool_next;
#define JIT_BC_FRONT_SLOTS 65536
struct jit_bc_front_block {
	uint64_t ram_hits, ram_hits_ir0;
	struct jit_bc_entry *slot[JIT_BC_FRONT_SLOTS];
};
struct jit_bc_front_flat_entry {
	uint32_t pc;
	uint32_t xl_key;
	uint32_t *chain_code;
};
struct alignas(4096) jit_bc_front_flat_block {
	uint8_t pad[4096 - 16];
	uint64_t ram_hits, ram_hits_ir0;
	jit_bc_front_flat_entry slot[JIT_BC_FRONT_SLOTS];
};
extern struct jit_bc_front_flat_block s_jit_bc_front_flat_block;
extern struct jit_bc_entry *(&jit_bc_front)[JIT_BC_FRONT_SLOTS];
extern bool jit_bc_front_enabled;
#define JIT_BC_FRONT_SHIFT_LO 2
#define JIT_BC_FRONT_SHIFT_HI 18
extern bool jit_bc_fail_next_insert;
extern uint64_t jit_cache_flushes;
extern uint64_t jit_cache_forced_flushes;
extern bool jit_cache_receipt_enabled;
extern uint64_t jit_cache_receipt_ijit_blocks;
extern uint64_t jit_cache_receipt_ijit_bytes;
enum jit_cache_reset_reason {
	JIT_CACHE_EXPLICIT,
	JIT_CACHE_LEGACY_CAPACITY,
	JIT_CACHE_IJIT_CAPACITY,
	JIT_CACHE_LEGACY_POOL,
	JIT_CACHE_LEGACY_INSERT,
	JIT_CACHE_METADATA_ONLY,
};
#define JIT_DIRECT_ROM_SIZE    (0x00400000u >> 2) /* 1M entries (4 MiB ROM) */
#define JIT_DIRECT_ARENA_SIZE  (0x00100000u >> 2) /* 256K entries (1 MiB Arena) */
struct jit_direct_rom_block {
	uint64_t hits, hits_xl_ram;
	struct jit_bc_entry *table[JIT_DIRECT_ROM_SIZE];
};
struct jit_direct_arena_block {
	uint64_t hits, bcctr_hits;
	struct jit_bc_entry *table[JIT_DIRECT_ARENA_SIZE];
};
struct alignas(4096) jit_direct_arena_chain_block {
	uint8_t  pad[4096 - 16];
	uint64_t hits, bcctr_hits;
	uint32_t *chain_table[JIT_DIRECT_ARENA_SIZE];
};
extern struct jit_direct_rom_block s_direct_rom_block;
extern struct jit_direct_arena_block s_direct_arena_block;
extern struct jit_direct_arena_chain_block s_direct_arena_chain_block;
extern struct jit_bc_entry *(&g_direct_rom)[JIT_DIRECT_ROM_SIZE];
extern struct jit_bc_entry *(&g_direct_arena)[JIT_DIRECT_ARENA_SIZE];
enum {
	ARENA_FLAT_MUT_NONE = 0,
	ARENA_FLAT_MUT_DROP_INVAL_RANGE = 1,
	ARENA_FLAT_MUT_DROP_INVAL_PC = 2,
	ARENA_FLAT_MUT_ADMIT_INCOMPLETE = 3,
	ARENA_FLAT_MUT_DROP_FLUSH = 4
};
extern int s_arena_flat_mutant;
extern uint32_t      jit_rom_base;
extern uint32_t      jit_rom_size;
extern const uint8_t *jit_rom_host;
struct jit_boot_owned_range { uint32_t base, size; };
static const int JIT_BOOT_OWNED_RANGE_MAX = 9;
extern jit_boot_owned_range jit_boot_owned_ranges[JIT_BOOT_OWNED_RANGE_MAX];
extern int jit_boot_owned_range_count;
extern "C" uint64_t ns_m18_natmem_emu_base;  /* B2 step 4: HEAVY-on iff != 0 */
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern uint32_t s_xl_fetch_page;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern const uint8_t *s_xl_fetch_host;

#endif
extern int s_pk_arena_jit;
enum {
	ARENA_PIN_MUT_NONE = 0,
	ARENA_PIN_MUT_DROP_CODESTART_PRELOAD = 1,
	ARENA_PIN_MUT_DROP_POST_LDP_STORE = 2,
	ARENA_PIN_MUT_DROP_MISS_STORE = 3,
	ARENA_PIN_MUT_DROP_XLATE_SLOW_STORE = 4,
	ARENA_PIN_MUT_UPDATE_FORM_SLOW_CLOBBER = 5,
	ARENA_PIN_MUT_DROP_BLR_FLUSH = 6,
	ARENA_PIN_MUT_ALLOW_CROSS_ARENA_CHAIN = 7,
	ARENA_PIN_MUT_LR_FWD_STALE = 8,
	ARENA_PIN_MUT_DROP_XL_PRELOAD = 9,
	ARENA_PIN_MUT_DROP_EMULOP_XL_RELOAD = 10
};
extern int s_arena_pin_mutant;
#if !defined(JIT_ARENA_PIN_GPRS_DEFAULT)
#define JIT_ARENA_PIN_GPRS_DEFAULT 1

#endif
extern int s_arena_pin_gprs_enabled;
#if !defined(JIT_LR_FORWARD_DEFAULT)
#define JIT_LR_FORWARD_DEFAULT 1

#endif
extern int s_lr_forward_enabled;
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
#if !defined(JIT_ARENA_XL_HOIST_DEFAULT)
#define JIT_ARENA_XL_HOIST_DEFAULT 1

#endif

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern int s_arena_xl_hoist_enabled;

#endif
#if !defined(JIT_ARENA_DISPATCH_OPT_DEFAULT)
#define JIT_ARENA_DISPATCH_OPT_DEFAULT 1

#endif
extern int s_arena_disp_opt_enabled;
extern bool s_arena_bcctr_ft_allow_no_xlate;
#if !defined(JIT_ARENA_BCCTR_FT_DEFAULT)
#define JIT_ARENA_BCCTR_FT_DEFAULT 1

#endif
extern int s_arena_bcctr_ft_enabled;
extern int s_jit_arena_live_nzcv;
extern uint64_t s_arena_live_nzcv_bclr_fused;
extern uint64_t s_arena_live_nzcv_bcctr_fused;
extern uint64_t s_arena_bcctr_ft_sites;
extern bool s_arena_disp_opt_active;
#define RSHADOW_ARENA_HITS 6
#define RSHADOW_ARENA_MASK 7
#define RSHADOW_ARENA_TBL  8
extern uint64_t chain_skip_poll_cycle_refused;
extern int s_skip_poll_cycle_refuse;
extern int s_jit_exact_icache_flush;
extern int s_jit_complete_split_blocks;
extern bool s_rev_cancel_test_split;
extern bool jit_profile_enabled;
extern bool jit_rlwimi_bfi_enabled;
extern bool jit_phase_ledger_enabled;
extern uint16_t jit_prof_compile_vr_q_loads;
extern uint16_t jit_prof_compile_vr_q_stores;
static constexpr uint32_t jit_pointer_chase_words[] = {
	0x818c0000u, 0x892c0004u, 0x712900efu, 0x4082fff4u
};
extern bool jit_pointer_chase_armed;
extern uint32_t jit_pointer_chase_compiling_pc;
extern uint32_t jit_pointer_chase_ram_base;
extern uint32_t jit_pointer_chase_ram_size;
extern uint32_t jit_pointer_chase_executed;
#define JIT_PHASE_TOP_MAX 100
struct jit_phase_snapshot {
	uint64_t epoch;
	uint64_t generation_start;
	uint64_t generation_end;
	uint64_t total;
	uint64_t total_dispatch;
	uint64_t total_guest_insns;
	uint64_t total_a64_insns;
	uint64_t total_vr_state_q_loads;
	uint64_t total_vr_state_q_stores;
	uint64_t compile_attempts;
    JitRetryTailLedger retry_tail_start,retry_tail_end;
    JitRetainedBodyContext retry_tail_context_start,retry_tail_context_end;
    bool retry_tail_enabled,retry_tail_measured;
    JitRetryScLedger retry_sc_start,retry_sc_end;
    bool retry_sc_enabled,retry_sc_incoming;
	uint64_t compile_complete;
	uint64_t invalidation_calls;
	uint64_t invalidation_chain_sites_scanned;
	uint64_t invalidation_blocks_scanned;
	uint64_t invalidation_chains_reverted;
	uint64_t invalidation_blocks_invalidated;
	uint64_t invalidation_write_windows;
	uint64_t invalidation_flushed_bytes;
	JitPhaseChainSiteCounters chain_sites_start;
	JitPhaseChainSiteCounters chain_sites_end;
	JitPhaseChainSiteCounters chain_sites_delta;
	uint32_t chain_sites_limit;
	uint32_t unique_blocks;
	uint32_t top_n;
	double elapsed_s;
	jit_phase_block top[JIT_PHASE_TOP_MAX];
	uint32_t requested_n;
	jit_phase_block requested[JIT_PHASE_REQUEST_MAX];
	uint64_t span_total_ns;
	uint64_t span_min_ns;
	uint64_t span_max_ns;
	uint64_t span_entries;
	uint64_t span_completed;
	uint64_t span_unmatched_returns;
	uint64_t span_nested_entries;
	uint64_t span_stack_overflow;
	uint32_t span_open_depth;
	uint64_t span_union_ns;
	uint32_t span_clipped_start_depth;
	uint32_t span_clipped_end_depth;
	uint64_t span_max_entry_ordinal;
	uint32_t span_max_entry_gprs[JIT_PHASE_SPAN_ARG_COUNT];
};
extern jit_phase_snapshot jit_phase_frozen;
extern uint32_t jit_phase_auto_start_pc;
extern uint32_t jit_phase_auto_stop_pc;
#define PPCR_GPR(n) ((uint32_t)((n) * 4))
#define PPCR_GPR_HI(n) ((uint32_t)(128 + (n) * 4))  /* upper 32 bits for 64-bit G5 mode */
#define PPCR_CR     1024
#define PPCR_XER    1028
#define PPCR_XER_SO   1028
#define PPCR_XER_OV   1029
#define PPCR_XER_CA   1030
#define PPCR_XER_CNT  1031
#define PPCR_XER_CMP  1032  /* #3249: XER[16-23] compare byte, kept as the 7400 does */
#define PPCR_VRSAVE 1036
#define PPCR_FPSCR  1040
#define PPCR_LR     1044
#define PPCR_CTR    1048
#define PPCR_PC     1052
#define PPCR_SPCFLAGS 1056  /* basic_spcflags.mask — pending interrupt/event flags */
#define PPCR_RESERVE_VALID 1060
#define PPCR_RESERVE_ADDR  1064
#define PPCR_SRR0          1152
#define PPCR_SRR1          1156
#define PPCR_SPRG0         1068
#define PPCR_SR0           1160
#define PPCR_MSR           1224
#define PPCR_VSCR          1304
#define JIT_INPUT_EDGE_ARENA_LO 0x68060000u
#define JIT_INPUT_EDGE_ARENA_HI 0x68070000u
#define RSTATE  20   /* x20 = regs pointer (callee-saved) */
#define RMEMBASE 19  /* x19 = guest-memory base (VMBaseDiff); callee-saved */
#define RTMP0    0
#define RTMP1    1
#define RTMP2    2
#define RTMP3    3
#if (defined(REAL_ADDRESSING))
  #define JIT_MEM_BASE ((uint64_t)0)

#endif
#if !((defined(REAL_ADDRESSING))) && (defined(DIRECT_ADDRESSING) && defined(NATMEM_OFFSET))
  #define JIT_MEM_BASE ((uint64_t)NATMEM_OFFSET)

#endif
#if !((defined(REAL_ADDRESSING))) && !((defined(DIRECT_ADDRESSING) && defined(NATMEM_OFFSET))) && (defined(NATMEM_OFFSET))
  #define JIT_MEM_BASE ((uint64_t)NATMEM_OFFSET)

#endif
#if !((defined(REAL_ADDRESSING))) && !((defined(DIRECT_ADDRESSING) && defined(NATMEM_OFFSET))) && !((defined(NATMEM_OFFSET)))
  #define JIT_MEM_BASE ((uint64_t)0)

#endif
#define PPCR_FPR(n) ((uint32_t)(256 + (n) * 8))
#define RA_VEC_NUM_REGS  24
#define RA_VEC_FIRST_REG 8   /* V8..V31 (24 unified slots) */
#define RA_FP_NUM_REGS   8   /* legacy split-pool slice V16..V23 (slots 8..15) */
#define RA_FP_FIRST_REG  16
#define RA_VR_NUM_REGS   8   /* legacy split-pool slice V24..V31 (slots 16..23) */
enum ra_vec_kind_t : uint8_t {
	RA_VEC_FREE = 0,
	RA_VEC_FPR  = 1,
	RA_VEC_VR   = 2,
};
extern int           ra_fp_ppc_to_host[32];
extern int           ra_vr_ppc_to_host[32];
extern ra_vec_kind_t ra_vec_kind[RA_VEC_NUM_REGS];
extern int           ra_vec_host_to_ppc[RA_VEC_NUM_REGS];
extern bool          ra_vec_dirty[RA_VEC_NUM_REGS];
extern int           ra_vec_lru[RA_VEC_NUM_REGS];
extern int           ra_vec_clock;
extern uint32_t      ra_vr_nj_clean_mask;
#define RSHADOW_VSCR 15
extern bool          s_vscr_hoisted;
extern bool          s_vscr_sat_qc_armed;
extern int s_jit_altivec_fp_fast;
extern int s_jit_altivec_fp_spec;
extern bool     s_vfp_nj0_spec;
extern uint32_t s_vfp_spec_unfixed_mask;
extern uint32_t s_vfp_spec_live_in_mask;
extern uint32_t s_vfp_spec_snap_pool_mask;
extern int s_jit_altivec_sat_qc;
extern int s_jit_altivec_shift_128;
extern int s_jit_fp_vr_unified;
extern int s_jit_fp_vr_24reg;
extern int s_jit_vr_ra;
extern uint32_t g_jit_test_env_epoch;
extern int s_jit_ov_same_page_ebb;
extern int s_jit_ov_altivec_fp_fast;
extern int s_jit_ov_altivec_fp_spec;
extern int s_jit_ov_altivec_sat_qc;
extern int s_jit_ov_native_fpscr_ops;
extern int s_jit_ov_scalar_fp;
extern int s_jit_ov_scalar_fp_fast;
extern int s_jit_ov_scalar_fp_nan_only;
extern int s_jit_ov_vr_ra;
extern int s_jit_ov_fp_vr_unified;
extern int s_jit_ov_fp_vr_24reg;
extern int s_jit_ov_exit_census;
extern bool jit_test_skip_opc_or_xo_armed(void);
extern bool jit_test_skip_any_vec_armed(void);
#define RA_NUM_REGS  8
#define RA_FIRST_REG 21  /* x21 */
extern int  ra_ppc_to_host[32];
extern int  ra_host_to_ppc[RA_NUM_REGS];
extern bool ra_dirty[RA_NUM_REGS];
extern int  ra_lru[RA_NUM_REGS];
extern int  ra_clock;
static constexpr unsigned JIT_FATAL_LOAD_MAX =
	PPC_JIT_AARCH64_MAX_BLOCK_INSNS * 32u;
struct jit_fatal_pending_load {
	uint32_t *native;
	jit_fatal_load_site site;
};
extern jit_fatal_pending_load jit_fatal_pending[JIT_FATAL_LOAD_MAX];
extern unsigned jit_fatal_pending_count;
extern bool jit_fatal_pending_overflow;
extern bool jit_fatal_source_active;
extern uint32_t jit_fatal_source_pc , jit_fatal_source_op;
struct jit_fatal_source_scope {
	jit_fatal_source_scope(uint32_t pc, uint32_t op) {
		if (!jit_fatal_map_armed) return;
		jit_fatal_source_pc = pc;
		jit_fatal_source_op = op;
		jit_fatal_source_active = true;
	}
	~jit_fatal_source_scope() { jit_fatal_source_active = false; }
};
extern MMIOGuestPCSiteMap jit_mmio_site_pc_map;
extern uint32_t jit_mmio_source_pc;
extern bool jit_mmio_source_active;
struct jit_mmio_source_scope {
	uint32_t prev_pc;
	bool prev_active;
	explicit jit_mmio_source_scope(uint32_t pc)
		: prev_pc(jit_mmio_source_pc), prev_active(jit_mmio_source_active) {
		jit_mmio_source_pc = pc;
		jit_mmio_source_active = true;
	}
	~jit_mmio_source_scope() {
		jit_mmio_source_pc = prev_pc;
		jit_mmio_source_active = prev_active;
	}
};
extern bool jit_mmio_site_pc_staged;
struct jit_mmio_site_pc_tx {
	size_t saved;
	bool prev_staged;
	bool active;
	jit_mmio_site_pc_tx()
		: saved(jit_mmio_site_pc_map.staged_count()),
		  prev_staged(jit_mmio_site_pc_staged),
		  active(true) {
		jit_mmio_site_pc_staged = true;
	}
	void commit() {
		if (!active)
			return;
		active = false;
		jit_mmio_site_pc_staged = prev_staged;
		if (!prev_staged)
			jit_mmio_site_pc_map.publish();
	}
	~jit_mmio_site_pc_tx() {
		if (active) {
			active = false;
			jit_mmio_site_pc_staged = prev_staged;
			jit_mmio_site_pc_map.truncate(saved);
		}
	}
};
extern int s_lr_shadow_ppc;
extern "C" { extern volatile uint32_t g_crtrace_cr; }
extern "C" { extern volatile uint32_t g_crtrace_n; }
extern uint32_t s_crtrace_pc , s_crtrace_r24;
extern int s_crtrace_checked;
extern uint32_t s_sfx_queue_probe_compile_matches;
extern uint32_t s_sfx_queue_probe_resolved_pc;
extern uint32_t s_sfx_process_probe_compile_matches;
extern uint32_t s_sfx_process_probe_resolved_pc;
extern int s_sfx_queue_probe_enabled;
extern bool lazy_cr0_valid;
extern int  lazy_cr0_reg;
extern bool s_arena_pin_active;
static constexpr int ARENA_PIN_COUNT = 5;
extern uint32_t s_fpr_is_exact_f32_mask;
#if (!defined(PPC_ENABLE_FPU_EXCEPTIONS) || !PPC_ENABLE_FPU_EXCEPTIONS)
enum JitFpSlowKind : uint32_t {
	JIT_FP_SLOW_FRSP    = 0,
	JIT_FP_SLOW_FADDS   = 1,
	JIT_FP_SLOW_FSUBS   = 2,
	JIT_FP_SLOW_FMULS   = 3,
	JIT_FP_SLOW_FDIVS   = 4,
	JIT_FP_SLOW_FMADDS  = 5,
	JIT_FP_SLOW_FMSUBS  = 6,
	JIT_FP_SLOW_FNMADDS = 7,
	JIT_FP_SLOW_FNMSUBS = 8,
	JIT_FP_SLOW_FADD    = 9,
	JIT_FP_SLOW_FSUB    = 10,
	JIT_FP_SLOW_FMUL    = 11,
	JIT_FP_SLOW_FDIV    = 12,
	JIT_FP_SLOW_FMADD   = 13,
	JIT_FP_SLOW_FMSUB   = 14,
	JIT_FP_SLOW_FNMADD  = 15,
	JIT_FP_SLOW_FNMSUB  = 16,
};

#endif
#if (!defined(PPC_ENABLE_FPU_EXCEPTIONS) || !PPC_ENABLE_FPU_EXCEPTIONS)
extern bool s_fp_slow_test_clobber_x12;

#endif
#if (!defined(PPC_ENABLE_FPU_EXCEPTIONS) || !PPC_ENABLE_FPU_EXCEPTIONS)
extern uint64_t s_fp_slow_test_calls;

#endif
#if (!defined(PPC_ENABLE_FPU_EXCEPTIONS) || !PPC_ENABLE_FPU_EXCEPTIONS)
extern "C" void ns_jit_fp_slow_tramp(void);

#endif
#if (!defined(PPC_ENABLE_FPU_EXCEPTIONS) || !PPC_ENABLE_FPU_EXCEPTIONS)
extern bool s_dead_fprf;

#endif
#if (!defined(PPC_ENABLE_FPU_EXCEPTIONS) || !PPC_ENABLE_FPU_EXCEPTIONS)
extern bool s_fpscr_ni0_proven;

#endif
#if (!defined(PPC_ENABLE_FPU_EXCEPTIONS) || !PPC_ENABLE_FPU_EXCEPTIONS)
struct FpNiColdState {
	bool active;
	uint32_t block_start_pc;
	uint32_t word0;
	uint8_t r24_state;
	uint32_t *ni_tbnz;
};

#endif
#if (!defined(PPC_ENABLE_FPU_EXCEPTIONS) || !PPC_ENABLE_FPU_EXCEPTIONS)
extern FpNiColdState s_fp_ni_cold;

#endif
#if (!defined(PPC_ENABLE_FPU_EXCEPTIONS) || !PPC_ENABLE_FPU_EXCEPTIONS)
static const size_t FP_COLD_ENTRY_MAX_BYTES = 96u;

#endif
#if (!defined(PPC_ENABLE_FPU_EXCEPTIONS) || !PPC_ENABLE_FPU_EXCEPTIONS)
extern int s_fp_cold_count;

#endif
#if (!defined(PPC_ENABLE_FPU_EXCEPTIONS) || !PPC_ENABLE_FPU_EXCEPTIONS)
extern bool s_fp_cold_active;

#endif
#if (!defined(PPC_ENABLE_FPU_EXCEPTIONS) || !PPC_ENABLE_FPU_EXCEPTIONS)
struct FpColdScope {
	FpColdScope() {
		s_fp_cold_count = 0;
		s_fp_cold_active = true;
		s_dead_fprf = false;
		s_fpscr_ni0_proven = false;
		s_fp_ni_cold = {};
		s_fpr_is_exact_f32_mask = 0;
	}
	~FpColdScope() {
		s_fp_cold_count = 0;
		s_fp_cold_active = false;
		s_dead_fprf = false;
		s_fpscr_ni0_proven = false;
		s_fp_ni_cold = {};
		s_fpr_is_exact_f32_mask = 0;
	}
};

#endif
extern int s_jit_native_fpscr_ops;
struct FpscrNiDirtySnap {
	int8_t gpr_ppc[RA_NUM_REGS];
	int8_t vec_ppc[RA_VEC_NUM_REGS];
	uint8_t vec_kind[RA_VEC_NUM_REGS];
	uint8_t n_stores;
	void clear(void) {
		for (int i = 0; i < RA_NUM_REGS; ++i) gpr_ppc[i] = -1;
		for (int i = 0; i < RA_VEC_NUM_REGS; ++i) {
			vec_ppc[i] = -1;
			vec_kind[i] = RA_VEC_FREE;
		}
		n_stores = 0;
	}
	void capture(bool skip_arena_pins) {
		clear();
		const int first = skip_arena_pins ? ARENA_PIN_COUNT : 0;
		for (int i = first; i < RA_NUM_REGS; ++i) {
			if (ra_host_to_ppc[i] >= 0 && ra_dirty[i]) {
				gpr_ppc[i] = (int8_t)ra_host_to_ppc[i];
				++n_stores;
			}
		}
		for (int i = 0; i < RA_VEC_NUM_REGS; ++i) {
			if (ra_vec_kind[i] != RA_VEC_FREE && ra_vec_host_to_ppc[i] >= 0 && ra_vec_dirty[i]) {
				vec_ppc[i] = (int8_t)ra_vec_host_to_ppc[i];
				vec_kind[i] = (uint8_t)ra_vec_kind[i];
				++n_stores;
			}
		}
	}
};
struct FpscrNiColdEntry {
	uint32_t *br_ptr;       /* B.NE imm19 placeholder to patch to cold NI=1 exit */
	uint32_t next_pc;       /* cur_pc + 4 (mtfsf already committed FPSCR/FPCR) */
	int icount_pos;         /* jit_icount_pos including this mtfsf */
	bool arena_pin_active;
	bool vscr_sat_qc_armed;
	FpscrNiDirtySnap dirty_snap;
};
static const int FPSCR_NI_COLD_MAX = 64;
extern FpscrNiColdEntry s_fpscr_ni_cold[FPSCR_NI_COLD_MAX];
extern int s_fpscr_ni_cold_count;
extern size_t s_fpscr_ni_cold_est_bytes;
extern bool s_fpscr_ni_cold_active;
struct FpscrNiColdScope {
	FpscrNiColdScope() {
		s_fpscr_ni_cold_count = 0;
		s_fpscr_ni_cold_est_bytes = 0;
		s_fpscr_ni_cold_active = true;
	}
	~FpscrNiColdScope() {
		s_fpscr_ni_cold_count = 0;
		s_fpscr_ni_cold_est_bytes = 0;
		s_fpscr_ni_cold_active = false;
	}
};
extern "C" uint64_t ns_m18_natmem_emu_base;
#define NS_M18_ARENA_LO 0x68000000u
#define NS_M18_ARENA_HI 0x68100000u
extern unsigned s_edp_redirect_emit_lane;
extern bool s_dr0c_block_base_is_jit_mem;
#define RSHADOW_NZCV 9
#define RSHADOW_BASE 10
#define RSHADOW_TMP  11
extern "C" { extern volatile uint32_t ns_m18_shadow_jit_probe_ea; }
extern NsVmShadowActiveGeometry ns_m18_vm_shadow_geometry;
extern int s_shadow_jit_probe;
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern "C" volatile uint32_t ns_fl_jit_armed;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern bool s_xl_jit_emit;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern bool s_xl_cur_flushed;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern bool s_xl_cur_cold_flush;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern uint32_t s_xl_cur_op , s_xl_cur_pc;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern uint8_t s_xl_cur_rev_gpr_plus1, s_xl_cur_rev_host;

#endif
extern bool s_rev_cancel_load_active, s_rev_cancel_store_active, s_rev_cancel_mutant_drop_slow_rev;
extern uint64_t s_rev_cancel_pairs, s_rev_cancel_seq_pairs;
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
#if !defined(NS_JIT_XLATE_COLD_FLUSH_DEFAULT)
#define NS_JIT_XLATE_COLD_FLUSH_DEFAULT 1

#endif

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern int s_xl_cold_flush;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
enum {
	XL_COLD_FLUSH_MUT_NONE = 0,
	XL_COLD_FLUSH_MUT_DROP_SLOW_FLUSH = 1,
	XL_COLD_FLUSH_MUT_UPDATE_CLOBBER = 2,
};

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern int s_xl_cold_flush_mutant;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern uint64_t s_xl_cold_flush_sites , s_xl_cold_flush_hot_stores_saved ,
                s_xl_cold_flush_cold_stores , s_xl_cold_flush_fallback;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
struct XlDirtyRegSnap {
	int8_t gpr_ppc[RA_NUM_REGS];
	int8_t vec_ppc[RA_VEC_NUM_REGS];
	uint8_t vec_kind[RA_VEC_NUM_REGS];
	uint8_t n_stores;
	void clear(void) {
		for (int i = 0; i < RA_NUM_REGS; ++i) gpr_ppc[i] = -1;
		for (int i = 0; i < RA_VEC_NUM_REGS; ++i) {
			vec_ppc[i] = -1;
			vec_kind[i] = RA_VEC_FREE;
		}
		n_stores = 0;
	}
	void capture(bool skip_arena_pins) {
		clear();
		const int first = skip_arena_pins ? ARENA_PIN_COUNT : 0;
		for (int i = first; i < RA_NUM_REGS; ++i) {
			if (ra_host_to_ppc[i] >= 0 && ra_dirty[i]) {
				gpr_ppc[i] = (int8_t)ra_host_to_ppc[i];
				++n_stores;
			}
		}
		for (int i = 0; i < RA_VEC_NUM_REGS; ++i) {
			if (ra_vec_kind[i] != RA_VEC_FREE && ra_vec_host_to_ppc[i] >= 0 && ra_vec_dirty[i]) {
				vec_ppc[i] = (int8_t)ra_vec_host_to_ppc[i];
				vec_kind[i] = (uint8_t)ra_vec_kind[i];
				++n_stores;
			}
		}
	}
};

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern int8_t s_sl_cur_ctr_host;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern uint64_t s_sl_ctr_cold_flush_blocks;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern uint64_t s_xl_jit_sites , s_xl_jit_sites_forced_slow , s_xl_jit_sites_unflushed ,
                s_xl_chain_suppressed , s_xl_chain_intrapage ,
                s_xl_chain_deferred;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern uint32_t s_xl_compile_key;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
#define JIT_XL_CROSS_LIT_WORDS 9 /* patch_loc + 7 epilogue words + LDP + B */

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern "C" void *ns_xlate_jit_fetch_memo_entry(uint32_t pc);   /* ppc-execute.cpp */

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern "C" { extern uint64_t g_guest_tlb_fetch_epoch; }        /* guest_tlb.h */

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern uint64_t s_xl_cross_sites_ir1 , s_xl_cross_sites_ir0 , s_xl_cross_direct ,
                s_xl_cross_linked , s_xl_cross_link_refused;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern uint64_t s_xl_cross_guard_fail;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern int s_xl_cross_enabled;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
struct XlCrossGuard { uint8_t kind; int n_fail; uint32_t *fail[6]; uint32_t *lit_load; };

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern uint64_t s_xl_repatch_ram , s_xl_repatch_cross , s_xl_repatch_refused;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern "C" { extern unsigned g_jit_census_inval_src; }

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern int s_jit_census;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
#define JIT_CENSUS_SRC_KEY_FWD 1u

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern uint64_t s_xl_b_overlay, s_xl_b_overlay_slow, s_xl_b_legacy, s_xl_b_sites,
                s_xl_b_flushclean, s_xl_b_flushclean_sites;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern "C" void ns_xlate_jit_miss_stub(void);

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
#if !defined(NS_JIT_XLATE_LEAF_FASTFILL_DEFAULT)
#define NS_JIT_XLATE_LEAF_FASTFILL_DEFAULT 1

#endif

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
#if !defined(NS_JIT_XLATE_LEAF_STRADDLE_DEFAULT)
#define NS_JIT_XLATE_LEAF_STRADDLE_DEFAULT 1

#endif

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern int s_xl_leaf_fastfill;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern int s_xl_leaf_straddle;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
static constexpr uint32_t xl_tlb_log2(uint32_t n) { return n <= 1u ? 0u : 1u + xl_tlb_log2(n >> 1); }

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
static constexpr uint32_t kXlTlbLdIndexBits = xl_tlb_log2(NS_XLATE_JIT_TLB_LD_ENTRIES);

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
static constexpr uint32_t kXlTlbStIndexBits = xl_tlb_log2(NS_XLATE_JIT_TLB_ST_ENTRIES);

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
#define NS_XLATE_FAST_HIT_DEFAULT 1   /* the single default: 0 ships the overlay above */

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern int s_xl_fast_hit;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern uint64_t s_xlfh_sites , s_xlfh_sites_adrp , s_xlfh_sites_abs , s_xlfh_bytes ,
                s_xlfh_overlay_sites , s_xlfh_overlay_bytes;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
enum { XLFH_DROP_DR = 0, XLFH_DROP_STRADDLE, XLFH_DROP_PR, XLFH_DROP_TAG, XLFH_DROP_APERTURE,
       XLFH_DROP_TABLE /* a store probes the load table */,
       XLFH_MUT_FLAGS /* tag compare as a flag-setting CMP + B.NE: a hit clobbers NZCV */,
       XLFH_FORCE_ABS /* not a mutant: always take the absolute table-address fallback */,
       XLFH_DROP_COUNT };

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern int s_xlfh_test_drop;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
#if !defined(NS_JIT_DR0_KEEP_COMPACT_DEFAULT)
#define NS_JIT_DR0_KEEP_COMPACT_DEFAULT 1

#endif

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern int s_dr0c;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern uint64_t s_dr0c_sites , s_dr0c_refused_arena , s_dr0c_refused_lane;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
#define RSHADOW_MSR    12

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
#define RSHADOW_TLB_LD 13

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
#define RSHADOW_TLB_ST 14

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
static constexpr uint32_t kXlTlbStOffPages = (uint32_t)(sizeof(ns_xlate_jit_tlb.ld) >> 12);

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
static constexpr uint32_t kXlTlbStFromLdAddInsn =
	0x91400000u | (kXlTlbStOffPages << 10) | (RSHADOW_TLB_LD << 5) | RSHADOW_TLB_ST;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
#if !defined(NS_JIT_MSR_HOIST_DEFAULT)
#define NS_JIT_MSR_HOIST_DEFAULT 1

#endif

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
#if !defined(NS_JIT_XLATE_FAST_TIGHT_DEFAULT)
#define NS_JIT_XLATE_FAST_TIGHT_DEFAULT 1

#endif

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern int s_xl_msr_hoist;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern int s_xl_fast_tight;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern int s_xl_fast_tight_mutant;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern bool s_xl_msr_hoisted;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern bool s_xl_tlb_ld_hoisted;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern bool s_xl_tlb_st_hoisted;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern uint64_t s_xl_fast_tight_sites , s_xl_fast_tight_tlb_hoisted ,
                s_xl_fast_tight_wrap_absorbed;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern int s_xl_msr_hoist_test_drop;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern bool s_xl_msr_hoist_test_clobber_mid;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern uint64_t s_xl_msr_hoist_blocks , s_xl_msr_hoist_sites ,
                s_xl_msr_hoist_reloads , s_xl_msr_hoist_refused;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
#if !defined(NS_JIT_MULTI_XLATE_FAST_DEFAULT)
#define NS_JIT_MULTI_XLATE_FAST_DEFAULT 1

#endif

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern int s_xl_multi_fast;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern uint64_t s_xl_multi_lmw_sites , s_xl_multi_stmw_sites ,
                s_xl_multi_words_saved , s_xl_multi_refused;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
#if !defined(NS_JIT_XLATE_STRADDLE_DEFAULT)
#define NS_JIT_XLATE_STRADDLE_DEFAULT 1

#endif

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern int s_xl_straddle;
extern uint64_t s_xl_straddle_lmw_sites, s_xl_straddle_stmw_sites,
                s_xl_straddle_hits, s_xl_straddle_slow;
enum {
	XL_STRADDLE_MUT_NONE = 0,
	XL_STRADDLE_MUT_DROP_RA_SYNC = 1,
};
extern int s_xl_straddle_mutant;
extern bool s_xl_multi_test_allow_dsi_route;

#endif
#if !defined(NS_JIT_SELF_LOOP_SINK_CR_MEM_DEFAULT)
#define NS_JIT_SELF_LOOP_SINK_CR_MEM_DEFAULT 1
#endif
extern int s_jit_self_loop_sink_cr_mem;
extern uint64_t s_sl_sink_cr_mem_blocks;
extern uint64_t s_sl_sink_cr_mem_exec;
extern bool s_sl_sink_cr_mem_trace_exec;
extern bool s_sl_sink_cr_mem_mutant_drop_sentinel;
extern bool s_sl_sink_cr_mem_mutant_drop_mat;
extern bool s_sl_sink_cr_mem_test_allow_mut_flags;
extern bool jit_self_loop_sink_cr_mem_enabled(void);
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
#if !defined(NS_JIT_VEC_XLATE_FAST_DEFAULT)
#define NS_JIT_VEC_XLATE_FAST_DEFAULT 1

#endif

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern int s_xl_vec_fast;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern uint64_t s_xl_vec_lvx_sites , s_xl_vec_stvx_sites ,
                s_xl_vec_probes_saved , s_xl_vec_cold_split , s_xl_vec_refused;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
#if !defined(NS_JIT_SEQ_SPAN_COALESCE_DEFAULT)
#define NS_JIT_SEQ_SPAN_COALESCE_DEFAULT 1

#endif

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern int s_xl_seq_coalesce;
#define NS_JIT_SEQ_SPAN_EXT_DEFAULT 1
extern int s_xl_seq_ext;
extern uint64_t s_xl_seq_ext_runs, s_xl_seq_ext_rmw_runs,
                s_xl_seq_ext_update_runs, s_xl_seq_ext_ops_saved;
extern int s_seq_cold_count;
extern size_t s_seq_cold_est_bytes;
extern size_t s_seq_last_tail_bytes, s_seq_last_tail_budget;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
enum {
	SEQ_COAL_MUT_NONE = 0,
	SEQ_COAL_MUT_DROP_SPAN_PAGE = 1,
	SEQ_COAL_MUT_STORE_AFTER_LOAD = 2,
	SEQ_COAL_MUT_DROP_KEEP_NZCV = 3,
};

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern int s_xl_seq_coalesce_mutant;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern uint64_t s_xl_seq_runs , s_xl_seq_ops_saved ,
                s_xl_seq_update_pairs , s_xl_seq_alu_bridged , s_xl_seq_refused;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
#if !defined(NS_JIT_XLATE_OOL_LEGACY_DEFAULT)
#define NS_JIT_XLATE_OOL_LEGACY_DEFAULT 1

#endif

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern int s_xl_ool_legacy;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern int s_xl_ool_legacy_force_far;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern uint32_t *s_xl_legacy_stub;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern uint64_t s_xl_legacy_stub_words;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern uint64_t s_xl_ool_legacy_sites , s_xl_ool_legacy_bl ,
                s_xl_ool_legacy_blr , s_xl_ool_legacy_refused;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
#if !defined(NS_JIT_XLATE_HOT_COLD_DEFAULT)
#define NS_JIT_XLATE_HOT_COLD_DEFAULT 1

#endif

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern int s_xl_hot_cold;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern uint32_t *s_xl_miss_tramp;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern uint32_t *s_xl_slow_exit_stub;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern uint32_t *s_xl_ea_wrap_tramp;
extern uint32_t *s_xl_multi_straddle_tramp;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern uint64_t s_xl_hot_cold_sites , s_xl_hot_cold_hot_bytes , s_xl_hot_cold_cold_bytes ,
                s_xl_hot_cold_slow_stub , s_xl_hot_cold_miss_bl , s_xl_hot_cold_refused;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
struct XlColdEntry {
	uint32_t *hot_start;
	uint32_t *to_keep[2];
	uint32_t *to_miss;
	uint32_t *done_ptr;
	uint32_t *after_access;
	int ea_reg;
	int wrap_rt;
	uint32_t width;
	uint32_t legacy_desc;
	uint32_t cur_op;
	uint32_t cur_pc;
	int icount_pos;
	uint8_t r24_state;
	uint8_t sl_ctr_reg_plus1;
	uint8_t rev_gpr_plus1;
	uint8_t rev_host_reg;
	bool store;
	bool miss_is_bne;
	bool dr0_compact;
	bool dr_folded;
	bool drop_aperture;
	bool wrap_active;
	bool wrap_bswap;
	bool cur_flushed;
	bool arena_pin_active;
	bool vec_fast;
	bool mmio_source_active;
	bool vscr_sat_qc_armed;
	bool in_self_loop_mem;
	uint8_t vec_vr;
	int8_t vec_host_q;
	XlDirtyRegSnap dirty_snap;
};

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
struct XlEaWrapInfo {
	int rt;
	bool bswap;
	XlColdEntry *cold_entry;
};

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
static const int XL_COLD_MAX = 64;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern XlColdEntry s_xl_cold[XL_COLD_MAX];

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern int s_xl_cold_count;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern size_t s_xl_cold_est_bytes;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern bool s_xl_cold_active;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
struct XlWrapSlowColdEntry {
	uint32_t *cbnz_br;
	uint32_t cur_op;
	uint32_t cur_pc;
	bool cur_flushed;
	int icount_pos;
	uint8_t r24_state;
	uint8_t sl_ctr_reg_plus1;
	uint8_t rev_gpr_plus1;
	uint8_t rev_host_reg;
	bool arena_pin_active;
	bool vscr_sat_qc_armed;
	bool in_self_loop_mem;
	XlDirtyRegSnap dirty_snap;
};

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
static const int XL_WRAP_SLOW_COLD_MAX = 128;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern XlWrapSlowColdEntry s_xl_wrap_slow_cold[XL_WRAP_SLOW_COLD_MAX];

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern int s_xl_wrap_slow_cold_count;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern size_t s_xl_wrap_slow_cold_est_bytes;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
struct XlColdScope {
	XlColdScope() {
		s_xl_cold_count = 0; s_xl_cold_est_bytes = 0; s_xl_cold_active = true; s_xl_cur_cold_flush = false;
		s_xl_cur_rev_gpr_plus1 = 0; s_xl_cur_rev_host = 0;
		s_xl_wrap_slow_cold_count = 0; s_xl_wrap_slow_cold_est_bytes = 0;
		s_seq_cold_count = 0; s_seq_cold_est_bytes = 0;
	}
	~XlColdScope() {
		s_xl_cold_count = 0; s_xl_cold_est_bytes = 0; s_xl_cold_active = false; s_xl_cur_cold_flush = false;
		s_xl_cur_rev_gpr_plus1 = 0; s_xl_cur_rev_host = 0;
		s_xl_wrap_slow_cold_count = 0; s_xl_wrap_slow_cold_est_bytes = 0;
		s_seq_cold_count = 0; s_seq_cold_est_bytes = 0;
	}
};

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
struct XlFastHitSite {
	uint32_t *to_keep[2];     /* TBZ (DR=0) and optional CBZ X10 (flags mutant) */
	uint32_t *keep_beq[2];    /* [0]=B.EQ after miss call, [1]=B.EQ aperture hit (X17==0x200) */
	uint32_t *to_done[3];     /* the hit's B and the served path's B; [2] #3174 DR=0 compact */
	uint32_t *to_straddle[2]; /* [0]=pre-miss B.HI straddle, [1]=post-miss B.EQ X10==2 */
};

#endif
extern bool s_wp3_arena_fixture_force;
extern bool s_wp3_arena_fixture_drop;
extern "C" void ns_ea_wrap_stub(void);
extern uint32_t s_cr0w_compile_pc;
enum JitNzcvKind {
	JIT_NZCV_NONE = 0,
	JIT_NZCV_SIGNED_CMP,
	JIT_NZCV_UNSIGNED_CMP,
	JIT_NZCV_RESULT_NZ,
	JIT_NZCV_EQ_ONLY
};
extern JitNzcvKind s_live_nzcv_kind;
extern uint32_t s_live_nzcv_crd;
extern uint32_t *s_live_nzcv_code_ptr;
extern uint32_t *s_live_mftb_code_ptr;
extern uint8_t s_live_mftb_reuses;
struct SlSinkCrState {
	bool armed;
	uint8_t target_bi;
	bool sunk;
	uint8_t sunk_crd;
	uint8_t sunk_lt_cond;
	bool mem_active;
	bool mem_in_body;
	bool mem_committed;
	uint8_t mem_crd;
	uint8_t mem_lt_cond;
};
extern SlSinkCrState s_sl_sink_cr;
struct SlSinkCrScope {
	SlSinkCrScope() { s_sl_sink_cr = {}; }
	~SlSinkCrScope() { s_sl_sink_cr = {}; }
};
extern uint8_t s_dead_cr_mask;
extern bool s_jit_skip_any_armed;
enum JitLiveCaState {
	JIT_CA_MEM = 0,
	JIT_CA_LIVE_CLEAN,
	JIT_CA_LIVE_DIRTY
};
extern JitLiveCaState s_live_ca;
extern bool s_dead_xer_ca;
enum PpcXerCaEffect {
	PPC_CA_BARRIER = 0,
	PPC_CA_PASS,
	PPC_CA_KILL
};
enum PpcLiveCaAction {
	LIVE_CA_FLUSH = 0,
	LIVE_CA_PRESERVE,
	LIVE_CA_CONSUME,
	LIVE_CA_OVERWRITE
};
struct DivwColdEntry {
	uint32_t *br_cold;    /* B.LS placeholder in hot body */
	uint32_t *after_sdiv; /* resume address immediately after SDIV */
	int hA;
	int hD;
};
static constexpr int DIVW_COLD_MAX = 256;
extern DivwColdEntry s_divw_cold[DIVW_COLD_MAX];
extern int s_divw_cold_count;
extern bool s_divw_cold_enabled;
struct DivwColdScope {
	bool prev_enabled;
	int prev_count;
	DivwColdScope() : prev_enabled(s_divw_cold_enabled), prev_count(s_divw_cold_count) {
		s_divw_cold_count = 0;
		s_divw_cold_enabled = true;
	}
	~DivwColdScope() {
		s_divw_cold_count = prev_count;
		s_divw_cold_enabled = prev_enabled;
	}
};
#define PPCR_VR(n) ((uint32_t)(512 + (n) * 16))
#if (defined(PPC_JIT_STANDALONE_HARNESS))
namespace wp4_ext_trial {
__attribute__((weak)) bool active=false;
__attribute__((weak)) bool context_open=false;
__attribute__((weak)) bool path_open=false;
__attribute__((weak)) uint32_t path_attempts_left=0,path_window_left=0;
}

#endif
extern bool wp4_native_fixture_plain;
struct Wp4NativeRecord {
    powerpc_registers *regs; uint64_t pc_opcode; uint32_t ea,value;
    const void *served; const uint32_t *site; uint64_t generation,fault_before;
};
using Wp4NativeSink=void (*)(const Wp4NativeRecord &,uint32_t);
extern Wp4NativeSink wp4_native_sink;
extern uint64_t wp4_native_cache_epoch;
extern unsigned wp4_native_fixture_drop;
static constexpr size_t JIT_COMPILE_ONE_BOUND = 105340u;
static constexpr size_t JIT_COMPILE_ITERATION_BOUND =
    ((JIT_COMPILE_ONE_BOUND > 512u ? JIT_COMPILE_ONE_BOUND : 512u)+1024u+3u)&~size_t(3u);
#if (defined(SHEEPSHAVER) && !defined(PPC_JIT_STANDALONE_HARNESS))
extern size_t bound_fixture_byte_limit;

#endif
#if (defined(SHEEPSHAVER) && !defined(PPC_JIT_STANDALONE_HARNESS))
extern unsigned bound_fixture_probe_calls;

#endif
#if (defined(SHEEPSHAVER) && !defined(PPC_JIT_STANDALONE_HARNESS))
extern uint32_t bound_fixture_last_probe_pc;

#endif
#if (defined(SHEEPSHAVER) && !defined(PPC_JIT_STANDALONE_HARNESS))
extern bool bound_fixture_byte_stopped;

#endif
struct JitCompileEmissionPolicy { bool logging,routing; int instructions; size_t reserve; };
extern int          s_vfp_cold_count;
extern size_t       s_vfp_cold_est_bytes;
extern bool         s_vfp_cold_active;
extern uint32_t    *s_vfp_cold_first_tbz;
extern bool s_test_seq_nj_reach;
extern bool jit_cold_tbz_near_limit(JitCompilerState &jit, size_t growth);
extern uint64_t s_vfp_spec_deopt_count;
struct VfpNj1ColdState {
	bool active;
	uint32_t block_start_pc;
	uint32_t word0;
	uint8_t r24_state;
	uint32_t *nj_tbnz;
	uint32_t *rn_cbnz;
};
extern VfpNj1ColdState s_vfp_nj1_cold;
static constexpr size_t VFP_SPEC_REPLAY_OVERHEAD_BYTES = 32u;
extern int                s_vfp_spec_op_count;
extern int                s_vfp_spec_snap_count;
extern int                s_vfp_spec_replay_count;
extern size_t             s_vfp_spec_replay_est_bytes;
extern uint32_t           s_vfp_spec_nan_roots_mask;
extern uint32_t           s_vfp_spec_written_mask;
extern uint32_t           s_vfp_spec_snap_mask;
extern uint32_t           s_vfp_spec_pre_dirty_mask;
extern uint32_t           s_vfp_spec_sl_written_host_mask;
extern int                s_vfp_spec_cur_op_start;
extern int                s_vfp_spec_cur_snap_start;
extern int jit_icount_pos;
extern int jit_icount_lane;
struct jit_icount_compile_scope {
	explicit jit_icount_compile_scope(int lane)
	{ jit_icount_pos = -1; jit_icount_lane = lane; }
	~jit_icount_compile_scope() { jit_icount_pos = -1; jit_icount_lane = NS_VIRT_TICK_LANE_JIT; }
};
struct jit_icount_unexecuted_scope {
	int saved;
	jit_icount_unexecuted_scope() : saved(jit_icount_pos)
	{ if (jit_icount_pos > 0) jit_icount_pos--; }
	~jit_icount_unexecuted_scope() { jit_icount_pos = saved; }
};
extern uint32_t *s_bare_epilogue_stub;
#if !((defined(PPC_JIT_STANDALONE_HARNESS)))
extern "C" int ns_passive_caller_armed(void);

#endif
#if !((defined(PPC_JIT_STANDALONE_HARNESS)))
extern "C" void ns_passive_caller_native_begin(uint32_t,uint32_t);

#endif
#if !((defined(PPC_JIT_STANDALONE_HARNESS)))
extern "C" void ns_passive_caller_native_complete(uint32_t,uint32_t,uint32_t,int,int);

#endif
struct PassiveNativeEmission { bool active; uint32_t site, opcode; };
extern PassiveNativeEmission passive_native_emission;
#if (defined(PPC_JIT_STANDALONE_HARNESS))
extern uint32_t passive_fixture_forward_pc;

#endif
#if (defined(PPC_JIT_STANDALONE_HARNESS))
extern uint32_t *passive_fixture_forward_code;

#endif
#if (defined(PPC_JIT_STANDALONE_HARNESS))
extern bool passive_fixture_forward_limit;

#endif
extern "C" void ppc_jit_interp_one(uint32_t opcode, uint32_t pc_val);
#define JIT_SPCFLAG_JIT_EXEC_RETURN 0x10u   /* spcflags.hpp SPCFLAG_JIT_EXEC_RETURN (1 << 4) */
extern int s_indirect_ft_enabled;
extern uint64_t s_indirect_ft_sites_bclr , s_indirect_ft_sites_bcctr;
#if !((defined(PPC_JIT_STANDALONE_HARNESS)))
extern "C" int ns_dispatch_68k_observers_armed(void);   /* ppc-cpu.cpp, env-latched */

#endif
extern uint32_t s_test_skip_poll_lo , s_test_skip_poll_hi;
extern int s_ilk_enabled;
extern uint64_t s_ilk_sites_bclr , s_ilk_sites_bcctr;
extern uint64_t &s_ilk_hits;
extern uint64_t &s_ilk_hits_xl_ram;
enum { JIT_ILK_MISS_RANGE = 0, JIT_ILK_MISS_MASK = 1, JIT_ILK_MISS_FLAGS = 2, JIT_ILK_MISS_TAG = 3,
       JIT_ILK_MISS_FLUSH = 4 };   /* FLUSH: SPCFLAG_JIT_FLUSH_REQUEST (bit 11) was set */
extern uint64_t s_ilk_miss[5];
extern uint64_t s_ilk_arena_miss[5];
extern uint64_t s_ilk_arena_bcctr_miss[5];
extern uint64_t s_ilk_refused_xl_ram;
extern int s_ilk_ram_src_enabled;
#define JIT_JUMP_CACHE_RAM_SRC_DEFAULT 1
#define JIT_JUMP_CACHE_DEFAULT 1
#if !((defined(PPC_JIT_STANDALONE_HARNESS)))
extern "C" const volatile uint64_t *ns_dispatch_observe_mask_addr(void);   /* ppc-cpu.cpp */

#endif
extern int s_ilk_arena_enabled;
#define JIT_JUMP_CACHE_ARENA_DEFAULT 1
extern uint64_t &s_ilk_arena_hits;
extern uint64_t s_ilk_arena_sites_bclr;
extern uint64_t &s_ilk_arena_bcctr_hits;
extern uint64_t s_ilk_arena_sites_bcctr;
extern int s_ilk_arena_flat_enabled;
#if !defined(JIT_JUMP_CACHE_ARENA_FLAT_DEFAULT)
#define JIT_JUMP_CACHE_ARENA_FLAT_DEFAULT 1

#endif
extern int s_ilk_arena_bcctr_enabled;
#define JIT_JUMP_CACHE_ARENA_BCCTR_DEFAULT 1
enum { JIT_ILK_AREFUSE_SWITCH = 0, JIT_ILK_AREFUSE_NO_CHAIN, JIT_ILK_AREFUSE_ICOUNT_VERIFY,
       JIT_ILK_AREFUSE_DISPATCH_OBSERVER, JIT_ILK_AREFUSE_SITE_OBSERVER, JIT_ILK_AREFUSE_VM_SHADOW,
       JIT_ILK_AREFUSE_NEWCLASSIC, JIT_ILK_AREFUSE_NOT_HEAVY, JIT_ILK_AREFUSE_NK_GAP,
       JIT_ILK_AREFUSE_COUNT };
extern uint64_t s_ilk_arena_refused[JIT_ILK_AREFUSE_COUNT];
extern uint64_t s_ilk_arena_bcctr_refused[JIT_ILK_AREFUSE_COUNT];
enum { JIT_ILK_NONE = 0, JIT_ILK_ROM = 1, JIT_ILK_ARENA = 2 };
struct JitIlkTable {
	uint32_t base, span;
	const void *table;
	uint64_t *hits;
	uint64_t *miss;   /* 5 words, index = JIT_ILK_MISS_* */
	bool flat_chain;  /* #3493: table[index] is uint32_t *chain_code directly (NULL if dead/incomplete) */
};
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern int s_ilk_ram_enabled;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
enum { JIT_ILK_RAM_MISS_NOT_RAM = 0, JIT_ILK_RAM_MISS_MASK, JIT_ILK_RAM_MISS_FLAGS, JIT_ILK_RAM_MISS_FLUSH,
       JIT_ILK_RAM_MISS_XLATE, JIT_ILK_RAM_MISS_GAP, JIT_ILK_RAM_MISS_IR, JIT_ILK_RAM_MISS_MEMO_TAG,
       JIT_ILK_RAM_MISS_MEMO_EPOCH, JIT_ILK_RAM_MISS_MEMO_CLASS, JIT_ILK_RAM_MISS_FRONT_EMPTY,
       JIT_ILK_RAM_MISS_FRONT_PC, JIT_ILK_RAM_MISS_FRONT_KEY, JIT_ILK_RAM_MISS_INCOMPLETE,
       JIT_ILK_RAM_MISS_CODE, JIT_ILK_RAM_MISS_CHAIN,
       /* #3218 stage 2, the IR=0 arm (reported after the stage-1 fields, as miss_ir0_<name>=) */
       JIT_ILK_RAM_MISS_IR0_LOW, JIT_ILK_RAM_MISS_IR0_RANGE,
       JIT_ILK_RAM_MISS_IR0_FRONT_EMPTY, JIT_ILK_RAM_MISS_IR0_FRONT_PC, JIT_ILK_RAM_MISS_IR0_FRONT_KEY,
       JIT_ILK_RAM_MISS_IR0_INCOMPLETE, JIT_ILK_RAM_MISS_IR0_CODE, JIT_ILK_RAM_MISS_IR0_CHAIN,
       JIT_ILK_RAM_MISS_COUNT };

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
enum { JIT_ILK_RAM_REFUSE_SWITCH = 0, JIT_ILK_RAM_REFUSE_NK_COPY, JIT_ILK_RAM_REFUSE_UNARMED,
       JIT_ILK_RAM_REFUSE_FRONT_OFF, JIT_ILK_RAM_REFUSE_NO_STUB, JIT_ILK_RAM_REFUSE_COUNT };

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern uint64_t &s_ilk_ram_hits;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern uint64_t s_ilk_ram_sites;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern uint64_t &s_ilk_ram_hits_ir0;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
#define JIT_JUMP_CACHE_RAM_FLAT_DEFAULT 1

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern int s_ilk_ram_flat_enabled;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern uint64_t s_ilk_ram_miss[JIT_ILK_RAM_MISS_COUNT];

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern uint64_t s_ilk_ram_refused[JIT_ILK_RAM_REFUSE_COUNT];

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern int s_ilk_ram_bcctr_enabled;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern uint64_t s_ilk_ram_sites_bcctr;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern uint64_t s_ilk_ram_bcctr_refused[JIT_ILK_RAM_REFUSE_COUNT];

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern uint32_t *s_ilk_ram_stub;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern uint64_t s_ilk_ram_stub_words;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern bool s_ilk_ram_ir0_laid;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern int s_ilk_ram_ir0_why;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern uint32_t s_ilk_ram_hit_words[2];

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
enum { JIT_ILK_RAM_CHK_NOT_RAM = 0, JIT_ILK_RAM_CHK_MASK, JIT_ILK_RAM_CHK_FLAGS, JIT_ILK_RAM_CHK_FLUSH_SPLIT,
       JIT_ILK_RAM_CHK_XLATE_REQ, JIT_ILK_RAM_CHK_XLATE_ARMED, JIT_ILK_RAM_CHK_GAP1, JIT_ILK_RAM_CHK_GAP2,
       JIT_ILK_RAM_CHK_IR, JIT_ILK_RAM_CHK_MEMO_TAG, JIT_ILK_RAM_CHK_MEMO_EPOCH, JIT_ILK_RAM_CHK_MEMO_CLASS,
       JIT_ILK_RAM_CHK_FRONT_EMPTY, JIT_ILK_RAM_CHK_FRONT_PC, JIT_ILK_RAM_CHK_FRONT_KEY,
       JIT_ILK_RAM_CHK_INCOMPLETE, JIT_ILK_RAM_CHK_CODE, JIT_ILK_RAM_CHK_CHAIN,
       /* #3218 the IR=0 arm's checks */
       JIT_ILK_RAM_CHK_IR0_LOW, JIT_ILK_RAM_CHK_IR0_RANGE,
       JIT_ILK_RAM_CHK_IR0_FRONT_EMPTY, JIT_ILK_RAM_CHK_IR0_FRONT_PC, JIT_ILK_RAM_CHK_IR0_FRONT_KEY,
       JIT_ILK_RAM_CHK_IR0_INCOMPLETE, JIT_ILK_RAM_CHK_IR0_CODE, JIT_ILK_RAM_CHK_IR0_CHAIN,
       JIT_ILK_RAM_CHK_COUNT };

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
enum { JIT_ILK_RAM_MUT_MEMO_DECODE = JIT_ILK_RAM_CHK_COUNT, JIT_ILK_RAM_MUT_MEMO_DECODE_UNCHECKED,
       JIT_ILK_RAM_MUT_NK_COPY,
       /* #3218: the IR=0 arm keys page | 1 instead of ns_xl_ir0_key (killed by the real-writer
        * IR=0 hit), and the lay-time v02.27 refusal removed (killed by the ir0-v0227 case). */
       JIT_ILK_RAM_MUT_IR0_KEY, JIT_ILK_RAM_MUT_IR0_V0227,
       /* #3187/#3221: drop the #1951 icount charge on the RAM jump-cache hit path (killed by the
        * NS_ICOUNT_EXACT=1 icount-hit fixture). */
       JIT_ILK_RAM_MUT_ICOUNT_HIT,
       JIT_ILK_RAM_MUT_COUNT };

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern int s_ilk_ram_test_drop;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
#if defined(SHEEPSHAVER)
extern "C" int ns_nk_copy_access_requested_latched(void);

#endif

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern int s_ilk_ram_nk_copy;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern int s_ilk_ram_ir0_enabled;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern "C" { extern struct ns_ilk_verify_slot ns_ilk_verify; }

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
enum { ILKV_AGREE = 0, ILKV_UNMATCHED, ILKV_INTERP, ILKV_S1, ILKV_VECTOR, ILKV_NKCOPY, ILKV_OTHER_ROUTE,
       ILKV_COMPILED, ILKV_DIFFERENT, ILKV_COUNT };

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern uint64_t s_ilkv_pred[2], s_ilkv_cls[2][ILKV_COUNT];

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern int s_ilk_ram_ir0_rom_preset;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
struct JitIlkRamMemoDecode {
	uint32_t slot_lo, slot_hi, slots;          /* slot = ((t >> lo) ^ (t >> hi)) & (slots - 1) */
	uint32_t pr_msr_bit, pr_tag_bit;           /* tag = page | MSR[pr_msr_bit] << pr_tag_bit | 1 */
	uint32_t epoch_bits;                       /* low epoch_bits of epoch_cls_ctr */
	uint32_t cls_shift, cls_bits;              /* class = UBFX(epoch_cls_ctr, shift, bits) */
};

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern int s_ilk_arena_cross_enabled;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern uint64_t s_ilk_ram_hits_arena;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern bool s_ilk_ram_arena_cross_laid;

#endif
struct JitRasCensus {
	uint32_t top;                  /* offset 0:  ring write cursor [0..63] */
	uint32_t depth;                /* offset 4:  global saturating depth [0..64] */
	uint32_t jit_depth;            /* offset 8:  in-JIT saturating depth [0..64], reset on ABI prologue */
	uint32_t pad;                  /* offset 12 */
	uint64_t pushes_bl;            /* offset 16 */
	uint64_t pushes_bcl;           /* offset 24 */
	uint64_t skipped_pic_bcl;      /* offset 32 */
	uint64_t bclr_total;           /* offset 40 */
	uint64_t bclr_match_global;    /* offset 48 */
	uint64_t bclr_mismatch_global; /* offset 56 */
	uint64_t bclr_empty_global;    /* offset 64 */
	uint64_t bclr_match_injit;     /* offset 72 */
	uint64_t bclr_mismatch_injit;  /* offset 80 */
	uint64_t bclr_empty_injit;     /* offset 88 */
	uint64_t ram_hits_bclr;        /* offset 96 */
	uint64_t ram_hits_bcctr;       /* offset 104 */
	uint64_t rom_hits_bclr;        /* offset 112 */
	uint64_t rom_hits_bcctr;       /* offset 120 */
	uint32_t stack[64];            /* offset 128..383 */
};
extern JitRasCensus s_ras_census;
extern int s_ras_census_enabled;
#define JIT_HOST_RAS_DEFAULT 1
enum {
	JIT_HOST_RAS_MISS_EMPTY = 0,
	JIT_HOST_RAS_MISS_LR = 1,
	JIT_HOST_RAS_MISS_EPOCH = 2,
	JIT_HOST_RAS_MISS_FLAGS = 3,
	JIT_HOST_RAS_MISS_COUNT = 4
};
struct alignas(4096) JitHostRasStats {
	uint64_t pushes;
	uint64_t hits;
	uint64_t miss[JIT_HOST_RAS_MISS_COUNT];
	uint64_t sites_bl;
	uint64_t sites_blr;
};
extern JitHostRasStats s_host_ras;
#if (defined(SHEEPSHAVER) && !defined(PPC_JIT_STANDALONE_HARNESS))
extern int s_host_ras_enabled;

#endif
#if !((!defined(PPC_JIT_STANDALONE_HARNESS)))
extern "C" { extern struct ns_ilk_verify_slot ns_ilk_verify; }

#endif
extern "C" void ns_m18_pc_sample(uint32_t pc68k, uint32_t block_pc);
#if !defined(JIT_OOL_POLL_MM_DEFAULT)
#define JIT_OOL_POLL_MM_DEFAULT 1

#endif
extern int s_ool_poll_mm_enabled;
extern uint8_t s_pending_inline_interp_why;
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
#if (defined(SHEEPSHAVER))
extern int s_jit_mftb;

#endif

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
#if (defined(SHEEPSHAVER))
extern int s_jit_mftb_pair;

#endif

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
#if (defined(SHEEPSHAVER))
extern uint64_t s_mftb_sites;

#endif

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
#if (defined(SHEEPSHAVER))
extern uint64_t s_mftb_pair_hits;

#endif

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
#if (defined(SHEEPSHAVER))
extern uint32_t *s_mftb_tramp;

#endif

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
#if (defined(SHEEPSHAVER))
extern int s_jit_isync_fast;

#endif

#endif
extern "C" int  ns_jit_indirect_site_armed(uint32_t pc_val);   /* ppc-cpu.cpp */
extern "C" int ns_jit_gap_target_armed(void);
#define NS_JIP_F_MIXED_MODE 0x1u   /* keep in sync with ppc-cpu.cpp */
extern "C" int ns_m18_emulop_bridge_recipe(uint32_t *, uint32_t *);
extern uint32_t s_emulop_raise_pc;
extern uint32_t s_emulop_loop_top_pc;
#define NS_M18_DISPATCH_PC      0x68067dbcu        /* #50 arena dispatch decision (bgtctr cr1 / bgelr cr2) */
#define NS_M18_RTS_ENTRY_PC     0x680a73a8u        /* #50 arena rts handler (lwz r24,0(r1); b dispatch) */
#define NS_M18_DISPATCH_TOP_PC  0x68067da0u        /* #50 arena dispatch loop-top (lha r27,0(r24)) */
static constexpr int ARENA_BCCTR_COLD_MAX = 4;
struct ArenaBcctrCold {
	uint32_t *br_loc;
	uint32_t  pc;
	uint32_t  op;
	uint32_t  bi;
	bool      branch_if_set;
	int       nzcv_cond;
	int       icount_pos;
	uint8_t   r24_saved;
	int       dirty_n;
	int       dirty_host[RA_NUM_REGS];
	int       dirty_ppc[RA_NUM_REGS];
};
extern ArenaBcctrCold s_arena_bcctr_cold[ARENA_BCCTR_COLD_MAX];
extern int s_arena_bcctr_cold_n;
extern bool s_arena_bcctr_ft_can_continue;
extern bool s_arena_bcctr_continued;
#if !defined(JIT_SAME_PAGE_EBB_DEFAULT)
#define JIT_SAME_PAGE_EBB_DEFAULT 1
#endif
static constexpr int EBB_SIDE_EXIT_MAX = 4;
extern int s_jit_same_page_ebb;
extern uint64_t s_ebb_blocks, s_ebb_side_exits, s_ebb_fused_exits, s_ebb_cr_exits, s_ebb_3way_fused;
struct EbbDirtySnap {
	int8_t gpr_ppc[RA_NUM_REGS];
	int8_t vec_ppc[RA_VEC_NUM_REGS];
	uint8_t vec_kind[RA_VEC_NUM_REGS];
	uint8_t n_stores;
	void clear(void) {
		for (int i = 0; i < RA_NUM_REGS; ++i) gpr_ppc[i] = -1;
		for (int i = 0; i < RA_VEC_NUM_REGS; ++i) {
			vec_ppc[i] = -1;
			vec_kind[i] = RA_VEC_FREE;
		}
		n_stores = 0;
	}
	void capture(bool skip_arena_pins) {
		clear();
		const int first = skip_arena_pins ? ARENA_PIN_COUNT : 0;
		for (int i = first; i < RA_NUM_REGS; ++i) {
			if (ra_host_to_ppc[i] >= 0 && ra_dirty[i]) {
				gpr_ppc[i] = (int8_t)ra_host_to_ppc[i];
				++n_stores;
			}
		}
		for (int i = 0; i < RA_VEC_NUM_REGS; ++i) {
			if (ra_vec_kind[i] != RA_VEC_FREE && ra_vec_host_to_ppc[i] >= 0 && ra_vec_dirty[i]) {
				vec_ppc[i] = (int8_t)ra_vec_host_to_ppc[i];
				vec_kind[i] = (uint8_t)ra_vec_kind[i];
				++n_stores;
			}
		}
	}
};
struct EbbColdExit {
	uint32_t *br_loc;
	uint32_t  br_base_op;
	uint32_t  target_pc;
	int       icount_pos;
	uint8_t   r24_state;
	bool      arena_pin_active;
	bool      vscr_sat_qc_armed;
	EbbDirtySnap dirty_snap;
};
struct EbbTraceInsn {
	uint32_t pc;
	uint32_t op;
	bool     is_ebb_bc;
};
struct EbbTracePlan {
	EbbTraceInsn insns[PPC_JIT_AARCH64_MAX_BLOCK_INSNS];
	int count;
	int ebb_bc_count;
};
extern EbbColdExit s_ebb_cold[EBB_SIDE_EXIT_MAX];
extern int s_ebb_cold_count;
extern size_t s_ebb_cold_est_bytes;
extern bool s_ebb_cold_active;
extern bool s_ebb_cur_bc_eligible;
extern bool s_ebb_prev_was_fused_bc;
extern uint32_t *s_ebb_prev_fused_bc_ptr;
extern uint32_t *s_ebb_code_start;
extern size_t s_ebb_compile_reserve;
extern void jit_same_page_ebb_report_atexit(void);
extern bool jit_ebb_test_content_reuse_isolation(const uint8_t *ram, size_t size);
static inline bool jit_same_page_ebb_enabled(void) {
	static uint32_t s_ebb_epoch = 0;
	if (__builtin_expect(s_jit_same_page_ebb < 0 || s_ebb_epoch != g_jit_test_env_epoch, 0)) {
		s_ebb_epoch = g_jit_test_env_epoch;
		const bool has_ov = (s_jit_ov_same_page_ebb >= 0);
		const char *e = has_ov ? nullptr : getenv("NS_JIT_SAME_PAGE_EBB");
		const bool from_env = has_ov || (e && *e);
		s_jit_same_page_ebb = has_ov
			? s_jit_ov_same_page_ebb
			: (from_env
				? (JIT_SAME_PAGE_EBB_DEFAULT ? (strcmp(e, "0") != 0 ? 1 : 0) : (strcmp(e, "1") == 0 ? 1 : 0))
				: JIT_SAME_PAGE_EBB_DEFAULT);
		static bool s_ebb_atexit_reg = false;
		if (!s_ebb_atexit_reg) {
			s_ebb_atexit_reg = true;
			atexit(jit_same_page_ebb_report_atexit);
		}
		fprintf(stderr, "[JIT-EBB] armed=%d max_exits=%d (NS_JIT_SAME_PAGE_EBB; %s)\n",
		        s_jit_same_page_ebb, EBB_SIDE_EXIT_MAX, from_env ? "env" : "default");
	}
	return s_jit_same_page_ebb == 1;
}
static inline size_t ebb_cold_entry_bytes(uint8_t dirty_n, bool vscr_sat_qc) {
	return 48u + (size_t)dirty_n * 4u + (vscr_sat_qc ? 20u : 0u) + 160u;
}
static inline size_t ebb_cold_pending_bytes(void) {
	return s_ebb_cold_active ? s_ebb_cold_est_bytes : 0u;
}
static inline uint32_t jit_count_dirty_nonpinned_regs(bool skip_arena_pins) {
	uint32_t n = 0;
	const int first = skip_arena_pins ? ARENA_PIN_COUNT : 0;
	for (int i = first; i < RA_NUM_REGS; ++i)
		if (ra_host_to_ppc[i] >= 0 && ra_dirty[i]) ++n;
	for (int i = 0; i < RA_VEC_NUM_REGS; ++i)
		if (ra_vec_kind[i] != RA_VEC_FREE && ra_vec_host_to_ppc[i] >= 0 && ra_vec_dirty[i]) ++n;
	return n;
}
struct EbbColdScope {
	int prev_count;
	size_t prev_est;
	bool prev_active;
	bool prev_cur_bc;
	bool prev_was_fused;
	uint32_t *prev_fused_ptr;
	uint32_t *prev_code_start;
	size_t prev_reserve;
	EbbColdScope()
		: prev_count(s_ebb_cold_count), prev_est(s_ebb_cold_est_bytes),
		  prev_active(s_ebb_cold_active), prev_cur_bc(s_ebb_cur_bc_eligible),
		  prev_was_fused(s_ebb_prev_was_fused_bc), prev_fused_ptr(s_ebb_prev_fused_bc_ptr),
		  prev_code_start(s_ebb_code_start), prev_reserve(s_ebb_compile_reserve) {
		s_ebb_cold_count = 0;
		s_ebb_cold_est_bytes = 0;
		s_ebb_cold_active = false;
		s_ebb_cur_bc_eligible = false;
		s_ebb_prev_was_fused_bc = false;
		s_ebb_prev_fused_bc_ptr = NULL;
		s_ebb_code_start = NULL;
		s_ebb_compile_reserve = 0;
	}
	~EbbColdScope() {
		s_ebb_cold_count = prev_count;
		s_ebb_cold_est_bytes = prev_est;
		s_ebb_cold_active = prev_active;
		s_ebb_cur_bc_eligible = prev_cur_bc;
		s_ebb_prev_was_fused_bc = prev_was_fused;
		s_ebb_prev_fused_bc_ptr = prev_fused_ptr;
		s_ebb_code_start = prev_code_start;
		s_ebb_compile_reserve = prev_reserve;
	}
};
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern "C" bool ns_saverec_return_site(uint32_t pc, uint32_t word);

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
struct powerpc_registers;

#endif
extern int (*s_emulop_fline_test_fn)(void);
extern int s_emulop_bridge_state;
extern uint32_t *insn_code_offset[PPC_JIT_AARCH64_MAX_BLOCK_INSNS];
extern uint32_t *insn_code_end[PPC_JIT_AARCH64_MAX_BLOCK_INSNS];
extern uint32_t  insn_ppc_pc[PPC_JIT_AARCH64_MAX_BLOCK_INSNS];
extern uint32_t  insn_source_op[PPC_JIT_AARCH64_MAX_BLOCK_INSNS];
extern int       insn_count;
extern uint32_t jit_miss_count[64];
extern uint32_t jit_xo_miss[1024];
extern uint32_t jit_total_miss;
extern uint32_t jit_total_hit;
extern uint32_t jit_blocks_attempted;
extern uint32_t jit_blocks_complete;
extern uint32_t jit_cum_fail_opc[64];
extern uint32_t jit_cum_fail_xo31[1024];
extern uint32_t jit_cum_fail_total;
extern bool pjit_unavail_gate_checked[2];
#if (defined(SHEEPSHAVER) && !defined(PPC_JIT_STANDALONE_HARNESS))
extern uint64_t ns_vec_gate_jit_sites[2];    /* ppc-cpu.cpp: tests emitted */

#endif
#if !((defined(SHEEPSHAVER) && !defined(PPC_JIT_STANDALONE_HARNESS)))
extern uint64_t ns_vec_gate_jit_sites[2];

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern "C" bool ns_string_x_observers_active(void);

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern "C" bool ns_string_x_flat_ram_allowed(void);

#endif
#if defined(NS_MMIO_BACKPATCH)
#define MMIO_SITE_MAX 4096

#endif
#if defined(NS_MMIO_BACKPATCH)
struct mmio_site_entry {
	uint32_t *site;
	uint32_t orig_insn;
	int mode;        /* MMIOPatchMode: picks the thunk's load value convention */
	uint32_t guest_pc;
	uint8_t guest_pc_status;   /* #3161 MMIOSitePCStatus: UNMAPPED / EXACT / AMBIGUOUS */
};

#endif
#if defined(NS_MMIO_BACKPATCH)
extern struct mmio_site_entry mmio_sites[MMIO_SITE_MAX];

#endif
#if defined(NS_MMIO_BACKPATCH)
extern int n_mmio_sites;

#endif
#if defined(NS_MMIO_BACKPATCH)
extern uint32_t *mmio_thunk_entry;

#endif
#if defined(NS_MMIO_BACKPATCH)
extern int n_mmio_thunks;

#endif
#if defined(NS_MMIO_BACKPATCH)
extern size_t mmio_thunk_bytes;

#endif
#if defined(NS_MMIO_BACKPATCH)
extern bool mmio_site_census_atexit_registered;

#endif
#if defined(NS_MMIO_BACKPATCH)
extern bool mmio_site_direct_atexit_registered;

#endif
#if defined(NS_MMIO_BACKPATCH)
static const uint32_t mmio_selftest_base = 0xF3050000u;

#endif
#if defined(NS_MMIO_BACKPATCH)
#define MMIO_SELFTEST_CACHE_KB   ((size_t)393216)   /* 384 MiB: the lane needs > 128 MiB */

#endif
#if defined(NS_MMIO_BACKPATCH)
extern bool mmio_selftest_session_reinit;

#endif
extern int installer_psn_fix;
#define JIT_THRASH_RING 64
extern uint64_t jit_thrash_ts[JIT_THRASH_RING];
extern unsigned jit_thrash_n;
extern bool jit_thrash_armed;
extern uint64_t jit_thrash_warnings;
enum JitContentReuseMode : uint8_t { JIT_CR_OFF = 0, JIT_CR_ON = 1, JIT_CR_SHADOW = 2 };
extern JitContentReuseMode jit_content_reuse_mode;
enum JitContentReuseState : uint8_t { JIT_CR_EMPTY = 0, JIT_CR_LIVE, JIT_CR_DORMANT, JIT_CR_DORMANT_INELIGIBLE };
enum JitContentReuseMiss : uint8_t {
    JIT_CR_MISS_GENERATION = 0, JIT_CR_MISS_INELIGIBLE, JIT_CR_MISS_CONTEXT,
    JIT_CR_MISS_FETCH_PTR, JIT_CR_MISS_LENGTH, JIT_CR_MISS_BYTES,
    JIT_CR_MISS_OUTGOING, JIT_CR_MISS_COUNT
};
enum JitContentReuseRefuse : uint8_t {
    JIT_CR_REFUSE_SCOPE = 0, JIT_CR_REFUSE_SITES, JIT_CR_REFUSE_SHAPE,
    JIT_CR_REFUSE_CONTEXT_FULL, JIT_CR_REFUSE_ARENA_FULL, JIT_CR_REFUSE_COUNT
};
struct JitContentReuseRecord {
    uint32_t pc, xl_key;
    uint8_t state, reason, stub_reach;
    bool complete;
    uint16_t ctx, nsites, n_words;
    uint32_t words_off, sites_off, mmio_n;
    uint64_t generation;
    uint32_t *code, *end, *chain;
    const uint8_t *fetch0;
};
static constexpr uint32_t JIT_CR_TABLE = 1u << 18;           /* direct-mapped by pc */
extern JitContentReuseRecord *jit_cr_table;
extern uint32_t *jit_cr_arena;
struct JitContentReuseStats {
    uint64_t captures, collisions, dormant, dormant_ineligible, lookups, hits;
    uint64_t bytes_validated, words_validated, arena_resets;
    uint64_t miss[JIT_CR_MISS_COUNT], refuse[JIT_CR_REFUSE_COUNT];
    uint64_t shadow_would_hit, shadow_match, shadow_skipped;
    uint64_t shadow_mismatch_shape, shadow_mismatch_word, shadow_mismatch_sites;
    uint64_t sites_reverted, sites_released, sites_repatched;
};
extern JitContentReuseStats jit_cr;
enum : uint8_t {
    JIT_CR_STUB_NEAR = 0,
    JIT_CR_STUB_TRANSITION = 1,
    JIT_CR_STUB_FAR = 2,
};
extern int s_xl_high_va_handoff;
extern uint64_t s_xl_high_va_memo_hits;
extern uint64_t s_xl_high_va_gate_hits;
extern uint64_t s_xl_dcache_handoff_reused;
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
struct ns_xl_census_rec { uint32_t gen; uint32_t key; uint8_t inval; uint32_t n; };

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern std::unordered_map<uint32_t, ns_xl_census_rec> *s_xl_census;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern uint64_t s_xl_inval_blocks;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
enum { JIT_CENSUS_SRC_OTHER = 0, JIT_CENSUS_SRC_KEY = 1, JIT_CENSUS_SRC_ICBI = 2,
       JIT_CENSUS_SRC_ICBI_ALIAS = 3, JIT_CENSUS_SRC_HOST = 4, JIT_CENSUS_SRC_N = 5 };

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern "C" { extern unsigned g_jit_census_inval_src; }

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern uint64_t s_jc_inval_by_src[JIT_CENSUS_SRC_N], s_jc_regen_by_src[JIT_CENSUS_SRC_N];

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS) && defined(__APPLE__) && defined(__aarch64__))
extern std::unordered_map<uint64_t, uint64_t> *s_xl_samp_hist;

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
enum SeqAluKind : uint8_t {
	SEQ_ALU_NONE = 0,
	SEQ_ALU_ADDI,
	SEQ_ALU_ADDIS,
	SEQ_ALU_ORI,
	SEQ_ALU_ORIS,
	SEQ_ALU_XORI,
	SEQ_ALU_XORIS,
	SEQ_ALU_ADD,
	SEQ_ALU_SUBF,
	SEQ_ALU_AND,
	SEQ_ALU_OR,
	SEQ_ALU_XOR,
	SEQ_ALU_RLWINM,
};

#endif

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
struct SeqSpanItem {
	uint32_t op, pc;
	uint32_t opc, rd, ra, rb;
	int32_t simm;
	int32_t eff_disp;
	uint32_t width;
	SeqAluKind alu_kind;
	bool is_store, is_update, sign_ext, is_fp;
};

#endif

#endif
extern int s_jit_self_loop_persist;
extern bool jit_self_loop_persist_enabled(void);
extern int s_jit_self_loop_diamond;
extern uint64_t s_sl_blocks , s_sl_bdnz , s_sl_bc , s_sl_bdnzc;
extern uint64_t s_sl_ctr_reg , s_sl_poll_reg , s_sl_mem_loops;
extern uint64_t s_sl_diamond_blocks;
extern uint64_t s_sl_segmented_blocks;
enum SelfLoopKind : uint8_t {
	SL_NONE = 0,
	SL_BDNZ,
	SL_BC,
	SL_BDNZ_COND
};
static constexpr int SL_MAX_FWD = 4;
struct SlFwdSkip {
	int idx;
	uint32_t pc;
	uint32_t target_pc;
};
struct SelfLoopPlan {
	bool segmented;
	bool active;
	SelfLoopKind kind;
	int branch_idx;
	uint32_t branch_pc;
	uint32_t word0;
	uint32_t gpr_mask;
	uint32_t written_gpr_mask;
	uint32_t fpr_mask;
	uint32_t written_fpr_mask;
	uint32_t vr_mask;
	uint32_t written_vr_mask;
	int load_ops;
	int store_ops;
	int mem_ops;
	bool has_fp;
	bool has_vec;
	int aux_slot; /* -1 if all 8 GPR slots used; else RA_NUM_REGS - 1 (W28) */
	int aux_host; /* -1 or RA_FIRST_REG + aux_slot */
	SlFwdSkip fwd[SL_MAX_FWD];
	int n_fwd;
	bool all_mem_cold_flush;
	bool ctr_cold_flush;
	int cr_idx;
	bool sink_cr_mem;
};
#if (defined(SHEEPSHAVER) && !defined(PPC_JIT_STANDALONE_HARNESS))
extern bool ppc_jit_routing_bound_canonical;

#endif

/* ---- Cross-TU function declarations ---- */
extern void jit_chain_watch_init(void);
extern bool jit_retry_sc_incoming_target(uint32_t pc);
extern bool jit_retry_tail_target(uint32_t pc);
extern bool jit_retry_tail_chain_forbidden();
extern void jit_retry_tail_clear();
#if !((!defined(PPC_JIT_STANDALONE_HARNESS)))
extern bool jit_ilk_ram_flat_mut_admit_incomplete(uint32_t);

#endif
#if !((!defined(PPC_JIT_STANDALONE_HARNESS)))
extern bool jit_ilk_ram_flat_mut_drop_forget(uint32_t);

#endif
#if !((!defined(PPC_JIT_STANDALONE_HARNESS)))
extern bool jit_ilk_ram_flat_mut_drop_inval_range(uint32_t);

#endif
extern void jit_emit_digest_block(const uint32_t *start, const uint32_t *end,
	uint32_t guest_pc, int guest_insns);
extern void jit_bc_flush(void);
extern void jit_bc_metadata_rollover(void);
extern bool jit_chain_refuse_skip_poll_cycle(uint32_t owner_pc, uint32_t target_pc);
extern void jit_chain_note_skip_poll_edge(uint32_t owner_pc, uint32_t target_pc);
extern struct jit_chain_site *record_chain_site(uint32_t next_pc, uint32_t *patch_loc);
extern void jit_chain_owner_note_patch(struct jit_chain_site *site,
	bool owner_live, bool succeeded);
extern void patch_chain_sites(uint32_t pc, uint32_t *chain_code);
extern bool jit_chain_link_offset(const uint32_t *patch_loc, uint32_t *target, bool write_open,
                                  ptrdiff_t *out_off);
#define JIT_CHAIN_VENEER_SLOTS 16384u          /* #275 far-link pool: one word each, 64 KiB */
extern uint32_t *chain_veneer_pool, chain_veneer_cursor, chain_veneer_used;
extern uint64_t chain_veneers_made, chain_veneers_shared, chain_veneers_exhausted;
extern int s_jit_chain_veneer;
extern void jit_bc_invalidate_pc(uint32_t pc);
extern const struct jit_bc_entry *jit_bc_lookup(uint32_t pc);
extern struct jit_bc_entry *jit_bc_find_entry(uint32_t pc);
extern "C" void ppc_jit_aarch64_pointer_chase_hit(uint32_t pc, uint32_t source,
	uint32_t loaded, uint32_t cached_r12, uint32_t r3, uint32_t lr,
	uint64_t native_mem_base);
extern bool jit_pc_is_phase_auto_site(uint32_t pc);
extern "C" __attribute__((weak)) void ppc_jit_cpu_profile_phase_start(void);
extern "C" __attribute__((weak)) void ppc_jit_cpu_profile_phase_stop(void);
extern "C" __attribute__((weak)) void ppc_jit_platform_profile_phase_start(void);
extern "C" __attribute__((weak)) void ppc_jit_platform_profile_phase_stop(void);
extern "C" __attribute__((weak)) void ppc_jit_platform_profile_phase_get_json(char *buf, int bufsz);
extern "C" __attribute__((weak)) void ppc_jit_cpu_profile_phase_get_json(char *buf, int bufsz);
extern bool jit_bc_insert(uint32_t pc, uint32_t *code, uint32_t *code_end,
                          uint32_t *chain_code, bool complete, int n_insns = 0);
extern bool jit_input_edge_trace_enabled(void);
extern void emit_load_fpr_raw(JitCompilerState &jit, int fd, int fpr_num);
extern void emit_store_fpr_raw(JitCompilerState &jit, int fs, int fpr_num);
extern void emit_fmov_d(JitCompilerState &jit, int dd, int dn);
extern "C" int ppc_jit_mmio_site_guest_pc(const void *host_pc, uint32_t *guest_pc_out);
extern void ra_reset(void);
extern void crtrace_dump_atexit(void);
extern bool jit_sfx_queue_probe_matches_runtime(uint32_t pc, uint32_t opcode);
extern bool jit_sfx_process_probe_matches_runtime(uint32_t pc, uint32_t opcode);
extern void jit_sfx_queue_probe_init(void);
extern void ra_evict(JitCompilerState &jit, int slot);
extern void emit_arena_pin_preload(JitCompilerState &jit);
extern void ra_bind_arena_pins(void);
extern void emit_arena_pin_flush(JitCompilerState &jit, bool update_gs_r24 = true);
extern void ra_flush_nonpinned(JitCompilerState &jit);
extern int ra_load(JitCompilerState &jit, int n);
extern int ra_store(JitCompilerState &jit, int n);
extern int ra_reserve_store(JitCompilerState &jit, int n);
extern void ra_commit_store(JitCompilerState &jit, int n, int host);
extern void emit_cr_field_from_nzcv_core_pub(JitCompilerState &jit, uint32_t crd, uint32_t lt_cond, int so_reg = -1);
extern void ra_flush_all(JitCompilerState &jit);
extern void ra_materialize_gpr(JitCompilerState &jit, int ppc);
extern void emit_sfx_queue_probe(JitCompilerState &jit, int value_reg, int r4_reg, int ea_reg);
extern void emit_sfx_process_probe(JitCompilerState &jit);
extern void emit_load_gpr(JitCompilerState &jit, int rd, int n);
extern void ra_fp_reset(JitCompilerState &jit);
extern void ra_vec_evict(JitCompilerState &jit, int slot);
extern int ra_vec_alloc_slot(JitCompilerState &jit, int lo, int hi, uint32_t pin_mask);
extern int ra_fp_load(JitCompilerState &jit, int n, uint32_t pin_mask = 0);
extern int ra_fp_store(JitCompilerState &jit, int n, uint32_t pin_mask = 0);
extern void ra_fp_flush_all(JitCompilerState &jit);
extern void ra_vec_flush_and_invalidate_all(JitCompilerState &jit);
extern void ns_xl_flush_and_clean(JitCompilerState &jit);
extern void emit_load_gpr64_tmp(JitCompilerState &jit, int xd, int n, int tmp);
extern void emit_load_gpr64(JitCompilerState &jit, int xd, int n);
extern void emit_store_gpr64(JitCompilerState &jit, int xs, int n);
extern void emit_lsl64_imm(JitCompilerState &jit, int rd, int rn, int imm);
extern void emit_lsr64_imm(JitCompilerState &jit, int rd, int rn, int imm);
extern void emit_load_imm64(JitCompilerState &jit, int rd, uint64_t imm);
extern void emit_fp_load_single_convert(JitCompilerState &jit, int fd);
extern void emit_fp_store_single_convert(JitCompilerState &jit, int fs);
extern bool jit_scalar_fp_fast_enabled(void);
extern bool jit_scalar_fp_nan_only_enabled(void);
#if (!defined(PPC_ENABLE_FPU_EXCEPTIONS) || !PPC_ENABLE_FPU_EXCEPTIONS)
extern bool jit_scalar_fp_enabled(void);

#endif
#if (!defined(PPC_ENABLE_FPU_EXCEPTIONS) || !PPC_ENABLE_FPU_EXCEPTIONS)
extern void emit_fp_cold_tails(JitCompilerState &jit);

#endif
#if (!defined(PPC_ENABLE_FPU_EXCEPTIONS) || !PPC_ENABLE_FPU_EXCEPTIONS)
extern void emit_scalar_fp_finish_double(JitCompilerState &jit, int hD, int res, uint32_t kind, int hA, int hB, int hC);

#endif
#if (!defined(PPC_ENABLE_FPU_EXCEPTIONS) || !PPC_ENABLE_FPU_EXCEPTIONS)
extern void emit_scalar_fp_finish_single(JitCompilerState &jit, int hD, uint32_t kind, int hA, int hB, int hC,
                                         uint32_t *pre_slow_branch);

#endif
extern void emit_load_mem_base(JitCompilerState &jit, uint32_t block_pc);
extern bool ns_shadow_access_census_enabled();
extern void ns_m18_shadow_jit_probe_summary(void);
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern void emit_fmc_jit_lane(JitCompilerState &jit, int ea_reg, uint32_t width, bool store);

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern bool ns_xl_cross_ccmp_enabled();

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern void emit_xl_cross_chain_guard(JitCompilerState &jit, XlCrossGuard &g, uint32_t target_pc);

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern void emit_xl_cross_chain_tail(JitCompilerState &jit, XlCrossGuard &g, uint32_t *patch_loc, uint32_t key, bool is_call = false);

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern bool ns_xl_repatch_refused(const struct jit_chain_site *site, uint32_t target_pc,
                                  uint32_t **defer_lit_out, uint32_t *defer_tk_out);

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern "C" void ns_xlate_jit_unflushed_stop(void);

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern void emit_xl_legacy_stub_call(JitCompilerState &jit);

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern void emit_xl_miss_call(JitCompilerState &jit);

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern void emit_xl_slow_exit_with_snap(JitCompilerState &jit, bool arena_pin_active,
                                        const XlDirtyRegSnap &snap,
                                        uint8_t sl_ctr_reg_plus1, bool vscr_sat_qc_armed,
                                        uint32_t cur_op, uint32_t cur_pc, bool cur_flushed,
                                        int icount_pos, uint8_t rev_gpr_plus1 = 0, uint8_t rev_host_reg = 0,
                                        bool in_self_loop_mem = false);

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern void emit_xl_wrap_slow_exit_inline(JitCompilerState &jit);

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern "C" void ns_xlate_multi_straddle_stub(void);
extern "C" void ns_jit_exit_census_note_ea_wrap(void);
extern "C" bool ns_lwarx_align_trap_enabled(void);
extern void emit_xl_multi_straddle_call(JitCompilerState &jit);
extern void emit_xl_inline_slow_exit_body(JitCompilerState &jit);
extern void emit_xlate_fast_hit(JitCompilerState &jit, int ea_reg, uint32_t width, bool store, XlFastHitSite &s,
                                XlColdEntry *defer_out = NULL, bool multi_straddle = false);

#endif
extern bool wp3_arena_census_armed();
extern void emit_wp3_arena_attempt(JitCompilerState &jit, int ea_reg, uint32_t width, bool store, uint32_t pc,
                                    bool canonical = false);
extern void emit_stage6_edp_transfer_preflight(JitCompilerState &jit, int ea_reg, uint32_t width);
extern void emit_shadow_base(JitCompilerState &jit, int ea_reg, uint32_t width, bool store = false
#if !defined(PPC_JIT_STANDALONE_HARNESS)
                             , XlEaWrapInfo *wrap_io = NULL
#endif
);
extern void jit_fatal_record_native_load(JitCompilerState &jit, uint8_t width, int ea_host);
extern void emit_ea_wrap_cold_call(JitCompilerState &jit, int rt, int ea, uint32_t width, bool is_store, bool bswap = false);
extern void emit_load_imm32(JitCompilerState &jit, int rd, int32_t imm);
extern void emit_and_imm32(JitCompilerState &jit, int wd, int wn, uint32_t mask, int scratch);
extern void emit_orr_imm32(JitCompilerState &jit, int wd, int wn, uint32_t imm, int scratch);
extern void emit_eor_imm32(JitCompilerState &jit, int wd, int wn, uint32_t imm, int scratch);
extern void emit_ands_imm32(JitCompilerState &jit, int wd, int wn, uint32_t mask, int scratch);
extern void emit_read_xer_so(JitCompilerState &jit, int rd);
extern bool cr0w_enabled(void);
extern void emit_divw_cold_body(JitCompilerState &jit, int hA, int hD);
extern void emit_divw_cold_tails(JitCompilerState &jit);
extern void emit_update_cr0_from_nz(JitCompilerState &jit, bool flags_clean_v, int so_reg = -1);
extern void emit_arena_stlog(JitCompilerState &jit, uint32_t sz, int val_reg, int rev);
extern void emit_read_xer_ca(JitCompilerState &jit, int rd);
extern void emit_write_xer_ca_from_carry(JitCompilerState &jit);
extern void emit_flush_live_ca(JitCompilerState &jit);
extern void emit_set_xer_ca(JitCompilerState &jit, int val);
extern void emit_write_xer_ov_so_from_overflow(JitCompilerState &jit);
extern void emit_load_ea_base(JitCompilerState &jit, int ra_num);
extern void emit_load_vr_raw(JitCompilerState &jit, int qd, int vr_num);
extern void emit_store_vr_raw(JitCompilerState &jit, int qs, int vr_num);
extern void ra_vr_flush_reg(JitCompilerState &jit, int vr_num);
extern int ra_vr_load(JitCompilerState &jit, int vr_num, uint32_t pin_mask = 0);
extern int ra_vr_load_or(JitCompilerState &jit, int vr_num, int fallback_vreg, uint32_t pin_mask = 0);
extern int ra_vr_store_or(JitCompilerState &jit, int vr_num, int fallback_vreg, uint32_t pin_mask = 0);
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern void emit_xl_dirty_snap_flush(JitCompilerState &jit, const XlDirtyRegSnap &snap);

#endif
extern void emit_vr_binop(JitCompilerState &jit, int va, int vb, int vd, uint32_t base_op);
extern void emit_record_cr6_from_vreg(JitCompilerState &jit, int vreg);
extern void emit_lvx_words(JitCompilerState &jit, int vd);
extern bool wp4_native_requested();
extern bool wp4_path_requested();
extern bool wp4_native_site(uint32_t pc);
extern uint64_t wp4_native_generation();
extern void wp4_native_completed(powerpc_registers *regs,uint64_t pc_opcode,
    uint32_t ea,uint32_t value,const void *served,const uint32_t *site,
    uint64_t generation,uint64_t fault_before);
extern uint32_t *emit_wp4_native_begin(JitCompilerState &jit, bool path=false);
extern void emit_wp4_native_bank_save(JitCompilerState &jit);
extern void emit_wp4_native_bank_restore(JitCompilerState &jit);
extern void emit_wp4_native_complete(JitCompilerState &jit, uint32_t pc,uint32_t opcode,uint32_t *site,
                                      bool store,int value,int ea);
extern void emit_traced_word_store(JitCompilerState &jit, int value,int ea,unsigned lane=0,
                                   uint32_t wp4_pc=0,uint32_t wp4_opcode=0);
extern JitCompileEmissionPolicy jit_compile_emission_policy();
extern size_t jit_compile_byte_limit(size_t reserve);
extern bool jit_compile_cache_available(size_t *available);
extern void emit_stvx_words(JitCompilerState &jit, int vs);
extern void emit_lve_element(JitCompilerState &jit, int vd, uint32_t width);
extern void emit_stve_element(JitCompilerState &jit, int vs, uint32_t width);
extern void emit_lvshift(JitCompilerState &jit, int vd, bool left);
extern void emit_vmrg(JitCompilerState &jit, int va, int vb, int vd, uint32_t zip);
extern void emit_vslo_vsro(JitCompilerState &jit, int va, int vb, int vd, bool is_right);
extern void emit_vsl_vsr(JitCompilerState &jit, int va, int vb, int vd, bool is_right);
extern void emit_vpk_w2h(JitCompilerState &jit, int va, int vb, int vd, uint32_t qxtn_lo, uint32_t qxtn2_hi);
extern void emit_vpkpx(JitCompilerState &jit, int va, int vb, int vd);
extern void emit_vupkpx(JitCompilerState &jit, int vb, int vd, bool low);
extern void emit_vmul_byte(JitCompilerState &jit, int va, int vb, int vd, bool odd, uint32_t mull);
extern void emit_vmul_hword(JitCompilerState &jit, int va, int vb, int vd, bool odd, uint32_t mull);
extern void emit_vmsumhm(JitCompilerState &jit, int va, int vb, int vc, int vd, bool is_signed);
extern void emit_vsat_addsub(JitCompilerState &jit, int va, int vb, int vd, uint32_t qop, uint32_t wop);
extern void emit_vmhaddshs(JitCompilerState &jit, int va, int vb, int vc, int vd, bool round);
extern void emit_vmsumshs(JitCompilerState &jit, int va, int vb, int vc, int vd);
extern void emit_vpk_h2b_sat(JitCompilerState &jit, int va, int vb, int vd, uint32_t qxtn_lo, uint32_t qxtn2_hi, bool dest_signed);
extern void emit_vpk_w2h_sat(JitCompilerState &jit, int va, int vb, int vd, uint32_t qxtn_lo, uint32_t qxtn2_hi, bool dest_signed);
extern void emit_vsum4shs(JitCompilerState &jit, int va, int vb, int vd);
extern void emit_vsum2sws(JitCompilerState &jit, int va, int vb, int vd);
extern void emit_vsum4bs(JitCompilerState &jit, int va, int vb, int vd, bool is_signed);
extern void emit_vsumsws(JitCompilerState &jit, int va, int vb, int vd);
extern void emit_vcvt_fixed_to_fp(JitCompilerState &jit, uint32_t uimm, int vb, int vd, bool is_signed);
extern void emit_vcvt_fp_to_fixed(JitCompilerState &jit, uint32_t uimm, int vb, int vd, bool is_signed);
extern void vfp_spec_deopt_reset(void);
extern bool vfp_spec_pc_is_deopted(uint32_t pc);
extern "C" void ns_jit_vfp_spec_deopt_pc(uint32_t pc);
extern void emit_vfp_spec_flush_nan(JitCompilerState &jit);
extern void emit_vfp_spec_replay_tails(JitCompilerState &jit);
extern void emit_vfp_cold_tails(JitCompilerState &jit);
extern void emit_vfp_binary(JitCompilerState &jit, int va, int vb, int vd, uint32_t op_v2_v0_v1,
                            bool flush_result, bool apply_nan_fixup, bool force_rne = false);
extern void emit_vfp_unary_est(JitCompilerState &jit, int vb, int vd, bool is_rsqrte);
extern void emit_vfp_explog(JitCompilerState &jit, int vb, int vd, bool is_log);
extern void emit_vfp_fused(JitCompilerState &jit, int va, int vb, int vc, int vd, bool negative_subtract);
extern void emit_icount_charge(JitCompilerState &jit, int n);
extern void emit_bare_epilogue(JitCompilerState &jit);
extern void emit_bare_epilogue_tail(JitCompilerState &jit);
extern void emit_fpscr_recompute_vx_fex(JitCompilerState &jit);
extern void emit_fpscr_sync_rn_to_fpcr(JitCompilerState &jit);
#if (defined(PPC_JIT_STANDALONE_HARNESS))
extern "C" __attribute__((weak)) int ns_passive_caller_armed(void);

#endif
#if (defined(PPC_JIT_STANDALONE_HARNESS))
extern "C" __attribute__((weak)) void ns_passive_caller_native_begin(uint32_t,uint32_t);

#endif
#if (defined(PPC_JIT_STANDALONE_HARNESS))
extern "C" __attribute__((weak)) void ns_passive_caller_native_complete(uint32_t,uint32_t,uint32_t,int,int);

#endif
extern void emit_passive_native_call(JitCompilerState &jit, uint32_t site,uint32_t opcode,bool begin,
    int taken=1,bool pc_published=true,uint32_t unpublished_target=0);
extern void emit_passive_native_complete(JitCompilerState &jit, int taken=1,bool pc_published=true,
    uint32_t unpublished_target=0);
extern void emit_passive_native_forward(JitCompilerState &jit, uint32_t target,bool branch_if_nonzero);
extern void emit_epilogue_with_pc(JitCompilerState &jit, uint32_t next_pc,int passive_taken=1,bool ra_already_flushed=false);
extern bool jit_ebb_has_cold_headroom(JitCompilerState &jit);
extern void jit_crtrace_init_once(void);
extern void emit_vm_postpublish_scheduler_transition(JitCompilerState &jit, uint32_t pc);
extern void emit_vm_postpublish_producer_receipt(JitCompilerState &jit, uint32_t pc);
extern void emit_unchained_epilogue_with_pc(JitCompilerState &jit, uint32_t next_pc);
#if (defined(PPC_JIT_STANDALONE_HARNESS))
extern "C" __attribute__((weak)) int ns_dispatch_68k_observers_armed(void);

#endif
extern void emit_indirect_not_taken_exit(JitCompilerState &jit, uint32_t next_pc);
extern "C" uint64_t ppc_jit_aarch64_ilk_miss_mask(void);
extern void emit_ilk_hit_count(JitCompilerState &jit, uint64_t *ctr, int base_reg, const void *base, int rt, int addr);
#if (defined(PPC_JIT_STANDALONE_HARNESS))
extern "C" __attribute__((weak)) const volatile uint64_t *ns_dispatch_observe_mask_addr(void);

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern bool jit_ilk_ram_flat_mut_admit_incomplete(uint32_t xl_key);

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern bool jit_ilk_ram_flat_mut_drop_forget(uint32_t xl_key);

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern bool jit_ilk_ram_flat_mut_drop_inval_range(uint32_t xl_key);

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern "C" void ppc_jit_aarch64_ilk_verify_note(uint32_t pc, int how, const void *fn, int xl_class, uint32_t xl_key,
                                               int exact, uint32_t msr);

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern JitIlkRamMemoDecode jit_ilk_ram_memo_decode(void);

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern bool jit_ilk_ram_memo_layout_ok(const JitIlkRamMemoDecode &d);

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern void emit_ilk_ram_stub(JitCompilerState &jit);

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern void emit_xl_legacy_load_global(JitCompilerState &jit, int rd, const void *addr);

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern void emit_xl_legacy_stub(JitCompilerState &jit);

#endif
extern void emit_ras_census_prologue_reset(JitCompilerState &jit);
extern void emit_ras_census_push(JitCompilerState &jit, uint32_t ret_pc, bool is_bcl, bool is_pic_grab);
extern void emit_ras_census_bclr_probe(JitCompilerState &jit);
extern void jit_ras_census_report(const char *when);
#if (defined(SHEEPSHAVER) && !defined(PPC_JIT_STANDALONE_HARNESS))
extern void emit_ras_call_epilogue(JitCompilerState &jit, uint32_t pc, uint32_t target);

#endif
#if (defined(SHEEPSHAVER) && !defined(PPC_JIT_STANDALONE_HARNESS))
extern void emit_host_ras_blr_probe(JitCompilerState &jit, uint32_t pc, int charge);

#endif
#if (defined(SHEEPSHAVER) && !defined(PPC_JIT_STANDALONE_HARNESS))
extern void jit_host_ras_report(const char *when);

#endif
#if !((defined(SHEEPSHAVER) && !defined(PPC_JIT_STANDALONE_HARNESS)))
extern void emit_ras_call_epilogue(JitCompilerState &jit, uint32_t, uint32_t);

#endif
#if !((defined(SHEEPSHAVER) && !defined(PPC_JIT_STANDALONE_HARNESS)))
extern void emit_host_ras_blr_probe(JitCompilerState &jit, uint32_t, int);

#endif
#if !((defined(SHEEPSHAVER) && !defined(PPC_JIT_STANDALONE_HARNESS)))
extern void jit_host_ras_report(const char *);

#endif
#if !((!defined(PPC_JIT_STANDALONE_HARNESS)))
extern "C" void ppc_jit_aarch64_ilk_verify_note(uint32_t, int, const void *, int, uint32_t, int, uint32_t);

#endif
extern void emit_indirect_lookup_in(JitCompilerState &jit, uint32_t pc, bool lk, int charge, const JitIlkTable &t,
                                    bool ram_tgt = false, bool ram_bcctr = false, bool ram_first = false,
                                    bool is_bcctr = false);
extern void emit_indirect_lookup(JitCompilerState &jit, uint32_t pc, bool lk, int charge, bool bclr_site = false);
extern void emit_indirect_lookup_arena(JitCompilerState &jit, uint32_t pc, bool lk, int charge, bool bcctr = false);
extern void emit_indirect_lookup_bclr(JitCompilerState &jit, uint32_t pc, int kind, int charge);
extern "C" void ppc_jit_aarch64_indirect_lookup_report(const char *when);
extern "C" int ppc_jit_aarch64_indirect_lookup_hb(char *buf, size_t n);
extern uint64_t jit_fastpath_hits(void);
extern "C" void ppc_jit_aarch64_fastpath_report(const char *when);
extern "C" void ppc_jit_aarch64_fgap_test_codegen(int on);
extern void emit_fgap_count(JitCompilerState &jit, unsigned slot);
extern void emit_entry_spcflags_poll(JitCompilerState &jit, uint32_t block_start_pc);
extern void emit_chrp_access_ledger_instruction_enter(JitCompilerState &jit, uint32_t pc);
extern void emit_loader_read_instruction(JitCompilerState &jit, uint32_t pc,uint32_t op);
extern void emit_copy_call_instruction(JitCompilerState &jit, uint32_t pc,uint32_t op);
extern void emit_fptb_native_note(JitCompilerState &jit, uint32_t op, uint32_t pc, bool is_load, int rb_host);
extern void emit_inline_interp_call(JitCompilerState &jit, uint32_t op, uint32_t cur_pc, uint8_t why_cause);
extern void emit_inline_interp_call(JitCompilerState &jit, uint32_t op, uint32_t cur_pc);
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern int xl_get_icount_pos(void);

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern size_t xl_cold_entry_max_bytes(JitCompilerState &jit, bool arena_pin, bool cur_flushed, bool vec_fast, uint32_t dirty_stores, bool sl_ctr, bool rev_fix = false, bool sink_cr_mem = false);

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern void emit_xl_ea_wrap_tramp(JitCompilerState &jit);

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern void emit_xl_miss_tramp(JitCompilerState &jit);

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern void emit_xl_slow_exit_stub(JitCompilerState &jit);

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern void emit_xl_slow_exit_body(JitCompilerState &jit, uint32_t cur_op, uint32_t cur_pc, bool cur_flushed, int icount_pos);

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern void emit_xl_cold_tails(JitCompilerState &jit);

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern void emit_xl_wrap_slow_cold_tails(JitCompilerState &jit);

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
#if (defined(SHEEPSHAVER))
extern bool emit_isync_fast_skip(JitCompilerState &jit, uint32_t op, uint32_t pc);

#endif

#endif
extern void emit_indirect_observe(JitCompilerState &jit, uint32_t site_pc, uint32_t flags);
extern void emit_gap_target_observe(JitCompilerState &jit, uint32_t site_pc, uint32_t opcode);
extern void emit_arena_disp_load_regs(JitCompilerState &jit);
extern void emit_arena_disp_flush_hits(JitCompilerState &jit);
extern void emit_emulop_fline_bridge(JitCompilerState &jit, uint32_t loop_top_pc);
extern void emit_save_lr_if_link(JitCompilerState &jit, uint32_t cur_pc, bool lk);
extern const jit_fatal_load_site *jit_fatal_map_sites(const jit_fatal_map *map);
extern void emit_materialize_cr0(JitCompilerState &jit);
extern void lazy_update_cr0(JitCompilerState &jit, int result_reg);
extern void lazy_flush_cr0(JitCompilerState &jit);
extern void emit_cr_field_from_nzcv(JitCompilerState &jit, uint32_t crd, uint32_t lt_cond, uint32_t gt_cond);
extern uint32_t *find_forward_code_for_pc(JitCompilerState &jit, uint32_t target_pc);
extern void jit_report_misses(void);
extern bool pjit_vector_pin_bailout(uint32_t pc, uint32_t op);
extern void pjit_vector_pin_audit(uint32_t pc, uint32_t op);
extern void pjit_unavail_gate_block_reset(void);
extern void pjit_unavail_gate_emit_check(JitCompilerState &jit, uint32_t op, uint32_t cur_pc);
extern bool jit_sysreg_native_allowed(void);
extern bool jit_sysreg_srr_observed(void);
extern bool jit_sysreg_sprg_native(void);
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern bool jit_xlate_multi_lanes_refused(bool is_store);

#endif
extern bool jit_signed_update_direct();
extern bool compile_one(JitCompilerState &jit, uint32_t op, uint32_t pc, bool *all_paths_exit, bool segmented = false);
#if defined(NS_MMIO_BACKPATCH)
extern bool mmio_site_direct_enabled(void);

#endif
#if defined(NS_MMIO_BACKPATCH)
extern bool mmio_site_census_enabled(void);

#endif
#if defined(NS_MMIO_BACKPATCH)
extern bool mmio_site_binary_search_enabled(void);

#endif
#if defined(NS_MMIO_BACKPATCH)
extern bool mmio_site_id_enabled(void);

#endif
#if defined(NS_MMIO_BACKPATCH)
extern void mmio_site_census_atexit(void);

#endif
#if defined(NS_MMIO_BACKPATCH)
extern void mmio_site_direct_atexit(void);

#endif
#if defined(NS_MMIO_BACKPATCH)
extern void mmio_site_registry_drop(const char *reason);

#endif
#if defined(NS_MMIO_BACKPATCH)
extern void emit_mmio_thunk(JitCompilerState &jit);

#endif
#if defined(NS_MMIO_BACKPATCH)
extern bool mmio_patch_reach_enabled(void);

#endif
#if defined(NS_MMIO_BACKPATCH)
extern bool mmio_patch_raw_load_enabled(void);

#endif
#if defined(NS_MMIO_BACKPATCH)
extern void mmio_thunk_ensure_near(JitCompilerState &jit, size_t reserve);

#endif
#if defined(NS_MMIO_BACKPATCH)
extern uint64_t mmio_selftest_read(void *, uint32_t addr, unsigned bytes);

#endif
#if defined(NS_MMIO_BACKPATCH)
extern void mmio_selftest_write(void *, uint32_t addr, unsigned bytes, uint64_t value);

#endif
#if defined(NS_MMIO_BACKPATCH)
extern void mmio_thunk_selftest_access_pc_lane(JitCompilerState &jit, bool require_direct);

#endif
#if defined(NS_MMIO_BACKPATCH)
extern void mmio_thunk_selftest(void);

#endif
#if defined(NS_MMIO_BACKPATCH)
extern void mmio_thunk_selftest_session(void);

#endif
extern uint64_t jit_cache_generation_load(void);
extern void jit_retry_sc_phase_json(const jit_phase_snapshot &snap,int state,char *buf,size_t size);
extern void jit_retry_tail_phase_json(const jit_phase_snapshot &snap,int state,char *buf,size_t size);
extern bool jit_thrash_note_flush(uint64_t now_ns);
extern void jit_cache_full_reset(jit_cache_reset_reason reason);
extern void jit_retry_sc_note(uint64_t &counter);
extern bool jit_retry_sc_revive(uint32_t pc, const uint8_t *ram, size_t size,
                                ppc_jit_block *out);
extern void jit_retry_tail_note(uint64_t (&counter)[4],int i);
extern bool jit_retry_tail_revive(uint32_t pc,const uint8_t *ram,size_t size,ppc_jit_block *out);
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern "C" void ppc_jit_aarch64_xlate_prepare(uint32_t pc, uint32_t key, const uint8_t *host_page);

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern "C" ns_xl_entry_fn ppc_jit_aarch64_xlate_lookup(uint32_t pc, uint32_t key, const uint8_t *host_page);

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern "C" void ppc_jit_aarch64_xlate_done(uint32_t pc, uint32_t key);

#endif
extern __attribute__((noinline))
void jit_report_cum_blockers(void);
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern int try_emit_seq_span_coalesce(JitCompilerState &jit, 
	uint32_t op0, uint32_t cur_pc, int cur_i, int max_insns, int max_insns_cap, int cur_n_compiled,
	const uint8_t *ram, size_t ramsize, SeqSpanItem *out_run);
extern void emit_seq_span_cold_tails(JitCompilerState &jit);
extern uint32_t *seq_cold_first_hot_start(void);
static inline uint32_t *xl_or_seq_first_hot_start(void)
{
	uint32_t *a = (s_xl_cold_count > 0) ? s_xl_cold[0].hot_start : NULL;
	uint32_t *b = seq_cold_first_hot_start();
	if (a && b) return (a < b) ? a : b;
	return a ? a : b;
}
extern int try_emit_fuse_imm32(JitCompilerState &jit,
	uint32_t op0, uint32_t cur_pc, int cur_i, int max_insns, int max_insns_cap,
	const uint8_t *ram, size_t ramsize, bool allow_cross_page);
extern bool jit_self_loop_sink_cr_enabled(void);

#endif

#endif
extern bool jit_rev_cancel_enabled(void);
extern bool rev_cancel_skip_env_armed(void);
extern bool rev_cancel_is_gpr_dead_after(uint32_t gpr,
                                         int stw_i, uint32_t stw_pc,
                                         int max_insns, int max_insns_cap, int cur_n_compiled_at_op0,
                                         const uint8_t *ram, size_t ramsize,
                                         uint32_t xl_fetch_page,
                                         const SelfLoopPlan &sl_plan,
                                         int max_scan_steps,
                                         uint32_t *out_kill_pc = nullptr);
extern bool rev_cancel_match_pair(uint32_t op0, uint32_t cur_pc,
                                  int cur_i, int max_insns, int max_insns_cap, int cur_n_compiled,
                                  const uint8_t *ram, size_t ramsize,
                                  uint32_t xl_fetch_page,
                                  const SelfLoopPlan &sl_plan,
                                  int max_scan_steps,
                                  uint32_t *out_op1,
                                  uint32_t *out_kill_pc = nullptr);
extern bool jit_self_loop_segmented_enabled();
extern bool jit_self_loop_prescan(
	uint32_t pc, int compile_insn_limit, const uint8_t *ram, size_t ramsize,
	bool in_dr_emulator, bool in_arena_emulator, int s_max_insns,
	SelfLoopPlan &plan);
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern void ns_xl_prof_maybe_start(void);

#endif
#if (defined(SHEEPSHAVER) && !defined(PPC_JIT_STANDALONE_HARNESS))
extern void ns_shadow_ijit_scalar_summary(void);

#endif
#if (defined(SHEEPSHAVER) && !defined(PPC_JIT_STANDALONE_HARNESS))
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
extern bool wp3_canonical_direct_fixture(JitCompilerState &jit, uint8_t *ram, powerpc_registers *regs);

#endif

#endif

/* ---- Shared inline and scope helpers (source order) ---- */
static inline void jit_cache_skip_stub_island(size_t need)
{
	if (!s_stub_island_start || !s_stub_island_end || !jit_cache_wp)
		return;
	if (s_stub_island_end > jit_cache_end)
		return;
	const uintptr_t wp = (uintptr_t)jit_cache_wp;
	const uintptr_t is0 = (uintptr_t)s_stub_island_start;
	const uintptr_t is1 = (uintptr_t)s_stub_island_end;
	if (wp < is1 && (wp >= is0 || (is0 - wp) <= need))
		jit_cache_wp = s_stub_island_end;
}
template <typename T>
static inline const T *gs_find(const T *rows, unsigned first, unsigned past, uint32_t at)
{
	const unsigned begin = first;
	while (first < past) {
		const unsigned middle = first + (past - first) / 2;
		if (rows[middle].lo <= at) first = middle + 1;
		else past = middle;
	}
	return first > begin && at < rows[first - 1].hi ? &rows[first - 1] : nullptr;
}
static inline bool jit_compile_chaining_allowed(void)
{
	return !jit_retry_tail_chain_forbidden() && (!s_jit_compile_policy || s_jit_compile_policy->allow_chaining);
}
static inline bool jit_compile_publication_allowed(void)
{
	return !s_jit_compile_policy || s_jit_compile_policy->allow_publication;
}
extern bool jit_chain_runtime_disabled(void);
static inline bool jit_vm_activation_boundary(uint32_t pc)
{
	/* Admitted v02.27 selector-0 FE06/NanoKernel bridge only. These exact
	 * identities make the existing block-entry observer a true pre-exec word
	 * boundary; a range would perturb unrelated NK scheduling and manufacture
	 * coverage. The saved-r10 arena callback remains on the uncached interpreter
	 * seam, so 6806da60 deliberately is not a legacy-JIT split target. */
	static const uint32_t sites[] = {
		0x00f18640u, 0x00f18c28u, 0x00f18c2cu, 0x00f187bcu,
		0x00f187c0u, 0x00f187c8u, 0x00f18800u,
		0x00f18a74u, 0x00f18a78u, 0x00f18c30u
	};
	if (!jit_vm_activation_boundaries_armed)
		return false;
	for (unsigned i = 0; i < sizeof(sites) / sizeof(sites[0]); ++i)
		if (pc == sites[i])
			return true;
	return false;
}
static inline bool jit_chain_break_target(uint32_t pc)
{
	return (jit_chain_break_armed && pc == jit_chain_break_pc) ||
	       jit_vm_activation_boundary(pc);
}
static inline struct jit_chain_watch *jit_chain_watch_find(uint32_t pc) {
	if (__builtin_expect(chain_watch_n < 0, 0))
		jit_chain_watch_init();
	if (__builtin_expect(chain_watch_n == 0, 1))
		return NULL;
	for (int i = 0; i < chain_watch_n; i++)
		if (chain_watch[i].pc == pc)
			return &chain_watch[i];
	return NULL;
}
static inline uint32_t jit_bc_front_index(uint32_t pc)
{
	/* Fold page/high address bits so fragments with the same low 18 PC bits do
	 * not reproduce the collision pattern measured in the main block hash. */
	return ((pc >> JIT_BC_FRONT_SHIFT_LO) ^ (pc >> JIT_BC_FRONT_SHIFT_HI)) & (JIT_BC_FRONT_SLOTS - 1);
}
static inline void jit_bc_front_remember(struct jit_bc_entry *entry)
{
	if (!jit_bc_front_enabled || !entry)
		return;
	if ((entry->pc >= 0x50000000u && entry->pc < 0x50400000u) ||
	    (entry->pc >= 0x68000000u && entry->pc < 0x68100000u))
		return;
	const uint32_t fidx = jit_bc_front_index(entry->pc);
	jit_bc_front[fidx] = entry;
	jit_bc_front_flat_entry &fe = s_jit_bc_front_flat_block.slot[fidx];
	if (entry->code &&
	    (entry->complete || __builtin_expect(jit_ilk_ram_flat_mut_admit_incomplete(entry->xl_key), 0))) {
		fe.pc = entry->pc;
		fe.xl_key = entry->xl_key;
		fe.chain_code = entry->chain_code;
	} else {
		fe.pc = 0u;
		fe.xl_key = 0u;
		fe.chain_code = NULL;
	}
}
static inline bool jit_boot_owned_contains(uint32_t pc)
{
	for (int i = 0; i < jit_boot_owned_range_count; ++i) {
		const uint64_t end = (uint64_t)jit_boot_owned_ranges[i].base +
		                     jit_boot_owned_ranges[i].size;
		if (pc >= jit_boot_owned_ranges[i].base && (uint64_t)pc < end)
			return true;
	}
	return false;
}
static inline uint32_t jit_ram_guest_base(const uint8_t *ram)
{
#if DIRECT_ADDRESSING && defined(NATMEM_OFFSET)
	/* `ram` is a host pointer in DIRECT mode. Subtract the configured host
	 * bias instead of truncating it: truncation only worked accidentally when
	 * NATMEM_OFFSET was a multiple of 4 GiB. */
	return (uint32_t)((uintptr_t)ram - (uintptr_t)NATMEM_OFFSET);
#else
	return (uint32_t)(uintptr_t)ram;
#endif
}
static inline bool jit_pk_arena_jit(void)
{
#if !defined(PPC_JIT_STANDALONE_HARNESS)
	if (__builtin_expect(s_pk_arena_jit < 0, 0)) {
		const char *e = getenv("NS_PK_ARENA_JIT");
		s_pk_arena_jit = (MachineProfileIsNewClassic() && !(e && strcmp(e, "0") == 0)) ? 1 : 0;
		if (MachineProfileIsNewClassic())
			fprintf(stderr, "[PK-ARENA-JIT] %s: arena [68000000,68100000) %s (NS_PK_ARENA_JIT=0 opts out)\n",
			        s_pk_arena_jit ? "ON" : "OFF", s_pk_arena_jit ? "JIT-admitted on the ordinary base" : "interpreted");
	}
	return s_pk_arena_jit != 0;
#else
	return false;
#endif
}
static inline const uint8_t *jit_fetch_ptr(uint32_t guest_pc, const uint8_t *ram, size_t ramsize)
{
#if !defined(PPC_JIT_STANDALONE_HARNESS)
	if (__builtin_expect(s_xl_fetch_page != 0xffffffffu, 0))
		return (guest_pc & 0xfffff000u) == s_xl_fetch_page
			? s_xl_fetch_host + (guest_pc & 0xfffu) : NULL;
#endif
	const uint32_t ram_base = jit_ram_guest_base(ram);
	/* The Trampoline mutates and dispatches these boot-owned ranges under its
	 * interpreter/decode-cache contract.  RAMBase==0 must not accidentally
	 * promote them into the ordinary mutable-RAM JIT realm. */
	if (jit_boot_owned_contains(guest_pc))
		return NULL;
#if defined(NATMEM_OFFSET) && !defined(PPC_JIT_STANDALONE_HARNESS)
	/* #1621 S1a: the dispatcher never hands this translator an IR=0 low PC
	 * (ppc-cpu.cpp ns_s1_fetch_phys_low), so a low PC here is IR=1 code and is
	 * fetched through the alias, where its bytes live. */
	if (__builtin_expect(ns_s1_jit_mode != 0, 0) && guest_pc < s1::LOW_END && ns_m18_natmem_emu_base)
		return (const uint8_t *)(uintptr_t)(ns_m18_natmem_emu_base + guest_pc);
#endif
	if (guest_pc >= ram_base && guest_pc < ram_base + ramsize)
		return ram + (guest_pc - ram_base);
	if (jit_rom_size != 0 && guest_pc >= jit_rom_base &&
	    guest_pc < jit_rom_base + jit_rom_size)
		return jit_rom_host + (guest_pc - jit_rom_base);
	/* B2 step 4: the arena 68LC040 emulator code window. host = NATMEM_OFFSET|pc is
	 * the step-1 R|X executable alias (the NK writes the relocated emulator there).
	 * JIT-compiling it (vs interpreting) is what makes step-1's alias used AND lets
	 * the W2 per-block RMEMBASE swap apply, so the emulator's 68k low-mem resolves to
	 * NATMEM_EMU. Gated HEAVY (ns_m18_natmem_emu_base != 0). */
#ifdef NATMEM_OFFSET
	if ((ns_m18_natmem_emu_base || jit_pk_arena_jit()) &&   /* #2851 PK-13: newclassic too */
	    guest_pc >= 0x68000000u && guest_pc < 0x68100000u)
		return (const uint8_t *)(uintptr_t)((uint64_t)NATMEM_OFFSET + guest_pc);
#endif
	return NULL;
}
static inline bool jit_pc_in_dr_emulator(uint32_t pc)
{
	return jit_rom_size > 0x460000 &&
	       pc >= jit_rom_base + 0x460000 &&
	       pc <  jit_rom_base + 0x500000;
}
static inline bool jit_pc_in_arena_emulator(uint32_t pc)
{
	return (ns_m18_natmem_emu_base != 0 || jit_pk_arena_jit()) &&   /* #2851 PK-13 */
	       pc >= 0x68000000u && pc < 0x68100000u;
}
static inline bool jit_arena_pin_gprs_enabled(void)
{
	if (__builtin_expect(s_arena_pin_gprs_enabled < 0, 0)) {
		const char *e = getenv("NS_JIT_ARENA_PIN_GPRS");
		s_arena_pin_gprs_enabled = (e && *e) ? (strcmp(e, "0") != 0) : JIT_ARENA_PIN_GPRS_DEFAULT;
		fprintf(stderr, "[JIT-ARENA-PIN] armed=%d (NS_JIT_ARENA_PIN_GPRS, #3493 Step 2; %s)\n",
		        s_arena_pin_gprs_enabled, (e && *e) ? "env" : "default");
	}
	return s_arena_pin_gprs_enabled == 1;
}
static inline bool jit_lr_forward_enabled(void)
{
	if (__builtin_expect(s_lr_forward_enabled < 0, 0)) {
		const char *e = getenv("NS_JIT_LR_FORWARD");
		s_lr_forward_enabled = (e && *e) ? (strcmp(e, "0") != 0) : JIT_LR_FORWARD_DEFAULT;
		fprintf(stderr, "[JIT-LR-FWD] armed=%d (NS_JIT_LR_FORWARD, #36; %s)\n",
		        s_lr_forward_enabled, (e && *e) ? "env" : "default");
	}
	return s_lr_forward_enabled == 1;
}
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
static inline bool jit_arena_xl_hoist_enabled(void)
{
	if (__builtin_expect(s_arena_xl_hoist_enabled < 0, 0)) {
		const char *e = getenv("NS_JIT_ARENA_XLATE_HOIST");
		s_arena_xl_hoist_enabled = (e && *e) ? (strcmp(e, "0") != 0) : JIT_ARENA_XL_HOIST_DEFAULT;
		fprintf(stderr, "[JIT-ARENA-XL-HOIST] armed=%d (NS_JIT_ARENA_XLATE_HOIST, #36; %s)\n",
		        s_arena_xl_hoist_enabled, (e && *e) ? "env" : "default");
	}
	return s_arena_xl_hoist_enabled == 1;
}

#endif
static inline bool jit_arena_dispatch_opt_enabled(void)
{
	if (__builtin_expect(s_arena_disp_opt_enabled < 0, 0)) {
		const char *e = getenv("NS_JIT_ARENA_DISPATCH_OPT");
		s_arena_disp_opt_enabled = (e && *e) ? (strcmp(e, "0") != 0) : JIT_ARENA_DISPATCH_OPT_DEFAULT;
		fprintf(stderr, "[JIT-ARENA-DISP-OPT] armed=%d (NS_JIT_ARENA_DISPATCH_OPT, #36 Wave 3; %s)\n",
		        s_arena_disp_opt_enabled, (e && *e) ? "env" : "default");
	}
	return s_arena_disp_opt_enabled == 1;
}
static inline bool jit_arena_bcctr_ft_enabled(void)
{
	if (__builtin_expect(s_arena_bcctr_ft_enabled < 0, 0)) {
		const char *e = getenv("NS_JIT_ARENA_BCCTR_FT");
		s_arena_bcctr_ft_enabled = (e && *e) ? (strcmp(e, "0") != 0) : JIT_ARENA_BCCTR_FT_DEFAULT;
		fprintf(stderr, "[JIT-ARENA-BCCTR-FT] armed=%d (NS_JIT_ARENA_BCCTR_FT, #36 Wave 3; %s)\n",
		        s_arena_bcctr_ft_enabled, (e && *e) ? "env" : "default");
	}
	return s_arena_bcctr_ft_enabled == 1;
}
static inline bool jit_arena_live_nzcv_enabled(void)
{
	if (__builtin_expect(s_jit_arena_live_nzcv < 0, 0)) {
		const char *e = getenv("NS_JIT_ARENA_LIVE_NZCV");
		s_jit_arena_live_nzcv = (e && strcmp(e, "0") == 0) ? 0 : 1;
	}
	return s_jit_arena_live_nzcv == 1;
}
static inline bool jit_chain_arena_mismatch(uint32_t owner_pc, uint32_t target_pc)
{
	if (__builtin_expect(s_arena_pin_mutant == ARENA_PIN_MUT_ALLOW_CROSS_ARENA_CHAIN, 0))
		return false;
	const bool owner_arena = jit_pc_in_arena_emulator(owner_pc);
	const bool target_arena = jit_pc_in_arena_emulator(target_pc);
	if (owner_arena != target_arena)
		return true;
	/* When both PCs are in the arena and GPR pinning is armed, a phase_auto_site
	 * disables pinning (s_arena_pin_active=false, clobbers W21, omits preload) and
	 * must never directly chain with a pinned arena block in either direction. */
	if (owner_arena && jit_arena_pin_gprs_enabled() &&
	    (jit_pc_is_phase_auto_site(owner_pc) != jit_pc_is_phase_auto_site(target_pc)))
		return true;
	return false;
}
static inline bool jit_pc_wp4_arena_poll_site(uint32_t pc)
{
#if !defined(PPC_JIT_STANDALONE_HARNESS) && defined(SHEEPSHAVER)
	return wp4_arena_poll::site_index(pc) >= 0 &&
	       wp4_arena_poll::mode() == wp4_arena_poll::poll &&
	       jit_pc_in_arena_emulator(pc);
#else
	(void)pc;
	return false;
#endif
}
static inline bool jit_pc_skips_entry_poll(uint32_t pc)
{
	return (jit_pc_in_dr_emulator(pc) || jit_pc_in_arena_emulator(pc)) &&
	       !jit_pc_wp4_arena_poll_site(pc);
}
static inline void jit_chain_watch_patched(uint32_t target_pc) {
	struct jit_chain_watch *w = jit_chain_watch_find(target_pc);
	if (w) { w->patched++; w->live++; }
}
static inline bool jit_b_imm26_reachable(const void *patch_loc, const void *target,
                                         ptrdiff_t *out_off = NULL) {
	const ptrdiff_t off = (ptrdiff_t)((uintptr_t)target - (uintptr_t)patch_loc);
	if ((off & 3) != 0 || off < -(1LL << 27) || off >= (1LL << 27))
		return false;
	if (out_off) *out_off = off;
	return true;
}
static inline uint32_t jit_encode_b_imm26(ptrdiff_t byte_off) {
	return 0x14000000u | ((uint32_t)(byte_off >> 2) & 0x03FFFFFFu);
}
static inline uint32_t jit_encode_bl_imm26(ptrdiff_t byte_off) {
	return 0x94000000u | ((uint32_t)(byte_off >> 2) & 0x03FFFFFFu);
}
static inline bool jit_altivec_fp_fast_enabled(void) {
	if (__builtin_expect(s_jit_altivec_fp_fast < 0, 0)) {
		const bool has_ov = (s_jit_ov_altivec_fp_fast >= 0);
		const char *e = has_ov ? nullptr : getenv("NS_JIT_ALTIVEC_FP_FAST");
		const bool from_env = has_ov || (e && *e);
		s_jit_altivec_fp_fast = has_ov ? s_jit_ov_altivec_fp_fast
		                               : ((!from_env || strcmp(e, "0") != 0) ? 1 : 0);
		fprintf(stderr, "[JIT-VFP-FAST] enabled=%d (NS_JIT_ALTIVEC_FP_FAST; %s)\n",
		        s_jit_altivec_fp_fast, from_env ? "env" : "default");
	}
	return s_jit_altivec_fp_fast != 0;
}
static inline bool jit_altivec_fp_spec_enabled(void) {
	if (__builtin_expect(s_jit_altivec_fp_spec < 0, 0)) {
		const bool has_ov = (s_jit_ov_altivec_fp_spec >= 0);
		const char *e = has_ov ? nullptr : getenv("NS_JIT_ALTIVEC_FP_SPEC");
		const bool from_env = has_ov || (e && *e);
		s_jit_altivec_fp_spec = has_ov ? s_jit_ov_altivec_fp_spec
		                               : ((!from_env || strcmp(e, "0") != 0) ? 1 : 0);
		fprintf(stderr, "[JIT-VFP-SPEC] enabled=%d (NS_JIT_ALTIVEC_FP_SPEC; %s)\n",
		        s_jit_altivec_fp_spec, from_env ? "env" : "default");
	}
	return s_jit_altivec_fp_spec != 0;
}
static inline bool jit_altivec_sat_qc_enabled(void) {
	if (__builtin_expect(s_jit_altivec_sat_qc < 0, 0)) {
		const bool has_ov = (s_jit_ov_altivec_sat_qc >= 0);
		const char *e = has_ov ? nullptr : getenv("NS_JIT_ALTIVEC_SAT_QC");
		const bool from_env = has_ov || (e && *e);
		s_jit_altivec_sat_qc = has_ov ? s_jit_ov_altivec_sat_qc
		                              : ((!from_env || strcmp(e, "0") != 0) ? 1 : 0);
		fprintf(stderr, "[JIT-VSAT-QC] enabled=%d (NS_JIT_ALTIVEC_SAT_QC; %s)\n",
		        s_jit_altivec_sat_qc, from_env ? "env" : "default");
	}
	return s_jit_altivec_sat_qc != 0;
}
static inline bool jit_altivec_shift_128_enabled(void) {
	if (__builtin_expect(s_jit_altivec_shift_128 < 0, 0)) {
		const char *e = getenv("NS_JIT_ALTIVEC_SHIFT_128");
		const bool from_env = (e && *e);
		s_jit_altivec_shift_128 = (!from_env || strcmp(e, "0") != 0) ? 1 : 0;
		fprintf(stderr, "[JIT-VSHIFT128] enabled=%d (NS_JIT_ALTIVEC_SHIFT_128; %s)\n",
		        s_jit_altivec_shift_128, from_env ? "env" : "default");
	}
	return s_jit_altivec_shift_128 != 0;
}
static inline void emit_vscr_sat_qc_arm(JitCompilerState &jit) {
	if (s_vscr_sat_qc_armed)
		return;
	emit32(jit, 0xD53B4430u); /* MRS x16, FPSR */
	emit32(jit, 0x12047A10u); /* AND w16, w16, #0xf7ffffff (clear QC bit 27) */
	emit32(jit, 0xD51B4430u); /* MSR FPSR, x16 */
	s_vscr_sat_qc_armed = true;
}
static inline void emit_vscr_sat_qc_flush_always(JitCompilerState &jit) {
	emit32(jit, 0xD53B4430u); /* MRS x16, FPSR */
	uint32_t *skip = jit.emit.code_ptr;
	emit32(jit, 0x36D80010u); /* TBZ w16, #27, skip (preserves NZCV) */
	a64_ldr_w_imm(jit.emit, 17, RSTATE, PPCR_VSCR);
	emit32(jit, 0x32000231u); /* ORR w17, w17, #1 (sticky VSCR[SAT] = bit 0) */
	a64_str_w_imm(jit.emit, 17, RSTATE, PPCR_VSCR);
	*skip = 0x36D80010u | ((uint32_t)(jit.emit.code_ptr - skip) << 5);
}
static inline void emit_vscr_sat_qc_flush(JitCompilerState &jit) {
	if (s_vscr_sat_qc_armed)
		emit_vscr_sat_qc_flush_always(jit);
}
static inline bool jit_fp_vr_unified_enabled(void) {
	if (__builtin_expect(s_jit_fp_vr_unified < 0, 0)) {
		const bool has_ov = (s_jit_ov_fp_vr_unified >= 0);
		const char *e = has_ov ? nullptr : getenv("NS_JIT_FP_VR_UNIFIED");
		const bool from_env = has_ov || (e && *e);
		s_jit_fp_vr_unified = has_ov ? s_jit_ov_fp_vr_unified
		                             : ((!from_env || strcmp(e, "0") != 0) ? 1 : 0);
		const bool req24 = (s_jit_ov_fp_vr_24reg >= 0)
			? (s_jit_ov_fp_vr_24reg != 0)
			: !(getenv("NS_JIT_FP_VR_24REG") && *getenv("NS_JIT_FP_VR_24REG") &&
			    strcmp(getenv("NS_JIT_FP_VR_24REG"), "0") == 0);
		fprintf(stderr, "[JIT-FP-VR-RA] unified=%d pool=%s (NS_JIT_FP_VR_UNIFIED; %s)\n",
		        s_jit_fp_vr_unified,
		        s_jit_fp_vr_unified ? (req24 ? "v8..v31(24)" : "v16..v31(16)") : "fp:v16..v23(8),vr:v24..v31(8)",
		        from_env ? "env" : "default");
	}
	return s_jit_fp_vr_unified != 0;
}
static inline bool jit_fp_vr_24reg_enabled(void) {
	if (__builtin_expect(s_jit_fp_vr_24reg < 0, 0)) {
		const bool has_ov = (s_jit_ov_fp_vr_24reg >= 0);
		const char *e = has_ov ? nullptr : getenv("NS_JIT_FP_VR_24REG");
		const bool from_env = has_ov || (e && *e);
		const int req = has_ov ? (s_jit_ov_fp_vr_24reg != 0 ? 1 : 0)
		                       : ((!from_env || strcmp(e, "0") != 0) ? 1 : 0);
		const bool unified = jit_fp_vr_unified_enabled();
		s_jit_fp_vr_24reg = (req && unified) ? 1 : 0;
		fprintf(stderr, "[JIT-FP-VR-24REG] enabled=%d pool=%s (NS_JIT_FP_VR_24REG, #36; %s)\n",
		        s_jit_fp_vr_24reg,
		        s_jit_fp_vr_24reg ? "v8..v31(24)" : (unified ? "v16..v31(16)" : "fp:v16..v23(8),vr:v24..v31(8)"),
		        from_env ? "env" : "default");
	}
	return s_jit_fp_vr_24reg != 0;
}
static inline void ra_fp_pool_range(int &lo, int &hi) {
	if (!jit_fp_vr_unified_enabled()) {
		lo = RA_FP_FIRST_REG - RA_VEC_FIRST_REG;
		hi = lo + RA_FP_NUM_REGS;
	} else {
		lo = jit_fp_vr_24reg_enabled() ? 0 : (RA_FP_FIRST_REG - RA_VEC_FIRST_REG);
		hi = RA_VEC_NUM_REGS;
	}
}
static inline bool jit_vr_ra_enabled(void) {
	if (__builtin_expect(s_jit_vr_ra < 0, 0)) {
		const bool has_ov = (s_jit_ov_vr_ra >= 0);
		const char *e = has_ov ? nullptr : getenv("NS_JIT_VR_RA");
		const bool from_env = has_ov || (e && *e);
		s_jit_vr_ra = has_ov ? s_jit_ov_vr_ra
		                     : ((!from_env || strcmp(e, "0") != 0) ? 1 : 0);
		const bool unified = jit_fp_vr_unified_enabled();
		const bool reg24 = jit_fp_vr_24reg_enabled();
		fprintf(stderr, "[JIT-VR-RA] enabled=%d regs=%s unified=%d (NS_JIT_VR_RA; %s)\n",
		        s_jit_vr_ra, unified ? (reg24 ? "v8..v31" : "v16..v31") : "v24..v31", unified ? 1 : 0,
		        from_env ? "env" : "default");
	}
	return s_jit_vr_ra != 0;
}
static inline uint32_t ra_vec_pin_bit(int host) {
	return (host >= RA_VEC_FIRST_REG && host < RA_VEC_FIRST_REG + RA_VEC_NUM_REGS)
		? (1u << (host - RA_VEC_FIRST_REG)) : 0u;
}
static inline uint32_t PPC_OPC(uint32_t op)  { return op >> 26; }
static inline uint32_t PPC_RD(uint32_t op)   { return (op >> 21) & 0x1F; }
static inline uint32_t PPC_RS(uint32_t op)   { return (op >> 21) & 0x1F; }
static inline uint32_t PPC_RA(uint32_t op)   { return (op >> 16) & 0x1F; }
static inline uint32_t PPC_RB(uint32_t op)   { return (op >> 11) & 0x1F; }
static inline int16_t  PPC_SIMM(uint32_t op) { return (int16_t)(op & 0xFFFF); }
static inline uint16_t PPC_UIMM(uint32_t op) { return (uint16_t)(op & 0xFFFF); }
static inline uint32_t PPC_XO(uint32_t op)   { return (op >> 1) & 0x3FF; }
static inline void jit_mmio_site_pc_note(const uint32_t *host_site) {
	if (jit_mmio_source_active) {
		if (jit_mmio_site_pc_staged)
			jit_mmio_site_pc_map.record_staged((uintptr_t)host_site, jit_mmio_source_pc);
		else
			jit_mmio_site_pc_map.record((uintptr_t)host_site, jit_mmio_source_pc);
	}
}
static inline void ra_mark_dirty(int host)
{
	if (host >= RA_FIRST_REG && host < RA_FIRST_REG + RA_NUM_REGS)
		ra_dirty[host - RA_FIRST_REG] = true;
}
static inline bool ra_ppc_is_pinned(int ppc)
{
	return (s_arena_pin_active && (ppc == 24 || ppc == 27 || ppc == 29 || ppc == 3 || ppc == 4));
}
static inline const struct jit_bc_entry *ns_xl_chain_key_probe(uint32_t pc) { return jit_bc_lookup(pc); }
static inline void jit_fpr_f32_mark(uint32_t frd)
{
	s_fpr_is_exact_f32_mask |= (1u << (frd & 31u));
}
static inline void jit_fpr_f32_clear(uint32_t frd)
{
	s_fpr_is_exact_f32_mask &= ~(1u << (frd & 31u));
}
#if (!defined(PPC_ENABLE_FPU_EXCEPTIONS) || !PPC_ENABLE_FPU_EXCEPTIONS)
static inline size_t fp_ni_cold_pending_bytes(void)
{
	return s_fp_ni_cold.active ? 160u : 0u;
}

#endif
#if (!defined(PPC_ENABLE_FPU_EXCEPTIONS) || !PPC_ENABLE_FPU_EXCEPTIONS)
static inline size_t fp_cold_pending_bytes(void)
{
	return (size_t)s_fp_cold_count * FP_COLD_ENTRY_MAX_BYTES;
}

#endif
static inline bool jit_native_fpscr_ops_enabled(void)
{
	if (__builtin_expect(s_jit_native_fpscr_ops < 0, 0)) {
		const bool has_ov = (s_jit_ov_native_fpscr_ops >= 0);
		const char *e = has_ov ? nullptr : getenv("NS_JIT_NATIVE_FPSCR_OPS");
		const bool from_env = has_ov || (e && *e);
		s_jit_native_fpscr_ops = has_ov ? s_jit_ov_native_fpscr_ops
		                                : ((!from_env || strcmp(e, "0") != 0) ? 1 : 0);
		fprintf(stderr, "[JIT-FPSCR-OPS] enabled=%d (NS_JIT_NATIVE_FPSCR_OPS; %s)\n",
		        s_jit_native_fpscr_ops, from_env ? "env" : "default");
	}
	return s_jit_native_fpscr_ops != 0;
}
static inline size_t fpscr_ni_cold_pending_bytes(void)
{
	return s_fpscr_ni_cold_est_bytes;
}
static inline bool ns_shadow_jit_probe_enabled(void)
{
	if (__builtin_expect(s_shadow_jit_probe < 0, false)) {
		const char *e = getenv("NS_M18_SHADOW_JIT_PROBE");
		s_shadow_jit_probe = (e && *e && *e != '0') ? 1 : 0;
		if (s_shadow_jit_probe) atexit(ns_m18_shadow_jit_probe_summary);
	}
	return s_shadow_jit_probe == 1;
}
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
static inline bool ns_xl_cold_flush_enabled(void)
{
	if (__builtin_expect(s_xl_cold_flush < 0, 0)) {
		const char *e = getenv("NS_JIT_XLATE_COLD_FLUSH");
		s_xl_cold_flush = (e && *e) ? (strcmp(e, "0") != 0) : NS_JIT_XLATE_COLD_FLUSH_DEFAULT;
		fprintf(stderr, "[XL-COLD-FLUSH] armed=%d (NS_JIT_XLATE_COLD_FLUSH, #36; %s)\n",
		        s_xl_cold_flush, (e && *e) ? "env" : "default");
	}
	return s_xl_cold_flush == 1;
}

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
static inline bool ns_xl_op_supports_cold_flush(uint32_t op)
{
	const uint32_t opc = op >> 26;
	switch (opc) {
	case 32: case 33: case 34: case 35:
	case 36: case 37: case 38: case 39:
	case 40: case 41: case 42: case 43:
	case 44: case 45:
	case 48: case 49: case 50: case 51:
	case 52: case 53: case 54: case 55:
		return true;
	case 31: {
		const uint32_t xo = (op >> 1) & 0x3ffu;
		switch (xo) {
		case 7:   case 20:  case 23:  case 39:  case 55:  case 71:  case 87:
		case 103: case 119: case 135: case 150: case 151: case 167: case 183:
		case 199: case 215: case 231: case 247: case 279: case 311: case 343:
		case 359: case 375: case 407: case 439: case 487: case 534: case 535:
		case 567: case 599: case 631: case 662: case 663: case 695: case 727:
		case 759: case 790: case 918: case 1014:
			return true;
		default:
			return false;
		}
	}
	default:
		return false;
	}
}

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
static inline uint32_t xl_count_dirty_nonpinned_regs(bool skip_arena_pins)
{
	uint32_t n = 0;
	const int first = skip_arena_pins ? ARENA_PIN_COUNT : 0;
	for (int i = first; i < RA_NUM_REGS; ++i)
		if (ra_host_to_ppc[i] >= 0 && ra_dirty[i]) ++n;
	for (int i = 0; i < RA_VEC_NUM_REGS; ++i)
		if (ra_vec_kind[i] != RA_VEC_FREE && ra_vec_host_to_ppc[i] >= 0 && ra_vec_dirty[i]) ++n;
	return n;
}

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
static inline uint32_t ns_xl_insert_key(uint32_t pc)
{
	/* Only a block in the EA page xlate_prepare() admitted (s_xl_fetch_page) carries its key;
	 * anything else published meanwhile stays unkeyed, as xlate_done() would leave it. */
	return (s_xl_compile_key != 0xffffffffu && ns_xl_is_ram_pc(pc) &&
	        s_xl_fetch_page == (pc & 0xfffff000u)) ? s_xl_compile_key : 0xffffffffu;
}

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
static inline bool ns_xl_cross_chain_enabled(void)
{
	if (__builtin_expect(s_xl_cross_enabled < 0, 0)) {
		const char *e = getenv("NS_XLATE_CROSS_PAGE_CHAIN");
		s_xl_cross_enabled = (e && strcmp(e, "0") == 0) ? 0 : 1;
		fprintf(stderr, "[XLATE] cross-page RAM chains armed=%d (NS_XLATE_CROSS_PAGE_CHAIN, #2871 perf3)\n",
		        s_xl_cross_enabled);
	}
	return s_xl_cross_enabled == 1;
}

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
static inline uint8_t ns_xl_cross_guard_kind(uint32_t owner_pc, uint32_t target_pc)
{
	if (!s_xl_jit_emit || s_xl_compile_key == 0xffffffffu || !ns_xl_is_ram_pc(owner_pc) ||
	    !ns_xl_is_ram_pc(target_pc) || (owner_pc & 0xfffff000u) == (target_pc & 0xfffff000u) ||
	    (target_pc & 3u) != 0 || !ns_xl_cross_chain_enabled())
		return 0;
	const uint32_t mode = s_xl_compile_key & 3u;
	if (mode == 1u || mode == 2u)
		return 1;
	if (mode == 0u && !(ns_s1_jit_mode != 0 && target_pc < s1::LOW_END))
		return 2;
	return 0;
}

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
static inline bool ns_xl_cross_target_key_ok(uint8_t kind, uint32_t target_pc, uint32_t key)
{
	if (key == 0xffffffffu)
		return false;
	if (kind == 1)
		return (key & 3u) == 1u || (key & 3u) == 2u;
	if (kind == 2)
		return key == (target_pc & 0xfffff000u) && !(ns_s1_jit_mode != 0 && target_pc < s1::LOW_END);
	return false;
}

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
static inline bool ns_xl_leaf_straddle_enabled(void)
{
	if (__builtin_expect(s_xl_leaf_straddle < 0, 0)) {
		const char *e = getenv("NS_JIT_XLATE_LEAF_STRADDLE");
		s_xl_leaf_straddle = (e && *e) ? (strcmp(e, "0") != 0) : NS_JIT_XLATE_LEAF_STRADDLE_DEFAULT;
		ns_xlate_leaf_straddle_armed = (s_xl_leaf_straddle == 1) ? 1u : 0u;
		fprintf(stderr, "[XL-LEAF-STRADDLE] armed=%d (NS_JIT_XLATE_LEAF_STRADDLE, #36; %s)\n",
		        s_xl_leaf_straddle, (e && *e) ? "env" : "default");
	}
	return s_xl_leaf_straddle == 1;
}

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
static inline bool ns_xl_leaf_fastfill_enabled(void)
{
	if (__builtin_expect(s_xl_leaf_fastfill < 0, 0)) {
		const char *e = getenv("NS_JIT_XLATE_LEAF_FASTFILL");
		s_xl_leaf_fastfill = (e && *e) ? (strcmp(e, "0") != 0) : NS_JIT_XLATE_LEAF_FASTFILL_DEFAULT;
		ns_xlate_leaf_fastfill_armed = (s_xl_leaf_fastfill == 1) ? 1u : 0u;
		fprintf(stderr, "[XL-LEAF-FASTFILL] armed=%d (NS_JIT_XLATE_LEAF_FASTFILL, #36; %s)\n",
		        s_xl_leaf_fastfill, (e && *e) ? "env" : "default");
		(void)ns_xl_leaf_straddle_enabled();
	}
	return s_xl_leaf_fastfill == 1;
}

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
static inline uint32_t xl_tlb_ubfx_insn(bool use_store, uint32_t ea_reg, uint32_t rd)
{
	const uint32_t bits = use_store ? kXlTlbStIndexBits : kXlTlbLdIndexBits;
	return 0x53000000u | (12u << 16) | ((12u + bits - 1u) << 10) | (ea_reg << 5) | rd;
}

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
static inline bool ns_xl_fast_hit_enabled(void)
{
	if (__builtin_expect(s_xl_fast_hit < 0, 0)) {
		const char *e = getenv("NS_JIT_XLATE_FAST_HIT");
		s_xl_fast_hit = (e && *e) ? (strcmp(e, "0") != 0) : NS_XLATE_FAST_HIT_DEFAULT;
		fprintf(stderr, "[XLATE] fast hit armed=%d (NS_JIT_XLATE_FAST_HIT, #3174 WP6; %s)\n",
		        s_xl_fast_hit, (e && *e) ? "env" : "default");
	}
	return s_xl_fast_hit == 1;
}

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
static inline bool ns_dr0_keep_compact_enabled(void)
{
	if (__builtin_expect(s_dr0c < 0, 0)) {
		const char *e = getenv("NS_JIT_DR0_KEEP_COMPACT");
		s_dr0c = (e && *e) ? (strcmp(e, "0") != 0) : NS_JIT_DR0_KEEP_COMPACT_DEFAULT;
		fprintf(stderr, "[DR0-KEEP-COMPACT] armed=%d (NS_JIT_DR0_KEEP_COMPACT, #3174; %s)\n",
		        s_dr0c, (e && *e) ? "env" : "default");
	}
	return s_dr0c == 1;
}

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
static inline bool ns_xl_fast_tight_enabled(void)
{
	if (__builtin_expect(s_xl_fast_tight < 0, 0)) {
		const char *e = getenv("NS_JIT_XLATE_FAST_TIGHT");
		s_xl_fast_tight = (e && *e) ? (strcmp(e, "0") != 0) : NS_JIT_XLATE_FAST_TIGHT_DEFAULT;
		fprintf(stderr, "[XL-FAST-TIGHT] armed=%d (NS_JIT_XLATE_FAST_TIGHT, #15; %s)\n",
		        s_xl_fast_tight, (e && *e) ? "env" : "default");
	}
	return s_xl_fast_tight == 1;
}

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
static inline bool ns_xl_msr_hoist_enabled(void)
{
	if (__builtin_expect(s_xl_msr_hoist < 0, 0)) {
		const char *e = getenv("NS_JIT_MSR_HOIST");
		s_xl_msr_hoist = (e && *e) ? (strcmp(e, "0") != 0) : NS_JIT_MSR_HOIST_DEFAULT;
		fprintf(stderr, "[XL-MSR-HOIST] armed=%d (NS_JIT_MSR_HOIST, #3174; %s)\n",
		        s_xl_msr_hoist, (e && *e) ? "env" : "default");
	}
	return s_xl_msr_hoist == 1;
}

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
static inline bool ns_jit_multi_xlate_fast_enabled(void)
{
	if (__builtin_expect(s_xl_multi_fast < 0, 0)) {
		const char *e = getenv("NS_JIT_MULTI_XLATE_FAST");
		s_xl_multi_fast = (e && *e) ? (strcmp(e, "0") != 0) : NS_JIT_MULTI_XLATE_FAST_DEFAULT;
		fprintf(stderr, "[XL-MULTI-FAST] armed=%d (NS_JIT_MULTI_XLATE_FAST, #3492; %s)\n",
		        s_xl_multi_fast, (e && *e) ? "env" : "default");
	}
	return s_xl_multi_fast == 1;
}

static inline bool jit_xlate_straddle_enabled(void)
{
	if (__builtin_expect(s_xl_straddle < 0, 0)) {
		const char *e = getenv("NS_JIT_XLATE_STRADDLE");
		const bool from_env = (e && *e);
		s_xl_straddle = from_env ? (strcmp(e, "0") != 0 ? 1 : 0) : NS_JIT_XLATE_STRADDLE_DEFAULT;
		fprintf(stderr, "[XL-STRADDLE] armed=%d (NS_JIT_XLATE_STRADDLE; %s)\n",
		        s_xl_straddle, from_env ? "env" : (NS_JIT_XLATE_STRADDLE_DEFAULT ? "default" : "default=off"));
	}
	return s_xl_straddle == 1;
}

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
static inline bool ns_jit_vec_xlate_fast_enabled(void)
{
	if (__builtin_expect(s_xl_vec_fast < 0, 0)) {
		const char *e = getenv("NS_JIT_VEC_XLATE_FAST");
		s_xl_vec_fast = (e && *e) ? (strcmp(e, "0") != 0) : NS_JIT_VEC_XLATE_FAST_DEFAULT;
		fprintf(stderr, "[XL-VEC-FAST] armed=%d (NS_JIT_VEC_XLATE_FAST, #36; %s)\n",
		        s_xl_vec_fast, (e && *e) ? "env" : "default");
	}
	return s_xl_vec_fast == 1;
}

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
static inline bool jit_seq_span_coalesce_enabled(void)
{
	if (__builtin_expect(s_xl_seq_coalesce < 0, 0)) {
		const char *e = getenv("NS_JIT_SEQ_SPAN_COALESCE");
		s_xl_seq_coalesce = (e && *e) ? (strcmp(e, "0") != 0) : NS_JIT_SEQ_SPAN_COALESCE_DEFAULT;
		fprintf(stderr, "[XL-SEQ-COALESCE] armed=%d (NS_JIT_SEQ_SPAN_COALESCE, #3493 Step 3B; %s)\n",
		        s_xl_seq_coalesce, (e && *e) ? "env" : "default");
	}
	return s_xl_seq_coalesce == 1;
}
static inline bool jit_seq_span_ext_enabled(void)
{
	if (__builtin_expect(s_xl_seq_ext < 0, 0)) {
		const char *e = getenv("NS_JIT_SEQ_SPAN_EXT");
		s_xl_seq_ext = (e && *e) ? (strcmp(e, "0") != 0) : NS_JIT_SEQ_SPAN_EXT_DEFAULT;
		fprintf(stderr, "[XL-SEQ-EXT] armed=%d (NS_JIT_SEQ_SPAN_EXT; %s)\n",
		        s_xl_seq_ext, (e && *e) ? "env" : "default");
	}
	return s_xl_seq_ext == 1;
}

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
static inline void emit_xl_pack_msr_to_w12(JitCompilerState &jit)
{
	emit32(jit, 0xB9400000u | ((PPCR_MSR / 4u) << 10) | (RSTATE << 5) | RSHADOW_TMP); /* LDR W11,[RSTATE,#MSR] */
	emit32(jit, 0x321B796Cu);                                                         /* ORR W12,W11,#0xffffffef */
	emit32(jit, 0x330E396Cu);                                                         /* BFXIL W12,W11,#14,#1 */
}

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
static inline bool emit_xl_adrp_table(JitCompilerState &jit, int rd, uintptr_t table)
{
	const int64_t page_delta = (int64_t)(table >> 12) - (int64_t)((uintptr_t)jit.emit.code_ptr >> 12);
	if ((table & 0xfffu) == 0 && page_delta >= -(1ll << 20) && page_delta < (1ll << 20)) {
		const uint32_t imm = (uint32_t)page_delta & 0x1fffffu;
		emit32(jit, 0x90000000u | ((imm & 3u) << 29) | ((imm >> 2) << 5) | (uint32_t)rd); /* ADRP Xrd,table */
		return true;
	}
	return false;
}

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
static inline void emit_xl_hoist_load_regs(JitCompilerState &jit, bool drop_msr_for_mutant = false)
{
	if (s_vscr_hoisted)
		a64_ldr_w_imm(jit.emit, RSHADOW_VSCR, RSTATE, PPCR_VSCR);
	if (s_xl_msr_hoisted && !drop_msr_for_mutant) {
		if (ns_xl_fast_tight_enabled())
			emit_xl_pack_msr_to_w12(jit);
		else
			emit32(jit, 0xB9400000u | ((PPCR_MSR / 4u) << 10) | (RSTATE << 5) | RSHADOW_MSR); /* LDR W12,[RSTATE,#MSR] */
	}
	if (s_xl_tlb_ld_hoisted) {
		const uintptr_t t0 = (uintptr_t)&ns_xlate_jit_tlb.ld[0];
		if (!emit_xl_adrp_table(jit, RSHADOW_TLB_LD, t0))
			emit_load_imm64(jit, RSHADOW_TLB_LD, (uint64_t)t0);
	}
	if (s_xl_tlb_st_hoisted) {
		if (s_xl_tlb_ld_hoisted) {
			emit32(jit, kXlTlbStFromLdAddInsn); /* ADD X14, X13, #0x8000 */
		} else {
			const uintptr_t t1 = (uintptr_t)&ns_xlate_jit_tlb.st[0];
			if (!emit_xl_adrp_table(jit, RSHADOW_TLB_ST, t1))
				emit_load_imm64(jit, RSHADOW_TLB_ST, (uint64_t)t1);
		}
	}
	if (s_arena_disp_opt_active)
		emit_arena_disp_load_regs(jit);
}

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
static inline void emit_xl_msr_hoist_reload_if_active(JitCompilerState &jit)
{
	if (s_xl_msr_hoisted)
		++s_xl_msr_hoist_reloads;
	emit_xl_hoist_load_regs(jit);
}

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
static inline void ppc_op_xlate_mem_rw_weight(uint32_t op, int &loads, int &stores)
{
	const uint32_t opc = op >> 26;
	if (opc == 46) { loads += 2; return; }
	if (opc == 47) { stores += 2; return; }
	if ((opc >= 32 && opc <= 35) || (opc >= 40 && opc <= 43) || (opc >= 48 && opc <= 51)) {
		loads += 1; return;
	}
	if ((opc >= 36 && opc <= 39) || (opc >= 44 && opc <= 45) || (opc >= 52 && opc <= 55)) {
		stores += 1; return;
	}
	if (opc == 31) {
		const uint32_t xo = (op >> 1) & 0x3ffu;
		switch (xo) {
		case 7: case 20: case 23: case 39: case 55: case 71: case 87: case 103:
		case 119: case 279: case 311: case 343: case 359: case 375: case 534: case 535:
		case 567: case 599: case 631: case 790:
			loads += 1; return;
		case 135: case 150: case 151: case 167: case 183: case 199: case 215:
		case 231: case 247: case 407: case 439: case 487: case 662: case 663: case 695:
		case 727: case 759: case 918: case 1014:
			stores += 1; return;
		default: break;
		}
	}
}

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
static inline bool ns_xl_ool_legacy_enabled(void)
{
	if (__builtin_expect(s_xl_ool_legacy < 0, 0)) {
		const char *e = getenv("NS_JIT_XLATE_OOL_LEGACY");
		s_xl_ool_legacy = (e && *e) ? (strcmp(e, "0") != 0) : NS_JIT_XLATE_OOL_LEGACY_DEFAULT;
		fprintf(stderr, "[XL-OOL-LEGACY] armed=%d (NS_JIT_XLATE_OOL_LEGACY, #15; %s)\n",
		        s_xl_ool_legacy, (e && *e) ? "env" : "default");
	}
	return s_xl_ool_legacy == 1;
}

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
static inline bool ns_xl_hot_cold_enabled(void)
{
	if (__builtin_expect(s_xl_hot_cold < 0, 0)) {
		const char *e = getenv("NS_JIT_XLATE_HOT_COLD");
		s_xl_hot_cold = (e && *e) ? (strcmp(e, "0") != 0) : NS_JIT_XLATE_HOT_COLD_DEFAULT;
		fprintf(stderr, "[XL-HOT-COLD] armed=%d (NS_JIT_XLATE_HOT_COLD, #15; %s)\n",
		        s_xl_hot_cold, (e && *e) ? "env" : "default");
	}
	return s_xl_hot_cold == 1;
}

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
static inline size_t xl_cold_pending_bytes(void)
{
	return s_xl_cold_est_bytes + s_seq_cold_est_bytes;
}

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
static inline size_t xl_wrap_slow_cold_entry_max_bytes(JitCompilerState &jit, bool arena_pin, bool cur_flushed, uint32_t dirty_stores, bool sl_ctr, bool vscr_sat_qc, bool rev_fix = false, bool sink_cr_mem = false)
{
	size_t exit_bytes = 320u;
	if (cur_flushed && ns_xl_hot_cold_enabled() && s_xl_slow_exit_stub &&
	    !ns_icount_armed() && ns_fptb_tag_bridge == 0 && !jit_exit_census_armed()) {
		const int64_t off0 = (int64_t)((const uint8_t *)s_xl_slow_exit_stub - (const uint8_t *)jit.emit.code_ptr);
		/* Leave >704 KiB max compile_reserve margin inside +/-128 MiB so the tail at block end stays in B reach. */
		if (off0 >= -(int64_t)0x07f00000 && off0 < (int64_t)0x07f00000)
			exit_bytes = 20u;
	}
	return 8u +
	       (arena_pin ? ((size_t)ARENA_PIN_COUNT * 4u + (s_arena_disp_opt_active ? 20u : 0u)) : 0u) +
	       (size_t)dirty_stores * 4u +
	       (sl_ctr ? 4u : 0u) +
	       (vscr_sat_qc ? 20u : 0u) +
	       (rev_fix ? 12u : 0u) +
	       (sink_cr_mem ? 48u : 0u) +
	       exit_bytes;
}

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
static inline size_t xl_wrap_slow_cold_pending_bytes(void)
{
	return s_xl_wrap_slow_cold_est_bytes;
}

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
static inline bool ns_xl_overlay_forced_slow(int ea_reg, uint32_t width)
{
	return ea_reg == RSHADOW_NZCV || ea_reg == RSHADOW_BASE || ea_reg == RSHADOW_TMP ||
	       ea_reg == 16 || ea_reg == 17 || ea_reg == 30 || width == 0 || width > 0x80u;
}

#endif
#if !((!defined(PPC_JIT_STANDALONE_HARNESS)))
static inline void emit_xl_msr_hoist_reload_if_active(JitCompilerState &jit)
{
	if (s_arena_disp_opt_active)
		emit_arena_disp_load_regs(jit);
}

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
static inline size_t vfp_nj1_cold_pending_bytes(void);

/* Finalization emits FP NI and VFP NJ1 before sequential tails, then scalar
 * and vector XLATE tails. All compete for the earliest TBZ's reach. */
static inline size_t xl_cold_span_bytes(JitCompilerState &jit)
{
	const uint32_t *first = xl_or_seq_first_hot_start();
	const size_t hot = first ? (size_t)(jit.emit.code_ptr - first) * sizeof(*first) : 0u;
	return hot + xl_cold_pending_bytes() +
#if !defined(PPC_ENABLE_FPU_EXCEPTIONS) || !PPC_ENABLE_FPU_EXCEPTIONS
	       fp_ni_cold_pending_bytes() +
#endif
	       vfp_nj1_cold_pending_bytes();
}

static inline bool xl_cold_fits(JitCompilerState &jit, size_t next)
{
	return xl_cold_span_bytes(jit) + next + 4096u < 28672u;
}

#endif
static inline void emit_mov_ea32(JitCompilerState &jit, int rd, int rn) {
	/* Zero-extend 32-bit guest EA (MOV Wd, Wn) so bits 63:32 stay 0 before
	 * 64-bit shadow comparisons or wrap-carry checks. */
	emit32(jit, 0x2A0003E0u | ((rn & 31) << 16) | (rd & 31));
}
static inline uint32_t *emit_ea_wrap_guard_begin(JitCompilerState &jit, int ea, uint32_t width)
{
	if (width <= 1u)
		return nullptr;
	if (width == 2u) {
		emit32(jit, 0x11000400u | ((ea & 31) << 5) | RSHADOW_TMP); /* ADD W11, Wea, #1 */
		uint32_t *br = jit.emit.code_ptr;
		emit32(jit, 0x34000000u | RSHADOW_TMP);                    /* CBZ W11, wrap */
		return br;
	}
	emit32(jit, 0x2A0003E0u | ((ea & 31) << 16) | RSHADOW_TMP);    /* MOV W11, Wea */
	emit32(jit, 0x91000000u | (((width - 1u) & 0xfffu) << 10) |
	       (RSHADOW_TMP << 5) | RSHADOW_TMP);                 /* ADD X11, X11, #(width-1) */
	uint32_t *br = jit.emit.code_ptr;
	emit32(jit, 0xB7000000u | RSHADOW_TMP);                        /* TBNZ X11, #32, wrap */
	return br;
}
static inline void emit_ea_wrap_guard_end(JitCompilerState &jit, uint32_t *guard_br, int rt, int ea,
                                          uint32_t width, bool is_store, bool bswap = false)
{
	if (!guard_br)
		return;
	uint32_t *b_done = jit.emit.code_ptr;
	emit32(jit, 0x14000000u); /* B done */
	uint32_t *wrap = jit.emit.code_ptr;
	const int64_t off_words = wrap - guard_br;
	if (width == 2u) {
		*guard_br |= ((uint32_t)off_words & 0x7ffffu) << 5;
	} else {
		if (off_words < -8192 || off_words >= 8192)
			abort();
		*guard_br |= ((uint32_t)off_words & 0x3fffu) << 5;
	}
	emit_ea_wrap_cold_call(jit, rt, ea, width, is_store, bswap);
#if !defined(PPC_JIT_STANDALONE_HARNESS)
	if (s_xl_jit_emit) {
		if (s_xl_cold_active && s_xl_wrap_slow_cold_count < XL_WRAP_SLOW_COLD_MAX) {
			/* Defer slow-exit flush + bridge to end of block (+1 word inline; imm19 reaches
			 * +-1 MiB so it never crowds TBZ +-32 KiB or triggers premature split in xl_cold_pending_bytes). */
			XlWrapSlowColdEntry &we = s_xl_wrap_slow_cold[s_xl_wrap_slow_cold_count++];
			we.cbnz_br = jit.emit.code_ptr;
			emit32(jit, 0x35000000u | RSHADOW_TMP); /* CBNZ W11, wrap_slow */
			we.cur_op = s_xl_cur_op;
			we.cur_pc = s_xl_cur_pc;
			we.cur_flushed = s_xl_cur_flushed;
			we.icount_pos = xl_get_icount_pos();
			we.r24_state = gs_r24_save();
			we.sl_ctr_reg_plus1 = (s_sl_cur_ctr_host >= 0) ? (uint8_t)(s_sl_cur_ctr_host + 1) : 0u;
			we.rev_gpr_plus1 = s_xl_cur_rev_gpr_plus1;
			we.rev_host_reg = s_xl_cur_rev_host;
			we.arena_pin_active = s_arena_pin_active;
			we.vscr_sat_qc_armed = s_vscr_sat_qc_armed;
			we.in_self_loop_mem = s_sl_sink_cr.mem_in_body;
			if (s_xl_cur_cold_flush)
				we.dirty_snap.capture(s_arena_pin_active);
			else
				we.dirty_snap.clear();
			s_xl_wrap_slow_cold_est_bytes += xl_wrap_slow_cold_entry_max_bytes(jit, 
				we.arena_pin_active, we.cur_flushed,
				we.dirty_snap.n_stores, we.sl_ctr_reg_plus1 > 0,
				we.vscr_sat_qc_armed, we.rev_gpr_plus1 > 0, we.in_self_loop_mem);
		} else {
			uint32_t *wrap_ok = jit.emit.code_ptr;
			emit32(jit, 0x34000000u | RSHADOW_TMP); /* CBZ W11, done */
			emit_xl_wrap_slow_exit_inline(jit);
			uint32_t *done = jit.emit.code_ptr;
			*wrap_ok |= ((uint32_t)(done - wrap_ok) & 0x7ffffu) << 5;
			*b_done |= ((uint32_t)(done - b_done)) & 0x03ffffffu;
			return;
		}
	}
#endif
	uint32_t *done = jit.emit.code_ptr;
	*b_done |= ((uint32_t)(done - b_done)) & 0x03ffffffu;
}
static inline void emit_guest_ldr_w(JitCompilerState &jit, int rt, int ea, uint32_t width=4) {
#if !defined(PPC_JIT_STANDALONE_HARNESS)
	XlEaWrapInfo wi = { rt, false, NULL };
	emit_shadow_base(jit, ea, width, false, &wi);
	if (wi.cold_entry != NULL) {
		jit_fatal_record_native_load(jit, (uint8_t)width, ea);
		jit_mmio_site_pc_note(jit.emit.code_ptr);
		a64_ldr_w_reg(jit.emit, rt, RSHADOW_BASE, ea);
		wi.cold_entry->after_access = jit.emit.code_ptr;
		return;
	}
#endif
	uint32_t *wrap_br = emit_ea_wrap_guard_begin(jit, ea, width);
	emit_shadow_base(jit, ea, width);
	jit_fatal_record_native_load(jit, (uint8_t)width, ea);
	jit_mmio_site_pc_note(jit.emit.code_ptr);
	a64_ldr_w_reg(jit.emit, rt, RSHADOW_BASE, ea);
	emit_ea_wrap_guard_end(jit, wrap_br, rt, ea, width, false);
}
static inline void emit_guest_ldr_w_rev(JitCompilerState &jit, int rt, int ea, uint32_t width=4) {
#if !defined(PPC_JIT_STANDALONE_HARNESS)
	XlEaWrapInfo wi = { rt, true, NULL };
	emit_shadow_base(jit, ea, width, false, &wi);
	if (wi.cold_entry != NULL) {
		jit_fatal_record_native_load(jit, (uint8_t)width, ea);
		jit_mmio_site_pc_note(jit.emit.code_ptr);
		a64_ldr_w_reg(jit.emit, rt, RSHADOW_BASE, ea);
		emit32(jit, 0x5AC00800u | ((rt & 31) << 5) | (rt & 31)); /* REV Wt, Wt */
		wi.cold_entry->after_access = jit.emit.code_ptr;
		return;
	}
#endif
	uint32_t *wrap_br = emit_ea_wrap_guard_begin(jit, ea, width);
	emit_shadow_base(jit, ea, width);
	jit_fatal_record_native_load(jit, (uint8_t)width, ea);
	jit_mmio_site_pc_note(jit.emit.code_ptr);
	a64_ldr_w_reg(jit.emit, rt, RSHADOW_BASE, ea);
	emit32(jit, 0x5AC00800u | ((rt & 31) << 5) | (rt & 31)); /* REV Wt, Wt */
	emit_ea_wrap_guard_end(jit, wrap_br, rt, ea, width, false, true);
}
static inline void emit_guest_str_w(JitCompilerState &jit, int rt, int ea, uint32_t width=4) {
#if !defined(PPC_JIT_STANDALONE_HARNESS)
	XlEaWrapInfo wi = { rt, false, NULL };
	emit_shadow_base(jit, ea, width, true, &wi);
	if (wi.cold_entry != NULL) {
		jit_mmio_site_pc_note(jit.emit.code_ptr);
		a64_str_w_reg(jit.emit, rt, RSHADOW_BASE, ea);
		wi.cold_entry->after_access = jit.emit.code_ptr;
		return;
	}
#endif
	uint32_t *wrap_br = emit_ea_wrap_guard_begin(jit, ea, width);
	emit_shadow_base(jit, ea, width, true);
	jit_mmio_site_pc_note(jit.emit.code_ptr);
	a64_str_w_reg(jit.emit, rt, RSHADOW_BASE, ea);
	emit_ea_wrap_guard_end(jit, wrap_br, rt, ea, width, true);
}
static inline void emit_guest_ldr_x_rev(JitCompilerState &jit, int rt, int ea) {
#if !defined(PPC_JIT_STANDALONE_HARNESS)
	XlEaWrapInfo wi = { rt, true, NULL };
	emit_shadow_base(jit, ea, 8, false, &wi);
	if (wi.cold_entry != NULL) {
		jit_mmio_site_pc_note(jit.emit.code_ptr);
		a64_ldr_x_reg(jit.emit, rt, RSHADOW_BASE, ea);
		emit32(jit, 0xDAC00C00u | ((rt & 31) << 5) | (rt & 31)); /* REV Xt, Xt */
		wi.cold_entry->after_access = jit.emit.code_ptr;
		return;
	}
#endif
	uint32_t *wrap_br = emit_ea_wrap_guard_begin(jit, ea, 8);
	emit_shadow_base(jit, ea, 8);
	jit_mmio_site_pc_note(jit.emit.code_ptr);
	a64_ldr_x_reg(jit.emit, rt, RSHADOW_BASE, ea);
	emit32(jit, 0xDAC00C00u | ((rt & 31) << 5) | (rt & 31)); /* REV Xt, Xt */
	emit_ea_wrap_guard_end(jit, wrap_br, rt, ea, 8, false, true);
}
static inline void emit_guest_str_x(JitCompilerState &jit, int rt, int ea) {
#if !defined(PPC_JIT_STANDALONE_HARNESS)
	XlEaWrapInfo wi = { rt, false, NULL };
	emit_shadow_base(jit, ea, 8, true, &wi);
	if (wi.cold_entry != NULL) {
		jit_mmio_site_pc_note(jit.emit.code_ptr);
		a64_str_x_reg(jit.emit, rt, RSHADOW_BASE, ea);
		wi.cold_entry->after_access = jit.emit.code_ptr;
		return;
	}
#endif
	uint32_t *wrap_br = emit_ea_wrap_guard_begin(jit, ea, 8);
	emit_shadow_base(jit, ea, 8, true);
	jit_mmio_site_pc_note(jit.emit.code_ptr);
	a64_str_x_reg(jit.emit, rt, RSHADOW_BASE, ea);
	emit_ea_wrap_guard_end(jit, wrap_br, rt, ea, 8, true);
}
static inline void emit_guest_ldrb(JitCompilerState &jit, int rt, int ea) { emit_shadow_base(jit, ea, 1); jit_fatal_record_native_load(jit, 1, ea); jit_mmio_site_pc_note(jit.emit.code_ptr); a64_ldrb_reg(jit.emit, rt, RSHADOW_BASE, ea); }
static inline void emit_guest_strb(JitCompilerState &jit, int rt, int ea) { emit_shadow_base(jit, ea, 1, true); jit_mmio_site_pc_note(jit.emit.code_ptr); a64_strb_reg(jit.emit, rt, RSHADOW_BASE, ea); }
static inline void emit_guest_ldrh(JitCompilerState &jit, int rt, int ea) {
#if !defined(PPC_JIT_STANDALONE_HARNESS)
	XlEaWrapInfo wi = { rt, false, NULL };
	emit_shadow_base(jit, ea, 2, false, &wi);
	if (wi.cold_entry != NULL) {
		jit_fatal_record_native_load(jit, 2, ea);
		jit_mmio_site_pc_note(jit.emit.code_ptr);
		a64_ldrh_reg(jit.emit, rt, RSHADOW_BASE, ea);
		wi.cold_entry->after_access = jit.emit.code_ptr;
		return;
	}
#endif
	uint32_t *wrap_br = emit_ea_wrap_guard_begin(jit, ea, 2);
	emit_shadow_base(jit, ea, 2);
	jit_fatal_record_native_load(jit, 2, ea);
	jit_mmio_site_pc_note(jit.emit.code_ptr);
	a64_ldrh_reg(jit.emit, rt, RSHADOW_BASE, ea);
	emit_ea_wrap_guard_end(jit, wrap_br, rt, ea, 2, false);
}
static inline void emit_guest_ldrh_rev(JitCompilerState &jit, int rt, int ea) {
#if !defined(PPC_JIT_STANDALONE_HARNESS)
	XlEaWrapInfo wi = { rt, true, NULL };
	emit_shadow_base(jit, ea, 2, false, &wi);
	if (wi.cold_entry != NULL) {
		jit_fatal_record_native_load(jit, 2, ea);
		jit_mmio_site_pc_note(jit.emit.code_ptr);
		a64_ldrh_reg(jit.emit, rt, RSHADOW_BASE, ea);
		emit32(jit, 0x5AC00400u | ((rt & 31) << 5) | (rt & 31)); /* REV16 Wt, Wt */
		wi.cold_entry->after_access = jit.emit.code_ptr;
		return;
	}
#endif
	uint32_t *wrap_br = emit_ea_wrap_guard_begin(jit, ea, 2);
	emit_shadow_base(jit, ea, 2);
	jit_fatal_record_native_load(jit, 2, ea);
	jit_mmio_site_pc_note(jit.emit.code_ptr);
	a64_ldrh_reg(jit.emit, rt, RSHADOW_BASE, ea);
	emit32(jit, 0x5AC00400u | ((rt & 31) << 5) | (rt & 31)); /* REV16 Wt, Wt */
	emit_ea_wrap_guard_end(jit, wrap_br, rt, ea, 2, false, true);
}
static inline void emit_guest_strh(JitCompilerState &jit, int rt, int ea) {
#if !defined(PPC_JIT_STANDALONE_HARNESS)
	XlEaWrapInfo wi = { rt, false, NULL };
	emit_shadow_base(jit, ea, 2, true, &wi);
	if (wi.cold_entry != NULL) {
		jit_mmio_site_pc_note(jit.emit.code_ptr);
		a64_strh_reg(jit.emit, rt, RSHADOW_BASE, ea);
		wi.cold_entry->after_access = jit.emit.code_ptr;
		return;
	}
#endif
	uint32_t *wrap_br = emit_ea_wrap_guard_begin(jit, ea, 2);
	emit_shadow_base(jit, ea, 2, true);
	jit_mmio_site_pc_note(jit.emit.code_ptr);
	a64_strh_reg(jit.emit, rt, RSHADOW_BASE, ea);
	emit_ea_wrap_guard_end(jit, wrap_br, rt, ea, 2, true);
}
static inline bool jit_defer_pinned_update(uint32_t ra)
{
#if !defined(PPC_JIT_STANDALONE_HARNESS)
	if (__builtin_expect(s_arena_pin_mutant == ARENA_PIN_MUT_UPDATE_FORM_SLOW_CLOBBER, 0))
		return false;
	if (__builtin_expect(s_xl_cold_flush_mutant == XL_COLD_FLUSH_MUT_UPDATE_CLOBBER, 0))
		return false;
	return s_xl_jit_emit && (s_xl_cur_cold_flush || ra_ppc_is_pinned((int)ra));
#else
	(void)ra;
	return false;
#endif
}
static inline void emit_add_imm32(JitCompilerState &jit, int rd, int rn, int32_t simm)
{
	if (simm == 0) {
		if (rd != rn)
			a64_mov_reg(jit.emit, rd, rn);
	} else if (simm > 0 && simm <= 4095) {
		emit32(jit, 0x11000000 | ((uint32_t)simm << 10) | ((uint32_t)rn << 5) | (uint32_t)rd); /* ADD Wd, Wn, #imm12 */
	} else if (simm < 0 && simm >= -4095) {
		emit32(jit, 0x51000000 | ((uint32_t)(-simm) << 10) | ((uint32_t)rn << 5) | (uint32_t)rd); /* SUB Wd, Wn, #imm12 */
	} else {
		/* Choose scratch register that does not collide with rd, rn, or RTMP1 */
		int scratch = RTMP2;
		if (scratch == rd || scratch == rn)
			scratch = RTMP3;
		if (scratch == rd || scratch == rn)
			scratch = RTMP0;
		if (scratch == rd || scratch == rn)
			scratch = RTMP1;
		emit_load_imm32(jit, scratch, simm);
		emit32(jit, 0x0B000000 | ((uint32_t)scratch << 16) | ((uint32_t)rn << 5) | (uint32_t)rd); /* ADD Wd, Wn, Wm */
	}
}
static inline void emit_cmp_imm32(JitCompilerState &jit, int rn, int32_t simm)
{
	if (simm >= 0 && simm <= 4095) {
		emit32(jit, 0x7100001F | ((uint32_t)simm << 10) | ((uint32_t)rn << 5)); /* CMP Wn, #imm12 */
	} else if (simm < 0 && simm >= -4095) {
		emit32(jit, 0x3100001F | ((uint32_t)(-simm) << 10) | ((uint32_t)rn << 5)); /* CMN Wn, #imm12 */
	} else {
		int scratch = (rn == RTMP1) ? RTMP2 : RTMP1;
		emit_load_imm32(jit, scratch, simm);
		emit32(jit, 0x6B000000 | ((uint32_t)scratch << 16) | ((uint32_t)rn << 5) | 0x1F); /* SUBS WZR, Wn, Wm */
	}
}
static inline void emit_cmpl_imm32(JitCompilerState &jit, int rn, uint32_t uimm)
{
	if (uimm <= 4095) {
		emit32(jit, 0x7100001F | (uimm << 10) | ((uint32_t)rn << 5)); /* CMP Wn, #imm12 */
	} else {
		int scratch = (rn == RTMP1) ? RTMP2 : RTMP1;
		emit_load_imm32(jit, scratch, (int32_t)uimm);
		emit32(jit, 0x6B000000 | ((uint32_t)scratch << 16) | ((uint32_t)rn << 5) | 0x1F); /* SUBS WZR, Wn, Wm */
	}
}
extern bool jit_no_oe_enabled(void);
static inline int jit_live_nzcv_branch_cond(JitCompilerState &jit, uint32_t bi) {
	if (s_live_nzcv_kind == JIT_NZCV_NONE || jit.emit.code_ptr != s_live_nzcv_code_ptr)
		return -1;
	if ((bi >> 2) != s_live_nzcv_crd)
		return -1;
	switch (s_live_nzcv_kind) {
	case JIT_NZCV_SIGNED_CMP:
		switch (bi & 3u) {
		case 0: return 0xB; /* LT (N != V) */
		case 1: return 0xC; /* GT (Z == 0 && N == V) */
		case 2: return 0x0; /* EQ (Z == 1) */
		default: return -1; /* SO not in NZCV */
		}
	case JIT_NZCV_UNSIGNED_CMP:
		switch (bi & 3u) {
		case 0: return 0x3; /* CC/LO (unsigned <) */
		case 1: return 0x8; /* HI (unsigned >) */
		case 2: return 0x0; /* EQ */
		default: return -1;
		}
	case JIT_NZCV_RESULT_NZ:
		switch (bi & 3u) {
		case 0: return 0x4; /* MI (N == 1, ignores V) */
		case 2: return 0x0; /* EQ (Z == 1) */
		default: return -1; /* GT/LE depend on V; SO not in NZCV */
		}
	case JIT_NZCV_EQ_ONLY:
		return ((bi & 3u) == 2u) ? 0x0 /* EQ (Z == 1) */ : -1;
	default:
		return -1;
	}
}
static inline size_t divw_cold_pending_bytes(void) {
	return (size_t)s_divw_cold_count * 20u; /* 5 insns per entry */
}
static inline bool ppc_op_cr_scan(uint32_t sop, uint8_t *killed_cr_mask) {
	*killed_cr_mask = 0;
	const uint32_t opc = sop >> 26;
	switch (opc) {
	case 7:  /* mulli */
	case 8:  /* subfic */
	case 12: /* addic */
	case 14: /* addi */
	case 15: /* addis */
	case 24: /* ori */
	case 25: /* oris */
	case 26: /* xori */
	case 27: /* xoris */
		return true;
	case 10: /* cmpli */
	case 11: /* cmpi */
		*killed_cr_mask = (uint8_t)(1u << ((sop >> 23) & 7u));
		return true;
	case 13: /* addic. */
	case 28: /* andi. */
	case 29: /* andis. */
		*killed_cr_mask = 1u;
		return true;
	case 20: /* rlwimi / rlwimi. */
	case 21: /* rlwinm / rlwinm. */
	case 23: /* rlwnm / rlwnm. */
		if (sop & 1u) *killed_cr_mask = 1u;
		return true;
	case 31: {
		const uint32_t xo = (sop >> 1) & 0x3FFu;
		switch (xo) {
		case 0:  /* cmp */
		case 32: /* cmpl */
			*killed_cr_mask = (uint8_t)(1u << ((sop >> 23) & 7u));
			return true;
		case 8:   /* subfc */
		case 10:  /* addc */
		case 11:  /* mulhwu */
		case 24:  /* slw */
		case 26:  /* cntlzw */
		case 28:  /* and */
		case 40:  /* subf */
		case 60:  /* andc */
		case 75:  /* mulhw */
		case 104: /* neg */
		case 124: /* nor */
		case 136: /* subfe */
		case 138: /* adde */
		case 200: /* subfze */
		case 202: /* addze */
		case 232: /* subfme */
		case 234: /* addme */
		case 235: /* mullw */
		case 266: /* add */
		case 284: /* eqv */
		case 316: /* xor */
		case 412: /* orc */
		case 444: /* or */
		case 476: /* nand */
		case 536: /* srw */
		case 792: /* sraw */
		case 824: /* srawi */
		case 922: /* extsh */
		case 954: /* extsb */
			if (sop & 1u) *killed_cr_mask = 1u;
			return true;
		case 520: /* subfco */
		case 522: /* addco */
		case 552: /* subfo */
		case 616: /* nego */
		case 778: /* addo */
			if (jit_no_oe_enabled()) return false;
			if (sop & 1u) *killed_cr_mask = 1u;
			return true;
		default:
			return false;
		}
	}
	default:
		return false;
	}
}
#if (!defined(PPC_ENABLE_FPU_EXCEPTIONS) || !PPC_ENABLE_FPU_EXCEPTIONS)
static inline bool ppc_op_fprf_scan(uint32_t sop, uint8_t *killed_mask) {
	*killed_mask = 0;
	uint8_t cr_dummy = 0;
	if (ppc_op_cr_scan(sop, &cr_dummy))
		return true;
	if (!jit_scalar_fp_enabled() || (sop & 1u) != 0)
		return false;
	const uint32_t opc = sop >> 26;
	if (opc == 59) {
		const uint32_t xo5 = (sop >> 1) & 0x1Fu;
		switch (xo5) {
		case 18: case 20: case 21: case 25:
		case 28: case 29: case 30: case 31:
			*killed_mask = 0x3u;
			return true;
		default:
			return false;
		}
	}
	if (opc == 63) {
		const uint32_t xo10 = (sop >> 1) & 0x3FFu;
		switch (xo10) {
		case 0:   /* fcmpu: writes FPCC (bits 15..12) only */
		case 32:  /* fcmpo: writes FPCC (bits 15..12) only */
			*killed_mask = 0x1u;
			return true;
		case 12:  /* frsp: overwrites all 5 bits of FPRF */
			*killed_mask = 0x3u;
			return true;
		case 14:  /* fctiw */
		case 15:  /* fctiwz */
		case 40:  /* fneg */
		case 72:  /* fmr */
		case 136: /* fnabs */
		case 264: /* fabs */
			return true;
		case 22:
		case 64:
		case 583:
			return false; /* fsqrt / mcrfs / mffs (reads FPSCR) */
		case 70: { /* mtfsb0 crbD: non-exiting when native; bit 15 is FPRF.C */
			if (!jit_native_fpscr_ops_enabled())
				return false;
			const uint32_t crbd = (sop >> 21) & 0x1Fu;
			if (crbd == 15u)
				*killed_mask = 0x2u;
			return true;
		}
		case 38: { /* mtfsb1 crbD: bit 29 (NI=1) bridges; bit 15 is FPRF.C */
			if (!jit_native_fpscr_ops_enabled())
				return false;
			const uint32_t crbd = (sop >> 21) & 0x1Fu;
			if (crbd == 29u)
				return false;
			if (crbd == 15u)
				*killed_mask = 0x2u;
			return true;
		}
		case 134: { /* mtfsfi crfD, IMM: field 7 with NI=1 bridges */
			if (!jit_native_fpscr_ops_enabled())
				return false;
			const uint32_t crfd = (sop >> 23) & 7u;
			const uint32_t imm = (sop >> 12) & 0xFu;
			if (crfd == 7u && (imm & 4u) != 0u)
				return false;
			if (crfd == 4u)
				*killed_mask = 0x1u;
			else if (crfd == 3u)
				*killed_mask = 0x2u;
			return true;
		}
		case 711: { /* mtfsf FM, frB: FM bit 0x10 writes FPRF.C, 0x08 writes FPCC */
			if (!jit_native_fpscr_ops_enabled())
				return false;
			const uint32_t fm = (sop >> 17) & 0xFFu;
			if ((fm & 1u) != 0u) {
				if (!s_fpscr_ni_cold_active || s_fpscr_ni_cold_count >= FPSCR_NI_COLD_MAX)
					return false;
				/* Field 7 can take the cold NI=1 exit after committing PPCR_FPSCR:
				 * only kill preceding FPRF if mtfsf overwrites all 5 FPRF bits first. */
				if ((fm & 0x18u) == 0x18u) {
					*killed_mask = 0x3u;
					return true;
				}
				return false;
			}
			if (fm & 0x08u)
				*killed_mask |= 0x1u;
			if (fm & 0x10u)
				*killed_mask |= 0x2u;
			return true;
		}
		default:
			break;
		}
		const uint32_t xo5 = (sop >> 1) & 0x1Fu;
		switch (xo5) {
		case 18: case 20: case 21: case 25:
		case 28: case 29: case 30: case 31:
			*killed_mask = 0x3u;
			return true;
		default:
			return false;
		}
	}
	return false;
}

#endif
static inline bool ppc_op_writes_xer_ca(uint32_t op) {
	const uint32_t opc = op >> 26;
	if (opc == 8 || opc == 12 || opc == 13)
		return true;
	if (opc == 31) {
		const uint32_t xo = (op >> 1) & 0x3FFu;
		switch (xo) {
		case 8:   /* subfc */
		case 10:  /* addc */
		case 136: /* subfe */
		case 138: /* adde */
		case 200: /* subfze */
		case 202: /* addze */
		case 232: /* subfme */
		case 234: /* addme */
		case 792: /* sraw */
		case 824: /* srawi */
			return true;
		case 520: /* subfco */
		case 522: /* addco */
			return !jit_no_oe_enabled();
		default:
			return false;
		}
	}
	return false;
}
static inline PpcXerCaEffect ppc_op_xer_ca_scan(uint32_t sop) {
	const uint32_t opc = sop >> 26;
	switch (opc) {
	case 8:  /* subfic */
	case 12: /* addic */
	case 13: /* addic. */
		return PPC_CA_KILL;
	case 14: /* addi */
		return s_sfx_queue_probe_enabled ? PPC_CA_BARRIER : PPC_CA_PASS;
	case 7:  /* mulli */
	case 10: /* cmpli */
	case 11: /* cmpi */
	case 15: /* addis */
	case 20: /* rlwimi */
	case 21: /* rlwinm */
	case 23: /* rlwnm */
	case 24: /* ori */
	case 25: /* oris */
	case 26: /* xori */
	case 27: /* xoris */
	case 28: /* andi. */
	case 29: /* andis. */
		return PPC_CA_PASS;
	case 31: {
		const uint32_t xo = (sop >> 1) & 0x3FFu;
		switch (xo) {
		case 8:   /* subfc */
		case 10:  /* addc */
		case 792: /* sraw */
		case 824: /* srawi */
			return PPC_CA_KILL;
		case 520: /* subfco */
		case 522: /* addco */
			return jit_no_oe_enabled() ? PPC_CA_BARRIER : PPC_CA_KILL;
		case 0:   /* cmp */
		case 11:  /* mulhwu */
		case 24:  /* slw */
		case 26:  /* cntlzw */
		case 28:  /* and */
		case 32:  /* cmpl */
		case 40:  /* subf */
		case 60:  /* andc */
		case 75:  /* mulhw */
		case 104: /* neg */
		case 124: /* nor */
		case 235: /* mullw */
		case 266: /* add */
		case 284: /* eqv */
		case 316: /* xor */
		case 412: /* orc */
		case 444: /* or */
		case 459: /* divwu */
		case 476: /* nand */
		case 491: /* divw */
		case 536: /* srw */
		case 747: /* mullwo */
		case 922: /* extsh */
		case 954: /* extsb */
			return PPC_CA_PASS;
		case 552: /* subfo */
		case 616: /* nego */
		case 778: /* addo */
			return jit_no_oe_enabled() ? PPC_CA_BARRIER : PPC_CA_PASS;
		default:
			return PPC_CA_BARRIER;
		}
	}
	default:
		return PPC_CA_BARRIER;
	}
}
static inline PpcLiveCaAction ppc_op_live_ca_action(uint32_t op) {
	const uint32_t opc = op >> 26;
	switch (opc) {
	case 8:  /* subfic */
	case 12: /* addic */
	case 13: /* addic. */
		return LIVE_CA_OVERWRITE;
	case 14: /* addi */
		return s_sfx_queue_probe_enabled ? LIVE_CA_FLUSH : LIVE_CA_PRESERVE;
	case 7:  /* mulli */
	case 15: /* addis */
	case 24: /* ori */
	case 25: /* oris */
	case 26: /* xori */
	case 27: /* xoris */
		return LIVE_CA_PRESERVE;
	case 20: /* rlwimi */
	case 21: /* rlwinm */
	case 23: /* rlwnm */
		return (op & 1u) ? LIVE_CA_FLUSH : LIVE_CA_PRESERVE;
	case 31: {
		const uint32_t xo = (op >> 1) & 0x3FFu;
		switch (xo) {
		case 136: /* subfe */
		case 138: /* adde */
		case 200: /* subfze */
		case 202: /* addze */
		case 232: /* subfme */
		case 234: /* addme */
			return LIVE_CA_CONSUME;
		case 8:   /* subfc */
		case 10:  /* addc */
		case 792: /* sraw */
		case 824: /* srawi */
			return LIVE_CA_OVERWRITE;
		case 520: /* subfco */
		case 522: /* addco */
			return jit_no_oe_enabled() ? LIVE_CA_FLUSH : LIVE_CA_OVERWRITE;
		case 11:  /* mulhwu */
		case 24:  /* slw */
		case 26:  /* cntlzw */
		case 28:  /* and */
		case 40:  /* subf */
		case 60:  /* andc */
		case 75:  /* mulhw */
		case 104: /* neg */
		case 124: /* nor */
		case 235: /* mullw */
		case 266: /* add */
		case 284: /* eqv */
		case 316: /* xor */
		case 412: /* orc */
		case 444: /* or */
		case 459: /* divwu */
		case 476: /* nand */
		case 536: /* srw */
		case 922: /* extsh */
		case 954: /* extsb */
			return (op & 1u) ? LIVE_CA_FLUSH : LIVE_CA_PRESERVE;
		default:
			return LIVE_CA_FLUSH;
		}
	}
	default:
		return LIVE_CA_FLUSH;
	}
}
static inline void emit_ensure_live_ca_in_nzcv(JitCompilerState &jit) {
	if (s_live_ca != JIT_CA_MEM)
		return;
	emit_read_xer_ca(jit, RTMP2);
	emit32(jit, 0x7100041F | (RTMP2 << 5)); /* CMP W(RTMP2), #1 -> C = CA_in */
}
static inline void emit_finish_xer_ca_from_carry(JitCompilerState &jit, bool cr0_will_clobber_nzcv) {
	if (s_dead_xer_ca) {
		s_live_ca = JIT_CA_MEM;
		return;
	}
	if (!cr0_will_clobber_nzcv) {
		s_live_ca = JIT_CA_LIVE_DIRTY;
		return;
	}
	emit_write_xer_ca_from_carry(jit);
	s_live_ca = JIT_CA_MEM;
}
static inline void emit_adds_imm32(JitCompilerState &jit, int rd, int rn, int32_t simm) {
	if (simm >= 0 && simm <= 4095) {
		emit32(jit, 0x31000000 | ((uint32_t)simm << 10) | ((uint32_t)rn << 5) | (uint32_t)rd); /* ADDS Wd, Wn, #imm12 */
	} else if (simm < 0 && simm >= -4095) {
		emit32(jit, 0x71000000 | ((uint32_t)(-simm) << 10) | ((uint32_t)rn << 5) | (uint32_t)rd); /* SUBS Wd, Wn, #imm12 */
	} else {
		emit_load_imm32(jit, RTMP1, simm);
		emit32(jit, 0x2B000000 | (RTMP1 << 16) | ((uint32_t)rn << 5) | (uint32_t)rd); /* ADDS Wd, Wn, W1 */
	}
}
static inline void emit_mov_q(JitCompilerState &jit, int qd, int qs) {
	if (qd != qs)
		emit32(jit, 0x4EA01C00u | ((uint32_t)qs << 16) | ((uint32_t)qs << 5) | (uint32_t)qd);
}
static inline void ra_vr_commit_or(JitCompilerState &jit, int hD, int vr_num) {
	if (!jit_vr_ra_enabled())
		emit_store_vr_raw(jit, hD, vr_num);
}
static inline void emit_neon_movi8(JitCompilerState &jit, uint32_t base_op, uint8_t imm8, int vd) {
	emit32(jit, base_op | (((uint32_t)(imm8 >> 5) & 7u) << 16)
	               | (((uint32_t)imm8 & 31u) << 5)
	               | (uint32_t)vd);
}
static inline void emit_guest_word_store(JitCompilerState &jit, int value, int ea, unsigned lane = 0,
                                         uint32_t wp4_pc = 0, uint32_t wp4_opcode = 0)
{
	uint32_t *wrap_br = emit_ea_wrap_guard_begin(jit, ea, 4);
	emit_traced_word_store(jit, value, ea, lane, wp4_pc, wp4_opcode);
	emit_ea_wrap_guard_end(jit, wrap_br, value, ea, 4, true);
}
static inline bool vfp_spec_compile_vscr_nj1(void)
{
#if defined(SHEEPSHAVER) && !defined(PPC_JIT_STANDALONE_HARNESS)
	if (void *cur_regs = __atomic_load_n(&gs_regs_ptr, __ATOMIC_ACQUIRE)) {
		const uint32_t vscr = *(const uint32_t *)((const uint8_t *)cur_regs + PPCR_VSCR);
		return (vscr & 0x10000u) != 0u;
	}
#endif
	return false;
}
static inline uint32_t compile_fpscr_hint(void)
{
#if defined(SHEEPSHAVER) && !defined(PPC_JIT_STANDALONE_HARNESS)
	if (void *cur_regs = __atomic_load_n(&gs_regs_ptr, __ATOMIC_ACQUIRE)) {
		return *(const uint32_t *)((const uint8_t *)cur_regs + PPCR_FPSCR);
	}
#endif
	return 0u;
}
static inline size_t vfp_nj1_cold_pending_bytes(void) {
	return s_vfp_nj1_cold.active ? (224u + (s_arena_pin_active ? 40u : 0u)) : 0u;
}
static inline size_t vfp_spec_replay_pending_bytes(void) {
	return s_vfp_spec_replay_est_bytes + (s_vfp_spec_unfixed_mask ? VFP_SPEC_REPLAY_OVERHEAD_BYTES : 0u);
}
static inline void vfp_spec_reset_state(void) {
	s_vfp_nj0_spec = false;
	s_vfp_nj1_cold = {};
	s_vfp_spec_op_count = 0;
	s_vfp_spec_snap_count = 0;
	s_vfp_spec_replay_count = 0;
	s_vfp_spec_replay_est_bytes = 0;
	s_vfp_spec_unfixed_mask = 0;
	s_vfp_spec_nan_roots_mask = 0;
	s_vfp_spec_live_in_mask = 0;
	s_vfp_spec_written_mask = 0;
	s_vfp_spec_snap_mask = 0;
	s_vfp_spec_snap_pool_mask = 0;
	s_vfp_spec_pre_dirty_mask = 0;
	s_vfp_spec_sl_written_host_mask = 0;
	s_vfp_spec_cur_op_start = 0;
	s_vfp_spec_cur_snap_start = 0;
}
struct VfpColdScope {
	VfpColdScope() {
		s_vfp_cold_count = 0;
		s_vfp_cold_est_bytes = 0;
		s_vfp_cold_active = true;
		s_vfp_cold_first_tbz = NULL;
		s_vscr_hoisted = false;
		ra_vr_nj_clean_mask = 0;
		vfp_spec_reset_state();
	}
	~VfpColdScope() {
		s_vfp_cold_count = 0;
		s_vfp_cold_est_bytes = 0;
		s_vfp_cold_active = false;
		s_vfp_cold_first_tbz = NULL;
		s_vscr_hoisted = false;
		ra_vr_nj_clean_mask = 0;
		vfp_spec_reset_state();
	}
};
static inline size_t vfp_cold_pending_bytes(void) {
	return s_vfp_cold_est_bytes;
}
static inline bool ppc_op_vfp_spec_allows_defer(uint32_t op) {
	const uint32_t opc = op >> 26;
	if (opc == 4u) {
		const uint32_t sub_xo = op & 0x7FFu;
		if (sub_xo == 10u || sub_xo == 74u || sub_xo == 1034u || sub_xo == 1098u)
			return true; /* vaddfp, vsubfp, vmaxfp, vminfp */
		const uint32_t sub_ao = op & 0x3Fu;
		return sub_ao == 46u || sub_ao == 47u; /* vmaddfp, vnmsubfp */
	}
	uint8_t cr_dummy = 0;
	return ppc_op_cr_scan(op, &cr_dummy);
}
static inline bool ppc_op_uses_vscr_nj(uint32_t op) {
	if ((op >> 26) != 4u)
		return false;
	const uint32_t sub_xo = op & 0x7FFu;
	if (sub_xo == 10u || sub_xo == 74u || sub_xo == 198u || sub_xo == 266u ||
	    sub_xo == 330u || sub_xo == 394u || sub_xo == 454u || sub_xo == 458u ||
	    sub_xo == 710u || sub_xo == 1034u || sub_xo == 1098u)
		return true;
	const uint32_t sub_ao = op & 0x3Fu;
	return sub_ao == 46u || sub_ao == 47u; /* vmaddfp / vnmsubfp */
}
static inline bool ppc_op_uses_vscr_sat_qc(uint32_t op) {
	if ((op >> 26) != 4u)
		return false;
	const uint32_t sub_xo = op & 0x7FFu;
	if (sub_xo == 512u || sub_xo == 576u || sub_xo == 640u ||
	    sub_xo == 768u || sub_xo == 832u || sub_xo == 896u ||
	    sub_xo == 1536u || sub_xo == 1600u || sub_xo == 1664u ||
	    sub_xo == 1792u || sub_xo == 1856u || sub_xo == 1920u ||
	    sub_xo == 142u || sub_xo == 206u || sub_xo == 270u ||
	    sub_xo == 334u || sub_xo == 398u || sub_xo == 462u ||
	    sub_xo == 1544u || sub_xo == 1608u || sub_xo == 1672u || sub_xo == 1800u)
		return true;
	const uint32_t sub_ao = op & 0x3Fu;
	return sub_ao == 32u || sub_ao == 33u || sub_ao == 41u; /* vmhaddshs / vmhraddshs / vmsumshs */
}
static inline bool jit_input_edge_arena_pc(uint32_t pc)
{
	return pc >= JIT_INPUT_EDGE_ARENA_LO && pc < JIT_INPUT_EDGE_ARENA_HI;
}
static inline uint32_t VR_VD(uint32_t op) { return (op >> 21) & 0x1F; }
static inline uint32_t VR_VA(uint32_t op) { return (op >> 16) & 0x1F; }
static inline uint32_t VR_VB(uint32_t op) { return (op >> 11) & 0x1F; }
static inline uint32_t VR_VC(uint32_t op) { return (op >> 6) & 0x1F; }
static inline void emit_icount_exit(JitCompilerState &jit)
{
	if (jit_icount_pos > 0)
		emit_icount_charge(jit, jit_icount_pos);
}
class PassiveNativeBranchScope {
    JitCompilerState &jit_;
    PassiveNativeEmission prior_;
public:
    PassiveNativeBranchScope(JitCompilerState &jit, uint32_t site, uint32_t opcode)
        : jit_(jit), prior_(passive_native_emission)
    {
        passive_native_emission={ns_passive_caller_armed()!=0,site,opcode};
        if (passive_native_emission.active) {
            lazy_flush_cr0(jit_); ra_flush_all(jit_);
            emit_passive_native_call(jit_, site,opcode,true);
        }
    }
    ~PassiveNativeBranchScope()
    {
        // Conditional CTR-only branches can continue the current block. Their
        // taken exit has already completed its receipt; only fallthrough reaches
        // these bytes. Exiting branches leave these bytes unreachable.
        if (passive_native_emission.active) {
            emit_passive_native_complete(jit_, 0,false);
        }
        passive_native_emission=prior_;
    }
};
static inline bool jit_indirect_fallthrough_enabled(void)
{
	if (__builtin_expect(s_indirect_ft_enabled < 0, 0)) {
		const char *e = getenv("NS_JIT_INDIRECT_FALLTHROUGH");
		s_indirect_ft_enabled = (e && strcmp(e, "0") == 0) ? 0 : 1;
		if (!s_indirect_ft_enabled)
			fprintf(stderr, "[JIT-NOTTAKEN-FT] conditional bclr/bcctr not-taken fall-through "
			        "DISABLED (NS_JIT_INDIRECT_FALLTHROUGH=0, #2927 C4 stage 1)\n");
	}
	return s_indirect_ft_enabled == 1;
}
static inline bool jit_indirect_ft_site_ok(uint32_t pc)
{
	return jit_indirect_fallthrough_enabled() && !jit_pc_in_dr_emulator(pc) &&
	       !ns_dispatch_68k_observers_armed();
}
static inline uint64_t jit_ilk_hits_total(void) { return s_ilk_hits + s_ilk_hits_xl_ram; }
static inline bool jit_indirect_lookup_ram_src_enabled(void)
{
	if (__builtin_expect(s_ilk_ram_src_enabled < 0, 0)) {
		const char *e = getenv("NS_JIT_JUMP_CACHE_RAM_SRC");
		s_ilk_ram_src_enabled = JIT_JUMP_CACHE_RAM_SRC_DEFAULT;
		if (e && strcmp(e, "1") == 0)
			s_ilk_ram_src_enabled = 1;
		else if (e && strcmp(e, "0") == 0)
			s_ilk_ram_src_enabled = 0;
		else if (e && *e)
			fprintf(stderr, "[JIT-ILOOKUP] ignoring NS_JIT_JUMP_CACHE_RAM_SRC='%s' (expected 0 or 1; "
			        "default %d)\n", e, JIT_JUMP_CACHE_RAM_SRC_DEFAULT);
		fprintf(stderr, "[JIT-ILOOKUP] xlate_ram_src=%d (NS_JIT_JUMP_CACHE_RAM_SRC, #2927 C4 RAM-to-ROM "
		        "lift; 1 = RAM sources under Coherent Memory probe ROM targets, 0 = refused)\n",
		        s_ilk_ram_src_enabled);
	}
	return s_ilk_ram_src_enabled == 1;
}
static inline bool jit_indirect_lookup_enabled(void)
{
	if (__builtin_expect(s_ilk_enabled < 0, 0)) {
		const char *e = getenv("NS_JIT_JUMP_CACHE");
		const char *route = getenv("NS_GUEST_INSTRUCTION_A64");
		s_ilk_enabled = JIT_JUMP_CACHE_DEFAULT;
		if (e && strcmp(e, "1") == 0)
			s_ilk_enabled = 1;
		else if (e && strcmp(e, "0") == 0)
			s_ilk_enabled = 0;
		else if (e && *e)
			fprintf(stderr, "[JIT-ILOOKUP] ignoring NS_JIT_JUMP_CACHE='%s' (expected 0 or 1; "
			        "default %d)\n", e, JIT_JUMP_CACHE_DEFAULT);
		if (s_ilk_enabled && route && strcmp(route, "1") == 0) {
			/* The canonical instruction route takes ROM PCs away from this cache. */
			s_ilk_enabled = 0;
			fprintf(stderr, "[JIT-ILOOKUP] REFUSED NS_JIT_JUMP_CACHE under "
			        "NS_GUEST_INSTRUCTION_A64=1 (#2927 C4 stage 2)\n");
		} else if (s_ilk_enabled) {
			fprintf(stderr, "[JIT-ILOOKUP] ENABLED taken bclr/bcctr inline lookup of ROM "
			        "targets (NS_JIT_JUMP_CACHE, #2927 C4 stage 2, default on; =0 opts out); "
			        "[READY-WORK]/[HB] blocks= and [RATE-HEALTH] blocks count C dispatches only "
			        "(hits= below are not in them)\n");
		} else {
			fprintf(stderr, "[JIT-ILOOKUP] DISABLED (NS_JIT_JUMP_CACHE=0): blocks= counts every "
			        "taken bclr/bcctr return to the dispatcher, as before #2927 C4 stage 2\n");
		}
	}
	return s_ilk_enabled == 1;
}
static inline uint32_t jit_indirect_lookup_span(void)
{
	if (jit_rom_size == 0 || jit_rom_base != 0x50000000u)
		return 0;
	uint32_t span = jit_rom_size < (JIT_DIRECT_ROM_SIZE << 2) ? jit_rom_size : (JIT_DIRECT_ROM_SIZE << 2);
	if (jit_rom_size > 0x460000u && span > 0x460000u)   /* never reach the DR window */
		span = 0x460000u;
	return span;
}
static inline bool jit_indirect_lookup_site_ok(uint32_t pc)
{
	if (!jit_indirect_lookup_enabled() || !jit_compile_chaining_allowed() ||
	    jit_chain_runtime_disabled() || ns_icount_verify())
		return false;
	if (jit_pc_in_dr_emulator(pc) || (pc >= 0x68000000u && pc < 0x68100000u))
		return false;   /* source memory base differs from the ROM target's */
	const uint32_t span = jit_indirect_lookup_span();
	if (span == 0 || jit_chain_break_armed || jit_vm_activation_boundaries_armed ||
	    ns_dispatch_68k_observers_armed() || jit_input_edge_trace_enabled())
		return false;
#if !defined(PPC_JIT_STANDALONE_HARNESS)
	/* #1621 S1a is NOT excluded: Coherent Memory arms it for the whole boot and ROM PCs are
	 * never in its low range [0, s1::LOW_END).  Its activation flush is requested through
	 * ns_jit_flush_latch_request, whose wake bit stays set until the depth-1 flush, so the
	 * probe misses (reason flush) until then. */
	if (ns_m18_vm_shadow_active_flag != 0 || MachineProfileIsNewClassic())
		return false;
	/* RAM source under XLATE: see "RAM SOURCES UNDER XLATE" above.  Admitted only when the whole
	 * probe target range [0x50000000, 0x50000000 + span) lies inside the "rom-area" aperture
	 * as registered (ns_xlate_rom_area_base/size, written by ns_xlate_try_arm from the values it
	 * registered, so the two cannot drift), because only inside it is a ROM PC's dispatch
	 * PC-keyed whatever the source.  Does NOT establish anything for a RAM or arena TARGET:
	 * the emitted range test still sends every target outside the span to today's exit. */
	if (s_xl_jit_emit && ns_xl_is_ram_pc(pc)) {
		const uint64_t ap_lo = ns_xlate_rom_area_base;
		const uint64_t ap_end = ap_lo + ns_xlate_rom_area_size;
		const bool in_aperture = ns_xlate_rom_area_size != 0 && ap_lo <= 0x50000000ull &&
		                         0x50000000ull + span <= ap_end;
		if (!in_aperture || !jit_indirect_lookup_ram_src_enabled()) {
			++s_ilk_refused_xl_ram;
			return false;
		}
	}
#endif
	return true;
}
static inline uint64_t jit_ilk_arena_hits_total(void)
{
	return s_direct_arena_block.hits + s_direct_arena_chain_block.hits;
}
static inline uint64_t jit_ilk_arena_bcctr_hits_total(void)
{
	return s_direct_arena_block.bcctr_hits + s_direct_arena_chain_block.bcctr_hits;
}
static inline bool jit_indirect_lookup_arena_flat_enabled(void)
{
	if (__builtin_expect(s_ilk_arena_flat_enabled < 0, 0)) {
		const char *e = getenv("NS_JIT_JUMP_CACHE_ARENA_FLAT");
		s_ilk_arena_flat_enabled = (e && *e) ? (strcmp(e, "0") != 0) : JIT_JUMP_CACHE_ARENA_FLAT_DEFAULT;
		fprintf(stderr, "[JIT-ILOOKUP-ARENA] arena_flat=%d (NS_JIT_JUMP_CACHE_ARENA_FLAT, #3493 Step 1; %s)\n",
		        s_ilk_arena_flat_enabled, (e && *e) ? "env" : "default");
	}
	return s_ilk_arena_flat_enabled == 1;
}
static inline bool jit_indirect_lookup_arena_enabled(void)
{
	if (__builtin_expect(s_ilk_arena_enabled < 0, 0)) {
		const char *e = getenv("NS_JIT_JUMP_CACHE_ARENA");
		s_ilk_arena_enabled = JIT_JUMP_CACHE_ARENA_DEFAULT;
		if (e && strcmp(e, "1") == 0)
			s_ilk_arena_enabled = 1;
		else if (e && strcmp(e, "0") == 0)
			s_ilk_arena_enabled = 0;
		else if (e && *e)
			fprintf(stderr, "[JIT-ILOOKUP-ARENA] ignoring NS_JIT_JUMP_CACHE_ARENA='%s' (expected 0 or 1; "
			        "default %d)\n", e, JIT_JUMP_CACHE_ARENA_DEFAULT);
		fprintf(stderr, "[JIT-ILOOKUP-ARENA] arena=%d (NS_JIT_JUMP_CACHE_ARENA, #2927 C4 stage 3b: taken "
		        "bclr arena->arena inline lookup; 1 = on, 0 = off; NS_JIT_JUMP_CACHE=0 also turns it off)\n",
		        s_ilk_arena_enabled);
	}
	return s_ilk_arena_enabled == 1;
}
static inline bool jit_indirect_lookup_arena_bcctr_enabled(void)
{
	if (__builtin_expect(s_ilk_arena_bcctr_enabled < 0, 0)) {
		const char *e = getenv("NS_JIT_JUMP_CACHE_ARENA_BCCTR");
		s_ilk_arena_bcctr_enabled = JIT_JUMP_CACHE_ARENA_BCCTR_DEFAULT;
		if (e && strcmp(e, "1") == 0)
			s_ilk_arena_bcctr_enabled = 1;
		else if (e && strcmp(e, "0") == 0)
			s_ilk_arena_bcctr_enabled = 0;
		else if (e && *e)
			fprintf(stderr, "[JIT-ILOOKUP-ARENA] ignoring NS_JIT_JUMP_CACHE_ARENA_BCCTR='%s' (expected 0 or 1; "
			        "default %d)\n", e, JIT_JUMP_CACHE_ARENA_BCCTR_DEFAULT);
		fprintf(stderr, "[JIT-ILOOKUP-ARENA] arena_bcctr=%d (NS_JIT_JUMP_CACHE_ARENA_BCCTR, #2927 C4 stage 3c: "
		        "taken even-CTR bcctr arena->arena inline lookup; 1 = on, 0 = off; NS_JIT_JUMP_CACHE_ARENA=0 "
		        "or NS_JIT_JUMP_CACHE=0 also turns it off)\n", s_ilk_arena_bcctr_enabled);
	}
	return s_ilk_arena_bcctr_enabled == 1;
}
static inline bool jit_ilk_in_arena(uint32_t pc) { return pc >= 0x68000000u && pc < 0x68100000u; }
static inline bool jit_indirect_lookup_arena_site_ok(uint32_t pc, bool site_observed, bool bcctr = false)
{
	int why = -1;
	if (!jit_indirect_lookup_enabled() || !jit_indirect_lookup_arena_enabled() ||
	    (bcctr && !jit_indirect_lookup_arena_bcctr_enabled()))
		why = JIT_ILK_AREFUSE_SWITCH;
	else if (!jit_compile_chaining_allowed() || jit_chain_runtime_disabled())
		why = JIT_ILK_AREFUSE_NO_CHAIN;
	else if (ns_icount_verify())
		why = JIT_ILK_AREFUSE_ICOUNT_VERIFY;
	else if (jit_chain_break_armed || jit_vm_activation_boundaries_armed ||
	         ns_dispatch_68k_observers_armed() || jit_input_edge_trace_enabled())
		why = JIT_ILK_AREFUSE_DISPATCH_OBSERVER;
	else if (site_observed)
		why = JIT_ILK_AREFUSE_SITE_OBSERVER;
	else if (jit_arena_pin_gprs_enabled() &&
	         (jit_pc_is_phase_auto_site(pc) || jit_pc_is_phase_auto_site(chain_site_compile_owner_pc)))
		why = JIT_ILK_AREFUSE_SITE_OBSERVER;
#if !defined(PPC_JIT_STANDALONE_HARNESS)
	else if (ns_m18_vm_shadow_active_flag != 0)
		why = JIT_ILK_AREFUSE_VM_SHADOW;
	else if (MachineProfileIsNewClassic())
		why = JIT_ILK_AREFUSE_NEWCLASSIC;
#endif
	else if (!jit_ilk_in_arena(pc) || ns_m18_natmem_emu_base == 0 || !jit_pc_in_arena_emulator(pc))
		why = JIT_ILK_AREFUSE_NOT_HEAVY;
#if !defined(PPC_JIT_STANDALONE_HARNESS)
#endif
	if (why >= 0) {
		++(bcctr ? s_ilk_arena_bcctr_refused : s_ilk_arena_refused)[why];
		return false;
	}
	return true;
}
static inline int jit_indirect_lookup_bclr_kind(uint32_t pc, bool site_observed)
{
	if (jit_ilk_in_arena(pc))
		return jit_indirect_lookup_arena_site_ok(pc, site_observed) ? JIT_ILK_ARENA : JIT_ILK_NONE;
	return (jit_indirect_lookup_site_ok(pc) && !site_observed) ? JIT_ILK_ROM : JIT_ILK_NONE;
}
static inline int jit_indirect_lookup_bcctr_kind(uint32_t pc, bool site_observed)
{
	if (jit_ilk_in_arena(pc))
		return jit_indirect_lookup_arena_site_ok(pc, site_observed, true) ? JIT_ILK_ARENA : JIT_ILK_NONE;
	return (!site_observed && jit_indirect_lookup_site_ok(pc)) ? JIT_ILK_ROM : JIT_ILK_NONE;
}
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
static inline bool jit_indirect_lookup_ram_flat_enabled(void)
{
	if (__builtin_expect(s_ilk_ram_flat_enabled < 0, 0)) {
		const char *e = getenv("NS_JIT_JUMP_CACHE_RAM_FLAT");
		s_ilk_ram_flat_enabled = (e && *e) ? (strcmp(e, "0") != 0) : JIT_JUMP_CACHE_RAM_FLAT_DEFAULT;
		fprintf(stderr, "[JIT-ILOOKUP-RAM] ram_flat=%d (NS_JIT_JUMP_CACHE_RAM_FLAT, #36; %s)\n",
		        s_ilk_ram_flat_enabled, (e && *e) ? "env" : "default");
	}
	return s_ilk_ram_flat_enabled == 1;
}

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
#if !(defined(SHEEPSHAVER))
static inline int ns_nk_copy_access_requested_latched(void) { return 0; }   /* active() is false too */

#endif

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
static inline bool jit_ilk_ram_nk_copy_refused(void)
{
	if (s_ilk_ram_nk_copy < 0)
		s_ilk_ram_nk_copy = ns_nk_copy_access_requested_latched() ? 1 : 0;
	if (s_ilk_ram_test_drop == JIT_ILK_RAM_MUT_NK_COPY)
		return false;   /* fixture mutation control only: the refusal removed */
	return s_ilk_ram_nk_copy == 1;
}

#endif
static inline bool jit_ras_census_enabled(void)
{
	if (__builtin_expect(s_ras_census_enabled < 0, 0)) {
		const char *e = getenv("NS_JIT_RAS_CENSUS");
		s_ras_census_enabled = (e && strcmp(e, "1") == 0) ? 1 : 0;
		if (s_ras_census_enabled)
			fprintf(stderr, "[JIT-RAS-CENSUS] ARMED (NS_JIT_RAS_CENSUS=1)\n");
	}
	return s_ras_census_enabled == 1;
}
#if (defined(SHEEPSHAVER) && !defined(PPC_JIT_STANDALONE_HARNESS))
static inline bool jit_host_ras_enabled(void)
{
	if (__builtin_expect(s_host_ras_enabled < 0, 0)) {
		const char *e = getenv("NS_JIT_HOST_RAS");
		s_host_ras_enabled = (e && *e) ? (strcmp(e, "0") != 0 ? 1 : 0) : JIT_HOST_RAS_DEFAULT;
		fprintf(stderr, "[JIT-HOST-RAS] armed=%d (NS_JIT_HOST_RAS, #36 GO #3; %s)\n",
		        s_host_ras_enabled, (e && *e) ? "env" : "default");
	}
	return s_host_ras_enabled == 1;
}

#endif
#if (defined(SHEEPSHAVER) && !defined(PPC_JIT_STANDALONE_HARNESS))
static inline bool jit_host_ras_common_ok(uint32_t pc)
{
	if (!jit_host_ras_enabled() || !jit_compile_chaining_allowed() ||
	    jit_chain_runtime_disabled() || ns_icount_verify())
		return false;
	if (jit_pc_in_dr_emulator(pc) || jit_pc_in_arena_emulator(pc) ||
	    (pc >= 0x68000000u && pc < 0x68100000u))
		return false;
	if (jit_chain_break_armed || jit_vm_activation_boundaries_armed ||
	    ns_dispatch_68k_observers_armed() || jit_input_edge_trace_enabled())
		return false;
	if (ns_m18_vm_shadow_active_flag != 0 || MachineProfileIsNewClassic() ||
	    jit_ilk_ram_nk_copy_refused())
		return false;
	return true;
}

#endif
#if (defined(SHEEPSHAVER) && !defined(PPC_JIT_STANDALONE_HARNESS))
static inline bool jit_host_ras_bl_ok(uint32_t pc, uint32_t target)
{
	if (!jit_host_ras_common_ok(pc))
		return false;
	if (target == pc + 4u)
		return false; /* exclude PIC LR-grab (bl .+4) */
	if (jit_pc_in_dr_emulator(target) || jit_pc_in_arena_emulator(target) ||
	    (target >= 0x68000000u && target < 0x68100000u))
		return false;
	if (passive_native_emission.active)
		return false;
	const uint32_t ret_pc = pc + 4u;
	if (jit_chain_break_target(target) || jit_chain_break_target(ret_pc) ||
	    jit_retry_tail_target(target) || jit_retry_tail_target(ret_pc) ||
	    jit_retry_sc_incoming_target(target) || jit_retry_sc_incoming_target(ret_pc))
		return false;
	if (jit_chain_refuse_skip_poll_cycle(chain_site_compile_owner_pc, target))
		return false;
	if (__builtin_expect(ns_s1_jit_mode != 0, 0) &&
	    (s1::chain_forbidden(chain_site_compile_owner_pc, target) ||
	     s1::chain_forbidden(chain_site_compile_owner_pc, ret_pc)))
		return false;
	if (__builtin_expect(s_xl_jit_emit, false)) {
		if (ns_xl_is_ram_pc(pc)) {
			/* Caller continuation ret_pc must share the caller's 4 KiB page and xl_key. */
			if (s_xl_compile_key == 0xffffffffu ||
			    (chain_site_compile_owner_pc & 0xfffff000u) != (ret_pc & 0xfffff000u))
				return false;
		}
		/* Reject cross-realm RAM<->ROM bl under XLATE (cannot direct-chain). */
		const bool both_rom = (!ns_xl_is_ram_pc(chain_site_compile_owner_pc) &&
		                       !ns_xl_is_ram_pc(target));
		const bool same_ram_pg = (ns_xl_is_ram_pc(chain_site_compile_owner_pc) &&
		                          ns_xl_is_ram_pc(target) &&
		                          (chain_site_compile_owner_pc & 0xfffff000u) == (target & 0xfffff000u));
		const uint8_t cross_k = ns_xl_cross_guard_kind(chain_site_compile_owner_pc, target);
		if (!both_rom && !same_ram_pg && cross_k == 0)
			return false;
	}
	return true;
}

#endif
#if (defined(SHEEPSHAVER) && !defined(PPC_JIT_STANDALONE_HARNESS))
static inline bool jit_host_ras_blr_ok(uint32_t pc, bool site_observer)
{
	if (site_observer)
		return false;
	return jit_host_ras_common_ok(pc);
}

#endif
#if !((defined(SHEEPSHAVER) && !defined(PPC_JIT_STANDALONE_HARNESS)))
static inline bool jit_host_ras_enabled(void) { return false; }

#endif
#if !((defined(SHEEPSHAVER) && !defined(PPC_JIT_STANDALONE_HARNESS)))
static inline bool jit_host_ras_bl_ok(uint32_t, uint32_t) { return false; }

#endif
#if !((defined(SHEEPSHAVER) && !defined(PPC_JIT_STANDALONE_HARNESS)))
static inline bool jit_host_ras_blr_ok(uint32_t, bool) { return false; }

#endif
static inline bool jit_ool_poll_mm_enabled(void) {
	if (__builtin_expect(s_ool_poll_mm_enabled < 0, 0)) {
		const char *e = getenv("NS_JIT_OOL_POLL_MM");
		s_ool_poll_mm_enabled = (e && *e) ? (strcmp(e, "0") != 0 ? 1 : 0) : JIT_OOL_POLL_MM_DEFAULT;
		fprintf(stderr, "[JIT-OOL-POLL-MM] armed=%d (NS_JIT_OOL_POLL_MM, #36 Item 10.4; %s)\n",
		        s_ool_poll_mm_enabled, (e && *e) ? "env" : "default");
	}
	return s_ool_poll_mm_enabled == 1;
}
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
#if (defined(SHEEPSHAVER))
static inline bool jit_mftb_enabled(void)
{
	if (__builtin_expect(s_jit_mftb < 0, 0)) {
		const char *e = getenv("NS_JIT_MFTB");
		s_jit_mftb = (!e || !*e || strcmp(e, "0") != 0) ? 1 : 0;
	}
	return s_jit_mftb != 0;
}

#endif

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
#if (defined(SHEEPSHAVER))
static inline bool jit_mftb_pair_enabled(void)
{
	if (__builtin_expect(s_jit_mftb_pair < 0, 0)) {
		const char *e = getenv("NS_JIT_MFTB_PAIR");
		s_jit_mftb_pair = (!e || !*e || strcmp(e, "0") != 0) ? 1 : 0;
	}
	return s_jit_mftb_pair != 0;
}

#endif

#endif
static inline bool ns_m18_emulop_bridge_enabled(void) {
	if (__builtin_expect(s_emulop_bridge_state < 0, false)) {
		const char *e = getenv("NS_M18_NO_EMULOP_BRIDGE");
		s_emulop_bridge_state = (e && *e && *e != '0') ? 0 : 1;
		if (s_emulop_bridge_state && !ns_m18_emulop_bridge_recipe(
		        &s_emulop_raise_pc, &s_emulop_loop_top_pc)) {
			s_emulop_bridge_state = 0;
			fprintf(stderr, "[EMULOP-BRIDGE] REFUSED: sealed ROM plan did not "
			        "publish a versioned raise/loop recipe\n");
		} else if (s_emulop_bridge_state)
			fprintf(stderr, "[EMULOP-BRIDGE] armed (intercept F-line EMUL_OPs at 0x%08x; "
			        "resume 0x%08x; opt-out NS_M18_NO_EMULOP_BRIDGE)\n",
			        s_emulop_raise_pc, s_emulop_loop_top_pc);
	}
	return s_emulop_bridge_state != 0;
}
static inline uint8_t jit_cr_stub_reach(const uint32_t *code, const uint32_t *end) {
    if (!code || !end) return JIT_CR_STUB_NEAR;
    bool any_near = false, any_far = false, any_trans = false;
#if !defined(PPC_JIT_STANDALONE_HARNESS)
    auto check = [&](const uint32_t *stub, bool null_is_far) {
        if (!stub) {
            if (null_is_far) any_far = true;
            return;
        }
        /* NEAR requires both code and end inside the 0x07fe0000 margin used by
         * xl_cold_entry_max_bytes() (strictly inside +/-128 MiB B/BL reach).
         * FAR requires both code and end outside +/-0x08000000 so no emitted
         * instruction in [code, end) can take the short B/BL path. Anything in
         * the 128 KiB deadband or straddling +/-128 MiB is TRANSITION. */
        const int64_t o0 = (int64_t)((const uint8_t *)stub - (const uint8_t *)code);
        const int64_t o1 = (int64_t)((const uint8_t *)stub - (const uint8_t *)end);
        const bool is_near =
            o0 >= -(int64_t)0x07fe0000 && o0 < (int64_t)0x07fe0000 &&
            o1 >= -(int64_t)0x07fe0000 && o1 < (int64_t)0x07fe0000;
        const bool is_far =
            (o0 < -(int64_t)0x08000000 || o0 >= (int64_t)0x08000000) &&
            (o1 < -(int64_t)0x08000000 || o1 >= (int64_t)0x08000000);
        if (is_near) any_near = true;
        else if (is_far) any_far = true;
        else any_trans = true;
    };
    check(s_ilk_ram_stub, false);
    check(s_bare_epilogue_stub, false);
#if defined(SHEEPSHAVER)
    check(s_mftb_tramp, false);
#endif
    if (s_xl_jit_emit) {
        check(s_xl_miss_tramp, true);
        check(s_xl_slow_exit_stub, true);
        check(s_xl_legacy_stub, true);
        check(s_xl_ea_wrap_tramp, true);
        check(s_xl_multi_straddle_tramp, true);
    }
#endif
    if (any_trans || (any_near && any_far)) return JIT_CR_STUB_TRANSITION;
    return any_far ? JIT_CR_STUB_FAR : JIT_CR_STUB_NEAR;
}
static inline JitContentReuseRecord *jit_cr_slot(uint32_t pc, uint32_t xl_key = 0xffffffffu) {
    uint32_t h = (pc >> 2);
    if (xl_key != 0xffffffffu)
        h ^= (xl_key * 0x9e3779b1u) >> 12;
    return &jit_cr_table[h & (JIT_CR_TABLE - 1u)];
}
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
static inline bool jit_census_on(void)
{
	if (__builtin_expect(s_jit_census >= 0, 1))
		return s_jit_census == 1;
	const char *e = getenv("NS_JIT_COMPILE_CENSUS");
	s_jit_census = (e && *e && *e != '0') ? 1 : 0;
	if (s_jit_census) {
		if (!s_xl_census) {
			s_xl_census = new std::unordered_map<uint32_t, ns_xl_census_rec>();
			s_xl_census->reserve(1u << 21);
		}
		fprintf(stderr, "[JIT-CENSUS] ARMED scope=legacy-aarch64-jit-compiles report=ready,exit\n");
	}
	return s_jit_census == 1;
}

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
static inline void ns_xl_census_note_invalidated(uint32_t pc)
{
	++s_xl_inval_blocks;
	const unsigned src = g_jit_census_inval_src < JIT_CENSUS_SRC_N ? g_jit_census_inval_src : 0;
	++s_jc_inval_by_src[src];
	if (s_xl_census) {
		auto it = s_xl_census->find(pc);
		if (it != s_xl_census->end())
			it->second.inval = (uint8_t)(1 + src);
	}
}

#endif
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
#if (!defined(PPC_JIT_STANDALONE_HARNESS))
static inline bool seq_span_pc_has_observer(uint32_t pc, uint32_t op)
{
	if (ns_m18_natmem_emu_base != 0) {
		if (pc >= 0x6806d700u && pc < 0x6806d800u &&
		    ns_m18_emulop_bridge_enabled() && pc == s_emulop_raise_pc)
			return true;
		if (pc == NS_M18_DISPATCH_PC || pc == NS_M18_RTS_ENTRY_PC || pc == NS_M18_DISPATCH_TOP_PC)
			return true;
	}
	if (ns_dr_stack_transition_observe_enabled() && ns_dr_stack_transition_is_site(pc))
		return true;
	if (pc >= 0x6806c40cu && pc <= 0x6806e488u && ns_saverec_return_site(pc, op))
		return true;
	if (nsloader::site(pc) || pc == 0x1000400cu || pc == 0x10012128u ||
	    pc == 0x500f4e20u || pc == 0x500f5080u || pc == 0x500f5098u ||
	    pc == 0x3fa47cfcu || pc == 0x3fa47c98u || pc == 0x3fa47ca0u ||
	    pc == 0x3f93e8e0u || pc == 0x3f8b67e4u || pc == 0x3f8b6818u ||
	    pc == 0x3f8b7154u || pc == 0x3f8b72acu || pc == 0x3f8b73d4u)
		return true;
	if (wp4_native_site(pc))
		return true;
	if (s_sfx_queue_probe_enabled && jit_sfx_process_probe_matches_runtime(pc, op))
		return true;
	if (jit_chain_break_target(pc))
		return true;
	return false;
}

#endif

#endif

#endif /* __aarch64__ */
#endif /* PPC_JIT_INTERNAL_H */
