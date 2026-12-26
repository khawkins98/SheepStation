/* Issue #205 Section 2: Interrupt injection at each permitted AArch64 JIT loop exit
 * with explicit skipped-poll negative controls (clean-room fixture; no guest, ROM,
 * or media; no speed claim).
 *
 * Included by content-reuse-fixture.inc under defined(__aarch64__) &&
 * !defined(PPC_JIT_STANDALONE_HARNESS) and invoked via:
 *   NS_TEST_JIT_CONTENT_REUSE=1 JIT_SELFTEST_IRQ_LOOP_ONLY=1
 *
 * Covers every permitted native JIT loop/cycle exit that polls PPCR_SPCFLAGS:
 *   1. sl-bdnz              counted bdnz self-loop back-edge poll (every 64 iters)
 *   2. sl-bc                conditional bc self-loop back-edge poll + sunk CR mat
 *   3. sl-bdnzc             combined bdnzf self-loop back-edge poll
 *   4. chain-2blk           direct-chained two-block loop B1 <-> B2 entry poll
 *   5. indirect-blr-ras     ROM bl/blr loop via Host RAS + inline lookup poll
 *   6. indirect-fallthrough conditional beqlr not-taken fallthrough poll
 *
 * Explicit negative-control mutants (normal runs leave env var unset):
 *   JIT_SELFTEST_IRQ_LOOP_MUTANT=
 *     skip-poll-sl-bdnz | skip-poll-sl-bc | skip-poll-sl-bdnzc |
 *     skip-poll-chain-2blk | skip-poll-indirect-blr | skip-poll-indirect-ft
 *
 * Each mutant replaces the target exit's emitted `LDR Wt, [RSTATE, #PPCR_SPCFLAGS]`
 * instruction(s) with `MOV Wt, #0`, proving a deliberately skipped poll fails the test.
 */

#if defined(__aarch64__) && !defined(PPC_JIT_STANDALONE_HARNESS)

#include <pthread.h>
#include <sched.h>
#include <time.h>

struct JitIrqLoopRaiserArgs {
	volatile uint32_t *mem_iter_be;
	volatile uint32_t *spcflags_ptr;
	volatile uint32_t *ready_flag;
	volatile uint32_t *stop_flag;
	volatile uint32_t *raised_flag;
	uint32_t flag_bit;
};

static void *jit_irq_loop_spcflag_raiser(void *arg)
{
	JitIrqLoopRaiserArgs *a = static_cast<JitIrqLoopRaiserArgs *>(arg);
	__atomic_store_n(a->ready_flag, 1u, __ATOMIC_RELEASE);
	while (__atomic_load_n(a->stop_flag, __ATOMIC_ACQUIRE) == 0u) {
		if (__atomic_load_n(a->mem_iter_be, __ATOMIC_ACQUIRE) != 0u) {
			__atomic_fetch_or(a->spcflags_ptr, a->flag_bit, __ATOMIC_RELEASE);
			__atomic_store_n(a->raised_flag, 1u, __ATOMIC_RELEASE);
			break;
		}
		sched_yield();
	}
	return NULL;
}

/* Count and optionally neutralize `LDR Wt, [RSTATE, #PPCR_SPCFLAGS]` instructions
 * inside a compiled AArch64 block. When `skip_first` is true, leaves the first
 * match intact (block-entry poll) so self-loop mutants kill ONLY the back-edge poll. */
static unsigned jit_irq_loop_scan_or_patch_polls(const ppc_jit_block &blk,
                                                 bool do_patch,
                                                 bool skip_first)
{
	const uint32_t ldr_spc_base =
		0xB9400000u | ((PPCR_SPCFLAGS / 4u) << 10) | ((uint32_t)RSTATE << 5);
	uint32_t *words = (uint32_t *)blk.code;
	const size_t nwords = blk.code_size / 4u;
	unsigned seen = 0u, patched = 0u;
	for (size_t i = 0; i < nwords; ++i) {
		const uint32_t w = words[i];
		if ((w & 0xFFFFFFE0u) == ldr_spc_base) {
			++seen;
			if (do_patch && (!skip_first || seen > 1u)) {
				const uint32_t rt = w & 31u;
				jit_cache_begin_write();
				words[i] = 0x52800000u | rt; /* MOV Wt, #0 */
				jit_cache_flush(&words[i], sizeof(uint32_t));
				jit_cache_end_write(&words[i], sizeof(uint32_t));
				++patched;
			}
		}
	}
	return do_patch ? patched : seen;
}

static uint32_t jit_irq_read_be32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	       ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

