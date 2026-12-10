/* #3040 / #3450 passive Mach suspend cycle sampler for the emulation thread, plus
 * once-a-second per-thread instruction/cycle table and compile-time 68k r24 location spans.
 *
 * WHY (technical): a plain host time profiler cannot name the guest block behind a
 * JIT-arena PC because the code cache is rewritten during the run, nor can it read
 * the live 68k PC (guest r24) without knowing whether register-allocated arena code
 * currently keeps r24 in x21..x28, [x20+96], [x0+96], or gs_regs_ptr->gpr[24].
 * This maintains generation-local block/word/r24-span extents and resolves samples while
 * the emulation thread is Mach-suspended. C++/stub samples walk up to 16 frame records;
 * symbolisation is offline (atos), so nothing allocates, contends on a shared lock, or
 * does I/O while the target is suspended. WHY (plain): measures where the emulation
 * thread actually spends time (arena 68k handlers vs KCall/NK vs PPC OS vs C++), with
 * zero perturbation to FASTPATH or reuse policy.
 *
 * Contract: default OFF. Armed only by NS_GUEST_SAMPLER_DIR=<existing absolute directory>.
 * Arms zero g_dispatch_observe_mask bits ([JIT-FASTPATH] state=LIVE), never refuses
 * NS_JIT_CONTENT_REUSE=1, and emits zero extra ARM64 instructions into JIT blocks.
 * Deliberate limit: when gs_map_lock is held by the compiler at a sample instant, that
 * single sample stays GsGenerated (unresolved); non-arena block samples do not carry
 * 68k r24 span coverage because PPC OS code uses r24 as a general GPR.
 * Origin: exp/3174-cycles-census (816e81bfb) ported onto post-jump-cache main with
 * GsR24Span tracking and schema 4 wire records. */

/* Updated by ppc-cpu.cpp execute() and jit_set_active() alongside s_active_regs.
 * Always defined so PPC_JIT_STANDALONE_HARNESS builds cleanly without ppc-cpu.cpp. */
extern "C" void * volatile gs_regs_ptr = nullptr;

