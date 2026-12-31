#include "ppc-jit-internal.h"

#ifdef __aarch64__
static uint8_t s_skip_opc[64] = {0};
static int s_skip_opc_checked = 0;
static bool s_skip_opc_ov_set = false;
static uint16_t s_skip_xo[1024] = {0};
static int s_skip_xo_checked = 0;
static bool s_skip_xo_ov_set = false;
static uint16_t s_skip_spr[1024] = {0};
static int s_skip_spr_checked = 0;
static uint16_t s_skip_xo63[1024] = {0};
static int s_skip_xo63_checked = 0;
static uint16_t s_skip_xo19[1024] = {0};
static int s_skip_xo19_checked = 0;
static uint8_t skip_vxo[2048] = {0};
static int s_skip_vxo_checked = 0;
static bool s_skip_vxo_ov_set = false;
static uint8_t skip_vao[64] = {0};
static int s_skip_vao_checked = 0;
static bool s_skip_vao_ov_set = false;

template <typename T>
static void jit_parse_skip_csv(const char *csv, T *table, int count)
{
	if (!csv)
		return;
	char buf[256];
	strncpy(buf, csv, sizeof(buf) - 1);
	buf[sizeof(buf) - 1] = 0;
	char *tok = strtok(buf, ",");
	while (tok) {
		int n = atoi(tok);
		if (n >= 0 && n < count)
			table[n] = 1;
		tok = strtok(NULL, ",");
	}
}

template <typename T>
static void jit_emit_skip_banner(const char *env_name, const char *domain,
                                 const T *table, int count)
{
	fprintf(stderr, "[JIT] %s: %s", env_name, domain);
	for (int i = 0; i < count; i++) {
		if (table[i])
			fprintf(stderr, " %d", i);
	}
	fprintf(stderr, " forced to interpreter\n");
}

void ppc_jit_aarch64_reset_skips_for_test(void)
{
	memset(s_skip_opc, 0, sizeof(s_skip_opc));
	memset(s_skip_xo, 0, sizeof(s_skip_xo));
	memset(s_skip_spr, 0, sizeof(s_skip_spr));
	memset(s_skip_xo63, 0, sizeof(s_skip_xo63));
	memset(s_skip_xo19, 0, sizeof(s_skip_xo19));
	memset(skip_vxo, 0, sizeof(skip_vxo));
	memset(skip_vao, 0, sizeof(skip_vao));
	s_skip_opc_checked = 0;
	s_skip_xo_checked = 0;
	s_skip_spr_checked = 0;
	s_skip_xo63_checked = 0;
	s_skip_xo19_checked = 0;
	s_skip_vxo_checked = 0;
	s_skip_vao_checked = 0;
	s_skip_opc_ov_set = false;
	s_skip_xo_ov_set = false;
	s_skip_vxo_ov_set = false;
	s_skip_vao_ov_set = false;
	s_jit_skip_any_armed = false;
}

bool ppc_jit_aarch64_set_skip_for_test(const char *key, const char *csv)
{
	if (!key || !csv)
		return false;
	if (strcmp(key, "skip_opc") == 0) {
		memset(s_skip_opc, 0, sizeof(s_skip_opc));
		s_skip_opc_checked = 1;
		s_skip_opc_ov_set = true;
		if (*csv) {
			jit_parse_skip_csv(csv, s_skip_opc, 64);
			jit_emit_skip_banner("NS_JIT_SKIP_OPC", "opcodes", s_skip_opc, 64);
			s_jit_skip_any_armed = true;
		}
		return true;
	}
	if (strcmp(key, "skip_xo") == 0) {
		memset(s_skip_xo, 0, sizeof(s_skip_xo));
		s_skip_xo_checked = 1;
		s_skip_xo_ov_set = true;
		if (*csv) {
			jit_parse_skip_csv(csv, s_skip_xo, 1024);
			jit_emit_skip_banner("NS_JIT_SKIP_XO", "XO31 sub-opcodes", s_skip_xo, 1024);
			s_jit_skip_any_armed = true;
		}
		return true;
	}
	if (strcmp(key, "skip_spr") == 0) {
		memset(s_skip_spr, 0, sizeof(s_skip_spr));
		s_skip_spr_checked = 1;
		if (*csv) {
			jit_parse_skip_csv(csv, s_skip_spr, 1024);
			jit_emit_skip_banner("NS_JIT_SKIP_SPR", "SPRs", s_skip_spr, 1024);
		}
		return true;
	}
	if (strcmp(key, "skip_xo63") == 0) {
		memset(s_skip_xo63, 0, sizeof(s_skip_xo63));
		s_skip_xo63_checked = 1;
		if (*csv) {
			jit_parse_skip_csv(csv, s_skip_xo63, 1024);
			jit_emit_skip_banner("NS_JIT_SKIP_XO63", "XO63 sub-opcodes", s_skip_xo63, 1024);
		}
		return true;
	}
	if (strcmp(key, "skip_xo19") == 0) {
		memset(s_skip_xo19, 0, sizeof(s_skip_xo19));
		s_skip_xo19_checked = 1;
		if (*csv) {
			jit_parse_skip_csv(csv, s_skip_xo19, 1024);
			jit_emit_skip_banner("NS_JIT_SKIP_XO19", "XO19 sub-opcodes", s_skip_xo19, 1024);
		}
		return true;
	}
	if (strcmp(key, "skip_vxo") == 0) {
		memset(skip_vxo, 0, sizeof(skip_vxo));
		s_skip_vxo_checked = 1;
		s_skip_vxo_ov_set = true;
		if (*csv) {
			jit_parse_skip_csv(csv, skip_vxo, 2048);
			jit_emit_skip_banner("NS_JIT_SKIP_VXO", "AltiVec sub-opcodes", skip_vxo, 2048);
		}
		return true;
	}
	if (strcmp(key, "skip_vao") == 0) {
		memset(skip_vao, 0, sizeof(skip_vao));
		s_skip_vao_checked = 1;
		s_skip_vao_ov_set = true;
		if (*csv) {
			jit_parse_skip_csv(csv, skip_vao, 64);
			jit_emit_skip_banner("NS_JIT_SKIP_VAO", "AltiVec sub-opcodes", skip_vao, 64);
		}
		return true;
	}
	return false;
}

bool jit_test_skip_opc_or_xo_armed(void)
{
	if (s_skip_opc_ov_set) {
		for (int i = 0; i < 64; i++)
			if (s_skip_opc[i]) return true;
	} else {
		const char *eo = getenv("NS_JIT_SKIP_OPC");
		if (eo && *eo) return true;
	}
	if (s_skip_xo_ov_set) {
		for (int i = 0; i < 1024; i++)
			if (s_skip_xo[i]) return true;
	} else {
		const char *ex = getenv("NS_JIT_SKIP_XO");
		if (ex && *ex) return true;
	}
	return false;
}

bool jit_test_skip_any_vec_armed(void)
{
	if (s_skip_vxo_ov_set) {
		for (int i = 0; i < 2048; i++)
			if (skip_vxo[i]) return true;
	} else {
		const char *evx = getenv("NS_JIT_SKIP_VXO");
		if (evx && *evx) return true;
	}
	if (s_skip_vao_ov_set) {
		for (int i = 0; i < 64; i++)
			if (skip_vao[i]) return true;
	} else {
		const char *eva = getenv("NS_JIT_SKIP_VAO");
		if (eva && *eva) return true;
	}
	return false;
}
/* Lower lswx (XO=533) and stswx (XO=661) inline in the JIT block.
 *
 * WHY: Mac OS 9.2.2 ROM BlockMove executes lswx/stswx pairs millions of times
 * per second (e.g. 0x500f4e70/0x500f4e74). Returning false previously exited
 * the JIT block on every lswx and stswx into fetch_admit_aperture ->
 * ppc_jit_interp_one -> guest_xlate_data (~58-61% of all MacBench C dispatches).
 *
 * CONTRACT (fail-closed parity with execute_load_string/execute_store_string):
 * - nb = XER[25:31] (0..127). nb == 0 skips memory and GPR writes completely.
 * - EA = (rA ? gpr[rA] : 0) + gpr[rB] is computed BEFORE any GPR write so
 *   lswx target ranges overlapping rA/rB match interpreter semantics.
 * - Under XLATE (s_xl_jit_emit): probes ns_xlate_jit_tlb[is_store] with
 *   last_ea = ea + nb - 1 (verifying DR=1, LE=0, ea < 0xfffff000, valid, PR,
 *   single-page containment, and base != 0). On same-page TLB miss, invokes
 *   ns_xlate_jit_miss_stub (which preserves x0-x17, W12, Q0-Q31) and stays in
 *   block if it returns a RAM base > 1. Any straddle, DSI/RO fault, aperture,
 *   MMIO, DR=0, LE=1, or top-page access exits cleanly via emit_inline_interp_call
 *   BEFORE mutating any GPR or guest memory.
 * - Under non-XLATE flat RAM: only emitted when ns_string_x_flat_ram_allowed()
 *   and s_dr0c_block_base_is_jit_mem hold (or standalone harness), with runtime
 *   LE=0, single-page, RAM bounds, and KernelData exclusion checks; anything
 *   else exits via emit_inline_interp_call before mutating state.
 * - Register coherence: dirty RA regs and arena pins are flushed to RSTATE
 *   before any branch; lswx invalidates GPR RA (reloading arena pins if active)
 *   after writing directly to RSTATE->gpr[r]; stswx preserves all RA state.
 * - NOT established: observer-armed or canonical lanes (refused at compile time
 *   so execute_load_string/execute_store_string own all diagnostics). */
static bool emit_string_x(JitCompilerState &jit, bool is_store, uint32_t op, uint32_t pc)
{
#if !defined(PPC_JIT_STANDALONE_HARNESS)
	if (jit_xlate_multi_lanes_refused(is_store) ||
	    ns_string_x_observers_active() ||
	    jit_pointer_chase_armed)
		return false;
	const bool use_xlate = s_xl_jit_emit;
	if (!use_xlate && (!ns_string_x_flat_ram_allowed() || !s_dr0c_block_base_is_jit_mem))
		return false;
#else
	(void)pc;
#endif
	const uint32_t start_reg = is_store ? PPC_RS(op) : PPC_RD(op);
	const uint32_t ra = PPC_RA(op);
	const uint32_t rb = PPC_RB(op);

	auto off19 = [](uint32_t *from, uint32_t *to) -> uint32_t {
		return ((uint32_t)(to - from) & 0x7ffffu) << 5;
	};
	auto off14 = [](uint32_t *from, uint32_t *to) -> uint32_t {
		return ((uint32_t)(to - from) & 0x3fffu) << 5;
	};
	auto off26 = [](uint32_t *from, uint32_t *to) -> uint32_t {
		return (uint32_t)(to - from) & 0x03ffffffu;
	};

	/* Materialize all dirty guest state into RSTATE before any branch so both
	 * stswx reads, lswx nb==0, and slow_exit interpreter re-runs see exact
	 * pre-instruction architectural state. */
	lazy_flush_cr0(jit);
	ns_xl_flush_and_clean(jit);
	if (s_arena_pin_active)
		emit_arena_pin_flush(jit, false);

	/* EA -> W0 (zero-extended in X0), computed before any GPR write. */
	{
		const int hB = ra_ppc_to_host[rb];
		if (hB >= 0)
			emit32(jit, 0x2A0003E0u | ((uint32_t)hB << 16) | RTMP0); /* MOV W0, W(hB) */
		else
			a64_ldr_w_imm(jit.emit, RTMP0, RSTATE, PPCR_GPR(rb));
		if (ra != 0) {
			const int hA = ra_ppc_to_host[ra];
			if (hA >= 0)
				emit32(jit, 0x2A0003E0u | ((uint32_t)hA << 16) | RTMP2); /* MOV W2, W(hA) */
			else
				a64_ldr_w_imm(jit.emit, RTMP2, RSTATE, PPCR_GPR(ra));
			emit32(jit, 0x0B000000u | (RTMP0 << 16) | (RTMP2 << 5) | RTMP0); /* ADD W0, W2, W0 */
		}
	}

	/* nb = XER[25:31] -> W1 (0..127). nb == 0 is a strict no-op (no access, no fault). */
	emit32(jit, 0x39400000u | (PPCR_XER_CNT << 10) | (RSTATE << 5) | RTMP1); /* LDRB W1, [RSTATE, #XER_CNT] */
	emit32(jit, 0x12001800u | (RTMP1 << 5) | RTMP1);                         /* AND  W1, W1, #0x7f */
	uint32_t *br_nb0_done = jit.emit.code_ptr;
	emit32(jit, 0x34000000u | RTMP1);                                        /* CBZ  W1, done */

	/* Track all conditional branches to slow_exit (patched once slow_exit is placed). */
	uint32_t *slow_tbz[4] = {};  int n_slow_tbz = 0;  /* 14-bit TBZ/TBNZ */
	uint32_t *slow_b19[10] = {}; int n_slow_b19 = 0;  /* 19-bit B.cc/CBZ/CBNZ */
#if !defined(PPC_JIT_STANDALONE_HARNESS)
	uint32_t *to_miss = NULL;
#endif

	/* Exclude top page [0xfffff000, 0xffffffff] so ea + nb cannot wrap 32 bits. */
	emit32(jit, 0x3140041Fu | (RTMP0 << 5));                                 /* CMN  W0, #1, LSL #12 */
	slow_b19[n_slow_b19++] = jit.emit.code_ptr;
	emit32(jit, 0x54000002u);                                                /* B.CS slow_exit */

#if !defined(PPC_JIT_STANDALONE_HARNESS)
	if (use_xlate) {
		const uint32_t msr_reg = RSHADOW_TMP;
		emit32(jit, 0xB9400000u | ((PPCR_MSR / 4u) << 10) | (RSTATE << 5) | RSHADOW_TMP);
		slow_tbz[n_slow_tbz++] = jit.emit.code_ptr;
		emit32(jit, 0x36200000u | msr_reg);                                  /* TBZ  Wmsr, #4, slow_exit (DR=0) */
		slow_tbz[n_slow_tbz++] = jit.emit.code_ptr;
		emit32(jit, 0x37000000u | msr_reg);                                  /* TBNZ Wmsr, #0, slow_exit (LE=1) */

		/* Direct-mapped ns_xlate_jit_tlb probe using last_ea = ea + nb - 1 so
		 * valid, page, PR, aperture, and single-page non-straddle are checked in one EOR. */
		(void)ns_xl_leaf_fastfill_enabled();
		emit32(jit, xl_tlb_ubfx_insn(is_store, RTMP0, RSHADOW_BASE)); /* UBFX W10, W0, #12, #11(ld)/#9(st) */
		const uintptr_t table = (uintptr_t)(is_store ? &ns_xlate_jit_tlb.st[0] : &ns_xlate_jit_tlb.ld[0]);
		const int64_t page_delta = (int64_t)(table >> 12) - (int64_t)((uintptr_t)jit.emit.code_ptr >> 12);
		if ((table & 0xfffu) == 0 && page_delta >= -(1ll << 20) && page_delta < (1ll << 20)) {
			const uint32_t imm = (uint32_t)page_delta & 0x1fffffu;
			emit32(jit, 0x90000000u | ((imm & 3u) << 29) | ((imm >> 2) << 5) | 16u); /* ADRP X16, table */
		} else {
			emit_load_imm64(jit, 16, (uint64_t)table);
		}
		emit32(jit, 0x8B000000u | (RSHADOW_BASE << 16) | (4u << 10) | (16u << 5) | 16u); /* ADD X16, X16, X10, LSL #4 */
		emit32(jit, 0xA9400000u | (RSHADOW_BASE << 10) | (16u << 5) | 17u);              /* LDP X17, X10, [X16] */
		emit32(jit, 0x51000400u | (RTMP1 << 5) | RTMP2);                                 /* SUB W2, W1, #1 */
		emit32(jit, 0x0B000000u | (RTMP2 << 16) | (RTMP0 << 5) | RSHADOW_NZCV);          /* ADD W9, W0, W2 (last_ea) */
		emit32(jit, 0x32000000u | (11u << 10) | (RSHADOW_NZCV << 5) | RSHADOW_NZCV);     /* ORR W9, W9, #0xfff */
		emit32(jit, 0x33000000u | (14u << 16) | (14u << 10) | (msr_reg << 5) | RSHADOW_NZCV); /* BFXIL W9, Wmsr, #14, #1 */
		emit32(jit, 0xCA400000u | (17u << 16) | (32u << 10) | (RSHADOW_NZCV << 5) | 17u); /* EOR X17, X9, X17, LSR #32 */
		to_miss = jit.emit.code_ptr;
		emit32(jit, 0xB5000000u | 17u);                                                  /* CBNZ X17, tlb_miss */
	} else
#endif
	{
		/* Flat RAM path (non-XLATE opcode harness / standalone rom-harness). */
		emit32(jit, 0xB9400000u | ((PPCR_MSR / 4u) << 10) | (RSTATE << 5) | RSHADOW_TMP);
		slow_tbz[n_slow_tbz++] = jit.emit.code_ptr;
		emit32(jit, 0x37000000u | RSHADOW_TMP);                              /* TBNZ W11, #0, slow_exit (LE=1) */
		emit32(jit, 0x51000400u | (RTMP1 << 5) | RTMP2);                     /* SUB  W2, W1, #1 */
		emit32(jit, 0x0B000000u | (RTMP2 << 16) | (RTMP0 << 5) | RSHADOW_NZCV); /* ADD W9, W0, W2 (last_ea) */
		emit32(jit, 0x4A000000u | (RSHADOW_NZCV << 16) | (RTMP0 << 5) | 16u); /* EOR W16, W0, W9 */
		emit32(jit, 0x530C7C00u | (16u << 5) | 16u);                         /* LSR  W16, W16, #12 */
		slow_b19[n_slow_b19++] = jit.emit.code_ptr;
		emit32(jit, 0x35000000u | 16u);                                      /* CBNZ W16, slow_exit (straddle) */
#if !defined(PPC_JIT_STANDALONE_HARNESS)
		/* Verify [ea, last_ea] lies strictly inside [RAMBase + 0x3000, RAMBase + RAMSize)
		 * and disjoint from KernelData [0x5fffe000, 0x60000000) / [0x68ffe000, 0x69000000). */
		emit_load_imm64(jit, 16, (uint64_t)(uintptr_t)&RAMBase);
		a64_ldr_w_imm(jit.emit, 16, 16, 0);                                       /* X16 = RAMBase */
		emit32(jit, 0x91400C00u | (16u << 5) | 17u);                         /* ADD  X17, X16, #3, LSL #12 */
		emit32(jit, 0xEB00001Fu | (17u << 16) | (RTMP0 << 5));               /* CMP  X0, X17 */
		slow_b19[n_slow_b19++] = jit.emit.code_ptr;
		emit32(jit, 0x54000003u);                                            /* B.LO slow_exit */
		emit_load_imm64(jit, 17, (uint64_t)(uintptr_t)&RAMSize);
		a64_ldr_w_imm(jit.emit, 17, 17, 0);                                       /* X17 = RAMSize */
		emit32(jit, 0x8B000000u | (17u << 16) | (16u << 5) | 16u);           /* ADD  X16, X16, X17 */
		emit32(jit, 0xEB00001Fu | (16u << 16) | (RSHADOW_NZCV << 5));        /* CMP  X9, X16 */
		slow_b19[n_slow_b19++] = jit.emit.code_ptr;
		emit32(jit, 0x54000002u);                                            /* B.HS slow_exit */
		emit_load_imm32(jit, 16, (int32_t)0x5fffe000u);
		emit32(jit, 0x4B000000u | (16u << 16) | (RTMP0 << 5) | 16u);         /* SUB  W16, W0, W16 */
		emit32(jit, 0x7140081Fu | (16u << 5));                               /* CMP  W16, #2, LSL #12 */
		slow_b19[n_slow_b19++] = jit.emit.code_ptr;
		emit32(jit, 0x54000003u);                                            /* B.LO slow_exit */
		emit_load_imm32(jit, 16, (int32_t)0x68ffe000u);
		emit32(jit, 0x4B000000u | (16u << 16) | (RTMP0 << 5) | 16u);         /* SUB  W16, W0, W16 */
		emit32(jit, 0x7140081Fu | (16u << 5));                               /* CMP  W16, #2, LSL #12 */
		slow_b19[n_slow_b19++] = jit.emit.code_ptr;
		emit32(jit, 0x54000003u);                                            /* B.LO slow_exit */
#endif
		emit32(jit, 0xAA0003E0u | (RMEMBASE << 16) | RSHADOW_BASE);          /* MOV  X10, RMEMBASE */
	}

	/* fast_copy: X10 holds host base (so X10 + X0 = host byte 0), W1 = nb (1..127). */
#if !defined(PPC_JIT_STANDALONE_HARNESS)
	uint32_t *fast_copy = jit.emit.code_ptr;
#endif
	emit32(jit, 0x8B204000u | (RTMP0 << 16) | (RSHADOW_BASE << 5) | RSHADOW_BASE); /* ADD X10, X10, W0, UXTW */
	emit32(jit, 0x52800000u | (start_reg << 5) | RTMP2);                           /* MOVZ W2, #start_reg */
	emit32(jit, 0x53027C00u | (RTMP1 << 5) | RTMP3);                               /* LSR  W3, W1, #2 */
	uint32_t *br_no_words = jit.emit.code_ptr;
	emit32(jit, 0x34000000u | RTMP3);                                              /* CBZ  W3, tail_check */

	uint32_t *word_loop = jit.emit.code_ptr;
	if (!is_store) {
		emit32(jit, 0xB8404400u | (RSHADOW_BASE << 5) | 4u);                       /* LDR  W4, [X10], #4 */
		emit32(jit, 0x5AC00800u | (4u << 5) | 4u);                                 /* REV  W4, W4 */
		emit32(jit, 0xB8207800u | (RTMP2 << 16) | (RSTATE << 5) | 4u);             /* STR  W4, [X20, X2, LSL #2] */
	} else {
		emit32(jit, 0xB8607800u | (RTMP2 << 16) | (RSTATE << 5) | 4u);             /* LDR  W4, [X20, X2, LSL #2] */
		emit32(jit, 0x5AC00800u | (4u << 5) | 4u);                                 /* REV  W4, W4 */
		emit32(jit, 0xB8004400u | (RSHADOW_BASE << 5) | 4u);                       /* STR  W4, [X10], #4 */
	}
	emit32(jit, 0x11000400u | (RTMP2 << 5) | RTMP2);                               /* ADD  W2, W2, #1 */
	emit32(jit, 0x12001000u | (RTMP2 << 5) | RTMP2);                               /* AND  W2, W2, #31 */
	emit32(jit, 0x71000400u | (RTMP3 << 5) | RTMP3);                               /* SUBS W3, W3, #1 */
	emit32(jit, 0x54000001u | off19(jit.emit.code_ptr, word_loop));                     /* B.NE word_loop */

	uint32_t *tail_check = jit.emit.code_ptr;
	*br_no_words |= off19(br_no_words, tail_check);
	emit32(jit, 0x12000400u | (RTMP1 << 5) | RTMP3);                               /* AND  W3, W1, #3 */
	uint32_t *br_no_tail = jit.emit.code_ptr;
	emit32(jit, 0x34000000u | RTMP3);                                              /* CBZ  W3, post_copy */

	if (!is_store) {
		emit32(jit, 0x39400000u | (0u << 10) | (RSHADOW_BASE << 5) | 4u);          /* LDRB W4, [X10, #0] */
		emit32(jit, 0x53081C00u | (4u << 5) | 4u);                                 /* LSL  W4, W4, #24 */
		emit32(jit, 0x7100081Fu | (RTMP3 << 5));                                   /* CMP  W3, #2 */
		uint32_t *br_t1 = jit.emit.code_ptr; emit32(jit, 0x54000003u);                  /* B.LO tail_store */
		emit32(jit, 0x39400000u | (1u << 10) | (RSHADOW_BASE << 5) | 5u);          /* LDRB W5, [X10, #1] */
		emit32(jit, 0x2A000000u | (5u << 16) | (16u << 10) | (4u << 5) | 4u);      /* ORR  W4, W4, W5, LSL #16 */
		uint32_t *br_t2 = jit.emit.code_ptr; emit32(jit, 0x54000000u);                  /* B.EQ tail_store */
		emit32(jit, 0x39400000u | (2u << 10) | (RSHADOW_BASE << 5) | 5u);          /* LDRB W5, [X10, #2] */
		emit32(jit, 0x2A000000u | (5u << 16) | (8u << 10) | (4u << 5) | 4u);       /* ORR  W4, W4, W5, LSL #8 */
		uint32_t *tail_store = jit.emit.code_ptr;
		*br_t1 |= off19(br_t1, tail_store);
		*br_t2 |= off19(br_t2, tail_store);
		emit32(jit, 0xB8207800u | (RTMP2 << 16) | (RSTATE << 5) | 4u);             /* STR  W4, [X20, X2, LSL #2] */
	} else {
		emit32(jit, 0xB8607800u | (RTMP2 << 16) | (RSTATE << 5) | 4u);             /* LDR  W4, [X20, X2, LSL #2] */
		emit32(jit, 0x53187C00u | (4u << 5) | 5u);                                 /* LSR  W5, W4, #24 */
		emit32(jit, 0x39000000u | (0u << 10) | (RSHADOW_BASE << 5) | 5u);          /* STRB W5, [X10, #0] */
		emit32(jit, 0x7100081Fu | (RTMP3 << 5));                                   /* CMP  W3, #2 */
		uint32_t *br_t1 = jit.emit.code_ptr; emit32(jit, 0x54000003u);                  /* B.LO post_copy */
		emit32(jit, 0x53107C00u | (4u << 5) | 5u);                                 /* LSR  W5, W4, #16 */
		emit32(jit, 0x39000000u | (1u << 10) | (RSHADOW_BASE << 5) | 5u);          /* STRB W5, [X10, #1] */
		uint32_t *br_t2 = jit.emit.code_ptr; emit32(jit, 0x54000000u);                  /* B.EQ post_copy */
		emit32(jit, 0x53087C00u | (4u << 5) | 5u);                                 /* LSR  W5, W4, #8 */
		emit32(jit, 0x39000000u | (2u << 10) | (RSHADOW_BASE << 5) | 5u);          /* STRB W5, [X10, #2] */
		uint32_t *st_tail_end = jit.emit.code_ptr;
		*br_t1 |= off19(br_t1, st_tail_end);
		*br_t2 |= off19(br_t2, st_tail_end);
	}

	uint32_t *post_copy = jit.emit.code_ptr;
	*br_no_tail |= off19(br_no_tail, post_copy);
	if (!is_store && s_arena_pin_active)
		emit_arena_pin_preload(jit);
	uint32_t *br_fast_done = jit.emit.code_ptr;
	emit32(jit, 0x14000000u);                                                      /* B done */

#if !defined(PPC_JIT_STANDALONE_HARNESS)
	if (use_xlate) {
		uint32_t *tlb_miss = jit.emit.code_ptr;
		*to_miss |= off19(to_miss, tlb_miss);
		/* Aperture hit (X17 == 0x200) routes straight to slow_exit without miss stub. */
		emit32(jit, 0xF108023Fu);                                                  /* CMP  X17, #0x200 */
		slow_b19[n_slow_b19++] = jit.emit.code_ptr;
		emit32(jit, 0x54000000u);                                                  /* B.EQ slow_exit */
		/* Short-circuit cross-page straddles straight to slow_exit before
		 * paying the full ns_xlate_jit_miss_stub register save/restore. */
		emit32(jit, 0x4A000000u | (RSHADOW_NZCV << 16) | (RTMP0 << 5) | 16u);      /* EOR  W16, W0, W9 */
		emit32(jit, 0x530C7C00u | (16u << 5) | 16u);                               /* LSR  W16, W16, #12 */
		slow_b19[n_slow_b19++] = jit.emit.code_ptr;
		emit32(jit, 0x35000000u | 16u);                                            /* CBNZ W16, slow_exit */
		emit32(jit, 0xF81F0FFEu);                                                  /* STR  X30, [SP, #-16]! */
		emit32(jit, 0x2A0003E0u | (RTMP0 << 16) | 16u);                            /* MOV  W16, W0 (ea) */
		if (is_store)
			emit32(jit, 0x11000000u | (0x100u << 10) | (RTMP1 << 5) | 17u);        /* ADD  W17, W1, #0x100 */
		else
			emit32(jit, 0x2A0003E0u | (RTMP1 << 16) | 17u);                        /* MOV  W17, W1 */
		emit_load_imm64(jit, RSHADOW_BASE, (uint64_t)(uintptr_t)&ns_xlate_jit_miss_stub);
		emit32(jit, 0xD63F0000u | (RSHADOW_BASE << 5));                            /* BLR  X10 */
		emit32(jit, 0xF84107FEu);                                                  /* LDR  X30, [SP], #16 */
		emit32(jit, 0xF100041Fu | (RSHADOW_BASE << 5));                            /* CMP  X10, #1 */
		slow_b19[n_slow_b19++] = jit.emit.code_ptr;
		emit32(jit, 0x54000009u);                                                  /* B.LS slow_exit (0=fault, 1=keep) */
		emit32(jit, 0x14000000u | off26(jit.emit.code_ptr, fast_copy));                 /* B    fast_copy */
	}
#endif

	/* slow_exit: re-run this instruction through the interpreter from exact
	 * pre-instruction architectural state (all dirty regs and arena pins were
	 * already flushed above; nothing was mutated before branching here). */
	uint32_t *slow_exit = jit.emit.code_ptr;
	for (int k = 0; k < n_slow_tbz; ++k)
		*slow_tbz[k] |= off14(slow_tbz[k], slow_exit);
	for (int k = 0; k < n_slow_b19; ++k)
		*slow_b19[k] |= off19(slow_b19[k], slow_exit);
	{
		const uint8_t r24_slow_saved = gs_r24_save();
		if (s_arena_pin_active)
			gs_r24_set(jit, GS_R24_MEM_X20);
		emit_vscr_sat_qc_flush(jit);
		emit_inline_interp_call(jit, op, pc, JIT_EXIT_WHY_XLATE_SLOW);
		gs_r24_restore(jit, r24_slow_saved);
	}

	uint32_t *done = jit.emit.code_ptr;
	*br_nb0_done |= off19(br_nb0_done, done);
	*br_fast_done |= off26(br_fast_done, done);

	if (!is_store) {
		ra_reset();
		if (s_arena_pin_active) {
			ra_bind_arena_pins();
			gs_r24_set(jit, GS_R24_REG_BASE + 21);
		}
	}
	return true;
}

bool jit_signed_update_direct()
{
	static const bool enabled = [] {
		const char *e = getenv("NS_JIT_SIGNED_UPDATE_DIRECT");
		const bool on = !(e && strcmp(e, "0") == 0);
		if (!on) fprintf(stderr, "[JIT-SIGNED-UPDATE] direct=0\n");
		return on;
	}();
	return enabled;
}

static bool jit_load_direct_dest_enabled()
{
	static const bool enabled = [] {
		const char *e = getenv("NS_JIT_LOAD_DIRECT_DEST");
		return !(e && strcmp(e, "0") == 0);
	}();
	return enabled;
}

static bool jit_mulli_strength_enabled()
{
	static const bool enabled = [] {
		const char *e = getenv("NS_JIT_MULLI_STRENGTH");
		return !(e && strcmp(e, "0") == 0);
	}();
	return enabled;
}

/* Strength-reduce 32-bit wrapping mulli W(hD) = W(hA) * k (k in int16_t range).
 * Every sequence uses 32-bit W-form ops (preserving the #1925 zero-extension
 * invariant on X(hD)) and works identically when hD == hA. */
static bool emit_mulli_strength_reduce(JitCompilerState &jit, int hD, int hA, int32_t k)
{
	const uint32_t uD = (uint32_t)hD;
	const uint32_t uA = (uint32_t)hA;
	if (k == 0) {
		a64_movz(jit.emit, hD, 0, 0);
		return true;
	}
	if (k == 1) {
		if (hD != hA)
			emit32(jit, 0x2A0003E0u | (uA << 16) | uD); /* MOV Wd, Wa */
		return true;
	}
	if (k == -1) {
		emit32(jit, 0x4B0003E0u | (uA << 16) | uD); /* NEG Wd, Wa (SUB Wd, WZR, Wa) */
		return true;
	}
	if (k > 1) {
		const uint32_t uk = (uint32_t)k;
		if ((uk & (uk - 1u)) == 0u) {
			/* k = +2^s (s in 1..14): LSL Wd, Wa, #s */
			const uint32_t s = (uint32_t)__builtin_ctz(uk);
			emit32(jit, 0x53000000u | ((32u - s) << 16) | ((31u - s) << 10) | (uA << 5) | uD);
			return true;
		}
		if (((uk - 1u) & (uk - 2u)) == 0u) {
			/* k = 2^s + 1 (3, 5, 9, 17, ...): ADD Wd, Wa, Wa, LSL #s */
			const uint32_t s = (uint32_t)__builtin_ctz(uk - 1u);
			emit32(jit, 0x0B000000u | (uA << 16) | (s << 10) | (uA << 5) | uD);
			return true;
		}
		if (((uk + 1u) & uk) == 0u) {
			/* k = 2^s - 1 (7, 15, 31, ...): LSL W0, Wa, #s; SUB Wd, W0, Wa */
			const uint32_t s = (uint32_t)__builtin_ctz(uk + 1u);
			emit32(jit, 0x53000000u | ((32u - s) << 16) | ((31u - s) << 10) | (uA << 5) | RTMP0);
			emit32(jit, 0x4B000000u | (uA << 16) | (RTMP0 << 5) | uD);
			return true;
		}
		if ((uk & 1u) == 0u) {
			/* k = (2^s + 1) * 2^t (6, 10, 12, 20, 24, ...): ADD + LSL */
			const uint32_t t = (uint32_t)__builtin_ctz(uk);
			const uint32_t odd = uk >> t;
			if (odd > 1u && ((odd - 1u) & (odd - 2u)) == 0u) {
				const uint32_t s = (uint32_t)__builtin_ctz(odd - 1u);
				emit32(jit, 0x0B000000u | (uA << 16) | (s << 10) | (uA << 5) | uD);
				emit32(jit, 0x53000000u | ((32u - t) << 16) | ((31u - t) << 10) | (uD << 5) | uD);
				return true;
			}
		}
	} else {
		/* k < -1 (k in [-32768, -2]) */
		const uint32_t neg_k = (uint32_t)(-k);
		if ((neg_k & (neg_k - 1u)) == 0u) {
			/* k = -2^s (s in 1..15, incl. -32768): SUB Wd, WZR, Wa, LSL #s */
			const uint32_t s = (uint32_t)__builtin_ctz(neg_k);
			emit32(jit, 0x4B000000u | (uA << 16) | (s << 10) | (31u << 5) | uD);
			return true;
		}
		const uint32_t p = neg_k + 1u; /* 1 - k */
		if ((p & (p - 1u)) == 0u) {
			/* k = 1 - 2^s (-3, -7, -15, ..., -32767): SUB Wd, Wa, Wa, LSL #s */
			const uint32_t s = (uint32_t)__builtin_ctz(p);
			emit32(jit, 0x4B000000u | (uA << 16) | (s << 10) | (uA << 5) | uD);
			return true;
		}
	}
	return false;
}

// Allocate only after the load and any deferred base writeback. rD may
// alias an input. Both paths keep W1 live across ra_store (including
// eviction), and SXTH writes a zero-extended host W register like MOV.
static void emit_signed_halfword_result(JitCompilerState &jit, int rd, bool direct)
{
	const int dst = direct ? ra_store(jit, rd) : RTMP1;
	emit32(jit, 0x13003C00 | (RTMP1 << 5) | dst); /* SXTH Wd, W1 */
	if (!direct)
		a64_mov_reg(jit.emit, ra_store(jit, rd), RTMP1);
}

/* ---- Compile one PPC instruction ---- */
bool compile_one(JitCompilerState &jit, uint32_t op, uint32_t pc, bool *all_paths_exit, bool segmented) {
	// Initial active policy bridges every memory word, before any native bytes
	// or EA-MMIO backpatch can be emitted. Interpreter exclusion keeps ordinary
	// RAM semantics; the bridge cost is deliberate and not performance-qualified.
	if (ns_core99_native_engine_active() && NsPpcOpcodeHasArchitecturalDataAccess(op))
		return false;
	jit_fatal_source_scope fatal_load_scope(pc, op);
	jit_mmio_source_scope mmio_source_scope(pc);
	if (all_paths_exit)
		*all_paths_exit = false;
#if defined(SHEEPSHAVER) && !defined(PPC_JIT_STANDALONE_HARNESS)
	/* #3599: G3/750 ((PVR >> 16) == 8) has no AltiVec unit (or dst/dstst/dss).
	 * Decline before pjit_unavail_gate_emit_check() and every native emitter so
	 * execute_illegal() delivers 0x700 PROGRAM instead of executing or F20. */
	if (__builtin_expect(ns_cpu_model_is_g3_pvr((uint32_t)PVR), false) &&
	    ns_cpu_model_is_altivec_opcode(op))
		return false;
#endif
	/* #1286 NS_VEC_GATE / #2053 NS_FP_GATE (default off): a gated word is still
	 * compiled natively; pjit_unavail_gate_emit_check() puts one MSR test in
	 * front of the first gated word of each unit in the block. */
	if (__builtin_expect(ns_vec_gate::any_enabled(), false) &&
	    ns_vec_gate::is_gated(op)) {
		emit_flush_live_ca(jit);
		pjit_unavail_gate_emit_check(jit, op, pc);
	}
	uint32_t opc = PPC_OPC(op);
	uint32_t rd, ra, rb;
	int16_t simm;
	uint16_t uimm;
	s_cr0w_compile_pc = pc;   /* NS_JIT_CR0W_LOG: current PPC pc for the CR0-write log */
	s_arena_compile_pc = pc;  /* L3 trace DB: writer-PC filter is decided at codegen time. */
	s_arena_compile_opcode = op;
	arena_stlog_armed();      /* L3 trace DB: parse-once arm (ring ready before first store) */

	/* #1959 step 2 NS_FP_TBSTORE_WATCH (decline mode only; native mode leaves the flag 0 and
	 * notes the native store instead, see emit_fptb_native_note): decline the four double FP
	 * store forms while armed, so
	 * each one runs through the interpreter's execute_fp_loadstore, where the watch is hooked.
	 * WHY here and not a new native hook: the writer PC is unknown, so a PC-range interpreter
	 * force cannot target it, and this declining path is the same inline-interpreter bridge
	 * every unsupported word already takes (return false before any byte is emitted).
	 * Deliberately narrow: stfs/stfsx/vector stores stay native; unarmed this is one flag test. */
	if (__builtin_expect(ns_fptb_force_interp != 0, 0) && ns_fptb_is_double_store_op(op)) {
		++ns_fptb_jit_declined;
		return false;
	}

	/* NS_JIT_SKIP_OPC: force interpreter for specific primary opcodes */
	{
		if (!s_skip_opc_checked) {
			s_skip_opc_checked = 1;
			const char *env = getenv("NS_JIT_SKIP_OPC");
			if (env && *env) {
				jit_parse_skip_csv(env, s_skip_opc, 64);
				jit_emit_skip_banner("NS_JIT_SKIP_OPC", "opcodes", s_skip_opc, 64);
				s_jit_skip_any_armed = true;
			}
		}
		if (s_skip_opc[opc]) return false;
	}

	/* NS_JIT_SKIP_XO: force interpreter for specific XO31 sub-opcodes */
	if (opc == 31) {
		if (!s_skip_xo_checked) {
			s_skip_xo_checked = 1;
			const char *env = getenv("NS_JIT_SKIP_XO");
			if (env && *env) {
				jit_parse_skip_csv(env, s_skip_xo, 1024);
				jit_emit_skip_banner("NS_JIT_SKIP_XO", "XO31 sub-opcodes", s_skip_xo, 1024);
				s_jit_skip_any_armed = true;
			}
		}
		uint32_t xo = (op >> 1) & 0x3FF;
		if (s_skip_xo[xo]) return false;

		/* Operand-level bisection for mfspr/mtspr. This keeps same-binary A/Bs
		 * scoped to one modeled SPR instead of forcing every LR/CTR/XER access
		 * through the interpreter along with the candidate. */
		if (xo == 339 || xo == 467) {
			if (!s_skip_spr_checked) {
				s_skip_spr_checked = 1;
				const char *env = getenv("NS_JIT_SKIP_SPR");
				if (env && *env) {
					jit_parse_skip_csv(env, s_skip_spr, 1024);
					jit_emit_skip_banner("NS_JIT_SKIP_SPR", "SPRs", s_skip_spr, 1024);
				}
			}
			uint32_t spr = ((op >> 16) & 0x1F) | ((op >> 6) & 0x3E0);
			if (s_skip_spr[spr]) return false;
		}
	}

	/* NS_JIT_SKIP_XO63: same as SKIP_XO but for opcode-63 (FP double) sub-opcodes.
	 * Uses both the 10-bit (X-form) and 5-bit (A-form) XO fields. */
	if (opc == 63) {
		if (!s_skip_xo63_checked) {
			s_skip_xo63_checked = 1;
			const char *env = getenv("NS_JIT_SKIP_XO63");
			if (env && *env) {
				jit_parse_skip_csv(env, s_skip_xo63, 1024);
				jit_emit_skip_banner("NS_JIT_SKIP_XO63", "XO63 sub-opcodes", s_skip_xo63, 1024);
			}
		}
		uint32_t xo10 = (op >> 1) & 0x3FF;
		uint32_t xo5 = (op >> 1) & 0x1F;
		if (s_skip_xo63[xo10] || s_skip_xo63[xo5]) return false;
	}

	/* NS_JIT_SKIP_XO19: skip specific opcode-19 (CR/branch) sub-opcodes */
	if (opc == 19) {
		if (!s_skip_xo19_checked) {
			s_skip_xo19_checked = 1;
			const char *env = getenv("NS_JIT_SKIP_XO19");
			if (env && *env) {
				jit_parse_skip_csv(env, s_skip_xo19, 1024);
				jit_emit_skip_banner("NS_JIT_SKIP_XO19", "XO19 sub-opcodes", s_skip_xo19, 1024);
			}
		}
		uint32_t xo19 = (op >> 1) & 0x3FF;
		if (s_skip_xo19[xo19]) return false;
	}

	/* Live host carry (NZCV.C == XER[CA]) entry gate: flush eagerly before
	 * emitting any opcode outside the proven preserve/consume/overwrite sets.
	 * Runs after all early-decline skip checks so declined words still emit
	 * zero bytes here and flush via the caller's lazy_flush_cr0(). */
	if (s_live_ca != JIT_CA_MEM) {
		const PpcLiveCaAction ca_act = ppc_op_live_ca_action(op);
		if (ca_act == LIVE_CA_FLUSH)
			emit_flush_live_ca(jit);
		else if (ca_act == LIVE_CA_OVERWRITE)
			s_live_ca = JIT_CA_MEM;
	}

	switch (opc) {

	case 14: /* addi / li */
	{
		const bool sfx_process_entry = s_sfx_queue_probe_enabled &&
			jit_sfx_process_probe_matches_runtime(pc, op);
		rd = PPC_RD(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
		if (ra == 0) {
			int hD = ra_store(jit, rd);
			emit_load_imm32(jit, hD, (int32_t)simm);
		} else {
			int hA = ra_load(jit, ra);
			int hD = ra_store(jit, rd);
			emit_add_imm32(jit, hD, hA, (int32_t)simm);
		}
		if (sfx_process_entry) {
			s_sfx_process_probe_compile_matches++;
			if (!s_sfx_process_probe_resolved_pc)
				s_sfx_process_probe_resolved_pc = pc;
			emit_sfx_process_probe(jit);
		}
		return true;
	}

	case 15: /* addis / lis */
	{
		rd = PPC_RD(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
		if (ra == 0) {
			int hD = ra_store(jit, rd);
			emit_load_imm32(jit, hD, (int32_t)simm << 16);
		} else {
			int hA = ra_load(jit, ra);
			int hD = ra_store(jit, rd);
			emit_load_imm32(jit, RTMP0, (int32_t)simm << 16);
			emit32(jit, 0x0B000000 | (RTMP0 << 16) | (hA << 5) | hD);
		}
		return true;
	}

	case 23: /* rlwnm rA,rS,rB,MB,ME (rotate left word then AND mask) */
	{
		uint32_t rs = PPC_RS(op);
		ra = PPC_RA(op);
		rb = (op >> 11) & 0x1F;
		uint32_t mb = (op >> 6) & 0x1F;
		uint32_t me = (op >> 1) & 0x1F;
		int hS = ra_load(jit, rs);
		int hB = ra_load(jit, rb);
		int hA = ra_store(jit, ra);
		/* Rotate left by rB: ROR Wd,Wn,Wm with negated count */
		emit32(jit, 0x4B0003E0 | (hB << 16) | RTMP0); /* NEG RTMP0,W(hB) (32-count) */
		emit32(jit, 0x1AC02C00 | (RTMP0 << 16) | (hS << 5) | hA); /* ROR Wd,Wn,Wm */
		uint32_t mask = 0;
		if (mb <= me) { for (uint32_t i = mb; i <= me; i++) mask |= (0x80000000U >> i); }
		else { for (uint32_t i = 0; i <= me; i++) mask |= (0x80000000U >> i);
		       for (uint32_t i = mb; i <= 31; i++) mask |= (0x80000000U >> i); }
		if (mask != 0xFFFFFFFF)
			emit_and_imm32(jit, hA, hA, mask, RTMP0);
		if (op & 1) lazy_update_cr0(jit, hA);
		return true;
	}

	case 24: /* ori (and NOP = ori 0,0,0) */
	{
		ra = PPC_RA(op); rd = PPC_RS(op); uimm = PPC_UIMM(op);
		if (rd == 0 && ra == 0 && uimm == 0) return true; /* NOP */
		int hS = ra_load(jit, rd); int hA = ra_store(jit, ra); /* load before store: rd may == ra */
		if (uimm) {
			emit_orr_imm32(jit, hA, hS, (uint32_t)uimm, RTMP0);
		} else if (hS != hA) {
			a64_mov_reg(jit.emit, hA, hS);
		}
		return true;
	}

	case 25: /* oris */
	{
		ra = PPC_RA(op); rd = PPC_RS(op); uimm = PPC_UIMM(op);
		int hS = ra_load(jit, rd); int hA = ra_store(jit, ra);
		if (uimm) {
			emit_orr_imm32(jit, hA, hS, (uint32_t)uimm << 16, RTMP0);
		} else if (hS != hA) {
			a64_mov_reg(jit.emit, hA, hS);
		}
		return true;
	}

	case 26: /* xori rA,rS,UIMM */
	{
		ra = PPC_RA(op); rd = PPC_RS(op); uimm = PPC_UIMM(op);
		int hS = ra_load(jit, rd); int hA = ra_store(jit, ra);
		if (uimm) {
			emit_eor_imm32(jit, hA, hS, (uint32_t)uimm, RTMP0);
		} else if (hS != hA) {
			a64_mov_reg(jit.emit, hA, hS);
		}
		return true;
	}

	case 27: /* xoris rA,rS,UIMM */
	{
		ra = PPC_RA(op); rd = PPC_RS(op); uimm = PPC_UIMM(op);
		int hS = ra_load(jit, rd); int hA = ra_store(jit, ra);
		if (uimm) {
			emit_eor_imm32(jit, hA, hS, (uint32_t)uimm << 16, RTMP0);
		} else if (hS != hA) {
			a64_mov_reg(jit.emit, hA, hS);
		}
		return true;
	}

	case 28: /* andi. */
	{
		ra = PPC_RA(op); rd = PPC_RS(op); uimm = PPC_UIMM(op);
		int hS = ra_load(jit, rd); int hA = ra_store(jit, ra);
		if (!__builtin_expect(cr0w_enabled(), false) && (s_dead_cr_mask & 1u) != 0) {
			emit_and_imm32(jit, hA, hS, (uint32_t)uimm, RTMP0);
		} else {
			emit_ands_imm32(jit, hA, hS, (uint32_t)uimm, RTMP0);
			emit_update_cr0_from_nz(jit, true); /* ANDS sets N,Z with V=0 */
		}
		return true;
	}

	case 29: /* andis. — rA = rS & (UIMM << 16), always updates CR0 */
	{
		ra = PPC_RA(op); rd = PPC_RS(op); uimm = PPC_UIMM(op);
		int hS = ra_load(jit, rd); int hA = ra_store(jit, ra);
		if (!__builtin_expect(cr0w_enabled(), false) && (s_dead_cr_mask & 1u) != 0) {
			emit_and_imm32(jit, hA, hS, (uint32_t)uimm << 16, RTMP0);
		} else {
			emit_ands_imm32(jit, hA, hS, (uint32_t)uimm << 16, RTMP0);
			emit_update_cr0_from_nz(jit, true);
		}
		return true;
	}

	case 31: { /* XO-form extended opcodes */
		uint32_t xo = PPC_XO(op);
		rd = PPC_RD(op); ra = PPC_RA(op); rb = PPC_RB(op);
		switch (xo) {
		/* S1 INVARIANT (T3, ★B4 static guard) — mtmsr/mtsr/mtsrin MUST fall back to
		 * the interpreter (return false → end block). The interpreter's execute_*
		 * is what programs the live paged-MMU shadow (ppc-execute.cpp pml_live_notify_*)
		 * AND the real regs() MMU state. Inlining any of these in the JIT would leave
		 * the shadow (and regs) unprogrammed when the JIT is warm — a silent MMU
		 * desync. These return false TODAY via the switch default; the explicit cases
		 * make the dependency loud so a future inline-handler trips review here.
		 * (mtspr SDR1/BAT — xo 467 — likewise falls back below for non-LR/CTR/XER SPRs.) */
		case 146: /* mtmsr */
		case 210: /* mtsr  */
		case 242: /* mtsrin */
			jit_xo_miss[(op >> 1) & 0x3FF]++;   /* keep miss-telemetry parity with the default arm */
			return false;
		case 0: /* cmp (cmpw crD,rA,rB) — signed compare */
		{
			uint32_t crd = (op >> 23) & 0x7;
			if ((s_dead_cr_mask & (1u << crd)) != 0) return true;
			int hA = ra_load(jit, ra); int hB = ra_load(jit, rb);
			lazy_flush_cr0(jit); /* before the compare: materializing CR0 clobbers NZCV */
			emit32(jit, 0x6B000000 | (hB << 16) | (hA << 5) | 0x1F); /* SUBS WZR,Wn,Wm */
			emit_cr_field_from_nzcv(jit, crd, 0xB /* LT */, 0xC /* GT */);
			return true;
		}
		case 266: /* add / add. */
		{	int hA = ra_load(jit, ra); int hB = ra_load(jit, rb); int hD = ra_store(jit, rd);
			if ((op & 1) && ((s_dead_cr_mask & 1u) == 0 || __builtin_expect(cr0w_enabled(), false))) {
				emit32(jit, 0x2B000000 | (hB << 16) | (hA << 5) | hD); /* ADDS Wd,Wn,Wm */
				emit_update_cr0_from_nz(jit, false);
			} else {
				emit32(jit, 0x0B000000 | (hB << 16) | (hA << 5) | hD); /* ADD Wd,Wn,Wm */
			}
			return true;
		}
		case 40: /* subf (rD = rB - rA) */
		{	int hB = ra_load(jit, rb); int hA = ra_load(jit, ra); int hD = ra_store(jit, rd);
			if ((op & 1) && ((s_dead_cr_mask & 1u) == 0 || __builtin_expect(cr0w_enabled(), false))) {
				emit32(jit, 0x6B000000 | (hA << 16) | (hB << 5) | hD); /* SUBS */
				emit_update_cr0_from_nz(jit, false);
			} else {
				emit32(jit, 0x4B000000 | (hA << 16) | (hB << 5) | hD); /* SUB */
			}
			return true;
		}
		case 28: /* and */
		{	int hS = ra_load(jit, PPC_RS(op)); int hB = ra_load(jit, rb); int hA = ra_store(jit, ra);
			if ((op & 1) && ((s_dead_cr_mask & 1u) == 0 || __builtin_expect(cr0w_enabled(), false))) {
				emit32(jit, 0x6A000000 | (hB << 16) | (hS << 5) | hA); /* ANDS Wd,Wn,Wm */
				emit_update_cr0_from_nz(jit, true);
			} else {
				emit32(jit, 0x0A000000 | (hB << 16) | (hS << 5) | hA); /* AND Wd,Wn,Wm */
			}
			return true;
		}
		case 444: /* or / or. (also mr) */
		{	int hS = ra_load(jit, PPC_RS(op)); int hB = ra_load(jit, rb); int hA = ra_store(jit, ra);
			emit32(jit, 0x2A000000 | (hB << 16) | (hS << 5) | hA); /* ORR Wd,Wn,Wm */
			if (op & 1) lazy_update_cr0(jit, hA);
			return true;
		}
		case 316: /* xor */
		{	int hS = ra_load(jit, PPC_RS(op)); int hB = ra_load(jit, rb); int hA = ra_store(jit, ra);
			emit32(jit, 0x4A000000 | (hB << 16) | (hS << 5) | hA); /* EOR Wd,Wn,Wm */
			if (op & 1) lazy_update_cr0(jit, hA);
			return true;
		}
		case 104: /* neg / neg. */
		{	int hA = ra_load(jit, ra); int hD = ra_store(jit, rd);
			if ((op & 1) && ((s_dead_cr_mask & 1u) == 0 || __builtin_expect(cr0w_enabled(), false))) {
				emit32(jit, 0x6B0003E0 | (hA << 16) | hD); /* NEGS Wd,Wm */
				emit_update_cr0_from_nz(jit, false);
			} else {
				emit32(jit, 0x4B0003E0 | (hA << 16) | hD); /* NEG Wd,Wm */
			}
			return true;
		}
		case 26: /* cntlzw */
		{	int hS = ra_load(jit, PPC_RS(op)); int hA = ra_store(jit, ra);
			emit32(jit, 0x5AC01000 | (hS << 5) | hA); /* CLZ Wd, Wn */
			if (op & 1) lazy_update_cr0(jit, hA);
			return true;
		}
		case 922: /* extsh */
		{	int hS = ra_load(jit, PPC_RS(op)); int hA = ra_store(jit, ra);
			emit32(jit, 0x13003C00 | (hS << 5) | hA); /* SXTH Wd, Wn */
			if (op & 1) lazy_update_cr0(jit, hA);
			return true;
		}
		case 954: /* extsb */
		{	int hS = ra_load(jit, PPC_RS(op)); int hA = ra_store(jit, ra);
			emit32(jit, 0x13001C00 | (hS << 5) | hA); /* SXTB Wd, Wn */
			if (op & 1) lazy_update_cr0(jit, hA);
			return true;
		}
		case 747: /* mullwo rD,rA,rB (OE=1: multiply with overflow detection)
		         * Backlog A3 fix: was case 715 (wrong XO), never matched.
		         * Overflow: SMULL to 64 bits, compare high word with sign
		         * extension of low word (same technique as Dolphin/MAME). */
		{	int hA = ra_load(jit, ra); int hB = ra_load(jit, rb); int hD = ra_store(jit, rd);
			/* SMULL X0, W(hA), W(hB) — 64-bit signed product */
			emit32(jit, 0x9B207C00 | (hB << 16) | (hA << 5) | RTMP0);
			emit32(jit, 0x2A0003E0 | (RTMP0 << 16) | hD); /* MOV W(hD), W0 — low 32 bits */
			/* Overflow: sign-extend bit 31 and compare with actual high word */
			emit32(jit, 0x935FFC00 | (RTMP0 << 5) | RTMP1); /* ASR X1, X0, #31 */
			emit32(jit, 0xEB80801F | (RTMP0 << 16) | (RTMP1 << 5)); /* CMP X1, X0 ASR #32 */
			emit32(jit, 0x1A9F07E0 | RTMP2); /* CSET W2, NE — OV = high != sign-ext */
			emit32(jit, 0x39000000 | (PPCR_XER_OV << 10) | (RSTATE << 5) | RTMP2); /* STRB OV */
			/* SO |= OV (sticky); keep updated SO in RTMP3 for Rc=1 CR0 fast path */
			emit32(jit, 0x39400000 | (PPCR_XER_SO << 10) | (RSTATE << 5) | RTMP3); /* LDRB SO */
			emit32(jit, 0x2A000000 | (RTMP2 << 16) | (RTMP3 << 5) | RTMP3); /* ORR */
			emit32(jit, 0x39000000 | (PPCR_XER_SO << 10) | (RSTATE << 5) | RTMP3); /* STRB SO */
			if (op & 1) {
				if (__builtin_expect(cr0w_enabled(), false) || (s_dead_cr_mask & 1u) == 0) {
					emit32(jit, 0x7100001F | (hD << 5)); /* CMP W(hD), #0 (preserves RTMP3) */
					emit_update_cr0_from_nz(jit, true, RTMP3);
				}
			}
			return true;
		}
		case 235: /* mullw */
		{	int hA = ra_load(jit, ra); int hB = ra_load(jit, rb); int hD = ra_store(jit, rd);
			emit32(jit, 0x1B007C00 | (hB << 16) | (hA << 5) | hD); /* MUL Wd,Wn,Wm */
			if (op & 1) lazy_update_cr0(jit, hD);
			return true;
		}
		case 491: /* divw */
		{
			/* PPC divw: if rB==0 or (rA==0x80000000 && rB==-1) the result is
			 * architecturally undefined; the reference interpreter returns
			 * (int32)rA >> 31 (all sign bits). Otherwise rA / rB.
			 *
			 * 4-insn hot path (zero post-SDIV CSEL stalls, single not-taken branch):
			 *   ADD W0, W(hB), #1        ; 0 if rB==-1, 1 if rB==0
			 *   CMP W0, #1               ; unsigned <= 1 iff rB in {-1, 0}
			 *   B.LS cold_divw           ; out-of-line fixup (hA still untouched!)
			 *   SDIV W(hD), W(hA), W(hB) ; exact quotient for all other rB */
			int hA = ra_load(jit, ra); int hB = ra_load(jit, rb);
			int hD = ra_store(jit, rd);
			emit32(jit, 0x11000400u | ((uint32_t)hB << 5) | RTMP0); /* ADD W0, W(hB), #1 */
			emit32(jit, 0x7100041Fu | (RTMP0 << 5));                /* CMP W0, #1 */
			uint32_t *br_cold = jit.emit.code_ptr;
			emit32(jit, 0);                                         /* B.LS cold_divw */
			emit32(jit, 0x1AC00C00u | ((uint32_t)hB << 16) | ((uint32_t)hA << 5) | (uint32_t)hD); /* SDIV */
			if (s_divw_cold_enabled && s_divw_cold_count < DIVW_COLD_MAX) {
				s_divw_cold[s_divw_cold_count++] = { br_cold, jit.emit.code_ptr, hA, hD };
			} else {
				uint32_t *br_done = jit.emit.code_ptr;
				emit32(jit, 0);                                     /* B done */
				uint32_t *cold = jit.emit.code_ptr;
				const int32_t cold_off = (int32_t)((uint8_t *)cold - (uint8_t *)br_cold);
				*br_cold = 0x54000009u | (((uint32_t)(cold_off >> 2) & 0x7FFFFu) << 5); /* B.LS */
				emit_divw_cold_body(jit, hA, hD);
				uint32_t *done = jit.emit.code_ptr;
				const int32_t done_off = (int32_t)((uint8_t *)done - (uint8_t *)br_done);
				*br_done = 0x14000000u | ((uint32_t)(done_off >> 2) & 0x03FFFFFFu); /* B */
			}
			if (op & 1) lazy_update_cr0(jit, hD);
			return true;
		}
		case 19: /* mfcr rD */
		{	lazy_flush_cr0(jit);
			int hD = ra_store(jit, rd);
			a64_ldr_w_imm(jit.emit, hD, RSTATE, PPCR_CR);
			return true;
		}
		case 144: /* mtcrf CRM,rS */
		{
			uint32_t crm = (op >> 12) & 0xFF;
			if (crm == 0)
				return true;
			int hS = ra_load(jit, PPC_RS(op));
			if (crm == 0xFF) {
				/* Move entire CR */
				a64_str_w_imm(jit.emit, hS, RSTATE, PPCR_CR);
			} else {
				/* Selective CR field update */
				lazy_flush_cr0(jit);
				a64_ldr_w_imm(jit.emit, RTMP1, RSTATE, PPCR_CR);
				/* Fast path for a single contiguous run of CR fields (covers all
				 * single-field mtocrf and contiguous multi-field masks): UBFX+BFI (3-4 insns). */
				uint32_t lo_f = (uint32_t)__builtin_ctz(crm);
				uint32_t shifted = crm >> lo_f;
				if ((shifted & (shifted + 1u)) == 0) {
					uint32_t nf = (uint32_t)__builtin_popcount(crm);
					uint32_t lsb = lo_f * 4u;
					uint32_t width = nf * 4u;
					if (lsb == 0) {
						/* BFXIL W1, W(hS), #0, #width */
						emit32(jit, 0x33000000u | ((width - 1u) << 10) | ((uint32_t)hS << 5) | RTMP1);
					} else {
						/* UBFX W0, W(hS), #lsb, #width; BFI W1, W0, #lsb, #width */
						emit32(jit, 0x53000000u | (lsb << 16) | ((lsb + width - 1u) << 10) | ((uint32_t)hS << 5) | RTMP0);
						emit32(jit, 0x33000000u | (((32u - lsb) & 31u) << 16) | ((width - 1u) << 10) | (RTMP0 << 5) | RTMP1);
					}
				} else {
					/* General non-contiguous mask: CR ^= (CR ^ rS) & mask (loads mask once). */
					uint32_t mask = 0;
					for (int i = 0; i < 8; i++)
						if (crm & (0x80 >> i)) mask |= (0xF0000000U >> (i * 4));
					emit32(jit, 0x4A000000u | ((uint32_t)hS << 16) | (RTMP1 << 5) | RTMP0); /* EOR W0, W1, W(hS) */
					emit_and_imm32(jit, RTMP0, RTMP0, mask, RTMP2);                         /* AND W0, W0, #mask */
					emit32(jit, 0x4A000000u | (RTMP0 << 16) | (RTMP1 << 5) | RTMP1);        /* EOR W1, W1, W0 */
				}
				a64_str_w_imm(jit.emit, RTMP1, RSTATE, PPCR_CR);
			}
			return true;
		}
		case 339: /* mfspr */
		{
			uint32_t spr = ((op >> 16) & 0x1F) | ((op >> 6) & 0x3E0);
			if (spr == 8) { /* LR */
				int hD = ra_store(jit, rd);
				a64_ldr_w_imm(jit.emit, hD, RSTATE, PPCR_LR);
				return true;
			}
			if (spr == 9) { /* CTR */
				int hD = ra_store(jit, rd);
				a64_ldr_w_imm(jit.emit, hD, RSTATE, PPCR_CTR);
				return true;
			}
			if (spr == 256) { /* VRSAVE */
				int hD = ra_store(jit, rd);
				a64_ldr_w_imm(jit.emit, hD, RSTATE, PPCR_VRSAVE);
				return true;
			}
			if (spr == 1) { /* XER -- pack {so,ov,ca,compare_byte,byte_count} into PPC format */
				static_assert(PPCR_XER_SO % 4 == 0 &&
				              PPCR_XER_OV == PPCR_XER_SO + 1 &&
				              PPCR_XER_CA == PPCR_XER_SO + 2 &&
				              PPCR_XER_CNT == PPCR_XER_SO + 3,
				              "XER bytes must be packed little-endian {SO,OV,CA,CNT}");
				a64_ldr_w_imm(jit.emit, RTMP0, RSTATE, PPCR_XER_SO);                             /* W0 = {CNT,CA,OV,SO} */
				emit32(jit, 0x39400000u | (PPCR_XER_CMP << 10) | (RSTATE << 5) | RTMP1);    /* LDRB W1, XER_CMP (#3249) */
				emit32(jit, 0x53187C00u | (RTMP0 << 5) | RTMP2);                            /* LSR W2, W0, #24 (CNT) */
				emit32(jit, 0x2A000000u | (8u << 10) | (RTMP1 << 16) | (RTMP2 << 5) | RTMP2);  /* ORR W2, W2, W1, LSL #8 */
				emit32(jit, 0x2A000000u | (31u << 10) | (RTMP0 << 16) | (RTMP2 << 5) | RTMP2); /* ORR W2, W2, W0, LSL #31 (SO) */
				emit32(jit, 0x53000000u | (8u << 16) | (8u << 10) | (RTMP0 << 5) | RTMP1);     /* UBFX W1, W0, #8, #1 (OV) */
				emit32(jit, 0x2A000000u | (30u << 10) | (RTMP1 << 16) | (RTMP2 << 5) | RTMP2); /* ORR W2, W2, W1, LSL #30 */
				emit32(jit, 0x53000000u | (16u << 16) | (16u << 10) | (RTMP0 << 5) | RTMP1);   /* UBFX W1, W0, #16, #1 (CA) */
				int hD = ra_store(jit, rd);
				emit32(jit, 0x2A000000u | (29u << 10) | (RTMP1 << 16) | (RTMP2 << 5) | (uint32_t)hD); /* ORR hD, W2, W1, LSL #29 */
				return true;
			}
			/* #2927 WP5 C2: SRR0/SRR1 and SPRG0-3 reads are plain field loads in
			 * execute_mfspr (see the block above compile_one); same shape as LR/CTR. */
			if (((spr == 26 || spr == 27) && jit_sysreg_native_allowed()) ||
			    (spr >= 272 && spr <= 275 && jit_sysreg_sprg_native())) {
				const uint32_t off = spr == 26 ? PPCR_SRR0
				                   : spr == 27 ? PPCR_SRR1
				                   : PPCR_SPRG0 + 4u * (spr - 272u);
				int hD = ra_store(jit, rd);
				a64_ldr_w_imm(jit.emit, hD, RSTATE, off);
				return true;
			}
			/* Unknown SPR: fall back so the interpreter owns privileged/CPU-specific semantics.
			 * Includes THRM1..3 (SPRs 1020..1022, #323 single-model TAU delegation). */
			return false;
		}
		case 467: /* mtspr */
		{
			uint32_t spr = ((op >> 16) & 0x1F) | ((op >> 6) & 0x3E0);
			int hS = ra_load(jit, PPC_RS(op));
			if (spr == 8) { /* LR */
				a64_str_w_imm(jit.emit, hS, RSTATE, PPCR_LR);
				s_lr_shadow_ppc = (int)PPC_RS(op);
				return true;
			}
			if (spr == 9) { /* CTR */
				a64_str_w_imm(jit.emit, hS, RSTATE, PPCR_CTR);
				return true;
			}
			if (spr == 256) { /* VRSAVE */
				a64_str_w_imm(jit.emit, hS, RSTATE, PPCR_VRSAVE);
				return true;
			}
			if (spr == 1) { /* XER -- unpack PPC format into {so,ov,ca,byte_count} + compare_byte */
				emit32(jit, 0x531F7C00u | ((uint32_t)hS << 5) | RTMP0);                            /* LSR W0, hS, #31 (SO) */
				emit32(jit, 0x53000000u | (30u << 16) | (30u << 10) | ((uint32_t)hS << 5) | RTMP1);/* UBFX W1, hS, #30, #1 (OV) */
				emit32(jit, 0x2A000000u | (8u << 10) | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0);      /* ORR W0, W0, W1, LSL #8 */
				emit32(jit, 0x53000000u | (29u << 16) | (29u << 10) | ((uint32_t)hS << 5) | RTMP1);/* UBFX W1, hS, #29, #1 (CA) */
				emit32(jit, 0x2A000000u | (16u << 10) | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0);     /* ORR W0, W0, W1, LSL #16 */
				emit_and_imm32(jit, RTMP1, hS, 0x7Fu, RTMP2);                                      /* AND W1, hS, #0x7F (CNT) */
				emit32(jit, 0x2A000000u | (24u << 10) | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0);     /* ORR W0, W0, W1, LSL #24 */
				a64_str_w_imm(jit.emit, RTMP0, RSTATE, PPCR_XER_SO);                                    /* STR {CNT,CA,OV,SO} */
				/* #3249: compare byte = bits 15:8 (UBFX RTMP1, hS, #8, #8; STRB). */
				emit32(jit, 0x53000000u | (8u << 16) | (15u << 10) | ((uint32_t)hS << 5) | RTMP1);
				emit32(jit, 0x39000000u | (PPCR_XER_CMP << 10) | (RSTATE << 5) | RTMP1);
				return true;
			}
			/* #2927 WP5 C2: SPRG0-3 writes are a bare field store in execute_mtspr with no
			 * observer at all; SRR0/SRR1 writes are a bare store once the 2337-history
			 * observer is off (checked at compile time; the closing-rfi observer was
			 * retired in #2210 and the vector excursion observer in #3380). */
			if (spr >= 272 && spr <= 275 && jit_sysreg_sprg_native()) {
				a64_str_w_imm(jit.emit, hS, RSTATE, PPCR_SPRG0 + 4u * (spr - 272u));
				return true;
			}
			if ((spr == 26 || spr == 27) && jit_sysreg_native_allowed() &&
			    !jit_sysreg_srr_observed()) {
				a64_str_w_imm(jit.emit, hS, RSTATE, spr == 26 ? PPCR_SRR0 : PPCR_SRR1);
				return true;
			}
			/* Unknown SPR (incl. SDR1/IBAT/DBAT): fall back so the interpreter owns
			 * privileged/CPU-specific semantics (incl. THRM1..3 SPRs 1020..1022, #323).
			 * S1 INVARIANT (T3, ★B4): the interpreter's execute_mtspr is what programs
			 * the live paged-MMU shadow (pml_live_notify_sdr1/bat) + the real regs()
			 * — do NOT inline SDR1/BAT writes here. */
			return false;
		}
		case 824: /* srawi rA,rS,SH (arithmetic shift right immediate, set CA) */
		{
			uint32_t sh = (op >> 11) & 0x1F;
			uint32_t rs = PPC_RS(op);
			int hS = ra_load(jit, rs);
			int hA = ra_store(jit, ra);
			if (sh == 0) {
				if (hA != hS) a64_mov_reg(jit.emit, hA, hS);
				if (!s_dead_xer_ca)
					emit_set_xer_ca(jit, 0);
			} else if (s_dead_xer_ca) {
				/* XER[CA] proven dead -> single ASR instruction! */
				emit32(jit, 0x13000000u | (sh << 16) | (0x1Fu << 10) | ((uint32_t)hS << 5) | (uint32_t)hA);
			} else {
				/* CA = (rS < 0) && ((rS & ((1<<sh)-1)) != 0).
				 * ((1u << sh) - 1u) for sh in 1..31 is always a 1-insn ARM64 logical imm.
				 * TST + CCMP read hS before ASR writes hA (safe when hA == hS);
				 * ASR preserves NZCV for CSET+STRB (5 insns total). */
				emit_ands_imm32(jit, 31 /* WZR */, hS, (1u << sh) - 1u, RTMP2);      /* TST W(hS), #mask */
				emit32(jit, 0x7A401800u | ((uint32_t)hS << 5));                       /* CCMP W(hS), #0, #0, NE */
				emit32(jit, 0x13000000u | (sh << 16) | (0x1Fu << 10) | ((uint32_t)hS << 5) | (uint32_t)hA); /* ASR */
				emit32(jit, 0x1A9F57E0u | RTMP0);                                     /* CSET W0, MI */
				emit32(jit, 0x39000000u | (PPCR_XER_CA << 10) | (RSTATE << 5) | RTMP0); /* STRB CA */
			}
			if (op & 1) lazy_update_cr0(jit, hA);
			return true;
		}
		case 24: /* slw rA,rS,rB (shift left word) */
		{
			/* PPC slw uses the low 6 bits of rB: counts 0..31 shift, 32..63 give 0.
			 * A 64-bit LSLV uses the same 6 bits, and the LOW word of its result is
			 * exactly that (for n >= 32 every surviving bit lies above bit 31). A
			 * W-form LSLV would not do: it masks the count to 5 bits, so n=32 would
			 * return rS instead of 0.
			 *
			 * #1925: the 64-bit result's UPPER word holds the bits shifted out of
			 * the low word, which breaks the RA zero-extension invariant (see
			 * ra_load) -- a following srw on the same register shifted them back
			 * in (li -1; slw 4; srw 8 gave 0x0fffffff, not 0x00ffffff). Narrow
			 * with MOV Wd,Wd so the cached register is clean again. */
			int hS = ra_load(jit, PPC_RS(op));
			int hB = ra_load(jit, rb);
			int hA = ra_store(jit, ra);
			emit32(jit, 0x9AC02000 | (hB << 16) | (hS << 5) | hA); /* LSLV Xd,Xn,Xm */
			emit32(jit, 0x2A0003E0 | (hA << 16) | hA);             /* MOV Wd,Wd: zero-extend */
			if (op & 1) lazy_update_cr0(jit, hA);
			return true;
		}
		case 536: /* srw rA,rS,rB (shift right word) */
		{
			/* 64-bit LSRV: count >= 32 → result 0. Correct ONLY because rS's
			 * host register is zero-extended (RA invariant at ra_load, #1925):
			 * with stray upper bits a count >= 32 would return them and a count
			 * < 32 would shift them into the low word. The result is a right
			 * shift of a clean value, so it is itself clean. */
			int hS = ra_load(jit, PPC_RS(op));
			int hB = ra_load(jit, rb);
			int hA = ra_store(jit, ra);
			emit32(jit, 0x9AC02400 | (hB << 16) | (hS << 5) | hA); /* LSRV Xd,Xn,Xm */
			if (op & 1) lazy_update_cr0(jit, hA);
			return true;
		}
		case 792: /* sraw rA,rS,rB (arithmetic shift right, set CA) */
		{
			/* PPC sraw uses the low 6 bits of rB: 32..63 fill rA with the sign
			 * and set CA to the sign bit. ARM64 32-bit ASRV masks to 5 bits, so
			 * the whole op, CA included, is done in 64 bits on sext(rS).
			 *
			 * CA = rS<0 && any 1 bit shifted out = sext(rS) != (sext(rS)>>n)<<n,
			 * compared in 64 bits so that n in 32..63 still sees the lost bits.
			 * #1925 audit: the old CA recomputed `result << sh` with a W-form
			 * LSL (count mod 32), which gave CA=0 for rS=-1,n=32 and for
			 * rS=0xfffffffe,n=33 (ISA: 1); and it wrote rA before re-reading
			 * rB, so `sraw rX,rS,rX` used the result as the shift count
			 * (rS=0x80000004,n=1 gave CA=1, ISA: 0). Every read below happens
			 * before rA is written, and rA gets the zero-extended low word (RA
			 * invariant at ra_load). */
			uint32_t rs = PPC_RS(op);
			int hS = ra_load(jit, rs);
			int hB = ra_load(jit, rb);
			emit32(jit, 0x93407C00u | ((uint32_t)hS << 5) | RTMP2);                    /* SXTW X2, W(hS) */
			emit32(jit, 0x9AC02800u | ((uint32_t)hB << 16) | (RTMP2 << 5) | RTMP0);    /* ASRV X0, X2, X(hB) */
			if (!s_dead_xer_ca) {
				emit32(jit, 0x9AC02000u | ((uint32_t)hB << 16) | (RTMP0 << 5) | RTMP1);/* LSLV X1, X0, X(hB) */
				emit32(jit, 0xEB00001Fu | (RTMP2 << 16) | (RTMP1 << 5));               /* CMP X1, X2 */
				emit32(jit, 0x7A401800u | (RTMP2 << 5));                               /* CCMP W2, #0, #0, NE */
				emit32(jit, 0x1A9F57E0u | RTMP1);                                      /* CSET W1, MI */
				emit32(jit, 0x39000000u | (PPCR_XER_CA << 10) | (RSTATE << 5) | RTMP1);/* STRB CA */
			}
			int hA = ra_store(jit, ra);
			emit32(jit, 0x2A0003E0u | (RTMP0 << 16) | (uint32_t)hA); /* MOV W(hA), W0: low word, zero-extended */
			if (op & 1) lazy_update_cr0(jit, hA);
			return true;
		}

		case 32: /* cmpl (cmplw crD,rA,rB) — unsigned compare */
		{
			uint32_t crd = (op >> 23) & 0x7;
			if ((s_dead_cr_mask & (1u << crd)) != 0) return true;
			int hA = ra_load(jit, ra); int hB = ra_load(jit, rb);
			lazy_flush_cr0(jit); /* before the compare: materializing CR0 clobbers NZCV */
			emit32(jit, 0x6B000000 | (hB << 16) | (hA << 5) | 0x1F); /* SUBS WZR,Wn,Wm */
			emit_cr_field_from_nzcv(jit, crd, 0x3 /* CC: unsigned less */, 0x8 /* HI: unsigned greater */);
			return true;
		}

		case 23: /* lwzx rD,rA,rB */
		{	if (ra != 0) {
				int hA = ra_load(jit, ra); int hB = ra_load(jit, rb);
				emit32(jit, 0x0B000000 | (hB << 16) | (hA << 5) | RTMP0); /* ADD W0,W(hA),W(hB) */
			} else {
				int hB = ra_load(jit, rb); a64_mov_reg(jit.emit, RTMP0, hB);
			}
			if (jit_load_direct_dest_enabled() && !lazy_cr0_valid) {
				int hD = ra_reserve_store(jit, rd);
				emit_guest_ldr_w_rev(jit, hD, RTMP0); /* LDR W(hD), [RMEMBASE, X0] + REV */
				ra_commit_store(jit, rd, hD);
			} else {
				emit_guest_ldr_w_rev(jit, RTMP1, RTMP0); /* LDR Wt, [RMEMBASE, X0] + REV */
				int hD = ra_store(jit, rd); a64_mov_reg(jit.emit, hD, RTMP1);
			}
			return true;
		}

		case 6:  /* lvsl vD,rA,rB */
		case 38: /* lvsr vD,rA,rB */
		{	if (ra != 0) {
				int hA = ra_load(jit, ra); int hB = ra_load(jit, rb);
				emit32(jit, 0x0B000000 | (hB << 16) | (hA << 5) | RTMP0); /* EA = rA + rB */
			} else {
				int hB = ra_load(jit, rb); a64_mov_reg(jit.emit, RTMP0, hB);
			}
			emit_lvshift(jit, rd, xo == 6);
			return true;
		}

		case 7:  /* lvebx vD,rA,rB */
		case 39: /* lvehx vD,rA,rB */
		case 71: /* lvewx vD,rA,rB */
		{	if (op & 1) return false;
			if (ra != 0) {
				int hA = ra_load(jit, ra); int hB = ra_load(jit, rb);
				emit32(jit, 0x0B000000 | (hB << 16) | (hA << 5) | RTMP0); /* EA = rA + rB */
			} else {
				int hB = ra_load(jit, rb); a64_mov_reg(jit.emit, RTMP0, hB);
			}
			const uint32_t width = (xo == 7) ? 1u : (xo == 39) ? 2u : 4u;
			if (width > 1u)
				emit_and_imm32(jit, RTMP0, RTMP0, ~(width - 1u), RTMP1);
			emit_lve_element(jit, rd, width);
			return true;
		}

		case 135: /* stvebx vS,rA,rB */
		case 167: /* stvehx vS,rA,rB */
		case 199: /* stvewx vS,rA,rB */
		{	if (op & 1) return false;
			if (ra != 0) {
				int hA = ra_load(jit, ra); int hB = ra_load(jit, rb);
				emit32(jit, 0x0B000000 | (hB << 16) | (hA << 5) | RTMP0); /* EA = rA + rB */
			} else {
				int hB = ra_load(jit, rb); a64_mov_reg(jit.emit, RTMP0, hB);
			}
			const uint32_t width = (xo == 135) ? 1u : (xo == 167) ? 2u : 4u;
			if (width > 1u)
				emit_and_imm32(jit, RTMP0, RTMP0, ~(width - 1u), RTMP1);
			emit_stve_element(jit, PPC_RS(op), width);
			return true;
		}

		case 103: /* lvx vD,rA,rB */
		case 359: /* lvxl vD,rA,rB (cache hint is not guest-visible) */
		{	/* These authenticated ROM operations need the full current-state
			 * admission/16-byte transaction. The fallback caller materializes
			 * lazy CR and dirty GPR/FP state (VR stores are already materialized)
			 * and terminates without a stale successor.
			 * Unconditional by design (#1249): the bailout IS how a pinned site
			 * reaches the custody guard, so any condition on it would be a
			 * condition on custody itself. See the pinned-site block above. */
			if (pjit_vector_pin_bailout(pc, op))
				return false;
			if (ra != 0) {
				int hA = ra_load(jit, ra); int hB = ra_load(jit, rb);
				emit32(jit, 0x0B000000 | (hB << 16) | (hA << 5) | RTMP0); /* EA = rA + rB */
			} else {
				int hB = ra_load(jit, rb); a64_mov_reg(jit.emit, RTMP0, hB);
			}
			emit_and_imm32(jit, RTMP0, RTMP0, ~15u, RTMP1);
			emit_lvx_words(jit, rd);
			return true;
		}

		case 151: /* stwx rS,rA,rB */
		{	int hS = ra_load(jit, PPC_RS(op));
			emit32(jit, 0x5AC00800 | (hS << 5) | RTMP1); /* REV W1, W(hS) */
			if (ra != 0) {
				int hA = ra_load(jit, ra); int hB = ra_load(jit, rb);
				emit32(jit, 0x0B000000 | (hB << 16) | (hA << 5) | RTMP0); /* EA = rA + rB */
			} else {
				int hB = ra_load(jit, rb); emit_mov_ea32(jit, RTMP0, hB);
			}
			emit_guest_word_store(jit, RTMP1, RTMP0);
			emit_arena_stlog(jit, 4, RTMP1, 1);  /* L3: word store, un-REV RTMP1 */
			return true;
		}

		case 231: /* stvx vS,rA,rB */
		case 487: /* stvxl vS,rA,rB (cache hint is not guest-visible) */
		{	/* Same reason as lvx above: four identity host stores bypass both
			 * architectural protection and the complete-span preflight.
			 * NOT a "pair" with lvx -- that older comment was wrong and cost
			 * #1249 real investigation time. TWO pinned sites are stores
			 * (0x500f5108 and 0x50318230, the latter entry #2 of the NanoKernel
			 * per-VR jump table, see #1251), and until #1249 only the first had
			 * a bailout here while the header pinned both. Testing the pin set
			 * rather than one hand-copied address is what closes that class of
			 * gap; unconditional for the same reason as lvx. */
			if (pjit_vector_pin_bailout(pc, op))
				return false;
			if (ra != 0) {
				int hA = ra_load(jit, ra); int hB = ra_load(jit, rb);
				emit32(jit, 0x0B000000 | (hB << 16) | (hA << 5) | RTMP0); /* EA = rA + rB */
			} else {
				int hB = ra_load(jit, rb); a64_mov_reg(jit.emit, RTMP0, hB);
			}
			emit_and_imm32(jit, RTMP0, RTMP0, ~15u, RTMP1);
			emit_stvx_words(jit, PPC_RS(op));
			return true;
		}

		case 8: /* subfc rD,rA,rB (rD = rB - rA, set CA) */
		{	int hB = ra_load(jit, rb); int hA = ra_load(jit, ra);
			int hD = ra_store(jit, rd);
			emit32(jit, 0x6B000000 | (hA << 16) | (hB << 5) | hD); /* SUBS W(hD),W(hB),W(hA) */
			emit_finish_xer_ca_from_carry(jit, (op & 1) && __builtin_expect(cr0w_enabled(), false));
			if (op & 1) emit_update_cr0_from_nz(jit, false);
			return true;
		}
		case 136: /* subfe rD,rA,rB (rD = ~rA + rB + CA; CA = carry-out) */
		{	/* ADCS approach (P0b): reuse live host NZCV.C when available, else
			 * load PPCR_XER_CA + CMP #1, then one ADCS computes ~rA + rB + CA
			 * with exact carry-out and leaves CA live in NZCV.C. */
			int hA = ra_load(jit, ra); int hB = ra_load(jit, rb);
			emit_ensure_live_ca_in_nzcv(jit);
			emit32(jit, 0x2A2003E0 | (hA << 16) | RTMP0); /* MVN W0, W(hA) — does not affect flags */
			int hD = ra_store(jit, rd);
			emit32(jit, 0x3A000000 | (hB << 16) | (RTMP0 << 5) | hD); /* ADCS W(hD), W0, W(hB) */
			emit_finish_xer_ca_from_carry(jit, (op & 1) && __builtin_expect(cr0w_enabled(), false));
			if (op & 1) emit_update_cr0_from_nz(jit, false);
			return true;
		}
		case 10: /* addc rD,rA,rB (set CA) */
		{	int hA = ra_load(jit, ra); int hB = ra_load(jit, rb);
			int hD = ra_store(jit, rd);
			emit32(jit, 0x2B000000 | (hB << 16) | (hA << 5) | hD); /* ADDS W(hD),W(hA),W(hB) */
			emit_finish_xer_ca_from_carry(jit, (op & 1) && __builtin_expect(cr0w_enabled(), false));
			if (op & 1) emit_update_cr0_from_nz(jit, false);
			return true;
		}

		/* ---- OE=1 (overflow-enabled) arithmetic ----
		 * 10-bit XO = 512 (OE bit) + base XO.  These set XER.OV from signed
		 * overflow and accumulate XER.SO, in addition to the base semantics.
		 * The Mac ROM's built-in 68k emulator uses addco/subfco in its hottest
		 * loops to derive 68k condition codes — without these, the blocks
		 * containing them (76%+19% of all compile failures) stay interpreted.
		 * NS_JIT_NO_OE=1: bisect switch — fall back to the interpreter for all
		 * OE variants (diagnostic only). */
		case 522: case 520: case 778: case 552: case 616:
			if (jit_no_oe_enabled()) return false;
		switch (xo) {
		case 522: /* addco rD,rA,rB (set CA, OV, SO) */
		{	int hA = ra_load(jit, ra); int hB = ra_load(jit, rb);
			int hD = ra_store(jit, rd);
			emit32(jit, 0x2B000000 | (hB << 16) | (hA << 5) | hD); /* ADDS W(hD),W(hA),W(hB) */
			emit_finish_xer_ca_from_carry(jit, (op & 1) && __builtin_expect(cr0w_enabled(), false));
			emit_write_xer_ov_so_from_overflow(jit);
			if (op & 1) emit_update_cr0_from_nz(jit, false, RTMP3);
			return true;
		}

		case 520: /* subfco rD,rA,rB (rD = rB - rA; set CA, OV, SO) */
		{	int hB = ra_load(jit, rb); int hA = ra_load(jit, ra);
			int hD = ra_store(jit, rd);
			emit32(jit, 0x6B000000 | (hA << 16) | (hB << 5) | hD); /* SUBS W(hD),W(hB),W(hA) */
			emit_finish_xer_ca_from_carry(jit, (op & 1) && __builtin_expect(cr0w_enabled(), false));
			emit_write_xer_ov_so_from_overflow(jit);
			if (op & 1) emit_update_cr0_from_nz(jit, false, RTMP3);
			return true;
		}

		case 778: /* addo rD,rA,rB (set OV, SO; CA unchanged) */
		{	int hA = ra_load(jit, ra); int hB = ra_load(jit, rb);
			int hD = ra_store(jit, rd);
			emit32(jit, 0x2B000000 | (hB << 16) | (hA << 5) | hD); /* ADDS W(hD),W(hA),W(hB) */
			emit_write_xer_ov_so_from_overflow(jit);
			if (op & 1) emit_update_cr0_from_nz(jit, false, RTMP3);
			return true;
		}

		case 552: /* subfo rD,rA,rB (rD = rB - rA; set OV, SO; CA unchanged) */
		{	int hB = ra_load(jit, rb); int hA = ra_load(jit, ra);
			int hD = ra_store(jit, rd);
			emit32(jit, 0x6B000000 | (hA << 16) | (hB << 5) | hD); /* SUBS W(hD),W(hB),W(hA) */
			emit_write_xer_ov_so_from_overflow(jit);
			if (op & 1) emit_update_cr0_from_nz(jit, false, RTMP3);
			return true;
		}

		case 616: /* nego rD,rA (rD = -rA; set OV, SO) */
		{	int hA = ra_load(jit, ra);
			int hD = ra_store(jit, rd);
			emit32(jit, 0x6B0003E0 | (hA << 16) | hD); /* NEGS W(hD), W(hA) = SUBS W(hD), WZR, W(hA) */
			emit_write_xer_ov_so_from_overflow(jit);
			if (op & 1) emit_update_cr0_from_nz(jit, false, RTMP3);
			return true;
		}
		}
		return false; /* nested OE switch fell through (unreachable) */

		case 138: /* adde rD,rA,rB (rD = rA + rB + CA; CA = carry-out) */
		{	/* ADCS approach (P0b): reuse live host NZCV.C across carry chains
			 * (1 A64 insn/op in steady state), else materialize from PPCR_XER_CA. */
			int hA = ra_load(jit, ra); int hB = ra_load(jit, rb);
			emit_ensure_live_ca_in_nzcv(jit);
			int hD = ra_store(jit, rd);
			emit32(jit, 0x3A000000 | (hB << 16) | (hA << 5) | hD); /* ADCS W(hD), W(hA), W(hB) */
			emit_finish_xer_ca_from_carry(jit, (op & 1) && __builtin_expect(cr0w_enabled(), false));
			if (op & 1) emit_update_cr0_from_nz(jit, false);
			return true;
		}
		case 234: /* addme rD,rA (rD = rA + CA + 0xFFFFFFFF, set CA) */
		{	/* Single ADCS against -1 (0xFFFFFFFF): exact 32-bit sum, exact carry-out
			 * (avoids the old 64-bit 8-insn sequence and keeps X(hD) zero-extended
			 * for #1925, plus reuses live host NZCV.C and sets N/Z for Rc=1). */
			int hA = ra_load(jit, ra);
			emit_ensure_live_ca_in_nzcv(jit);
			emit32(jit, 0x12800000 | RTMP0); /* MOVN W0, #0 (= 0xFFFFFFFF), preserves NZCV */
			int hD = ra_store(jit, rd);
			emit32(jit, 0x3A000000 | (RTMP0 << 16) | (hA << 5) | hD); /* ADCS W(hD), W(hA), W0 */
			emit_finish_xer_ca_from_carry(jit, (op & 1) && __builtin_expect(cr0w_enabled(), false));
			if (op & 1) emit_update_cr0_from_nz(jit, false);
			return true;
		}
		case 202: /* addze rD,rA (rD = rA + CA, set CA) */
		{	int hA = ra_load(jit, ra);
			if (s_live_ca != JIT_CA_MEM) {
				int hD = ra_store(jit, rd);
				emit32(jit, 0x3A000000 | (31u << 16) | (hA << 5) | hD); /* ADCS W(hD), W(hA), WZR */
			} else {
				emit_read_xer_ca(jit, RTMP1);
				int hD = ra_store(jit, rd);
				emit32(jit, 0x2B000000 | (RTMP1 << 16) | (hA << 5) | hD); /* ADDS W(hD), W(hA), CA */
			}
			emit_finish_xer_ca_from_carry(jit, (op & 1) && __builtin_expect(cr0w_enabled(), false));
			if (op & 1) emit_update_cr0_from_nz(jit, false);
			return true;
		}
		case 232: /* subfme rD,rA (rD = ~rA + CA + 0xFFFFFFFF, set CA) */
		{	/* Single ADCS (~rA + 0xFFFFFFFF + CA_in), matching addme above. */
			int hA = ra_load(jit, ra);
			emit_ensure_live_ca_in_nzcv(jit);
			emit32(jit, 0x2A2003E0 | (hA << 16) | RTMP0); /* MVN W0, W(hA), preserves NZCV */
			emit32(jit, 0x12800000 | RTMP1);              /* MOVN W1, #0 (= 0xFFFFFFFF), preserves NZCV */
			int hD = ra_store(jit, rd);
			emit32(jit, 0x3A000000 | (RTMP1 << 16) | (RTMP0 << 5) | hD); /* ADCS W(hD), W0, W1 */
			emit_finish_xer_ca_from_carry(jit, (op & 1) && __builtin_expect(cr0w_enabled(), false));
			if (op & 1) emit_update_cr0_from_nz(jit, false);
			return true;
		}
		case 200: /* subfze rD,rA (rD = ~rA + CA, set CA) */
		{	int hA = ra_load(jit, ra);
			emit32(jit, 0x2A2003E0 | (hA << 16) | RTMP0); /* MVN W0 = ~rA, preserves NZCV */
			if (s_live_ca != JIT_CA_MEM) {
				int hD = ra_store(jit, rd);
				emit32(jit, 0x3A000000 | (31u << 16) | (RTMP0 << 5) | hD); /* ADCS W(hD), W0, WZR */
			} else {
				emit_read_xer_ca(jit, RTMP1);
				int hD = ra_store(jit, rd);
				emit32(jit, 0x2B000000 | (RTMP1 << 16) | (RTMP0 << 5) | hD); /* ADDS W(hD), ~rA, CA */
			}
			emit_finish_xer_ca_from_carry(jit, (op & 1) && __builtin_expect(cr0w_enabled(), false));
			if (op & 1) emit_update_cr0_from_nz(jit, false);
			return true;
		}
		case 476: /* nand rA,rS,rB → rA = ~(rS & rB) */
		{	int hS = ra_load(jit, PPC_RS(op)); int hB = ra_load(jit, rb); int hA = ra_store(jit, ra);
			emit32(jit, 0x0A000000 | (hB << 16) | (hS << 5) | RTMP0); /* AND W0,W(hS),W(hB) */
			emit32(jit, 0x2A2003E0 | (RTMP0 << 16) | hA); /* MVN W(hA),W0 = NOT */
			if (op & 1) lazy_update_cr0(jit, hA);
			return true;
		}
		case 124: /* nor rA,rS,rB */
		{	int hS = ra_load(jit, PPC_RS(op)); int hB = ra_load(jit, rb); int hA = ra_store(jit, ra);
			emit32(jit, 0x2A000000 | (hB << 16) | (hS << 5) | RTMP0); /* ORR W0,W(hS),W(hB) */
			emit32(jit, 0x2A2003E0 | (RTMP0 << 16) | hA); /* MVN W(hA),W0 = NOT */
			if (op & 1) lazy_update_cr0(jit, hA);
			return true;
		}
		case 284: /* eqv rA,rS,rB (XNOR) */
		{	int hS = ra_load(jit, PPC_RS(op)); int hB = ra_load(jit, rb); int hA = ra_store(jit, ra);
			emit32(jit, 0x4A200000u | ((uint32_t)hB << 16) | ((uint32_t)hS << 5) | (uint32_t)hA); /* EON W(hA),W(hS),W(hB) */
			if (op & 1) lazy_update_cr0(jit, hA);
			return true;
		}
		case 60: /* andc rA,rS,rB */
		{	int hS = ra_load(jit, PPC_RS(op)); int hB = ra_load(jit, rb); int hA = ra_store(jit, ra);
			if ((op & 1) && ((s_dead_cr_mask & 1u) == 0 || __builtin_expect(cr0w_enabled(), false))) {
				emit32(jit, 0x6A200000 | (hB << 16) | (hS << 5) | hA); /* BICS Wd,Wn,Wm */
				emit_update_cr0_from_nz(jit, true);
			} else {
				emit32(jit, 0x0A200000 | (hB << 16) | (hS << 5) | hA); /* BIC Wd,Wn,Wm */
			}
			return true;
		}
		case 412: /* orc rA,rS,rB */
		{	int hS = ra_load(jit, PPC_RS(op)); int hB = ra_load(jit, rb); int hA = ra_store(jit, ra);
			emit32(jit, 0x2A200000 | (hB << 16) | (hS << 5) | hA); /* ORN Wd,Wn,Wm */
			if (op & 1) lazy_update_cr0(jit, hA);
			return true;
		}
		case 459: /* divwu rD,rA,rB (unsigned divide) */
		{	int hA = ra_load(jit, ra); int hB = ra_load(jit, rb); int hD = ra_store(jit, rd);
			emit32(jit, 0x1AC00800 | (hB << 16) | (hA << 5) | hD); /* UDIV Wd,Wn,Wm */
			if (op & 1) lazy_update_cr0(jit, hD);
			return true;
		}
		case 75: /* mulhw rD,rA,rB (high word of signed multiply) */
		{	int hA = ra_load(jit, ra); int hB = ra_load(jit, rb);
			emit32(jit, 0x9B207C00 | (hB << 16) | (hA << 5) | RTMP0); /* SMULL X0,WhA,WhB */
			/* Shift the high word directly into hD — no trailing MOV (0f follow-up).
			 * LSR X(hD),X0,#32: W(hD)=high32, upper bits zeroed; hA/hB already dead. */
			int hD = ra_store(jit, rd);
			emit32(jit, 0xD360FC00 | (RTMP0 << 5) | hD); /* LSR X(hD), X0, #32 */
			if (op & 1) lazy_update_cr0(jit, hD);
			return true;
		}
		case 11: /* mulhwu rD,rA,rB (high word of unsigned multiply) */
		{	int hA = ra_load(jit, ra); int hB = ra_load(jit, rb);
			emit32(jit, 0x9BA07C00 | (hB << 16) | (hA << 5) | RTMP0); /* UMULL X0,WhA,WhB */
			int hD = ra_store(jit, rd);
			emit32(jit, 0xD360FC00 | (RTMP0 << 5) | hD); /* LSR X(hD), X0, #32 — result direct, no MOV */
			if (op & 1) lazy_update_cr0(jit, hD);
			return true;
		}
		case 87: /* lbzx rD,rA,rB */
		{	if (ra != 0) { int hA = ra_load(jit, ra); int hB = ra_load(jit, rb); emit32(jit, 0x0B000000 | (hB << 16) | (hA << 5) | RTMP0); /* EA = rA + rB */ }
			else { int hB = ra_load(jit, rb); a64_mov_reg(jit.emit, RTMP0, hB); }
			int hR4 = -1;
			if (s_sfx_queue_probe_enabled &&
			    jit_sfx_queue_probe_matches_runtime(pc, op))
				hR4 = ra_load(jit, 4);
			if (jit_load_direct_dest_enabled() && !lazy_cr0_valid && hR4 < 0) {
				int hD = ra_reserve_store(jit, rd);
				emit_guest_ldrb(jit, hD, RTMP0); /* LDRB W(hD), [RMEMBASE, X0] */
				ra_commit_store(jit, rd, hD);
			} else {
				emit_guest_ldrb(jit, RTMP1, RTMP0); /* LDRB Wt, [RMEMBASE, X0] */
				int hD = ra_store(jit, rd); a64_mov_reg(jit.emit, hD, RTMP1);
				if (hR4 >= 0) {
					s_sfx_queue_probe_compile_matches++;
					if (!s_sfx_queue_probe_resolved_pc)
						s_sfx_queue_probe_resolved_pc = pc;
					emit_sfx_queue_probe(jit, RTMP1, hR4, RTMP0);
				}
			}
			return true;
		}
		case 215: /* stbx rS,rA,rB */
		{	int hS = ra_load(jit, PPC_RS(op));
			if (ra != 0) { int hA = ra_load(jit, ra); int hB = ra_load(jit, rb); emit32(jit, 0x0B000000 | (hB << 16) | (hA << 5) | RTMP0); /* EA = rA + rB */ }
			else { int hB = ra_load(jit, rb); a64_mov_reg(jit.emit, RTMP0, hB); }
			emit_guest_strb(jit, hS, RTMP0); /* STRB Wt, [RMEMBASE, X0] */
			emit_arena_stlog(jit, 1, hS, 0);  /* L3: byte store, value in hS */
			return true;
		}
		case 279: /* lhzx rD,rA,rB */
		{	if (ra != 0) { int hA = ra_load(jit, ra); int hB = ra_load(jit, rb); emit32(jit, 0x0B000000 | (hB << 16) | (hA << 5) | RTMP0); /* EA = rA + rB */ }
			else { int hB = ra_load(jit, rb); a64_mov_reg(jit.emit, RTMP0, hB); }
			if (jit_load_direct_dest_enabled() && !lazy_cr0_valid) {
				int hD = ra_reserve_store(jit, rd);
				emit_guest_ldrh_rev(jit, hD, RTMP0); /* LDRH W(hD), [RMEMBASE, X0] + REV16 */
				ra_commit_store(jit, rd, hD);
			} else {
				emit_guest_ldrh_rev(jit, RTMP1, RTMP0); /* LDRH Wt, [RMEMBASE, X0] + REV16 */
				int hD = ra_store(jit, rd); a64_mov_reg(jit.emit, hD, RTMP1);
			}
			return true;
		}
		case 407: /* sthx rS,rA,rB */
		{	int hS = ra_load(jit, PPC_RS(op));
			emit32(jit, 0x5AC00400 | (hS << 5) | RTMP1); /* REV16 W1, W(hS) */
			if (ra != 0) { int hA = ra_load(jit, ra); int hB = ra_load(jit, rb); emit32(jit, 0x0B000000 | (hB << 16) | (hA << 5) | RTMP0); /* EA = rA + rB */ }
			else { int hB = ra_load(jit, rb); a64_mov_reg(jit.emit, RTMP0, hB); }
			emit_guest_strh(jit, RTMP1, RTMP0); /* STRH Wt, [RMEMBASE, X0] */
			emit_arena_stlog(jit, 2, RTMP1, 2);  /* L3: half store, un-REV16 RTMP1 */
			return true;
		}
		case 343: /* lhax rD,rA,rB (load halfword algebraic indexed) */
		{	if (ra != 0) { int hA = ra_load(jit, ra); int hB = ra_load(jit, rb); emit32(jit, 0x0B000000 | (hB << 16) | (hA << 5) | RTMP0); /* EA = rA + rB */ }
			else { int hB = ra_load(jit, rb); a64_mov_reg(jit.emit, RTMP0, hB); }
			emit_guest_ldrh_rev(jit, RTMP1, RTMP0); /* LDRH Wt, [RMEMBASE, X0] + REV16 */
			emit_signed_halfword_result(jit, rd, segmented || jit_load_direct_dest_enabled());
			return true;
		}
		case 371: /* mftb rD,TBR — move from time base (268=TBL, 269=TBU) */
		{
#if defined(SHEEPSHAVER) && !defined(PPC_JIT_STANDALONE_HARNESS)
			const uint32_t tbr = ((op >> 16) & 0x1Fu) | (((op >> 11) & 0x1Fu) << 5);
			if ((tbr == 268u || tbr == 269u) && jit_mftb_enabled() &&
			    s_mftb_tramp != NULL && !ns_detlog_armed()) {
				/* Mac OS 9 UpTime()/Microseconds() executes `mftbu; mftb; mftbu;
				 * cmpw; bne` back-to-back to read a tear-free 64-bit TB, calling
				 * pk_guest_tb() 3x in one block. Because pk_guest_tb() already
				 * returns the atomic 64-bit TB in X0 and ra_store()/ra_evict()
				 * only touch X21..X28 (when !lazy_cr0_valid), up to 2 contiguous
				 * same-block follow-on mftb/mftbu ops (reuses < 2) can extract
				 * TBL/TBU directly from X0; later straight-line ops refresh. */
				const bool reuse = jit_mftb_pair_enabled() && !lazy_cr0_valid &&
				    s_live_mftb_code_ptr == jit.emit.code_ptr && s_live_mftb_reuses < 2u;
				if (!reuse) {
					ra_vec_flush_and_invalidate_all(jit);
					const int64_t off = (int64_t)((uint8_t *)s_mftb_tramp - (uint8_t *)jit.emit.code_ptr);
					if (off >= -(int64_t)0x08000000 && off < (int64_t)0x08000000) {
						emit32(jit, 0x94000000u | (((uint32_t)(off >> 2)) & 0x03ffffffu)); /* BL s_mftb_tramp */
					} else {
						emit_load_imm64(jit, 16, (uint64_t)(uintptr_t)s_mftb_tramp);
						a64_blr(jit.emit, 16);
					}
					s_live_mftb_reuses = 0;
				} else {
					++s_live_mftb_reuses;
					++s_mftb_pair_hits;
				}
				int hD = ra_store(jit, rd);
				/* 32-bit MOV W(hD), W0 zeroes bits 63:32 per #1925 and keeps X0 intact. */
				if (tbr == 268u)
					emit32(jit, 0x2A0003E0u | ((uint32_t)RTMP0 << 16) | (uint32_t)hD);
				else
					emit32(jit, 0xD360FC00u | (RTMP0 << 5) | (uint32_t)hD); /* LSR X(hD), X0, #32 */
				s_live_mftb_code_ptr = jit.emit.code_ptr;
				++s_mftb_sites;
				return true;
			}
#endif
			return false;
		}

		case 119: /* lbzux rD,rA,rB */
		{	int hA = ra_load(jit, ra); int hB = ra_load(jit, rb);
			emit32(jit, 0x0B000000 | (hB << 16) | (hA << 5) | RTMP0); /* EA = rA + rB */
			const bool defer_ra = jit_defer_pinned_update(ra);
			if (!defer_ra) { int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); /* update rA */ }
			if (jit_load_direct_dest_enabled() && !lazy_cr0_valid && !(defer_ra && rd == ra)) {
				int hD = ra_reserve_store(jit, rd);
				emit_guest_ldrb(jit, hD, RTMP0);
				ra_commit_store(jit, rd, hD);
				if (defer_ra) { int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); }
			} else {
				emit_guest_ldrb(jit, RTMP1, RTMP0);
				if (defer_ra) { int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); }
				int hD = ra_store(jit, rd); a64_mov_reg(jit.emit, hD, RTMP1);
			}
			return true;
		}
		case 247: /* stbux rS,rA,rB */
		{	int hS = ra_load(jit, PPC_RS(op));
			/* RS may be RA: preserve the original byte before RA writeback
			 * changes its cached register, just as REV does for word stores. */
			a64_mov_reg(jit.emit, RTMP1, hS);
			int hA = ra_load(jit, ra); int hB = ra_load(jit, rb);
			emit32(jit, 0x0B000000 | (hB << 16) | (hA << 5) | RTMP0); /* EA = rA + rB */
			const bool defer_ra = jit_defer_pinned_update(ra);
			if (!defer_ra) { int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); }
			emit_guest_strb(jit, RTMP1, RTMP0);
			if (defer_ra) { int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); }
			emit_arena_stlog(jit, 1, RTMP1, 0);  /* L3: same preserved byte as the STRB */
			return true;
		}
		case 311: /* lhzux rD,rA,rB */
		{	int hA = ra_load(jit, ra); int hB = ra_load(jit, rb);
			emit32(jit, 0x0B000000 | (hB << 16) | (hA << 5) | RTMP0); /* EA = rA + rB */
			const bool defer_ra = jit_defer_pinned_update(ra);
			if (!defer_ra) { int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); }
			if (jit_load_direct_dest_enabled() && !lazy_cr0_valid && !(defer_ra && rd == ra)) {
				int hD = ra_reserve_store(jit, rd);
				emit_guest_ldrh_rev(jit, hD, RTMP0);
				ra_commit_store(jit, rd, hD);
				if (defer_ra) { int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); }
			} else {
				emit_guest_ldrh_rev(jit, RTMP1, RTMP0);
				if (defer_ra) { int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); }
				int hD = ra_store(jit, rd); a64_mov_reg(jit.emit, hD, RTMP1);
			}
			return true;
		}
		case 439: /* sthux rS,rA,rB */
		{	int hS = ra_load(jit, PPC_RS(op));
			emit32(jit, 0x5AC00400 | (hS << 5) | RTMP1); /* REV16 W1, W(hS) */
			int hA = ra_load(jit, ra); int hB = ra_load(jit, rb);
			emit32(jit, 0x0B000000 | (hB << 16) | (hA << 5) | RTMP0); /* EA = rA + rB */
			const bool defer_ra = jit_defer_pinned_update(ra);
			if (!defer_ra) { int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); }
			emit_guest_strh(jit, RTMP1, RTMP0);
			if (defer_ra) { int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); }
			emit_arena_stlog(jit, 2, RTMP1, 2);  /* L3: half store (update), un-REV16 RTMP1 */
			return true;
		}
		case 375: /* lhaux rD,rA,rB */
		{	int hA = ra_load(jit, ra); int hB = ra_load(jit, rb);
			emit32(jit, 0x0B000000 | (hB << 16) | (hA << 5) | RTMP0); /* EA = rA + rB */
			const bool defer_ra = jit_defer_pinned_update(ra);
			if (!defer_ra) { int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); }
			emit_guest_ldrh_rev(jit, RTMP1, RTMP0);
			if (defer_ra) { int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); }
			emit_signed_halfword_result(jit, rd, jit_signed_update_direct() && !lazy_cr0_valid);
			return true;
		}
		case 55: /* lwzux rD,rA,rB */
		{	int hA = ra_load(jit, ra); int hB = ra_load(jit, rb);
			emit32(jit, 0x0B000000 | (hB << 16) | (hA << 5) | RTMP0); /* EA = rA + rB */
			const bool defer_ra = jit_defer_pinned_update(ra);
			if (!defer_ra) { int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); }
			if (jit_load_direct_dest_enabled() && !lazy_cr0_valid && !(defer_ra && rd == ra)) {
				int hD = ra_reserve_store(jit, rd);
				emit_guest_ldr_w_rev(jit, hD, RTMP0);
				ra_commit_store(jit, rd, hD);
				if (defer_ra) { int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); }
			} else {
				emit_guest_ldr_w_rev(jit, RTMP1, RTMP0);
				if (defer_ra) { int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); }
				int hD = ra_store(jit, rd); a64_mov_reg(jit.emit, hD, RTMP1);
			}
			return true;
		}
		case 183: /* stwux rS,rA,rB */
		{	int hS = ra_load(jit, PPC_RS(op));
			emit32(jit, 0x5AC00800 | (hS << 5) | RTMP1); /* REV W1, W(hS) */
			int hA = ra_load(jit, ra); int hB = ra_load(jit, rb);
			emit32(jit, 0x0B000000 | (hB << 16) | (hA << 5) | RTMP0); /* EA = rA + rB */
			const bool defer_ra = jit_defer_pinned_update(ra);
			if (!defer_ra) { int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); }
			emit_guest_word_store(jit, RTMP1, RTMP0);
			if (defer_ra) { int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); }
			emit_arena_stlog(jit, 4, RTMP1, 1);  /* L3: word store (update), un-REV RTMP1 */
			return true;
		}
		case 790: /* lhbrx rD,rA,rB (byte-reversed = native order on LE) */
		{	if (ra != 0) { int hA = ra_load(jit, ra); int hB = ra_load(jit, rb); emit32(jit, 0x0B000000 | (hB << 16) | (hA << 5) | RTMP0); }
			else { int hB = ra_load(jit, rb); a64_mov_reg(jit.emit, RTMP0, hB); }
			if (jit_load_direct_dest_enabled() && !lazy_cr0_valid) {
				int hD = ra_reserve_store(jit, rd);
				emit_guest_ldrh(jit, hD, RTMP0);
				ra_commit_store(jit, rd, hD);
			} else {
				emit_guest_ldrh(jit, RTMP1, RTMP0);
				int hD = ra_store(jit, rd); a64_mov_reg(jit.emit, hD, RTMP1);
			}
			return true;
		}
		case 918: /* sthbrx rS,rA,rB */
		{	int hS = ra_load(jit, PPC_RS(op));
			if (ra != 0) { int hA = ra_load(jit, ra); int hB = ra_load(jit, rb); emit32(jit, 0x0B000000 | (hB << 16) | (hA << 5) | RTMP0); }
			else { int hB = ra_load(jit, rb); a64_mov_reg(jit.emit, RTMP0, hB); }
			emit_guest_strh(jit, hS, RTMP0);
			return true;
		}
		case 534: /* lwbrx rD,rA,rB (byte-reversed = native order on LE) */
		{	if (ra != 0) { int hA = ra_load(jit, ra); int hB = ra_load(jit, rb); emit32(jit, 0x0B000000 | (hB << 16) | (hA << 5) | RTMP0); }
			else { int hB = ra_load(jit, rb); a64_mov_reg(jit.emit, RTMP0, hB); }
			if (jit_load_direct_dest_enabled() && !lazy_cr0_valid) {
				int hD = ra_reserve_store(jit, rd);
				emit_guest_ldr_w(jit, hD, RTMP0);
				ra_commit_store(jit, rd, hD);
			} else {
				emit_guest_ldr_w(jit, RTMP1, RTMP0);
				int hD = ra_store(jit, rd); a64_mov_reg(jit.emit, hD, RTMP1);
			}
			return true;
		}
	case 662: /* stwbrx rS,rA,rB */
		{	int hS = ra_load(jit, PPC_RS(op));
			if (ra != 0) { int hA = ra_load(jit, ra); int hB = ra_load(jit, rb); emit32(jit, 0x0B000000 | (hB << 16) | (hA << 5) | RTMP0); }
			else { int hB = ra_load(jit, rb); emit_mov_ea32(jit, RTMP0, hB); }
		emit_guest_word_store(jit, hS, RTMP0);
		/* ATI writes its little-endian GART entries and IB packets with stwbrx.
		 * Logging the byte-reversed guest value closes the exact blind spot that
		 * otherwise makes a populated command page look unwritten. */
		emit_arena_stlog(jit, 4, hS, 1);
		return true;
		}

		case 535: /* lfsx frD,rA,rB — FP RA zero-copy (P5b follow-up) */
		{	if (ra != 0) { int hA = ra_load(jit, ra); int hB = ra_load(jit, rb); emit32(jit, 0x0B000000 | (hB << 16) | (hA << 5) | RTMP0); }
			else { int hB = ra_load(jit, rb); a64_mov_reg(jit.emit, RTMP0, hB); }
			emit_guest_ldr_w_rev(jit, RTMP1, RTMP0);
			int hD = ra_fp_store(jit, rd);
			emit_fp_load_single_convert(jit, hD);
			jit_fpr_f32_mark(rd);
			return true;
		}
		case 567: /* lfsux frD,rA,rB — FP RA zero-copy */
		{	int hA = ra_load(jit, ra); int hB = ra_load(jit, rb);
			emit32(jit, 0x0B000000 | (hB << 16) | (hA << 5) | RTMP0);
			const bool defer_ra = jit_defer_pinned_update(ra);
			if (!defer_ra) { int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); /* update rA */ }
			emit_guest_ldr_w_rev(jit, RTMP1, RTMP0);
			if (defer_ra) { int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); }
			int hD = ra_fp_store(jit, rd);
			emit_fp_load_single_convert(jit, hD);
			jit_fpr_f32_mark(rd);
			return true;
		}
		case 599: /* lfdx frD,rA,rB — FP RA zero-copy */
		{	int sfc_rb = -1;   /* #1937 NS_FP_TBSTORE_WATCH: rB's host register when rA != 0 */
			if (ra != 0) { int hA = ra_load(jit, ra); int hB = ra_load(jit, rb); sfc_rb = hB; emit32(jit, 0x0B000000 | (hB << 16) | (hA << 5) | RTMP0); }
			else { int hB = ra_load(jit, rb); a64_mov_reg(jit.emit, RTMP0, hB); }
			emit_guest_ldr_x_rev(jit, RTMP1, RTMP0);
			int hD = ra_fp_store(jit, rd);
			emit32(jit, 0x9E670000 | (RTMP1 << 5) | hD); /* FMOV D(hD), X1 */
			jit_fpr_f32_clear(rd);
			emit_fptb_native_note(jit, op, pc, true, sfc_rb);
			return true;
		}
		case 631: /* lfdux frD,rA,rB — FP RA zero-copy */
		{	int hA = ra_load(jit, ra); int hB = ra_load(jit, rb);
			emit32(jit, 0x0B000000 | (hB << 16) | (hA << 5) | RTMP0);
			const bool defer_ra = jit_defer_pinned_update(ra);
			if (!defer_ra) { int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); /* update rA */ }
			emit_guest_ldr_x_rev(jit, RTMP1, RTMP0);
			if (defer_ra) { int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); }
			int hD = ra_fp_store(jit, rd);
			emit32(jit, 0x9E670000 | (RTMP1 << 5) | hD); /* FMOV D(hD), X1 */
			jit_fpr_f32_clear(rd);
			emit_fptb_native_note(jit, op, pc, true, hB);   /* #1937 NS_FP_TBSTORE_WATCH */
			return true;
		}
		case 663: /* stfsx frS,rA,rB — FP RA zero-copy */
		{	int hS = ra_fp_load(jit, PPC_RS(op));
			emit_fp_store_single_convert(jit, hS);
			emit32(jit, 0x5AC00800 | (RTMP1 << 5) | RTMP1); /* REV */
			if (ra != 0) { int hA = ra_load(jit, ra); int hB = ra_load(jit, rb); emit32(jit, 0x0B000000 | (hB << 16) | (hA << 5) | RTMP0); }
			else { int hB = ra_load(jit, rb); a64_mov_reg(jit.emit, RTMP0, hB); }
			emit_guest_str_w(jit, RTMP1, RTMP0);
			return true;
		}
		case 695: /* stfsux frS,rA,rB — FP RA zero-copy */
		{	int hS = ra_fp_load(jit, PPC_RS(op));
			emit_fp_store_single_convert(jit, hS);
			emit32(jit, 0x5AC00800 | (RTMP1 << 5) | RTMP1); /* REV */
			int hA = ra_load(jit, ra); int hB = ra_load(jit, rb);
			emit32(jit, 0x0B000000 | (hB << 16) | (hA << 5) | RTMP0);
			const bool defer_ra = jit_defer_pinned_update(ra);
			if (!defer_ra) { int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); /* update rA */ }
			emit_guest_str_w(jit, RTMP1, RTMP0);
			if (defer_ra) { int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); }
			return true;
		}
		case 727: /* stfdx frS,rA,rB — FP RA zero-copy */
		{	int hS = ra_fp_load(jit, PPC_RS(op));
			int sfc_rb = -1;   /* #1937 NS_FP_TBSTORE_WATCH: rB's host register when rA != 0 */
			emit32(jit, 0x9E660000 | (hS << 5) | RTMP1); /* FMOV X1, D(hS) */
			emit32(jit, 0xDAC00C00 | (RTMP1 << 5) | RTMP1); /* REV X1 */
			if (ra != 0) { int hA = ra_load(jit, ra); int hB = ra_load(jit, rb); sfc_rb = hB; emit32(jit, 0x0B000000 | (hB << 16) | (hA << 5) | RTMP0); }
			else { int hB = ra_load(jit, rb); a64_mov_reg(jit.emit, RTMP0, hB); }
			emit_guest_str_x(jit, RTMP1, RTMP0);
			emit_fptb_native_note(jit, op, pc, false, sfc_rb);
			return true;
		}
		case 759: /* stfdux frS,rA,rB — FP RA zero-copy */
		{	int hS = ra_fp_load(jit, PPC_RS(op));
			emit32(jit, 0x9E660000 | (hS << 5) | RTMP1); /* FMOV X1, D(hS) */
			emit32(jit, 0xDAC00C00 | (RTMP1 << 5) | RTMP1); /* REV X1 */
			int hA = ra_load(jit, ra); int hB = ra_load(jit, rb);
			emit32(jit, 0x0B000000 | (hB << 16) | (hA << 5) | RTMP0);
			const bool defer_ra = jit_defer_pinned_update(ra);
			if (!defer_ra) { int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); /* update rA */ }
			emit_guest_str_x(jit, RTMP1, RTMP0);
			if (defer_ra) { int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); }
			emit_fptb_native_note(jit, op, pc, false, hB);   /* #1937 NS_FP_TBSTORE_WATCH */
			return true;
		}
		case 1014: /* dcbz rA,rB — zero cache line (32 bytes) */
		{
			if (ra != 0) { int hA = ra_load(jit, ra); int hB = ra_load(jit, rb); emit32(jit, 0x0B000000 | (hB << 16) | (hA << 5) | RTMP0); }
			else { int hB = ra_load(jit, rb); a64_mov_reg(jit.emit, RTMP0, hB); }
			/* Align to 32 bytes */
			emit_load_imm32(jit, RTMP1, ~31);
			emit32(jit, 0x0A000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0);
			/* Form host address: X(RTMP0) = RMEMBASE + (zero-extended guest EA).
			 * The AND above leaves RTMP0 as a 32-bit value zero-extended to 64;
			 * a 64-bit ADD with RMEMBASE yields the host pointer. */
			emit_shadow_base(jit, RTMP0, 32, true);
			a64_add_reg(jit.emit, RTMP0, RSHADOW_BASE, RTMP0);
			/* STP XZR,XZR,[Xn] four times = 32 bytes */
			emit32(jit, 0xA9000000 | (31 << 10) | (RTMP0 << 5) | 31); /* STP XZR,XZR,[Xn,#0] */
			emit32(jit, 0xA9010000 | (31 << 10) | (RTMP0 << 5) | 31); /* STP XZR,XZR,[Xn,#16] */
			return true;
		}

		/* Cache-prefetch / flush / store hints have no architectural result and
		 * never fault in this cacheless CPU model; ppc-decode.cpp decodes all
		 * four through execute_nop(). Emit zero host instructions (like sync /
		 * eieio below) instead of forcing an unchained C-dispatcher exit or
		 * interpreter boundary: Mac OS 9 ROM BlockMove hits dcbt/dcbtst and
		 * QuickDraw / MakeDataExecutable hit dcbf/dcbst before icbi (which
		 * stays interpreted below and owns JIT code-cache invalidation). */
		case 54:   /* dcbst  — data cache block store */
		case 86:   /* dcbf   — data cache block flush */
		case 246:  /* dcbtst — data cache block touch for store */
		case 278:  /* dcbt   — data cache block touch */
			return true;

		/* Cache management requiring the interpreter boundary. */
		case 982:  /* icbi rA,rB — instruction cache block invalidate.
		            * Fall through to inline interpreter call so execute_icbi() runs
		            * and invalidates any stale JIT block at the target address.
		            * Without this, extension-loading overwrites RAM code but the JIT
		            * keeps running the old compiled translation → boot hangs. */
			return false;

		/* Memory barriers — emit ZERO host instructions. The emulated CPU and
		 * device accesses are serialized on one execution thread, so there is no
		 * guest-visible cache/order state for these barriers to publish. This is
		 * intentionally different from icbi/isync above/below: those delimit JIT
		 * invalidation and must execute their interpreter handlers.
		 *
		 * Practical profiling consequence: a hot `sync; blr` block (notably
		 * 0x50188898 during NewWorld startup) is dispatch/return overhead, not
		 * millions of expensive host fences. Do not "optimize sync" from its block
		 * count; it already has no generated runtime operation. */
		case 598:  /* sync  — synchronize */
		case 854:  /* eieio — enforce in-order execution of I/O */
			return true;
		case 512: /* mcrxr crD -- move XER[SO,OV,CA] to CR field, clear XER flags */
		{
			uint32_t crd_f = (op >> 23) & 0x7u;
			uint32_t dst_sh = (7u - crd_f) * 4u;
			lazy_flush_cr0(jit);
			/* Packed little-endian load {CNT, CA, OV, SO}; clear SO/OV/CA while preserving CNT & CMP. */
			a64_ldr_w_imm(jit.emit, RTMP0, RSTATE, PPCR_XER_SO);
			emit32(jit, 0x53000000u | (((32u - 3u) & 31u) << 16) | (0u << 10) | (RTMP0 << 5) | RTMP2); /* UBFIZ W2, W0, #3, #1 (SO<<3) */
			emit32(jit, 0x53000000u | (8u << 16) | (8u << 10) | (RTMP0 << 5) | RTMP1);                 /* UBFX W1, W0, #8, #1 (OV) */
			emit32(jit, 0x2A000000u | (2u << 10) | (RTMP1 << 16) | (RTMP2 << 5) | RTMP2);              /* ORR W2, W2, W1, LSL #2 */
			emit32(jit, 0x53000000u | (16u << 16) | (16u << 10) | (RTMP0 << 5) | RTMP1);               /* UBFX W1, W0, #16, #1 (CA) */
			emit32(jit, 0x2A000000u | (1u << 10) | (RTMP1 << 16) | (RTMP2 << 5) | RTMP2);              /* ORR W2, W2, W1, LSL #1 */
			emit_and_imm32(jit, RTMP0, RTMP0, 0xFF000000u, RTMP1);                                     /* keep CNT, clear SO/OV/CA */
			a64_str_w_imm(jit.emit, RTMP0, RSTATE, PPCR_XER_SO);
			a64_ldr_w_imm(jit.emit, RTMP1, RSTATE, PPCR_CR);
			emit32(jit, 0x33000000u | (((32u - dst_sh) & 31u) << 16) | (3u << 10) | (RTMP2 << 5) | RTMP1); /* BFI W1, W2, #dst_sh, #4 */
			a64_str_w_imm(jit.emit, RTMP1, RSTATE, PPCR_CR);
			return true;
		}
		case 20: /* lwarx rD,rA,rB — load word and reserve (P3a).
			 * same reservation model as the interpreter (ppc-execute.cpp execute_lwarx): EA=(rA|0)+rB;
			 * rD=mem[EA]; reserve_valid=1; reserve_addr=EA. Reservation lives in the
			 * shared regs struct (RSTATE+offset), so a JIT-lwarx / interp-stwcx. pair
			 * stays consistent. Profiler hot spot — see OPTIMIZATION-PLAN §P3a. */
		{
			/* EA → RTMP0 (32-bit guest effective address) */
			if (ra != 0) {
				int hA = ra_load(jit, ra); int hB = ra_load(jit, rb);
				emit32(jit, 0x0B000000 | (hB << 16) | (hA << 5) | RTMP0); /* ADD W0,W(hA),W(hB) */
			} else {
				int hB = ra_load(jit, rb); a64_mov_reg(jit.emit, RTMP0, hB);
			}
#if !defined(PPC_JIT_STANDALONE_HARNESS)
			if (ns_lwarx_align_trap_enabled()) {
				/* Flagless (EA & 3) alignment check: slow-exit to execute_lwarx for
				 * Alignment 0x600 before any memory read or register/reservation write. */
				emit32(jit, 0x12000400u | (RTMP0 << 5) | RTMP1); /* AND W1, W0, #3 */
				uint32_t *br_aligned = jit.emit.code_ptr;
				emit32(jit, 0x34000000u | RTMP1);                /* CBZ W1, aligned */
				emit32(jit, 0xD53B4200u | RSHADOW_NZCV);         /* MRS X9, NZCV */
				const uint8_t r24_slow_saved = gs_r24_save();
				XlDirtyRegSnap snap;
				snap.capture(s_arena_pin_active);
				const uint8_t sl_ctr_reg_plus1 =
					(s_sl_cur_ctr_host >= 0) ? (uint8_t)(s_sl_cur_ctr_host + 1) : 0u;
				emit_xl_slow_exit_with_snap(jit, s_arena_pin_active, snap, sl_ctr_reg_plus1,
				                            s_vscr_sat_qc_armed, op, pc, true,
				                            -1, s_xl_cur_rev_gpr_plus1, s_xl_cur_rev_host,
				                            s_sl_sink_cr.mem_in_body);
				gs_r24_restore(jit, r24_slow_saved);
				*br_aligned = 0x34000000u |
					(((uint32_t)(jit.emit.code_ptr - br_aligned) & 0x7ffffu) << 5) | RTMP1;
			}
#endif
			if (jit_load_direct_dest_enabled() && !lazy_cr0_valid) {
				int hD = ra_reserve_store(jit, rd);
				emit_guest_ldr_w_rev(jit, hD, RTMP0);
				a64_str_w_imm(jit.emit, RTMP0, RSTATE, PPCR_RESERVE_ADDR);
				a64_movz(jit.emit, RTMP2, 1, 0);
				a64_str_w_imm(jit.emit, RTMP2, RSTATE, PPCR_RESERVE_VALID);
				ra_commit_store(jit, rd, hD);
			} else {
				/* RTMP1 = byte-swapped mem[EA] */
				emit_guest_ldr_w_rev(jit, RTMP1, RTMP0);
				/* reserve_addr = EA; reserve_valid = 1 (RTMP0 still holds EA) */
				a64_str_w_imm(jit.emit, RTMP0, RSTATE, PPCR_RESERVE_ADDR);
				a64_movz(jit.emit, RTMP2, 1, 0);
				a64_str_w_imm(jit.emit, RTMP2, RSTATE, PPCR_RESERVE_VALID);
				/* rD = loaded value (do ra_store last — it is the only RA call that may
				 * spill via RTMP; RTMP1 survives it, mirroring lwzx case 23) */
				int hD = ra_store(jit, rd); a64_mov_reg(jit.emit, hD, RTMP1);
			}
			return true;
		}
		case 150: /* stwcx. rS,rA,rB — store word conditional (P3a).
			 * same reservation model as the interpreter (ppc-execute.cpp execute_stwcx): EA=(rA|0)+rB;
			 * CR0=0; if(reserve_valid){ if(reserve_addr==EA){ mem[EA]=rS; CR0.EQ=1 }
			 * reserve_valid=0 } CR0.SO=XER.SO. We clear reserve_valid unconditionally
			 * (0→0 when already clear is harmless, matching the conditional clear). */
		{
			int rs = PPC_RS(op);
			/* Front-load all ra_load()s before touching RTMP regs (only spills clobber RTMP). */
			int hS = ra_load(jit, rs);
			int hA = (ra != 0) ? ra_load(jit, ra) : -1;
			int hB = ra_load(jit, rb);
			/* EA → RTMP0 */
			if (ra != 0)
				emit32(jit, 0x0B000000 | (hB << 16) | (hA << 5) | RTMP0); /* ADD W0,W(hA),W(hB) */
			else
				a64_mov_reg(jit.emit, RTMP0, hB);
#if !defined(PPC_JIT_STANDALONE_HARNESS)
			if (ns_lwarx_align_trap_enabled()) {
				/* Flagless (EA & 3) alignment check: slow-exit to execute_stwcx for
				 * Alignment 0x600 before testing/clearing reservation or CR0. */
				emit32(jit, 0x12000400u | (RTMP0 << 5) | RTMP1); /* AND W1, W0, #3 */
				uint32_t *br_aligned = jit.emit.code_ptr;
				emit32(jit, 0x34000000u | RTMP1);                /* CBZ W1, aligned */
				emit32(jit, 0xD53B4200u | RSHADOW_NZCV);         /* MRS X9, NZCV */
				const uint8_t r24_slow_saved = gs_r24_save();
				XlDirtyRegSnap snap;
				snap.capture(s_arena_pin_active);
				const uint8_t sl_ctr_reg_plus1 =
					(s_sl_cur_ctr_host >= 0) ? (uint8_t)(s_sl_cur_ctr_host + 1) : 0u;
				emit_xl_slow_exit_with_snap(jit, s_arena_pin_active, snap, sl_ctr_reg_plus1,
				                            s_vscr_sat_qc_armed, op, pc, true,
				                            -1, s_xl_cur_rev_gpr_plus1, s_xl_cur_rev_host,
				                            s_sl_sink_cr.mem_in_body);
				gs_r24_restore(jit, r24_slow_saved);
				*br_aligned = 0x34000000u |
					(((uint32_t)(jit.emit.code_ptr - br_aligned) & 0x7ffffu) << 5) | RTMP1;
			}
#endif
			/* RTMP1 = reserve_valid (old); RTMP2 = reserve_addr (old) */
			a64_ldr_w_imm(jit.emit, RTMP1, RSTATE, PPCR_RESERVE_VALID);
			a64_ldr_w_imm(jit.emit, RTMP2, RSTATE, PPCR_RESERVE_ADDR);
			/* success = reserve_valid_old && (reserve_addr_old == EA) → RTMP2 (0/1) */
			emit32(jit, 0x6B00001F | (RTMP0 << 16) | (RTMP2 << 5));  /* CMP W2,W0 (reserve_addr==EA) */
			emit32(jit, 0x1A9F07E0 | (0x1 << 12) | RTMP2);           /* CSET W2, EQ (inv=NE=0x1) */
			emit32(jit, 0x0A000000 | (RTMP2 << 16) | (RTMP1 << 5) | RTMP2); /* AND W2,W1,W2 */
			/* RTMP3 = byte-swapped rS, then conditional store mem[EA]=rS if success */
			emit32(jit, 0x5AC00800 | (hS << 5) | RTMP3); /* REV W3,W(hS) */
			uint32_t *skip_store = jit.emit.code_ptr;
			emit32(jit, 0); /* CBZ W2,<join after resolved store>; patched below */
			emit_guest_str_w(jit, RTMP3, RTMP0);  /* STR W3,[RMEMBASE,W0] (one instruction) */
			const int32_t skip_store_off =
			        (int32_t)((uint8_t *)jit.emit.code_ptr - (uint8_t *)skip_store);
			*skip_store = 0x34000000u |
			        (((skip_store_off >> 2) & 0x7ffff) << 5) | RTMP2;
			/* Clear reserve_valid ONLY at the native join after emit_guest_str_w,
			 * never before it: emit_shadow_base's XLATE slow exit dispatches to
			 * emit_inline_interp_call -> execute_stwcx and exits via bare epilogue
			 * (never reaching this join). Clearing beforehand made execute_stwcx see
			 * reserve_valid==0 on RO-page DSI or TLB-miss slow exits, skipping both
			 * the store and DSI[store]. All native completions (fast-hit, miss-fill,
			 * keep, ea_wrap, and single-word BL MMIO thunk returning to site+4)
			 * preserve W2 and converge here; flagging by Bill Cavalieri
			 * (billcavalieri/macemu sheepforce, idea only; independent find). */
			a64_str_w_imm(jit.emit, 31 /*WZR*/, RSTATE, PPCR_RESERVE_VALID);
			/* CR0 (bits 31:28) nibble = 2*success + SO; LT=GT=0 */
			emit_read_xer_so(jit, RTMP1);                                  /* LDRB W1,[RSTATE,#XER_SO] */
			emit32(jit, 0x0B000000 | (RTMP2 << 16) | (1 << 10) | (RTMP1 << 5) | RTMP3); /* ADD W3,W1,W2 LSL #1 */
			lazy_flush_cr0(jit);  /* lazy CR0 is eager in practice, but be explicit before a direct CR write */
			/* Set Z=1 iff success (RTMP2==1) before the flag-preserving CR RMW so
			 * `lwarx; ...; stwcx.; bne-` fuses via JIT_NZCV_EQ_ONLY without reloading PPCR_CR. */
			emit32(jit, 0x7100041Fu | (RTMP2 << 5));                       /* CMP W2, #1 */
			a64_ldr_w_imm(jit.emit, RTMP0, RSTATE, PPCR_CR);
			emit32(jit, 0x33000000 | (4 << 16) | (3 << 10) | (RTMP3 << 5) | RTMP0); /* BFI W0,W3,#28,#4 */
			a64_str_w_imm(jit.emit, RTMP0, RSTATE, PPCR_CR);
			lazy_cr0_valid = false;
			s_live_nzcv_kind = JIT_NZCV_EQ_ONLY;
			s_live_nzcv_crd = 0;
			s_live_nzcv_code_ptr = jit.emit.code_ptr;
			return true;
		}

		/* mfsr / mfsrin / mfmsr.  Wave 0 made SR/MSR stored state and routed these through
		 * the interpreter so the old native constants (0 / 0xf072) could not diverge from
		 * it.  #2927 WP5 C2 reads the same stored fields natively instead (execute_mfsr,
		 * execute_mfsrin, execute_mfmsr are plain loads with no observer); the cold values
		 * still come from powerpc_cpu init, so paravirtual stays byte-identical.  The
		 * writers (mtsr/mtsrin/mtmsr) stay on the bridge. */
		case 595: /* mfsr rD,SR */
			if (!jit_sysreg_native_allowed())
				return false;
			{
				int hD = ra_store(jit, rd);
				a64_ldr_w_imm(jit.emit, hD, RSTATE, PPCR_SR0 + 4u * ((op >> 16) & 0xFu));
			}
			return true;
		case 659: /* mfsrin rD,rB: rD = sr[rB >> 28] */
			if (!jit_sysreg_native_allowed())
				return false;
			{
				/* Index from rB before allocating rD: rD may equal rB, and ra_store
				 * could otherwise reuse/evict the host register still holding rB.
				 * X1 must survive ra_store(): an eviction only stores the victim, and
				 * the flush below rules out the lazy-CR0 rematerialisation (which uses
				 * RTMP0-2) even though lazy CR0 is eager today. */
				lazy_flush_cr0(jit);
				int hB = ra_load(jit, rb);
				emit32(jit, 0x531C7C00u | ((uint32_t)hB << 5) | RTMP1);           /* LSR W1,W(hB),#28 */
				emit32(jit, 0x8B000800u | (RTMP1 << 16) | (RSTATE << 5) | RTMP1); /* ADD X1,X20,X1,LSL #2 */
				int hD = ra_store(jit, rd);
				a64_ldr_w_imm(jit.emit, hD, RTMP1, PPCR_SR0);                          /* LDR W(hD),[X1,#sr] */
			}
			return true;
		case 83: /* mfmsr rD */
			if (!jit_sysreg_native_allowed())
				return false;
			{
				int hD = ra_store(jit, rd);
				a64_ldr_w_imm(jit.emit, hD, RSTATE, PPCR_MSR);
			}
			return true;
		case 310: /* eciwx rD,rA,rB — external control in word: NOP */
			return true;
		case 438: /* ecowx rS,rA,rB — external control out word: NOP */
			return true;

		case 822: /* dss — data stream stop: NOP */
			return true;
		case 342: /* dst — data stream touch: NOP */
			return true;
		case 374: /* dstst — data stream touch for store: NOP */
			return true;


		case 597: /* lswi rD,rA,NB — load string word immediate */
		{
			uint32_t nb_field = rb;
			uint32_t nb = nb_field == 0 ? 32 : nb_field;
			if (ra == 0) { a64_movz(jit.emit, RTMP0, 0, 0); }
			else { int hA = ra_load(jit, ra); a64_mov_reg(jit.emit, RTMP0, hA); }
			emit_stage6_edp_transfer_preflight(jit, RTMP0, nb);
#if !defined(PPC_JIT_STANDALONE_HARNESS)
			if (s_xl_jit_emit && nb > 1u) {
				/* Flagless upfront DR=1 4 KiB page-straddle check: slow-exit to
				 * execute_load_string before any GPR write or RA eviction. */
				emit32(jit, 0x12002C00u | (RTMP0 << 5) | RTMP1); /* AND W1, W0, #0xfff */
				emit32(jit, 0x11000000u | ((nb - 1u) << 10) | (RTMP1 << 5) | RTMP1); /* ADD W1, W1, #(nb-1) */
				uint32_t *br_no_straddle = jit.emit.code_ptr;
				emit32(jit, 0x36600000u | RTMP1);                /* TBZ W1, #12, no_straddle */
				a64_ldr_w_imm(jit.emit, RTMP1, RSTATE, PPCR_MSR);
				uint32_t *br_dr0 = jit.emit.code_ptr;
				emit32(jit, 0x36200000u | RTMP1);                /* TBZ W1, #4, no_straddle (DR=0) */
				emit32(jit, 0xD53B4200u | RSHADOW_NZCV);         /* MRS X9, NZCV */
				const uint8_t r24_slow_saved = gs_r24_save();
				XlDirtyRegSnap snap;
				snap.capture(s_arena_pin_active);
				const uint8_t sl_ctr_reg_plus1 =
					(s_sl_cur_ctr_host >= 0) ? (uint8_t)(s_sl_cur_ctr_host + 1) : 0u;
				emit_xl_slow_exit_with_snap(jit, s_arena_pin_active, snap, sl_ctr_reg_plus1,
				                            s_vscr_sat_qc_armed, op, pc, true,
				                            -1, s_xl_cur_rev_gpr_plus1, s_xl_cur_rev_host,
				                            s_sl_sink_cr.mem_in_body);
				gs_r24_restore(jit, r24_slow_saved);
				uint32_t *no_straddle = jit.emit.code_ptr;
				*br_no_straddle = 0x36600000u |
					(((uint32_t)(no_straddle - br_no_straddle) & 0x3fffu) << 5) | RTMP1;
				*br_dr0 = 0x36200000u |
					(((uint32_t)(no_straddle - br_dr0) & 0x3fffu) << 5) | RTMP1;
			}
#endif
			uint32_t r = rd;
			uint32_t bytes_done = 0;
			while (bytes_done < nb) {
				if (nb - bytes_done >= 4) {
					emit_guest_ldr_w_rev(jit, RTMP1, RTMP0);
					int hR = ra_store(jit, r); a64_mov_reg(jit.emit, hR, RTMP1);
					if (bytes_done + 4 < nb) emit32(jit, 0x11001000 | (RTMP0 << 5) | RTMP0); /* EA += 4 */
					bytes_done += 4;
				} else {
					a64_movz(jit.emit, RTMP1, 0, 0);
					for (uint32_t b = 0; b < nb - bytes_done; b++) {
						emit_guest_ldrb(jit, RTMP2, RTMP0);
						emit32(jit, 0x11000400 | (RTMP0 << 5) | RTMP0); /* EA += 1 */
						uint32_t sh = (3 - b) * 8;
						if (sh) { emit_load_imm32(jit, 3, sh); emit32(jit, 0x1AC02000 | (3 << 16) | (RTMP2 << 5) | RTMP2); }
						emit32(jit, 0x2A000000 | (RTMP2 << 16) | (RTMP1 << 5) | RTMP1); /* ORR */
					}
					int hR = ra_store(jit, r); a64_mov_reg(jit.emit, hR, RTMP1);
					bytes_done = nb;
				}
				r = (r + 1) & 31;
			}
			return true;
		}
		case 725: /* stswi rS,rA,NB — store string word immediate */
		{
			uint32_t nb_field = rb;
			uint32_t nb = nb_field == 0 ? 32 : nb_field;
			if (ra == 0) { a64_movz(jit.emit, RTMP0, 0, 0); }
			else { int hA = ra_load(jit, ra); a64_mov_reg(jit.emit, RTMP0, hA); }
			emit_stage6_edp_transfer_preflight(jit, RTMP0, nb);
#if !defined(PPC_JIT_STANDALONE_HARNESS)
			if (s_xl_jit_emit && nb > 1u) {
				/* Flagless upfront DR=1 4 KiB page-straddle check: slow-exit to
				 * execute_store_string before any partial page-1 store. */
				emit32(jit, 0x12002C00u | (RTMP0 << 5) | RTMP1); /* AND W1, W0, #0xfff */
				emit32(jit, 0x11000000u | ((nb - 1u) << 10) | (RTMP1 << 5) | RTMP1); /* ADD W1, W1, #(nb-1) */
				uint32_t *br_no_straddle = jit.emit.code_ptr;
				emit32(jit, 0x36600000u | RTMP1);                /* TBZ W1, #12, no_straddle */
				a64_ldr_w_imm(jit.emit, RTMP1, RSTATE, PPCR_MSR);
				uint32_t *br_dr0 = jit.emit.code_ptr;
				emit32(jit, 0x36200000u | RTMP1);                /* TBZ W1, #4, no_straddle (DR=0) */
				emit32(jit, 0xD53B4200u | RSHADOW_NZCV);         /* MRS X9, NZCV */
				const uint8_t r24_slow_saved = gs_r24_save();
				XlDirtyRegSnap snap;
				snap.capture(s_arena_pin_active);
				const uint8_t sl_ctr_reg_plus1 =
					(s_sl_cur_ctr_host >= 0) ? (uint8_t)(s_sl_cur_ctr_host + 1) : 0u;
				emit_xl_slow_exit_with_snap(jit, s_arena_pin_active, snap, sl_ctr_reg_plus1,
				                            s_vscr_sat_qc_armed, op, pc, true,
				                            -1, s_xl_cur_rev_gpr_plus1, s_xl_cur_rev_host,
				                            s_sl_sink_cr.mem_in_body);
				gs_r24_restore(jit, r24_slow_saved);
				uint32_t *no_straddle = jit.emit.code_ptr;
				*br_no_straddle = 0x36600000u |
					(((uint32_t)(no_straddle - br_no_straddle) & 0x3fffu) << 5) | RTMP1;
				*br_dr0 = 0x36200000u |
					(((uint32_t)(no_straddle - br_dr0) & 0x3fffu) << 5) | RTMP1;
			}
#endif
			uint32_t r = PPC_RS(op);
			uint32_t bytes_done = 0;
			while (bytes_done < nb) {
				if (nb - bytes_done >= 4) {
					int hR = ra_load(jit, r);
					emit32(jit, 0x5AC00800 | (hR << 5) | RTMP1); /* REV W1, W(hR) */
					emit_guest_str_w(jit, RTMP1, RTMP0);
					emit32(jit, 0x11001000 | (RTMP0 << 5) | RTMP0); /* EA += 4 */
					bytes_done += 4;
				} else {
					int hR = ra_load(jit, r);
					a64_mov_reg(jit.emit, RTMP1, hR);
					for (uint32_t b = 0; b < nb - bytes_done; b++) {
						a64_mov_reg(jit.emit, RTMP2, RTMP1);
						uint32_t sh = (3 - b) * 8;
						if (sh) { emit_load_imm32(jit, 3, sh); emit32(jit, 0x1AC02400 | (3 << 16) | (RTMP2 << 5) | RTMP2); }
						emit_guest_strb(jit, RTMP2, RTMP0);
						emit32(jit, 0x11000400 | (RTMP0 << 5) | RTMP0); /* EA += 1 */
					}
					bytes_done = nb;
				}
				r = (r + 1) & 31;
			}
			return true;
		}
		case 533: /* lswx rD,rA,rB — load string word indexed */
			return emit_string_x(jit, false, op, pc);
		case 661: /* stswx rS,rA,rB — store string word indexed */
			return emit_string_x(jit, true, op, pc);



		/* === 64-bit G5/PPC970 XO31 instructions === */

		case 27: /* sld rA,rS,rB */
		{	emit_load_gpr64(jit, RTMP0, PPC_RS(op));
			int hB = ra_load(jit, rb);
			emit32(jit, 0x9AC02000 | (hB << 16) | (RTMP0 << 5) | RTMP0); /* LSL Xd,Xn,Xm */
			emit_store_gpr64(jit, RTMP0, ra);
			if (op & 1) lazy_update_cr0(jit, RTMP0);
			return true;
		}

		case 539: /* srd rA,rS,rB */
		{	emit_load_gpr64(jit, RTMP0, PPC_RS(op));
			int hB = ra_load(jit, rb);
			emit32(jit, 0x9AC02400 | (hB << 16) | (RTMP0 << 5) | RTMP0); /* LSR Xd,Xn,Xm */
			emit_store_gpr64(jit, RTMP0, ra);
			if (op & 1) lazy_update_cr0(jit, RTMP0);
			return true;
		}

		case 794: /* srad rA,rS,rB — shift right algebraic doubleword */
		{	emit_load_gpr64(jit, RTMP0, PPC_RS(op));
			int hB = ra_load(jit, rb);
			emit32(jit, 0x9AC02800 | (hB << 16) | (RTMP0 << 5) | RTMP0); /* ASR Xd,Xn,Xm */
			emit_store_gpr64(jit, RTMP0, ra);
			/* KNOWN LIMITATION: CA hardcoded to 0. Correct behavior:
			 * CA = (rS < 0) && (shifted-out bits != 0). Not implemented because
			 * srad is a PPC64/G5 instruction unreachable by 32-bit Mac OS guests.
			 * If G5 emulation is added, this needs the full shifted-out-bits check. */
			emit_set_xer_ca(jit, 0);
			if (op & 1) lazy_update_cr0(jit, RTMP0);
			return true;
		}

		case 826: /* sradi rA,rS,SH — shift right algebraic doubleword immediate */
		{
			uint32_t sh = ((op >> 11) & 0x1F) | (((op >> 1) & 1) << 5);
			emit_load_gpr64(jit, RTMP0, PPC_RS(op));
			if (sh) emit32(jit, 0x9340FC00 | (sh << 10) | (RTMP0 << 5) | RTMP0); /* ASR Xd,Xn,#sh */
			emit_store_gpr64(jit, RTMP0, ra);
			/* KNOWN LIMITATION: CA hardcoded to 0 (same as srad above). */
			emit_set_xer_ca(jit, 0);
			if (op & 1) lazy_update_cr0(jit, RTMP0);
			return true;
		}

		case 58: /* cntlzd rA,rS */
		{	emit_load_gpr64(jit, RTMP0, PPC_RS(op));
			emit32(jit, 0xDAC01000 | (RTMP0 << 5) | RTMP0); /* CLZ Xd,Xn */
			int hA = ra_store(jit, ra); a64_mov_reg(jit.emit, hA, RTMP0);
			a64_str_w_imm(jit.emit, 31, RSTATE, PPCR_GPR_HI(ra));
			if (op & 1) lazy_update_cr0(jit, hA);
			return true;
		}

		case 986: /* extsw rA,rS — sign-extend word to doubleword */
		{	int hS = ra_load(jit, PPC_RS(op));
			emit32(jit, 0x93407C00 | (hS << 5) | RTMP0); /* SXTW X0,W(hS) */
			emit_store_gpr64(jit, RTMP0, ra);
			if (op & 1) lazy_update_cr0(jit, RTMP0);
			return true;
		}

		case 233: /* mulld rD,rA,rB */
			emit_load_gpr64(jit, RTMP0, ra);
			emit_load_gpr64_tmp(jit, RTMP1, rb, RTMP2); /* don't clobber RTMP0 operand */
			emit32(jit, 0x9B007C00 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); /* MUL Xd,Xn,Xm */
			emit_store_gpr64(jit, RTMP0, rd);
			if (op & 1) lazy_update_cr0(jit, RTMP0);
			return true;

		case 9: /* mulhdu rD,rA,rB */
			emit_load_gpr64(jit, RTMP0, ra);
			emit_load_gpr64_tmp(jit, RTMP1, rb, RTMP2); /* don't clobber RTMP0 operand */
			emit32(jit, 0x9BC07C00 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); /* UMULH Xd,Xn,Xm */
			emit_store_gpr64(jit, RTMP0, rd);
			if (op & 1) lazy_update_cr0(jit, RTMP0);
			return true;

		case 73: /* mulhd rD,rA,rB */
			emit_load_gpr64(jit, RTMP0, ra);
			emit_load_gpr64_tmp(jit, RTMP1, rb, RTMP2); /* don't clobber RTMP0 operand */
			emit32(jit, 0x9B407C00 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); /* SMULH Xd,Xn,Xm */
			emit_store_gpr64(jit, RTMP0, rd);
			if (op & 1) lazy_update_cr0(jit, RTMP0);
			return true;

		case 457: /* divdu rD,rA,rB */
			emit_load_gpr64(jit, RTMP0, ra);
			emit_load_gpr64_tmp(jit, RTMP1, rb, RTMP2); /* don't clobber RTMP0 operand */
			emit32(jit, 0x9AC00800 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); /* UDIV Xd,Xn,Xm */
			emit_store_gpr64(jit, RTMP0, rd);
			if (op & 1) lazy_update_cr0(jit, RTMP0);
			return true;

		case 489: /* divd rD,rA,rB */
			emit_load_gpr64(jit, RTMP0, ra);
			emit_load_gpr64_tmp(jit, RTMP1, rb, RTMP2); /* don't clobber RTMP0 operand */
			emit32(jit, 0x9AC00C00 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); /* SDIV Xd,Xn,Xm */
			emit_store_gpr64(jit, RTMP0, rd);
			if (op & 1) lazy_update_cr0(jit, RTMP0);
			return true;

		/* 64-bit load/store indexed */
		case 21: /* ldx rD,rA,rB */
		{	if (ra != 0) { int hA = ra_load(jit, ra); int hB = ra_load(jit, rb); emit32(jit, 0x0B000000 | (hB << 16) | (hA << 5) | RTMP0); }
			else { int hB = ra_load(jit, rb); emit_mov_ea32(jit, RTMP0, hB); }
			emit_guest_ldr_x_rev(jit, RTMP1, RTMP0); /* LDR Xt,[Xn] + REV */
			emit_store_gpr64(jit, RTMP1, rd);
			return true;
		}

		case 53: /* ldux rD,rA,rB */
		{	int hA = ra_load(jit, ra); int hB = ra_load(jit, rb);
			emit32(jit, 0x0B000000 | (hB << 16) | (hA << 5) | RTMP0);
			int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); /* update rA */
			emit_guest_ldr_x_rev(jit, RTMP1, RTMP0);
			emit_store_gpr64(jit, RTMP1, rd);
			return true;
		}

		case 149: /* stdx rS,rA,rB */
		{	if (ra != 0) { int hA = ra_load(jit, ra); int hB = ra_load(jit, rb); emit32(jit, 0x0B000000 | (hB << 16) | (hA << 5) | RTMP0); }
			else { int hB = ra_load(jit, rb); emit_mov_ea32(jit, RTMP0, hB); }
			emit_mov_ea32(jit, RTMP2, RTMP0); /* save zero-extended 32-bit EA */
			emit_load_gpr64(jit, RTMP1, PPC_RS(op));
			emit32(jit, 0xDAC00C00 | (RTMP1 << 5) | RTMP1);
			emit_guest_str_x(jit, RTMP1, RTMP2);
			return true;
		}

		case 181: /* stdux rS,rA,rB */
		{	int hA = ra_load(jit, ra); int hB = ra_load(jit, rb);
			emit32(jit, 0x0B000000 | (hB << 16) | (hA << 5) | RTMP0);
			int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); /* update rA */
			emit_mov_ea32(jit, RTMP2, RTMP0); /* save zero-extended 32-bit EA */
			emit_load_gpr64(jit, RTMP1, PPC_RS(op));
			emit32(jit, 0xDAC00C00 | (RTMP1 << 5) | RTMP1);
			emit_guest_str_x(jit, RTMP1, RTMP2);
			return true;
		}

		case 84: /* ldarx rD,rA,rB — 64-bit load and reserve.
		         * KNOWN LIMITATION: reservation state not set (simplified as plain load). */
		{	if (ra != 0) { int hA = ra_load(jit, ra); int hB = ra_load(jit, rb); emit32(jit, 0x0B000000 | (hB << 16) | (hA << 5) | RTMP0); }
			else { int hB = ra_load(jit, rb); emit_mov_ea32(jit, RTMP0, hB); }
			emit_guest_ldr_x_rev(jit, RTMP1, RTMP0);
			emit_store_gpr64(jit, RTMP1, rd);
			return true;
		}

		case 214: /* stdcx. rS,rA,rB — 64-bit store conditional.
		         * KNOWN LIMITATION: always succeeds without checking reservation. */
		{	if (ra != 0) { int hA = ra_load(jit, ra); int hB = ra_load(jit, rb); emit32(jit, 0x0B000000 | (hB << 16) | (hA << 5) | RTMP0); }
			else { int hB = ra_load(jit, rb); emit_mov_ea32(jit, RTMP0, hB); }
			emit_mov_ea32(jit, RTMP2, RTMP0);
			emit_load_gpr64(jit, RTMP1, PPC_RS(op));
			emit32(jit, 0xDAC00C00 | (RTMP1 << 5) | RTMP1);
			emit_guest_str_x(jit, RTMP1, RTMP2);
			lazy_flush_cr0(jit);
			a64_ldr_w_imm(jit.emit, RTMP0, RSTATE, PPCR_CR);
			emit_load_imm32(jit, RTMP1, ~(0xF << 28)); emit32(jit, 0x0A000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0);
			emit_load_imm32(jit, RTMP1, 0x20000000); emit32(jit, 0x2A000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0);
			a64_str_w_imm(jit.emit, RTMP0, RSTATE, PPCR_CR);
			return true;
		}

		case 4: /* tw — trap word: fall back so interpreter can evaluate trap */
			return false;

									default:
			jit_xo_miss[(op >> 1) & 0x3FF]++;
			return false;
		}
	}

	case 32: /* lwz rD,d(rA) */
		/* The canonical data transaction owns both success and precise DSI.
		 * Deopt before emitting a native memory instruction; the common inline
		 * interpreter bridge flushes architectural state and ends this block
		 * through its bare epilogue, with no sequential native tail or chain. */
		if (newsheep::nkdr::internal::guest_dsi_live_route_enabled())
			return false;
	{	rd = PPC_RD(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
		const bool pointer_chase_site = jit_pointer_chase_armed &&
		    jit_pointer_chase_compiling_pc == pc &&
		    op == jit_pointer_chase_words[0];
		if (pointer_chase_site)
			ra_materialize_gpr(jit, 3);
		if (ra == 0) {
			emit_load_imm32(jit, RTMP0, (int32_t)simm);
		} else {
			int hA = ra_load(jit, ra);
			emit_add_imm32(jit, RTMP0, hA, (int32_t)simm);
		}
        if (wp4_native_site(pc)) {
            uint32_t *wp4_wrap_br=emit_ea_wrap_guard_begin(jit, RTMP0,4);
            emit_shadow_base(jit, RTMP0,4);
            uint32_t *wp4_site=emit_wp4_native_begin(jit, wp4_path_census::site_at(pc)>=0);
            jit_fatal_record_native_load(jit, 4,RTMP0);
            jit_mmio_site_pc_note(jit.emit.code_ptr);
            a64_ldr_w_reg(jit.emit, RTMP1,RSHADOW_BASE,RTMP0);
            emit32(jit, 0x5AC00800 | (RTMP1 << 5) | RTMP1); /* REV */
            emit_wp4_native_complete(jit, pc,op,wp4_site,false,RTMP1,RTMP0);
            uint32_t *b_done=jit.emit.code_ptr; emit32(jit, 0x14000000u);
            uint32_t *wrap=jit.emit.code_ptr;
            *wp4_wrap_br |= ((uint32_t)(wrap - wp4_wrap_br) & 0x3fffu) << 5;
            emit_ea_wrap_cold_call(jit, RTMP1,RTMP0,4,false);
#if !defined(PPC_JIT_STANDALONE_HARNESS)
            if (s_xl_jit_emit) {
                uint32_t *wp4_wrap_ok = jit.emit.code_ptr;
                emit32(jit, 0x34000000u | RSHADOW_TMP); /* CBZ W11, wp4_rev */
                emit_xl_wrap_slow_exit_inline(jit);
                uint32_t *wp4_rev = jit.emit.code_ptr;
                *wp4_wrap_ok |= ((uint32_t)(wp4_rev - wp4_wrap_ok) & 0x7ffffu) << 5;
            }
#endif
            emit32(jit, 0x5AC00800 | (RTMP1 << 5) | RTMP1); /* REV */
            uint32_t *done=jit.emit.code_ptr;
            *b_done |= ((uint32_t)(done - b_done)) & 0x03ffffffu;
        } else if (jit_load_direct_dest_enabled() && !lazy_cr0_valid && !pointer_chase_site) {
            int hD = ra_reserve_store(jit, rd);
            if (s_rev_cancel_load_active)
                emit_guest_ldr_w(jit, hD, RTMP0); /* raw LDR W(hD), [RMEMBASE, X0] (REV cancelled) */
            else
                emit_guest_ldr_w_rev(jit, hD, RTMP0); /* LDR W(hD), [RMEMBASE, X0] + REV */
            ra_commit_store(jit, rd, hD);
            return true;
        } else {
            if (s_rev_cancel_load_active)
                emit_guest_ldr_w(jit, RTMP1, RTMP0); /* raw LDR Wt, [RMEMBASE, X0] (REV cancelled) */
            else
                emit_guest_ldr_w_rev(jit, RTMP1, RTMP0); /* LDR Wt, [RMEMBASE, X0] + REV */
        }
		int hD = ra_store(jit, rd); a64_mov_reg(jit.emit, hD, RTMP1);
		if (pointer_chase_site) {
			/* Only this exact loop's lwz is followed immediately by lbz 4(r12).
			 * Check the wrapped byte EA in native code. Normal in-RAM hops skip
			 * the helper and its extra source read, which otherwise slows this
			 * exact pointer loop enough to perturb a long install. The first
			 * execution still calls once for an in-band liveness receipt; any
			 * invalid result calls before lbz can fault. The call preserves
			 * cached x21-x28, and lbz rebuilds its scratch registers. This is a
			 * diagnostic range filter, not a replacement for guest translation. */
			const bool no_wrap_ram = (uint64_t)jit_pointer_chase_ram_base +
			    jit_pointer_chase_ram_size <= (1ull << 32);
			uint32_t *invalid = NULL, *already_seen = NULL;
			if (no_wrap_ram) {
				/* Subtraction is an exact unsigned range test only if the
				 * configured RAM interval itself does not wrap. On a wrapped
				 * interval, retain the slow helper instead of skipping a bad EA. */
				emit32(jit, 0x11001000u | (RTMP1 << 5) | RTMP2); /* ADD W2,W1,#4 */
				if (jit_pointer_chase_ram_base) {
					emit_load_imm32(jit, 16, (int32_t)jit_pointer_chase_ram_base);
					emit32(jit, 0x4B000000u | (16u << 16) |
					       (RTMP2 << 5) | RTMP2); /* SUB W2,W2,W16 */
				}
				emit_load_imm32(jit, 16, (int32_t)jit_pointer_chase_ram_size);
				emit32(jit, 0x6B00001Fu | (16u << 16) | (RTMP2 << 5)); /* CMP W2,W16 */
				invalid = jit.emit.code_ptr; emit32(jit, 0); /* B.HS call */
				emit_load_imm64(jit, 16, (uint64_t)(uintptr_t)&jit_pointer_chase_executed);
				a64_ldr_w_imm(jit.emit, 16, 16, 0);
				already_seen = jit.emit.code_ptr; emit32(jit, 0); /* CBNZ W16, done */
			}
			uint32_t *call = jit.emit.code_ptr;
			if (s_arena_pin_active && __builtin_expect(s_arena_pin_mutant != ARENA_PIN_MUT_DROP_BLR_FLUSH, 1))
				emit_arena_pin_flush(jit, false);
			a64_mov_reg(jit.emit, 3, hD);
			a64_mov_reg(jit.emit, 2, RTMP1);
			a64_mov_reg(jit.emit, 1, RTMP0);
			a64_ldr_w_imm(jit.emit, 4, RSTATE, PPCR_GPR(3));
			a64_ldr_w_imm(jit.emit, 5, RSTATE, PPCR_LR);
			a64_mov_reg(jit.emit, 6, RMEMBASE);
			emit_load_imm32(jit, 0, (int32_t)pc);
			emit_load_imm64(jit, 16, (uint64_t)(uintptr_t)&ppc_jit_aarch64_pointer_chase_hit);
			/* No FPR/VR flush precedes this call and the skip arms rejoin at done,
			 * so a dirty cached FPR/VR may live only in V8-V31. The C ABI can clobber
			 * Q16-Q31 and upper 64 bits of Q8-Q15, and resetting the FP/VR caches
			 * would drop the value on the skip arms. Preserve full Q8-Q31 and FPSR
			 * (incl. QC) across the call (400 B, 16B-aligned). */
			emit32(jit, 0xD53B4420u | 9u); /* MRS x9, FPSR */
			a64_stp_pre(jit.emit, 9, 31, A64_SP, -16);
			for (unsigned q = 8; q < 32; q += 2)
				emit32(jit, 0xAD800000u | (0x7eu << 15) | ((q + 1) << 10) | (31u << 5) | q); /* STP Qq,Qq+1,[SP,#-32]! */
			a64_blr(jit.emit, 16);
			for (int q = 30; q >= 8; q -= 2)
				emit32(jit, 0xACC00000u | (2u << 15) | ((q + 1) << 10) | (31u << 5) | q); /* LDP Qq,Qq+1,[SP],#32 */
			a64_ldp_post(jit.emit, 9, 31, A64_SP, 16);
			emit32(jit, 0xD51B4420u | 9u); /* MSR FPSR, x9 */
#if !defined(PPC_JIT_STANDALONE_HARNESS)
			emit_xl_msr_hoist_reload_if_active(jit);
#endif
			uint32_t *done = jit.emit.code_ptr;
			auto branch_words = [](uint32_t *from, uint32_t *to) -> uint32_t {
				return ((uint32_t)((intptr_t)to - (intptr_t)from) >> 2) & 0x7ffffu;
			};
			if (no_wrap_ram) {
				*invalid = 0x54000002u | (branch_words(invalid, call) << 5); /* B.HS */
				*already_seen = 0x35000000u |
				                (branch_words(already_seen, done) << 5) | 16u; /* CBNZ W16 */
			}
		}
		return true;
	}

	case 36: /* stw rS,d(rA) */
		if (newsheep::nkdr::internal::guest_dsi_live_route_enabled())
			return false;
	{	rd = PPC_RS(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
		if (s_rev_cancel_store_active) {
			if (ra == 0) {
				emit_load_imm32(jit, RTMP0, (int32_t)simm);
			} else {
				int hA = ra_load(jit, ra);
				emit_add_imm32(jit, RTMP0, hA, (int32_t)simm);
			}
			int hS = ra_load(jit, rd);
#if !defined(PPC_JIT_STANDALONE_HARNESS)
			s_xl_cur_rev_gpr_plus1 = (uint8_t)(rd + 1u);
			s_xl_cur_rev_host = (uint8_t)hS;
#endif
			emit_guest_word_store(jit, hS, RTMP0, 0, wp4_native_site(pc) ? pc : 0, op);
#if !defined(PPC_JIT_STANDALONE_HARNESS)
			s_xl_cur_rev_gpr_plus1 = 0;
			s_xl_cur_rev_host = 0;
#endif
			emit_arena_stlog(jit, 4, hS, 1);
			return true;
		}
		int hS = ra_load(jit, rd);
		emit32(jit, 0x5AC00800 | (hS << 5) | RTMP1); /* REV W1, W(hS) */
		if (ra == 0) {
			emit_load_imm32(jit, RTMP0, (int32_t)simm);
		} else {
			int hA = ra_load(jit, ra);
			emit_add_imm32(jit, RTMP0, hA, (int32_t)simm);
		}
		emit_guest_word_store(jit, RTMP1, RTMP0,0,wp4_native_site(pc)?pc:0,op); /* original selected-base STR */
		emit_arena_stlog(jit, 4, RTMP1, 1);  /* L3: word store, un-REV RTMP1 */
		return true;
	}

	case 34: /* lbz rD,d(rA) */
	{	rd = PPC_RD(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
		if (ra == 0) {
			emit_load_imm32(jit, RTMP0, (int32_t)simm);
		} else {
			int hA = ra_load(jit, ra);
			emit_add_imm32(jit, RTMP0, hA, (int32_t)simm);
		}
		if (jit_load_direct_dest_enabled() && !lazy_cr0_valid) {
			int hD = ra_reserve_store(jit, rd);
			emit_guest_ldrb(jit, hD, RTMP0); /* LDRB W(hD), [RMEMBASE, X0] */
			ra_commit_store(jit, rd, hD);
		} else {
			emit_guest_ldrb(jit, RTMP1, RTMP0); /* LDRB Wt, [RMEMBASE, X0] */
			int hD = ra_store(jit, rd); a64_mov_reg(jit.emit, hD, RTMP1);
		}
		return true;
	}

	case 38: /* stb rS,d(rA) */
	{	rd = PPC_RS(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
		int hS = ra_load(jit, rd);
		if (ra == 0) {
			emit_load_imm32(jit, RTMP0, (int32_t)simm);
		} else {
			int hA = ra_load(jit, ra);
			emit_add_imm32(jit, RTMP0, hA, (int32_t)simm);
		}
		emit_guest_strb(jit, hS, RTMP0); /* STRB Wt, [RMEMBASE, X0] */
		emit_arena_stlog(jit, 1, hS, 0);  /* L3: byte store, value in hS */
		return true;
	}

	case 40: /* lhz rD,d(rA) */
	{	rd = PPC_RD(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
		if (ra == 0) {
			emit_load_imm32(jit, RTMP0, (int32_t)simm);
		} else {
			int hA = ra_load(jit, ra);
			emit_add_imm32(jit, RTMP0, hA, (int32_t)simm);
		}
		if (jit_load_direct_dest_enabled() && !lazy_cr0_valid) {
			int hD = ra_reserve_store(jit, rd);
			emit_guest_ldrh_rev(jit, hD, RTMP0); /* LDRH W(hD), [RMEMBASE, X0] + REV16 */
			ra_commit_store(jit, rd, hD);
		} else {
			emit_guest_ldrh_rev(jit, RTMP1, RTMP0); /* LDRH Wt, [RMEMBASE, X0] + REV16 */
			int hD = ra_store(jit, rd); a64_mov_reg(jit.emit, hD, RTMP1);
		}
		return true;
	}

	case 44: /* sth rS,d(rA) */
	{	rd = PPC_RS(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
		int hS = ra_load(jit, rd);
		emit32(jit, 0x5AC00400 | (hS << 5) | RTMP1); /* REV16 W1, W(hS) */
		if (ra == 0) {
			emit_load_imm32(jit, RTMP0, (int32_t)simm);
		} else {
			int hA = ra_load(jit, ra);
			emit_add_imm32(jit, RTMP0, hA, (int32_t)simm);
		}
		emit_guest_strh(jit, RTMP1, RTMP0); /* STRH Wt, [RMEMBASE, X0] */
		emit_arena_stlog(jit, 2, RTMP1, 2);  /* L3: half store, un-REV16 RTMP1 */
		return true;
	}

	case 12: /* addic rD,rA,SIMM (sets XER[CA]) */
	{	rd = PPC_RD(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
		int hA = ra_load(jit, ra);
		int hD = ra_store(jit, rd);
		emit_adds_imm32(jit, hD, hA, (int32_t)simm);
		emit_finish_xer_ca_from_carry(jit, false);
		return true;
	}

	case 21: /* rlwinm rA,rS,SH,MB,ME */
	{
		uint32_t rs = PPC_RS(op);
		ra = PPC_RA(op);
		uint32_t sh = (op >> 11) & 0x1F;
		uint32_t mb = (op >> 6) & 0x1F;
		uint32_t me = (op >> 1) & 0x1F;
		int hS = ra_load(jit, rs);
		int hA = ra_store(jit, ra);
		/* Single-instruction ARM64 UBFM fast paths for non-wrapping rlwinm forms:
		 *  - Pure copy: sh==0 && mb==0 && me==31 -> MOV (0 insns if hA==hS)
		 *  - UBFX (covers extrwi, srwi, clrlwi): me==31 and ((32-sh)&31) + (32-mb) <= 32
		 *  - UBFIZ (covers slwi and masked-slwi): sh in [1,31], mb<=me, me==31-sh */
		if (sh == 0 && mb == 0 && me == 31) {
			if (hA != hS) a64_mov_reg(jit.emit, hA, hS);
			if (op & 1) lazy_update_cr0(jit, hA);
			return true;
		}
		if (me == 31) {
			uint32_t lsb = (32u - sh) & 31u;
			uint32_t width = 32u - mb;
			if (lsb + width <= 32u) {
				emit32(jit, 0x53000000u | (lsb << 16) | ((lsb + width - 1u) << 10) | ((uint32_t)hS << 5) | (uint32_t)hA); /* UBFX */
				if (op & 1) lazy_update_cr0(jit, hA);
				return true;
			}
		}
		if (sh >= 1 && sh <= 31 && mb <= me && me == 31u - sh) {
			uint32_t immr = 32u - sh;
			uint32_t imms = me - mb;
			emit32(jit, 0x53000000u | (immr << 16) | (imms << 10) | ((uint32_t)hS << 5) | (uint32_t)hA); /* UBFIZ / LSL */
			if (op & 1) lazy_update_cr0(jit, hA);
			return true;
		}
		uint32_t mask = 0;
		if (mb <= me) {
			for (uint32_t i = mb; i <= me; i++) mask |= (0x80000000U >> i);
		} else {
			for (uint32_t i = 0; i <= me; i++) mask |= (0x80000000U >> i);
			for (uint32_t i = mb; i <= 31; i++) mask |= (0x80000000U >> i);
		}
		/* sh!=0 rotates rS into hA (EXTR), then AND masks hA in place. sh==0 skips the
		 * rotate AND the copy — AND reads rS directly into hA (clrlwi/clrrwi: −1 insn
		 * when rs!=ra). Pure copy (sh==0, full mask, rs!=ra) still needs one MOV. */
		int and_src;
		if (sh) {
			uint32_t ror_amt = (32 - sh) & 0x1F;
			emit32(jit, 0x13800000 | (hS << 16) | (ror_amt << 10) | (hS << 5) | hA); /* EXTR hS->hA */
			and_src = hA;
		} else {
			and_src = hS;
		}
		if (mask != 0xFFFFFFFF)
			emit_and_imm32(jit, hA, and_src, mask, RTMP0);
		else if (and_src != hA)
			a64_mov_reg(jit.emit, hA, hS);
		if (op & 1) lazy_update_cr0(jit, hA);
		return true;
	}

	case 20: /* rlwimi rA,rS,SH,MB,ME (insert) */
	{
		uint32_t rs = PPC_RS(op);
		ra = PPC_RA(op);
		uint32_t sh = (op >> 11) & 0x1F;
		uint32_t mb = (op >> 6) & 0x1F;
		uint32_t me = (op >> 1) & 0x1F;
		int hS = ra_load(jit, rs);
		int hA = ra_load(jit, ra); /* read current rA BEFORE store */
		uint32_t insert_word;
		if (jit_rlwimi_bfi_enabled &&
		    a64_encode_rlwimi_bfi(sh, mb, me, hS, hA, &insert_word)) {
			/* Sources are already resident, including rS==rA. Marking this
			 * existing destination dirty cannot evict either input. BFM reads
			 * both old operands before its single write; Rc keeps the existing
			 * CR0/SO path. No memory, fault, or dispatch boundary is changed. */
			int hAw = ra_store(jit, ra);
			emit32(jit, insert_word);
			if (op & 1) lazy_update_cr0(jit, hAw);
			return true;
		}
		/* Rotate rS left by SH into RTMP0 */
		if (sh) {
			uint32_t ror_amt = (32 - sh) & 0x1F;
			emit32(jit, 0x13800000 | (hS << 16) | (ror_amt << 10) | (hS << 5) | RTMP0);
		} else {
			a64_mov_reg(jit.emit, RTMP0, hS);
		}
		uint32_t mask = 0;
		if (mb <= me) {
			for (uint32_t i = mb; i <= me; i++) mask |= (0x80000000U >> i);
		} else {
			for (uint32_t i = 0; i <= me; i++) mask |= (0x80000000U >> i);
			for (uint32_t i = mb; i <= 31; i++) mask |= (0x80000000U >> i);
		}
		/* RTMP0 = rotated & mask, RTMP2 = rA & ~mask, OR */
		emit_and_imm32(jit, RTMP0, RTMP0, mask, RTMP1);
		a64_mov_reg(jit.emit, RTMP2, hA);
		emit_and_imm32(jit, RTMP2, RTMP2, ~mask, RTMP1);
		emit32(jit, 0x2A000000 | (RTMP2 << 16) | (RTMP0 << 5) | RTMP0); /* OR */
		int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0);
		if (op & 1) lazy_update_cr0(jit, hAw);
		return true;
	}

	case 33: /* lwzu rD,d(rA) — load word and update rA */
	{	rd = PPC_RD(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
		int hA = ra_load(jit, ra);
		emit_add_imm32(jit, RTMP0, hA, (int32_t)simm);
		const bool defer_ra = jit_defer_pinned_update(ra);
		if (!defer_ra) { int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); /* update rA */ }
		if (jit_load_direct_dest_enabled() && !lazy_cr0_valid && !(defer_ra && rd == ra)) {
			int hD = ra_reserve_store(jit, rd);
			if (s_rev_cancel_load_active)
				emit_guest_ldr_w(jit, hD, RTMP0);
			else
				emit_guest_ldr_w_rev(jit, hD, RTMP0);
			ra_commit_store(jit, rd, hD);
			if (defer_ra) { int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); }
		} else {
			if (s_rev_cancel_load_active)
				emit_guest_ldr_w(jit, RTMP1, RTMP0);
			else
				emit_guest_ldr_w_rev(jit, RTMP1, RTMP0);
			if (defer_ra) { int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); }
			int hD = ra_store(jit, rd); a64_mov_reg(jit.emit, hD, RTMP1);
		}
		return true;
	}

	case 37: /* stwu rS,d(rA) — store word and update rA */
	{	rd = PPC_RS(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
		if (s_rev_cancel_store_active) {
			int hA = ra_load(jit, ra);
			emit_add_imm32(jit, RTMP0, hA, (int32_t)simm);
			const bool defer_ra = jit_defer_pinned_update(ra);
			if (!defer_ra) { int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); }
			int hS = ra_load(jit, rd);
#if !defined(PPC_JIT_STANDALONE_HARNESS)
			s_xl_cur_rev_gpr_plus1 = (uint8_t)(rd + 1u);
			s_xl_cur_rev_host = (uint8_t)hS;
#endif
			emit_guest_word_store(jit, hS, RTMP0);
#if !defined(PPC_JIT_STANDALONE_HARNESS)
			s_xl_cur_rev_gpr_plus1 = 0;
			s_xl_cur_rev_host = 0;
#endif
			if (defer_ra) { int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); }
			emit_arena_stlog(jit, 4, hS, 1);
			return true;
		}
		int hS = ra_load(jit, rd);
		emit32(jit, 0x5AC00800 | (hS << 5) | RTMP1); /* REV W1, W(hS) */
		int hA = ra_load(jit, ra);
		emit_add_imm32(jit, RTMP0, hA, (int32_t)simm);
		const bool defer_ra = jit_defer_pinned_update(ra);
		if (!defer_ra) { int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); /* update rA */ }
		emit_guest_word_store(jit, RTMP1, RTMP0);
		if (defer_ra) { int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); }
		emit_arena_stlog(jit, 4, RTMP1, 1);  /* L3: word store (stwu), un-REV RTMP1 */
		return true;
	}


	case 8: /* subfic rD,rA,SIMM (rD = SIMM - rA, set CA) */
	{	rd = PPC_RD(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
		int hA = ra_load(jit, ra);
		int hD = ra_store(jit, rd);
		/* ARM64 SUBS: Wd = SIMM - rA, sets C = !borrow = (SIMM >= rA unsigned) = PPC CA */
		if (simm == 0) {
			emit32(jit, 0x6B0003E0 | (hA << 16) | hD); /* NEGS W(hD), W(hA) = SUBS W(hD), WZR, W(hA) */
		} else {
			emit_load_imm32(jit, RTMP0, (int32_t)simm);
			emit32(jit, 0x6B000000 | (hA << 16) | (RTMP0 << 5) | hD); /* SUBS W(hD), SIMM, W(hA) */
		}
		emit_finish_xer_ca_from_carry(jit, false);
		return true;
	}


	case 10: /* cmpli (cmplwi) crD,rA,UIMM */
	{
		uint32_t crd = (op >> 23) & 0x7;
		if ((s_dead_cr_mask & (1u << crd)) != 0) return true;
		ra = PPC_RA(op); uimm = PPC_UIMM(op);
		int hA_cmpli = ra_load(jit, ra);
		lazy_flush_cr0(jit); /* before the compare: materializing CR0 clobbers NZCV */
		emit_cmpl_imm32(jit, hA_cmpli, uimm);
		emit_cr_field_from_nzcv(jit, crd, 0x3 /* CC: unsigned less */, 0x8 /* HI: unsigned greater */);
		return true;
	}

	case 11: /* cmpi (cmpwi) crD,rA,SIMM */
	{
		uint32_t crd = (op >> 23) & 0x7;
		if ((s_dead_cr_mask & (1u << crd)) != 0) return true;
		ra = PPC_RA(op); simm = PPC_SIMM(op);
		int hA_cmpi = ra_load(jit, ra);
		lazy_flush_cr0(jit); /* before the compare: materializing CR0 clobbers NZCV */
		emit_cmp_imm32(jit, hA_cmpi, (int32_t)simm);
		emit_cr_field_from_nzcv(jit, crd, 0xB /* LT: N!=V */, 0xC /* GT */);
		return true;
	}

	/* bc (Branch Conditional) — intra-block forward-branch optimization
	 *
	 * INVARIANT: find_forward_code_for_pc() is called ONLY with forward targets
	 * (target_pc > pc). Backward branches MUST use emit_epilogue_with_pc() instead.
	 *
	 * Rationale: the spcflags poll (emit_entry_spcflags_poll) sits at chain_entry_start,
	 * BEFORE insn_code_offset[0]. insn_code_offset[] tracks only the block body — i.e.,
	 * addresses AFTER the poll. A direct native branch to insn_code_offset[i] bypasses
	 * the poll entirely. For forward branches this is safe (they only run once per block
	 * entry). For backward branches it creates a closed ARM64 loop that never returns to
	 * the C dispatcher, starving interrupt delivery (VBL, spcflags) indefinitely.
	 */
	case 16: /* bc/bdnz/bdz/beq/bne family */
	{
		uint32_t bo = (op >> 21) & 0x1F;
		uint32_t bi = (op >> 16) & 0x1F;
		int16_t bd = ((op & 0xFFFC) ^ 0x8000) - 0x8000;
		bool aa = (op >> 1) & 1;
		bool lk = op & 1;
		uint32_t target_pc = aa ? (uint32_t)(int32_t)bd : (pc + bd);

		/* PPC ISA BO field (5 bits, MSB-first):
		   BO[0] (0x10): 1=don't test condition
		   BO[1] (0x08): condition sense (branch if CR[BI]=BO[1])
		   BO[2] (0x04): 1=don't decrement/test CTR
		   BO[3] (0x02): CTR sense (0=CTR≠0, 1=CTR==0)
		   BO[4] (0x01): prediction hint */
		bool no_ctr_test = (bo & 0x04); /* BO[2]=1: skip CTR decrement+test */
		bool ctr_eq_zero = (bo & 0x02); /* BO[3]=1: branch if CTR==0 (bdz) */
		bool no_cond_test = (bo & 0x10); /* BO[0]=1: skip condition test */
		bool cond_bit_val = (bo & 0x08); /* BO[1]=1: branch if CR[BI]=1 */
        if (!no_ctr_test && !no_cond_test && lk) return false;
        PassiveNativeBranchScope passive_branch(jit, pc,op);

		/* bcl supported: lk=1 saves pc+4 to LR before branching */

		if (!no_ctr_test && no_cond_test) {
			/* bdnz or bdz (CTR-only, no condition test) */
			emit_save_lr_if_link(jit, pc, lk);
			a64_ldr_w_imm(jit.emit, RTMP0, RSTATE, PPCR_CTR);
			emit32(jit, 0x51000400 | (RTMP0 << 5) | RTMP0); /* SUB Wd, Wn, #1 */
			a64_str_w_imm(jit.emit, RTMP0, RSTATE, PPCR_CTR);

			if (!ctr_eq_zero) {
				/* bdnz: branch if CTR != 0 */
				/* Forward-only: backward intra-block branches must return to the dispatcher
				 * so the spcflags poll at block entry runs each iteration (VBL hang fix). */
				uint32_t *target_code = (target_pc > pc && !(lk && jit_ras_census_enabled())) ? find_forward_code_for_pc(jit, target_pc) : NULL;
				if (target_code) {
					int32_t offset = (int32_t)((uint8_t *)target_code - (uint8_t *)jit.emit.code_ptr);
					if (offset >= -(1 << 20) && offset < (1 << 20)) { /* 19-bit signed ±1MB */
                    uint32_t *const passive_forward_start=jit.emit.code_ptr;
                    emit_passive_native_forward(jit, target_pc,true);
                    offset=(int32_t)((uint8_t*)target_code-(uint8_t*)jit.emit.code_ptr);
                    if (offset >= -(1 << 20) && offset < (1 << 20)) {
						emit32(jit, 0x35000000 | (((offset >> 2) & 0x7FFFF) << 5) | RTMP0); /* CBNZ */
						return true;
                    }
                    // Insertion can move this transfer outside signed range.
                    // Rewind its tentative receipt before the ordinary exit.
                    jit.emit.code_ptr=passive_forward_start;
					}
				}
				/* Not taken: CBZ skips to after epilogue */
				uint32_t *skip_loc = jit.emit.code_ptr;
				const uint8_t r24_skip_saved = gs_r24_save();
				emit32(jit, 0); /* placeholder CBZ */
				lazy_flush_cr0(jit);
				if (lk && !jit_pc_in_arena_emulator(pc) && jit_ras_census_enabled())
					emit_ras_census_push(jit, pc + 4u, true, target_pc == pc + 4u);
				emit_epilogue_with_pc(jit, target_pc); /* taken path */
				/* Patch skip: CBZ RTMP0, <here> */
				int32_t skip_off = (int32_t)((uint8_t *)jit.emit.code_ptr - (uint8_t *)skip_loc);
				*skip_loc = 0x34000000 | (((skip_off >> 2) & 0x7FFFF) << 5) | RTMP0;
				gs_r24_restore(jit, r24_skip_saved);
				return true;
			} else {
				/* bdz: branch if CTR == 0 */
				/* Forward-only: same spcflags poll reason as bdnz above. */
				uint32_t *target_code = (target_pc > pc && !(lk && jit_ras_census_enabled())) ? find_forward_code_for_pc(jit, target_pc) : NULL;
				if (target_code) {
					int32_t offset = (int32_t)((uint8_t *)target_code - (uint8_t *)jit.emit.code_ptr);
					if (offset >= -(1 << 20) && offset < (1 << 20)) { /* 19-bit signed ±1MB */
                    uint32_t *const passive_forward_start=jit.emit.code_ptr;
                    emit_passive_native_forward(jit, target_pc,false);
                    offset=(int32_t)((uint8_t*)target_code-(uint8_t*)jit.emit.code_ptr);
                    if (offset >= -(1 << 20) && offset < (1 << 20)) {
						emit32(jit, 0x34000000 | (((offset >> 2) & 0x7FFFF) << 5) | RTMP0); /* CBZ */
						return true;
                    }
                    // Insertion can move this transfer outside signed range.
                    // Rewind its tentative receipt before the ordinary exit.
                    jit.emit.code_ptr=passive_forward_start;
					}
				}
				/* Not taken: CBNZ skips to after epilogue */
				uint32_t *skip_loc = jit.emit.code_ptr;
				const uint8_t r24_skip_saved = gs_r24_save();
				emit32(jit, 0); /* placeholder CBNZ */
				lazy_flush_cr0(jit);
				if (lk && !jit_pc_in_arena_emulator(pc) && jit_ras_census_enabled())
					emit_ras_census_push(jit, pc + 4u, true, target_pc == pc + 4u);
				emit_epilogue_with_pc(jit, target_pc); /* taken path */
				int32_t skip_off = (int32_t)((uint8_t *)jit.emit.code_ptr - (uint8_t *)skip_loc);
				*skip_loc = 0x35000000 | (((skip_off >> 2) & 0x7FFFF) << 5) | RTMP0;
				gs_r24_restore(jit, r24_skip_saved);
				return true;
			}
		}

		if (no_ctr_test && !no_cond_test) {
			/* Pure conditional branch: test CR[BI] only, no CTR */
			uint32_t bit_pos = 31 - bi;
			bool branch_if_set = cond_bit_val;
			/* NS_JIT_CR_TRACE: runtime store of the CR this branch tests (gated r24). */
			jit_crtrace_init_once();
			const bool crtrace_here = (s_crtrace_pc && pc == s_crtrace_pc);
			const bool ebb_continue =
			    s_ebb_cur_bc_eligible &&
			    !lk &&
			    !crtrace_here &&
			    !passive_native_emission.active &&
			    !s_arena_bcctr_continued &&
			    (all_paths_exit != NULL) &&
			    (s_ebb_cold_count < EBB_SIDE_EXIT_MAX) &&
			    jit_ebb_has_cold_headroom(jit);
			if (ebb_continue) {
				emit_vfp_spec_flush_nan(jit);
				lazy_flush_cr0(jit); /* calls emit_flush_live_ca(jit), preserving NZCV when !lazy_cr0_valid */
				uint32_t *const pre_bc_ptr = jit.emit.code_ptr;
				const int fused_cond = jit_live_nzcv_branch_cond(jit, bi);
				const bool was_3way = (fused_cond >= 0 && s_ebb_prev_was_fused_bc &&
				                       pre_bc_ptr == s_ebb_prev_fused_bc_ptr);
				EbbColdExit &ce = s_ebb_cold[s_ebb_cold_count++];
				ce.target_pc = target_pc;
				ce.icount_pos = jit_icount_pos;
				ce.r24_state = gs_r24_save();
				ce.arena_pin_active = s_arena_pin_active;
				ce.vscr_sat_qc_armed = s_vscr_sat_qc_armed;
				ce.dirty_snap.capture(s_arena_pin_active);
				s_ebb_cold_est_bytes += ebb_cold_entry_bytes(ce.dirty_snap.n_stores, ce.vscr_sat_qc_armed);
				if (fused_cond >= 0) {
					const uint32_t taken_cond = branch_if_set ? (uint32_t)fused_cond : ((uint32_t)fused_cond ^ 1u);
					ce.br_loc = jit.emit.code_ptr;
					ce.br_base_op = 0x54000000u | taken_cond; /* B.<taken_cond> ebb_side_exit_i */
					emit32(jit, 0);
					s_live_nzcv_code_ptr = jit.emit.code_ptr;
					s_ebb_prev_was_fused_bc = true;
					s_ebb_prev_fused_bc_ptr = jit.emit.code_ptr;
					++s_ebb_fused_exits;
					if (was_3way)
						++s_ebb_3way_fused;
				} else {
					a64_ldr_w_imm(jit.emit, RTMP0, RSTATE, PPCR_CR);
					/* TST W0, #(1 << bit_pos) = ANDS WZR, W0, #(1 << bit_pos) */
					const uint32_t immr = (32u - bit_pos) & 31u;
					emit32(jit, 0x7200001Fu | (immr << 16) | (RTMP0 << 5));
					const uint32_t taken_cond = branch_if_set ? 1u /* NE */ : 0u /* EQ */;
					ce.br_loc = jit.emit.code_ptr;
					ce.br_base_op = 0x54000000u | taken_cond; /* B.<NE/EQ> ebb_side_exit_i */
					emit32(jit, 0);
					s_ebb_prev_was_fused_bc = false;
					s_ebb_prev_fused_bc_ptr = NULL;
					++s_ebb_cr_exits;
				}
				*all_paths_exit = false;
				return true;
			}
			/* Compare/rc1 + bc NZCV fusion: if the immediately preceding instruction
			 * produced live NZCV for this CR field (zero intervening ARM64 insns) and
			 * this BI bit maps directly to an ARM64 condition code, branch with a single
			 * B.cond without reloading PPCR_CR or breaking store-to-load forwarding. */
			const int fused_cond = (!crtrace_here && !passive_native_emission.active)
			    ? jit_live_nzcv_branch_cond(jit, bi) : -1;
			const bool was_3way_tail = (fused_cond >= 0 && s_ebb_prev_was_fused_bc &&
			                            jit.emit.code_ptr == s_ebb_prev_fused_bc_ptr);
			s_ebb_prev_was_fused_bc = false;
			s_ebb_prev_fused_bc_ptr = NULL;
			emit_save_lr_if_link(jit, pc, lk);
			lazy_flush_cr0(jit);
			if (fused_cond >= 0) {
				if (was_3way_tail)
					++s_ebb_3way_fused;
				const uint32_t taken_cond = branch_if_set ? (uint32_t)fused_cond : ((uint32_t)fused_cond ^ 1u);
				const uint32_t skip_cond = taken_cond ^ 1u;
				uint32_t *target_code = (target_pc > pc && !(lk && jit_ras_census_enabled())) ? find_forward_code_for_pc(jit, target_pc) : NULL;
				if (target_code) {
					int32_t offset = (int32_t)((uint8_t *)target_code - (uint8_t *)jit.emit.code_ptr);
					if (offset >= -(1 << 20) && offset < (1 << 20)) {
						emit32(jit, 0x54000000u | (((offset >> 2) & 0x7FFFF) << 5) | taken_cond); /* B.<taken_cond> */
						return true;
					}
				}
				uint32_t *skip_loc = jit.emit.code_ptr;
				const uint8_t r24_skip_saved = gs_r24_save();
				emit32(jit, 0); /* placeholder B.<skip_cond> */
				if (lk && !jit_pc_in_arena_emulator(pc) && jit_ras_census_enabled())
					emit_ras_census_push(jit, pc + 4u, true, target_pc == pc + 4u);
				emit_epilogue_with_pc(jit, target_pc); /* taken path */
				int32_t skip_off = (int32_t)((uint8_t *)jit.emit.code_ptr - (uint8_t *)skip_loc);
				*skip_loc = 0x54000000u | (((skip_off >> 2) & 0x7FFFF) << 5) | skip_cond;
				gs_r24_restore(jit, r24_skip_saved);
				emit_epilogue_with_pc(jit, pc + 4, 0); /* not-taken path */
				if (all_paths_exit)
					*all_paths_exit = true;
				return true;
			}
			a64_ldr_w_imm(jit.emit, RTMP0, RSTATE, PPCR_CR);
			if (crtrace_here) {
				a64_ldr_w_imm(jit.emit, RTMP1, RSTATE, PPCR_GPR(24));   /* RTMP1 = r24 */
				emit_load_imm32(jit, RTMP2, s_crtrace_r24);
				emit32(jit, 0x6B00001F | (RTMP2 << 16) | (RTMP1 << 5)); /* CMP RTMP1, RTMP2 */
				uint32_t *bne_loc = jit.emit.code_ptr; emit32(jit, 0);  /* placeholder B.NE skip */
				emit_load_imm64(jit, RTMP1, (uint64_t)(uintptr_t)&g_crtrace_cr);
				emit32(jit, 0xB9000000 | (RTMP1 << 5) | RTMP0);     /* STR RTMP0(CR), [RTMP1] */
				emit_load_imm64(jit, RTMP1, (uint64_t)(uintptr_t)&g_crtrace_n);
				emit32(jit, 0xB9400000 | (RTMP1 << 5) | RTMP2);     /* LDR RTMP2, [RTMP1] */
				emit32(jit, 0x11000400 | (RTMP2 << 5) | RTMP2);     /* ADD RTMP2, #1 */
				emit32(jit, 0xB9000000 | (RTMP1 << 5) | RTMP2);     /* STR RTMP2, [RTMP1] */
				int32_t off = (int32_t)((uint8_t *)jit.emit.code_ptr - (uint8_t *)bne_loc);
				*bne_loc = 0x54000001 | (((off >> 2) & 0x7FFFF) << 5); /* B.NE skip */
				/* RTMP0 still holds CR; RTMP1/RTMP2 are free below. */
			}
			/* Forward-only: backward intra-block branches bypass the spcflags poll
			 * (poll is before insn_code_offset[0], not in find_forward_code_for_pc range).
			 * A backward branch must return to the dispatcher so the poll runs. */
			uint32_t *target_code = (target_pc > pc && !(lk && jit_ras_census_enabled())) ? find_forward_code_for_pc(jit, target_pc) : NULL;
			if (target_code) {
				int32_t offset = (int32_t)((uint8_t *)target_code - (uint8_t *)jit.emit.code_ptr);
				if (offset >= -(1 << 20) && offset < (1 << 20)) { /* 19-bit signed ±1MB */
                    emit32(jit, 0x53000000u | (bit_pos << 16) | (bit_pos << 10) | (RTMP0 << 5) | RTMP0); /* UBFX W0,W0,#bit_pos,#1 */
                    uint32_t *const passive_forward_start=jit.emit.code_ptr;
                    emit_passive_native_forward(jit, target_pc,branch_if_set);
                    offset=(int32_t)((uint8_t*)target_code-(uint8_t*)jit.emit.code_ptr);
                    if (offset >= -(1 << 20) && offset < (1 << 20)) {
					if (branch_if_set)
						emit32(jit, 0x35000000 | (((offset >> 2) & 0x7FFFF) << 5) | RTMP0); /* CBNZ */
					else
						emit32(jit, 0x34000000 | (((offset >> 2) & 0x7FFFF) << 5) | RTMP0); /* CBZ */
					return true;
                    }
                    // Insertion can move this transfer outside signed range.
                    // Rewind its tentative receipt before the ordinary exit.
                    jit.emit.code_ptr=passive_forward_start;
                    a64_ldr_w_imm(jit.emit, RTMP0, RSTATE, PPCR_CR);
				}
			}
			/* TBZ/TBNZ directly tests bit_pos of RTMP0 (CR), eliminating MOVZ+LSRV+AND.
			 * The skipped taken epilogue is ~20-80 instructions, well inside TBZ ±32 KiB. */
			uint32_t *skip_loc = jit.emit.code_ptr;
			const uint8_t r24_skip_saved = gs_r24_save();
			emit32(jit, 0); /* placeholder TBZ/TBNZ */
			lazy_flush_cr0(jit);
			if (lk && !jit_pc_in_arena_emulator(pc) && jit_ras_census_enabled())
				emit_ras_census_push(jit, pc + 4u, true, target_pc == pc + 4u);
			emit_epilogue_with_pc(jit, target_pc); /* taken path */
			int32_t skip_off = (int32_t)((uint8_t *)jit.emit.code_ptr - (uint8_t *)skip_loc);
			*skip_loc = (branch_if_set ? 0x36000000u : 0x37000000u) |
			            ((bit_pos & 0x1Fu) << 19) | (((skip_off >> 2) & 0x3FFFu) << 5) | RTMP0;
			gs_r24_restore(jit, r24_skip_saved);
			lazy_flush_cr0(jit);
			emit_epilogue_with_pc(jit, pc + 4,0); /* not-taken path */
			if (all_paths_exit)
				*all_paths_exit = true;
			return true;
		}

		if (no_ctr_test && no_cond_test) {
			/* Unconditional: BO=1x1xx → always branch */
			emit_save_lr_if_link(jit, pc, lk);
			lazy_flush_cr0(jit);
			if (lk && !jit_pc_in_arena_emulator(pc) && jit_ras_census_enabled())
				emit_ras_census_push(jit, pc + 4u, true, target_pc == pc + 4u);
			emit_epilogue_with_pc(jit, target_pc);
			if (all_paths_exit)
				*all_paths_exit = true;
			return true;
		}

		if (!no_ctr_test && !no_cond_test) {
			/* Decrement CTR AND test condition — branch only if BOTH pass */
			/* bcl not yet implemented for this BO combo — fall to interpreter */
			if (lk) return false;

			/* Decrement CTR */
			a64_ldr_w_imm(jit.emit, RTMP0, RSTATE, PPCR_CTR);
			emit32(jit, 0x51000400 | (RTMP0 << 5) | RTMP0); /* SUB Wd, Wn, #1 */
			a64_str_w_imm(jit.emit, RTMP0, RSTATE, PPCR_CTR);

			/* Compute ctr_ok: 1 if CTR passes test, 0 otherwise */
			emit32(jit, 0x7100001F | (RTMP0 << 5)); /* CMP Wn, #0 */
			if (ctr_eq_zero)
				emit32(jit, 0x1A9F17E0 | RTMP0); /* CSET RTMP0, EQ */
			else
				emit32(jit, 0x1A9F07E0 | RTMP0); /* CSET RTMP0, NE */

			/* Compute cond_ok: extract CR[BI], match against BO[1] */
			uint32_t bit_pos = 31 - bi;
			lazy_flush_cr0(jit);
			a64_ldr_w_imm(jit.emit, RTMP1, RSTATE, PPCR_CR);
			emit32(jit, 0x53000000u | (bit_pos << 16) | (bit_pos << 10) | (RTMP1 << 5) | RTMP1); /* UBFX W1,W1,#bit_pos,#1 */
			if (!cond_bit_val)
				emit32(jit, 0x52000000u | (RTMP1 << 5) | RTMP1); /* EOR W1, W1, #1 */

			/* Branch if ctr_ok AND cond_ok */
			emit32(jit, 0x0A000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); /* AND */
			uint32_t *skip_loc = jit.emit.code_ptr;
			const uint8_t r24_skip_saved = gs_r24_save();
			emit32(jit, 0); /* placeholder CBZ */
			lazy_flush_cr0(jit);
			emit_epilogue_with_pc(jit, target_pc); /* taken */
			int32_t skip_off = (int32_t)((uint8_t *)jit.emit.code_ptr - (uint8_t *)skip_loc);
			*skip_loc = 0x34000000 | (((skip_off >> 2) & 0x7FFFF) << 5) | RTMP0;
			gs_r24_restore(jit, r24_skip_saved);
			lazy_flush_cr0(jit);
			emit_epilogue_with_pc(jit, pc + 4,0); /* not taken */
			if (all_paths_exit)
				*all_paths_exit = true;
			return true;
		}

		return false; /* unhandled BO pattern */
	}

	case 19: /* CR ops, bclr, bcctr, isync */
	{
		uint32_t xo = (op >> 1) & 0x3FF;
		switch (xo) {
		case 16: /* bclr — branch conditional to LR */
		{
            PassiveNativeBranchScope passive_branch(jit, pc,op);
			const bool gap_observe = ns_jit_gap_target_armed() != 0;
			/* Mixed Mode guard: if LR bit 0 is set (68k code pointer),
			 * bail to interpreter which handles the mode transition.
			 * TBZ tests RTMP2 directly — no AND needed. */
			/* #374 S1: compile-time arm for this exact terminator PC. When
			 * armed, no inline lookup is emitted below (ilk), so every
			 * execution funnels through the observed epilogue rather than
			 * branching straight to a chain entry. */
			const bool jip_observe = ns_jit_indirect_site_armed(pc) != 0;
			/* #2927 C4 stage 1 (emit_indirect_not_taken_exit): a conditional form (BO tests
			 * the condition and/or decrements CTR) with no observer armed on this branch.
			 * BO=1x1xx (branch always) keeps its own paths below.  Lazy CR0 is flushed here,
			 * before LR is loaded into RTMP2, because materialising it clobbers RTMP0-2 and
			 * the CTR compare below clobbers NZCV; at this point it dominates both arms. */
			const uint32_t bo_ft = (op >> 21) & 0x1F;
			const bool indirect_ft = jit_indirect_ft_site_ok(pc) &&
			    !((bo_ft & 0x10) && (bo_ft & 0x04)) &&
			    !gap_observe && !jip_observe && !passive_native_emission.active;
			/* #2927 C4 stage 2 (emit_indirect_lookup): the taken arm probes for a ROM target;
			 * stage 3b (emit_indirect_lookup_arena): from an arena source, for an arena target.
			 * Same observer exclusions as stage 1; lazy CR0 is flushed here for the same reason
			 * (the probe's compare clobbers NZCV). */
			const int ilk_kind = jit_indirect_lookup_bclr_kind(pc,
			    gap_observe || jip_observe || passive_native_emission.active);
			const bool ilk = ilk_kind != JIT_ILK_NONE;
			const bool host_ras_blr = !(op & 1u) && jit_host_ras_blr_ok(pc,
			    gap_observe || jip_observe || passive_native_emission.active);
			const bool ool_mm = jit_ool_poll_mm_enabled();
			if (ool_mm || host_ras_blr) emit_flush_live_ca(jit);
			if (indirect_ft || ilk || ool_mm || host_ras_blr) lazy_flush_cr0(jit);
			const uint32_t bo = (op >> 21) & 0x1F;
			const uint32_t bi = (op >> 16) & 0x1F;
			const bool lk = op & 1;
			const bool no_ctr_test = (bo & 0x04);   /* BO[2]=1: skip CTR decrement+test */
			const bool ctr_eq_zero = (bo & 0x02);   /* BO[3]=1: branch if CTR==0 */
			const bool no_cond_test = (bo & 0x10);  /* BO[0]=1: skip condition test */
			const bool cond_bit_val = (bo & 0x08);  /* BO[1]=1: branch if CR[BI]=1 */
			/* Fast path for condition-only bclr (no CTR test) with ilk or indirect_ft
			 * (covers hot arena threaded-dispatch `bgelr cr2` and ROM/RAM conditional returns):
			 * skip materializing RTMP0 = 0/1 via MOVZ+UBFX+EOR+MOV+CBZ and test CR[BI]
			 * directly with B.cond (live NZCV) or LDR CR + TBZ/TBNZ to not_taken.
			 * Capture live NZCV here (right after lazy_flush_cr0): LR load, odd-LR TBZ/TBNZ,
			 * AND ~3, and optional LK store all preserve NZCV on the even-LR path. */
			const bool bclr_direct_tbz = no_ctr_test && !no_cond_test && (ilk || indirect_ft);
			const int bclr_fused_cond = (jit_arena_live_nzcv_enabled() && bclr_direct_tbz)
			    ? jit_live_nzcv_branch_cond(jit, bi) : -1;
			const int lr_host = (s_lr_shadow_ppc >= 0 && jit_lr_forward_enabled())
				? ra_ppc_to_host[s_lr_shadow_ppc] : -1;
			if (lr_host >= 0)
				a64_mov_reg(jit.emit, RTMP2, lr_host);
			else
				a64_ldr_w_imm(jit.emit, RTMP2, RSTATE, PPCR_LR);
			uint32_t *mm_tbz = jit.emit.code_ptr;
			uint32_t *mm_tbnz = NULL;
			const uint8_t r24_mm_saved = gs_r24_save();
			if (ool_mm) {
				mm_tbnz = jit.emit.code_ptr;
				emit32(jit, 0); /* placeholder TBNZ W2, #0, cold_mm (not-taken fallthrough) */
			} else {
				emit32(jit, 0); /* placeholder TBZ W2, #0, skip */
				ra_flush_all(jit);
				emit_load_imm32(jit, RTMP0, (int32_t)pc);
				a64_str_w_imm(jit.emit, RTMP0, RSTATE, PPCR_PC);
				if (jip_observe) emit_indirect_observe(jit, pc, NS_JIP_F_MIXED_MODE);
				{
					/* #1951: PC=pc republishes this bclr unexecuted; the interpreter runs
					 * (and counts) it, so this exit charges only the words before it. */
					jit_icount_unexecuted_scope unexecuted;
					emit_bare_epilogue_tail(jit);
				}
				/* Patch TBZ to land here (imm14 at bits 18:5, bit_pos=0) */
				int32_t mm_off = (int32_t)((uint8_t *)jit.emit.code_ptr - (uint8_t *)mm_tbz);
				*mm_tbz = 0x36000000 | (((mm_off >> 2) & 0x3FFF) << 5) | RTMP2;
				gs_r24_restore(jit, r24_mm_saved);
			}
			auto emit_bclr_mm_cold = [&]() {
				if (!mm_tbnz) return;
				const int32_t mm_off = (int32_t)((uint8_t *)jit.emit.code_ptr - (uint8_t *)mm_tbnz);
				assert(mm_off >= -32768 && mm_off < 32768);
				*mm_tbnz = 0x37000000u | (((mm_off >> 2) & 0x3FFFu) << 5) | RTMP2; /* TBNZ W2, #0, cold_mm */
				gs_r24_set(jit, r24_mm_saved);
				ra_flush_all(jit);
				emit_load_imm32(jit, RTMP0, (int32_t)pc);
				a64_str_w_imm(jit.emit, RTMP0, RSTATE, PPCR_PC);
				if (jip_observe) emit_indirect_observe(jit, pc, NS_JIP_F_MIXED_MODE);
				{
					jit_icount_unexecuted_scope unexecuted;
					emit_bare_epilogue_tail(jit);
				}
			};

			/* PowerPC bclr clears both low target bits.  Test raw LR bit 0
			 * above first because SheepShaver uses it to request the 68k
			 * Mixed Mode transition; after that decision, keeping LR bit 1
			 * would publish a misaligned PPC PC unlike the interpreter and
			 * dyngen paths. */
			emit_and_imm32(jit, RTMP2, RTMP2, ~3u, RTMP1);

			/* No compile-time return predictor here (#2927 C4 stage 4).  One was
			 * pushed at `bl`, but b/bl end the block and every compile resets the
			 * compile state, so no later bclr compile could see a prediction: it
			 * never emitted outside a harness injection.  Returns reach a ROM
			 * target through the indirect lookup below (ilk). */

			/* RTMP2 already holds LR from the guard above */
			/* Defer LK only for the armed witness: it needs raw pre-link LR.
			 * Unarmed code retains the original emitted order. */
			if (lk && !gap_observe) { emit_load_imm32(jit, RTMP1, (int32_t)(pc + 4)); a64_str_w_imm(jit.emit, RTMP1, RSTATE, PPCR_LR); }

			if (!bclr_direct_tbz) {
				/* RTMP0 = branch decision (1=taken, 0=fall through). */
				a64_movz(jit.emit, RTMP0, 1, 0);

				if (!no_ctr_test) {
					a64_ldr_w_imm(jit.emit, RTMP0, RSTATE, PPCR_CTR);
					emit32(jit, 0x51000400 | (RTMP0 << 5) | RTMP0); /* SUB Wd, Wn, #1 */
					a64_str_w_imm(jit.emit, RTMP0, RSTATE, PPCR_CTR);
					emit32(jit, 0x7100001F | (RTMP0 << 5)); /* CMP Wn, #0 */
					if (ctr_eq_zero)
						emit32(jit, 0x1A9F17E0 | RTMP0); /* CSET RTMP0, EQ */
					else
						emit32(jit, 0x1A9F07E0 | RTMP0); /* CSET RTMP0, NE */
				}

				if (!no_cond_test) {
					uint32_t bit_pos = 31 - bi;
					lazy_flush_cr0(jit);
					a64_ldr_w_imm(jit.emit, RTMP1, RSTATE, PPCR_CR);
					emit32(jit, 0x53000000u | (bit_pos << 16) | (bit_pos << 10) | (RTMP1 << 5) | RTMP1); /* UBFX W1,W1,#bit_pos,#1 */
					if (!cond_bit_val)
						emit32(jit, 0x52000000u | (RTMP1 << 5) | RTMP1); /* EOR W1, W1, #1 */
					if (!no_ctr_test)
						emit32(jit, 0x0A000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); /* AND ctr_ok & cond_ok */
					else
						a64_mov_reg(jit.emit, RTMP0, RTMP1);
				}
			}

			/* The hardcoded v02.27 "BTB fast path" that used to sit here (bclr 0x68067f80 and
			 * 0x68063e38 chained straight to two fixed handlers, pref btb_fastpath,
			 * NS_JIT_BTB_FASTPATH) was deleted by #2927 C4 stage 3b.  It chained past the
			 * observer mask and the flags test, ahead of the probe below; the arena probe
			 * reaches the targets it knew (and every other) through g_direct_arena[].  Its
			 * hits were counted on the v02.27 lanes before deletion (the stage 3b PR). */

			if (ilk) {
				/* #2927 C4 stage 2 / 3b.  RTMP0 = decision (or CR if bclr_direct_tbz),
				 * RTMP2 = LR & ~3; LR (LK) and CTR are final.  Taken: probe (a hit leaves
				 * here); a miss falls through to today's exit with PC = LR.  Not taken:
				 * stage 1's exit when it is on, else today's unchained exit at pc+4. */
				const bool always = no_cond_test && no_ctr_test;
				uint32_t *not_taken = NULL;
				uint8_t r24_ilk_nt_saved = GS_R24_NONE;
				if (!always) {
					if (bclr_direct_tbz && bclr_fused_cond < 0) {
						lazy_flush_cr0(jit);
						a64_ldr_w_imm(jit.emit, RTMP0, RSTATE, PPCR_CR);
					}
					not_taken = jit.emit.code_ptr;
					r24_ilk_nt_saved = gs_r24_save();
					emit32(jit, 0); /* placeholder B.cond, TBZ/TBNZ, or CBZ RTMP0, not_taken */
				}
				/* REQUIRED before the probe: a hit enters the target at chain_code, past its
				 * prologue. In legacy mode an arena target reloads r24 from RSTATE, so
				 * ra_flush_all() stores it here. In pinned arena mode (#3493 Step 2), W21..W24
				 * stay live across the arena->arena probe hit and are flushed only on miss. */
				if (s_arena_pin_active && ilk_kind == JIT_ILK_ARENA) {
					ra_flush_nonpinned(jit);
					ra_fp_flush_all(jit);
				} else {
					ra_flush_all(jit);
				}
				if (!lk && !jit_pc_in_arena_emulator(pc) && jit_ras_census_enabled())
					emit_ras_census_bclr_probe(jit);
				if (host_ras_blr && ilk_kind != JIT_ILK_ARENA)
					emit_host_ras_blr_probe(jit, pc, jit_icount_pos);
				emit_indirect_lookup_bclr(jit, pc, ilk_kind, jit_icount_pos);
				if (s_arena_pin_active && ilk_kind == JIT_ILK_ARENA &&
				    __builtin_expect(s_arena_pin_mutant != ARENA_PIN_MUT_DROP_MISS_STORE, 1))
					emit_arena_pin_flush(jit, true);
				a64_str_w_imm(jit.emit, RTMP2, RSTATE, PPCR_PC);
				emit_icount_exit(jit);   /* #1951: the bclr executed */
				a64_ldp_post(jit.emit, 27, 28, A64_SP, 16);
				a64_ldp_post(jit.emit, 25, 26, A64_SP, 16);
				a64_ldp_post(jit.emit, 23, 24, A64_SP, 16);
				a64_ldp_post(jit.emit, 21, 22, A64_SP, 16);
				a64_ldp_post(jit.emit, 19, RSTATE, A64_SP, 16);
				gs_r24_set(jit, GS_R24_FIXED_REGS);
				a64_ldp_post(jit.emit, A64_FP, A64_LR, A64_SP, 16);
				a64_ret(jit.emit);
				if (not_taken) {
					const int32_t nt_off = (int32_t)((uint8_t *)jit.emit.code_ptr - (uint8_t *)not_taken);
					if (bclr_fused_cond >= 0) {
						const uint32_t taken_cond = cond_bit_val ? (uint32_t)bclr_fused_cond
						                                         : ((uint32_t)bclr_fused_cond ^ 1u);
						const uint32_t nt_cond = taken_cond ^ 1u;
						*not_taken = 0x54000000u | (((nt_off >> 2) & 0x7FFFFu) << 5) | nt_cond;
						s_arena_live_nzcv_bclr_fused++;
					} else if (bclr_direct_tbz) {
						const uint32_t bit_pos = 31u - bi;
						*not_taken = (cond_bit_val ? 0x36000000u : 0x37000000u) |
						             ((bit_pos & 0x1Fu) << 19) |
						             (((nt_off >> 2) & 0x3FFFu) << 5) | RTMP0;
					} else {
						*not_taken = 0x34000000u | (((nt_off >> 2) & 0x7FFFF) << 5) | RTMP0; /* CBZ */
					}
					gs_r24_restore(jit, r24_ilk_nt_saved);
					if (indirect_ft) {
						emit_indirect_not_taken_exit(jit, pc + 4);
						s_indirect_ft_sites_bclr++;
					} else {
						emit_unchained_epilogue_with_pc(jit, pc + 4);
					}
				}
				emit_bclr_mm_cold();
				if (all_paths_exit)
					*all_paths_exit = true;
				return true;
			}
			if (indirect_ft) {
				/* RTMP0 = decision (or CR if bclr_direct_tbz && !fused), RTMP2 = LR & ~3. */
				if (bclr_direct_tbz && bclr_fused_cond < 0) {
					lazy_flush_cr0(jit);
					a64_ldr_w_imm(jit.emit, RTMP0, RSTATE, PPCR_CR);
				}
				uint32_t *not_taken = jit.emit.code_ptr;
				const uint8_t r24_ft_nt_saved = gs_r24_save();
				emit32(jit, 0); /* placeholder B.cond, TBZ/TBNZ, or CBZ RTMP0, not_taken */
				ra_flush_all(jit);
				if (!lk && !jit_pc_in_arena_emulator(pc) && jit_ras_census_enabled())
					emit_ras_census_bclr_probe(jit);
				if (host_ras_blr)
					emit_host_ras_blr_probe(jit, pc, jit_icount_pos);
				a64_str_w_imm(jit.emit, RTMP2, RSTATE, PPCR_PC);
				emit_icount_exit(jit);   /* #1951: the bclr executed */
				a64_ldp_post(jit.emit, 27, 28, A64_SP, 16);
				a64_ldp_post(jit.emit, 25, 26, A64_SP, 16);
				a64_ldp_post(jit.emit, 23, 24, A64_SP, 16);
				a64_ldp_post(jit.emit, 21, 22, A64_SP, 16);
				a64_ldp_post(jit.emit, 19, RSTATE, A64_SP, 16);
				gs_r24_set(jit, GS_R24_FIXED_REGS);
				a64_ldp_post(jit.emit, A64_FP, A64_LR, A64_SP, 16);
				a64_ret(jit.emit);
				const int32_t nt_off = (int32_t)((uint8_t *)jit.emit.code_ptr - (uint8_t *)not_taken);
				if (bclr_fused_cond >= 0) {
					const uint32_t taken_cond = cond_bit_val ? (uint32_t)bclr_fused_cond
					                                         : ((uint32_t)bclr_fused_cond ^ 1u);
					const uint32_t nt_cond = taken_cond ^ 1u;
					*not_taken = 0x54000000u | (((nt_off >> 2) & 0x7FFFFu) << 5) | nt_cond;
					s_arena_live_nzcv_bclr_fused++;
				} else if (bclr_direct_tbz) {
					const uint32_t bit_pos = 31u - bi;
					*not_taken = (cond_bit_val ? 0x36000000u : 0x37000000u) |
					             ((bit_pos & 0x1Fu) << 19) |
					             (((nt_off >> 2) & 0x3FFFu) << 5) | RTMP0;
				} else {
					*not_taken = 0x34000000u | (((nt_off >> 2) & 0x7FFFF) << 5) | RTMP0; /* CBZ */
				}
				gs_r24_restore(jit, r24_ft_nt_saved);
				emit_indirect_not_taken_exit(jit, pc + 4);
				s_indirect_ft_sites_bclr++;
				emit_bclr_mm_cold();
				if (all_paths_exit)
					*all_paths_exit = true;
				return true;
			}
			emit_load_imm32(jit, RTMP1, (int32_t)(pc + 4)); /* not-taken target */
			emit32(jit, 0x7100001F | (RTMP0 << 5)); /* CMP branch decision, #0 */
			/* RTMP1 = decision ? old_LR : pc+4 */
			emit32(jit, 0x1A800000 | (RTMP1 << 16) | (0x1 << 12) | (RTMP2 << 5) | RTMP1); /* CSEL NE */
			a64_str_w_imm(jit.emit, RTMP1, RSTATE, PPCR_PC);
			lazy_flush_cr0(jit);
			ra_flush_all(jit);
			if (!lk && !jit_pc_in_arena_emulator(pc) && jit_ras_census_enabled() &&
			    !passive_native_emission.active && !gap_observe && !jip_observe) {
				uint32_t *skip_census = jit.emit.code_ptr;
				emit32(jit, 0); /* CBZ RTMP0, skip_census */
				emit_ras_census_bclr_probe(jit);
				const int32_t coff = (int32_t)((uint8_t *)jit.emit.code_ptr - (uint8_t *)skip_census);
				*skip_census = 0x34000000u | (((coff >> 2) & 0x7FFFFu) << 5) | RTMP0;
			}
            if (passive_native_emission.active) a64_stp_pre(jit.emit, RTMP0,31,A64_SP,-16);
			if (gap_observe) {
				emit_gap_target_observe(jit, pc, op);
				if (lk) { emit_load_imm32(jit, RTMP1, (int32_t)(pc + 4)); a64_str_w_imm(jit.emit, RTMP1, RSTATE, PPCR_LR); }
			}
            if (passive_native_emission.active) {
                a64_ldp_post(jit.emit, RTMP0,31,A64_SP,16);
                emit_passive_native_complete(jit, -1);
            }
			if (jip_observe) emit_indirect_observe(jit, pc, 0);
			emit_icount_exit(jit);   /* #1951: the bclr executed (taken or not) */
			a64_ldp_post(jit.emit, 27, 28, A64_SP, 16);
			a64_ldp_post(jit.emit, 25, 26, A64_SP, 16);
			a64_ldp_post(jit.emit, 23, 24, A64_SP, 16);
			a64_ldp_post(jit.emit, 21, 22, A64_SP, 16);
			a64_ldp_post(jit.emit, 19, RSTATE, A64_SP, 16);
			gs_r24_set(jit, GS_R24_FIXED_REGS);
			a64_ldp_post(jit.emit, A64_FP, A64_LR, A64_SP, 16);
			a64_ret(jit.emit);
			emit_bclr_mm_cold();
			return true;
		}
		case 528: /* bcctr — deliberately keep the authoritative interpreter.
		         * (#2927 C4, below: the interpreter still EXECUTES every taken bcctr that
		         * leaves generated code; stage 1 exits the not-taken arm of a condition-only
		         * form natively, and stages 2 / 3c let an even-CTR taken arm branch straight to
		         * an already-translated ROM / arena target, falling back to this bridge.)
		         *
		         * WHY THIS APPARENTLY HOT FALLBACK IS STILL HERE:
		         *   - CTR bit 0 can denote a Mixed Mode 68k routine descriptor, so
		         *     broad native lowering is not merely an ordinary PPC branch.
		         *   - A narrowly exact native conditional 0x4d850420 treatment was
		         *     semantically correct (373/373) but made the visual lifecycle
		         *     7.3% slower (14.914 s vs 13.895 s median).
		         *   - A later unconditional-even `bctr` treatment safely retained
		         *     the interpreter for odd CTR.  In a 2026-07-31 counterbalanced
		         *     pre-Finder A/B it changed the exact phase median only
		         *     3.14 -> 3.13 s; adjacent pairs were win/loss/tie, while settled
		         *     Finder regressed 42.3 -> 42.5 guest seconds.  It therefore
		         *     failed the practical-performance/default-on gate and was
		         *     removed, not left as another dormant production knob.
		         *
		         * The hot 0x10096274 site is genuinely monomorphic in the measured
		         * Mac OS 9.2.1 boot (10,583,432/10,583,432 targets = 0x50188898),
		         * but frequency is not host time.  Any future direct-chain attempt
		         * must also preserve block-boundary spcflags polling, cross-NATMEM
		         * base correctness, and registered RAM SMC/icbi invalidation.  Do
		         * not revive a fixed first-N target cache: PR #470 measured 98.2%
		         * third-or-later helper misses at megamorphic sites. */
		{
			/* #2927 C4 stage 1 (emit_indirect_not_taken_exit): only the NOT-TAKEN arm of a
			 * condition-only bcctr (BO = 0x1x1xx) leaves native code differently.  The
			 * decision is CR[BI] == BO[1]; it has no side effect, so the taken arm can still
			 * hand the whole instruction to the interpreter bridge exactly as before (it
			 * re-reads the same CR, writes LR for LK, and owns odd-CTR / Mixed Mode).
			 * Kept on the bridge entirely: branch always (BO[0]=1, out of scope), the
			 * CTR-decrementing forms (BO[2]=0: invalid for bcctr; the interpreter's behaviour
			 * stays authoritative), and any observer that watches this branch. */
			const uint32_t bo = (op >> 21) & 0x1F;
			const uint32_t bi = (op >> 16) & 0x1F;
			const bool lk = op & 1;
			const bool site_clean = !ns_jit_indirect_site_armed(pc) && !ns_jit_gap_target_armed() &&
			    !ns_passive_caller_armed();
			const bool cond_only = !(bo & 0x10) && (bo & 0x04);
			const bool always = (bo & 0x14) == 0x14;
			const bool ft = site_clean && cond_only && jit_indirect_ft_site_ok(pc);
			/* #2927 C4 stage 2 (emit_indirect_lookup): the taken arm of branch-always and of a
			 * condition-only form probes for a ROM target when CTR is even.  Odd CTR (Mixed
			 * Mode) and every miss run today's bridge, which executes the whole instruction
			 * (the probe has written nothing on those paths).
			 * #2927 C4 stage 3c: an ARENA source probes ARENA targets instead (the 68k
			 * emulator's opcode-table and handler `bctr`/`bgectr cr2`, the "DR dispatch bctr";
			 * see "STAGE 3c" at emit_indirect_lookup_arena), with the same forms, the same
			 * even-CTR test and the same bridge on every miss.
			 * EVEN CTR ONLY, and why: CTR bit 0 set marks a Mixed Mode routine descriptor
			 * (68k code reached through a PPC branch), which only the interpreter's bcctr
			 * handles; an odd value must reach the bridge whatever the target.  The TBNZ below
			 * sends it there before the probe reads anything.  CTR bit 1 is not a flag: NIA is
			 * CTR[0:29] || 0b00, masked before the probe, exactly as the interpreter does. */
			const int ilk_kind = (cond_only || always) ? jit_indirect_lookup_bcctr_kind(pc, !site_clean)
			                                           : JIT_ILK_NONE;
			const bool ilk = ilk_kind != JIT_ILK_NONE;
			if (!ft && !ilk)
				return false;
			/* #36 Wave 3 W3-C (NS_JIT_ARENA_BCCTR_FT): arena condition-only non-linking bcctr
			 * (notably 68067f64/68067da0 `bcctr 12,5` before `bclr 5,8`): keep the ~99%
			 * not-taken fallthrough inline with zero RA flush and s_lr_shadow_ppc intact;
			 * defer the rare taken bcctr probe+bridge to emit_arena_bcctr_cold_tails(). */
			if (s_arena_pin_active && jit_arena_bcctr_ft_enabled() &&
			    s_arena_bcctr_ft_can_continue && cond_only && !lk && ft &&
			    ilk_kind == JIT_ILK_ARENA && s_arena_bcctr_cold_n < ARENA_BCCTR_COLD_MAX) {
				lazy_flush_cr0(jit);
				emit_flush_live_ca(jit);
				const int bcctr_ft_fused_cond = jit_arena_live_nzcv_enabled()
				    ? jit_live_nzcv_branch_cond(jit, bi) : -1;
				ra_fp_flush_all(jit);
				if (bcctr_ft_fused_cond < 0)
					a64_ldr_w_imm(jit.emit, RTMP0, RSTATE, PPCR_CR);
				ArenaBcctrCold &ce = s_arena_bcctr_cold[s_arena_bcctr_cold_n++];
				ce.br_loc = jit.emit.code_ptr;
				emit32(jit, 0); /* placeholder B.cond or TBNZ/TBZ RTMP0, #(31-bi), taken_cold */
				ce.pc = pc;
				ce.op = op;
				ce.bi = bi;
				ce.branch_if_set = (bo & 0x08) != 0;
				ce.nzcv_cond = bcctr_ft_fused_cond;
				if (bcctr_ft_fused_cond >= 0)
					s_arena_live_nzcv_bcctr_fused++;
				ce.icount_pos = jit_icount_pos;
				ce.r24_saved = gs_r24_save();
				ce.dirty_n = 0;
				for (int slot = ARENA_PIN_COUNT; slot < RA_NUM_REGS; ++slot) {
					if (ra_host_to_ppc[slot] >= 0 && ra_dirty[slot]) {
						ce.dirty_host[ce.dirty_n] = RA_FIRST_REG + slot;
						ce.dirty_ppc[ce.dirty_n] = ra_host_to_ppc[slot];
						ce.dirty_n++;
					}
				}
				s_ilk_arena_sites_bcctr++;
				s_arena_bcctr_ft_sites++;
				s_arena_bcctr_continued = true;
				return true;
			}
			lazy_flush_cr0(jit);
			const int bcctr_fused_cond = (jit_arena_live_nzcv_enabled() && cond_only)
			    ? jit_live_nzcv_branch_cond(jit, bi) : -1;
			/* With the probe, the not-taken arm may jump straight to the bridge, so the
			 * register flush must precede the condition test to dominate it.  Without it,
			 * stage 1's emitted order is kept byte for byte.  All RA/FP flush helpers
			 * preserve NZCV, so bcctr_fused_cond remains live across the flush. */
			const bool arena_pin_bcctr = s_arena_pin_active && (ilk_kind == JIT_ILK_ARENA || ft);
			if (ilk) {
				if (arena_pin_bcctr) { ra_flush_nonpinned(jit); ra_fp_flush_all(jit); }
				else ra_flush_all(jit);
			}
			uint32_t *not_taken = NULL;
			uint8_t r24_bcctr_nt_saved = GS_R24_NONE;
			if (cond_only) {
				if (bcctr_fused_cond < 0)
					a64_ldr_w_imm(jit.emit, RTMP0, RSTATE, PPCR_CR);
				/* Not taken when CR[BI] != BO[1]: B.<nt_cond>, or TBZ/TBNZ on CR[BI]. */
				not_taken = jit.emit.code_ptr;
				r24_bcctr_nt_saved = gs_r24_save();
				emit32(jit, 0); /* placeholder B.cond or TBZ/TBNZ RTMP0, #(31-bi), not_taken */
			}
			if (!ilk) {
				if (arena_pin_bcctr) { ra_flush_nonpinned(jit); ra_fp_flush_all(jit); }
				else ra_flush_all(jit);
			}
			uint32_t *odd_ctr = NULL;
			if (ilk) {
				a64_ldr_w_imm(jit.emit, RTMP2, RSTATE, PPCR_CTR);
				odd_ctr = jit.emit.code_ptr;
				emit32(jit, 0); /* placeholder TBNZ RTMP2, #0, bridge */
				emit_and_imm32(jit, RTMP2, RTMP2, ~3u, RTMP1);   /* bcctr: NIA = CTR[0:29] || 0b00 */
				if (ilk_kind == JIT_ILK_ARENA)   /* stage 3c; a miss falls through to the bridge */
					emit_indirect_lookup_arena(jit, pc, lk, jit_icount_pos, true);
				else
					emit_indirect_lookup(jit, pc, lk, jit_icount_pos);           /* a miss falls through to the bridge */
			}
			uint32_t *bridge = jit.emit.code_ptr;
			if (odd_ctr) {
				const int32_t odd_off = (int32_t)((uint8_t *)bridge - (uint8_t *)odd_ctr);
				*odd_ctr = 0x37000000u | (((odd_off >> 2) & 0x3FFF) << 5) | RTMP2;   /* TBNZ #0 */
			}
			if (arena_pin_bcctr && __builtin_expect(s_arena_pin_mutant != ARENA_PIN_MUT_DROP_MISS_STORE, 1))
				emit_arena_pin_flush(jit, true);
			emit_inline_interp_call(jit, op, pc);   /* taken: today's bridge + bare epilogue */
			if (not_taken) {
				/* Not taken: stage 1's chained exit when it is on, else the bridge (today). */
				uint32_t *nt_target = ft ? jit.emit.code_ptr : bridge;
				const int32_t nt_off = (int32_t)((uint8_t *)nt_target - (uint8_t *)not_taken);
				if (bcctr_fused_cond >= 0) {
					const uint32_t taken_cond = (bo & 0x08) ? (uint32_t)bcctr_fused_cond
					                                        : ((uint32_t)bcctr_fused_cond ^ 1u);
					const uint32_t nt_cond = taken_cond ^ 1u;
					*not_taken = 0x54000000u | (((nt_off >> 2) & 0x7FFFFu) << 5) | nt_cond;
					s_arena_live_nzcv_bcctr_fused++;
				} else {
					*not_taken = ((bo & 0x08) ? 0x36000000u : 0x37000000u) | ((31u - bi) << 19) |
					             (((nt_off >> 2) & 0x3FFF) << 5) | RTMP0;
				}
				if (ft) gs_r24_restore(jit, r24_bcctr_nt_saved);
			}
			if (ft) {
				/* Not taken: LK still writes LR (ISA: LR <- CIA+4 whether or not the branch is
				 * taken; execute_branch does the same); CTR is untouched by this form. */
				emit_save_lr_if_link(jit, pc, lk);
				emit_indirect_not_taken_exit(jit, pc + 4);
				s_indirect_ft_sites_bcctr++;
			}
			if (ilk_kind == JIT_ILK_ARENA)
				s_ilk_arena_sites_bcctr++;
			else if (ilk)
				s_ilk_sites_bcctr++;
			if (all_paths_exit)
				*all_paths_exit = true;
			return true;
		}
		case 150: /* isync — inline fast-skip when cache_range.start == cache_range.end;
		           * cold-exit to execute_isync() whenever deferred icbi is pending. */
#if defined(SHEEPSHAVER) && !defined(PPC_JIT_STANDALONE_HARNESS)
			if (emit_isync_fast_skip(jit, op, pc))
				return true;
#endif
			return false;

		case 0: /* mcrf crfD,crfS -- copy CR field (4 insns via UBFX+BFI) */
		{
			uint32_t crfD = (op >> 23) & 0x7u;
			uint32_t crfS = (op >> 18) & 0x7u;
			if (crfD == crfS) return true; /* NOP */
			lazy_flush_cr0(jit);
			a64_ldr_w_imm(jit.emit, RTMP0, RSTATE, PPCR_CR);
			uint32_t src_sh = (7u - crfS) * 4u;
			uint32_t dst_sh = (7u - crfD) * 4u;
			emit32(jit, 0x53000000u | (src_sh << 16) | ((src_sh + 3u) << 10) | (RTMP0 << 5) | RTMP1);     /* UBFX W1, W0, #src_sh, #4 */
			emit32(jit, 0x33000000u | (((32u - dst_sh) & 31u) << 16) | (3u << 10) | (RTMP1 << 5) | RTMP0); /* BFI W0, W1, #dst_sh, #4 */
			a64_str_w_imm(jit.emit, RTMP0, RSTATE, PPCR_CR);
			return true;
		}

		/* CR logical operations: crand, cror, crxor, crnor, crandc, creqv, crorc, crnand */
		case 257: /* crand  crbD,crbA,crbB */
		case 449: /* cror   crbD,crbA,crbB */
		case 193: /* crxor  crbD,crbA,crbB */
		case 33:  /* crnor  crbD,crbA,crbB */
		case 129: /* crandc crbD,crbA,crbB */
		case 289: /* creqv  crbD,crbA,crbB */
		case 417: /* crorc  crbD,crbA,crbB */
		case 225: /* crnand crbD,crbA,crbB */
		{
			uint32_t crbD = (op >> 21) & 0x1Fu;
			uint32_t crbA = (op >> 16) & 0x1Fu;
			uint32_t crbB = (op >> 11) & 0x1Fu;
			uint32_t bitA = 31u - crbA;
			uint32_t bitB = 31u - crbB;
			uint32_t bitD = 31u - crbD;
			lazy_flush_cr0(jit);
			a64_ldr_w_imm(jit.emit, RTMP0, RSTATE, PPCR_CR);
			/* 3-insn fast paths for crclr (crxor d,a,a) and crset (creqv d,a,a). */
			if (crbA == crbB && xo == 193) {
				emit_and_imm32(jit, RTMP0, RTMP0, ~(1u << bitD), RTMP1);
				a64_str_w_imm(jit.emit, RTMP0, RSTATE, PPCR_CR);
				return true;
			}
			if (crbA == crbB && xo == 289) {
				emit_orr_imm32(jit, RTMP0, RTMP0, 1u << bitD, RTMP1);
				a64_str_w_imm(jit.emit, RTMP0, RSTATE, PPCR_CR);
				return true;
			}
			/* General 6-7 insn path: single CR load, UBFX bitA/bitB, bitop, BFI bitD.
			 * BFI width=1 reads only bit 0 of RTMP1, so inverted bitops (ORN/EON/MVN)
			 * do not need a trailing AND #1. */
			emit32(jit, 0x53000000u | (bitA << 16) | (bitA << 10) | (RTMP0 << 5) | RTMP1); /* UBFX W1, W0, #bitA, #1 */
			emit32(jit, 0x53000000u | (bitB << 16) | (bitB << 10) | (RTMP0 << 5) | RTMP2); /* UBFX W2, W0, #bitB, #1 */
			switch (xo) {
			case 257: /* crand:  a & b */
				emit32(jit, 0x0A000000u | (RTMP2 << 16) | (RTMP1 << 5) | RTMP1); break;
			case 449: /* cror:   a | b */
				emit32(jit, 0x2A000000u | (RTMP2 << 16) | (RTMP1 << 5) | RTMP1); break;
			case 193: /* crxor:  a ^ b */
				emit32(jit, 0x4A000000u | (RTMP2 << 16) | (RTMP1 << 5) | RTMP1); break;
			case 129: /* crandc: a & ~b */
				emit32(jit, 0x0A200000u | (RTMP2 << 16) | (RTMP1 << 5) | RTMP1); break;
			case 417: /* crorc:  a | ~b */
				emit32(jit, 0x2A200000u | (RTMP2 << 16) | (RTMP1 << 5) | RTMP1); break;
			case 289: /* creqv:  ~(a ^ b) */
				emit32(jit, 0x4A200000u | (RTMP2 << 16) | (RTMP1 << 5) | RTMP1); break;
			case 33:  /* crnor:  ~(a | b) */
				emit32(jit, 0x2A000000u | (RTMP2 << 16) | (RTMP1 << 5) | RTMP1);
				emit32(jit, 0x2A2003E0u | (RTMP1 << 16) | RTMP1); break;
			case 225: /* crnand: ~(a & b) */
				emit32(jit, 0x0A000000u | (RTMP2 << 16) | (RTMP1 << 5) | RTMP1);
				emit32(jit, 0x2A2003E0u | (RTMP1 << 16) | RTMP1); break;
			}
			emit32(jit, 0x33000000u | (((32u - bitD) & 31u) << 16) | (0u << 10) | (RTMP1 << 5) | RTMP0); /* BFI/BFXIL #bitD, #1 */
			a64_str_w_imm(jit.emit, RTMP0, RSTATE, PPCR_CR);
			return true;
		}
		default:
			return false; /* unknown opcode 19 sub-op: stop compilation */
		}
	}

	case 17: /* sc — system call: fall back so interpreter raises it */
		return false;

	case 18: /* b/bl (unconditional branch) */
	{
		int32_t li = ((op & 0x03FFFFFC) ^ 0x02000000) - 0x02000000;
		bool lk = op & 1;
		bool aa = op & 2;
		uint32_t target = aa ? (uint32_t)li : (pc + li);
		/* Validate target is in compilable range — reject jumps to EMUL_OP trampolines */
		if ((target >> 26) == 6) return false; /* EMUL_OP opcode range */
        PassiveNativeBranchScope passive_branch(jit, pc,op);
		if (lk) {
			emit_load_imm32(jit, RTMP0, (int32_t)(pc + 4));
			a64_str_w_imm(jit.emit, RTMP0, RSTATE, PPCR_LR);
		}
		lazy_flush_cr0(jit);
		if (lk && !jit_pc_in_arena_emulator(pc) && jit_ras_census_enabled())
			emit_ras_census_push(jit, pc + 4u, false, target == pc + 4u);
		if (lk && jit_host_ras_bl_ok(pc, target)) {
			emit_ras_call_epilogue(jit, pc, target);
			return true;
		}
		emit_epilogue_with_pc(jit, target);
		return true;
	}

	case 42: /* lha rD,d(rA) — load halfword algebraic (sign-extended) */
	{	rd = PPC_RD(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
		if (ra == 0) {
			emit_load_imm32(jit, RTMP0, (int32_t)simm);
		} else {
			int hA = ra_load(jit, ra);
			emit_add_imm32(jit, RTMP0, hA, (int32_t)simm);
		}
		emit_guest_ldrh_rev(jit, RTMP1, RTMP0); /* LDRH Wt, [Xn] + REV16 */
		emit_signed_halfword_result(jit, rd, segmented || jit_load_direct_dest_enabled());
		return true;
	}

	case 2: /* tdi — trap doubleword immediate: fall back to interpreter */
	case 3: /* twi — trap word immediate: fall back so trap conditions are evaluated */
		return false;

	case 4: /* AltiVec via NEON */
	{
		uint32_t vxo = op & 0x7FF;
		uint32_t vao = op & 0x3F;
		uint32_t vd = VR_VD(op), va = VR_VA(op), vb = VR_VB(op), vc = VR_VC(op);
		/* Opcode-4 bisection mirrors NS_JIT_SKIP_XO for the two AltiVec
		 * encodings. X-form is tested before its native switch; VA-form is
		 * tested only after that switch rejects the raw 11-bit XO. */
		if (!s_skip_vxo_checked) {
			s_skip_vxo_checked = 1;
			const char *env = getenv("NS_JIT_SKIP_VXO");
			if (env && *env) {
				jit_parse_skip_csv(env, skip_vxo, 2048);
				jit_emit_skip_banner("NS_JIT_SKIP_VXO", "AltiVec sub-opcodes", skip_vxo, 2048);
			}
		}
		if (!s_skip_vao_checked) {
			s_skip_vao_checked = 1;
			const char *env = getenv("NS_JIT_SKIP_VAO");
			if (env && *env) {
				jit_parse_skip_csv(env, skip_vao, 64);
				jit_emit_skip_banner("NS_JIT_SKIP_VAO", "AltiVec sub-opcodes", skip_vao, 64);
			}
		}
		if (skip_vxo[vxo]) return false;
		switch (vxo) {
		case 0: emit_vr_binop(jit, va, vb, vd, 0x4E208400u); return true; /* vaddubm ADD.16B */
		case 64: emit_vr_binop(jit, va, vb, vd, 0x4E608400u); return true; /* vadduhm ADD.8H */
		case 128: emit_vr_binop(jit, va, vb, vd, 0x4EA08400u); return true; /* vadduwm ADD.4S */
		case 10: emit_vfp_binary(jit, va, vb, vd, 0x4E21D402u, true, true, true); return true; /* vaddfp FADD.4S + NJ + NaN A->B + RNE */
		case 1024: emit_vr_binop(jit, va, vb, vd, 0x6E208400u); return true; /* vsububm SUB.16B */
		case 1088: emit_vr_binop(jit, va, vb, vd, 0x6E608400u); return true; /* vsubuhm SUB.8H */
		case 1152: emit_vr_binop(jit, va, vb, vd, 0x6EA08400u); return true; /* vsubuwm SUB.4S */
		case 74: emit_vfp_binary(jit, va, vb, vd, 0x4EA1D402u, true, true, true); return true; /* vsubfp FSUB.4S + NJ + NaN A->B + RNE */
		case 1028: emit_vr_binop(jit, va, vb, vd, 0x4E201C00u); return true; /* vand AND.16B */
		case 1092: emit_vr_binop(jit, va, vb, vd, 0x4E601C00u); return true; /* vandc BIC.16B */
		case 1156: emit_vr_binop(jit, va, vb, vd, 0x4EA01C00u); return true; /* vor ORR.16B */
		case 1220: emit_vr_binop(jit, va, vb, vd, 0x6E201C00u); return true; /* vxor EOR.16B */
		case 1284: { /* vnor: ORR hD, hA, hB; NOT hD, hD (alias-safe for hD==hA|hB) */
			int hA = ra_vr_load_or(jit, va, 0);
			int hB = ra_vr_load_or(jit, vb, 1, ra_vec_pin_bit(hA));
			int hD = ra_vr_store_or(jit, vd, 0, ra_vec_pin_bit(hA) | ra_vec_pin_bit(hB));
			emit32(jit, 0x4EA01C00u | ((uint32_t)hB << 16) | ((uint32_t)hA << 5) | (uint32_t)hD);
			emit32(jit, 0x6E205800u | ((uint32_t)hD << 5) | (uint32_t)hD);
			ra_vr_commit_or(jit, hD, vd);
			return true;
		}
		case 1034: emit_vfp_binary(jit, va, vb, vd, 0x4E21F402u, false, true); return true; /* vmaxfp FMAX.4S + NJ-in + NaN A->B */
		case 1098: emit_vfp_binary(jit, va, vb, vd, 0x4EA1F402u, false, true); return true; /* vminfp FMIN.4S + NJ-in + NaN A->B */
		case 266: emit_vfp_unary_est(jit, vb, vd, false); return true; /* vrefp: 1.0f/x + NJ-in/out */
		case 330: emit_vfp_unary_est(jit, vb, vd, true); return true;  /* vrsqrtefp: 1.0f/sqrtf(x) + NJ-in */
		case 394: emit_vfp_explog(jit, vb, vd, false); return true;    /* vexptefp: inline exp2f + NJ + SNaN */
		case 458: emit_vfp_explog(jit, vb, vd, true); return true;     /* vlogefp: inline log2f + NJ + SNaN */
		case 6: emit_vr_binop(jit, va, vb, vd, 0x6E208C00u); return true; /* vcmpequb CMEQ.16B */
		case 70: emit_vr_binop(jit, va, vb, vd, 0x6E608C00u); return true; /* vcmpequh CMEQ.8H */
		case 134: emit_vr_binop(jit, va, vb, vd, 0x6EA08C00u); return true; /* vcmpequw CMEQ.4S */
		case 1094: { /* vcmpequh. -- record form observed in Photoshop */
			int hA = ra_vr_load_or(jit, va, 0);
			int hB = ra_vr_load_or(jit, vb, 1, ra_vec_pin_bit(hA));
			int hD = ra_vr_store_or(jit, vd, 0, ra_vec_pin_bit(hA) | ra_vec_pin_bit(hB));
			emit32(jit, 0x6E608C00u | ((uint32_t)hB << 16) | ((uint32_t)hA << 5) | (uint32_t)hD); /* CMEQ.8H */
			ra_vr_commit_or(jit, hD, vd);
			emit_record_cr6_from_vreg(jit, hD);
			return true;
		}
		case 1158: { /* vcmpequw. -- record form observed in Photoshop/AppleWorks */
			int hA = ra_vr_load_or(jit, va, 0);
			int hB = ra_vr_load_or(jit, vb, 1, ra_vec_pin_bit(hA));
			int hD = ra_vr_store_or(jit, vd, 0, ra_vec_pin_bit(hA) | ra_vec_pin_bit(hB));
			emit32(jit, 0x6EA08C00u | ((uint32_t)hB << 16) | ((uint32_t)hA << 5) | (uint32_t)hD); /* CMEQ.4S */
			ra_vr_commit_or(jit, hD, vd);
			emit_record_cr6_from_vreg(jit, hD);
			return true;
		}
		case 198: emit_vfp_binary(jit, va, vb, vd, 0x4E21E402u, false, false); return true; /* vcmpeqfp FCMEQ.4S + NJ-in */
		case 908: { /* vspltisw: 1-insn MOVI/MVNI.4S directly into hD */
			int32_t s = (va & 0x10) ? (int32_t)(va | ~0x1Fu) : (int32_t)(va & 0x1Fu);
			int hD = ra_vr_store_or(jit, vd, 0);
			if (s >= 0) emit_neon_movi8(jit, 0x4F000400u, (uint8_t)s, hD);
			else        emit_neon_movi8(jit, 0x6F000400u, (uint8_t)(~s & 0xFF), hD);
			ra_vr_commit_or(jit, hD, vd);
			return true;
		}
		case 844: { /* vspltish: 1-insn MOVI/MVNI.8H directly into hD */
			int32_t s = (va & 0x10) ? (int32_t)(va | ~0x1Fu) : (int32_t)(va & 0x1Fu);
			int hD = ra_vr_store_or(jit, vd, 0);
			if (s >= 0) emit_neon_movi8(jit, 0x4F008400u, (uint8_t)s, hD);
			else        emit_neon_movi8(jit, 0x6F008400u, (uint8_t)(~s & 0xFF), hD);
			ra_vr_commit_or(jit, hD, vd);
			return true;
		}
		case 780: { /* vspltisb: 1-insn MOVI.16B directly into hD */
			int32_t s = (va & 0x10) ? (int32_t)(va | ~0x1Fu) : (int32_t)(va & 0x1Fu);
			int hD = ra_vr_store_or(jit, vd, 0);
			emit_neon_movi8(jit, 0x4F00E400u, (uint8_t)(s & 0xFF), hD);
			ra_vr_commit_or(jit, hD, vd);
			return true;
		}

		case 258: emit_vr_binop(jit, va, vb, vd, 0x4E206400u); return true; /* vmaxsb SMAX.16B */
		case 322: emit_vr_binop(jit, va, vb, vd, 0x4E606400u); return true; /* vmaxsh SMAX.8H */
		case 386: emit_vr_binop(jit, va, vb, vd, 0x4EA06400u); return true; /* vmaxsw SMAX.4S */
		case 2: emit_vr_binop(jit, va, vb, vd, 0x6E206400u); return true; /* vmaxub UMAX.16B */
		case 66: emit_vr_binop(jit, va, vb, vd, 0x6E606400u); return true; /* vmaxuh UMAX.8H */
		case 130: emit_vr_binop(jit, va, vb, vd, 0x6EA06400u); return true; /* vmaxuw UMAX.4S */
		case 770: emit_vr_binop(jit, va, vb, vd, 0x4E206C00u); return true; /* vminsb SMIN.16B */
		case 834: emit_vr_binop(jit, va, vb, vd, 0x4E606C00u); return true; /* vminsh SMIN.8H */
		case 898: emit_vr_binop(jit, va, vb, vd, 0x4EA06C00u); return true; /* vminsw SMIN.4S */
		case 514: emit_vr_binop(jit, va, vb, vd, 0x6E206C00u); return true; /* vminub UMIN.16B */
		case 578: emit_vr_binop(jit, va, vb, vd, 0x6E606C00u); return true; /* vminuh UMIN.8H */
		case 642: emit_vr_binop(jit, va, vb, vd, 0x6EA06C00u); return true; /* vminuw UMIN.4S */
		case 260: { /* vslb: amt&=7, USHL.16B directly on hA/hB->hD */
			int hA = ra_vr_load_or(jit, va, 0);
			int hB = ra_vr_load_or(jit, vb, 1, ra_vec_pin_bit(hA));
			int hD = ra_vr_store_or(jit, vd, 0, ra_vec_pin_bit(hA) | ra_vec_pin_bit(hB));
			emit_neon_movi8(jit, 0x4F00E400u, 7u, 2);
			emit32(jit, 0x4E201C00u | (2u << 16) | ((uint32_t)hB << 5) | 1u);
			emit32(jit, 0x6E204400u | (1u << 16) | ((uint32_t)hA << 5) | (uint32_t)hD);
			ra_vr_commit_or(jit, hD, vd); return true;
		}
		case 324: { /* vslh: amt&=15, USHL.8H directly on hA/hB->hD */
			int hA = ra_vr_load_or(jit, va, 0);
			int hB = ra_vr_load_or(jit, vb, 1, ra_vec_pin_bit(hA));
			int hD = ra_vr_store_or(jit, vd, 0, ra_vec_pin_bit(hA) | ra_vec_pin_bit(hB));
			emit_neon_movi8(jit, 0x4F008400u, 0x0Fu, 2);
			emit32(jit, 0x4E201C00u | (2u << 16) | ((uint32_t)hB << 5) | 1u);
			emit32(jit, 0x6E604400u | (1u << 16) | ((uint32_t)hA << 5) | (uint32_t)hD);
			ra_vr_commit_or(jit, hD, vd); return true;
		}
		case 388: { /* vslw: amt&=31, USHL.4S directly on hA/hB->hD */
			int hA = ra_vr_load_or(jit, va, 0);
			int hB = ra_vr_load_or(jit, vb, 1, ra_vec_pin_bit(hA));
			int hD = ra_vr_store_or(jit, vd, 0, ra_vec_pin_bit(hA) | ra_vec_pin_bit(hB));
			emit_neon_movi8(jit, 0x4F000400u, 0x1Fu, 2);
			emit32(jit, 0x4E201C00u | (2u << 16) | ((uint32_t)hB << 5) | 1u);
			emit32(jit, 0x6EA04400u | (1u << 16) | ((uint32_t)hA << 5) | (uint32_t)hD);
			ra_vr_commit_or(jit, hD, vd); return true;
		}
		case 772: { /* vsrab: amt&=7, NEG.16B, SSHL.16B directly on hA/hB->hD */
			int hA = ra_vr_load_or(jit, va, 0);
			int hB = ra_vr_load_or(jit, vb, 1, ra_vec_pin_bit(hA));
			int hD = ra_vr_store_or(jit, vd, 0, ra_vec_pin_bit(hA) | ra_vec_pin_bit(hB));
			emit_neon_movi8(jit, 0x4F00E400u, 7u, 2);
			emit32(jit, 0x4E201C00u | (2u << 16) | ((uint32_t)hB << 5) | 1u);
			emit32(jit, 0x6E20B800u | (1u << 5) | 1u);
			emit32(jit, 0x4E204400u | (1u << 16) | ((uint32_t)hA << 5) | (uint32_t)hD);
			ra_vr_commit_or(jit, hD, vd); return true;
		}
		case 836: { /* vsrah: amt&=15, NEG.8H, SSHL.8H directly on hA/hB->hD */
			int hA = ra_vr_load_or(jit, va, 0);
			int hB = ra_vr_load_or(jit, vb, 1, ra_vec_pin_bit(hA));
			int hD = ra_vr_store_or(jit, vd, 0, ra_vec_pin_bit(hA) | ra_vec_pin_bit(hB));
			emit_neon_movi8(jit, 0x4F008400u, 0x0Fu, 2);
			emit32(jit, 0x4E201C00u | (2u << 16) | ((uint32_t)hB << 5) | 1u);
			emit32(jit, 0x6E60B800u | (1u << 5) | 1u);
			emit32(jit, 0x4E604400u | (1u << 16) | ((uint32_t)hA << 5) | (uint32_t)hD);
			ra_vr_commit_or(jit, hD, vd); return true;
		}
		case 900: { /* vsraw: amt&=31, NEG.4S, SSHL.4S directly on hA/hB->hD */
			int hA = ra_vr_load_or(jit, va, 0);
			int hB = ra_vr_load_or(jit, vb, 1, ra_vec_pin_bit(hA));
			int hD = ra_vr_store_or(jit, vd, 0, ra_vec_pin_bit(hA) | ra_vec_pin_bit(hB));
			emit_neon_movi8(jit, 0x4F000400u, 0x1Fu, 2);
			emit32(jit, 0x4E201C00u | (2u << 16) | ((uint32_t)hB << 5) | 1u);
			emit32(jit, 0x6EA0B800u | (1u << 5) | 1u);
			emit32(jit, 0x4EA04400u | (1u << 16) | ((uint32_t)hA << 5) | (uint32_t)hD);
			ra_vr_commit_or(jit, hD, vd); return true;
		}
		case 516: { /* vsrb: amt&=7, NEG.16B, USHL.16B directly on hA/hB->hD */
			int hA = ra_vr_load_or(jit, va, 0);
			int hB = ra_vr_load_or(jit, vb, 1, ra_vec_pin_bit(hA));
			int hD = ra_vr_store_or(jit, vd, 0, ra_vec_pin_bit(hA) | ra_vec_pin_bit(hB));
			emit_neon_movi8(jit, 0x4F00E400u, 7u, 2);
			emit32(jit, 0x4E201C00u | (2u << 16) | ((uint32_t)hB << 5) | 1u);
			emit32(jit, 0x6E20B800u | (1u << 5) | 1u);
			emit32(jit, 0x6E204400u | (1u << 16) | ((uint32_t)hA << 5) | (uint32_t)hD);
			ra_vr_commit_or(jit, hD, vd); return true;
		}
		case 580: { /* vsrh: amt&=15, NEG.8H, USHL.8H directly on hA/hB->hD */
			int hA = ra_vr_load_or(jit, va, 0);
			int hB = ra_vr_load_or(jit, vb, 1, ra_vec_pin_bit(hA));
			int hD = ra_vr_store_or(jit, vd, 0, ra_vec_pin_bit(hA) | ra_vec_pin_bit(hB));
			emit_neon_movi8(jit, 0x4F008400u, 0x0Fu, 2);
			emit32(jit, 0x4E201C00u | (2u << 16) | ((uint32_t)hB << 5) | 1u);
			emit32(jit, 0x6E60B800u | (1u << 5) | 1u);
			emit32(jit, 0x6E604400u | (1u << 16) | ((uint32_t)hA << 5) | (uint32_t)hD);
			ra_vr_commit_or(jit, hD, vd); return true;
		}
		case 644: { /* vsrw: amt&=31, NEG.4S, USHL.4S directly on hA/hB->hD */
			int hA = ra_vr_load_or(jit, va, 0);
			int hB = ra_vr_load_or(jit, vb, 1, ra_vec_pin_bit(hA));
			int hD = ra_vr_store_or(jit, vd, 0, ra_vec_pin_bit(hA) | ra_vec_pin_bit(hB));
			emit_neon_movi8(jit, 0x4F000400u, 0x1Fu, 2);
			emit32(jit, 0x4E201C00u | (2u << 16) | ((uint32_t)hB << 5) | 1u);
			emit32(jit, 0x6EA0B800u | (1u << 5) | 1u);
			emit32(jit, 0x6EA04400u | (1u << 16) | ((uint32_t)hA << 5) | (uint32_t)hD);
			ra_vr_commit_or(jit, hD, vd); return true;
		}
		/* Rotates: NEON has no vector rotate. rol(x,k) = (x<<k)|(x>>>(w-k)) with k=amt&(w-1):
		   v1 = hB & mask; v3 = hA USHL v1; v1 = k - w; v0 = hA USHL v1; hD = v3 | v0. */
		case 4: { /* vrlb (rotate-left byte, mod 8) */
			int hA = ra_vr_load_or(jit, va, 0);
			int hB = ra_vr_load_or(jit, vb, 1, ra_vec_pin_bit(hA));
			int hD = ra_vr_store_or(jit, vd, 0, ra_vec_pin_bit(hA) | ra_vec_pin_bit(hB));
			emit_neon_movi8(jit, 0x4F00E400u, 7u, 2);
			emit32(jit, 0x4E201C00u | (2u << 16) | ((uint32_t)hB << 5) | 1u);
			emit32(jit, 0x6E204400u | (1u << 16) | ((uint32_t)hA << 5) | 3u);
			emit_neon_movi8(jit, 0x4F00E400u, 8u, 2);
			emit32(jit, 0x6E208400u | (2u << 16) | (1u << 5) | 1u);
			emit32(jit, 0x6E204400u | (1u << 16) | ((uint32_t)hA << 5) | 0u);
			emit32(jit, 0x4EA01C00u | (0u << 16) | (3u << 5) | (uint32_t)hD);
			ra_vr_commit_or(jit, hD, vd); return true;
		}
		case 68: { /* vrlh (rotate-left halfword, mod 16) */
			int hA = ra_vr_load_or(jit, va, 0);
			int hB = ra_vr_load_or(jit, vb, 1, ra_vec_pin_bit(hA));
			int hD = ra_vr_store_or(jit, vd, 0, ra_vec_pin_bit(hA) | ra_vec_pin_bit(hB));
			emit_neon_movi8(jit, 0x4F008400u, 0x0Fu, 2);
			emit32(jit, 0x4E201C00u | (2u << 16) | ((uint32_t)hB << 5) | 1u);
			emit32(jit, 0x6E604400u | (1u << 16) | ((uint32_t)hA << 5) | 3u);
			emit_neon_movi8(jit, 0x4F008400u, 16u, 2);
			emit32(jit, 0x6E608400u | (2u << 16) | (1u << 5) | 1u);
			emit32(jit, 0x6E604400u | (1u << 16) | ((uint32_t)hA << 5) | 0u);
			emit32(jit, 0x4EA01C00u | (0u << 16) | (3u << 5) | (uint32_t)hD);
			ra_vr_commit_or(jit, hD, vd); return true;
		}
		case 132: { /* vrlw (rotate-left word, mod 32) */
			int hA = ra_vr_load_or(jit, va, 0);
			int hB = ra_vr_load_or(jit, vb, 1, ra_vec_pin_bit(hA));
			int hD = ra_vr_store_or(jit, vd, 0, ra_vec_pin_bit(hA) | ra_vec_pin_bit(hB));
			emit_neon_movi8(jit, 0x4F000400u, 0x1Fu, 2);
			emit32(jit, 0x4E201C00u | (2u << 16) | ((uint32_t)hB << 5) | 1u);
			emit32(jit, 0x6EA04400u | (1u << 16) | ((uint32_t)hA << 5) | 3u);
			emit_neon_movi8(jit, 0x4F000400u, 32u, 2);
			emit32(jit, 0x6EA08400u | (2u << 16) | (1u << 5) | 1u);
			emit32(jit, 0x6EA04400u | (1u << 16) | ((uint32_t)hA << 5) | 0u);
			emit32(jit, 0x4EA01C00u | (0u << 16) | (3u << 5) | (uint32_t)hD);
			ra_vr_commit_or(jit, hD, vd); return true;
		}
		/* The VR is stored with the interpreter's ev_mixed byte order (LDR Q here
		 * loads it raw): bytes are reversed WITHIN each 32-bit word, words kept in
		 * order (see ppc-operands.hpp byte_element/half_element). So the NEON lane
		 * holding PPC element `va` is byte_element(va)/half_element(va), not `va`.
		 * Word splat is unaffected (word order preserved) -- only vspltb/vsplth need
		 * the remap. Was: used `va` directly -> selected the wrong sub-word element. */
		case 524: { /* vspltb DUP.16B (ev_mixed byte_element) */
			uint32_t idx = (va & ~3u) + (3u - (va & 3u));
			int hB = ra_vr_load_or(jit, vb, 0);
			int hD = ra_vr_store_or(jit, vd, 0, ra_vec_pin_bit(hB));
			emit32(jit, 0x4E010400u | ((idx * 2u + 1u) << 16) | ((uint32_t)hB << 5) | (uint32_t)hD);
			ra_vr_commit_or(jit, hD, vd); return true;
		}
		case 588: { /* vsplth DUP.8H (ev_mixed half_element) */
			uint32_t idx = (va & ~1u) + (1u - (va & 1u));
			int hB = ra_vr_load_or(jit, vb, 0);
			int hD = ra_vr_store_or(jit, vd, 0, ra_vec_pin_bit(hB));
			emit32(jit, 0x4E020400u | ((idx * 4u + 2u) << 16) | ((uint32_t)hB << 5) | (uint32_t)hD);
			ra_vr_commit_or(jit, hD, vd); return true;
		}
		case 652: { /* vspltw DUP.4S */
			uint32_t idx = va;
			int hB = ra_vr_load_or(jit, vb, 0);
			int hD = ra_vr_store_or(jit, vd, 0, ra_vec_pin_bit(hB));
			emit32(jit, 0x4E040400u | ((idx * 8u + 4u) << 16) | ((uint32_t)hB << 5) | (uint32_t)hD);
			ra_vr_commit_or(jit, hD, vd); return true;
		}
		/* FP round-to-integer + FP compares: XOs were SCRAMBLED (label != XO). Authoritative
		 * (ppc-decode.cpp): vrfin=522 vrfiz=586 vrfip=650 vrfim=714; vcmpgefp=454 vcmpgtfp=710.
		 * Was: 522 ran FRINTP (vrfip's mode) but 522 is vrfin; 586 ran FRINTM but is vrfiz;
		 * 454 ran FCMGT but is vcmpgefp; vcmpgefp's FCMGE sat at the dead XO 966. Fixed 2026-06-07.
		 * The non-record vcmpgefp and vcmpgtfp apply VSCR[NJ] to both inputs.
		 * The record forms still delegate CR6 to the interpreter. */
		case 522: { /* vrfin FRINTN: ISA ties-to-even, independent of VSCR[NJ] */
			int hB = ra_vr_load_or(jit, vb, 0);
			int hD = ra_vr_store_or(jit, vd, 0, ra_vec_pin_bit(hB));
			emit32(jit, 0x4E218800u | ((uint32_t)hB << 5) | (uint32_t)hD);
			ra_vr_commit_or(jit, hD, vd); return true;
		}
		case 586: { /* vrfiz FRINTZ (toward zero) */
			int hB = ra_vr_load_or(jit, vb, 0);
			int hD = ra_vr_store_or(jit, vd, 0, ra_vec_pin_bit(hB));
			emit32(jit, 0x4EA19800u | ((uint32_t)hB << 5) | (uint32_t)hD);
			ra_vr_commit_or(jit, hD, vd); return true;
		}
		case 650: return false; /* vrfip -- interpreter owns VSCR[NJ] */
		case 714: return false; /* vrfim -- interpreter owns VSCR[NJ] */
		case 454: emit_vfp_binary(jit, va, vb, vd, 0x6E21E402u, false, false); return true; /* vcmpgefp FCMGE.4S + NJ-in */
		case 710: emit_vfp_binary(jit, va, vb, vd, 0x6EA1E402u, false, false); return true; /* vcmpgtfp FCMGT.4S + NJ-in */
		case 774: emit_vr_binop(jit, va, vb, vd, 0x4E203400u); return true; /* vcmpgtsb CMGT.16B (signed) */
		case 838: emit_vr_binop(jit, va, vb, vd, 0x4E603400u); return true; /* vcmpgtsh */
		case 902: emit_vr_binop(jit, va, vb, vd, 0x4EA03400u); return true; /* vcmpgtsw */
		case 518: emit_vr_binop(jit, va, vb, vd, 0x6E203400u); return true; /* vcmpgtub CMHI.16B (unsigned) */
		case 582: emit_vr_binop(jit, va, vb, vd, 0x6E603400u); return true; /* vcmpgtuh */
		case 646: emit_vr_binop(jit, va, vb, vd, 0x6EA03400u); return true; /* vcmpgtuw */
		case 1026: emit_vr_binop(jit, va, vb, vd, 0x6E201400u); return true; /* vavgub URHADD.16B */
		case 1282: emit_vr_binop(jit, va, vb, vd, 0x4E201400u); return true; /* vavgsb SRHADD.16B */
		case 1346: emit_vr_binop(jit, va, vb, vd, 0x4E601400u); return true; /* vavgsh SRHADD.8H */
		case 1410: emit_vr_binop(jit, va, vb, vd, 0x4EA01400u); return true; /* vavgsw SRHADD.4S */
		/* (removed dead cases 1794/1858/1922: duplicate vavg handlers at non-existent
		   XOs — the real vavgs* are 1282/1346/1410 above; no PPC op decodes to these.) */
		/* All 12 saturating vector add/sub forms with hardware FPSR.QC sticky VSCR[SAT]
		 * (and exact wrapping-op comparison rollback under NS_JIT_ALTIVEC_SAT_QC=0). */
		case 512:  emit_vsat_addsub(jit, va, vb, vd, 0x6E200C00u, 0x4E208400u); return true; /* vaddubs UQADD.16B */
		case 576:  emit_vsat_addsub(jit, va, vb, vd, 0x6E600C00u, 0x4E608400u); return true; /* vadduhs UQADD.8H */
		case 640:  emit_vsat_addsub(jit, va, vb, vd, 0x6EA00C00u, 0x4EA08400u); return true; /* vadduws UQADD.4S */
		case 768:  emit_vsat_addsub(jit, va, vb, vd, 0x4E200C00u, 0x4E208400u); return true; /* vaddsbs SQADD.16B */
		case 832:  emit_vsat_addsub(jit, va, vb, vd, 0x4E600C00u, 0x4E608400u); return true; /* vaddshs SQADD.8H */
		case 896:  emit_vsat_addsub(jit, va, vb, vd, 0x4EA00C00u, 0x4EA08400u); return true; /* vaddsws SQADD.4S */
		case 1536: emit_vsat_addsub(jit, va, vb, vd, 0x6E202C00u, 0x6E208400u); return true; /* vsububs UQSUB.16B */
		case 1600: emit_vsat_addsub(jit, va, vb, vd, 0x6E602C00u, 0x6E608400u); return true; /* vsubuhs UQSUB.8H */
		case 1664: emit_vsat_addsub(jit, va, vb, vd, 0x6EA02C00u, 0x6EA08400u); return true; /* vsubuws UQSUB.4S */
		case 1792: emit_vsat_addsub(jit, va, vb, vd, 0x4E202C00u, 0x6E208400u); return true; /* vsubsbs SQSUB.16B */
		case 1856: emit_vsat_addsub(jit, va, vb, vd, 0x4E602C00u, 0x6E608400u); return true; /* vsubshs SQSUB.8H */
		case 1920: emit_vsat_addsub(jit, va, vb, vd, 0x4EA02C00u, 0x6EA08400u); return true; /* vsubsws SQSUB.4S */
		/* AltiVec merges (vmrgh / vmrgl, byte/halfword/word) -- two bugs, both FIXED
		 * 2026-06-04:
		 *
		 * BUG 1 (FIXED): the encodings here were garbage -- 0x..C400/0x..C800 are NOT
		 *   ZIP1/ZIP2 (bit15 set => a three-same arithmetic op, not a permute); the
		 *   "ZIP1/ZIP2" comments lied, so every merge produced a wrong/no-op result.
		 *   Replaced with the correct ZIP1/ZIP2 {16B,8H,4S} encodings. With the right
		 *   encoding the WORD merges (vmrghw/vmrglw, cases 140/396) are correct as a
		 *   plain ZIP.4S -- word_element is the identity under ev_mixed, so no byte
		 *   remap is needed.
		 *
		 * BUG 2 (FIXED): the BYTE/HALFWORD merges needed more than the encoding -- the
		 *   VR is stored ev_mixed (bytes reversed WITHIN each 32-bit word, see
		 *   emit_load_vr), which at the byte level is exactly REV32.16B vs natural PPC
		 *   element order. emit_vmrg() normalizes both inputs with REV32.16B, merges
		 *   with ZIP1/ZIP2.{16B,8H}, then REV32.16B back. Verified xpass against the
		 *   interpreter with DISTINCT operands (vA=00..0F, vB=10..1F), promoted to the
		 *   scored harness gate. vpkuhum (case 14) reuses emit_vmrg with UZP2.16B.
		 *   Even/odd byte multiplies use their separate ev_mixed-aware path; repro
		 *   coverage lives in gen-altivec-vectors.py. */
		case 12:  emit_vmrg(jit, va, vb, vd, 0x4E003800); return true; /* vmrghb ZIP1.16B (ev_mixed-normalized) */
		case 76:  emit_vmrg(jit, va, vb, vd, 0x4E403800); return true; /* vmrghh ZIP1.8H  (ev_mixed-normalized) */
		case 140: emit_vr_binop(jit, va, vb, vd, 0x4E803800u); return true; /* vmrghw ZIP1.4S (word_element identity: no rev) */
		case 268: emit_vmrg(jit, va, vb, vd, 0x4E007800); return true; /* vmrglb ZIP2.16B (ev_mixed-normalized) */
		case 332: emit_vmrg(jit, va, vb, vd, 0x4E407800); return true; /* vmrglh ZIP2.8H  (ev_mixed-normalized) */
		case 396: emit_vr_binop(jit, va, vb, vd, 0x4E807800u); return true; /* vmrglw ZIP2.4S (word_element identity: no rev) */

		/* #3239 Phase 2C: fixed<->float scaled converts (UIMM = va in 0..31). */
		case 842: emit_vcvt_fixed_to_fp(jit, va, vb, vd, true);  return true; /* vcfsx */
		case 778: emit_vcvt_fixed_to_fp(jit, va, vb, vd, false); return true; /* vcfux */
		case 970: emit_vcvt_fp_to_fixed(jit, va, vb, vd, true);  return true; /* vctsxs */
		case 906: emit_vcvt_fp_to_fixed(jit, va, vb, vd, false); return true; /* vctuxs */
		/* REMOVED (#202, 2026-07-10): dead cases XO 354/418. They are NOT real primary-4
		 * opcodes -- no ppc-decode.cpp entry decodes to vxo 354 or 418. They were mislabeled
		 * "vexptefp/vlogefp" (whose REAL XOs are 394/458, handled above and confirmed present
		 * in the decode table by the full cross-check sweep). A real vexptefp/vlogefp can never
		 * produce vxo 354/418, so these cases were unreachable; deleting them is behaviour-
		 * neutral (test-jit stays 100). The run.sh altivec-dead-xo guard now fails the build if
		 * a case at a non-decodable XO is re-introduced here. See issue #202 / PR audit. */
		/* FIXME(altivec-ev_mixed, PARKED): the even/odd byte/halfword multiplies below
		 * are DOUBLY broken — (1) they emit MUL.8B/SMULL2 etc. that do NOT match PPC
		 * even/odd semantics (vmuloub here emits MUL.8B = non-widening byte multiply,
		 * NOT UMULL.8H despite the comment), and (2) even with the right widening op,
		 * "even/odd PPC byte" maps to scattered NEON lanes under ev_mixed (see
		 * emit_load_vr). A correct fix needs UMULL/UMULL2 + an ev_mixed-aware
		 * deinterleave. Confirmed broken by differential test (vmuloub 5*3: want
		 * 0x000F per halfword, got 0x0F per byte). Repro: gen-altivec-vectors.py. */
		/* Even/odd multiplies. XO->op map (the old comments here were SCRAMBLED):
		 *   8=vmuloub 72=vmulouh 264=vmulosb 328=vmulosh
		 *   520=vmuleub 584=vmuleuh 776=vmulesb 840=vmulesh
		 * BYTE variants (8/264/520/776) use emit_vmul_byte (ev_mixed even/odd select +
		 * widening + REV32.8H output). FIXED + scored with separate unsigned and
		 * sign-crossing operands: vmuloub/vmuleub and vmulosb/vmulesb.
		 * HALFWORD variants (72/328/584/840) FIXED 2026-06-07 via emit_vmul_hword (the hw->word
		 * analogue: REV32.8H normalize + UZP on .8H + [SU]MULL.4S; word output needs no rev).
		 * All 4 tested with signedness-crossing vectors (av_vmul{o,e}{u,s}h). */
		case 8:   emit_vmul_byte(jit, va, vb, vd, true,  0x2E20C000); return true; /* vmuloub: odd  unsigned byte, UMULL.8H */
		case 520: emit_vmul_byte(jit, va, vb, vd, false, 0x2E20C000); return true; /* vmuleub: even unsigned byte, UMULL.8H */
		case 264: emit_vmul_byte(jit, va, vb, vd, true,  0x0E20C000); return true; /* vmulosb: odd  signed byte, SMULL.8H */
		case 776: emit_vmul_byte(jit, va, vb, vd, false, 0x0E20C000); return true; /* vmulesb: even signed byte, SMULL.8H */
		/* HALFWORD even/odd multiplies via emit_vmul_hword (2026-06-07). odd=vmulo* (UZP2),
		 * even=vmule* (UZP1); UMULL.4S=0x2E60C000 (unsigned), SMULL.4S=0x0E60C000 (signed). */
		case 72:  emit_vmul_hword(jit, va, vb, vd, true,  0x2E60C000); return true; /* vmulouh odd  unsigned */
		case 328: emit_vmul_hword(jit, va, vb, vd, true,  0x0E60C000); return true; /* vmulosh odd  signed   */
		case 584: emit_vmul_hword(jit, va, vb, vd, false, 0x2E60C000); return true; /* vmuleuh even unsigned */
		case 840: emit_vmul_hword(jit, va, vb, vd, false, 0x0E60C000); return true; /* vmulesh even signed   */
		/* vpkuhum: pack 8+8 halfwords to their LOW bytes (modulo, no saturation). The
		 * old codegen was doubly wrong — it ignored vA (loaded only vb) and used the
		 * wrong op. PPC keeps PPC byte 2i+1 of each halfword = the ODD byte lane in
		 * natural order, so on the REV32.16B-normalized inputs that is UZP2.16B
		 * (odd-lane deinterleave; vA -> result high half). Same ev_mixed normalize as
		 * emit_vmrg. (vpkuwum/case 78 uses the dedicated two-source pack helper.) */
		case 14: emit_vmrg(jit, va, vb, vd, 0x4E005800); return true; /* vpkuhum UZP2.16B (ev_mixed-normalized) */
		case 78: emit_vpk_w2h(jit, va, vb, vd, 0x0E612800, 0x4E612800); return true; /* vpkuwum word->halfword modulo: XTN.4H/XTN2.8H (non-saturating narrow) */
		/* All 6 saturating pack forms with hardware FPSR.QC sticky VSCR[SAT]
		 * (and exact software SAT rollback under NS_JIT_ALTIVEC_SAT_QC=0). */
		case 398: emit_vpk_h2b_sat(jit, va, vb, vd, 0x0E214800u, 0x4E214800u, true);  return true; /* vpkshss SQXTN */
		case 270: emit_vpk_h2b_sat(jit, va, vb, vd, 0x2E212800u, 0x6E212800u, false); return true; /* vpkshus SQXTUN */
		case 142: emit_vpk_h2b_sat(jit, va, vb, vd, 0x2E214800u, 0x6E214800u, false); return true; /* vpkuhus UQXTN */
		case 462: emit_vpk_w2h_sat(jit, va, vb, vd, 0x0E614800u, 0x4E614800u, true);  return true; /* vpkswss SQXTN */
		case 334: emit_vpk_w2h_sat(jit, va, vb, vd, 0x2E612800u, 0x6E612800u, false); return true; /* vpkswus SQXTUN */
		case 206: emit_vpk_w2h_sat(jit, va, vb, vd, 0x2E614800u, 0x6E614800u, false); return true; /* vpkuwus UQXTN */
		/* DEAD CODE (2026-07-07 audit): these XOs are NOT the real vupk*s* opcodes.
		 * REMOVED (#202, 2026-07-10): dead cases XO 814/878/942/1006. The REAL vupk{h,l}s{b,h}
		 * architectural XOs are 526/590/654/718 (ppc-decode.cpp) -- a real vupkhsb decodes to
		 * vxo=526, which has NO case here and correctly falls through to the interpreter
		 * (verified interp==JIT by the real-XO vectors av_vupk{h,l}s{b,h} in
		 * gen-altivec-vectors.py). No primary-4 op uses 814/878/942/1006 (confirmed by the full
		 * cross-check sweep against the decode table), so these cases were unreachable by real
		 * code; the SXTL-without-normalize they emitted would have been WRONG if ever reached.
		 * Deleting them is behaviour-neutral (test-jit stays 100). The run.sh altivec-dead-xo
		 * guard now rejects any re-introduced case at a non-decodable XO. See issue #202. */
		/* Whole-vector 128-bit shifts vsl/vsr/vslo/vsro (Wave 2 Lead 8B, #36 census #394).
		 * Native NEON lowering integrated with VR RA (V8..V31); NS_JIT_ALTIVEC_SHIFT_128=0
		 * rolls back to the interpreter bridge. */
		case 452:  if (!jit_altivec_shift_128_enabled()) return false; emit_vsl_vsr(jit, va, vb, vd, false);  return true; /* vsl  */
		case 708:  if (!jit_altivec_shift_128_enabled()) return false; emit_vsl_vsr(jit, va, vb, vd, true);   return true; /* vsr  */
		case 1036: if (!jit_altivec_shift_128_enabled()) return false; emit_vslo_vsro(jit, va, vb, vd, false); return true; /* vslo */
		case 1100: if (!jit_altivec_shift_128_enabled()) return false; emit_vslo_vsro(jit, va, vb, vd, true);  return true; /* vsro */
		/* mtvscr/mfvscr -- interp fallback (#1260, 2026-09-10). PREVIOUSLY BROKEN AND
		 * SILENTLY SO: mtvscr was compiled to a NOP and mfvscr to a constant zero, so
		 * every JIT-compiled VSCR access DISCARDED the write and FABRICATED the read.
		 * The OS saves and restores VSCR across context switches (the ROM's VR-context
		 * path does exactly that), so a JIT-compiled save read 0 and a JIT-compiled
		 * restore wrote nothing: VSCR was destroyed on every switch through JIT code,
		 * and mfvscr returning a plausible-looking 0 meant nothing ever reported an
		 * error. The interpreter has always modelled VSCR correctly
		 * (execute_mfvscr/execute_mtvscr in ppc-execute.cpp, backed by regs().vscr), so
		 * the fix is to stop hand-emitting and let the block end here -- the same
		 * interp-fallback idiom as vsl/vslo/vsro above. VSCR access is rare (context
		 * switch boundaries), so ending a block costs nothing measurable.
		 *
		 * ⚠ SCOPE, so this is not read as "VSCR is now correct": this restores the
		 * REGISTER's contents across save/restore. It does NOT make VSCR[SAT] accurate
		 * under the JIT -- the NEON emitters for saturating vector ops do not set SAT
		 * (grep: this file mentions vscr only here), whereas the interpreter does
		 * (vscr().set_sat(1) throughout ppc-execute.cpp). A guest reading SAT after
		 * JIT-executed saturating arithmetic can still see it stale-low. Same for
		 * VSCR[NJ] and denormal behaviour. Those are separate defects; see #1260. */
		case 1604: return false; /* mtvscr -- interp fallback */
		case 1540: return false; /* mfvscr -- interp fallback */
		case 782: /* vpkpx — pack 4+4 words to 8 1-5-5-5 pixels (ev_mixed-aware, 2026-06-07) */
			emit_vpkpx(jit, va, vb, vd); return true;
		case 846: /* vupkhpx — unpack high 4 pixels (1-5-5-5 expand, 2026-06-07) */
			emit_vupkpx(jit, vb, vd, false); return true;
		case 974: /* vupklpx — unpack low 4 pixels (1-5-5-5 expand, 2026-06-07) */
			emit_vupkpx(jit, vb, vd, true); return true;
		/* (the bogus case 1038 — not a real pixel XO — was removed; falls to interp.) */
		/* Horizontal sums: all 5 forms lower natively via NEON with exact sticky
		 * VSCR[SAT] (hardware FPSR.QC on vsum4{u,s}bs/vsum4shs/vsum2sws; 64-bit
		 * GPR accumulation on vsumsws). */
		case 1544: emit_vsum4bs(jit, va, vb, vd, false); return true; /* vsum4ubs */
		case 1800: emit_vsum4bs(jit, va, vb, vd, true);  return true; /* vsum4sbs */
		case 1608: emit_vsum4shs(jit, va, vb, vd); return true;
		case 1672: emit_vsum2sws(jit, va, vb, vd); return true;
		case 1928: emit_vsumsws(jit, va, vb, vd); return true;
		/* (dead cases 1356/1420 removed: not real XOs; vslo=1036/vsro=1100 above.) */
		default: break;
		}
		if (skip_vao[vao]) return false;
		switch (vao) {
		case 46: emit_vfp_fused(jit, va, vb, vc, vd, false); return true; /* vmaddfp */
		case 47: emit_vfp_fused(jit, va, vb, vc, vd, true); return true; /* vnmsubfp */
		case 43: { /* vperm vd,va,vb,vc -- ev_mixed-aware permute (approach-B, matches emit_vmrg).
		          * result_byte[i] = (vA||vB)[vC[i]&0x1F] (vA||vB = 32-byte BIG-ENDIAN concat).
		          * VRs load ev_mixed (bytes reversed within each word == REV32.16B vs PPC order),
		          * so REV32.16B all three inputs -> NEON lane k = PPC byte k: the table {v0,v1}
		          * then indexes exactly as vA||vB and v2 lane m = PPC vC[m]. AND the index with
		          * 0x1F (PPC masks; NEON 2-reg TBL returns 0 for index>=32 -- without the mask a
		          * vC byte with bit5/6/7 set wrongly yields 0). TBL, then REV32.16B back. */
			int hA = ra_vr_load_or(jit, va, 0);
			int hB = ra_vr_load_or(jit, vb, 1, ra_vec_pin_bit(hA));
			int hC = ra_vr_load_or(jit, vc, 2, ra_vec_pin_bit(hA) | ra_vec_pin_bit(hB));
			int hD = ra_vr_store_or(jit, vd, 0, ra_vec_pin_bit(hA) | ra_vec_pin_bit(hB) | ra_vec_pin_bit(hC));
			emit32(jit, 0x6E200800u | ((uint32_t)hA << 5) | 0u);  /* REV32.16B v0, hA (vA -> PPC byte order) */
			emit32(jit, 0x6E200800u | ((uint32_t)hB << 5) | 1u);  /* REV32.16B v1, hB (vB -> PPC byte order) */
			emit32(jit, 0x6E200800u | ((uint32_t)hC << 5) | 2u);  /* REV32.16B v2, hC (vC -> PPC byte order) */
			emit32(jit, 0x4F00E400u | (0x1fu << 5) | 3u);         /* MOVI v3.16B, #0x1F (index mask) */
			emit32(jit, 0x4E201C00u | (3u << 16) | (2u << 5) | 2u);  /* AND v2.16B, v2.16B, v3.16B */
			emit32(jit, 0x4E002000u | (2u << 16) | (0u << 5) | 0u);  /* TBL v0.16B, {v0.16B,v1.16B}, v2.16B */
			emit32(jit, 0x6E200800u | (0u << 5) | (uint32_t)hD);  /* REV32.16B hD, v0 (result back to ev_mixed) */
			ra_vr_commit_or(jit, hD, vd); return true;
		}
		case 42: { /* vsel: vD = (vC & vB) | (vA & ~vC).
		            * Select BSL/BIT/BIF directly on allocated hA/hB/hC/hD to avoid
		            * clobbering any live source slot when vd aliases va, vb, or vc. */
			int hA = ra_vr_load_or(jit, va, 0);
			int hB = ra_vr_load_or(jit, vb, 1, ra_vec_pin_bit(hA));
			int hC = ra_vr_load_or(jit, vc, 2, ra_vec_pin_bit(hA) | ra_vec_pin_bit(hB));
			int hD = ra_vr_store_or(jit, vd, 2, ra_vec_pin_bit(hA) | ra_vec_pin_bit(hB) | ra_vec_pin_bit(hC));
			if (hD == hC) {
				emit32(jit, 0x6E601C00u | ((uint32_t)hA << 16) | ((uint32_t)hB << 5) | (uint32_t)hD); /* BSL hD, hB, hA */
			} else if (hD == hA) {
				emit32(jit, 0x6EA01C00u | ((uint32_t)hC << 16) | ((uint32_t)hB << 5) | (uint32_t)hD); /* BIT hD, hB, hC */
			} else if (hD == hB) {
				emit32(jit, 0x6EE01C00u | ((uint32_t)hC << 16) | ((uint32_t)hA << 5) | (uint32_t)hD); /* BIF hD, hA, hC */
			} else {
				emit_mov_q(jit, hD, hC);
				emit32(jit, 0x6E601C00u | ((uint32_t)hA << 16) | ((uint32_t)hB << 5) | (uint32_t)hD); /* BSL hD, hB, hA */
			}
			ra_vr_commit_or(jit, hD, vd); return true;
		}
		case 38: emit_vmsumhm(jit, va, vb, vc, vd, false); return true; /* vmsumuhm: unsigned hword pair products + word addend, modulo */
		case 44: { /* vsldoi: byte extract from the concatenation vA || vB. */
			const uint32_t sh = (op >> 6) & 0xFu;
			int hA = ra_vr_load_or(jit, va, 0);
			int hB = ra_vr_load_or(jit, vb, 1, ra_vec_pin_bit(hA));
			int hD = ra_vr_store_or(jit, vd, 0, ra_vec_pin_bit(hA) | ra_vec_pin_bit(hB));
			if ((sh & 3u) == 0u) {
				/* Raw VR storage preserves word order (ev_mixed reverses bytes only
				 * within each 32-bit word), so word-aligned shifts need no REV32. */
				if (sh == 0u)
					emit_mov_q(jit, hD, hA);
				else
					emit32(jit, 0x6E000000u | ((uint32_t)hB << 16) | (sh << 11) | ((uint32_t)hA << 5) | (uint32_t)hD); /* EXT hD, hA, hB, #sh */
			} else {
				emit32(jit, 0x6E200800u | ((uint32_t)hA << 5) | 0u);  /* REV32.16B v0, hA */
				emit32(jit, 0x6E200800u | ((uint32_t)hB << 5) | 1u);  /* REV32.16B v1, hB */
				emit32(jit, 0x6E010000u | (sh << 11));                /* EXT v0.16B, v0.16B, v1.16B, #sh */
				emit32(jit, 0x6E200800u | (0u << 5) | (uint32_t)hD);  /* REV32.16B hD, v0 */
			}
			ra_vr_commit_or(jit, hD, vd);
			return true;
		}

		case 32: emit_vmhaddshs(jit, va, vb, vc, vd, false); return true; /* vmhaddshs */
		case 33: emit_vmhaddshs(jit, va, vb, vc, vd, true);  return true; /* vmhraddshs */
		case 34: { /* vmladduhm: (vA * vB + vC) mod 2^16 per halfword lane (no SAT) */
			int hA = ra_vr_load_or(jit, va, 0);
			int hB = ra_vr_load_or(jit, vb, 1, ra_vec_pin_bit(hA));
			int hC = ra_vr_load_or(jit, vc, 2, ra_vec_pin_bit(hA) | ra_vec_pin_bit(hB));
			int hD = ra_vr_store_or(jit, vd, 2, ra_vec_pin_bit(hA) | ra_vec_pin_bit(hB) | ra_vec_pin_bit(hC));
			if (hD == hC) {
				emit32(jit, 0x4E609400u | ((uint32_t)hB << 16) | ((uint32_t)hA << 5) | (uint32_t)hD); /* MLA hD.8H, hA.8H, hB.8H */
			} else if (hD != hA && hD != hB) {
				emit_mov_q(jit, hD, hC);
				emit32(jit, 0x4E609400u | ((uint32_t)hB << 16) | ((uint32_t)hA << 5) | (uint32_t)hD);
			} else {
				emit_mov_q(jit, 3, hC);
				emit32(jit, 0x4E609400u | ((uint32_t)hB << 16) | ((uint32_t)hA << 5) | 3u);
				emit_mov_q(jit, hD, 3);
			}
			ra_vr_commit_or(jit, hD, vd);
			return true;
		}
		case 40: emit_vmsumhm(jit, va, vb, vc, vd, true); return true; /* vmsumshm: signed hword pair products + word addend, modulo */
		case 41: emit_vmsumshs(jit, va, vb, vc, vd); return true; /* vmsumshs */
		case 36: case 37:
			return false; /* interp fallback (remaining byte vmsum variants) */
		default: return false;
		}
	}

	case 7: /* mulli rD,rA,SIMM */
	{	rd = PPC_RD(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
		int hA = ra_load(jit, ra);
		int hD = ra_store(jit, rd);
		if (jit_mulli_strength_enabled() && emit_mulli_strength_reduce(jit, hD, hA, (int32_t)simm))
			return true;
		emit_load_imm32(jit, RTMP0, (int32_t)simm);
		emit32(jit, 0x1B007C00 | (RTMP0 << 16) | (hA << 5) | hD); /* MUL Wd,Wn,Wm */
		return true;
	}

	case 13: /* addic. rD,rA,SIMM (sets XER[CA] + CR0) */
	{	rd = PPC_RD(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
		int hA = ra_load(jit, ra);
		int hD = ra_store(jit, rd);
		emit_adds_imm32(jit, hD, hA, (int32_t)simm);
		emit_finish_xer_ca_from_carry(jit, __builtin_expect(cr0w_enabled(), false));
		emit_update_cr0_from_nz(jit, false);
		return true;
	}

	case 35: /* lbzu rD,d(rA) */
	{	rd = PPC_RD(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
		int hA = ra_load(jit, ra);
		emit_add_imm32(jit, RTMP0, hA, (int32_t)simm);
		const bool defer_ra = jit_defer_pinned_update(ra);
		if (!defer_ra) { int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); /* update rA */ }
		if (jit_load_direct_dest_enabled() && !lazy_cr0_valid && !(defer_ra && rd == ra)) {
			int hD = ra_reserve_store(jit, rd);
			emit_guest_ldrb(jit, hD, RTMP0);
			ra_commit_store(jit, rd, hD);
			if (defer_ra) { int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); }
		} else {
			emit_guest_ldrb(jit, RTMP1, RTMP0);
			if (defer_ra) { int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); }
			int hD = ra_store(jit, rd); a64_mov_reg(jit.emit, hD, RTMP1);
		}
		return true;
	}

	case 39: /* stbu rS,d(rA) */
	{	rd = PPC_RS(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
		int hS = ra_load(jit, rd);
		/* A byte needs no REV, but still needs a source snapshot: RS=RA
		 * must store the old byte, not the low byte of the updated address. */
		a64_mov_reg(jit.emit, RTMP1, hS);
		int hA = ra_load(jit, ra);
		emit_add_imm32(jit, RTMP0, hA, (int32_t)simm);
		const bool defer_ra = jit_defer_pinned_update(ra);
		if (!defer_ra) { int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); /* update rA */ }
		emit_guest_strb(jit, RTMP1, RTMP0);
		if (defer_ra) { int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); }
		emit_arena_stlog(jit, 1, RTMP1, 0);  /* L3: same preserved byte as the STRB */
		return true;
	}

	case 41: /* lhzu rD,d(rA) */
	{	rd = PPC_RD(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
		int hA = ra_load(jit, ra);
		emit_add_imm32(jit, RTMP0, hA, (int32_t)simm);
		const bool defer_ra = jit_defer_pinned_update(ra);
		if (!defer_ra) { int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); /* update rA */ }
		if (jit_load_direct_dest_enabled() && !lazy_cr0_valid && !(defer_ra && rd == ra)) {
			int hD = ra_reserve_store(jit, rd);
			emit_guest_ldrh_rev(jit, hD, RTMP0);
			ra_commit_store(jit, rd, hD);
			if (defer_ra) { int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); }
		} else {
			emit_guest_ldrh_rev(jit, RTMP1, RTMP0);
			if (defer_ra) { int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); }
			int hD = ra_store(jit, rd); a64_mov_reg(jit.emit, hD, RTMP1);
		}
		return true;
	}

	case 43: /* lhau rD,d(rA) */
	{	rd = PPC_RD(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
		int hA = ra_load(jit, ra);
		emit_add_imm32(jit, RTMP0, hA, (int32_t)simm);
		const bool defer_ra = jit_defer_pinned_update(ra);
		if (!defer_ra) { int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); /* update rA */ }
		emit_guest_ldrh_rev(jit, RTMP1, RTMP0);
		if (defer_ra) { int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); }
		emit_signed_halfword_result(jit, rd, jit_signed_update_direct() && !lazy_cr0_valid);
		return true;
	}

	case 45: /* sthu rS,d(rA) */
	{	rd = PPC_RS(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
		int hS = ra_load(jit, rd);
		emit32(jit, 0x5AC00400 | (hS << 5) | RTMP1); /* REV16 W1, W(hS) */
		int hA = ra_load(jit, ra);
		emit_add_imm32(jit, RTMP0, hA, (int32_t)simm);
		const bool defer_ra = jit_defer_pinned_update(ra);
		if (!defer_ra) { int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); /* update rA */ }
		emit_guest_strh(jit, RTMP1, RTMP0);
		if (defer_ra) { int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); }
		emit_arena_stlog(jit, 2, RTMP1, 2);  /* L3: half store (sthu), un-REV16 RTMP1 */
		return true;
	}

	case 49: /* lfsu frD,d(rA) — FP RA zero-copy (P5b follow-up) */
	{	rd = PPC_RD(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
		int hA = ra_load(jit, ra);
		emit_add_imm32(jit, RTMP0, hA, (int32_t)simm);
		const bool defer_ra = jit_defer_pinned_update(ra);
		if (!defer_ra) { int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); /* update rA */ }
		emit_guest_ldr_w_rev(jit, RTMP1, RTMP0);
		if (defer_ra) { int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); }
		int hD = ra_fp_store(jit, rd);
		emit_fp_load_single_convert(jit, hD);
		jit_fpr_f32_mark(rd);
		return true;
	}

	case 51: /* lfdu frD,d(rA) — FP RA zero-copy */
	{	rd = PPC_RD(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
		int hA = ra_load(jit, ra);
		emit_add_imm32(jit, RTMP0, hA, (int32_t)simm);
		const bool defer_ra = jit_defer_pinned_update(ra);
		if (!defer_ra) { int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); /* update rA */ }
		emit_guest_ldr_x_rev(jit, RTMP1, RTMP0);
		if (defer_ra) { int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); }
		int hD = ra_fp_store(jit, rd);
		emit32(jit, 0x9E670000 | (RTMP1 << 5) | hD); /* FMOV D(hD), X1 */
		jit_fpr_f32_clear(rd);
		emit_fptb_native_note(jit, op, pc, true, -1);   /* #1937 NS_FP_TBSTORE_WATCH */
		return true;
	}

	case 53: /* stfsu frS,d(rA) — FP RA zero-copy */
	{	rd = PPC_RS(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
		int hS = ra_fp_load(jit, rd);
		emit_fp_store_single_convert(jit, hS);
		emit32(jit, 0x5AC00800 | (RTMP1 << 5) | RTMP1); /* REV */
		int hA = ra_load(jit, ra);
		emit_add_imm32(jit, RTMP0, hA, (int32_t)simm);
		const bool defer_ra = jit_defer_pinned_update(ra);
		if (!defer_ra) { int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); /* update rA */ }
		emit_guest_str_w(jit, RTMP1, RTMP0);
		if (defer_ra) { int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); }
		return true;
	}

	case 55: /* stfdu frS,d(rA) — FP RA zero-copy */
	{	rd = PPC_RS(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
		int hS = ra_fp_load(jit, rd);
		emit32(jit, 0x9E660000 | (hS << 5) | RTMP1); /* FMOV X1, D(hS) */
		emit32(jit, 0xDAC00C00 | (RTMP1 << 5) | RTMP1); /* REV X1 */
		int hA = ra_load(jit, ra);
		emit_add_imm32(jit, RTMP0, hA, (int32_t)simm);
		const bool defer_ra = jit_defer_pinned_update(ra);
		if (!defer_ra) { int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); /* update rA */ }
		emit_guest_str_x(jit, RTMP1, RTMP0);
		if (defer_ra) { int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0); }
		emit_fptb_native_note(jit, op, pc, false, -1);   /* #1937 NS_FP_TBSTORE_WATCH */
		return true;
	}

	case 46: /* lmw rD,d(rA) — load multiple words */
	{
		rd = PPC_RD(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
#if !defined(PPC_JIT_STANDALONE_HARNESS)
		const uint32_t width = (32u - rd) * 4u;
		const bool multi_try = rd <= 30 && s_xl_jit_emit && ns_xl_fast_hit_enabled() &&
		                       ns_jit_multi_xlate_fast_enabled();
		if (multi_try && lazy_cr0_valid) {
			/* emit_materialize_cr0 clobbers RTMP0, so materialize before computing EA
			 * if any destination register in rd..31 currently holds lazy_cr0_reg. */
			for (uint32_t r = rd; r < 32; r++) {
				int hR = ra_ppc_to_host[r];
				if (hR >= 0 && hR == lazy_cr0_reg) {
					emit_materialize_cr0(jit);
					break;
				}
			}
		}
#endif
		if (ra == 0) {
			emit_load_imm32(jit, RTMP0, (int32_t)simm);
		} else {
			int hA = ra_load(jit, ra);
			emit_add_imm32(jit, RTMP0, hA, (int32_t)simm);
		}
		emit_stage6_edp_transfer_preflight(jit, RTMP0, (32 - rd) * 4u);
#if !defined(PPC_JIT_STANDALONE_HARNESS)
		if (multi_try) {
			/* Shared observer/policy gate (#3493): fall back to per-word loop when any
			 * opt-in observer or non-default lane is armed; Stage 6 EDP stays allowed here
			 * because emit_stage6_edp_transfer_preflight already ran atomically above. */
			const bool lanes = jit_xlate_multi_lanes_refused(false);
			if (!ns_xl_overlay_forced_slow(RTMP0, width) && !lanes) {
				const bool straddle_on = jit_xlate_straddle_enabled();
				XlFastHitSite fh = {};
				emit_xlate_fast_hit(jit, RTMP0, width, false, fh, NULL, straddle_on);
				uint32_t *fast_path = jit.emit.code_ptr;
				for (int i = 0; i < 2; ++i)
					if (fh.to_done[i])
						*fh.to_done[i] = 0x14000000u | ((uint32_t)(fast_path - fh.to_done[i]) & 0x03ffffffu);
				/* ADD X10, X10, W0, UXTW: single host base for [EA, EA + width). */
				emit32(jit, 0x8B204000u | ((uint32_t)RTMP0 << 16) | (RSHADOW_BASE << 5) | RSHADOW_BASE);
				for (uint32_t r = rd; r < 32; r++) {
					jit_mmio_site_pc_note(jit.emit.code_ptr);
					a64_ldr_w_imm(jit.emit, RTMP1, RSHADOW_BASE, (r - rd) * 4u);
					emit32(jit, 0x5AC00800u | (RTMP1 << 5) | RTMP1); /* REV W1, W1 */
					int hR = ra_ppc_to_host[r];
					if (hR >= 0) a64_mov_reg(jit.emit, hR, RTMP1);
					else a64_str_w_imm(jit.emit, RTMP1, RSTATE, PPCR_GPR(r));
				}
				uint32_t *fast_done = jit.emit.code_ptr; emit32(jit, 0x14000000u); /* B done */
				uint32_t *straddle_done = NULL;
				uint32_t *straddle_keep_beq = NULL;
				if (straddle_on) {
					uint32_t *straddle_helper = jit.emit.code_ptr;
					for (int sb = 0; sb < 2; ++sb)
						if (fh.to_straddle[sb])
							*fh.to_straddle[sb] |= (((uint32_t)(straddle_helper - fh.to_straddle[sb])) & 0x7ffffu) << 5;
					a64_movz(jit.emit, RSHADOW_TMP, (uint16_t)(rd & 31u), 0);
					emit_xl_multi_straddle_call(jit);
					emit32(jit, 0x71000800u | ((uint32_t)RSHADOW_TMP << 5) | 31u); /* CMP W11, #2 */
					straddle_keep_beq = jit.emit.code_ptr;
					emit32(jit, 0x54000000u); /* B.EQ keep_from_miss */
					uint32_t *straddle_slow = jit.emit.code_ptr;
					emit32(jit, 0x35000000u | RSHADOW_TMP); /* CBNZ W11, slow_exit */
					if (__builtin_expect(s_xl_straddle_mutant != XL_STRADDLE_MUT_DROP_RA_SYNC, 1)) {
						for (uint32_t r = rd; r < 32; r++) {
							int hR = ra_ppc_to_host[r];
							if (hR >= 0)
								a64_ldr_w_imm(jit.emit, hR, RSTATE, PPCR_GPR(r));
						}
					}
					emit32(jit, 0xD51B4200u | RSHADOW_NZCV); /* MSR NZCV, X9 */
					straddle_done = jit.emit.code_ptr;
					emit32(jit, 0x14000000u); /* B done */
					uint32_t *straddle_slow_lbl = jit.emit.code_ptr;
					*straddle_slow |= (((uint32_t)(straddle_slow_lbl - straddle_slow)) & 0x7ffffu) << 5;
					emit_xl_inline_slow_exit_body(jit);
					++s_xl_straddle_lmw_sites;
				}
				uint32_t *keep_from_miss = jit.emit.code_ptr;
				emit32(jit, 0xD51B4200u | RSHADOW_NZCV); /* MSR NZCV, X9 (restore before fallback) */
				if (straddle_keep_beq)
					*straddle_keep_beq |= (((uint32_t)(keep_from_miss - straddle_keep_beq)) & 0x7ffffu) << 5;
				uint32_t *keep = jit.emit.code_ptr;
				if (fh.to_keep[0])
					*fh.to_keep[0] |= (((uint32_t)(keep - fh.to_keep[0])) & 0x3fffu) << 5;
				if (fh.to_keep[1])
					*fh.to_keep[1] |= (((uint32_t)(keep - fh.to_keep[1])) & 0x7ffffu) << 5;
				for (int kb = 0; kb < 2; ++kb)
					if (fh.keep_beq[kb])
						*fh.keep_beq[kb] |= (((uint32_t)(keep_from_miss - fh.keep_beq[kb])) & 0x7ffffu) << 5;
				for (uint32_t r = rd; r < 32; r++) {
					emit_guest_ldr_w_rev(jit, RTMP1, RTMP0);
					int hR = ra_ppc_to_host[r];
					if (hR >= 0)
						a64_mov_reg(jit.emit, hR, RTMP1);
					else
						a64_str_w_imm(jit.emit, RTMP1, RSTATE, PPCR_GPR(r));
					if (r < 31) emit32(jit, 0x11001000u | (RTMP0 << 5) | RTMP0); /* ADD W0, W0, #4 */
				}
				uint32_t *done = jit.emit.code_ptr;
				*fast_done = 0x14000000u | ((uint32_t)(done - fast_done) & 0x03ffffffu);
				if (straddle_done)
					*straddle_done = 0x14000000u | ((uint32_t)(done - straddle_done) & 0x03ffffffu);
				for (uint32_t r = rd; r < 32; r++) {
					int hR = ra_ppc_to_host[r];
					if (hR >= 0) {
						ra_mark_dirty(hR);
						gs_r24_note_store((int)r, hR);
					}
				}
				if (s_lr_shadow_ppc >= (int)rd)
					s_lr_shadow_ppc = -1;
				++s_xl_multi_lmw_sites;
				s_xl_multi_words_saved += (uint64_t)(31u - rd);
				return true;
			}
			++s_xl_multi_refused;
		}
#endif
		/* #1951: under s_xl_jit_emit without multi_try, mirror keep: (preallocated
		 * ra_ppc_to_host[r] only; never call ra_store/ra_evict mid-loop) so an
		 * invalid-form lmw with rA >= rd that faults mid-loop cannot evict and
		 * clobber RSTATE.gpr[rA] before slow_exit replays lmw. */
#if !defined(PPC_JIT_STANDALONE_HARNESS)
		if (s_xl_jit_emit) {
			for (uint32_t r = rd; r < 32; r++) {
				emit_guest_ldr_w_rev(jit, RTMP1, RTMP0); /* LDR Wt, [Xn] + REV */
				int hR = ra_ppc_to_host[r];
				if (hR >= 0)
					a64_mov_reg(jit.emit, hR, RTMP1);
				else
					a64_str_w_imm(jit.emit, RTMP1, RSTATE, PPCR_GPR(r));
				if (r < 31) emit32(jit, 0x11001000 | (RTMP0 << 5) | RTMP0); /* ADD Wn, Wn, #4 */
			}
			for (uint32_t r = rd; r < 32; r++) {
				int hR = ra_ppc_to_host[r];
				if (hR >= 0) {
					ra_mark_dirty(hR);
					gs_r24_note_store((int)r, hR);
				}
			}
			if (s_lr_shadow_ppc >= (int)rd)
				s_lr_shadow_ppc = -1;
		} else
#endif
		{
			for (uint32_t r = rd; r < 32; r++) {
				emit_guest_ldr_w_rev(jit, RTMP1, RTMP0); /* LDR Wt, [Xn] + REV */
				int hR = ra_store(jit, r);
				a64_mov_reg(jit.emit, hR, RTMP1);
				if (r < 31) emit32(jit, 0x11001000 | (RTMP0 << 5) | RTMP0); /* ADD Wn, Wn, #4 */
			}
		}
		return true;
	}

	case 47: /* stmw rS,d(rA) — store multiple words */
	{
		rd = PPC_RS(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
		if (ra == 0) {
			emit_load_imm32(jit, RTMP0, (int32_t)simm);
		} else {
			int hA = ra_load(jit, ra);
			emit_add_imm32(jit, RTMP0, hA, (int32_t)simm);
		}
		emit_stage6_edp_transfer_preflight(jit, RTMP0, (32 - rd) * 4u);
#if !defined(PPC_JIT_STANDALONE_HARNESS)
		const uint32_t width = (32u - rd) * 4u;
		if (rd <= 30 && s_xl_jit_emit && ns_xl_fast_hit_enabled() &&
		    ns_jit_multi_xlate_fast_enabled()) {
			const bool lanes = jit_xlate_multi_lanes_refused(true);
			if (!ns_xl_overlay_forced_slow(RTMP0, width) && !lanes) {
				const bool straddle_on = jit_xlate_straddle_enabled();
				XlFastHitSite fh = {};
				emit_xlate_fast_hit(jit, RTMP0, width, true, fh, NULL, straddle_on);
				uint32_t *fast_path = jit.emit.code_ptr;
				for (int i = 0; i < 2; ++i)
					if (fh.to_done[i])
						*fh.to_done[i] = 0x14000000u | ((uint32_t)(fast_path - fh.to_done[i]) & 0x03ffffffu);
				/* ADD X10, X10, W0, UXTW: single host base for [EA, EA + width). */
				emit32(jit, 0x8B204000u | ((uint32_t)RTMP0 << 16) | (RSHADOW_BASE << 5) | RSHADOW_BASE);
				for (uint32_t r = rd; r < 32; r++) {
					int hR = ra_ppc_to_host[r];
					if (hR >= 0) {
						emit32(jit, 0x5AC00800u | (hR << 5) | RTMP1); /* REV W1, W(hR) */
					} else {
						a64_ldr_w_imm(jit.emit, RTMP1, RSTATE, PPCR_GPR(r));
						emit32(jit, 0x5AC00800u | (RTMP1 << 5) | RTMP1); /* REV W1, W1 */
					}
					jit_mmio_site_pc_note(jit.emit.code_ptr);
					a64_str_w_imm(jit.emit, RTMP1, RSHADOW_BASE, (r - rd) * 4u);
				}
				uint32_t *fast_done = jit.emit.code_ptr; emit32(jit, 0x14000000u); /* B done */
				uint32_t *straddle_done = NULL;
				uint32_t *straddle_keep_beq = NULL;
				if (straddle_on) {
					uint32_t *straddle_helper = jit.emit.code_ptr;
					for (int sb = 0; sb < 2; ++sb)
						if (fh.to_straddle[sb])
							*fh.to_straddle[sb] |= (((uint32_t)(straddle_helper - fh.to_straddle[sb])) & 0x7ffffu) << 5;
					if (__builtin_expect(s_xl_straddle_mutant != XL_STRADDLE_MUT_DROP_RA_SYNC, 1)) {
						for (uint32_t r = rd; r < 32; r++) {
							int hR = ra_ppc_to_host[r];
							if (hR >= 0)
								a64_str_w_imm(jit.emit, hR, RSTATE, PPCR_GPR(r));
						}
					}
					a64_movz(jit.emit, RSHADOW_TMP, (uint16_t)((rd & 31u) | 0x20u), 0);
					emit_xl_multi_straddle_call(jit);
					emit32(jit, 0x71000800u | ((uint32_t)RSHADOW_TMP << 5) | 31u); /* CMP W11, #2 */
					straddle_keep_beq = jit.emit.code_ptr;
					emit32(jit, 0x54000000u); /* B.EQ keep_from_miss */
					uint32_t *straddle_slow = jit.emit.code_ptr;
					emit32(jit, 0x35000000u | RSHADOW_TMP); /* CBNZ W11, slow_exit */
					emit32(jit, 0xD51B4200u | RSHADOW_NZCV); /* MSR NZCV, X9 */
					straddle_done = jit.emit.code_ptr;
					emit32(jit, 0x14000000u); /* B done */
					uint32_t *straddle_slow_lbl = jit.emit.code_ptr;
					*straddle_slow |= (((uint32_t)(straddle_slow_lbl - straddle_slow)) & 0x7ffffu) << 5;
					emit_xl_inline_slow_exit_body(jit);
					++s_xl_straddle_stmw_sites;
				}
				uint32_t *keep_from_miss = jit.emit.code_ptr;
				emit32(jit, 0xD51B4200u | RSHADOW_NZCV); /* MSR NZCV, X9 (restore before fallback) */
				if (straddle_keep_beq)
					*straddle_keep_beq |= (((uint32_t)(keep_from_miss - straddle_keep_beq)) & 0x7ffffu) << 5;
				uint32_t *keep = jit.emit.code_ptr;
				if (fh.to_keep[0])
					*fh.to_keep[0] |= (((uint32_t)(keep - fh.to_keep[0])) & 0x3fffu) << 5;
				if (fh.to_keep[1])
					*fh.to_keep[1] |= (((uint32_t)(keep - fh.to_keep[1])) & 0x7ffffu) << 5;
				for (int kb = 0; kb < 2; ++kb)
					if (fh.keep_beq[kb])
						*fh.keep_beq[kb] |= (((uint32_t)(keep_from_miss - fh.keep_beq[kb])) & 0x7ffffu) << 5;
				for (uint32_t r = rd; r < 32; r++) {
					int hR = ra_ppc_to_host[r];
					if (hR >= 0) {
						emit32(jit, 0x5AC00800u | (hR << 5) | RTMP1); /* REV W1, W(hR) */
					} else {
						a64_ldr_w_imm(jit.emit, RTMP1, RSTATE, PPCR_GPR(r));
						emit32(jit, 0x5AC00800u | (RTMP1 << 5) | RTMP1); /* REV W1, W1 */
					}
					emit_guest_str_w(jit, RTMP1, RTMP0);
					if (r < 31) emit32(jit, 0x11001000u | (RTMP0 << 5) | RTMP0); /* ADD W0, W0, #4 */
				}
				uint32_t *done = jit.emit.code_ptr;
				*fast_done = 0x14000000u | ((uint32_t)(done - fast_done) & 0x03ffffffu);
				if (straddle_done)
					*straddle_done = 0x14000000u | ((uint32_t)(done - straddle_done) & 0x03ffffffu);
				++s_xl_multi_stmw_sites;
				s_xl_multi_words_saved += (uint64_t)(31u - rd);
				return true;
			}
			++s_xl_multi_refused;
		}
#endif
		for (uint32_t r = rd; r < 32; r++) {
			int hR = ra_load(jit, r);
			emit32(jit, 0x5AC00800 | (hR << 5) | RTMP1); /* REV W1, W(hR) */
			emit_guest_str_w(jit, RTMP1, RTMP0); /* STR Wt, [Xn] */
			if (r < 31) emit32(jit, 0x11001000 | (RTMP0 << 5) | RTMP0); /* ADD +4 */
		}
		return true;
	}

	/* FP memory (D-form) — FPR side via the FP RA (P5b); EA/memory logic unchanged.
	 * Loads write the cached hD directly; stores read the cached hS and use V0/S0 as
	 * FP scratch for the single conversion so the cached value is never clobbered. */
	case 48: /* lfs frD,d(rA) — load float single */
	{	rd = PPC_RD(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
		if (ra == 0) {
			emit_load_imm32(jit, RTMP0, (int32_t)simm);
		} else {
			int hA = ra_load(jit, ra);
			emit_add_imm32(jit, RTMP0, hA, (int32_t)simm);
		}
		emit_guest_ldr_w_rev(jit, RTMP1, RTMP0); /* LDR Wt, [Xn] + REV Wd */
		int hD = ra_fp_store(jit, rd);
		emit_fp_load_single_convert(jit, hD);
		jit_fpr_f32_mark(rd);
		return true; }

	case 50: /* lfd frD,d(rA) — load float double */
	{	rd = PPC_RD(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
		if (ra == 0) {
			emit_load_imm32(jit, RTMP0, (int32_t)simm);
		} else {
			int hA = ra_load(jit, ra);
			emit_add_imm32(jit, RTMP0, hA, (int32_t)simm);
		}
		emit_guest_ldr_x_rev(jit, RTMP1, RTMP0); /* LDR Xt, [Xn] + REV Xd */
		int hD = ra_fp_store(jit, rd);
		emit32(jit, 0x9E670000 | (RTMP1 << 5) | hD); /* FMOV D(hD), Xn */
		jit_fpr_f32_clear(rd);
		emit_fptb_native_note(jit, op, pc, true, -1);   /* #1937 NS_FP_TBSTORE_WATCH */
		return true; }

	case 52: /* stfs frS,d(rA) — store float single */
	{	rd = PPC_RS(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
		int hS = ra_fp_load(jit, rd);
		emit_fp_store_single_convert(jit, hS);
		emit32(jit, 0x5AC00800 | (RTMP1 << 5) | RTMP1); /* REV */
		if (ra == 0) {
			emit_load_imm32(jit, RTMP0, (int32_t)simm);
		} else {
			int hA = ra_load(jit, ra);
			emit_add_imm32(jit, RTMP0, hA, (int32_t)simm);
		}
		emit_guest_str_w(jit, RTMP1, RTMP0); /* STR Wt, [Xn] */
		return true; }

	case 54: /* stfd frS,d(rA) — store float double */
	{	rd = PPC_RS(op); ra = PPC_RA(op); simm = PPC_SIMM(op);
		int hS = ra_fp_load(jit, rd);
		emit32(jit, 0x9E660000 | (hS << 5) | RTMP1); /* FMOV Xn, D(hS) */
		emit32(jit, 0xDAC00C00 | (RTMP1 << 5) | RTMP1); /* REV Xd, Xn */
		if (ra == 0) {
			emit_load_imm32(jit, RTMP0, (int32_t)simm);
		} else {
			int hA = ra_load(jit, ra);
			emit_add_imm32(jit, RTMP0, hA, (int32_t)simm);
		}
		emit_guest_str_x(jit, RTMP1, RTMP0); /* STR Xt, [Xn] (64-bit) */
		emit_fptb_native_note(jit, op, pc, false, -1);   /* #1937 NS_FP_TBSTORE_WATCH */
		return true; }

	case 63: /* double-precision FP ops */
	{
		uint32_t xo10 = (op >> 1) & 0x3FF;
		uint32_t xo5 = (op >> 1) & 0x1F;
		/* FPSCR/CR1 correctness boundary (#889). This conservatively adapts Rui
		 * Carmo's GPLv2-or-later delegation audits in rcarmo/macemu-jit,
		 * SheepShaver/src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit.cpp:
		 * https://github.com/rcarmo/macemu-jit/commit/f4c2184432920ee3def8f0ee5f09cbc94a11c90b
		 * https://github.com/rcarmo/macemu-jit/commit/c76712abb9ae866871668738a233c4a249334831
		 * https://github.com/rcarmo/macemu-jit/commit/2912bb3782f29560e897605d9efd726abd86e359
		 *
		 * Local adaptation uses NewSheep's corrected XO mapping and extends the
		 * boundary to comparisons, both word conversions, and every implemented
		 * FPSCR-producing estimate. Returning false emits the existing terminating
		 * one-instruction interpreter bridge: lazy CR and all dirty FP-RA slots are
		 * flushed before the call, and the block exits afterward. That ownership
		 * rule prevents the interpreter from reading stale FPRs or having its FPSCR,
		 * CR1, or destination result overwritten by cached JIT state. */
		if (op & 1)
			return false; /* every valid Rc/dot form records CR1 */
		switch (xo10) {
#if defined(PPC_ENABLE_FPU_EXCEPTIONS) && PPC_ENABLE_FPU_EXCEPTIONS
		case 0:   /* fcmpu: updates FPSCR[FPCC] and invalid summaries */
		case 32:  /* fcmpo: updates FPSCR[FPCC] and invalid summaries */
		case 12:  /* frsp: updates FPRF and exception summaries */
		case 14:  /* fctiw: updates conversion exception summaries */
		case 15:  /* fctiwz: updates conversion exception summaries */
#endif
		case 22:  /* fsqrt: absent from the emulated 750 decoder; preserve invalid-op behavior */
		case 64:  /* mcrfs: pre-clear copy plus post-clear derived summaries */
			return false;
		case 583: /* mffs */
		case 134: /* mtfsfi */
		case 70:  /* mtfsb0 */
		case 38:  /* mtfsb1 */
		case 711: /* mtfsf */
			if (!jit_native_fpscr_ops_enabled())
				return false;
			break;
		default:
			break;
		}
#if defined(PPC_ENABLE_FPU_EXCEPTIONS) && PPC_ENABLE_FPU_EXCEPTIONS
		if (xo5 == 18 || xo5 == 20 || xo5 == 21 || xo5 == 22 || xo5 == 25 ||
		    xo5 == 26 || xo5 == 28 || xo5 == 29 || xo5 == 30 || xo5 == 31)
			return false; /* arithmetic/frsqrte update FPSCR; fsqrt stays model-illegal */
#else
		if (xo5 == 22 || xo5 == 26)
			return false; /* fsqrt is model-illegal; frsqrte stays bridged */
#endif
		uint32_t frd = PPC_RD(op);
		uint32_t fra = PPC_RA(op);
		uint32_t frb = (op >> 11) & 0x1F;
		uint32_t frc = (op >> 6) & 0x1F;

		/* X-form FP ops (10-bit XO) */
		switch (xo10) {
		case 583: /* mffs frD (Rc=0): move 32-bit FPSCR zero-extended to 64-bit frD */
		{	int hD = ra_fp_store(jit, frd);
			a64_ldr_w_imm(jit.emit, RTMP0, RSTATE, PPCR_FPSCR);
			emit32(jit, 0x9E670000u | (RTMP0 << 5) | (uint32_t)hD); /* FMOV D(hD), X0 */
			jit_fpr_f32_clear(frd);
			return true; }

		case 711: /* mtfsf FM, frB (Rc=0): masked FPSCR write + derived VX/FEX + RN->FPCR */
		{	const uint32_t fm = (op >> 17) & 0xFFu;
			if ((fm & 1u) != 0u &&
			    (!s_fpscr_ni_cold_active || s_fpscr_ni_cold_count >= FPSCR_NI_COLD_MAX))
				return false;
			uint32_t mask = 0;
			for (int bit = 0; bit < 8; ++bit) {
				if (fm & (0x80u >> bit))
					mask |= (0xFu << (28 - 4 * bit));
			}
			lazy_flush_cr0(jit);
			a64_ldr_w_imm(jit.emit, RTMP3, RSTATE, PPCR_FPSCR); /* W3 = old_fpscr */
			if (mask == 0u) {
				a64_mov_reg(jit.emit, RTMP0, RTMP3);
			} else if (mask == 0xFFFFFFFFu) {
				int hB = ra_fp_load(jit, frb);
				emit32(jit, 0x9E660000u | ((uint32_t)hB << 5) | RTMP0); /* FMOV X0, D(hB) */
			} else if (mask == 0x0000000Fu) {
				int hB = ra_fp_load(jit, frb);
				emit32(jit, 0x9E660000u | ((uint32_t)hB << 5) | RTMP1); /* FMOV X1, D(hB) */
				a64_mov_reg(jit.emit, RTMP0, RTMP3);
				emit32(jit, 0x33000C00u | (RTMP1 << 5) | RTMP0);        /* BFXIL W0, W1, #0, #4 */
			} else {
				int hB = ra_fp_load(jit, frb);
				emit32(jit, 0x9E660000u | ((uint32_t)hB << 5) | RTMP1); /* FMOV X1, D(hB) */
				emit_load_imm32(jit, RTMP2, (int32_t)mask);
				emit32(jit, 0x0A200000u | (RTMP2 << 16) | (RTMP3 << 5) | RTMP0); /* BIC W0, W3, W2 */
				emit32(jit, 0x0A000000u | (RTMP2 << 16) | (RTMP1 << 5) | RTMP1); /* AND W1, W1, W2 */
				emit32(jit, 0x2A000000u | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); /* ORR W0, W0, W1 */
			}
			emit_fpscr_recompute_vx_fex(jit);
			a64_str_w_imm(jit.emit, RTMP0, RSTATE, PPCR_FPSCR);
			if ((fm & 1u) != 0u) {
				emit_fpscr_sync_rn_to_fpcr(jit);
				/* Exit cleanly at pc+4 if NI (bit 2) became 1 so any block-entry
				 * NI==0 hoisting remains sound for subsequent FP ops. */
				emit32(jit, 0x721E001Fu | (RTMP0 << 5)); /* TST W0, #4 */
				FpscrNiColdEntry &ce = s_fpscr_ni_cold[s_fpscr_ni_cold_count++];
				ce.br_ptr = jit.emit.code_ptr;
				emit32(jit, 0); /* B.NE cold_ni_exit (patched in emit_fpscr_ni_cold_tails) */
				ce.next_pc = pc + 4u;
				ce.icount_pos = jit_icount_pos;
				ce.arena_pin_active = s_arena_pin_active;
				ce.vscr_sat_qc_armed = s_vscr_sat_qc_armed;
				ce.dirty_snap.capture(s_arena_pin_active);
				s_fpscr_ni_cold_est_bytes += (size_t)ce.dirty_snap.n_stores * 4u + 152u;
			}
			return true; }

		case 134: /* mtfsfi crfD, IMM (Rc=0): immediate nibble FPSCR write */
		{	const uint32_t crfd = (op >> 23) & 7u;
			const uint32_t imm = (op >> 12) & 0xFu;
			if (crfd == 7u && (imm & 4u) != 0u)
				return false; /* compile-time NI=1: stay on terminating bridge */
			const uint32_t shift = 4u * (7u - crfd);
			const uint32_t mask = 0xFu << shift;
			const uint32_t val = (imm << shift) & ~0x60000000u;
			lazy_flush_cr0(jit);
			a64_ldr_w_imm(jit.emit, RTMP3, RSTATE, PPCR_FPSCR);
			emit_and_imm32(jit, RTMP0, RTMP3, ~mask, RTMP2);
			if (val != 0u)
				emit_orr_imm32(jit, RTMP0, RTMP0, val, RTMP1);
			emit_fpscr_recompute_vx_fex(jit);
			a64_str_w_imm(jit.emit, RTMP0, RSTATE, PPCR_FPSCR);
			if (crfd == 7u)
				emit_fpscr_sync_rn_to_fpcr(jit);
			return true; }

		case 70: /* mtfsb0 crbD (Rc=0): clear one non-derived FPSCR bit */
		{	const uint32_t crbd = (op >> 21) & 0x1Fu;
			const uint32_t bit = (1u << (31u - crbd)) & ~0x60000000u;
			lazy_flush_cr0(jit);
			a64_ldr_w_imm(jit.emit, RTMP3, RSTATE, PPCR_FPSCR);
			if (bit != 0u)
				emit_and_imm32(jit, RTMP0, RTMP3, ~bit, RTMP2);
			else
				a64_mov_reg(jit.emit, RTMP0, RTMP3);
			emit_fpscr_recompute_vx_fex(jit);
			a64_str_w_imm(jit.emit, RTMP0, RSTATE, PPCR_FPSCR);
			if (crbd >= 30u)
				emit_fpscr_sync_rn_to_fpcr(jit);
			return true; }

		case 38: /* mtfsb1 crbD (Rc=0): set one non-derived FPSCR bit (+ sticky FX) */
		{	const uint32_t crbd = (op >> 21) & 0x1Fu;
			if (crbd == 29u)
				return false; /* compile-time NI=1: stay on terminating bridge */
			const uint32_t bit = (1u << (31u - crbd)) & ~0x60000000u;
			const bool is_sticky_cause = (bit & 0x1FF80700u) != 0u;
			lazy_flush_cr0(jit);
			a64_ldr_w_imm(jit.emit, RTMP3, RSTATE, PPCR_FPSCR);
			if (bit == 0u) {
				a64_mov_reg(jit.emit, RTMP0, RTMP3);
			} else if (is_sticky_cause) {
				/* Set FX (bit 31) iff this sticky cause bit was previously 0. */
				emit_load_imm32(jit, RTMP2, (int32_t)bit);
				emit32(jit, 0x6A00001Fu | (RTMP2 << 16) | (RTMP3 << 5));            /* TST W3, W2 */
				emit32(jit, 0x2A000000u | (RTMP2 << 16) | (RTMP3 << 5) | RTMP0);    /* ORR W0, W3, W2 */
				emit32(jit, 0x32010000u | (RTMP0 << 5) | RTMP1);                    /* ORR W1, W0, #0x80000000 */
				emit32(jit, 0x1A800000u | (RTMP0 << 16) | (RTMP1 << 5) | RTMP0);    /* CSEL W0, W1, W0, EQ */
			} else {
				emit_orr_imm32(jit, RTMP0, RTMP3, bit, RTMP2);
			}
			emit_fpscr_recompute_vx_fex(jit);
			a64_str_w_imm(jit.emit, RTMP0, RSTATE, PPCR_FPSCR);
			if (crbd >= 30u)
				emit_fpscr_sync_rn_to_fpcr(jit);
			return true; }

		case 72: /* fmr frD,frB — FP move register (zero-copy via FP RA) */
		{	int hB = ra_fp_load(jit, frb); int hD = ra_fp_store(jit, frd);
			if (hD != hB) emit_fmov_d(jit, hD, hB);
			if ((s_fpr_is_exact_f32_mask >> frb) & 1u) jit_fpr_f32_mark(frd);
			else jit_fpr_f32_clear(frd);
			return true; }

		case 40: /* fneg frD,frB — FP negate */
		{	int hB = ra_fp_load(jit, frb); int hD = ra_fp_store(jit, frd);
			emit32(jit, 0x1E614000 | (hB << 5) | hD); /* FNEG D(hD),D(hB) */
			if ((s_fpr_is_exact_f32_mask >> frb) & 1u) jit_fpr_f32_mark(frd);
			else jit_fpr_f32_clear(frd);
			return true; }

		case 264: /* fabs frD,frB — FP absolute value */
		{	int hB = ra_fp_load(jit, frb); int hD = ra_fp_store(jit, frd);
			emit32(jit, 0x1E60C000 | (hB << 5) | hD); /* FABS D(hD),D(hB) */
			if ((s_fpr_is_exact_f32_mask >> frb) & 1u) jit_fpr_f32_mark(frd);
			else jit_fpr_f32_clear(frd);
			return true; }

		case 136: /* fnabs frD,frB — FP negative absolute */
		{	int hB = ra_fp_load(jit, frb); int hD = ra_fp_store(jit, frd);
			emit32(jit, 0x1E60C000 | (hB << 5) | hD); /* FABS D(hD),D(hB) */
			emit32(jit, 0x1E614000 | (hD << 5) | hD); /* FNEG D(hD),D(hD) */
			if ((s_fpr_is_exact_f32_mask >> frb) & 1u) jit_fpr_f32_mark(frd);
			else jit_fpr_f32_clear(frd);
			return true; }

#if !defined(PPC_ENABLE_FPU_EXCEPTIONS) || !PPC_ENABLE_FPU_EXCEPTIONS
		case 0:  /* fcmpu crfD,frA,frB */
		case 32: /* fcmpo crfD,frA,frB */
		{	if (!jit_scalar_fp_enabled()) return false;
			lazy_flush_cr0(jit);
			uint32_t crfd = (op >> 23) & 7u;
			int hA = ra_fp_load(jit, fra);
			int hB = ra_fp_load(jit, frb);
			/* FCMP sets NZCV: LT=(1000)->MI, EQ=(0110)->EQ, GT=(0010), UN=(0011)->VS. */
			emit32(jit, 0x1E602000u | (hB << 16) | (hA << 5)); /* FCMP D(hA), D(hB) */
			a64_movz(jit.emit, RTMP1, 8, 0);
			a64_movz(jit.emit, RTMP2, 4, 0);
			emit32(jit, 0x1A804000u | (RTMP2 << 16) | (RTMP1 << 5) | RTMP0); /* CSEL W0, W1, W2, MI */
			a64_movz(jit.emit, RTMP1, 2, 0);
			emit32(jit, 0x1A800000u | (RTMP0 << 16) | (RTMP1 << 5) | RTMP0); /* CSEL W0, W1, W0, EQ */
			a64_movz(jit.emit, RTMP1, 1, 0);
			emit32(jit, 0x1A806000u | (RTMP0 << 16) | (RTMP1 << 5) | RTMP0); /* CSEL W0, W1, W0, VS */
			if (!(jit_scalar_fp_fast_enabled() && s_dead_fprf)) {
				/* Update FPSCR[FPCC] (bits 15..12, preserving bit 16 = FPRF[C]). */
				a64_ldr_w_imm(jit.emit, RTMP3, RSTATE, PPCR_FPSCR);
				emit32(jit, 0x33140C00u | (RTMP0 << 5) | RTMP3); /* BFI W3, W0, #12, #4 */
				a64_str_w_imm(jit.emit, RTMP3, RSTATE, PPCR_FPSCR);
			}
			/* Update CR[crfD] (4 bits at lsb = (7 - crfd) * 4). */
			uint32_t lsb = (7u - crfd) * 4u;
			uint32_t immr = (32u - lsb) & 31u;
			a64_ldr_w_imm(jit.emit, RTMP3, RSTATE, PPCR_CR);
			emit32(jit, 0x33000C00u | (immr << 16) | (RTMP0 << 5) | RTMP3); /* BFI W3, W0, #lsb, #4 */
			a64_str_w_imm(jit.emit, RTMP3, RSTATE, PPCR_CR);
			return true; }

		case 12: /* frsp frD,frB */
		{	if (!jit_scalar_fp_enabled()) return false;
			lazy_flush_cr0(jit);
			int hB = ra_fp_load(jit, frb);
			int hD = ra_fp_store(jit, frd);
			emit32(jit, 0x1E624000u | (hB << 5) | 0u); /* FCVT S0, D(hB) */
			emit_scalar_fp_finish_single(jit, hD, JIT_FP_SLOW_FRSP, hB, -1, -1, NULL);
			jit_fpr_f32_mark(frd);
			return true; }

		case 14: /* fctiw frD,frB */
		case 15: /* fctiwz frD,frB */
		{	if (!jit_scalar_fp_enabled()) return false;
			lazy_flush_cr0(jit);
			int hB = ra_fp_load(jit, frb);
			int hD = ra_fp_store(jit, frd);
			/* Round under FPCR.RMode (fctiw) or toward zero (fctiwz), then test
			 * non-NaN and exact int32 range against PEM D.4.2 / ppc-execute.cpp. */
			emit32(jit, ((xo10 == 14) ? 0x1E67C000u : 0x1E65C000u) | (hB << 5) | 0u); /* FRINTI/FRINTZ D0, D(hB) */
			emit32(jit, 0x9E780000u | (0u << 5) | RTMP0);         /* FCVTZS X0, D0 */
			emit32(jit, 0x93407C00u | (RTMP0 << 5) | RTMP1);      /* SXTW X1, W0 */
			emit32(jit, 0x1E602000u | (0u << 16) | (0u << 5));    /* FCMP D0, D0 (VS iff NaN) */
			emit32(jit, 0xFA407000u | (RTMP1 << 16) | (RTMP0 << 5)); /* CCMP X0, X1, #0, VC */
			uint32_t *done = jit.emit.code_ptr; emit32(jit, 0);        /* B.EQ done */
			/* Saturate/NaN: +Inf/>INT32_MAX -> 0x000000007fffffff, else 0x0000000080000000. */
			emit32(jit, 0x1E602008u | (hB << 5));                 /* FCMP D(hB), #0.0 */
			emit32(jit, 0x52B00000u | RTMP0);                     /* MOVZ W0, #0x8000, LSL #16 */
			emit32(jit, 0x12B00000u | RTMP1);                     /* MOVN W1, #0x8000, LSL #16 */
			emit32(jit, 0x9A80C000u | (RTMP0 << 16) | (RTMP1 << 5) | RTMP0); /* CSEL X0, X1, X0, GT */
			*done = 0x54000000u | (((uint32_t)(jit.emit.code_ptr - done) & 0x7FFFFu) << 5);
			emit32(jit, 0x9E670000u | (RTMP0 << 5) | hD);         /* FMOV D(hD), X0 */
			jit_fpr_f32_clear(frd);
			return true; }
#endif /* !PPC_ENABLE_FPU_EXCEPTIONS */

		case 23: /* fsel frD,frA,frC,frB — if frA >= 0 then frC else frB (zero-copy FP RA) */
		{	int hA = ra_fp_load(jit, fra); int hC = ra_fp_load(jit, frc); int hB = ra_fp_load(jit, frb);
			int hD = ra_fp_store(jit, frd);
			emit32(jit, 0x1E602010 | (hA << 5)); /* FCMP D(hA), #0.0 */
			/* FCSEL D(hD), D(hC), D(hB), GE — frA>=0 ? frC : frB */
			emit32(jit, 0x1E600C00 | (hB << 16) | (0xA << 12) | (hC << 5) | hD);
			if (((s_fpr_is_exact_f32_mask >> frb) & 1u) && ((s_fpr_is_exact_f32_mask >> frc) & 1u))
				jit_fpr_f32_mark(frd);
			else
				jit_fpr_f32_clear(frd);
			return true; }
		
		default: break; /* check A-form double arithmetic below */
		}

#if !defined(PPC_ENABLE_FPU_EXCEPTIONS) || !PPC_ENABLE_FPU_EXCEPTIONS
		/* A-form double arithmetic (5-bit XO; disjoint from all opcode-63 X-forms). */
		if (jit_scalar_fp_enabled()) {
			switch (xo5) {
			case 21: /* fadd frD,frA,frB */
			case 20: /* fsub frD,frA,frB */
			case 25: /* fmul frD,frA,frC */
			case 18: /* fdiv frD,frA,frB */
			{	lazy_flush_cr0(jit);
				int hA = ra_fp_load(jit, fra);
				int hR = ra_fp_load(jit, xo5 == 25 ? frc : frb);
				int hD = ra_fp_store(jit, frd);
				uint32_t base_op = (xo5 == 21) ? 0x1E602800u :
				                   (xo5 == 20) ? 0x1E603800u :
				                   (xo5 == 25) ? 0x1E600800u : 0x1E601800u;
				uint32_t kind = (xo5 == 21) ? JIT_FP_SLOW_FADD :
				                (xo5 == 20) ? JIT_FP_SLOW_FSUB :
				                (xo5 == 25) ? JIT_FP_SLOW_FMUL : JIT_FP_SLOW_FDIV;
				const int res = (jit_scalar_fp_fast_enabled() && hD != hA && hD != hR) ? hD : 0;
				emit32(jit, base_op | ((uint32_t)hR << 16) | ((uint32_t)hA << 5) | (uint32_t)res); /* FADD/FSUB/FMUL/FDIV D(res), D(hA), D(hR) */
				emit_scalar_fp_finish_double(jit, hD, res, kind, hA, hR, -1);
				jit_fpr_f32_clear(frd);
				return true; }

			case 29: /* fmadd  frD,frA,frC,frB */
			case 28: /* fmsub  frD,frA,frC,frB */
			case 31: /* fnmadd frD,frA,frC,frB */
			case 30: /* fnmsub frD,frA,frC,frB */
			{	lazy_flush_cr0(jit);
				const bool subtract = (xo5 == 28 || xo5 == 30);
				const bool negate = (xo5 == 31 || xo5 == 30);
				const bool fast = jit_scalar_fp_fast_enabled();
				int hA = ra_fp_load(jit, fra);
				int hB = ra_fp_load(jit, frb);
				int hC = ra_fp_load(jit, frc);
				int hD = ra_fp_store(jit, frd);
				const int res = (fast && hD != hA && hD != hB && hD != hC) ? hD : 0;
				uint32_t addend_reg = 1u;
				if (subtract) {
					emit32(jit, 0x1E614000u | ((uint32_t)hB << 5) | 1u); /* FNEG D1, D(hB) */
				} else if (fast) {
					addend_reg = (uint32_t)hB;
				} else {
					emit_fmov_d(jit, 1, hB);
				}
				/* FMADD D(res), D(hA), D(hC), D(addend) = (frA * frC) +/- frB */
				emit32(jit, 0x1F400000u | ((uint32_t)hC << 16) | (addend_reg << 10) | ((uint32_t)hA << 5) | (uint32_t)res);
				if (negate)
					emit32(jit, 0x1E614000u | ((uint32_t)res << 5) | (uint32_t)res); /* FNEG D(res), D(res) (post-round) */
				uint32_t kind = (xo5 == 29) ? JIT_FP_SLOW_FMADD :
				                (xo5 == 28) ? JIT_FP_SLOW_FMSUB :
				                (xo5 == 31) ? JIT_FP_SLOW_FNMADD : JIT_FP_SLOW_FNMSUB;
				emit_scalar_fp_finish_double(jit, hD, res, kind, hA, hB, hC);
				jit_fpr_f32_clear(frd);
				return true; }

			default: break;
			}
		}
#endif /* !PPC_ENABLE_FPU_EXCEPTIONS */
		return false;
	}

	case 30: /* rld* — 64-bit rotate/shift family */
	{
		uint32_t rs = PPC_RS(op);
		ra = PPC_RA(op);
		uint32_t sub = (op >> 1) & 0xF; /* bits 27-30 determine sub-instruction */
		/* For immediate variants (sub 0-7) the sub-opcode occupies bits 27-29 (3 bits)
		 * while bit 30 is SH[5].  Without normalisation, rldicl/rldicr/rldic/rldimi
		 * with sh>=32 (SH[5]=1) would have sub=1/3/5/7 instead of 0/2/4/6, causing
		 * the wrong handler to execute.  Strip the SH[5] bit by halving sub. */
		if (sub < 8) sub >>= 1;
		bool rc = op & 1;
		/* Load 64-bit source */
		emit_load_gpr64(jit, RTMP0, rs);
		switch (sub) {
		case 0: /* rldicl — rotate left doubleword then clear left */
		case 1: /* rldicr — rotate left doubleword then clear right */
		case 2: /* rldic  — rotate left doubleword then clear (both sides) */
		case 3: /* rldimi — rotate left doubleword then mask insert */
		{
			uint32_t sh = ((op >> 11) & 0x1F) | ((op & 2) << 4); /* 6-bit shift: sh[0:4] | sh[5] */
			uint32_t mb_or_me = ((op >> 6) & 0x1F) | (op & 0x20); /* 6-bit mask field */
			/* ROL Xd,Xn,#sh = ROR Xd,Xn,#(64-sh) */
			if (sh > 0 && sh < 64)
				emit32(jit, 0x93C00000 | (RTMP0 << 16) | (((64 - sh) & 63) << 10) | (RTMP0 << 5) | RTMP0);
			/* Apply mask:
			 * rldicl (sub 0): clear left mb bits  — LSL mb; LSR mb
			 * rldicr (sub 1): clear right (63-me) bits — LSR (63-me); LSL (63-me)
			 * rldic  (sub 2): clear left mb AND clear right sh bits
			 * rldimi (sub 3): insert into RA with mask bits mb..(63-sh) */
			if (sub == 3) {
				/* rldimi: RA = (ROTL64(RS,sh) & mask) | (RA & ~mask)
				 * mask = ARM bits sh..(63-mb): computed at JIT compile time.
				 * Uses MOVZ/MOVK to load 64-bit mask, then AND + BIC + ORR. */
				int start_bit = (int)sh;
				int stop_bit  = 63 - (int)mb_or_me;
				uint64_t mask;
				if (start_bit <= stop_bit) {
					int nbits = stop_bit - start_bit + 1;
					mask = (nbits >= 64) ? ~UINT64_C(0)
					      : ((UINT64_C(1) << nbits) - 1) << start_bit;
				} else {
					/* Wrapping: bits 0..stop_bit and start_bit..63 */
					mask = ((UINT64_C(1) << (stop_bit + 1)) - 1) |
					       ~((UINT64_C(1) << start_bit) - 1);
				}
				emit_load_imm64(jit, RTMP1, mask);
				/* RTMP0 = rotated & mask */
				emit32(jit, 0x8A000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); /* AND Xd,Xn,Xm */
				/* Load full 64-bit RA without clobbering RTMP0: RTMP1 can be reused,
				 * and the mask is reloaded before BIC. */
				emit_load_gpr64_tmp(jit, RTMP2, ra, RTMP1);
				emit_load_imm64(jit, RTMP1, mask);
				/* RTMP2 = RA & ~mask */
				emit32(jit, 0x8A200000 | (RTMP1 << 16) | (RTMP2 << 5) | RTMP2); /* BIC Xd,Xn,Xm */
				/* RTMP0 = merged result */
				emit32(jit, 0xAA000000 | (RTMP2 << 16) | (RTMP0 << 5) | RTMP0); /* ORR Xd,Xn,Xm */
			}
			/* rldicl (sub 0): clear top mb_or_me bits */
			if (sub == 0) {
				if (mb_or_me > 0 && mb_or_me < 64) {
					emit_lsl64_imm(jit, RTMP0, RTMP0, mb_or_me);
					emit_lsr64_imm(jit, RTMP0, RTMP0, mb_or_me);
				}
			/* rldicr (sub 1): clear bottom (63-me) bits */
			} else if (sub == 1) {
				uint32_t clrr = 63 - mb_or_me;
				if (clrr > 0 && clrr < 64) {
					emit_lsr64_imm(jit, RTMP0, RTMP0, clrr);
					emit_lsl64_imm(jit, RTMP0, RTMP0, clrr);
				}
			/* rldic (sub 2): clear top mb bits AND clear bottom sh bits */
			} else if (sub == 2) {
				if (mb_or_me > 0 && mb_or_me < 64) {
					emit_lsl64_imm(jit, RTMP0, RTMP0, mb_or_me);
					emit_lsr64_imm(jit, RTMP0, RTMP0, mb_or_me);
				}
				if (sh > 0 && sh < 64) {
					emit_lsr64_imm(jit, RTMP0, RTMP0, sh);
					emit_lsl64_imm(jit, RTMP0, RTMP0, sh);
				}
			}
			/* sub 3 (rldimi): mask-insert already done above, RTMP0 holds final result */
			emit_store_gpr64(jit, RTMP0, ra);
			if (rc) lazy_update_cr0(jit, RTMP0); /* uses low 32 bits for CR0 */
			return true;
		}
		case 8: /* rldcl — rotate left doubleword then clear left (register shift) */
		case 9: /* rldcr — rotate left doubleword then clear right (register shift) */
		{
			uint32_t rb = (op >> 11) & 0x1F; /* RB = shift register */
			uint32_t mb = ((op >> 6) & 0x1F) | (op & 0x20); /* 6-bit mask field */
			{ int hB = ra_load(jit, rb); a64_mov_reg(jit.emit, RTMP1, hB); }
			/* ROL Xd,Xn,Xm: ARM64 has RORV; ROL by sh = ROR by (64-sh)
			 * NEG RTMP2, RTMP1  (gives -sh; RORV uses low 6 bits so -sh ≡ 64-sh mod 64) */
			emit32(jit, 0xCB0003E0 | (RTMP1 << 16) | RTMP2); /* SUB Xd,XZR,Xn = NEG */
			emit32(jit, 0x9AC02C00 | (RTMP2 << 16) | (RTMP0 << 5) | RTMP0); /* RORV Xd,Xn,Xm */
			/* Apply mask: clear left mb bits (rldcl) or clear right (63-me) bits (rldcr) */
			if (sub == 8) { /* rldcl: clear top mb bits */
				if (mb > 0 && mb < 64) {
					emit_lsl64_imm(jit, RTMP0, RTMP0, mb);
					emit_lsr64_imm(jit, RTMP0, RTMP0, mb);
				}
			} else { /* rldcr: clear bottom (63-me) bits */
				uint32_t clrr = 63 - mb;
				if (clrr > 0 && clrr < 64) {
					emit_lsr64_imm(jit, RTMP0, RTMP0, clrr);
					emit_lsl64_imm(jit, RTMP0, RTMP0, clrr);
				}
			}
			emit_store_gpr64(jit, RTMP0, ra);
			if (rc) lazy_update_cr0(jit, RTMP0);
			return true;
		}
		default:
			return false;
		}
	}

	case 58: /* ld/ldu/lwa — 64-bit load doubleword */
	{
		rd = PPC_RD(op);
		ra = PPC_RA(op);
		int32_t ds = (int16_t)(op & 0xFFFC); /* sign-extended 14-bit offset * 4 */
		uint32_t sub = op & 3;
		emit_load_ea_base(jit, ra);
		if (ds) { emit_load_imm32(jit, RTMP1, ds); emit32(jit, 0x0B000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); }
		if (sub == 2) {
			/* lwa — load word algebraic (sign-extend 32→64) */
			emit_guest_ldr_w_rev(jit, RTMP1, RTMP0); /* LDR Wt, [Xn] + REV */
			{ int hD = ra_store(jit, rd); a64_mov_reg(jit.emit, hD, RTMP1); }
			/* Sign extend to hi: ASR Wt, Wt, #31 */
			emit32(jit, 0x131F7C00 | (RTMP1 << 5) | RTMP2); /* ASR Wd, Wn, #31 */
			a64_str_w_imm(jit.emit, RTMP2, RSTATE, PPCR_GPR_HI(rd));
		} else {
			/* ld — load doubleword */
			emit_guest_ldr_x_rev(jit, RTMP1, RTMP0); /* LDR Xt, [Xn] + REV */
			emit_store_gpr64(jit, RTMP1, rd);
			if (sub == 1 && ra != 0) { /* ldu: update rA */
				if (ra == 0) { a64_movz(jit.emit, RTMP0, 0, 0); }
				else { int hA2 = ra_load(jit, ra); a64_mov_reg(jit.emit, RTMP0, hA2); }
				if (ds) { emit_load_imm32(jit, RTMP1, ds); emit32(jit, 0x0B000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); }
				int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0);
			}
		}
		return true;
	}

	case 62: /* std/stdu — 64-bit store doubleword */
	{
		uint32_t rs = PPC_RS(op);
		ra = PPC_RA(op);
		int32_t ds = (int16_t)(op & 0xFFFC);
		uint32_t sub = op & 3;
		if (ra == 0) { a64_movz(jit.emit, RTMP0, 0, 0); }
		else { int hA = ra_load(jit, ra); emit_mov_ea32(jit, RTMP0, hA); }
		if (ds) { emit_load_imm32(jit, RTMP1, ds); emit32(jit, 0x0B000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); }
		emit_mov_ea32(jit, RTMP2, RTMP0); /* MOV W2, W0 (zero-extend 32-bit EA) */
		emit_load_gpr64(jit, RTMP1, rs);
		emit32(jit, 0xDAC00C00 | (RTMP1 << 5) | RTMP1); /* REV Xt, Xt (byte-swap) */
		emit_guest_str_x(jit, RTMP1, RTMP2); /* STR Xt, [Xn] */
		if (sub == 1 && ra != 0) { /* stdu: update rA */
			if (ra == 0) { a64_movz(jit.emit, RTMP0, 0, 0); }
			else { int hA2 = ra_load(jit, ra); a64_mov_reg(jit.emit, RTMP0, hA2); }
			if (ds) { emit_load_imm32(jit, RTMP1, ds); emit32(jit, 0x0B000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); }
			int hAw = ra_store(jit, ra); a64_mov_reg(jit.emit, hAw, RTMP0);
		}
		return true;
	}

	case 56: /* lq — load quadword (128-bit, pair of 64-bit) */
	{
		rd = PPC_RD(op) & ~1; /* must be even register */
		ra = PPC_RA(op);
		int32_t dq = (int16_t)(op & 0xFFF0); /* sign-extended 12-bit offset * 16 */
		emit_load_ea_base(jit, ra);
		if (dq) { emit_load_imm32(jit, RTMP1, dq); emit32(jit, 0x0B000000 | (RTMP1 << 16) | (RTMP0 << 5) | RTMP0); }
		/* Load first doubleword → GPR[rd] */
		emit_guest_ldr_x_rev(jit, RTMP1, RTMP0); /* LDR Xt, [Xn] + REV64 */
		/* Save 32-bit EA to RTMP2 before emit_store_gpr64 clobbers RTMP0 via LSR,
		 * and wrap EA+8 modulo 2^32 (ADD W2, W2, #8) so bit 32 never leaks into shadow checks. */
		emit_mov_ea32(jit, RTMP2, RTMP0);
		emit_store_gpr64(jit, RTMP1, rd);
		/* Load second doubleword → GPR[rd+1]: use wrapped 32-bit EA in RTMP2 */
		emit32(jit, 0x11002000 | (RTMP2 << 5) | RTMP2); /* ADD W2, W2, #8 (32-bit wrap) */
		emit_guest_ldr_x_rev(jit, RTMP1, RTMP2);
		emit_store_gpr64(jit, RTMP1, rd + 1);
		return true;
	}

	case 59: /* single-precision FP ops */
	{
		uint32_t xo5 = (op >> 1) & 0x1F;
		/* Same #889 boundary as opcode 63: dot forms record CR1, fres stays
		 * bridged, fsqrts stays model-illegal, and exception-enabled builds
		 * delegate all opcode-59 forms to the interpreter. */
		if (op & 1)
			return false;
#if defined(PPC_ENABLE_FPU_EXCEPTIONS) && PPC_ENABLE_FPU_EXCEPTIONS
		if (xo5 == 18 || xo5 == 20 || xo5 == 21 || xo5 == 22 ||
		    xo5 == 24 || xo5 == 25 || xo5 == 28 || xo5 == 29 ||
		    xo5 == 30 || xo5 == 31)
			return false;
#else
		if (!jit_scalar_fp_enabled() || xo5 == 22 || xo5 == 24)
			return false;
		uint32_t frd = PPC_RD(op);
		uint32_t fra = PPC_RA(op);
		uint32_t frb = (op >> 11) & 0x1F;
		uint32_t frc = (op >> 6) & 0x1F;
		switch (xo5) {
		case 21: /* fadds frD,frA,frB */
		case 20: /* fsubs frD,frA,frB */
		case 25: /* fmuls frD,frA,frC */
		case 18: /* fdivs frD,frA,frB */
		{	lazy_flush_cr0(jit);
			int hA = ra_fp_load(jit, fra);
			int hR = ra_fp_load(jit, xo5 == 25 ? frc : frb);
			int hD = ra_fp_store(jit, frd);
			uint32_t base_op = (xo5 == 21) ? 0x1E602800u :
			                   (xo5 == 20) ? 0x1E603800u :
			                   (xo5 == 25) ? 0x1E600800u : 0x1E601800u;
			uint32_t kind = (xo5 == 21) ? JIT_FP_SLOW_FADDS :
			                (xo5 == 20) ? JIT_FP_SLOW_FSUBS :
			                (xo5 == 25) ? JIT_FP_SLOW_FMULS : JIT_FP_SLOW_FDIVS;
			/* Evaluate in binary64 then narrow to binary32 (matches execute_fp_arith
			 * bit-for-bit on all inputs and avoids double rounding on binary32 operands). */
			emit32(jit, base_op | (hR << 16) | (hA << 5) | 0u);
			emit32(jit, 0x1E624000u | (0u << 5) | 0u); /* FCVT S0, D0 */
			emit_scalar_fp_finish_single(jit, hD, kind, hA, hR, -1, NULL);
			jit_fpr_f32_mark(frd);
			return true; }

		case 29: /* fmadds  frD,frA,frC,frB */
		case 28: /* fmsubs  frD,frA,frC,frB */
		case 31: /* fnmadds frD,frA,frC,frB */
		case 30: /* fnmsubs frD,frA,frC,frB */
		{	lazy_flush_cr0(jit);
			const bool subtract = (xo5 == 28 || xo5 == 30);
			const bool negate = (xo5 == 31 || xo5 == 30);
			const bool fast = jit_scalar_fp_fast_enabled();
			int hA = ra_fp_load(jit, fra);
			int hB = ra_fp_load(jit, frb);
			int hC = ra_fp_load(jit, frc);
			int hD = ra_fp_store(jit, frd);
			/* Verify inputs not already proven exact-binary32 in this block round-trip
			 * through binary32 (rejects non-binary32 doubles and NaN).  Operands known
			 * from lfs/single-arith/frsp still propagate NaN/Inf to exp==0xFF -> slow_c
			 * where untouched 64-bit hA/hB/hC preserve exact PPC NaN payload/precedence. */
			emit32(jit, 0x1E624000u | ((uint32_t)hA << 5) | 1u); /* FCVT S1, D(hA) */
			emit32(jit, 0x1E624000u | ((uint32_t)hB << 5) | 2u); /* FCVT S2, D(hB) */
			emit32(jit, 0x1E624000u | ((uint32_t)hC << 5) | 3u); /* FCVT S3, D(hC) */
			const uint32_t f32_mask = fast ? s_fpr_is_exact_f32_mask : 0u;
			const bool check_a = !fast || (((f32_mask >> fra) & 1u) == 0);
			const bool check_b = !fast || ((((f32_mask >> frb) & 1u) == 0) && (!check_a || frb != fra));
			const bool check_c = !fast || ((((f32_mask >> frc) & 1u) == 0) && (!check_a || frc != fra) && (!check_b || frc != frb));
			uint32_t *non_exact = NULL;
			if (check_a || check_b || check_c) {
				if (check_a) emit32(jit, 0x1E22C000u | (1u << 5) | 4u); /* FCVT D4, S1 */
				if (check_b) emit32(jit, 0x1E22C000u | (2u << 5) | 5u); /* FCVT D5, S2 */
				if (check_c) emit32(jit, 0x1E22C000u | (3u << 5) | 6u); /* FCVT D6, S3 */
				bool first_cmp = true;
				auto emit_f32_cmp = [&](int hSrc, uint32_t dTmp) {
					if (first_cmp) {
						emit32(jit, 0x1E602000u | ((uint32_t)hSrc << 16) | (dTmp << 5)); /* FCMP Dtmp, D(hSrc) */
						first_cmp = false;
					} else {
						emit32(jit, 0x1E600400u | ((uint32_t)hSrc << 16) | (dTmp << 5)); /* FCCMP Dtmp, D(hSrc), #0, EQ */
					}
				};
				if (check_a) emit_f32_cmp(hA, 4u);
				if (check_b) emit_f32_cmp(hB, 5u);
				if (check_c) emit_f32_cmp(hC, 6u);
				non_exact = jit.emit.code_ptr; emit32(jit, 0); /* B.NE slow_c */
			}
			if (subtract)
				emit32(jit, 0x1E214000u | (2u << 5) | 2u); /* FNEG S2, S2 */
			/* FMADD S0, S1, S3, S2 = single-rounded (frA * frC) +/- frB */
			emit32(jit, 0x1F000000u | (3u << 16) | (2u << 10) | (1u << 5) | 0u);
			if (negate)
				emit32(jit, 0x1E214000u | (0u << 5) | 0u); /* FNEG S0, S0 (post-round) */
			uint32_t kind = (xo5 == 29) ? JIT_FP_SLOW_FMADDS :
			                (xo5 == 28) ? JIT_FP_SLOW_FMSUBS :
			                (xo5 == 31) ? JIT_FP_SLOW_FNMADDS : JIT_FP_SLOW_FNMSUBS;
			emit_scalar_fp_finish_single(jit, hD, kind, hA, hB, hC, non_exact);
			jit_fpr_f32_mark(frd);
			return true; }

		default: break;
		}
#endif /* !PPC_ENABLE_FPU_EXCEPTIONS */
		return false;
	}

	default:
		jit_miss_count[opc]++;
		return false;
	}
}


#endif /* __aarch64__ */