static bool jit_test_irq_loop_exits(uint8_t *ram, size_t size, powerpc_registers *regs)
{
	const uint32_t base = jit_ram_guest_base(ram);
	if (size < 0x00400000u) return false;

	const char *mutant = getenv("JIT_SELFTEST_IRQ_LOOP_MUTANT");
	auto is_mut = [&](const char *name) -> bool {
		return mutant && strcmp(mutant, name) == 0;
	};
	if (mutant && *mutant &&
	    !is_mut("skip-poll-sl-bdnz") &&
	    !is_mut("skip-poll-sl-bc") &&
	    !is_mut("skip-poll-sl-bdnzc") &&
	    !is_mut("skip-poll-chain-2blk") &&
	    !is_mut("skip-poll-indirect-blr") &&
	    !is_mut("skip-poll-indirect-ft")) {
		fprintf(stderr, "[JIT-IRQ-LOOP-SELFTEST] FAIL reason=irq-loop:unknown-mutant:%s\n", mutant);
		return false;
	}

	uint32_t *const raw = (uint32_t *)(void *)regs;
	const uint32_t saved_flags = raw[PPCR_SPCFLAGS / 4];
	const uint32_t saved_rom_base = jit_rom_base;
	const uint32_t saved_rom_size = jit_rom_size;
	const uint8_t *const saved_rom_host = jit_rom_host;
	const int saved_ilk = s_ilk_enabled;
	volatile uint64_t *const obs_mask = const_cast<volatile uint64_t *>(ns_dispatch_observe_mask_addr());
	const uint64_t saved_obs_mask = *obs_mask;
	*obs_mask = 0u;
	s_ilk_enabled = 1;

	auto put_mem = [](uint8_t *buf, uint32_t off, uint32_t w) {
		buf[off + 0] = (uint8_t)(w >> 24);
		buf[off + 1] = (uint8_t)(w >> 16);
		buf[off + 2] = (uint8_t)(w >> 8);
		buf[off + 3] = (uint8_t)w;
	};
	auto put = [&](uint32_t at, uint32_t w) {
		put_mem(ram, at - base, w);
	};
	auto addi = [](uint32_t rd, uint32_t ra, int16_t simm) -> uint32_t {
		return (14u << 26) | (rd << 21) | (ra << 16) | ((uint32_t)(uint16_t)simm);
	};
	auto stw = [](uint32_t rs, uint32_t ra, int16_t d) -> uint32_t {
		return (36u << 26) | (rs << 21) | (ra << 16) | ((uint32_t)(uint16_t)d);
	};
	auto cmpw = [](uint32_t crf, uint32_t ra, uint32_t rb) -> uint32_t {
		return (31u << 26) | (crf << 23) | (ra << 16) | (rb << 11) | (0u << 1);
	};
	auto cmpwi = [](uint32_t crf, uint32_t ra, int16_t simm) -> uint32_t {
		return (11u << 26) | (crf << 23) | (ra << 16) | ((uint32_t)(uint16_t)simm);
	};
	auto bc = [](uint32_t bo, uint32_t bi, int32_t bd) -> uint32_t {
		return (16u << 26) | (bo << 21) | (bi << 16) | ((uint32_t)bd & 0xFFFCu);
	};
	auto b_rel = [](uint32_t from, uint32_t to) -> uint32_t {
		return (18u << 26) | ((to - from) & 0x03FFFFFCu);
	};
	auto bl_rel = [](uint32_t from, uint32_t to) -> uint32_t {
		return (18u << 26) | ((to - from) & 0x03FFFFFCu) | 1u;
	};
	const uint32_t PPC_BLR   = 0x4E800020u;
	const uint32_t PPC_BEQLR = 0x4D820020u; /* bclr 12, 2 (return if CR0.EQ) */

	auto compile = [&](uint32_t at, ppc_jit_block &b) -> bool {
		b = {};
		return ppc_jit_aarch64_compile(at, ram, size, &b) && b.code && b.complete;
	};
	auto require = [](bool ok, const char *why) -> bool {
		if (!ok)
			fprintf(stderr, "[JIT-IRQ-LOOP-SELFTEST] FAIL reason=irq-loop:%s\n", why);
		return ok;
	};

	const uint32_t DATA_PC = base + 0x00340000u;
	uint8_t *const data_host = ram + (DATA_PC - base);
	const uint32_t IRQ_BIT = (1u << 1); /* SPCFLAG_CPU_TRIGGER_INTERRUPT */
	const uint32_t LIMIT   = 0x01000000u; /* ~16.7M iters: completes quickly when poll skipped,
	                                       * wide window for mid-loop IRQ arrival */
	const uint32_t RESUME_ITERS = 5u;

	auto run_with_mid_loop_irq = [&](const ppc_jit_block &entry, uint32_t start_pc,
	                                 bool *raised_out) -> bool {
		put(DATA_PC, 0u);
		raw[PPCR_PC / 4] = start_pc;
		raw[PPCR_SPCFLAGS / 4] = 0u;
		volatile uint32_t ready_flag = 0u;
		volatile uint32_t stop_flag = 0u;
		volatile uint32_t raised_flag = 0u;
		JitIrqLoopRaiserArgs args = {
			(volatile uint32_t *)(void *)data_host,
			(volatile uint32_t *)&raw[PPCR_SPCFLAGS / 4],
			&ready_flag,
			&stop_flag,
			&raised_flag,
			IRQ_BIT
		};
		pthread_t tid;
		if (pthread_create(&tid, NULL, jit_irq_loop_spcflag_raiser, &args) != 0)
			return false;
		/* Wait until raiser is awake so thread-creation latency cannot outrun the loop. */
		while (__atomic_load_n(&ready_flag, __ATOMIC_ACQUIRE) == 0u)
			sched_yield();
		ppc_jit_invoke((ppc_jit_entry_fn)(void *)entry.code, regs);
		__atomic_store_n(&stop_flag, 1u, __ATOMIC_RELEASE);
		pthread_join(tid, NULL);
		*raised_out = (__atomic_load_n(&raised_flag, __ATOMIC_ACQUIRE) != 0u);
		return true;
	};

	bool ok = true;

	/* ---- Exit 1: SL_BDNZ self-loop back-edge poll ---- */
	if (ok) {
		const uint32_t LOOP = base + 0x00350000u;
		const uint32_t EXIT = LOOP + 16u;
		ppc_jit_aarch64_flush();
		put(LOOP + 0u,  addi(4, 4, 1));
		put(LOOP + 4u,  addi(6, 6, 3));
		put(LOOP + 8u,  stw(4, 5, 0));
		put(LOOP + 12u, bc(16u, 0u, -12)); /* bdnz LOOP */

		ppc_jit_block blk = {};
		ok = require(compile(LOOP, blk), "sl-bdnz:compile");
		if (ok) {
			const unsigned polls = jit_irq_loop_scan_or_patch_polls(blk, false, false);
			ok = require(polls >= 2u, "sl-bdnz:expected-entry-and-backedge-polls");
		}
		if (ok && is_mut("skip-poll-sl-bdnz")) {
			const unsigned patched = jit_irq_loop_scan_or_patch_polls(blk, true, true);
			ok = require(patched >= 1u, "sl-bdnz:mutant-patch-failed");
		}
		if (ok) {
			raw[PPCR_GPR(4) / 4] = 0u;
			raw[PPCR_GPR(5) / 4] = DATA_PC;
			raw[PPCR_GPR(6) / 4] = 0u;
			raw[PPCR_CTR / 4]    = LIMIT;
			raw[PPCR_CR / 4]     = 0u;
			bool raised = false;
			ok = require(run_with_mid_loop_irq(blk, LOOP, &raised) && raised, "sl-bdnz:irq-raised");
			const uint32_t r4 = raw[PPCR_GPR(4) / 4];
			const uint32_t r6 = raw[PPCR_GPR(6) / 4];
			const uint32_t ctr = raw[PPCR_CTR / 4];
			const uint32_t pc_out = raw[PPCR_PC / 4];
			const uint32_t mem0 = jit_irq_read_be32(data_host);
			ok = ok && require(pc_out == LOOP && r4 > 0u && r4 < LIMIT, "sl-bdnz:poll-missed");
			ok = ok && require(r4 + ctr == LIMIT && r6 == r4 * 3u && mem0 == r4,
			                   "sl-bdnz:handler-state-coherence");
			if (ok) {
				/* Simulate handler consuming IRQ and clamping CTR to RESUME_ITERS before rfi. */
				raw[PPCR_SPCFLAGS / 4] = 0u;
				raw[PPCR_CTR / 4] = RESUME_ITERS;
				raw[PPCR_PC / 4] = pc_out;
				ppc_jit_invoke((ppc_jit_entry_fn)(void *)blk.code, regs);
				const uint32_t fr4 = raw[PPCR_GPR(4) / 4];
				const uint32_t fr6 = raw[PPCR_GPR(6) / 4];
				const uint32_t fctr = raw[PPCR_CTR / 4];
				const uint32_t fpc = raw[PPCR_PC / 4];
				const uint32_t fmem = jit_irq_read_be32(data_host);
				ok = require(fpc == EXIT && fctr == 0u && fr4 == r4 + RESUME_ITERS &&
				             fr6 == fr4 * 3u && fmem == fr4, "sl-bdnz:post-rfi-return-state");
			}
			if (ok) {
				fprintf(stderr,
				        "[JIT-IRQ-LOOP-SELFTEST] case=sl-bdnz bail_iter=%u bail_ctr=%u "
				        "bail_pc=%08x final_iter=%u PASS\n",
				        r4, ctr, pc_out, raw[PPCR_GPR(4) / 4]);
			}
		}
	}

	/* ---- Exit 2: SL_BC conditional self-loop back-edge poll + sunk CR ---- */
	if (ok) {
		const uint32_t LOOP = base + 0x00351000u;
		const uint32_t EXIT = LOOP + 20u;
		ppc_jit_aarch64_flush();
		put(LOOP + 0u,  addi(4, 4, 1));
		put(LOOP + 4u,  addi(6, 6, 5));
		put(LOOP + 8u,  stw(4, 5, 0));
		put(LOOP + 12u, cmpw(0u, 4u, 7u));
		put(LOOP + 16u, bc(4u, 2u, -16)); /* bne cr0, LOOP */

		ppc_jit_block blk = {};
		ok = require(compile(LOOP, blk), "sl-bc:compile");
		if (ok) {
			const unsigned polls = jit_irq_loop_scan_or_patch_polls(blk, false, false);
			ok = require(polls >= 2u, "sl-bc:expected-entry-and-backedge-polls");
		}
		if (ok && is_mut("skip-poll-sl-bc")) {
			const unsigned patched = jit_irq_loop_scan_or_patch_polls(blk, true, true);
			ok = require(patched >= 1u, "sl-bc:mutant-patch-failed");
		}
		if (ok) {
			raw[PPCR_GPR(4) / 4] = 0u;
			raw[PPCR_GPR(5) / 4] = DATA_PC;
			raw[PPCR_GPR(6) / 4] = 0u;
			raw[PPCR_GPR(7) / 4] = LIMIT;
			raw[PPCR_CR / 4]     = 0x20000000u; /* seed EQ so LT proves CR materialized */
			bool raised = false;
			ok = require(run_with_mid_loop_irq(blk, LOOP, &raised) && raised, "sl-bc:irq-raised");
			const uint32_t r4 = raw[PPCR_GPR(4) / 4];
			const uint32_t r6 = raw[PPCR_GPR(6) / 4];
			const uint32_t cr = raw[PPCR_CR / 4];
			const uint32_t pc_out = raw[PPCR_PC / 4];
			const uint32_t mem0 = jit_irq_read_be32(data_host);
			ok = ok && require(pc_out == LOOP && r4 > 0u && r4 < LIMIT, "sl-bc:poll-missed");
			ok = ok && require(r6 == r4 * 5u && mem0 == r4 && (cr & 0xF0000000u) == 0x80000000u,
			                   "sl-bc:handler-state-and-sunk-cr");
			if (ok) {
				raw[PPCR_SPCFLAGS / 4] = 0u;
				raw[PPCR_GPR(7) / 4] = r4 + RESUME_ITERS;
				raw[PPCR_PC / 4] = pc_out;
				ppc_jit_invoke((ppc_jit_entry_fn)(void *)blk.code, regs);
				const uint32_t fr4 = raw[PPCR_GPR(4) / 4];
				const uint32_t fr6 = raw[PPCR_GPR(6) / 4];
				const uint32_t fcr = raw[PPCR_CR / 4];
				const uint32_t fpc = raw[PPCR_PC / 4];
				const uint32_t fmem = jit_irq_read_be32(data_host);
				ok = require(fpc == EXIT && fr4 == r4 + RESUME_ITERS && fr6 == fr4 * 5u &&
				             fmem == fr4 && (fcr & 0xF0000000u) == 0x20000000u,
				             "sl-bc:post-rfi-return-state");
			}
			if (ok) {
				fprintf(stderr,
				        "[JIT-IRQ-LOOP-SELFTEST] case=sl-bc bail_iter=%u bail_cr=%08x "
				        "bail_pc=%08x final_iter=%u PASS\n",
				        r4, cr, pc_out, raw[PPCR_GPR(4) / 4]);
			}
		}
	}

	/* ---- Exit 3: SL_BDNZ_COND combined CTR+CR self-loop back-edge poll ---- */
	if (ok) {
		const uint32_t LOOP = base + 0x00352000u;
		const uint32_t EXIT = LOOP + 20u;
		ppc_jit_aarch64_flush();
		put(LOOP + 0u,  addi(4, 4, 1));
		put(LOOP + 4u,  addi(6, 6, 7));
		put(LOOP + 8u,  stw(4, 5, 0));
		put(LOOP + 12u, cmpwi(0u, 4u, -1));
		put(LOOP + 16u, bc(0u, 2u, -16)); /* bdnzf eq, LOOP */

		ppc_jit_block blk = {};
		ok = require(compile(LOOP, blk), "sl-bdnzc:compile");
		if (ok) {
			const unsigned polls = jit_irq_loop_scan_or_patch_polls(blk, false, false);
			ok = require(polls >= 2u, "sl-bdnzc:expected-entry-and-backedge-polls");
		}
		if (ok && is_mut("skip-poll-sl-bdnzc")) {
			const unsigned patched = jit_irq_loop_scan_or_patch_polls(blk, true, true);
			ok = require(patched >= 1u, "sl-bdnzc:mutant-patch-failed");
		}
		if (ok) {
			raw[PPCR_GPR(4) / 4] = 0u;
			raw[PPCR_GPR(5) / 4] = DATA_PC;
			raw[PPCR_GPR(6) / 4] = 0u;
			raw[PPCR_CTR / 4]    = LIMIT;
			raw[PPCR_CR / 4]     = 0u;
			bool raised = false;
			ok = require(run_with_mid_loop_irq(blk, LOOP, &raised) && raised, "sl-bdnzc:irq-raised");
			const uint32_t r4 = raw[PPCR_GPR(4) / 4];
			const uint32_t r6 = raw[PPCR_GPR(6) / 4];
			const uint32_t ctr = raw[PPCR_CTR / 4];
			const uint32_t cr = raw[PPCR_CR / 4];
			const uint32_t pc_out = raw[PPCR_PC / 4];
			const uint32_t mem0 = jit_irq_read_be32(data_host);
			ok = ok && require(pc_out == LOOP && r4 > 0u && r4 < LIMIT, "sl-bdnzc:poll-missed");
			ok = ok && require(r4 + ctr == LIMIT && r6 == r4 * 7u && mem0 == r4 &&
			                   (cr & 0xF0000000u) == 0x40000000u,
			                   "sl-bdnzc:handler-state-coherence");
			if (ok) {
				raw[PPCR_SPCFLAGS / 4] = 0u;
				raw[PPCR_CTR / 4] = RESUME_ITERS;
				raw[PPCR_PC / 4] = pc_out;
				ppc_jit_invoke((ppc_jit_entry_fn)(void *)blk.code, regs);
				const uint32_t fr4 = raw[PPCR_GPR(4) / 4];
				const uint32_t fr6 = raw[PPCR_GPR(6) / 4];
				const uint32_t fctr = raw[PPCR_CTR / 4];
				const uint32_t fpc = raw[PPCR_PC / 4];
				const uint32_t fmem = jit_irq_read_be32(data_host);
				ok = require(fpc == EXIT && fctr == 0u && fr4 == r4 + RESUME_ITERS &&
				             fr6 == fr4 * 7u && fmem == fr4, "sl-bdnzc:post-rfi-return-state");
			}
			if (ok) {
				fprintf(stderr,
				        "[JIT-IRQ-LOOP-SELFTEST] case=sl-bdnzc bail_iter=%u bail_ctr=%u "
				        "bail_pc=%08x final_iter=%u PASS\n",
				        r4, ctr, pc_out, raw[PPCR_GPR(4) / 4]);
			}
		}
	}

	/* ---- Exit 4: Direct-chained two-block loop B1 <-> B2 entry poll ---- */
	if (ok) {
		const uint32_t B1   = base + 0x00353000u;
		const uint32_t B2   = base + 0x00353100u;
		const uint32_t DONE = B2 + 12u;
		ppc_jit_aarch64_flush();
		put(B1 + 0u,  addi(4, 4, 1));
		put(B1 + 4u,  stw(4, 5, 0));
		put(B1 + 8u,  b_rel(B1 + 8u, B2));
		put(B2 + 0u,  addi(6, 6, 3));
		put(B2 + 4u,  cmpw(0u, 4u, 7u));
		put(B2 + 8u,  bc(4u, 2u, (int32_t)(B1 - (B2 + 8u)))); /* bne cr0, B1; fallthrough DONE */

		ppc_jit_block b1 = {}, b2 = {};
		ok = require(compile(B2, b2) && compile(B1, b1), "chain-2blk:compile");
		if (ok) {
			const unsigned p1 = jit_irq_loop_scan_or_patch_polls(b1, false, false);
			const unsigned p2 = jit_irq_loop_scan_or_patch_polls(b2, false, false);
			ok = require(p1 >= 1u && p2 >= 1u, "chain-2blk:expected-entry-polls");
		}
		if (ok && is_mut("skip-poll-chain-2blk")) {
			const unsigned n1 = jit_irq_loop_scan_or_patch_polls(b1, true, false);
			const unsigned n2 = jit_irq_loop_scan_or_patch_polls(b2, true, false);
			ok = require(n1 >= 1u && n2 >= 1u, "chain-2blk:mutant-patch-failed");
		}
		if (ok) {
			raw[PPCR_GPR(4) / 4] = 0u;
			raw[PPCR_GPR(5) / 4] = DATA_PC;
			raw[PPCR_GPR(6) / 4] = 0u;
			raw[PPCR_GPR(7) / 4] = LIMIT;
			raw[PPCR_CR / 4]     = 0u;
			bool raised = false;
			ok = require(run_with_mid_loop_irq(b1, B1, &raised) && raised, "chain-2blk:irq-raised");
			const uint32_t r4 = raw[PPCR_GPR(4) / 4];
			const uint32_t r6 = raw[PPCR_GPR(6) / 4];
			const uint32_t pc_out = raw[PPCR_PC / 4];
			const uint32_t mem0 = jit_irq_read_be32(data_host);
			const bool valid_pc = (pc_out == B1 || pc_out == B2);
			ok = ok && require(valid_pc && r4 > 0u && r4 < LIMIT, "chain-2blk:poll-missed");
			const uint32_t want_r6 = (pc_out == B1) ? (r4 * 3u) : ((r4 - 1u) * 3u);
			ok = ok && require(r6 == want_r6 && mem0 == r4,
			                   "chain-2blk:handler-state-coherence");
			if (ok) {
				raw[PPCR_SPCFLAGS / 4] = 0u;
				raw[PPCR_GPR(7) / 4] = r4 + RESUME_ITERS;
				raw[PPCR_PC / 4] = pc_out;
				const ppc_jit_block &resume_blk = (pc_out == B1) ? b1 : b2;
				ppc_jit_invoke((ppc_jit_entry_fn)(void *)resume_blk.code, regs);
				const uint32_t fr4 = raw[PPCR_GPR(4) / 4];
				const uint32_t fr6 = raw[PPCR_GPR(6) / 4];
				const uint32_t fpc = raw[PPCR_PC / 4];
				const uint32_t fmem = jit_irq_read_be32(data_host);
				ok = require(fpc == DONE && fr4 == r4 + RESUME_ITERS &&
				             fr6 == fr4 * 3u && fmem == fr4,
				             "chain-2blk:post-rfi-return-state");
			}
			if (ok) {
				fprintf(stderr,
				        "[JIT-IRQ-LOOP-SELFTEST] case=chain-2blk bail_iter=%u bail_pc=%08x "
				        "final_iter=%u PASS\n",
				        r4, pc_out, raw[PPCR_GPR(4) / 4]);
			}
		}
	}

	/* ---- Exit 5: Indirect bl/blr loop in ROM (Host RAS + inline jump cache poll) ---- */
	if (ok) {
		const uint32_t ROMB  = 0x50000000u;
		const uint32_t ROMSZ = 0x00400000u;
		uint8_t *rom = (uint8_t *)calloc(1, ROMSZ);
		ok = require(rom != NULL, "indirect-blr:alloc-rom");
		if (ok) {
			const uint32_t RLOOP  = ROMB + 0x3000u;
			const uint32_t RAFTER = RLOOP + 4u;
			const uint32_t RDONE  = RAFTER + 8u;
			const uint32_t RLEAF  = ROMB + 0x3100u;
			put_mem(rom, 0x3000u, bl_rel(RLOOP, RLEAF));
			put_mem(rom, 0x3004u, cmpw(0u, 4u, 7u));
			put_mem(rom, 0x3008u, bc(4u, 2u, (int32_t)(RLOOP - (RLOOP + 8u)))); /* bne RLOOP; fallthrough RDONE */
			put_mem(rom, 0x3100u, addi(4, 4, 1));
			put_mem(rom, 0x3104u, addi(6, 6, 9));
			put_mem(rom, 0x3108u, stw(4, 5, 0));
			put_mem(rom, 0x310cu, PPC_BLR);

			ppc_jit_aarch64_flush();
			ppc_jit_aarch64_set_rom_range(ROMB, ROMSZ, rom);
			ppc_jit_block br_leaf = {}, br_after = {}, br_loop = {};
			ok = require(compile(RLEAF, br_leaf) && compile(RAFTER, br_after) &&
			             compile(RLOOP, br_loop), "indirect-blr:compile");
			if (ok) {
				const unsigned pl = jit_irq_loop_scan_or_patch_polls(br_leaf, false, false);
				const unsigned pa = jit_irq_loop_scan_or_patch_polls(br_after, false, false);
				const unsigned po = jit_irq_loop_scan_or_patch_polls(br_loop, false, false);
				ok = require(pl >= 2u && pa >= 1u && po >= 1u,
				             "indirect-blr:expected-ras-and-entry-polls");
			}
			if (ok && is_mut("skip-poll-indirect-blr")) {
				const unsigned n1 = jit_irq_loop_scan_or_patch_polls(br_leaf, true, false);
				const unsigned n2 = jit_irq_loop_scan_or_patch_polls(br_after, true, false);
				const unsigned n3 = jit_irq_loop_scan_or_patch_polls(br_loop, true, false);
				ok = require(n1 >= 2u && n2 >= 1u && n3 >= 1u,
				             "indirect-blr:mutant-patch-failed");
			}
			if (ok) {
				raw[PPCR_GPR(4) / 4] = 0u;
				raw[PPCR_GPR(5) / 4] = DATA_PC;
				raw[PPCR_GPR(6) / 4] = 0u;
				raw[PPCR_GPR(7) / 4] = LIMIT;
				raw[PPCR_CR / 4]     = 0u;
				raw[PPCR_LR / 4]     = 0u;
				bool raised = false;
				ok = require(run_with_mid_loop_irq(br_loop, RLOOP, &raised) && raised,
				             "indirect-blr:irq-raised");
				const uint32_t r4 = raw[PPCR_GPR(4) / 4];
				const uint32_t r6 = raw[PPCR_GPR(6) / 4];
				const uint32_t lr = raw[PPCR_LR / 4];
				const uint32_t pc_out = raw[PPCR_PC / 4];
				const uint32_t mem0 = jit_irq_read_be32(data_host);
				const bool valid_pc = (pc_out == RLOOP || pc_out == RAFTER || pc_out == RLEAF);
				ok = ok && require(valid_pc && r4 > 0u && r4 < LIMIT,
				                   "indirect-blr:poll-missed");
				ok = ok && require(r6 == r4 * 9u && mem0 == r4 && lr == RAFTER,
				                   "indirect-blr:handler-state-coherence");
				if (ok) {
					raw[PPCR_SPCFLAGS / 4] = 0u;
					raw[PPCR_GPR(7) / 4] = r4 + RESUME_ITERS;
					raw[PPCR_PC / 4] = pc_out;
					const ppc_jit_block &rblk =
						(pc_out == RLOOP) ? br_loop : (pc_out == RAFTER ? br_after : br_leaf);
					ppc_jit_invoke((ppc_jit_entry_fn)(void *)rblk.code, regs);
					const uint32_t fr4 = raw[PPCR_GPR(4) / 4];
					const uint32_t fr6 = raw[PPCR_GPR(6) / 4];
					const uint32_t fpc = raw[PPCR_PC / 4];
					const uint32_t fmem = jit_irq_read_be32(data_host);
					ok = require(fpc == RDONE && fr4 == r4 + RESUME_ITERS &&
					             fr6 == fr4 * 9u && fmem == fr4,
					             "indirect-blr:post-rfi-return-state");
				}
				if (ok) {
					fprintf(stderr,
					        "[JIT-IRQ-LOOP-SELFTEST] case=indirect-blr-ras bail_iter=%u "
					        "bail_pc=%08x final_iter=%u PASS\n",
					        r4, pc_out, raw[PPCR_GPR(4) / 4]);
				}
			}
			ppc_jit_aarch64_set_rom_range(saved_rom_base, saved_rom_size, saved_rom_host);
			free(rom);
		}
	}

	/* ---- Exit 6: Conditional beqlr not-taken fallthrough poll ---- */
	if (ok) {
		const uint32_t LOOP   = base + 0x00354000u;
		const uint32_t TAIL   = LOOP + 16u;
		const uint32_t RET_PC = base + 0x00354800u;
		ppc_jit_aarch64_flush();
		put(LOOP + 0u,  addi(4, 4, 1));
		put(LOOP + 4u,  stw(4, 5, 0));
		put(LOOP + 8u,  cmpw(0u, 4u, 7u));
		put(LOOP + 12u, PPC_BEQLR); /* not-taken while r4 < r7 -> emit_indirect_not_taken_exit */
		put(TAIL + 0u,  addi(6, 6, 11));
		put(TAIL + 4u,  b_rel(TAIL + 4u, LOOP));

		ppc_jit_block b_tail = {}, b_loop = {};
		ok = require(compile(TAIL, b_tail) && compile(LOOP, b_loop), "indirect-ft:compile");
		if (ok) {
			const unsigned pl = jit_irq_loop_scan_or_patch_polls(b_loop, false, false);
			const unsigned pt = jit_irq_loop_scan_or_patch_polls(b_tail, false, false);
			ok = require(pl >= 2u && pt >= 1u, "indirect-ft:expected-not-taken-and-entry-polls");
		}
		if (ok && is_mut("skip-poll-indirect-ft")) {
			const unsigned n1 = jit_irq_loop_scan_or_patch_polls(b_loop, true, false);
			const unsigned n2 = jit_irq_loop_scan_or_patch_polls(b_tail, true, false);
			ok = require(n1 >= 2u && n2 >= 1u, "indirect-ft:mutant-patch-failed");
		}
		if (ok) {
			raw[PPCR_GPR(4) / 4] = 0u;
			raw[PPCR_GPR(5) / 4] = DATA_PC;
			raw[PPCR_GPR(6) / 4] = 0u;
			raw[PPCR_GPR(7) / 4] = LIMIT;
			raw[PPCR_LR / 4]     = RET_PC;
			raw[PPCR_CR / 4]     = 0u;
			bool raised = false;
			ok = require(run_with_mid_loop_irq(b_loop, LOOP, &raised) && raised,
			             "indirect-ft:irq-raised");
			const uint32_t r4 = raw[PPCR_GPR(4) / 4];
			const uint32_t r6 = raw[PPCR_GPR(6) / 4];
			const uint32_t cr = raw[PPCR_CR / 4];
			const uint32_t pc_out = raw[PPCR_PC / 4];
			const uint32_t mem0 = jit_irq_read_be32(data_host);
			const bool valid_pc = (pc_out == LOOP || pc_out == TAIL);
			ok = ok && require(valid_pc && r4 > 0u && r4 < LIMIT,
			                   "indirect-ft:poll-missed");
			const uint32_t want_r6 = (pc_out == LOOP) ? (r4 * 11u) : ((r4 - 1u) * 11u);
			ok = ok && require(r6 == want_r6 && mem0 == r4 && (cr & 0xF0000000u) == 0x80000000u,
			                   "indirect-ft:handler-state-coherence");
			if (ok) {
				raw[PPCR_SPCFLAGS / 4] = 0u;
				raw[PPCR_GPR(7) / 4] = r4 + RESUME_ITERS;
				raw[PPCR_PC / 4] = pc_out;
				const ppc_jit_block &rblk = (pc_out == LOOP) ? b_loop : b_tail;
				ppc_jit_invoke((ppc_jit_entry_fn)(void *)rblk.code, regs);
				const uint32_t fr4 = raw[PPCR_GPR(4) / 4];
				const uint32_t fr6 = raw[PPCR_GPR(6) / 4];
				const uint32_t fpc = raw[PPCR_PC / 4];
				const uint32_t fmem = jit_irq_read_be32(data_host);
				ok = require(fpc == RET_PC && fr4 == r4 + RESUME_ITERS &&
				             fr6 == (fr4 - 1u) * 11u && fmem == fr4,
				             "indirect-ft:post-rfi-return-state");
			}
			if (ok) {
				fprintf(stderr,
				        "[JIT-IRQ-LOOP-SELFTEST] case=indirect-fallthrough bail_iter=%u "
				        "bail_pc=%08x final_iter=%u PASS\n",
				        r4, pc_out, raw[PPCR_GPR(4) / 4]);
			}
		}
	}

	raw[PPCR_SPCFLAGS / 4] = saved_flags;
	*obs_mask = saved_obs_mask;
	s_ilk_enabled = saved_ilk;
	ppc_jit_aarch64_set_rom_range(saved_rom_base, saved_rom_size, saved_rom_host);
	ppc_jit_aarch64_flush();
	fprintf(stderr, "[JIT-IRQ-LOOP-SELFTEST] %s\n", ok ? "PASS" : "FAIL");
	return ok;
}

#endif /* defined(__aarch64__) && !defined(PPC_JIT_STANDALONE_HARNESS) */