namespace {
/* Compile-time 68k r24 (PPCR_GPR(24) == offset 96) location inside in_arena_emulator blocks. */
#ifndef GS_R24_LOC_DEFINED
#define GS_R24_LOC_DEFINED 1
enum GsR24Loc : uint8_t {
	GS_R24_MEM_X0     = 0,    /* [x0 + 96] in block prologue before mov x20, x0 */
	GS_R24_MEM_X20    = 1,    /* [x20 + 96] when RSTATE == regs_ptr() and r24 is in memory */
	GS_R24_FIXED_REGS = 2,    /* gs_regs_ptr->gpr[24] post-ldp x19,RSTATE and C++/stub frames */
	GS_R24_REG_BASE   = 0x10, /* GS_R24_REG_BASE + host_reg (x21..x28) */
	GS_R24_NONE       = 0xFF
};
#endif

struct GsR24Span {
	uint32_t lo;   /* inclusive byte offset from block code_start */
	uint32_t hi;   /* exclusive byte offset from block code_start */
	uint8_t  loc;  /* GsR24Loc */
	uint8_t  pad[3];
};
static_assert(sizeof(GsR24Span) == 12, "r24 span wire layout");

static int gs_armed_state = -1;            /* -1 unknown, 0 off, 1 armed */
static bool gs_r24_test_capture = false;   /* selftest-only capture with sampler dir unset */
static bool gs_r24_block_active = false;
static const uint32_t *gs_r24_code_start = nullptr;
static uint32_t gs_r24_open_off = 0;
static uint8_t gs_r24_cur_loc = GS_R24_NONE;
static int gs_r24_pending_reg = -1;
static std::vector<GsR24Span> gs_r24_tmp_spans;
static std::vector<GsR24Span> gs_r24_last_spans;
static uint32_t gs_r24_last_code_bytes = 0;
static uint64_t gs_dropped_spans = 0, gs_bad_spans = 0;

static bool gs_armed();

static void gs_r24_block_abort(void)
{
	gs_r24_block_active = false;
	gs_r24_code_start = nullptr;
	gs_r24_open_off = 0;
	gs_r24_cur_loc = GS_R24_NONE;
	gs_r24_pending_reg = -1;
	gs_r24_tmp_spans.clear();
}

static void gs_r24_block_begin(const uint32_t *code_start, bool in_arena)
{
	gs_r24_block_abort();
	if (!in_arena || (!gs_armed() && !gs_r24_test_capture))
		return;
	gs_r24_block_active = true;
	gs_r24_code_start = code_start;
	gs_r24_open_off = 0;
	gs_r24_cur_loc = GS_R24_MEM_X0;
	gs_r24_pending_reg = -1;
}

static void gs_r24_set(uint8_t new_loc)
{
	if (__builtin_expect(!gs_r24_block_active, 1))
		return;
	const uint32_t off = (uint32_t)((uintptr_t)jit_code_ptr - (uintptr_t)gs_r24_code_start);
	if (new_loc == gs_r24_cur_loc)
		return;
	if (off == gs_r24_open_off) {
		/* Zero instructions elapsed in gs_r24_cur_loc (e.g. clean ra_flush_all()
		 * followed immediately by another transition); update in place and coalesce
		 * if returning to the preceding span's location so [lo, hi) never overlaps. */
		gs_r24_cur_loc = new_loc;
		if (!gs_r24_tmp_spans.empty() && gs_r24_tmp_spans.back().loc == new_loc &&
		    gs_r24_tmp_spans.back().hi == off) {
			gs_r24_open_off = gs_r24_tmp_spans.back().lo;
			gs_r24_tmp_spans.pop_back();
		}
		return;
	}
	if (off > gs_r24_open_off) {
		gs_r24_tmp_spans.push_back({gs_r24_open_off, off, gs_r24_cur_loc, {0, 0, 0}});
		gs_r24_open_off = off;
		gs_r24_cur_loc = new_loc;
	}
}

static void gs_r24_note_evict(int ppc_reg)
{
	if (__builtin_expect(!gs_r24_block_active, 1))
		return;
	if (ppc_reg == 24) {
		/* Cancel any mid-instruction store promotion: register pressure evicted r24
		 * back to [x20+96] before insn_code_end. */
		gs_r24_pending_reg = -1;
		gs_r24_set(GS_R24_MEM_X20);
	}
}

static void gs_r24_note_load(int ppc_reg, int host_reg)
{
	if (__builtin_expect(!gs_r24_block_active, 1))
		return;
	if (ppc_reg == 24 && host_reg >= 21 && host_reg <= 28)
		gs_r24_set((uint8_t)(GS_R24_REG_BASE + host_reg));
}

static void gs_r24_note_store(int ppc_reg, int host_reg)
{
	if (__builtin_expect(!gs_r24_block_active, 1))
		return;
	if (ppc_reg == 24 && host_reg >= 21 && host_reg <= 28) {
		const uint8_t target = (uint8_t)(GS_R24_REG_BASE + host_reg);
		if (gs_r24_cur_loc != target)
			gs_r24_pending_reg = host_reg;
	}
}

static void gs_r24_note_flush_all(void)
{
	if (__builtin_expect(!gs_r24_block_active, 1))
		return;
	gs_r24_pending_reg = -1;
	if (gs_r24_cur_loc >= GS_R24_REG_BASE)
		gs_r24_set(GS_R24_MEM_X20);
}

static void gs_r24_note_reset(void)
{
	if (__builtin_expect(!gs_r24_block_active, 1))
		return;
	gs_r24_pending_reg = -1;
}

static void gs_r24_commit_insn(void)
{
	if (__builtin_expect(!gs_r24_block_active, 1))
		return;
	if (gs_r24_pending_reg >= 21 && gs_r24_pending_reg <= 28) {
		gs_r24_set((uint8_t)(GS_R24_REG_BASE + gs_r24_pending_reg));
		gs_r24_pending_reg = -1;
	}
}

static uint8_t gs_r24_save(void)
{
	return gs_r24_block_active ? gs_r24_cur_loc : GS_R24_NONE;
}

static void gs_r24_restore(uint8_t saved_loc)
{
	if (__builtin_expect(!gs_r24_block_active, 1))
		return;
	if (saved_loc != GS_R24_NONE)
		gs_r24_set(saved_loc);
}

static void gs_r24_block_finish(const uint32_t *code_end)
{
	if (!gs_r24_block_active)
		return;
	const uint32_t total = (uint32_t)((uintptr_t)code_end - (uintptr_t)gs_r24_code_start);
	if (total > gs_r24_open_off && gs_r24_cur_loc != GS_R24_NONE) {
		gs_r24_tmp_spans.push_back({gs_r24_open_off, total, gs_r24_cur_loc, {0, 0, 0}});
	}
	gs_r24_last_spans = gs_r24_tmp_spans;
	gs_r24_last_code_bytes = total;
	gs_r24_block_abort();
}

static bool gs_r24_spans_valid(const GsR24Span *spans, size_t n, uint32_t code_bytes)
{
	if (n == 0 || code_bytes == 0)
		return false;
	if (spans[0].lo != 0 || spans[n - 1].hi != code_bytes)
		return false;
	for (size_t i = 0; i < n; ++i) {
		if (spans[i].lo >= spans[i].hi)
			return false;
		if (i > 0 && spans[i - 1].hi != spans[i].lo)
			return false;
		const uint8_t loc = spans[i].loc;
		const bool valid_loc = (loc == GS_R24_MEM_X0 || loc == GS_R24_MEM_X20 ||
		                        loc == GS_R24_FIXED_REGS ||
		                        (loc >= GS_R24_REG_BASE + 21 && loc <= GS_R24_REG_BASE + 28));
		if (!valid_loc)
			return false;
	}
	return true;
}
} // namespace

#if defined(__APPLE__) && defined(__aarch64__) && !defined(PPC_JIT_STANDALONE_HARNESS)
#include <dlfcn.h>
#include <inttypes.h>
#include <libproc.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <pthread.h>
#include <ptrauth.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

