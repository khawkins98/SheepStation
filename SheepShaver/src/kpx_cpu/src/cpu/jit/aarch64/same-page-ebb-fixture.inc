#if defined(SHEEPSHAVER) && !defined(PPC_JIT_STANDALONE_HARNESS)

struct EbbRegSnap {
	uint32_t gpr[32];
	uint64_t fpr[32];
	uint64_t vr[32][2];
	uint32_t cr;
	uint32_t xer;
	uint32_t fpscr;
	uint32_t vscr;
	uint32_t lr;
	uint32_t ctr;
	uint32_t pc;
	uint32_t msr;
};

static void ebb_snap_from_regs(EbbRegSnap &s, const powerpc_registers *r)
{
	memset(&s, 0, sizeof(s));
	for (int i = 0; i < 32; ++i) {
		s.gpr[i] = r->gpr[i];
		s.fpr[i] = r->fpr[i].j;
		s.vr[i][0] = r->vr[i].j[0];
		s.vr[i][1] = r->vr[i].j[1];
	}
	s.cr = r->cr.get();
	s.xer = r->xer.get();
	s.fpscr = r->fpscr;
	s.vscr = r->vscr.get();
	s.lr = r->lr;
	s.ctr = r->ctr;
	s.pc = r->pc;
	s.msr = r->msr;
}

static void ebb_snap_to_regs(powerpc_registers *r, const EbbRegSnap &s)
{
	for (int i = 0; i < 32; ++i) {
		r->gpr[i] = s.gpr[i];
		r->gpr_hi[i] = 0;
		r->fpr[i].j = s.fpr[i];
		r->vr[i].j[0] = s.vr[i][0];
		r->vr[i].j[1] = s.vr[i][1];
	}
	r->cr.set(s.cr);
	r->xer.set(s.xer);
	r->fpscr = s.fpscr;
	r->vscr.set(s.vscr);
	r->lr = s.lr;
	r->ctr = s.ctr;
	r->pc = s.pc;
	r->msr = s.msr;
}

bool ppc_jit_aarch64_test_same_page_ebb(
	uint8_t *ram, size_t size, powerpc_registers *regs,
	void (*interp_one)(void *ctx, uint32_t op, uint32_t pc), void *interp_ctx)
{
	if (!ram || !regs || !interp_one || size < 0x80000u)
		return false;

	const uint32_t ram_base = jit_ram_guest_base(ram);
	const uint32_t code_page0 = ram_base + 0x20000u;
	const uint32_t code_page1 = ram_base + 0x21000u;
	const uint32_t scratch_addr = ram_base + 0x40000u;
	const uint32_t halt_pc = ram_base + 0x3F000u;

	auto put_be32 = [&](uint32_t guest_addr, uint32_t w) {
		uint8_t *p = ram + (guest_addr - ram_base);
		p[0] = (uint8_t)(w >> 24);
		p[1] = (uint8_t)(w >> 16);
		p[2] = (uint8_t)(w >> 8);
		p[3] = (uint8_t)w;
	};
	auto get_be32 = [&](uint32_t guest_addr) -> uint32_t {
		const uint8_t *p = ram + (guest_addr - ram_base);
		return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
		       ((uint32_t)p[2] << 8) | p[3];
	};

	auto insn_nop   = []() -> uint32_t { return 0x60000000u; };
	auto insn_addi  = [](uint32_t rd, uint32_t ra, int16_t simm) -> uint32_t {
		return (14u << 26) | (rd << 21) | (ra << 16) | ((uint16_t)simm);
	};
	auto insn_add   = [](uint32_t rd, uint32_t ra, uint32_t rb) -> uint32_t {
		return (31u << 26) | (rd << 21) | (ra << 16) | (rb << 11) | (266u << 1);
	};
	auto insn_addc  = [](uint32_t rd, uint32_t ra, uint32_t rb) -> uint32_t {
		return (31u << 26) | (rd << 21) | (ra << 16) | (rb << 11) | (10u << 1);
	};
	auto insn_adde  = [](uint32_t rd, uint32_t ra, uint32_t rb) -> uint32_t {
		return (31u << 26) | (rd << 21) | (ra << 16) | (rb << 11) | (138u << 1);
	};
	auto insn_cmpwi = [](uint32_t crf, uint32_t ra, int16_t simm) -> uint32_t {
		return (11u << 26) | (crf << 23) | (ra << 16) | ((uint16_t)simm);
	};
	auto insn_bc    = [](uint32_t bo, uint32_t bi, uint32_t from_pc, uint32_t to_pc) -> uint32_t {
		const int32_t bd = (int32_t)(to_pc - from_pc);
		return (16u << 26) | (bo << 21) | (bi << 16) | ((uint32_t)bd & 0xFFFCu);
	};
	auto insn_beq   = [&](uint32_t crf, uint32_t from_pc, uint32_t to_pc) -> uint32_t {
		return insn_bc(12u, crf * 4u + 2u, from_pc, to_pc);
	};
	auto insn_bgt   = [&](uint32_t crf, uint32_t from_pc, uint32_t to_pc) -> uint32_t {
		return insn_bc(12u, crf * 4u + 1u, from_pc, to_pc);
	};
	auto insn_blt   = [&](uint32_t crf, uint32_t from_pc, uint32_t to_pc) -> uint32_t {
		return insn_bc(12u, crf * 4u + 0u, from_pc, to_pc);
	};
	auto insn_b     = [](uint32_t from_pc, uint32_t to_pc) -> uint32_t {
		const int32_t li = (int32_t)(to_pc - from_pc);
		return (18u << 26) | ((uint32_t)li & 0x03FFFFFCu);
	};
	auto insn_lwz   = [](uint32_t rd, uint32_t ra, int16_t d) -> uint32_t {
		return (32u << 26) | (rd << 21) | (ra << 16) | ((uint16_t)d);
	};
	auto insn_stw   = [](uint32_t rs, uint32_t ra, int16_t d) -> uint32_t {
		return (36u << 26) | (rs << 21) | (ra << 16) | ((uint16_t)d);
	};
	auto insn_fadd  = [](uint32_t frd, uint32_t fra, uint32_t frb) -> uint32_t {
		return (63u << 26) | (frd << 21) | (fra << 16) | (frb << 11) | (21u << 1);
	};
	auto insn_fsub  = [](uint32_t frd, uint32_t fra, uint32_t frb) -> uint32_t {
		return (63u << 26) | (frd << 21) | (fra << 16) | (frb << 11) | (20u << 1);
	};
	auto insn_fmul  = [](uint32_t frd, uint32_t fra, uint32_t frc) -> uint32_t {
		return (63u << 26) | (frd << 21) | (fra << 16) | (frc << 6) | (25u << 1);
	};
	auto insn_vaddubs = [](uint32_t vd, uint32_t va, uint32_t vb) -> uint32_t {
		return (4u << 26) | (vd << 21) | (va << 16) | (vb << 11) | 512u;
	};
	auto insn_vaddfp = [](uint32_t vd, uint32_t va, uint32_t vb) -> uint32_t {
		return (4u << 26) | (vd << 21) | (va << 16) | (vb << 11) | 10u;
	};

	EbbRegSnap saved_snap{};
	ebb_snap_from_regs(saved_snap, regs);
	const bool ebb_on = jit_same_page_ebb_enabled();
	bool ok = true;

	auto require = [&](bool cond, const char *msg) -> bool {
		if (!cond) {
			fprintf(stderr, "[JIT-EBB-TEST] FAIL: %s\n", msg);
			ok = false;
			return false;
		}
		return true;
	};

	auto run_jit = [&](uint32_t start_pc, EbbRegSnap *r, int max_blocks = 200) -> bool {
		ebb_snap_to_regs(regs, *r);
		regs->pc = start_pc;
		int n = 0;
		while (regs->pc != halt_pc && n++ < max_blocks) {
			ppc_jit_entry_fn fn = ppc_jit_aarch64_lookup_fast(regs->pc);
			if (!fn) {
				ppc_jit_block blk = {};
				if (!ppc_jit_aarch64_compile(regs->pc, ram, size, &blk) || !blk.complete)
					return false;
				fn = (ppc_jit_entry_fn)blk.code;
			}
			ppc_jit_invoke(fn, regs);
		}
		ebb_snap_from_regs(*r, regs);
		return regs->pc == halt_pc;
	};

	auto run_interp = [&](uint32_t start_pc, EbbRegSnap *r, int max_steps = 2000) -> bool {
		ebb_snap_to_regs(regs, *r);
		regs->pc = start_pc;
		int n = 0;
		while (regs->pc != halt_pc && n++ < max_steps) {
			const uint32_t cur = regs->pc;
			const uint32_t op = get_be32(cur);
			interp_one(interp_ctx, op, cur);
			if (regs->pc == cur)
				regs->pc = cur + 4u;
		}
		ebb_snap_from_regs(*r, regs);
		return regs->pc == halt_pc;
	};

	auto regs_match = [&](const EbbRegSnap &a, const EbbRegSnap &b,
	                      bool check_fpr, bool check_vr, const char *tag) -> bool {
		if (a.pc != b.pc || a.cr != b.cr || a.xer != b.xer ||
		    a.lr != b.lr || a.ctr != b.ctr ||
		    (check_fpr && a.fpscr != b.fpscr) ||
		    (check_vr && a.vscr != b.vscr)) {
			fprintf(stderr,
			        "[JIT-EBB-TEST] %s MISMATCH sys: pc=%08x/%08x cr=%08x/%08x "
			        "xer=%08x/%08x fpscr=%08x/%08x vscr=%08x/%08x\n",
			        tag, a.pc, b.pc, a.cr, b.cr, a.xer, b.xer,
			        a.fpscr, b.fpscr, a.vscr, b.vscr);
			ok = false;
			return false;
		}
		for (int i = 0; i < 32; ++i) {
			if (a.gpr[i] != b.gpr[i]) {
				fprintf(stderr, "[JIT-EBB-TEST] %s MISMATCH gpr[%d]: jit=%08x interp=%08x\n",
				        tag, i, a.gpr[i], b.gpr[i]);
				ok = false;
				return false;
			}
		}
		if (check_fpr) {
			for (int i = 0; i < 32; ++i) {
				if (a.fpr[i] != b.fpr[i]) {
					fprintf(stderr, "[JIT-EBB-TEST] %s MISMATCH fpr[%d]: jit=%016llx interp=%016llx\n",
					        tag, i, (unsigned long long)a.fpr[i],
					        (unsigned long long)b.fpr[i]);
					ok = false;
					return false;
				}
			}
		}
		if (check_vr) {
			for (int i = 0; i < 32; ++i) {
				if (a.vr[i][0] != b.vr[i][0] || a.vr[i][1] != b.vr[i][1]) {
					fprintf(stderr, "[JIT-EBB-TEST] %s MISMATCH vr[%d]\n", tag, i);
					ok = false;
					return false;
				}
			}
		}
		return true;
	};

	auto set_fpr_double = [](EbbRegSnap &s, int idx, double v) {
		memcpy(&s.fpr[idx], &v, sizeof(v));
	};
	auto set_vr_bytes = [](EbbRegSnap &s, int idx, uint8_t bval) {
		uint8_t buf[16];
		memset(buf, bval, sizeof(buf));
		memcpy(&s.vr[idx][0], buf, 8);
		memcpy(&s.vr[idx][1], buf + 8, 8);
	};
	auto set_vr_float0 = [](EbbRegSnap &s, int idx, float fval) {
		uint32_t u = 0;
		memcpy(&u, &fval, sizeof(u));
		uint8_t *p = (uint8_t *)&s.vr[idx][0];
		p[0] = (uint8_t)(u >> 24);
		p[1] = (uint8_t)(u >> 16);
		p[2] = (uint8_t)(u >> 8);
		p[3] = (uint8_t)u;
	};

	/* 1. K = 1..4 & K = 5 boundary parity + exit count check. */
	for (int k = 1; k <= 5; ++k) {
		ppc_jit_aarch64_flush();
		memset(ram + (code_page0 - ram_base), 0, 0x2000u);
		const uint32_t pc = code_page0;
		uint32_t cur = pc;
		const uint32_t exit_base = code_page0 + 0x400u;
		for (int j = 0; j < k; ++j) {
			const uint32_t side_pc = exit_base + (uint32_t)j * 16u;
			put_be32(cur, insn_cmpwi(0, 3, (int16_t)j)); cur += 4u;
			put_be32(cur, insn_beq(0, cur, side_pc));   cur += 4u;
			put_be32(cur, insn_addi(4, 4, (int16_t)(10 + j))); cur += 4u;
			put_be32(side_pc,     insn_addi(5, 5, (int16_t)(1000 + j)));
			put_be32(side_pc + 4, insn_b(side_pc + 4, halt_pc));
		}
		put_be32(cur, insn_addi(4, 4, 100)); cur += 4u;
		put_be32(cur, insn_b(cur, halt_pc));

		const uint64_t b0 = s_ebb_blocks, e0 = s_ebb_side_exits;
		ppc_jit_block blk = {};
		require(ppc_jit_aarch64_compile(pc, ram, size, &blk) && blk.complete, "k-compile");
		if (ebb_on) {
			const uint64_t expected_exits = (uint64_t)(k <= 4 ? k : 4);
			require(s_ebb_blocks == b0 + 1, "k-ebb-blocks");
			require(s_ebb_side_exits == e0 + expected_exits, "k-ebb-side-exits");
		} else {
			require(s_ebb_blocks == 0 && s_ebb_side_exits == 0, "ebb-off-zero");
		}

		for (int arm = 0; arm <= k; ++arm) {
			EbbRegSnap init{};
			init.gpr[3] = (uint32_t)arm;
			init.gpr[4] = 1u;
			init.gpr[5] = 2u;
			EbbRegSnap r_jit = init, r_int = init;
			require(run_jit(pc, &r_jit), "k-run-jit");
			require(run_interp(pc, &r_int), "k-run-interp");
			char tag[32];
			snprintf(tag, sizeof(tag), "k%d-arm%d", k, arm);
			regs_match(r_jit, r_int, false, false, tag);
		}
	}

	/* 2. 3-way compare fusion (cmpwi r3, 0; beq exit_eq; bgt exit_gt). */
	{
		ppc_jit_aarch64_flush();
		memset(ram + (code_page0 - ram_base), 0, 0x2000u);
		const uint32_t pc = code_page0;
		const uint32_t exit_eq = code_page0 + 0x200u;
		const uint32_t exit_gt = code_page0 + 0x220u;
		put_be32(pc + 0x00u, insn_cmpwi(0, 3, 0));
		put_be32(pc + 0x04u, insn_beq(0, pc + 0x04u, exit_eq));
		put_be32(pc + 0x08u, insn_bgt(0, pc + 0x08u, exit_gt));
		put_be32(pc + 0x0Cu, insn_addi(4, 4, 7));
		put_be32(pc + 0x10u, insn_b(pc + 0x10u, halt_pc));
		put_be32(exit_eq + 0u, insn_addi(5, 5, 11));
		put_be32(exit_eq + 4u, insn_b(exit_eq + 4u, halt_pc));
		put_be32(exit_gt + 0u, insn_addi(5, 5, 22));
		put_be32(exit_gt + 4u, insn_b(exit_gt + 4u, halt_pc));

		const uint64_t f0 = s_ebb_fused_exits, t0 = s_ebb_3way_fused;
		ppc_jit_block blk = {};
		require(ppc_jit_aarch64_compile(pc, ram, size, &blk) && blk.complete, "3way-compile");
		if (ebb_on) {
			require(s_ebb_fused_exits >= f0 + 2, "3way-fused-exits");
			require(s_ebb_3way_fused >= t0 + 1, "3way-counter");
			bool found_adj = false;
			const uint32_t *w = blk.code;
			const size_t n_words = blk.code_size / 4u;
			for (size_t idx = 0; idx + 1 < n_words; ++idx) {
				if ((w[idx] & 0xFF00001Fu) == 0x54000000u /* B.EQ */ &&
				    (w[idx + 1] & 0xFF00001Fu) == 0x5400000Cu /* B.GT */) {
					found_adj = true;
					break;
				}
			}
			require(found_adj, "3way-adjacent-beq-bgt");
		}
		const int32_t vals[3] = { -5, 0, 9 };
		for (int t = 0; t < 3; ++t) {
			EbbRegSnap init{};
			init.gpr[3] = (uint32_t)vals[t];
			init.gpr[4] = 100u;
			init.gpr[5] = 200u;
			EbbRegSnap r_jit = init, r_int = init;
			require(run_jit(pc, &r_jit), "3way-jit");
			require(run_interp(pc, &r_int), "3way-interp");
			regs_match(r_jit, r_int, false, false, "3way");
		}
	}

	/* 3. Non-fused CR[bi] side-exit (CR1 tested after intervening insn kills NZCV). */
	{
		ppc_jit_aarch64_flush();
		memset(ram + (code_page0 - ram_base), 0, 0x2000u);
		const uint32_t pc = code_page0;
		const uint32_t exit_cr1 = code_page0 + 0x200u;
		put_be32(pc + 0x00u, insn_cmpwi(1, 3, 5));
		put_be32(pc + 0x04u, insn_addi(6, 0, 42));
		put_be32(pc + 0x08u, insn_beq(1, pc + 0x08u, exit_cr1));
		put_be32(pc + 0x0Cu, insn_addi(4, 4, 9));
		put_be32(pc + 0x10u, insn_b(pc + 0x10u, halt_pc));
		put_be32(exit_cr1 + 0u, insn_addi(5, 5, 33));
		put_be32(exit_cr1 + 4u, insn_b(exit_cr1 + 4u, halt_pc));

		const uint64_t cr0 = s_ebb_cr_exits;
		ppc_jit_block blk = {};
		require(ppc_jit_aarch64_compile(pc, ram, size, &blk) && blk.complete, "cr-compile");
		if (ebb_on)
			require(s_ebb_cr_exits >= cr0 + 1, "cr-exits-counter");
		for (int v = 5; v <= 6; ++v) {
			EbbRegSnap init{};
			init.gpr[3] = (uint32_t)v;
			EbbRegSnap r_jit = init, r_int = init;
			require(run_jit(pc, &r_jit), "cr-jit");
			require(run_interp(pc, &r_int), "cr-interp");
			regs_match(r_jit, r_int, false, false, "cr-nonfused");
		}
	}

	/* 4. Cross-page boundary stop. */
	{
		ppc_jit_aarch64_flush();
		memset(ram + (code_page0 - ram_base), 0, 0x2000u);
		const uint32_t pc_x = code_page1 - 12u;
		const uint32_t exit_a = code_page0 + 0x300u;
		const uint32_t exit_b = code_page0 + 0x320u;
		put_be32(pc_x + 0x00u, insn_cmpwi(0, 3, 1));
		put_be32(pc_x + 0x04u, insn_beq(0, pc_x + 0x04u, exit_a));
		put_be32(pc_x + 0x08u, insn_beq(0, pc_x + 0x08u, exit_b));
		put_be32(code_page1 + 0x00u, insn_addi(4, 4, 77));
		put_be32(code_page1 + 0x04u, insn_b(code_page1 + 0x04u, halt_pc));
		put_be32(exit_a + 0u, insn_addi(5, 5, 1));
		put_be32(exit_a + 4u, insn_b(exit_a + 4u, halt_pc));
		put_be32(exit_b + 0u, insn_addi(5, 5, 2));
		put_be32(exit_b + 4u, insn_b(exit_b + 4u, halt_pc));

		const uint64_t e0 = s_ebb_side_exits;
		ppc_jit_block blk = {};
		require(ppc_jit_aarch64_compile(pc_x, ram, size, &blk) && blk.complete, "xpage-compile");
		if (ebb_on) {
			require(s_ebb_side_exits == e0 + 1, "xpage-stop-before-next-page");
			require(jit_bc_lookup(code_page1) == NULL, "xpage-next-not-compiled");
		}
		for (int v = 0; v <= 1; ++v) {
			EbbRegSnap init{};
			init.gpr[3] = (uint32_t)v;
			EbbRegSnap r_jit = init, r_int = init;
			require(run_jit(pc_x, &r_jit), "xpage-jit");
			require(run_interp(pc_x, &r_int), "xpage-interp");
			regs_match(r_jit, r_int, false, false, "xpage");
		}
	}

	/* 5. Self-loop head exclusion + pre-existing block head exclusion. */
	{
		ppc_jit_aarch64_flush();
		memset(ram + (code_page0 - ram_base), 0, 0x2000u);
		const uint32_t pc = code_page0;
		const uint32_t sl_head = pc + 8u;
		const uint32_t side_pc = code_page0 + 0x200u;
		put_be32(pc + 0x00u, insn_cmpwi(0, 3, 0));
		put_be32(pc + 0x04u, insn_beq(0, pc + 0x04u, side_pc));
		put_be32(sl_head + 0x00u, insn_addi(4, 4, 1));
		put_be32(sl_head + 0x04u, insn_cmpwi(0, 4, 3));
		put_be32(sl_head + 0x08u, insn_blt(0, sl_head + 0x08u, sl_head));
		put_be32(sl_head + 0x0Cu, insn_b(sl_head + 0x0Cu, halt_pc));
		put_be32(side_pc + 0u, insn_addi(5, 5, 44));
		put_be32(side_pc + 4u, insn_b(side_pc + 4u, halt_pc));

		SelfLoopPlan sl_probe = {};
		jit_self_loop_prescan(sl_head, 64, ram, size, false, false, 0, sl_probe);
		const uint64_t e0 = s_ebb_side_exits;
		ppc_jit_block blk = {};
		require(ppc_jit_aarch64_compile(pc, ram, size, &blk) && blk.complete, "sl-excl-compile");
		if (ebb_on && sl_probe.active)
			require(s_ebb_side_exits == e0, "sl-head-must-stop-ebb");
		for (int v = 0; v <= 1; ++v) {
			EbbRegSnap init{};
			init.gpr[3] = (uint32_t)v;
			init.gpr[4] = 0u;
			EbbRegSnap r_jit = init, r_int = init;
			require(run_jit(pc, &r_jit), "sl-excl-jit");
			require(run_interp(pc, &r_int), "sl-excl-interp");
			regs_match(r_jit, r_int, false, false, "sl-excl");
		}

		/* Pre-existing compiled block at pc + 8 must stop EBB before pc + 8. */
		ppc_jit_aarch64_flush();
		memset(ram + (code_page0 - ram_base), 0, 0x2000u);
		const uint32_t tgt = pc + 8u;
		put_be32(pc + 0x00u, insn_cmpwi(0, 3, 0));
		put_be32(pc + 0x04u, insn_beq(0, pc + 0x04u, side_pc));
		put_be32(tgt + 0x00u, insn_addi(4, 4, 15));
		put_be32(tgt + 0x04u, insn_b(tgt + 0x04u, halt_pc));
		put_be32(side_pc + 0u, insn_addi(5, 5, 55));
		put_be32(side_pc + 4u, insn_b(side_pc + 4u, halt_pc));

		ppc_jit_block tblk = {}, hblk = {};
		require(ppc_jit_aarch64_compile(tgt, ram, size, &tblk) && tblk.complete, "preexist-tgt");
		const uint64_t e1 = s_ebb_side_exits;
		require(ppc_jit_aarch64_compile(pc, ram, size, &hblk) && hblk.complete, "preexist-head");
		if (ebb_on)
			require(s_ebb_side_exits == e1, "preexist-head-must-stop-ebb");
	}

	/* 6. icbi invalidation + chaining + skip-poll cycle test. */
	{
		ppc_jit_aarch64_flush();
		memset(ram + (code_page0 - ram_base), 0, 0x2000u);
		const uint32_t pc = code_page0;
		const uint32_t exit_a = code_page0 + 0x200u;
		put_be32(pc + 0x00u, insn_cmpwi(0, 3, 1));
		put_be32(pc + 0x04u, insn_beq(0, pc + 0x04u, exit_a));
		put_be32(pc + 0x08u, insn_addi(4, 4, 22));
		put_be32(pc + 0x0Cu, insn_b(pc + 0x0Cu, halt_pc));
		put_be32(exit_a + 0u, insn_addi(5, 5, 11));
		put_be32(exit_a + 4u, insn_b(exit_a + 4u, halt_pc));

		ppc_jit_block tblk = {}, eblk = {};
		require(ppc_jit_aarch64_compile(exit_a, ram, size, &tblk) && tblk.complete, "chain-tgt");
		require(ppc_jit_aarch64_compile(pc, ram, size, &eblk) && eblk.complete, "chain-ebb");
		for (int v = 0; v <= 1; ++v) {
			EbbRegSnap init{};
			init.gpr[3] = (uint32_t)v;
			EbbRegSnap r_jit = init, r_int = init;
			require(run_jit(pc, &r_jit), "chain-jit-1");
			require(run_interp(pc, &r_int), "chain-int-1");
			regs_match(r_jit, r_int, false, false, "chain-1");
		}
		/* Mutate both fallthrough and side-exit target and invalidate via icbi path. */
		put_be32(pc + 0x08u, insn_addi(4, 4, 88));
		put_be32(exit_a + 0u, insn_addi(5, 5, 99));
		ppc_jit_aarch64_invalidate_range(pc, pc + 0x10u);
		ppc_jit_aarch64_invalidate_range(exit_a, exit_a + 0x08u);
		for (int v = 0; v <= 1; ++v) {
			EbbRegSnap init{};
			init.gpr[3] = (uint32_t)v;
			EbbRegSnap r_jit = init, r_int = init;
			require(run_jit(pc, &r_jit), "chain-jit-2");
			require(run_interp(pc, &r_int), "chain-int-2");
			regs_match(r_jit, r_int, false, false, "chain-2-post-icbi");
		}

		/* EBB side exit back to its own entry in DR emulator space (no entry poll). By default
		 * it chains (NewSheep#2289); NS_JIT_SKIPPOLL_SELF_CHAIN_REFUSE=1 refuses it (#1952).
		 * Compile-only: this shows which edges go live, not how long the loop delays an
		 * interrupt. */
		const uint32_t saved_rom_base = jit_rom_base;
		const uint32_t saved_rom_size = jit_rom_size;
		const uint8_t *saved_rom_host = jit_rom_host;
		const uint32_t ROMB = 0x50000000u;
		const uint32_t ROMSZ = 0x00500000u;
		uint8_t *rom = (uint8_t *)calloc(1, ROMSZ);
		require(rom != NULL, "skip-poll-alloc");
		if (rom) {
			ppc_jit_aarch64_flush();
			ppc_jit_aarch64_set_rom_range(ROMB, ROMSZ, rom);
			auto put_rom = [&](uint32_t at, uint32_t w) {
				uint8_t *p = rom + (at - ROMB);
				p[0] = (uint8_t)(w >> 24); p[1] = (uint8_t)(w >> 16);
				p[2] = (uint8_t)(w >> 8);  p[3] = (uint8_t)w;
			};
			const uint32_t dr_a = ROMB + 0x460100u;
			const uint32_t dr_b = ROMB + 0x460200u;
			put_rom(dr_a + 0x00u, insn_cmpwi(0, 3, 1));
			put_rom(dr_a + 0x04u, insn_beq(0, dr_a + 0x04u, dr_a)); /* self edge through the side exit */
			put_rom(dr_a + 0x08u, insn_nop());
			put_rom(dr_a + 0x0Cu, insn_b(dr_a + 0x0Cu, dr_b));
			put_rom(dr_b + 0x00u, insn_addi(4, 4, 1));
			put_rom(dr_b + 0x04u, insn_b(dr_b + 0x04u, dr_a));
			const int saved_refuse = s_skip_poll_cycle_refuse;
			for (int armed = 0; armed <= 1; ++armed) {
				s_skip_poll_cycle_refuse = armed;
				ppc_jit_aarch64_flush();
				const uint64_t ref0 = chain_skip_poll_cycle_refused;
				const uint64_t patched0 = chain_sites_patched;
				ppc_jit_block ba = {}, bb = {};
				require(ppc_jit_aarch64_compile(dr_a, ram, size, &ba) && ba.complete, "skip-poll-dr-a");
				require(ppc_jit_aarch64_compile(dr_b, ram, size, &bb) && bb.complete, "skip-poll-dr-b");
				if (ebb_on && !ns_icount_verify() && jit_compile_chaining_allowed()) {
					/* Edges: dr_a->dr_a (side exit), dr_a->dr_b, dr_b->dr_a. */
					const uint64_t refused = chain_skip_poll_cycle_refused - ref0;
					const uint64_t patched = chain_sites_patched - patched0;
					if (armed)
						require(refused != 0 && patched == 1, "skip-poll-ebb-cycle-refused");
					else
						require(refused == 0 && patched == 3, "skip-poll-ebb-cycle-chained");
				}
			}
			s_skip_poll_cycle_refuse = saved_refuse;
			ppc_jit_aarch64_flush();
			ppc_jit_aarch64_set_rom_range(saved_rom_base, saved_rom_size, saved_rom_host);
			free(rom);
		}
	}

	/* 7. Dirty RA snapshot isolation across cold side-exit vs fallthrough. */
	{
		ppc_jit_aarch64_flush();
		memset(ram + (code_page0 - ram_base), 0, 0x2000u);
		const uint32_t pc = code_page0;
		const uint32_t side_pc = code_page0 + 0x200u;
		put_be32(pc + 0x00u, insn_addi(5, 5, 10));
		put_be32(pc + 0x04u, insn_addi(6, 6, 20));
		put_be32(pc + 0x08u, insn_addi(7, 7, 30));
		put_be32(pc + 0x0Cu, insn_cmpwi(0, 3, 0));
		put_be32(pc + 0x10u, insn_beq(0, pc + 0x10u, side_pc));
		put_be32(pc + 0x14u, insn_addi(5, 0, 91));
		put_be32(pc + 0x18u, insn_addi(6, 0, 92));
		put_be32(pc + 0x1Cu, insn_addi(7, 0, 93));
		put_be32(pc + 0x20u, insn_b(pc + 0x20u, halt_pc));
		put_be32(side_pc + 0u, insn_add(8, 5, 6));
		put_be32(side_pc + 4u, insn_b(side_pc + 4u, halt_pc));

		for (int v = 0; v <= 1; ++v) {
			EbbRegSnap init{};
			init.gpr[3] = (uint32_t)v;
			init.gpr[5] = 1u; init.gpr[6] = 2u; init.gpr[7] = 3u;
			EbbRegSnap r_jit = init, r_int = init;
			require(run_jit(pc, &r_jit), "snap-jit");
			require(run_interp(pc, &r_int), "snap-interp");
			regs_match(r_jit, r_int, false, false, "dirty-ra-snap");
		}
	}

	/* 8. Directive 5.2 explicit barriers: CA (addc), dead_cr, dead_fprf, rev_cancel. */
	{
		/* 8a: CA barrier */
		ppc_jit_aarch64_flush();
		memset(ram + (code_page0 - ram_base), 0, 0x2000u);
		const uint32_t pc_ca = code_page0;
		const uint32_t exit_ca = code_page0 + 0x200u;
		put_be32(pc_ca + 0x00u, insn_addi(5, 0, -1));
		put_be32(pc_ca + 0x04u, insn_addi(6, 0, 1));
		put_be32(pc_ca + 0x08u, insn_addc(7, 5, 6)); /* sets CA = 1 */
		put_be32(pc_ca + 0x0Cu, insn_cmpwi(0, 3, 0));
		put_be32(pc_ca + 0x10u, insn_beq(0, pc_ca + 0x10u, exit_ca));
		put_be32(pc_ca + 0x14u, insn_addi(5, 0, 0));
		put_be32(pc_ca + 0x18u, insn_addc(7, 5, 5)); /* overwrites CA = 0 */
		put_be32(pc_ca + 0x1Cu, insn_adde(8, 5, 5));
		put_be32(pc_ca + 0x20u, insn_b(pc_ca + 0x20u, halt_pc));
		put_be32(exit_ca + 0x00u, insn_addi(5, 0, 0));
		put_be32(exit_ca + 0x04u, insn_adde(8, 5, 5)); /* reads pre-branch CA (=1) */
		put_be32(exit_ca + 0x08u, insn_b(exit_ca + 0x08u, halt_pc));

		for (int v = 0; v <= 1; ++v) {
			EbbRegSnap init{};
			init.gpr[3] = (uint32_t)v;
			EbbRegSnap r_jit = init, r_int = init;
			require(run_jit(pc_ca, &r_jit), "ca-barrier-jit");
			require(run_interp(pc_ca, &r_int), "ca-barrier-interp");
			regs_match(r_jit, r_int, false, false, "barrier-ca");
			if (v == 0)
				require(r_jit.gpr[8] == 1u, "barrier-ca-taken-1");
			else
				require(((r_jit.xer >> 29) & 1u) == 0u && r_jit.gpr[8] == 0u, "barrier-ca-ft-0");
		}

		/* 8b: dead_cr barrier */
		ppc_jit_aarch64_flush();
		memset(ram + (code_page0 - ram_base), 0, 0x2000u);
		const uint32_t pc_cr = code_page0;
		const uint32_t exit_cr = code_page0 + 0x200u;
		put_be32(pc_cr + 0x00u, insn_cmpwi(1, 3, 0));
		put_be32(pc_cr + 0x04u, insn_beq(1, pc_cr + 0x04u, exit_cr));
		put_be32(pc_cr + 0x08u, insn_cmpwi(1, 4, 9));
		put_be32(pc_cr + 0x0Cu, insn_b(pc_cr + 0x0Cu, halt_pc));
		put_be32(exit_cr + 0x00u, insn_addi(5, 0, 77));
		put_be32(exit_cr + 0x04u, insn_b(exit_cr + 0x04u, halt_pc));
		for (int v = 0; v <= 1; ++v) {
			EbbRegSnap init{};
			init.gpr[3] = (uint32_t)v;
			init.gpr[4] = 9u;
			EbbRegSnap r_jit = init, r_int = init;
			require(run_jit(pc_cr, &r_jit), "deadcr-jit");
			require(run_interp(pc_cr, &r_int), "deadcr-interp");
			regs_match(r_jit, r_int, false, false, "barrier-dead-cr");
		}

		/* 8c: dead_fprf barrier */
		ppc_jit_aarch64_flush();
		memset(ram + (code_page0 - ram_base), 0, 0x2000u);
		const uint32_t pc_fp = code_page0;
		const uint32_t exit_fp = code_page0 + 0x200u;
		put_be32(pc_fp + 0x00u, insn_fadd(1, 2, 3));
		put_be32(pc_fp + 0x04u, insn_cmpwi(0, 3, 0));
		put_be32(pc_fp + 0x08u, insn_beq(0, pc_fp + 0x08u, exit_fp));
		put_be32(pc_fp + 0x0Cu, insn_fsub(4, 5, 6));
		put_be32(pc_fp + 0x10u, insn_b(pc_fp + 0x10u, halt_pc));
		put_be32(exit_fp + 0x00u, insn_addi(7, 0, 55));
		put_be32(exit_fp + 0x04u, insn_b(exit_fp + 0x04u, halt_pc));
		for (int v = 0; v <= 1; ++v) {
			EbbRegSnap init{};
			init.msr = 0x2000u; /* MSR[FP]=1 */
			init.gpr[3] = (uint32_t)v;
			set_fpr_double(init, 2, 1.5);
			set_fpr_double(init, 3, 2.25);
			set_fpr_double(init, 5, 1.0);
			set_fpr_double(init, 6, 5.0);
			EbbRegSnap r_jit = init, r_int = init;
			require(run_jit(pc_fp, &r_jit), "deadfprf-jit");
			require(run_interp(pc_fp, &r_int), "deadfprf-interp");
			regs_match(r_jit, r_int, true, false, "barrier-dead-fprf");
		}

		/* 8d: rev_cancel barrier (lwz + bc + stw). */
		ppc_jit_aarch64_flush();
		memset(ram + (code_page0 - ram_base), 0, 0x2000u);
		const uint32_t pc_rc = code_page0;
		const uint32_t exit_rc = code_page0 + 0x200u;
		put_be32(scratch_addr + 0u, 0x12345678u);
		put_be32(scratch_addr + 4u, 0x00000000u);
		put_be32(pc_rc + 0x00u, insn_lwz(5, 10, 0));
		put_be32(pc_rc + 0x04u, insn_cmpwi(0, 3, 0));
		put_be32(pc_rc + 0x08u, insn_beq(0, pc_rc + 0x08u, exit_rc));
		put_be32(pc_rc + 0x0Cu, insn_stw(5, 10, 4));
		put_be32(pc_rc + 0x10u, insn_b(pc_rc + 0x10u, halt_pc));
		put_be32(exit_rc + 0x00u, insn_addi(6, 5, 1));
		put_be32(exit_rc + 0x04u, insn_b(exit_rc + 0x04u, halt_pc));
		for (int v = 0; v <= 1; ++v) {
			put_be32(scratch_addr + 4u, 0x00000000u);
			EbbRegSnap init{};
			init.gpr[3] = (uint32_t)v;
			init.gpr[10] = scratch_addr;
			EbbRegSnap r_jit = init;
			require(run_jit(pc_rc, &r_jit), "revcancel-jit");
			const uint32_t jit_st = get_be32(scratch_addr + 4u);
			put_be32(scratch_addr + 4u, 0x00000000u);
			EbbRegSnap r_int = init;
			require(run_interp(pc_rc, &r_int), "revcancel-interp");
			const uint32_t int_st = get_be32(scratch_addr + 4u);
			regs_match(r_jit, r_int, false, false, "barrier-rev-cancel");
			require(jit_st == int_st, "barrier-rev-cancel-mem");
		}
	}

	/* 9. Pre-scan symmetry: bc inside EBB before fp_ni + vscr_hoist/sat_qc ops,
	 * plus sat_qc armed before bc side-exit (cold tail flushes VSCR[SAT]). */
	{
		ppc_jit_aarch64_flush();
		memset(ram + (code_page0 - ram_base), 0, 0x2000u);
		const uint32_t pc = code_page0;
		const uint32_t side_pc = code_page0 + 0x200u;
		put_be32(pc + 0x00u, insn_vaddubs(5, 2, 3)); /* saturates 200+100=255, sets SAT QC */
		put_be32(pc + 0x04u, insn_cmpwi(0, 3, 0));
		put_be32(pc + 0x08u, insn_beq(0, pc + 0x08u, side_pc));
		put_be32(pc + 0x0Cu, insn_fadd(1, 2, 3));
		put_be32(pc + 0x10u, insn_fmul(4, 1, 2));
		put_be32(pc + 0x14u, insn_vaddubs(1, 2, 3));
		put_be32(pc + 0x18u, insn_vaddfp(4, 2, 3));
		put_be32(pc + 0x1Cu, insn_b(pc + 0x1Cu, halt_pc));
		put_be32(side_pc + 0x00u, insn_addi(5, 0, 88));
		put_be32(side_pc + 0x04u, insn_b(side_pc + 0x04u, halt_pc));

		for (int v = 0; v <= 1; ++v) {
			EbbRegSnap init{};
			init.msr = 0x02002000u; /* MSR[VEC]=1 | MSR[FP]=1 */
			init.gpr[3] = (uint32_t)v;
			set_fpr_double(init, 2, 2.0);
			set_fpr_double(init, 3, 3.0);
			set_vr_bytes(init, 2, 200u);
			set_vr_bytes(init, 3, 100u);
			set_vr_float0(init, 2, 1.5f);
			set_vr_float0(init, 3, 2.5f);
			EbbRegSnap r_jit = init, r_int = init;
			require(run_jit(pc, &r_jit), "prescan-jit");
			require(run_interp(pc, &r_int), "prescan-interp");
			regs_match(r_jit, r_int, true, true, "prescan-sym");
		}
	}

	/* 10. JitContentReuseContext isolation (=0 vs =1). */
	require(jit_ebb_test_content_reuse_isolation(ram, size), "cr-ctx-isolation");

	ppc_jit_aarch64_flush();
	ebb_snap_to_regs(regs, saved_snap);
	return ok;
}

#endif /* SHEEPSHAVER && !PPC_JIT_STANDALONE_HARNESS */