namespace {
/* Private libproc flavour (xnu bsd/sys/proc_info_private.h): per-thread
 * instructions and cycles, one record per CPU perf level. Verified on Apple
 * Silicon host (returns 88 bytes, two perf levels). */
static constexpr int GsPidThreadCounts = 34;
struct GsThreadCountsData { uint64_t instr, cycles, user_mach, system_mach, energy_nj; };
struct GsThreadCounts { uint16_t len, r0; uint32_t r1; GsThreadCountsData d[2]; };

struct GsExtent { uint32_t lo, hi, pc, first_word, last_word, first_span, last_span; };
static_assert(sizeof(GsExtent) == 28, "extent table entry layout");
struct GsWord { uint32_t lo, hi, pc, opcode; };
static constexpr unsigned GsFrames = 16;
struct GsRow {
	uint64_t begin_ns, end_ns, suspend_ns, cpu_us, host_pc, lr, generation;
	uint64_t frames[GsFrames];
	uint32_t serial, state, flags, block_pc, instruction_pc, opcode, frame_count, frame_status;
	uint32_t r24;
	uint8_t  r24_loc, r24_status;
	uint16_t pad_r24;
};
static_assert(sizeof(GsRow) == 224, "cycle sampler schema 4 wire layout");
struct GsThreadRow { uint64_t ns, tid, instr0, cycles0, instr1, cycles1, user_mach, system_mach; };
static_assert(sizeof(GsThreadRow) == 64, "thread table wire layout");
struct GsThreadName { uint64_t tid; char name[64]; };

/* Extent kinds stored in GsExtent.pc for non-block code. */
static constexpr uint32_t GsStubMmioThunk = 0xFFFFFF01u, GsStubRamTarget = 0xFFFFFF02u;
static constexpr unsigned GsRowLimit = 200000, GsThreadRowLimit = 120000, GsNameLimit = 512;
/* #3762: 256 MiB VM-off JIT cache with block-slot reuse (jit_bc_insert) exceeded 262,144
 * extents before epoch rewind in #3220 copy-phase captures (dropped_blocks=3276, 4993 while
 * dropped_words=0, dropped_spans=0). Raising GsBlockLimit to 524,288 reserves ~14.0 MiB
 * (524288 * 28 B) via MAP_ANON|MAP_PRIVATE. Deliberate bound: GsWordLimit/GsSpanLimit stay
 * 4,194,304, and epochs emitting >524,288 extents without a reset still drop surplus blocks. */
static constexpr unsigned GsBlockLimit = 524288, GsWordLimit = 4194304, GsSpanLimit = 4194304;
static_assert(GsBlockLimit > 262144u, "GsBlockLimit must accommodate >262144 extents per epoch");
enum { GsGenerated = 1, GsBlock = 2, GsInstruction = 4, GsReadFailed = 8,
       GsMmioThunk = 16, GsRamStub = 32, GsSuspended = 64, GsR24Valid = 128 };
enum { GsNoStack = 0, GsStackEnded = 1, GsStackLimited = 2, GsBadFrame = 3, GsFrameReadFailed = 4 };
enum {
	GsR24None = 0,
	GsR24OkArenaReg = 1,
	GsR24OkArenaMemX20 = 2,
	GsR24OkArenaMemX0 = 3,
	GsR24OkArenaFixed = 4,
	GsR24OkNonArenaFixed = 5,
	GsR24ReadFailed = 6,
	GsR24NoSpan = 7,
	GsR24NullRegsPtr = 8,
	GsR24UnresolvedGen = 9
};

static char gs_dir[400];
static GsRow *gs_rows;
static GsThreadRow *gs_trows;
static GsThreadName gs_names[GsNameLimit];
static unsigned gs_nrows, gs_ntrows, gs_nnames;
static GsExtent *gs_blocks;
static constexpr unsigned GsStubLimit = 64;
static GsExtent gs_stubs[GsStubLimit];
static unsigned gs_nr_stubs;
static GsWord *gs_words;
static GsR24Span *gs_spans;
static unsigned gs_nr_blocks, gs_nr_words, gs_nr_spans, gs_reset_count;
static uint64_t gs_dropped_blocks, gs_dropped_words, gs_stub_notes;
static std::mutex gs_map_lock;
static uintptr_t gs_base;
static uintptr_t gs_stack_low, gs_stack_high;
static uint64_t gs_thread_id;
static thread_t gs_target;
static pthread_t gs_worker;
static std::atomic<bool> gs_stop{false};
static bool gs_started, gs_failed;

static bool gs_armed()
{
	if (gs_armed_state >= 0) return gs_armed_state == 1;
	gs_armed_state = 0;
	const char *d = getenv("NS_GUEST_SAMPLER_DIR");
	struct stat st;
	if (!d || d[0] != '/' || strlen(d) >= sizeof(gs_dir) - 64 || stat(d, &st) != 0 || !S_ISDIR(st.st_mode))
		return false;
	strcpy(gs_dir, d);
	const size_t block_bytes = sizeof(GsExtent) * GsBlockLimit;
	const size_t word_bytes = sizeof(GsWord) * GsWordLimit;
	const size_t span_bytes = sizeof(GsR24Span) * GsSpanLimit;
	void *b = mmap(nullptr, block_bytes, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
	void *w = mmap(nullptr, word_bytes, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
	void *s = mmap(nullptr, span_bytes, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
	void *r = mmap(nullptr, sizeof(GsRow) * GsRowLimit, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
	void *t = mmap(nullptr, sizeof(GsThreadRow) * GsThreadRowLimit, PROT_READ | PROT_WRITE,
	               MAP_ANON | MAP_PRIVATE, -1, 0);
	if (b == MAP_FAILED || w == MAP_FAILED || s == MAP_FAILED || r == MAP_FAILED || t == MAP_FAILED) {
		if (b != MAP_FAILED) munmap(b, block_bytes);
		if (w != MAP_FAILED) munmap(w, word_bytes);
		if (s != MAP_FAILED) munmap(s, span_bytes);
		if (r != MAP_FAILED) munmap(r, sizeof(GsRow) * GsRowLimit);
		if (t != MAP_FAILED) munmap(t, sizeof(GsThreadRow) * GsThreadRowLimit);
		fprintf(stderr, "[CYCLE-SAMPLER] refused: mmap failed\n");
		return false;
	}
	gs_blocks = (GsExtent *)b;
	gs_words = (GsWord *)w;
	gs_spans = (GsR24Span *)s;
	gs_rows = (GsRow *)r;
	gs_trows = (GsThreadRow *)t;
	gs_armed_state = 1;
	return true;
}

/* Called with the cache base already reset; extents before the base are dropped. */
static void guest_probe_rewind()
{
	if (gs_armed_state != 1) return;
	std::lock_guard<std::mutex> lock(gs_map_lock);
	++gs_reset_count;
	gs_nr_blocks = gs_nr_stubs = gs_nr_words = gs_nr_spans = 0;
}

static void gs_add_extent(uint32_t lo, uint32_t hi, uint32_t pc)
{
	if (lo >= hi || gs_nr_blocks == GsBlockLimit ||
	    (gs_nr_blocks && lo < gs_blocks[gs_nr_blocks - 1].hi)) {
		++gs_dropped_blocks;
		return;
	}
	gs_blocks[gs_nr_blocks++] = {lo, hi, pc, gs_nr_words, gs_nr_words, gs_nr_spans, gs_nr_spans};
}

static void guest_probe_note_stub(const uint32_t *begin, const uint32_t *end, uint32_t kind)
{
	if (!gs_armed() || !jit_cache_base) return;
	std::lock_guard<std::mutex> lock(gs_map_lock);
	const uintptr_t base = uintptr_t(jit_cache_base);
	if (uintptr_t(begin) < base || uintptr_t(end) > base + jit_cache_size) return;
	const uint32_t lo = uint32_t(uintptr_t(begin) - base);
	const uint32_t hi = uint32_t(uintptr_t(end) - base);
	if (lo >= hi) return;
	++gs_stub_notes;
	/* Keep stubs separate from gs_blocks so midpoint-island stubs (>128 MiB
	 * caches) do not break gs_blocks monotonicity and drop lower-half blocks. */
	if (gs_nr_stubs < GsStubLimit)
		gs_stubs[gs_nr_stubs++] = {lo, hi, kind, 0, 0, 0, 0};
}

static void guest_probe_publish(uint32_t *begin, uint32_t *end, uint32_t pc)
{
	const size_t nspans = gs_r24_last_spans.size();
	const uint32_t span_bytes = gs_r24_last_code_bytes;
	if (gs_armed_state != 1) return;
	std::lock_guard<std::mutex> lock(gs_map_lock);
	const uintptr_t base = uintptr_t(jit_cache_base);
	const auto lo = uintptr_t(begin) - base;
	const auto hi = uintptr_t(end) - base;
	if (hi > jit_cache_size || hi > UINT32_MAX) { ++gs_dropped_blocks; return; }
	const unsigned before = gs_nr_blocks;
	gs_add_extent(uint32_t(lo), uint32_t(hi), pc);
	if (gs_nr_blocks == before) return;
	auto &block = gs_blocks[gs_nr_blocks - 1];
	uint32_t last = block.lo;
	for (int i = 0; i < insn_count; ++i) {
		const auto from = uintptr_t(insn_code_offset[i]) - base;
		const auto to = uintptr_t(insn_code_end[i]) - base;
		if (from == to) continue;
		if (from < last || to <= from || to > hi || gs_nr_words == GsWordLimit) {
			++gs_dropped_words;
			continue;
		}
		gs_words[gs_nr_words++] = {uint32_t(from), uint32_t(to), insn_ppc_pc[i], insn_source_op[i]};
		last = uint32_t(to);
	}
	block.last_word = gs_nr_words;
	if (pc >= 0x68000000u && pc < 0x68100000u && nspans > 0) {
		const uint32_t blk_len = uint32_t(hi - lo);
		if (span_bytes != blk_len || !gs_r24_spans_valid(gs_r24_last_spans.data(), nspans, blk_len)) {
			++gs_bad_spans;
		} else if (gs_nr_spans + nspans > GsSpanLimit) {
			gs_dropped_spans += nspans;
		} else {
			for (size_t i = 0; i < nspans; ++i)
				gs_spans[gs_nr_spans++] = gs_r24_last_spans[i];
			block.last_span = gs_nr_spans;
		}
	}
}

template <typename T>
static const T *gs_find(const T *rows, unsigned first, unsigned past, uint32_t at)
{
	const unsigned begin = first;
	while (first < past) {
		const unsigned middle = first + (past - first) / 2;
		if (rows[middle].lo <= at) first = middle + 1;
		else past = middle;
	}
	return first > begin && at < rows[first - 1].hi ? &rows[first - 1] : nullptr;
}

static bool gs_read_u32(mach_vm_address_t addr, uint32_t &out)
{
	if (!addr || (addr & 3u)) return false;
	mach_vm_size_t copied = 0;
	return mach_vm_read_overwrite(mach_task_self(), addr, sizeof(out),
	                              reinterpret_cast<mach_vm_address_t>(&out), &copied) == KERN_SUCCESS &&
	       copied == sizeof(out);
}

static void gs_resolve(GsRow &row, uint8_t &out_r24_loc, bool &out_has_span)
{
	out_r24_loc = GS_R24_NONE;
	out_has_span = false;
	if (!gs_base || row.host_pc < gs_base || row.host_pc - gs_base >= jit_cache_size)
		return;
	row.flags |= GsGenerated;
	std::unique_lock<std::mutex> lock(gs_map_lock, std::try_to_lock);
	if (!lock) return;
	const uint32_t at = uint32_t(row.host_pc - gs_base);
	for (unsigned i = 0; i < gs_nr_stubs; ++i) {
		if (at >= gs_stubs[i].lo && at < gs_stubs[i].hi) {
			if (gs_stubs[i].pc == GsStubMmioThunk) { row.flags |= GsMmioThunk; return; }
			if (gs_stubs[i].pc == GsStubRamTarget) { row.flags |= GsRamStub; return; }
			row.flags |= GsBlock;
			row.block_pc = gs_stubs[i].pc;
			return;
		}
	}
	const auto *block = gs_find(gs_blocks, 0, gs_nr_blocks, at);
	if (!block) return;
	if (block->pc == GsStubMmioThunk) { row.flags |= GsMmioThunk; return; }
	if (block->pc == GsStubRamTarget) { row.flags |= GsRamStub; return; }
	row.flags |= GsBlock;
	row.block_pc = block->pc;
	const auto *word = gs_find(gs_words, block->first_word, block->last_word, at);
	if (word) {
		row.flags |= GsInstruction;
		row.instruction_pc = word->pc;
		row.opcode = word->opcode;
	}
	if (block->pc >= 0x68000000u && block->pc < 0x68100000u && block->last_span > block->first_span) {
		const uint32_t block_off = at - block->lo;
		const auto *span = gs_find(gs_spans, block->first_span, block->last_span, block_off);
		if (span) {
			out_r24_loc = span->loc;
			out_has_span = true;
		}
	}
}

/* CLOCK_UPTIME_RAW == Python time.monotonic_ns() on macOS: the runner's
 * copyPhase.startHostNs/endHostNs bracket samples directly. */
static uint64_t gs_ns() { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }
static uint64_t gs_us(const time_value_t &v) { return uint64_t(v.seconds) * 1000000u + v.microseconds; }

/* Frame records on the target's own stack only; no symbol lookup while suspended. */
static void gs_stack(GsRow &row, uintptr_t fp)
{
	while (row.frame_count < GsFrames) {
		if (!fp) { row.frame_status = GsStackEnded; return; }
		if ((fp & 15u) || fp < gs_stack_low || fp > gs_stack_high - 2 * sizeof(uint64_t)) {
			row.frame_status = GsBadFrame;
			return;
		}
		uint64_t pair[2];
		mach_vm_size_t copied = 0;
		if (mach_vm_read_overwrite(mach_task_self(), fp, sizeof(pair),
		                           reinterpret_cast<mach_vm_address_t>(pair), &copied) != KERN_SUCCESS ||
		    copied != sizeof(pair)) {
			row.frame_status = GsFrameReadFailed;
			return;
		}
		uintptr_t ret = reinterpret_cast<uintptr_t>(
			ptrauth_strip(reinterpret_cast<void *>(pair[1]), ptrauth_key_return_address));
		if (!ret || (ret & 3u) || (pair[0] && pair[0] <= fp)) { row.frame_status = GsBadFrame; return; }
		row.frames[row.frame_count++] = ret;
		fp = pair[0];
	}
	row.frame_status = GsStackLimited;
}

static void gs_capture_r24(GsRow &row, const arm_thread_state64_t &regs,
                           uint8_t span_loc, bool has_span)
{
	row.r24_loc = GS_R24_NONE;
	const uintptr_t fixed_regs = reinterpret_cast<uintptr_t>(__atomic_load_n(&gs_regs_ptr, __ATOMIC_ACQUIRE));
	const bool is_arena_block = (row.flags & GsBlock) &&
	                            row.block_pc >= 0x68000000u && row.block_pc < 0x68100000u;
	if (is_arena_block) {
		if (!has_span) {
			row.r24_status = GsR24NoSpan;
			return;
		}
		row.r24_loc = span_loc;
		if (span_loc >= GS_R24_REG_BASE) {
			const unsigned host = span_loc - GS_R24_REG_BASE;
			if (host >= 21 && host <= 28) {
				row.r24 = static_cast<uint32_t>(regs.__x[host]);
				row.flags |= GsR24Valid;
				row.r24_status = GsR24OkArenaReg;
			} else {
				row.r24_status = GsR24NoSpan;
			}
			return;
		}
		uint32_t val = 0;
		if (span_loc == GS_R24_MEM_X20) {
			const uint64_t x20 = regs.__x[20];
			if (x20 && gs_read_u32(x20 + 96u, val)) {
				row.r24 = val; row.flags |= GsR24Valid; row.r24_status = GsR24OkArenaMemX20;
			} else {
				row.r24_status = GsR24ReadFailed;
			}
			return;
		}
		if (span_loc == GS_R24_MEM_X0) {
			const uint64_t x0 = regs.__x[0];
			if (x0 && gs_read_u32(x0 + 96u, val)) {
				row.r24 = val; row.flags |= GsR24Valid; row.r24_status = GsR24OkArenaMemX0;
			} else {
				row.r24_status = GsR24ReadFailed;
			}
			return;
		}
		if (span_loc == GS_R24_FIXED_REGS) {
			if (!fixed_regs) {
				row.r24_status = GsR24NullRegsPtr;
			} else if (gs_read_u32(fixed_regs + 96u, val)) {
				row.r24 = val; row.flags |= GsR24Valid; row.r24_status = GsR24OkArenaFixed;
			} else {
				row.r24_status = GsR24ReadFailed;
			}
			return;
		}
		row.r24_status = GsR24NoSpan;
		return;
	}
	if ((row.flags & GsGenerated) && !(row.flags & (GsMmioThunk | GsRamStub | GsBlock))) {
		/* Unresolved generated sample (contended gs_map_lock); register vs memory r24 unknown. */
		row.r24_status = GsR24UnresolvedGen;
		return;
	}
	if (!(row.flags & GsBlock)) {
		/* C++ or stub frame: architectural r24 sits in gs_regs_ptr->gpr[24]. */
		row.r24_loc = GS_R24_FIXED_REGS;
		if (!fixed_regs) {
			row.r24_status = GsR24NullRegsPtr;
			return;
		}
		uint32_t val = 0;
		if (gs_read_u32(fixed_regs + 96u, val)) {
			row.r24 = val; row.flags |= GsR24Valid; row.r24_status = GsR24OkNonArenaFixed;
		} else {
			row.r24_status = GsR24ReadFailed;
		}
	}
}

/* Once a second, outside any suspension: instructions and cycles of every thread. */
static void gs_thread_table()
{
	thread_act_array_t list = nullptr;
	mach_msg_type_number_t n = 0;
	if (task_threads(mach_task_self(), &list, &n) != KERN_SUCCESS) return;
	const uint64_t now = gs_ns();
	for (mach_msg_type_number_t i = 0; i < n; ++i) {
		thread_identifier_info_data_t id{};
		mach_msg_type_number_t c = THREAD_IDENTIFIER_INFO_COUNT;
		if (thread_info(list[i], THREAD_IDENTIFIER_INFO, (thread_info_t)&id, &c) == KERN_SUCCESS &&
		    gs_ntrows < GsThreadRowLimit) {
			GsThreadCounts tc{};
			if (proc_pidinfo(getpid(), GsPidThreadCounts, id.thread_id, &tc, sizeof(tc)) > 0) {
				gs_trows[gs_ntrows++] = {now, id.thread_id, tc.d[0].instr, tc.d[0].cycles,
				                         tc.d[1].instr, tc.d[1].cycles,
				                         tc.d[0].user_mach + tc.d[1].user_mach,
				                         tc.d[0].system_mach + tc.d[1].system_mach};
			}
			bool known = false;
			for (unsigned k = 0; k < gs_nnames; ++k) if (gs_names[k].tid == id.thread_id) { known = true; break; }
			if (!known && gs_nnames < GsNameLimit) {
				thread_extended_info_data_t ext{};
				mach_msg_type_number_t ec = THREAD_EXTENDED_INFO_COUNT;
				gs_names[gs_nnames].tid = id.thread_id;
				if (thread_info(list[i], THREAD_EXTENDED_INFO, (thread_info_t)&ext, &ec) == KERN_SUCCESS)
					snprintf(gs_names[gs_nnames].name, sizeof(gs_names[0].name), "%s", ext.pth_name);
				++gs_nnames;
			}
		}
		mach_port_deallocate(mach_task_self(), list[i]);
	}
	vm_deallocate(mach_task_self(), (vm_address_t)list, n * sizeof(thread_act_t));
}

static void *gs_sample(void *)
{
	uint32_t jitter = 0x6fa96bc1;
	uint64_t next_table = 0;
	while (!gs_stop.load(std::memory_order_relaxed)) {
		const uint64_t now = gs_ns();
		if (now >= next_table) { gs_thread_table(); next_table = now + 1000000000ull; }
		if (gs_nrows == GsRowLimit) { usleep(20000); continue; }
		jitter ^= jitter << 13; jitter ^= jitter >> 17; jitter ^= jitter << 5;
		usleep(2500 + jitter % 2001);
		if (gs_stop.load(std::memory_order_relaxed)) break;
		GsRow row{};
		row.r24_loc = GS_R24_NONE;
		thread_basic_info_data_t info{};
		mach_msg_type_number_t n = THREAD_BASIC_INFO_COUNT;
		row.begin_ns = gs_ns();
		if (thread_info(gs_target, THREAD_BASIC_INFO, (thread_info_t)&info, &n) != KERN_SUCCESS) {
			row.flags = GsReadFailed;
		} else {
			row.cpu_us = gs_us(info.user_time) + gs_us(info.system_time);
			row.state = info.run_state;
			/* All states: a WAITING thread's user state is its syscall stub, or the
			 * faulting instruction while a Mach exception is being served. */
			const uint64_t sb = gs_ns();
			if (thread_suspend(gs_target) != KERN_SUCCESS) {
				row.flags = GsReadFailed;
			} else {
				row.flags |= GsSuspended;
				arm_thread_state64_t regs{};
				mach_msg_type_number_t count = ARM_THREAD_STATE64_COUNT;
				if (thread_get_state(gs_target, ARM_THREAD_STATE64, (thread_state_t)&regs, &count) == KERN_SUCCESS) {
					row.host_pc = uint64_t(reinterpret_cast<uintptr_t>(ptrauth_strip(
						reinterpret_cast<void *>(arm_thread_state64_get_pc(regs)), ptrauth_key_process_independent_code)));
					row.lr = uint64_t(reinterpret_cast<uintptr_t>(ptrauth_strip(
						reinterpret_cast<void *>(arm_thread_state64_get_lr(regs)), ptrauth_key_return_address)));
					row.generation = __atomic_load_n(&jit_cache_flushes, __ATOMIC_ACQUIRE);
					uint8_t span_loc = GS_R24_NONE;
					bool has_span = false;
					gs_resolve(row, span_loc, has_span);
					gs_capture_r24(row, regs, span_loc, has_span);
					if (!(row.flags & GsGenerated) || (row.flags & (GsMmioThunk | GsRamStub)))
						gs_stack(row, arm_thread_state64_get_fp(regs));
				} else {
					row.flags |= GsReadFailed;
				}
				if (thread_resume(gs_target) != KERN_SUCCESS) { gs_failed = true; break; }
				row.suspend_ns = gs_ns() - sb;
			}
		}
		row.end_ns = gs_ns();
		row.serial = gs_nrows + 1;
		gs_rows[gs_nrows++] = row;
	}
	return nullptr;
}

static void gs_field(FILE *dest, const char *text)
{
	if (!text) return;
	for (; *text; ++text) fputc((*text == '\t' || *text == '\r' || *text == '\n') ? '?' : *text, dest);
}

static void guest_probe_close()
{
	gs_stop.store(true, std::memory_order_relaxed);
	if (!gs_started) return;
	pthread_join(gs_worker, nullptr);
	gs_thread_table();   /* final snapshot at exit */
	char path[512];
	const unsigned pid = (unsigned)getpid();
	bool ok = true;
	snprintf(path, sizeof path, "%s/cycle-sampler-%u.bin", gs_dir, pid);
	if (FILE *f = fopen(path, "wbx")) {
		ok &= fwrite(gs_rows, sizeof(GsRow), gs_nrows, f) == gs_nrows;
		ok &= fclose(f) == 0;
	} else ok = false;
	snprintf(path, sizeof path, "%s/cycle-sampler-%u.threads.bin", gs_dir, pid);
	if (FILE *f = fopen(path, "wbx")) {
		ok &= fwrite(gs_trows, sizeof(GsThreadRow), gs_ntrows, f) == gs_ntrows;
		ok &= fclose(f) == 0;
	} else ok = false;
	snprintf(path, sizeof path, "%s/cycle-sampler-%u.meta.tsv", gs_dir, pid);
	if (FILE *f = fopen(path, "wx")) {
		Dl_info self{};
		dladdr(reinterpret_cast<void *>(&guest_probe_close), &self);
		fprintf(f, "key\tvalue\n");
		fprintf(f, "schema\t4\nrow_bytes\t%zu\nthread_row_bytes\t%zu\nframes\t%u\n", sizeof(GsRow),
		        sizeof(GsThreadRow), GsFrames);
		fprintf(f, "emu_thread_id\t%llu\nimage_base\t%016llx\nimage\t", (unsigned long long)gs_thread_id,
		        (unsigned long long)uintptr_t(self.dli_fbase));
		gs_field(f, self.dli_fname);
		fprintf(f, "\njit_base\t%016llx\njit_size\t%zu\nrows\t%u\nthread_rows\t%u\nresets\t%u\n"
		        "spans\t%u\ndropped_blocks\t%llu\ndropped_words\t%llu\ndropped_spans\t%llu\n"
		        "bad_spans\t%llu\nstub_notes\t%llu\nfailed\t%d\n",
		        (unsigned long long)gs_base, jit_cache_size, gs_nrows, gs_ntrows, gs_reset_count,
		        gs_nr_spans, (unsigned long long)gs_dropped_blocks,
		        (unsigned long long)gs_dropped_words, (unsigned long long)gs_dropped_spans,
		        (unsigned long long)gs_bad_spans, (unsigned long long)gs_stub_notes,
		        gs_failed ? 1 : 0);
		for (unsigned k = 0; k < gs_nnames; ++k) {
			fprintf(f, "thread_name.%llu\t", (unsigned long long)gs_names[k].tid);
			gs_field(f, gs_names[k].name);
			fputc('\n', f);
		}
		ok &= fclose(f) == 0;
	} else ok = false;
	/* dladdr symbols for the C addresses (atos offline gives static/inline names). */
	snprintf(path, sizeof path, "%s/cycle-sampler-%u.symbols.tsv", gs_dir, pid);
	if (FILE *f = fopen(path, "wx")) {
		std::vector<uint64_t> a;
		for (unsigned i = 0; i < gs_nrows; ++i) {
			const auto &r = gs_rows[i];
			if (r.host_pc && !(r.flags & GsGenerated)) a.push_back(r.host_pc);
			if (r.lr) a.push_back(r.lr);
			for (unsigned k = 0; k < r.frame_count; ++k) a.push_back(r.frames[k]);
		}
		std::sort(a.begin(), a.end());
		a.erase(std::unique(a.begin(), a.end()), a.end());
		fputs("address\timage_base\tsymbol_base\timage\tsymbol\n", f);
		for (uint64_t x : a) {
			Dl_info d{};
			(void)dladdr(reinterpret_cast<void *>(x), &d);
			fprintf(f, "%016llx\t%016llx\t%016llx\t", (unsigned long long)x,
			        (unsigned long long)uintptr_t(d.dli_fbase), (unsigned long long)uintptr_t(d.dli_saddr));
			gs_field(f, d.dli_fname);
			fputc('\t', f);
			gs_field(f, d.dli_sname);
			fputc('\n', f);
		}
		ok &= fclose(f) == 0;
	} else ok = false;
	fprintf(stderr, "[CYCLE-SAMPLER] terminal schema=4 pid=%u rows=%u thread_rows=%u resets=%u "
	        "spans=%u dropped_blocks=%llu dropped_words=%llu dropped_spans=%llu bad_spans=%llu "
	        "stub_notes=%llu valid=%d\n", pid, gs_nrows, gs_ntrows, gs_reset_count, gs_nr_spans,
	        (unsigned long long)gs_dropped_blocks, (unsigned long long)gs_dropped_words,
	        (unsigned long long)gs_dropped_spans, (unsigned long long)gs_bad_spans,
	        (unsigned long long)gs_stub_notes, ok && !gs_failed);
}

/* First compile, on the emulation thread. */
static void guest_probe_start()
{
	static std::once_flag once;
	std::call_once(once, [] {
		if (!gs_armed()) return;
		const pthread_t self = pthread_self();
		gs_target = pthread_mach_thread_np(self);
		gs_stack_high = uintptr_t(pthread_get_stackaddr_np(self));
		const size_t stack_size = pthread_get_stacksize_np(self);
		if (stack_size < 2 * sizeof(uint64_t) || gs_stack_high <= stack_size) return;
		gs_stack_low = gs_stack_high - stack_size;
		thread_identifier_info_data_t id{};
		mach_msg_type_number_t n = THREAD_IDENTIFIER_INFO_COUNT;
		if (thread_info(gs_target, THREAD_IDENTIFIER_INFO, (thread_info_t)&id, &n) != KERN_SUCCESS || !id.thread_id)
			return;
		gs_thread_id = id.thread_id;
		gs_base = uintptr_t(jit_cache_base);
		if (atexit(guest_probe_close) != 0) return;
		gs_started = pthread_create(&gs_worker, nullptr, gs_sample, nullptr) == 0;
		if (gs_started)
			fprintf(stderr, "[CYCLE-SAMPLER] armed schema=4 pid=%u thread_id=%llu clock=uptime_raw "
			        "period_us=2500-4500 row_bytes=%zu dir=%s\n", (unsigned)getpid(),
			        (unsigned long long)gs_thread_id, sizeof(GsRow), gs_dir);
	});
}
} // namespace
#else
namespace {
static bool gs_armed() { gs_armed_state = 0; return false; }
static void guest_probe_publish(uint32_t *, uint32_t *, uint32_t) {}
static void guest_probe_rewind() {}
static void guest_probe_start() {}
static void guest_probe_note_stub(const uint32_t *, const uint32_t *, uint32_t) {}
} // namespace
#endif
