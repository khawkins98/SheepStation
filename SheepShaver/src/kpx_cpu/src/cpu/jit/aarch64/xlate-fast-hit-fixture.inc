/* #3174 WP6: translated-access fast hit path, private NS_TEST_JIT fixture (no guest, ROM or media).
 * Compiles real blocks under an armed XLATE emission latch and runs each access form through
 * every way the hit path must hit or miss, once with the fast hit path (NS_JIT_XLATE_FAST_HIT=1
 * emitter) and once with the overlay it replaces (=0), and requires:
 *   - the same architectural result in both arms (the whole register file up to MSR, and the
 *     flat pages, translated frames and code page the case touches), and
 *   - the expected route in both arms, from the real miss counters (ns_xlate_jit_miss):
 *       hit          entry for the page, DR=1, same PR                      -> no miss, frame data
 *       fill         no entry; the miss fills it and serves the access     -> 1 miss 1 fill, frame
 *       refill-hit   the same block run again after the fill               -> no miss
 *       dr0          entry present, MSR[DR]=0                              -> no miss, flat data
 *       aperture     entry with base 0 (aperture/device page)              -> no miss, flat data
 *       pr-0to1      entry filled at PR=0, run at PR=1                     -> miss
 *       pr-1to0      entry filled at PR=1, run at PR=0                     -> miss
 *       other-page   the slot holds another page with the same index       -> miss
 *       tag-only     a slot with the old tag but no ftag (writer disagreement) -> miss
 *       stale-<k>    entry present, then each flush route k                -> miss
 *       straddle     the access runs into the next page (both pages mapped) -> miss, slow exit
 *       unaligned    misaligned inside the page                            -> no miss, frame data
 *       readonly     store with only the load entry; the page refuses writes -> miss, slow exit
 *       code-page    store whose frame is the page holding the running block -> no miss, same in both
 * The miss's guest_xlate_data answer comes from this fixture's small map (ns_xlate_jit_test_data),
 * since there is no guest page table; everything else is the production miss/fill/flush code.
 * NS_TEST_JIT_XLATE_FAST_HIT_MUTANT=<check> rebuilds the fast path without one check
 * (s_xlfh_test_drop) for the mutation controls in jit-test/run-xlate-fast-hit.py.
 * Plain terms: every kind of memory access, on every "use the shortcut" and "do not" case, must
 * do exactly what the old code did, and must take the route the case is built to take. */
extern "C" {
extern guest_xlate_status_t (*ns_xlate_jit_test_data)(uint32_t ea, uint32_t width, bool store,
                                                      uint32_t msr, uint8_t **host);
void ns_xlate_jit_test_counts(uint64_t out[4]);
bool ns_xlate_jit_test_flush(const char *kind, uint32_t ea, uint32_t msr);
}
#if !defined(PPC_JIT_STANDALONE_HARNESS)
bool wp3_canonical_direct_fixture(JitCompilerState &jit, uint8_t *ram, powerpc_registers *regs);
#endif
static uint32_t s_xlfh_fx_page[2];      /* EA pages the fixture map serves */
static uint8_t *s_xlfh_fx_frame[2];     /* their host frames */
// Fixture only. Arm a back-edge poll after entry via a real translation miss.
static uint32_t *s_xlfh_fx_poll_flags;
static uint32_t s_xlfh_fx_poll_ea;
static bool s_xlfh_fx_readonly;         /* refuse stores (protection fault) */
static bool s_xlfh_fx_aperture;         /* return GUEST_XLATE_APERTURE (-> keep_beq) */
static uint32_t s_xlfh_fx_span_aperture_ea; /* return GUEST_XLATE_APERTURE only on wide span probe */
static uint32_t s_xlfh_fx_span_min_width = 4u; /* width threshold distinguishing span probe vs single op */
static uint32_t s_xlfh_fx_fault_ea;     /* refuse specific EA (-> slow exit on k >= 1 in keep:) */
static uint32_t *s_xlfh_fx_msr;         /* the fixture CPU's MSR word */
/* A refusal sends the access to the slow exit, whose interpreter re-run would ask the real
 * translation library (empty here: no guest page table) and fail-stop.  The fixture therefore
 * hands the re-run MSR[DR]=0, identically in both arms; what the case measures is the route the
 * generated code took (miss, then slow exit), not the interpreter's answer. */
static guest_xlate_status_t xlfh_fx_refuse(guest_xlate_status_t st)
{
	*s_xlfh_fx_msr &= ~0x10u;
	return st;
}
static guest_xlate_status_t xlfh_fx_data(uint32_t ea, uint32_t width, bool store, uint32_t msr,
                                         uint8_t **host)
{
	(void)msr;
	if (s_xlfh_fx_poll_flags && !store && ea == s_xlfh_fx_poll_ea)
		*s_xlfh_fx_poll_flags |= 1u;
	if (s_xlfh_fx_span_aperture_ea && ea == s_xlfh_fx_span_aperture_ea && width > s_xlfh_fx_span_min_width)
		return GUEST_XLATE_APERTURE;
	if ((ea & 0xfffu) + width > 0x1000u)
		return xlfh_fx_refuse(GUEST_XLATE_STRADDLE);
	if (s_xlfh_fx_fault_ea && ea == s_xlfh_fx_fault_ea && width <= s_xlfh_fx_span_min_width)
		return xlfh_fx_refuse(GUEST_XLATE_FAULT);
	if (store && s_xlfh_fx_readonly)
		return xlfh_fx_refuse(GUEST_XLATE_FAULT);
	if (s_xlfh_fx_aperture)
		return GUEST_XLATE_APERTURE;
	for (int i = 0; i < 2; ++i)
		if ((ea & 0xfffff000u) == s_xlfh_fx_page[i]) {
			*host = s_xlfh_fx_frame[i] + (ea & 0xfffu);
			return GUEST_XLATE_OK;
		}
	return GUEST_XLATE_UNSERVED;
}
/* Run the emitted observer alone at real boundary EAs, without dereferencing
 * guest addresses. Compare its counters to the independent C++ reference and
 * check every scratch register plus NZCV survives. These are host JIT tests,
 * not evidence of a live arena or completed guest memory accesses. */
static bool wp3_arena_emitter_fixture(JitCompilerState &jit)
{
	const uint32_t eas[] = {0x68feffffu, 0x68ff0000u, 0x68ffefffu,
	                        0x68fff000u, 0x68ffffffu, 0x69000000u, 0xffffffffu};
	const unsigned widths[] = {1, 2, 4, 8, 32};
	const int regs[] = {0, 9, 10, 11, 16};
	const uint64_t sentinel = 0x123456789abcdef0ull, flags = 0xa0000000ull;
	NsWp3ArenaCensus saved = ns_wp3_arena_census();
	NsWp3ArenaCensus expected = {};
	ns_wp3_arena_census() = {};
	unsigned checks = 0, failures = 0;
	for (unsigned width : widths) for (int store = 0; store < 2; ++store)
	for (int ea_reg : regs) for (int canonical = 0; canonical < 2; ++canonical) {
		jit_cache_begin_write();
		jit.emit.code_ptr = jit_cache_wp;
		uint32_t *entry = jit.emit.code_ptr;
		for (int reg : {9, 10, 11, 16}) emit_load_imm64(jit, reg, sentinel);
		if (ea_reg != 0) emit32(jit, 0x2A0003E0u | (0u << 16) | (uint32_t)ea_reg); /* MOV Wea,W0 */
		emit32(jit, 0xD51B4200u | 2u); /* MSR NZCV,X2 */
		uint32_t *observer_begin = jit.emit.code_ptr;
		emit_wp3_arena_attempt(jit, ea_reg, width, store != 0, 0, canonical != 0);
		const size_t observer_bytes = (jit.emit.code_ptr - observer_begin) * 4u;
		/* The compile-byte reserve is 512 bytes/site; an empty observer is
		 * also a failure, so this validates the negative control's reach. */
		if (!observer_bytes || observer_bytes > 512u) ++failures;
		a64_str_imm(jit.emit, 0, 1, 0);
		a64_str_imm(jit.emit, 9, 1, 8); a64_str_imm(jit.emit, 10, 1, 16);
		a64_str_imm(jit.emit, 11, 1, 24); a64_str_imm(jit.emit, 16, 1, 32);
		emit32(jit, 0xD53B4200u | 2u); /* MRS X2,NZCV */
		a64_str_imm(jit.emit, 2, 1, 40);
		a64_ret(jit.emit);
		jit_cache_wp = jit.emit.code_ptr;
		const size_t bytes = (jit.emit.code_ptr - entry) * 4u;
		jit_cache_flush(entry, bytes);
		jit_cache_end_write(entry, bytes);
		auto fn = (void (*)(uint64_t, uint64_t *, uint64_t))(void *)entry;
		for (uint32_t ea : eas) {
			uint64_t out[6] = {};
			fn(ea, out, flags);
			if (canonical) {
				NsWp3ArenaCensus one = {};
				ns_wp3_arena_note(one, ea, width, store != 0);
				expected.canonical_attempts[store] += one.attempts[store];
				expected.canonical_forge[store] += one.forge_window[store];
				expected.canonical_edp[store] += one.edp_page[store];
			} else {
				ns_wp3_arena_note(expected, ea, width, store != 0);
			}
			++checks;
			if (out[0] != ea || out[5] != flags) ++failures;
			const int actual_regs[] = {9, 10, 11, 16};
			for (unsigned i = 0; i < 4; ++i)
				if (out[i+1] != (ea_reg == actual_regs[i] ? (uint64_t)ea : sentinel)) ++failures;
		}
	}
	/* Unsupported sites must report partial coverage and emit no instructions.
	 * These checks are compile-time only, so do not execute an invalid site. */
	uint32_t *before_refusals = jit.emit.code_ptr;
	emit_wp3_arena_attempt(jit, 31, 4, false, 0, false);
	emit_wp3_arena_attempt(jit, 0, 0, false, 0, false);
	emit_wp3_arena_attempt(jit, 0, 4096, false, 0, false);
	if (jit.emit.code_ptr != before_refusals || ns_wp3_arena_census().refused_sites != 3) ++failures;
	const NsWp3ArenaCensus got = ns_wp3_arena_census();
	for (int i = 0; i < 2; ++i)
		if (got.attempts[i] != expected.attempts[i] || got.forge_window[i] != expected.forge_window[i] ||
		    got.edp_page[i] != expected.edp_page[i] ||
		    got.canonical_attempts[i] != expected.canonical_attempts[i] ||
		    got.canonical_forge[i] != expected.canonical_forge[i] ||
		    got.canonical_edp[i] != expected.canonical_edp[i]) ++failures;
	ns_wp3_arena_census() = saved;
	fprintf(stderr, "[JIT-WP3-ARENA-BOUNDARY] checks=%u failures=%u\n", checks, failures);
	return checks == 700 && failures == 0;
}

bool ppc_jit_aarch64_test_xlate_fast_hit(uint8_t *ram, size_t size, powerpc_registers *regs)
{ JitCompilerState jit{};
	const uint32_t base = jit_ram_guest_base(ram);
	if (size < 0x00c00000u) return false;
	const uint32_t CODE = base + 0x00200000u;                 /* the test block */
	const uint32_t P = base + 0x00300000u, P2 = P + 0x1000u;  /* EA pages (flat content A) */
	const uint32_t F = base + 0x00380000u, F2 = base + 0x00390000u;   /* their frames (content B) */
	/* Same TLB slot as P in both 2048-entry LD (8 MiB span) and 512-entry ST (2 MiB span). */
	const uint32_t OTHER = P + (NS_XLATE_JIT_TLB_LD_ENTRIES << 12);
	uint8_t *const host_of = ram - base;                      /* host_of + EA = flat byte */
	uint32_t *raw = (uint32_t *)(void *)regs;
	auto put = [&](uint32_t at, uint32_t word) {
		uint8_t *p = host_of + at;
		p[0] = word >> 24; p[1] = word >> 16; p[2] = word >> 8; p[3] = word;
	};
	auto D = [](uint32_t op, uint32_t rt, uint32_t ra, int32_t d) {
		return (op << 26) | (rt << 21) | (ra << 16) | ((uint32_t)d & 0xffffu);
	};
	auto X = [](uint32_t xo, uint32_t rt, uint32_t ra, uint32_t rb, uint32_t rc = 0) {
		return (31u << 26) | (rt << 21) | (ra << 16) | (rb << 11) | (xo << 1) | rc;
	};
	enum Kind { K_LOAD, K_STORE };
	/* S_MULTI: one translated site per word (lmw/stmw), and lvx/stvx likewise emit one per word. */
	enum Shape { S_SINGLE, S_MULTI, S_ALIGNED /* lvx/stvx/dcbz: EA aligned by the instruction */,
	             S_RESERVE /* lwarx/stwcx.: alignment required */ };
	/* cc: 0 = the access alone; 1/2 = `cmpw r6,r7 ; <access> ; beq +0x40 ; b +0x100` with the
	 * compare equal (1, branch taken) or not (2), so a guest CR0 the JIT holds lazily in host
	 * NZCV is live across the access, and a hit path that wrote NZCV would send beq the wrong way.
	 * (The trailing `b` is never reached: the bc ends the block.) */
	struct Form { const char *name; uint32_t op; uint32_t width; Kind kind; Shape shape; int cc; };
	/* r3 = data, r4 = EA register, r5 = 0 index, f1/v1 data; r29..r31 for the multiple forms. */
	const Form forms[] = {
		{"lbz",   D(34, 3, 4, 0), 1, K_LOAD, S_SINGLE},   {"lhz",   D(40, 3, 4, 0), 2, K_LOAD, S_SINGLE},
		{"lha",   D(42, 3, 4, 0), 2, K_LOAD, S_SINGLE},   {"lwz",   D(32, 3, 4, 0), 4, K_LOAD, S_SINGLE},
		{"lwz-d", D(32, 3, 4, 8), 4, K_LOAD, S_SINGLE},   {"lbzu",  D(35, 3, 4, 0), 1, K_LOAD, S_SINGLE},
		{"lhzu",  D(41, 3, 4, 0), 2, K_LOAD, S_SINGLE},   {"lhau",  D(43, 3, 4, 0), 2, K_LOAD, S_SINGLE},
		{"lwzu",  D(33, 3, 4, 0), 4, K_LOAD, S_SINGLE},   {"lwzx",  X(23, 3, 4, 5), 4, K_LOAD, S_SINGLE},
		{"lwzx-rD=rA", X(23, 4, 4, 5), 4, K_LOAD, S_SINGLE},
		{"lwzx-r0", X(23, 3, 0, 4), 4, K_LOAD, S_SINGLE}, {"lwzux", X(55, 3, 4, 5), 4, K_LOAD, S_SINGLE},
		{"lbzx",  X(87, 3, 4, 5), 1, K_LOAD, S_SINGLE},   {"lhzx",  X(279, 3, 4, 5), 2, K_LOAD, S_SINGLE},
		{"lhax",  X(343, 3, 4, 5), 2, K_LOAD, S_SINGLE},  {"lhbrx", X(790, 3, 4, 5), 2, K_LOAD, S_SINGLE},
		{"lwbrx", X(534, 3, 4, 5), 4, K_LOAD, S_SINGLE},  {"lfs",   D(48, 1, 4, 0), 4, K_LOAD, S_SINGLE},
		{"lfd",   D(50, 1, 4, 0), 8, K_LOAD, S_SINGLE},   {"lfdu",  D(51, 1, 4, 0), 8, K_LOAD, S_SINGLE},
		{"lfdx",  X(599, 1, 4, 5), 8, K_LOAD, S_SINGLE},  {"lmw",   D(46, 29, 4, 0), 4, K_LOAD, S_MULTI},
		{"lvx",   X(103, 1, 4, 5), 16, K_LOAD, S_ALIGNED},{"lwarx", X(20, 3, 4, 5), 4, K_LOAD, S_RESERVE},
		{"stb",   D(38, 3, 4, 0), 1, K_STORE, S_SINGLE},  {"sth",   D(44, 3, 4, 0), 2, K_STORE, S_SINGLE},
		{"stw",   D(36, 3, 4, 0), 4, K_STORE, S_SINGLE},  {"stbu",  D(39, 3, 4, 0), 1, K_STORE, S_SINGLE},
		{"sthu",  D(45, 3, 4, 0), 2, K_STORE, S_SINGLE},  {"stwu",  D(37, 3, 4, 0), 4, K_STORE, S_SINGLE},
		{"stwu-rS=rA", D(37, 4, 4, 0), 4, K_STORE, S_SINGLE},
		{"stwx",  X(151, 3, 4, 5), 4, K_STORE, S_SINGLE}, {"stwx-r0", X(151, 3, 0, 4), 4, K_STORE, S_SINGLE},
		{"stwux", X(183, 3, 4, 5), 4, K_STORE, S_SINGLE}, {"sthbrx", X(918, 3, 4, 5), 2, K_STORE, S_SINGLE},
		{"stwbrx", X(662, 3, 4, 5), 4, K_STORE, S_SINGLE},{"stfs",  D(52, 1, 4, 0), 4, K_STORE, S_SINGLE},
		{"stfd",  D(54, 1, 4, 0), 8, K_STORE, S_SINGLE},  {"stfdu", D(55, 1, 4, 0), 8, K_STORE, S_SINGLE},
		{"stfdx", X(727, 1, 4, 5), 8, K_STORE, S_SINGLE},
		{"stmw",  D(47, 29, 4, 0), 4, K_STORE, S_MULTI},  {"stvx",  X(231, 1, 4, 5), 16, K_STORE, S_ALIGNED},
		{"dcbz",  X(1014, 0, 4, 5), 32, K_STORE, S_ALIGNED},
		{"stwcx.", X(150, 3, 4, 5, 1), 4, K_STORE, S_RESERVE},
		{"cmp+lwz+beq-taken", D(32, 3, 4, 0), 4, K_LOAD, S_SINGLE, 1},
		{"cmp+lwz+beq-not",   D(32, 3, 4, 0), 4, K_LOAD, S_SINGLE, 2},
		{"cmp+lbz+beq-taken", D(34, 3, 4, 0), 1, K_LOAD, S_SINGLE, 1},
		{"cmp+lfd+beq-not",   D(50, 1, 4, 0), 8, K_LOAD, S_SINGLE, 2},
		{"cmp+stw+beq-taken", D(36, 3, 4, 0), 4, K_STORE, S_SINGLE, 1},
		{"cmp+stw+beq-not",   D(36, 3, 4, 0), 4, K_STORE, S_SINGLE, 2},
		{"cmp+sth+beq-not",   D(44, 3, 4, 0), 2, K_STORE, S_SINGLE, 2},
	};
	const uint32_t DR = 0x10u, IR = 0x20u, PR = 0x4000u, FP = 0x2000u, VEC = 0x02000000u;
	const uint32_t MSR_BASE = DR | IR | FP | VEC;
	enum Expect { E_HIT, E_FLAT, E_MISS_FILL, E_MISS_SLOW, E_MISS_ANY };
	struct Case { const char *name; Expect expect; };
	static const char *const stale_kinds[] = { "mtsr", "mtsdr1", "bat", "host-bat", "tlbie", "tlbia",
	                                           "mmio-registry", "edp-route", "edp-keep" };
	struct Snap { uint32_t regs[PPCR_MSR / 4 + 1]; uint64_t miss, fill, slow; uint64_t sites; bool ran; };
	/* Pages whose content is compared between arms. */
	const uint32_t pages[] = { P, P2, F, F2, CODE, OTHER };
	static uint8_t mem_on[6][4096], mem_off[6][4096];
	auto seed_mem = [&]() {
		for (uint32_t i = 0; i < 0x1000u; ++i) {
			host_of[P + i] = (uint8_t)(0xA0u ^ (i * 7u));  host_of[P2 + i] = (uint8_t)(0xC0u ^ (i * 5u));
			host_of[F + i] = (uint8_t)(0x30u ^ (i * 3u));  host_of[F2 + i] = (uint8_t)(0x60u ^ (i * 11u));
			host_of[OTHER + i] = (uint8_t)(0x90u ^ i);
		}
		/* the frame page right after F must differ from F2, so a straddle served from F's
		 * neighbour (the bug the straddle check prevents) is visible */
		for (uint32_t i = 0; i < 0x1000u; ++i) host_of[F + 0x1000u + i] = (uint8_t)(0xE0u ^ (i * 13u));
	};
	auto tlb_clear = [&]() {
		memset(&ns_xlate_jit_tlb, 0, sizeof ns_xlate_jit_tlb);
		ns_xlate_jit_tlb_clear_meta();
	};
	auto fill_entry = [&](uint32_t ea_page, uint32_t msr, uint32_t frame, bool store) {
		const uint64_t b = (uint64_t)(uintptr_t)(host_of + frame) - (uint64_t)ea_page;
		ns_xlate_jit_tlb_put(store ? 1u : 0u, ea_page, msr, b);
		if (store) ns_xlate_jit_tlb_put(0u, ea_page, msr, b);   /* as the real fill does */
	};
	auto counts = [&](uint64_t &miss, uint64_t &fill, uint64_t &slow) {
		uint64_t c[4]; ns_xlate_jit_test_counts(c); miss = c[0]; fill = c[1]; slow = c[3];
	};
	/* The process switch as production resolves it (prints the [XLATE] fast hit armed= line);
	 * NS_TEST_JIT_XLATE_FAST_HIT=switch stops here, for the runner's default/rollback check. */
	const bool process_switch = ns_xl_fast_hit_enabled();
	const bool dr0_switch = ns_dr0_keep_compact_enabled();
	const bool msr_hoist_switch = ns_xl_msr_hoist_enabled();
	const bool multi_fast_switch = ns_jit_multi_xlate_fast_enabled();
	const bool vec_fast_switch = ns_jit_vec_xlate_fast_enabled();
	const bool cold_flush_switch = ns_xl_cold_flush_enabled();
	const bool seq_coalesce_switch = jit_seq_span_coalesce_enabled();
	const bool ool_legacy_switch = ns_xl_ool_legacy_enabled();
	const bool hot_cold_switch = ns_xl_hot_cold_enabled();
	const bool fast_tight_switch = ns_xl_fast_tight_enabled();
	const bool leaf_fastfill_switch = ns_xl_leaf_fastfill_enabled();
	const bool leaf_straddle_switch = ns_xl_leaf_straddle_enabled();
	const bool ctlb_4way_switch = guest_xlate_ctlb_4way_enabled();
	fprintf(stderr, "[JIT-XLFH-SELFTEST] process switch=%d dr0_keep=%d msr_hoist=%d multi_fast=%d vec_fast=%d cold_flush=%d seq_coalesce=%d ool_legacy=%d hot_cold=%d fast_tight=%d leaf_fastfill=%d leaf_straddle=%d ctlb_4way=%d\n",
	        process_switch ? 1 : 0, dr0_switch ? 1 : 0, msr_hoist_switch ? 1 : 0,
	        multi_fast_switch ? 1 : 0, vec_fast_switch ? 1 : 0, cold_flush_switch ? 1 : 0,
	        seq_coalesce_switch ? 1 : 0, ool_legacy_switch ? 1 : 0, hot_cold_switch ? 1 : 0,
	        fast_tight_switch ? 1 : 0, leaf_fastfill_switch ? 1 : 0, leaf_straddle_switch ? 1 : 0,
	        ctlb_4way_switch ? 1 : 0);
	if (const char *bmode = getenv("NS_TEST_JIT_SEQ_EXT_BENCH"); bmode && *bmode) {
		/* Deterministic DR=1 XLATE loop benchmark for NS_JIT_SEQ_SPAN_EXT measurement.
		 * Syntax: NS_TEST_JIT_SEQ_EXT_BENCH=<case>:<iters> with NS_TEST_JIT_XLATE_FAST_HIT=switch */
		char bname[64] = {};
		uint32_t iters = 2000000u;
		const char *p1 = bmode;
		const char *p2 = strchr(p1, ':');
		if (p2) {
			size_t n = (size_t)(p2 - p1);
			if (n >= sizeof(bname)) n = sizeof(bname) - 1;
			memcpy(bname, p1, n);
			iters = (uint32_t)strtoul(p2 + 1, NULL, 10);
		} else {
			snprintf(bname, sizeof(bname), "%s", p1);
		}
		auto rlwinm_op = [](uint32_t ra_r, uint32_t rs_r, uint32_t sh, uint32_t mb, uint32_t me) -> uint32_t {
			return (21u << 26) | (rs_r << 21) | (ra_r << 16) | (sh << 11) | (mb << 6) | (me << 1);
		};
		auto bdnz_op = [](int32_t byte_off) -> uint32_t {
			return (16u << 26) | (16u << 21) | ((uint32_t)byte_off & 0xfffcu);
		};
		uint32_t prog[34];
		unsigned n_prog = 0;
		const bool nj_reach = !strcmp(bname, "nj-reach");
		if (nj_reach) {
			prog[n_prog++] = (4u << 26) | (1u << 16) | (2u << 11) | 10u; /* vaddfp v0,v1,v2 */
			const unsigned loads = hot_cold_switch ? 16u : 32u;
			for (unsigned k = 0; k < loads; ++k)
				prog[n_prog++] = D(32, 4 + k % 8, 3, 4 * k);
			prog[n_prog++] = 0x4E800020u; /* blr */
		} else if (!strcmp(bname, "rmw-4x-lwzu")) {
			const uint32_t p[] = {
				D(33, 4, 3, 4), D(14, 4, 4, 1), D(36, 4, 3, 0),
				D(33, 5, 3, 4), D(14, 5, 5, 1), D(36, 5, 3, 0),
				D(33, 6, 3, 4), D(14, 6, 6, 1), D(36, 6, 3, 0),
				D(33, 7, 3, 4), D(14, 7, 7, 1), D(36, 7, 3, 0),
				D(14, 3, 3, -16),
				bdnz_op(-52),
				0x4E800020u,
			};
			n_prog = (unsigned)(sizeof(p) / sizeof(p[0]));
			memcpy(prog, p, sizeof(p));
		} else if (!strcmp(bname, "chained-4x-lwzu")) {
			const uint32_t p[] = {
				D(33, 4, 3, 4), D(33, 5, 3, 4), D(33, 6, 3, 4), D(33, 7, 3, 4),
				X(266, 8, 8, 4), X(266, 8, 8, 5), X(266, 8, 8, 6), X(266, 8, 8, 7),
				D(14, 3, 3, -16),
				bdnz_op(-36),
				0x4E800020u,
			};
			n_prog = (unsigned)(sizeof(p) / sizeof(p[0]));
			memcpy(prog, p, sizeof(p));
		} else if (!strcmp(bname, "struct-rmw-rlwinm")) {
			const uint32_t p[] = {
				D(32, 4, 3, 0), rlwinm_op(4, 4, 1, 0, 30), D(36, 4, 3, 0),
				D(32, 5, 3, 4), D(14, 5, 5, 3), D(36, 5, 3, 4),
				bdnz_op(-24),
				0x4E800020u,
			};
			n_prog = (unsigned)(sizeof(p) / sizeof(p[0]));
			memcpy(prog, p, sizeof(p));
		} else {
			fprintf(stderr, "[SEQ-EXT-BENCH] unknown case=%s\n", bname);
			return false;
		}
		seed_mem();
		const uint32_t old_armed_b = ns_xlate_armed;
		auto *old_td_b = ns_xlate_jit_test_data;
		ns_xlate_armed = 1;
		ns_xlate_jit_test_data = xlfh_fx_data;
		s_xlfh_fx_page[0] = P; s_xlfh_fx_frame[0] = host_of + F;
		s_xlfh_fx_page[1] = P2; s_xlfh_fx_frame[1] = host_of + F2;
		s_xlfh_fx_readonly = false;
		s_xlfh_fx_msr = &raw[PPCR_MSR / 4];
		tlb_clear();
		fill_entry(P, MSR_BASE, F, true);
		for (unsigned k = 0; k < n_prog; ++k) put(CODE + k * 4u, prog[k]);
		ppc_jit_aarch64_flush();
		const bool ext_on = jit_seq_span_ext_enabled();
		uint32_t *wp0 = jit_cache_wp;
		ppc_jit_block b = {};
		ppc_jit_aarch64_xlate_prepare(CODE, (CODE & 0xfffff000u) | 1u, host_of + (CODE & 0xfffff000u));
		s_test_seq_nj_reach = nj_reach;
		bool cok = ppc_jit_aarch64_compile(CODE, ram, size, &b) && b.code;
		s_test_seq_nj_reach = false;
		ppc_jit_aarch64_xlate_done(CODE, (CODE & 0xfffff000u) | 1u);
		if (nj_reach) {
			ns_xlate_jit_test_data = old_td_b;
			ns_xlate_armed = old_armed_b;
			fprintf(stderr, "[SEQ-NJ-REACH] hot_cold=%d loads=%u compiled=%d complete=%d runs=%llu census=%d\n",
			        (int)hot_cold_switch, n_prog - 2, b.n_insns, (int)b.complete,
			        (unsigned long long)s_xl_seq_runs, (int)jit_exit_census_armed());
			return cok && b.complete && b.n_insns > 1 && b.n_insns < (int)n_prog;
		}
		fprintf(stderr, "[SEQ-EXT-TAIL] emitted=%zu budget=%zu census=%d tight=%d\n",
		        s_seq_last_tail_bytes, s_seq_last_tail_budget, (int)jit_exit_census_armed(), (int)fast_tight_switch);
		const size_t static_words = cok ? (size_t)(jit_cache_wp - wp0) : 0u;
		if (!cok) {
			ns_xlate_jit_test_data = old_td_b;
			ns_xlate_armed = old_armed_b;
			return false;
		}
		memset(raw, 0, PPCR_MSR + 4);
		raw[PPCR_GPR(3) / 4] = P + 0x100u;
		raw[PPCR_CTR / 4] = iters;
		raw[PPCR_PC / 4] = CODE;
		raw[PPCR_MSR / 4] = MSR_BASE;
		if (iters > 0) {
			register void *x0_r __asm__("x0") = regs;
			register void *x16_f __asm__("x16") = (void *)b.code;
			__asm__ volatile(
				"blr x16\n"
				: "+r"(x0_r)
				: "r"(x16_f)
				: "x1","x2","x3","x4","x5","x6","x7","x8","x9","x10","x11","x12",
				  "x13","x14","x15","x17","x30","memory","cc");
		}
		ns_xlate_jit_test_data = old_td_b;
		ns_xlate_armed = old_armed_b;
		uint64_t fhash = 14695981039346656037ull;
		for (uint32_t i = 0x100u; i < 0x120u; ++i)
			fhash = (fhash ^ host_of[F + i]) * 1099511628211ull;
		fprintf(stderr, "[SEQ-EXT-BENCH] case=%s ext=%d static_words=%zu iters=%u r3=%08x r4=%08x r8=%08x fhash=%016llx ext_runs=%llu rmw=%llu upd=%llu\n",
		        bname, ext_on ? 1 : 0, static_words, iters,
		        raw[PPCR_GPR(3) / 4], raw[PPCR_GPR(4) / 4], raw[PPCR_GPR(8) / 4],
		        (unsigned long long)fhash,
		        (unsigned long long)s_xl_seq_ext_runs,
		        (unsigned long long)s_xl_seq_ext_rmw_runs,
		        (unsigned long long)s_xl_seq_ext_update_runs);
		return true;
	}
	if (const char *mode = getenv("NS_TEST_JIT_XLATE_FAST_HIT"); mode && !strcmp(mode, "switch"))
		return true;
	const bool wp3_fixture = getenv("NS_TEST_JIT_WP3_ARENA_CENSUS") != NULL;
	if (wp3_fixture && (!getenv("NS_CONTRACT_TRIPWIRE") ||
	                    strcmp(getenv("NS_CONTRACT_TRIPWIRE"), "1"))) {
		fprintf(stderr, "[JIT-WP3-ARENA-SELFTEST] REFUSED tripwire not armed\n");
		return false;
	}
	const bool old_wp3_force = s_wp3_arena_fixture_force;
	const bool old_wp3_drop = s_wp3_arena_fixture_drop;
	s_wp3_arena_fixture_force = wp3_fixture;
	s_wp3_arena_fixture_drop = wp3_fixture && getenv("NS_TEST_JIT_WP3_ARENA_DROP");
	if (wp3_fixture && !wp3_arena_emitter_fixture(jit)) {
		s_wp3_arena_fixture_force = old_wp3_force;
		s_wp3_arena_fixture_drop = old_wp3_drop;
		return false;
	}
	unsigned wp3_checks = 0, wp3_failures = 0;
	const uint32_t old_armed = ns_xlate_armed;
	const int old_fast = s_xl_fast_hit, old_drop = s_xlfh_test_drop;
	int mutant = -1;
	int mh_mutant = 0;
	int seq_mutant = SEQ_COAL_MUT_NONE;
	int ft_mutant = 0;
	int cf_mutant = XL_COLD_FLUSH_MUT_NONE;
	if (const char *m = getenv("NS_TEST_JIT_XLATE_FAST_HIT_MUTANT")) {
		static const char *const names[XLFH_DROP_COUNT] = { "dr", "straddle", "pr", "tag", "aperture", "table",
		                                                    "flags", "abs" };
		if (!strcmp(m, "msr_drop")) {
			mh_mutant = 1;
			fprintf(stderr, "[JIT-XLFH-SELFTEST] msr_hoist_mutant=%s (%d)\n", m, mh_mutant);
		} else if (!strcmp(m, "msr_prechain")) {
			mh_mutant = 2;
			fprintf(stderr, "[JIT-XLFH-SELFTEST] msr_hoist_mutant=%s (%d)\n", m, mh_mutant);
		} else if (!strcmp(m, "seq_coalesce_drop_span_page")) {
			seq_mutant = SEQ_COAL_MUT_DROP_SPAN_PAGE;
			fprintf(stderr, "[JIT-XLFH-SELFTEST] seq_coalesce_mutant=%s (%d)\n", m, seq_mutant);
		} else if (!strcmp(m, "seq_coalesce_store_after_load")) {
			seq_mutant = SEQ_COAL_MUT_STORE_AFTER_LOAD;
			fprintf(stderr, "[JIT-XLFH-SELFTEST] seq_coalesce_mutant=%s (%d)\n", m, seq_mutant);
		} else if (!strcmp(m, "seq_coalesce_keep_nzcv_restore")) {
			seq_mutant = SEQ_COAL_MUT_DROP_KEEP_NZCV;
			fprintf(stderr, "[JIT-XLFH-SELFTEST] seq_coalesce_mutant=%s (%d)\n", m, seq_mutant);
		} else if (!strcmp(m, "ea_wrap_cold_drop")) {
			ft_mutant = 1;
			fprintf(stderr, "[JIT-XLFH-SELFTEST] fast_tight_mutant=%s (%d)\n", m, ft_mutant);
		} else if (!strcmp(m, "tlb_hoist_clobber")) {
			ft_mutant = 2;
			fprintf(stderr, "[JIT-XLFH-SELFTEST] fast_tight_mutant=%s (%d)\n", m, ft_mutant);
		} else if (!strcmp(m, "cold_flush_drop_slow")) {
			cf_mutant = XL_COLD_FLUSH_MUT_DROP_SLOW_FLUSH;
			fprintf(stderr, "[JIT-XLFH-SELFTEST] cold_flush_mutant=%s (%d)\n", m, cf_mutant);
		} else if (!strcmp(m, "cold_flush_update_clobber")) {
			cf_mutant = XL_COLD_FLUSH_MUT_UPDATE_CLOBBER;
			fprintf(stderr, "[JIT-XLFH-SELFTEST] cold_flush_mutant=%s (%d)\n", m, cf_mutant);
		} else {
			for (int i = 0; i < XLFH_DROP_COUNT; ++i) if (!strcmp(m, names[i])) mutant = i;
			fprintf(stderr, "[JIT-XLFH-SELFTEST] mutant=%s (%d)\n", m, mutant);
			if (mutant < 0) {
				s_wp3_arena_fixture_force = old_wp3_force;
				s_wp3_arena_fixture_drop = old_wp3_drop;
				return false;
			}
		}
	}
	ns_xlate_jit_test_data = xlfh_fx_data;
	s_xlfh_fx_msr = &raw[PPCR_MSR / 4];
	/* One run: set up the case, compile the one-instruction block, run it, snapshot. */
	auto run = [&](const Form &f, const char *cname, int arm, uint32_t ea, Snap &s, uint8_t (*mem)[4096],
	               bool rerun) -> bool {
		const bool store = f.kind == K_STORE;
		uint32_t msr = MSR_BASE;
		ns_xlate_armed = 1;
		s_xl_fast_hit = arm;
		s_xlfh_test_drop = arm == 1 ? mutant : -1;
		if (!rerun) {
			seed_mem();
			tlb_clear();
			s_xlfh_fx_page[0] = P; s_xlfh_fx_page[1] = P2;
			s_xlfh_fx_frame[0] = host_of + F; s_xlfh_fx_frame[1] = host_of + F2;
			s_xlfh_fx_readonly = false;
			const char *c = cname;
			if (!strcmp(c, "stale-edp-keep")) {
				// An aperture keep answer cached before EDP publication.
				ns_xlate_jit_tlb_put(store ? 1u : 0u, P, msr, 0);
			} else if (!strcmp(c, "hit") || !strcmp(c, "dr0") || !strcmp(c, "unaligned") || !strncmp(c, "stale-", 6)) {
				fill_entry(P, msr, F, store);
			} else if (!strcmp(c, "aperture")) {
				ns_xlate_jit_tlb_put(store ? 1u : 0u, P, msr, 0);
			} else if (!strcmp(c, "pr-0to1")) {
				fill_entry(P, msr & ~PR, F, store);
			} else if (!strcmp(c, "pr-1to0")) {
				fill_entry(P, msr | PR, F, store);
			} else if (!strcmp(c, "other-page")) {
				fill_entry(OTHER, msr, F, store);
			} else if (!strcmp(c, "tag-only")) {
				fill_entry(P, msr, F, store);
				ns_xlate_jit_tlb.ld[(P >> 12) & (NS_XLATE_JIT_TLB_LD_ENTRIES - 1u)].ftag = 0;
				ns_xlate_jit_tlb.st[(P >> 12) & (NS_XLATE_JIT_TLB_ST_ENTRIES - 1u)].ftag = 0;
			} else if (!strcmp(c, "straddle")) {
				fill_entry(P, msr, F, store); fill_entry(P2, msr, F2, store);
			} else if (!strcmp(c, "readonly")) {
				fill_entry(P, msr, F, false);
				s_xlfh_fx_readonly = true;
			} else if (!strcmp(c, "code-page")) {
				fill_entry(P, msr, CODE & 0xfffff000u, store);
				s_xlfh_fx_frame[0] = host_of + (CODE & 0xfffff000u);
			}
			if (!strncmp(c, "stale-", 6) && !ns_xlate_jit_test_flush(c + 6, ea, msr))
				return false;
			if (!strcmp(c, "dr0")) msr &= ~DR;
			if (!strcmp(c, "pr-0to1")) msr |= PR;
			/* the block: <access> ; b +0x100 (not compiled: returns to the caller), or the
			 * compare/access/branch shape (cc, above) */
			if (f.cc) {
				put(CODE, X(0, 0, 6, 7));                  /* cmpw cr0,r6,r7 */
				put(CODE + 4, f.op);
				put(CODE + 8, 0x41820040u);                /* beq +0x40 */
				put(CODE + 12, 0x48000000u | 0x100u);      /* b +0x100 */
			} else {
				put(CODE, f.op);
				put(CODE + 4, 0x48000000u | 0x100u);
			}
			ppc_jit_aarch64_flush();
		}
		memset(raw, 0, PPCR_MSR);
		raw[PPCR_GPR(3) / 4] = 0x11223344u;
		raw[PPCR_GPR(4) / 4] = ea - ((f.op >> 26) != 31 ? (uint32_t)(int32_t)(int16_t)(f.op & 0xffffu) : 0u);
		raw[PPCR_GPR(5) / 4] = 0;
		raw[PPCR_GPR(6) / 4] = 5; raw[PPCR_GPR(7) / 4] = f.cc == 1 ? 5u : 9u;
		raw[PPCR_GPR(29) / 4] = 0x29292929u; raw[PPCR_GPR(30) / 4] = 0x30303030u; raw[PPCR_GPR(31) / 4] = 0x31313131u;
		if (!strcmp(f.name, "lwzx-r0") || !strcmp(f.name, "stwx-r0")) raw[PPCR_GPR(0) / 4] = 0x0badf00du;
		raw[PPCR_FPR(1) / 4] = 0x400921fbu; raw[PPCR_FPR(1) / 4 + 1] = 0x54442d18u;
		for (int i = 0; i < 4; ++i) raw[PPCR_VR(1) / 4 + i] = 0x01020304u * (uint32_t)(i + 1);
		raw[PPCR_RESERVE_VALID / 4] = 1; raw[PPCR_RESERVE_ADDR / 4] = ea & ~3u;
		raw[PPCR_PC / 4] = CODE;
		uint32_t msr_run = MSR_BASE;
		if (!strcmp(cname, "dr0")) msr_run &= ~DR;
		if (!strcmp(cname, "pr-0to1")) msr_run |= PR;
		raw[PPCR_MSR / 4] = msr_run;
		const uint64_t sites0 = s_xlfh_sites + s_xlfh_overlay_sites;
		ppc_jit_block b = {};
		if (!rerun) {
			ppc_jit_aarch64_xlate_prepare(CODE, (CODE & 0xfffff000u) | 1u, host_of + (CODE & 0xfffff000u));
			const bool ok = ppc_jit_aarch64_compile(CODE, ram, size, &b) && b.code;
			ppc_jit_aarch64_xlate_done(CODE, (CODE & 0xfffff000u) | 1u);
			if (!ok) return false;
		} else {
			b.code = (uint32_t *)(void *)ppc_jit_aarch64_lookup_fast(CODE);
			if (!b.code) return false;
		}
		s.sites = s_xlfh_sites + s_xlfh_overlay_sites - sites0;
		uint64_t m0, f0, sl0, m1, f1, sl1;
		counts(m0, f0, sl0);
		fprintf(stderr, "[JIT-XLFH-SELFTEST] RUNNING case=%s/%s arm=%d\n", f.name, cname, arm);
		NsWp3ArenaCensus &wp3 = ns_wp3_arena_census();
		const uint64_t before_wp3 = wp3.attempts[store ? 1 : 0];
		ppc_jit_invoke((ppc_jit_entry_fn)(void *)b.code, regs);
		/* The single-access cases exercise both the legacy overlay and WP6 hit
		 * path. A hit/fill without a bump exposes instrumentation placed after
		 * either path's branch; no guest state is written by the observer. */
		if (wp3_fixture && !s_wp3_arena_fixture_drop && (!strcmp(f.name, "lbz") || !strcmp(f.name, "lwz") ||
		                    !strcmp(f.name, "stw") || !strcmp(f.name, "dcbz")) &&
		    (!strcmp(cname, "hit") || !strcmp(cname, "fill"))) {
			++wp3_checks;
			if (wp3.attempts[store ? 1 : 0] == before_wp3) ++wp3_failures;
		}

		fprintf(stderr, "[JIT-XLFH-SELFTEST] DONE case=%s/%s arm=%d\n", f.name, cname, arm);
		counts(m1, f1, sl1);
		s.miss = m1 - m0; s.fill = f1 - f0; s.slow = sl1 - sl0;
		memcpy(s.regs, raw, sizeof s.regs);
		for (int i = 0; i < 6; ++i) memcpy(mem[i], host_of + pages[i], 4096);
		s.ran = true;
		return true;
	};
	int n_pass = 0, n_fail = 0, n_cases = 0;
	auto check = [&](bool ok, const Form &f, const char *c, const char *why) {
		if (!ok) {
			fprintf(stderr, "[JIT-XLFH-SELFTEST] FAIL case=%s/%s reason=%s\n", f.name, c, why);
			++n_fail;
		}
		return ok;
	};
	/* Compare the same translated path with its observer emitted and suppressed.
	 * Both arms compile and run the real access, rather than comparing only two
	 * routing implementations which both carry the observer. */
	unsigned wp3_diff_checks = 0, wp3_diff_failures = 0;
	if (wp3_fixture && !s_wp3_arena_fixture_drop) {
		for (const Form &f : forms) {
			if (strcmp(f.name, "lbz") && strcmp(f.name, "lwz") &&
			    strcmp(f.name, "stw") && strcmp(f.name, "dcbz")) continue;
			for (const char *c : {"hit", "fill"}) for (int arm = 0; arm < 2; ++arm) {
				Snap observed = {}, suppressed = {};
				NsWp3ArenaCensus &wp3 = ns_wp3_arena_census();
				const int side = f.kind == K_STORE ? 1 : 0;
				const uint64_t start = wp3.attempts[side];
				s_wp3_arena_fixture_drop = false;
				bool ok = run(f, c, arm, P + 0x100u, observed, mem_on, false);
				const uint64_t after_on = wp3.attempts[side];
				s_wp3_arena_fixture_drop = true;
				ok = run(f, c, arm, P + 0x100u, suppressed, mem_off, false) && ok;
				s_wp3_arena_fixture_drop = false;
				++wp3_diff_checks;
				if (!ok || after_on <= start || wp3.attempts[side] != after_on ||
				    memcmp(observed.regs, suppressed.regs, sizeof observed.regs) ||
				    memcmp(mem_on, mem_off, sizeof mem_on) || observed.miss != suppressed.miss ||
				    observed.fill != suppressed.fill || observed.slow != suppressed.slow) {
					++wp3_diff_failures;
					fprintf(stderr, "[JIT-WP3-ARENA-DIFF] FAIL form=%s case=%s arm=%d\n", f.name, c, arm);
				}
			}
		}
		fprintf(stderr, "[JIT-WP3-ARENA-DIFF] checks=%u failures=%u\n", wp3_diff_checks, wp3_diff_failures);
	}
	/* Per-form results for the cross-case data checks. */
	for (const Form &f : forms) {
		const bool store = f.kind == K_STORE;
		uint32_t a_hit[PPCR_MSR / 4 + 1] = {0}, a_dr0[PPCR_MSR / 4 + 1] = {0};
		bool have_hit = false, have_dr0 = false;
		std::vector<std::pair<std::string, Expect>> cases;
		cases.push_back({"hit", E_HIT});
		cases.push_back({"fill", E_MISS_FILL});
		cases.push_back({"dr0", E_FLAT});
		cases.push_back({"aperture", E_FLAT});
		cases.push_back({"pr-0to1", E_MISS_FILL});
		cases.push_back({"pr-1to0", E_MISS_FILL});
		cases.push_back({"other-page", E_MISS_FILL});
		cases.push_back({"tag-only", E_MISS_FILL});
		for (const char *k : stale_kinds) cases.push_back({std::string("stale-") + k, E_MISS_FILL});
		if (f.shape == S_SINGLE && f.width > 1) {
			cases.push_back({"straddle", E_MISS_SLOW});
			cases.push_back({"unaligned", E_HIT});
		}
		/* No EA-wrap case (EA 0xfffffffe, width 4): in this fixture the miss stub answers that page
		 * "keep route" before asking the fixture map (its MMIO/aperture span checks), and the legacy
		 * flat access then faults the host in BOTH arms.  The wrap is covered by the comparator
		 * argument at ns_xlate_jit_ftag: the last byte's page (0) differs from slot 1023's page. */
		if (store) {
			cases.push_back({"readonly", E_MISS_SLOW});
			cases.push_back({"code-page", E_HIT});
		}
		for (auto &cp : cases) {
			const char *c = cp.first.c_str();
			Expect ex = cp.second;
			uint32_t ea = P + 0x100u;
			if (!strcmp(c, "straddle")) ea = P + 0x1000u - (f.width / 2u);
			if (!strcmp(c, "unaligned")) ea = P + 0x101u;
			/* frame = the CODE page: the store lands on the running block's own `b` word (CODE+4) */
			if (!strcmp(c, "code-page")) ea = P + (CODE & 0xfffu) + 4u;
			/* the "fill" case also re-runs the compiled block, which must now hit */
			Snap on = {}, off = {}, on2 = {}, off2 = {};
			++n_cases;
			bool ok = run(f, c, 0, ea, off, mem_off, false);
			if (ok && !strcmp(c, "fill")) ok = run(f, c, 0, ea, off2, mem_off, true);
			static uint8_t keep_off[6][4096];
			memcpy(keep_off, mem_off, sizeof keep_off);
			ok = ok && run(f, c, 1, ea, on, mem_on, false);
			if (ok && !strcmp(c, "fill")) ok = run(f, c, 1, ea, on2, mem_on, true);
			if (!check(ok, f, c, "setup-or-compile")) continue;
			const Snap &fo = strcmp(c, "fill") ? off : off2, &fn = strcmp(c, "fill") ? on : on2;
			bool good = true;
			good &= check(memcmp(fo.regs, fn.regs, sizeof fo.regs) == 0, f, c, "registers-differ-on-vs-off");
			good &= check(memcmp(keep_off, mem_on, sizeof keep_off) == 0, f, c, "memory-differs-on-vs-off");
			const bool multi_fast_on = (f.shape == S_MULTI) && ns_jit_multi_xlate_fast_enabled() &&
			                           !wp3_fixture && mutant < 0;
			const bool vec_fast_on = (f.op == X(103, 1, 4, 5) || f.op == X(231, 1, 4, 5)) &&
			                         ns_jit_vec_xlate_fast_enabled() && !wp3_fixture && mutant < 0;
			const bool sites_ok = (multi_fast_on || vec_fast_on)
			    ? (on.sites >= 1 && off.sites >= 1)
			    : (on.sites == off.sites && (f.shape == S_MULTI || f.op == X(103, 1, 4, 5) || f.op == X(231, 1, 4, 5) ? on.sites >= 1 : on.sites == 1));
			if (!check(sites_ok, f, c, "translated-site-count")) {
				good = false;
				fprintf(stderr, "[JIT-XLFH-SELFTEST] sites on=%llu off=%llu\n", (unsigned long long)on.sites,
				        (unsigned long long)off.sites);
			}
			const Snap *arms[2] = { &off, &on };
			for (int a = 0; a < 2; ++a) {
				const Snap &s = *arms[a];
				/* tag-only is a property of the fast path's own tag: the overlay compares the old
				 * tag, which this case leaves valid, so the overlay hits on it. */
				const Expect ea_ex = (!strcmp(c, "tag-only") && a == 0) ? E_HIT : ex;
				switch (ea_ex) {
				case E_HIT: case E_FLAT:
					good &= check(s.miss == 0 && s.slow == 0, f, c, a ? "on-route-not-hit" : "off-route-not-hit");
					break;
				case E_MISS_FILL:
					good &= check(s.miss == 1 && s.fill == 1 && s.slow == 0, f, c, a ? "on-not-miss-fill" : "off-not-miss-fill");
					break;
				case E_MISS_SLOW:
					good &= check(s.miss == 1 && s.slow == 1, f, c, a ? "on-not-miss-slow" : "off-not-miss-slow");
					break;
				default: break;
				}
			}
			if (!strcmp(c, "fill"))
				good &= check(on2.miss == 0 && off2.miss == 0, f, c, "refill-did-not-hit");
			if (f.cc) {
				/* the architectural outcome, per arm: beq taken iff r6 == r7, CR0[EQ] likewise */
				/* When same-page EBB is off, bc ends the block at CODE + 12u; when on, a
				 * not-taken bc continues into CODE + 12u (`b +0x100`) and exits at +0x10c. */
				const uint32_t want_pc = f.cc == 1
					? (CODE + 8u + 0x40u)
					: (jit_same_page_ebb_enabled() ? (CODE + 12u + 0x100u) : (CODE + 12u));
				const Snap *ccs[4] = { &off, &on, &off2, &on2 };
				for (int a = 0; a < 4; ++a) {
					if (!ccs[a]->ran) continue;
					const uint32_t pc_out = ccs[a]->regs[PPCR_PC / 4], cr = ccs[a]->regs[PPCR_CR / 4];
					/* a slow exit ends the block after re-running the access, before the beq */
					if (ex != E_MISS_SLOW)
						good &= check(pc_out == want_pc, f, c, (a & 1) ? "on-branch-wrong" : "off-branch-wrong");
					good &= check(((cr >> 29) & 1u) == (f.cc == 1 ? 1u : 0u), f, c,
					              (a & 1) ? "on-cr0-eq-wrong" : "off-cr0-eq-wrong");
				}
			}
			if (!strcmp(c, "hit") && good) { memcpy(a_hit, on.regs, sizeof a_hit); have_hit = true; }
			if (!strcmp(c, "dr0") && good) { memcpy(a_dr0, on.regs, sizeof a_dr0); have_dr0 = true; }
			/* where the data went: a store on a translated route writes the frame and leaves the
			 * flat page; a flat route does the opposite (index 0 = P, 2 = F). */
			if (store && (ex == E_HIT || ex == E_FLAT || ex == E_MISS_FILL) && strcmp(c, "code-page")) {
				seed_mem();
				const bool flat = ex == E_FLAT;
				const bool p_changed = memcmp(mem_on[0], host_of + P, 4096) != 0;
				const bool f_changed = memcmp(mem_on[2], host_of + F, 4096) != 0;
				good &= check(p_changed == flat && f_changed == !flat, f, c,
				              flat ? "store-not-flat" : "store-not-to-frame");
			}
			if (!strcmp(f.name, "stwcx.")) {
				good &= check(fn.regs[PPCR_RESERVE_VALID / 4] == 0u, f, c, "stwcx-reserve-not-cleared");
				good &= check(((fn.regs[PPCR_CR / 4] >> 29) & 1u) == 1u, f, c, "stwcx-cr0-eq-wrong");
				if (!strcmp(c, "readonly")) {
					seed_mem();
					const bool p_changed = memcmp(mem_on[0], host_of + P, 4096) != 0;
					good &= check(p_changed, f, c, "stwcx-readonly-store-skipped");
				}
			}
			if (good) {
				++n_pass;
				fprintf(stderr, "[JIT-XLFH-SELFTEST] case=%s/%s PASS miss=%llu slow=%llu\n", f.name, c,
				        (unsigned long long)on.miss, (unsigned long long)on.slow);
			}
		}
		/* a load on the translated route reads the frame, on the flat route the flat page; the
		 * two patterns differ in every byte, so the destination must differ (lwarx, lvx included). */
		if (!store && have_hit && have_dr0) {
			const bool differ = memcmp(a_hit, a_dr0, sizeof a_hit) != 0;
			if (check(differ, f, "hit-vs-dr0", "load-same-from-frame-and-flat"))
				fprintf(stderr, "[JIT-XLFH-SELFTEST] case=%s/hit-vs-dr0 PASS\n", f.name);
			++n_cases; if (differ) ++n_pass;
		}
	}
	/* #3174 Direction 2 Stage 1: multi-site W12 MSR hoist + cross-chain DR/PR flip + mutants. */
	bool mh_ok = true;
	if (mutant < 0 && !wp3_fixture) {
		const int old_mh_drop = s_xl_msr_hoist_test_drop;
		s_xl_msr_hoist_test_drop = mh_mutant;
		ns_xlate_armed = 1;
		s_xl_fast_hit = 1;
		s_xlfh_test_drop = -1;
		auto call_poison_x12 = [](void *fn, void *r, uint32_t poison) {
			register void *x0_r __asm__("x0") = r;
			register uint32_t w12_p __asm__("w12") = poison;
			register void *x16_f __asm__("x16") = fn;
			__asm__ volatile("blr x16"
			                 : "+r"(x0_r), "+r"(w12_p)
			                 : "r"(x16_f)
			                 : "x1","x2","x3","x4","x5","x6","x7","x8","x9","x10","x11",
			                   "x13","x14","x15","x17",
#if !defined(__APPLE__)
			                   "x18",
#endif
			                   "x30","memory","cc");
		};
		/* Invoke a block's chain_code directly inside a standard JIT callee-saved frame
		 * with x19 = JIT_MEM_BASE, x20 = regs, and x12 poisoned to simulate a predecessor
		 * block whose DR or PR differed from the current regs->msr. */
		auto call_chain_poison_x12 = [](void *chain_fn, void *r, uint64_t membase, uint32_t poison) {
			register void *x0_r __asm__("x0") = r;
			register uint64_t x1_m __asm__("x1") = membase;
			register uint32_t w2_p __asm__("w2") = poison;
			register void *x3_f __asm__("x3") = chain_fn;
			__asm__ volatile(
				"stp x29, x30, [sp, #-16]!\n"
				"adr x30, 1f\n"
				"stp x29, x30, [sp, #-16]!\n"
				"stp x19, x20, [sp, #-16]!\n"
				"stp x21, x22, [sp, #-16]!\n"
				"stp x23, x24, [sp, #-16]!\n"
				"stp x25, x26, [sp, #-16]!\n"
				"stp x27, x28, [sp, #-16]!\n"
				"mov x20, x0\n"
				"mov x19, x1\n"
				"mov w12, w2\n"
				"br x3\n"
				"1:\n"
				"ldp x29, x30, [sp], #16\n"
				: "+r"(x0_r), "+r"(x1_m), "+r"(w2_p), "+r"(x3_f)
				:
				: "x4","x5","x6","x7","x8","x9","x10","x11","x12",
				  "x13","x14","x15","x16","x17",
#if !defined(__APPLE__)
				  "x18",
#endif
				  "v0","v1","v2","v3","v4","v5","v6","v7",
				  "v8","v9","v10","v11","v12","v13","v14","v15",
				  "v16","v17","v18","v19","v20","v21","v22","v23",
				  "v24","v25","v26","v27","v28","v29","v30","v31",
				  "memory","cc");
		};
		/* Compile a 2-load block: lwz r3,0(r4) ; lwz r6,4(r4) ; b +0x100 */
		seed_mem();
		tlb_clear();
		s_xlfh_fx_page[0] = P; s_xlfh_fx_page[1] = P2;
		s_xlfh_fx_frame[0] = host_of + F; s_xlfh_fx_frame[1] = host_of + F2;
		s_xlfh_fx_readonly = false;
		fill_entry(P, MSR_BASE, F, false);
		put(CODE,     D(32, 3, 4, 0));
		put(CODE + 4, D(32, 6, 4, 4));
		put(CODE + 8, 0x48000000u | 0x100u);
		ppc_jit_aarch64_flush();
		ppc_jit_block mb = {};
		const uint64_t mh_b0 = s_xl_msr_hoist_blocks, mh_s0 = s_xl_msr_hoist_sites;
		ppc_jit_aarch64_xlate_prepare(CODE, (CODE & 0xfffff000u) | 1u, host_of + (CODE & 0xfffff000u));
		const bool mok = ppc_jit_aarch64_compile(CODE, ram, size, &mb) && mb.code && mb.chain_code;
		ppc_jit_aarch64_xlate_done(CODE, (CODE & 0xfffff000u) | 1u);
		const uint32_t want_w0 = ((uint32_t)host_of[F + 0x100u] << 24) | ((uint32_t)host_of[F + 0x101u] << 16) |
		                         ((uint32_t)host_of[F + 0x102u] << 8) | host_of[F + 0x103u];
		const uint32_t want_w1 = ((uint32_t)host_of[F + 0x104u] << 24) | ((uint32_t)host_of[F + 0x105u] << 16) |
		                         ((uint32_t)host_of[F + 0x106u] << 8) | host_of[F + 0x107u];
		if (!mok) {
			mh_ok = false;
			fprintf(stderr, "[JIT-XLFH-SELFTEST] FAIL case=msr-hoist/compile\n");
		} else {
			if (s_xl_msr_hoist == 1 && (s_xl_msr_hoist_blocks <= mh_b0 || s_xl_msr_hoist_sites < mh_s0 + 2)) {
				mh_ok = false;
				fprintf(stderr, "[JIT-XLFH-SELFTEST] FAIL case=msr-hoist/not-hoisted\n");
			}
			/* Case A: ABI entry with x12 poisoned to DR=0 while regs->msr has DR=1 */
			memset(raw, 0, PPCR_MSR);
			raw[PPCR_GPR(4) / 4] = P + 0x100u;
			raw[PPCR_PC / 4] = CODE;
			raw[PPCR_MSR / 4] = MSR_BASE;
			call_poison_x12((void *)mb.code, regs, MSR_BASE & ~DR);
			if (raw[PPCR_GPR(3) / 4] != want_w0 || raw[PPCR_GPR(6) / 4] != want_w1) {
				mh_ok = false;
				fprintf(stderr, "[JIT-XLFH-SELFTEST] FAIL case=msr-hoist/abi-poison got=%08x,%08x want=%08x,%08x\n",
				        raw[PPCR_GPR(3) / 4], raw[PPCR_GPR(6) / 4], want_w0, want_w1);
			} else {
				fprintf(stderr, "[JIT-XLFH-SELFTEST] case=msr-hoist/abi-poison PASS\n");
			}
			/* Case B: chain_code entry with x12 poisoned to DR=0 (cross-chain DR flip) */
			memset(raw, 0, PPCR_MSR);
			raw[PPCR_GPR(4) / 4] = P + 0x100u;
			raw[PPCR_PC / 4] = CODE;
			raw[PPCR_MSR / 4] = MSR_BASE;
			call_chain_poison_x12((void *)mb.chain_code, regs, (uint64_t)JIT_MEM_BASE, MSR_BASE & ~DR);
			if (raw[PPCR_GPR(3) / 4] != want_w0 || raw[PPCR_GPR(6) / 4] != want_w1) {
				mh_ok = false;
				fprintf(stderr, "[JIT-XLFH-SELFTEST] FAIL case=msr-hoist/chain-dr-flip got=%08x,%08x want=%08x,%08x\n",
				        raw[PPCR_GPR(3) / 4], raw[PPCR_GPR(6) / 4], want_w0, want_w1);
			} else {
				fprintf(stderr, "[JIT-XLFH-SELFTEST] case=msr-hoist/chain-dr-flip PASS\n");
			}
			/* Case C: chain_code entry with x12 poisoned to PR=1 while TLB holds PR=0 (cross-chain PR flip) */
			uint64_t pm0, pf0, psl0, pm1, pf1, psl1;
			counts(pm0, pf0, psl0);
			memset(raw, 0, PPCR_MSR);
			raw[PPCR_GPR(4) / 4] = P + 0x100u;
			raw[PPCR_PC / 4] = CODE;
			raw[PPCR_MSR / 4] = MSR_BASE;
			call_chain_poison_x12((void *)mb.chain_code, regs, (uint64_t)JIT_MEM_BASE, MSR_BASE | PR);
			counts(pm1, pf1, psl1);
			if (raw[PPCR_GPR(3) / 4] != want_w0 || raw[PPCR_GPR(6) / 4] != want_w1 || pm1 != pm0) {
				mh_ok = false;
				fprintf(stderr, "[JIT-XLFH-SELFTEST] FAIL case=msr-hoist/chain-pr-flip miss=%llu\n",
				        (unsigned long long)(pm1 - pm0));
			} else {
				fprintf(stderr, "[JIT-XLFH-SELFTEST] case=msr-hoist/chain-pr-flip PASS\n");
			}
			/* Case D: mid-block W12 clobber + emit_xl_msr_hoist_reload_if_active() before insn 1 */
			if (mh_mutant == 0) {
				ppc_jit_aarch64_flush();
				ppc_jit_block rb = {};
				const uint64_t r0 = s_xl_msr_hoist_reloads;
				s_xl_msr_hoist_test_clobber_mid = true;
				ppc_jit_aarch64_xlate_prepare(CODE, (CODE & 0xfffff000u) | 1u, host_of + (CODE & 0xfffff000u));
				const bool rok = ppc_jit_aarch64_compile(CODE, ram, size, &rb) && rb.code;
				ppc_jit_aarch64_xlate_done(CODE, (CODE & 0xfffff000u) | 1u);
				s_xl_msr_hoist_test_clobber_mid = false;
				memset(raw, 0, PPCR_MSR);
				raw[PPCR_GPR(4) / 4] = P + 0x100u;
				raw[PPCR_PC / 4] = CODE;
				raw[PPCR_MSR / 4] = MSR_BASE;
				if (rok) ppc_jit_invoke((ppc_jit_entry_fn)(void *)rb.code, regs);
				const bool r_cnt_ok = (s_xl_msr_hoist == 1) ? (s_xl_msr_hoist_reloads > r0) : (s_xl_msr_hoist_reloads == r0);
				if (!rok || !r_cnt_ok || raw[PPCR_GPR(3) / 4] != want_w0 || raw[PPCR_GPR(6) / 4] != want_w1) {
					mh_ok = false;
					fprintf(stderr, "[JIT-XLFH-SELFTEST] FAIL case=msr-hoist/mid-block-reload rok=%d reloads=%llu got=%08x,%08x\n",
					        rok ? 1 : 0, (unsigned long long)(s_xl_msr_hoist_reloads - r0),
					        raw[PPCR_GPR(3) / 4], raw[PPCR_GPR(6) / 4]);
				} else {
					fprintf(stderr, "[JIT-XLFH-SELFTEST] case=msr-hoist/mid-block-reload PASS\n");
				}
				/* Case E: early `return false` after hoisting W12 (jit_bc_insert failure)
				 * must clear s_xl_msr_hoisted so it cannot leak into the next block's prologue. */
				ppc_jit_aarch64_flush();
				ppc_jit_block ab = {};
				const uint64_t mh_b0 = s_xl_msr_hoist_blocks;
				jit_bc_fail_next_insert = true;
				ppc_jit_aarch64_xlate_prepare(CODE, (CODE & 0xfffff000u) | 1u, host_of + (CODE & 0xfffff000u));
				const bool ab_ok = ppc_jit_aarch64_compile(CODE, ram, size, &ab);
				ppc_jit_aarch64_xlate_done(CODE, (CODE & 0xfffff000u) | 1u);
				jit_bc_fail_next_insert = false;
				const bool hoisted_during_abort = (s_xl_msr_hoist == 1) ? (s_xl_msr_hoist_blocks > mh_b0) : true;
				const bool leaked = s_xl_msr_hoisted;
				/* Follow with a 1-load block and verify no hoisted-MSR site is emitted. */
				const uint32_t CODE1 = CODE + 0x40u;
				put(CODE1,      D(32, 3, 4, 0));         /* lwz r3,0(r4) */
				put(CODE1 + 4u, 0x48000000u | 0x100u);   /* b +0x100 */
				ppc_jit_block nb = {};
				const uint64_t mh_s0 = s_xl_msr_hoist_sites;
				ppc_jit_aarch64_xlate_prepare(CODE1, (CODE1 & 0xfffff000u) | 1u, host_of + (CODE1 & 0xfffff000u));
				const bool nb_ok = ppc_jit_aarch64_compile(CODE1, ram, size, &nb) && nb.code;
				ppc_jit_aarch64_xlate_done(CODE1, (CODE1 & 0xfffff000u) | 1u);
				if (ab_ok || !hoisted_during_abort || leaked || !nb_ok || s_xl_msr_hoist_sites != mh_s0 || s_xl_msr_hoisted) {
					mh_ok = false;
					fprintf(stderr, "[JIT-XLFH-SELFTEST] FAIL case=msr-hoist/early-return-clear ab_ok=%d hoisted=%d leaked=%d nb_ok=%d sites_delta=%llu\n",
					        ab_ok ? 1 : 0, hoisted_during_abort ? 1 : 0, leaked ? 1 : 0, nb_ok ? 1 : 0,
					        (unsigned long long)(s_xl_msr_hoist_sites - mh_s0));
				} else {
					fprintf(stderr, "[JIT-XLFH-SELFTEST] case=msr-hoist/early-return-clear PASS\n");
				}
#if !PPC_ENABLE_FPU_EXCEPTIONS
				/* Case F: mid-block ns_jit_fp_slow_tramp call between two hoisted XLATE
				 * loads must preserve W12 (RSHADOW_MSR) even when ns_jit_fp_slow_exec
				 * actively clobbers x12. */
				{
					const uint32_t CODE_FP = CODE + 0x80u;
					put(CODE_FP,       D(32, 3, 4, 0));       /* lwz r3,0(r4) */
					put(CODE_FP + 4u,  0xFC22182Au);          /* fadd f1,f2,f3 (Rc=0) */
					put(CODE_FP + 8u,  D(32, 6, 4, 4));       /* lwz r6,4(r4) */
					put(CODE_FP + 12u, 0x48000000u | 0x100u); /* b +0x100 */
					ppc_jit_aarch64_flush();
					ppc_jit_block fpb = {};
					ppc_jit_aarch64_xlate_prepare(CODE_FP, (CODE_FP & 0xfffff000u) | 1u, host_of + (CODE_FP & 0xfffff000u));
					const bool fpok = ppc_jit_aarch64_compile(CODE_FP, ram, size, &fpb) && fpb.code;
					ppc_jit_aarch64_xlate_done(CODE_FP, (CODE_FP & 0xfffff000u) | 1u);
					memset(raw, 0, PPCR_MSR);
					raw[PPCR_GPR(4) / 4] = P + 0x100u;
					raw[PPCR_PC / 4] = CODE_FP;
					raw[PPCR_MSR / 4] = MSR_BASE;
					/* +Inf + (-Inf) = NaN -> guaranteed to enter ns_jit_fp_slow_tramp. */
					const uint64_t pos_inf = UINT64_C(0x7ff0000000000000);
					const uint64_t neg_inf = UINT64_C(0xfff0000000000000);
					memcpy((uint8_t *)regs + PPCR_FPR(2), &pos_inf, sizeof(pos_inf));
					memcpy((uint8_t *)regs + PPCR_FPR(3), &neg_inf, sizeof(neg_inf));
					const uint64_t c0 = s_fp_slow_test_calls;
					s_fp_slow_test_clobber_x12 = true;
					if (fpok) ppc_jit_invoke((ppc_jit_entry_fn)(void *)fpb.code, regs);
					s_fp_slow_test_clobber_x12 = false;
					const bool fp_called = !jit_scalar_fp_enabled() || (s_fp_slow_test_calls > c0);
					if (!fpok || !fp_called || raw[PPCR_GPR(3) / 4] != want_w0 || raw[PPCR_GPR(6) / 4] != want_w1) {
						mh_ok = false;
						fprintf(stderr, "[JIT-XLFH-SELFTEST] FAIL case=msr-hoist/fp-slow-tramp fpok=%d calls=%llu got=%08x,%08x want=%08x,%08x\n",
						        fpok ? 1 : 0, (unsigned long long)(s_fp_slow_test_calls - c0),
						        raw[PPCR_GPR(3) / 4], raw[PPCR_GPR(6) / 4], want_w0, want_w1);
					} else {
						fprintf(stderr, "[JIT-XLFH-SELFTEST] case=msr-hoist/fp-slow-tramp PASS\n");
					}
				}
#endif
				/* #3174 ARM64 B imm26 reachability helper: [-128 MiB, +128 MiB - 4], 4-byte aligned,
				 * ptrdiff_t-safe (no 32-bit wrap at >= 2 GiB).  Anchor base_addr through volatile
				 * integer arithmetic (no out-of-object pointer arithmetic UB and no -O2 constant
				 * folding of the helper calls or failure branch). */
				volatile uintptr_t base_addr_v = 0x100000000ULL;
				const uintptr_t base_addr = base_addr_v;
				struct B26Case { intptr_t delta; bool want_ok; uint32_t want_word; };
				static const B26Case b26_cases[] = {
					{  0,                  true,  0x14000000u },
					{  (1LL << 25),        true,  0x14800000u },
					{ -(1LL << 25) - 4,    true,  0x177FFFFFu },
					{  (1LL << 27) - 4,    true,  0x15FFFFFFu },
					{ -(1LL << 27),        true,  0x16000000u },
					{  (1LL << 27),        false, 0u },
					{ -(1LL << 27) - 4,    false, 0u },
					{  (3LL << 30),        false, 0u },
					{ -(3LL << 30),        false, 0u },
					{  1,                  false, 0u },
					{  2,                  false, 0u },
					{  3,                  false, 0u },
					{ -1,                  false, 0u },
				};
				bool b26_ok = true;
				for (const B26Case &tc : b26_cases) {
					volatile intptr_t d_v = tc.delta;
					const intptr_t d = d_v;
					const void *src_p = (const void *)base_addr;
					const void *dst_p = (const void *)(uintptr_t)(base_addr + (uintptr_t)d);
					ptrdiff_t got_off = 0;
					const bool ok = jit_b_imm26_reachable(src_p, dst_p, &got_off);
					if (ok != tc.want_ok) {
						b26_ok = false;
					} else if (ok && (got_off != d || jit_encode_b_imm26(got_off) != tc.want_word)) {
						b26_ok = false;
					}
				}
				if (!b26_ok) {
					mh_ok = false;
					fprintf(stderr, "[JIT-XLFH-SELFTEST] FAIL case=b-imm26/range\n");
				} else {
					fprintf(stderr, "[JIT-XLFH-SELFTEST] case=b-imm26/range PASS\n");
				}
				/* #36 midpoint stub island + bump skip-over + upper-half BL reach +
				 * jit_b_imm26_reach_misses on a real 256 MiB MAP_JIT allocation. */
				if (mh_ok && ool_legacy_switch && hot_cold_switch) {
					const size_t big_sz = (size_t)256u << 20;
					uint8_t *big_base = (uint8_t *)jit_cache_alloc(big_sz);
					bool mid_ok = (big_base != NULL);
					bool s0 = false, s1 = false, s2 = false, s3 = false, s4 = false, s5 = false;
					if (big_base) {
						uint8_t *const sv_base = jit_cache_base;
						const size_t sv_size = jit_cache_size;
						uint32_t *const sv_end = jit_cache_end;
						const uint64_t sv_reach_misses = jit_b_imm26_reach_misses;
						jit_cache_base = big_base;
						jit_cache_size = big_sz;
						jit_cache_end = (uint32_t *)(big_base + big_sz);
						jit_cache_full_reset(JIT_CACHE_EXPLICIT);

						const auto in_island = [&](const uint32_t *p) -> bool {
							return p && s_stub_island_start && s_stub_island_end &&
							       p >= s_stub_island_start && p < s_stub_island_end;
						};
						s0 = (s_stub_island_start == (uint32_t *)(big_base + JIT_STUB_ISLAND_OFFSET)) &&
						     (s_stub_island_end == (uint32_t *)(big_base + JIT_STUB_ISLAND_OFFSET + JIT_STUB_ISLAND_SIZE) +
						      (s_jit_chain_veneer ? JIT_CHAIN_VENEER_SLOTS : 0u)) &&
						     (jit_cache_wp < s_stub_island_start) &&
						     in_island(s_xl_legacy_stub) &&
						     in_island(s_xl_miss_tramp) &&
						     in_island(s_xl_slow_exit_stub) &&
						     in_island(s_xl_ea_wrap_tramp) &&
						     in_island(s_xl_multi_straddle_tramp) &&
						     in_island(s_bare_epilogue_stub) &&
						     (!s_ilk_ram_stub || in_island(s_ilk_ram_stub));

						uint8_t saved_island[JIT_STUB_ISLAND_SIZE];
						if (s0)
							memcpy(saved_island, s_stub_island_start, sizeof(saved_island));

						const uint32_t mid_pc_lo  = CODE + 0x400u;
						const uint32_t mid_pc_sk  = CODE + 0x500u;
						const uint32_t mid_pc_hi  = CODE + 0x600u;
						const uint32_t mid_pc_hi2 = CODE + 0x700u;
						const uint32_t mid_pc_lo2 = CODE + 0x800u;
						const uint32_t b_hi_to_lo = 0x48000000u | (((uint32_t)(int32_t)(mid_pc_lo - (mid_pc_hi + 4u))) & 0x03fffffcu);
						const uint32_t b_hi2_to_lo2 = 0x48000000u | (((uint32_t)(int32_t)(mid_pc_lo2 - (mid_pc_hi2 + 4u))) & 0x03fffffcu);
						put(mid_pc_lo,       0x80640000u); /* lwz r3,0(r4) */
						put(mid_pc_lo + 4u,  0x4e800020u); /* blr */
						put(mid_pc_sk,       0x80640000u); /* lwz r3,0(r4) */
						put(mid_pc_sk + 4u,  0x4e800020u); /* blr */
						put(mid_pc_hi,       0x80640000u); /* lwz r3,0(r4) */
						put(mid_pc_hi + 4u,  b_hi_to_lo);  /* b mid_pc_lo (>128 MiB compile-time chain miss) */
						put(mid_pc_hi2,      0x80640000u); /* lwz r3,0(r4) */
						put(mid_pc_hi2 + 4u, b_hi2_to_lo2);/* b mid_pc_lo2 (>128 MiB backpatch chain miss) */
						put(mid_pc_lo2,      0x80640000u); /* lwz r3,0(r4) */
						put(mid_pc_lo2 + 4u, 0x4e800020u); /* blr */

						const auto compile_mid = [&](uint32_t pc_c, ppc_jit_block &blk_c) -> bool {
							ppc_jit_aarch64_xlate_prepare(pc_c, 0x1001u, host_of + CODE);
							const bool ok = ppc_jit_aarch64_compile(pc_c, ram, size, &blk_c);
							ppc_jit_aarch64_xlate_done(pc_c, 0x1001u);
							return ok && blk_c.code && blk_c.complete;
						};

						/* 1) Lower-half compile: NEAR reach, direct BL, zero BLR fallback. */
						const uint64_t blr_before_lo = s_xl_ool_legacy_blr;
						ppc_jit_block blk_lo = {};
						s1 = compile_mid(mid_pc_lo, blk_lo) &&
						     blk_lo.code < s_stub_island_start &&
						     jit_cr_stub_reach(blk_lo.code, blk_lo.code + blk_lo.code_size / 4u) == JIT_CR_STUB_NEAR &&
						     s_xl_ool_legacy_blr == blr_before_lo;

						/* 2) Bump-allocator skip-over right before the island: must jump past
						 * s_stub_island_end without overwriting any stub byte. */
						jit_cache_wp = (uint32_t *)((uint8_t *)s_stub_island_start - 0x4000u);
						ppc_jit_block blk_sk = {};
						s2 = compile_mid(mid_pc_sk, blk_sk) &&
						     blk_sk.code >= s_stub_island_end &&
						     s0 && memcmp(saved_island, s_stub_island_start, sizeof(saved_island)) == 0;

						/* 3) Upper-half near 255 MiB: still JIT_CR_STUB_NEAR, zero BLR fallback,
						 * and the cross-half compile-time chain to blk_lo (>128 MiB apart) links through a
						 * veneer (#275), or is refused and counted with NS_JIT_CHAIN_VENEER=0. */
						jit_cache_wp = (uint32_t *)(big_base + 0x0ff00000u);
						const uint64_t blr_before_hi = s_xl_ool_legacy_blr;
						const uint64_t miss_before = jit_b_imm26_reach_misses, made_before = chain_veneers_made;
						const uint64_t far_miss = s_jit_chain_veneer ? 0u : 1u, far_made = 1u - far_miss;
						ppc_jit_block blk_hi = {};
						s3 = compile_mid(mid_pc_hi, blk_hi) &&
						     blk_hi.code >= (uint32_t *)(big_base + 0x0ff00000u) &&
						     jit_cr_stub_reach(blk_hi.code, blk_hi.code + blk_hi.code_size / 4u) == JIT_CR_STUB_NEAR &&
						     s_xl_ool_legacy_blr == blr_before_hi &&
						     jit_b_imm26_reach_misses == miss_before + far_miss &&
						     chain_veneers_made == made_before + far_made;

						/* 4) Deferred cross-half chain site: patch_chain_sites() makes the same choice.
						 * chain-veneer-fixture.inc executes these links; this case only counts them. */
						ppc_jit_block blk_hi2 = {}, blk_lo2 = {};
						const bool hi2_ok = compile_mid(mid_pc_hi2, blk_hi2);
						jit_cache_wp = (uint32_t *)(big_base + 0x00010000u);
						const uint64_t miss_before_patch = jit_b_imm26_reach_misses, made_before_patch = chain_veneers_made;
						s4 = hi2_ok && compile_mid(mid_pc_lo2, blk_lo2) &&
						     blk_lo2.code < s_stub_island_start &&
						     jit_b_imm26_reach_misses == miss_before_patch + far_miss &&
						     chain_veneers_made == made_before_patch + far_made;

						/* 5) Full reset re-lays stubs in the island and rewinds wp to cache start. */
						jit_cache_full_reset(JIT_CACHE_EXPLICIT);
						s5 = (jit_cache_wp < s_stub_island_start) &&
						     in_island(s_xl_legacy_stub) &&
						     in_island(s_xl_miss_tramp) &&
						     in_island(s_xl_slow_exit_stub) &&
						     in_island(s_xl_ea_wrap_tramp) &&
						     in_island(s_xl_multi_straddle_tramp) &&
						     in_island(s_bare_epilogue_stub);

						mid_ok = s0 && s1 && s2 && s3 && s4 && s5;
						jit_b_imm26_reach_misses = sv_reach_misses;
						jit_cache_base = sv_base;
						jit_cache_size = sv_size;
						jit_cache_end = sv_end;
						jit_cache_full_reset(JIT_CACHE_EXPLICIT);
						jit_cache_free(big_base, big_sz);
					}
					if (!mid_ok) {
						mh_ok = false;
						fprintf(stderr, "[JIT-XLFH-SELFTEST] FAIL case=midpoint-stubs/256m s=%d,%d,%d,%d,%d,%d\n",
						        s0 ? 1 : 0, s1 ? 1 : 0, s2 ? 1 : 0, s3 ? 1 : 0, s4 ? 1 : 0, s5 ? 1 : 0);
					} else {
						fprintf(stderr, "[JIT-XLFH-SELFTEST] case=midpoint-stubs/256m PASS\n");
					}
				}
				/* #3489 EmulOp bridge handled-arm r24 preservation: if r24 (or any GPR) is
				 * dirty in the RA cache when emit_emulop_fline_bridge runs, pre-call flush
				 * must store it before BLR X16, and the handled-arm epilogue after BLR X16
				 * must emit ZERO stores to PPCR_GPR(24) / PPCR_GPR(8) so it cannot clobber
				 * what ns_m18_emulop_fline_bridge wrote into RSTATE. */
				{
					uint32_t scratch[256];
					uint32_t *const saved_ptr = jit.emit.code_ptr;
					const uint32_t saved_owner_pc = chain_site_compile_owner_pc;
					uint32_t *const saved_owner_code = chain_site_compile_owner_code;
					const int saved_icount_pos = jit_icount_pos;
					const bool saved_msr_hoisted = s_xl_msr_hoisted;
					jit.emit.code_ptr = scratch;
					chain_site_compile_owner_pc = 0x6806d700u;
					chain_site_compile_owner_code = scratch;
					jit_icount_pos = -1;
					s_xl_msr_hoisted = false;
					lazy_cr0_valid = false;
					lazy_cr0_reg = -1;
					ra_reset();
					ra_fp_reset(jit);
					ra_store(jit, 24);
					ra_store(jit, 8);
					emit_emulop_fline_bridge(jit, 0x6806db94u);
					uint32_t *const emitted_end = jit.emit.code_ptr;
					const bool ra_cleared = (ra_ppc_to_host[24] == -1 && ra_ppc_to_host[8] == -1);
					jit.emit.code_ptr = saved_ptr;
					chain_site_compile_owner_pc = saved_owner_pc;
					chain_site_compile_owner_code = saved_owner_code;
					jit_icount_pos = saved_icount_pos;
					s_xl_msr_hoisted = saved_msr_hoisted;
					ra_reset();
					ra_fp_reset(jit);
					ppc_jit_aarch64_flush();
					const uint32_t str_r24_pat = 0xB9000000u | ((PPCR_GPR(24) / 4u) << 10) | (RSTATE << 5);
					const uint32_t str_r8_pat  = 0xB9000000u | ((PPCR_GPR(8) / 4u) << 10) | (RSTATE << 5);
					const uint32_t str_mask    = 0xFFFFFFE0u;
					bool seen_blr = false;
					unsigned pre_r24 = 0, pre_r8 = 0, post_r24 = 0, post_r8 = 0;
					for (uint32_t *p = scratch; p < emitted_end; ++p) {
						const uint32_t w = *p;
						if (w == 0xD63F0200u) { seen_blr = true; continue; }
						if ((w & str_mask) == str_r24_pat) { if (seen_blr) ++post_r24; else ++pre_r24; }
						if ((w & str_mask) == str_r8_pat)  { if (seen_blr) ++post_r8;  else ++pre_r8;  }
					}
					if (!seen_blr || pre_r24 != 1 || pre_r8 != 1 || !ra_cleared || post_r24 != 0 || post_r8 != 0) {
						mh_ok = false;
						fprintf(stderr, "[JIT-XLFH-SELFTEST] FAIL case=emulop-bridge/r24-dirty-preserve blr=%d pre=%u,%u post=%u,%u ra_cleared=%d\n",
						        seen_blr ? 1 : 0, pre_r24, pre_r8, post_r24, post_r8, ra_cleared ? 1 : 0);
					} else {
						fprintf(stderr, "[JIT-XLFH-SELFTEST] case=emulop-bridge/r24-dirty-preserve PASS\n");
					}
				}
				/* #3492 Candidate 1: lmw/stmw single-base XLATE fast path differential tests:
				 * (1) lmw with rA inside rD..r31 + mix of cached/uncached regs + straddle;
				 * (2) stmw with 8 words (r24..r31, mix of cached dirty + uncached regs) across hit/dr0/aperture/straddle;
				 * (3) keep_from_miss emits MSR NZCV, X9 (0xD51B4209u). */
				{
					const int saved_multi = s_xl_multi_fast;
					auto run_multi_prog = [&](const uint32_t *insns, size_t n_insns, uint32_t ea,
					                          uint32_t msr_val, bool fill_tlb, bool aperture_tlb,
					                          bool store_tlb, int multi_arm,
					                          uint32_t out_regs[PPCR_MSR / 4 + 1], uint8_t out_f[4096],
					                          uint8_t out_p[4096], uint64_t &out_miss, uint64_t &out_slow,
					                          bool &out_has_msr_nzcv) -> bool {
						seed_mem();
						tlb_clear();
						s_xlfh_fx_page[0] = P; s_xlfh_fx_page[1] = P2;
						s_xlfh_fx_frame[0] = host_of + F; s_xlfh_fx_frame[1] = host_of + F2;
						s_xlfh_fx_readonly = false;
						if (aperture_tlb) {
							ns_xlate_jit_tlb_put(store_tlb ? 1u : 0u, P, msr_val, 0);
						} else if (fill_tlb) {
							fill_entry(P, msr_val, F, store_tlb);
							fill_entry(P2, msr_val, F2, store_tlb);
						}
						for (size_t i = 0; i < n_insns; ++i) put(CODE + (uint32_t)i * 4u, insns[i]);
						put(CODE + (uint32_t)n_insns * 4u, 0x48000000u | 0x100u);
						ppc_jit_aarch64_flush();
						memset(raw, 0, PPCR_MSR);
						raw[PPCR_GPR(4) / 4] = ea;
						for (uint32_t r = 24; r < 32; ++r)
							raw[PPCR_GPR(r) / 4] = (r == 29) ? ea : (0xA0000000u | (r << 16) | r);
						raw[PPCR_PC / 4] = CODE;
						raw[PPCR_MSR / 4] = msr_val;
						ns_xlate_armed = 1;
						s_xl_fast_hit = 1;
						s_xlfh_test_drop = -1;
						s_xl_multi_fast = multi_arm;
						ppc_jit_block b = {};
						ppc_jit_aarch64_xlate_prepare(CODE, (CODE & 0xfffff000u) | 1u, host_of + (CODE & 0xfffff000u));
						const bool ok = ppc_jit_aarch64_compile(CODE, ram, size, &b) && b.code;
						ppc_jit_aarch64_xlate_done(CODE, (CODE & 0xfffff000u) | 1u);
						if (!ok) return false;
						out_has_msr_nzcv = false;
						for (uint32_t i = 0; i < b.code_size / 4u; ++i)
							if (b.code[i] == (0xD51B4200u | RSHADOW_NZCV)) out_has_msr_nzcv = true;
						uint64_t m0, f0, sl0, m1, f1, sl1;
						counts(m0, f0, sl0);
						ppc_jit_invoke((ppc_jit_entry_fn)(void *)b.code, regs);
						counts(m1, f1, sl1);
						out_miss = m1 - m0; out_slow = sl1 - sl0;
						memcpy(out_regs, raw, sizeof(uint32_t) * (PPCR_MSR / 4 + 1));
						memcpy(out_f, host_of + F, 4096);
						memcpy(out_p, host_of + P, 4096);
						return true;
					};
					/* Case A: lmw r28, 0(r29) preceded by addi r28,r28,1 (caches r28) so rA=r29 is inside rD..r31 */
					const uint32_t prog_lmw[] = { D(14, 28, 28, 1), D(46, 28, 29, 0) };
					/* Case B: stmw r24, 0(r4) preceded by addi r24..r26 (cached dirty) while r27..r31 remain uncached */
					const uint32_t prog_stmw[] = { D(14, 24, 24, 1), D(14, 25, 25, 2), D(14, 26, 26, 3), D(47, 24, 4, 0) };
					static uint8_t f_on[4096], f_off[4096], p_on[4096], p_off[4096];
					uint32_t r_on[PPCR_MSR / 4 + 1], r_off[PPCR_MSR / 4 + 1];
					uint64_t m_on = 0, sl_on = 0, m_off = 0, sl_off = 0;
					bool nzcv_on = false, nzcv_off = false;
					bool lmw_ok = true;
					const bool straddle_on = jit_xlate_straddle_enabled();
					for (int mode = 0; mode < 4; ++mode) {
						const uint32_t ea = (mode == 3) ? (P + 0xff8u) : (P + 0x100u);
						const uint32_t msr_v = (mode == 1) ? (MSR_BASE & ~DR) : MSR_BASE;
						const bool fill_v = (mode == 0 || mode == 3);
						const bool ap_v = (mode == 2);
						bool ok = run_multi_prog(prog_lmw, 2, ea, msr_v, fill_v, ap_v, false, 0, r_off, f_off, p_off, m_off, sl_off, nzcv_off);
						const uint64_t sslow0 = s_xl_straddle_slow;
						ok &= run_multi_prog(prog_lmw, 2, ea, msr_v, fill_v, ap_v, false, 1, r_on,  f_on,  p_on,  m_on,  sl_on,  nzcv_on);
						const uint64_t d_sslow = s_xl_straddle_slow - sslow0;
						if (!ok || !nzcv_on) lmw_ok = false;
						if (mode < 3 && memcmp(r_on, r_off, sizeof r_on) != 0) lmw_ok = false;
						if (mode == 3) {
							const bool want_m3 = straddle_on
								? (m_on == 0 && sl_on == 0 && d_sslow == 1)
								: (m_on == 1 && sl_on == 1);
							if (!want_m3) lmw_ok = false;
						}
					}
					if (!lmw_ok) {
						mh_ok = false;
						fprintf(stderr, "[JIT-XLFH-SELFTEST] FAIL case=multi-fast/lmw-ra-in-range\n");
					} else {
						fprintf(stderr, "[JIT-XLFH-SELFTEST] case=multi-fast/lmw-ra-in-range PASS\n");
					}
					bool stmw_ok = true;
					for (int mode = 0; mode < 4; ++mode) {
						const uint32_t ea = (mode == 3) ? (P + 0xff0u) : (P + 0x100u);
						const uint32_t msr_v = (mode == 1) ? (MSR_BASE & ~DR) : MSR_BASE;
						const bool fill_v = (mode == 0 || mode == 3);
						const bool ap_v = (mode == 2);
						bool ok = run_multi_prog(prog_stmw, 4, ea, msr_v, fill_v, ap_v, true, 0, r_off, f_off, p_off, m_off, sl_off, nzcv_off);
						const uint64_t sslow0 = s_xl_straddle_slow;
						ok &= run_multi_prog(prog_stmw, 4, ea, msr_v, fill_v, ap_v, true, 1, r_on,  f_on,  p_on,  m_on,  sl_on,  nzcv_on);
						const uint64_t d_sslow = s_xl_straddle_slow - sslow0;
						if (!ok || !nzcv_on) stmw_ok = false;
						if (mode < 3 && (memcmp(r_on, r_off, sizeof r_on) != 0 ||
						                 memcmp(f_on, f_off, 4096) != 0 || memcmp(p_on, p_off, 4096) != 0)) stmw_ok = false;
						if (mode == 3) {
							const bool want_m3 = straddle_on
								? (m_on == 0 && sl_on == 0 && d_sslow == 1)
								: (m_on == 1 && sl_on == 1);
							if (!want_m3) stmw_ok = false;
						}
					}
					if (!stmw_ok) {
						mh_ok = false;
						fprintf(stderr, "[JIT-XLFH-SELFTEST] FAIL case=multi-fast/stmw-cached-uncached\n");
					} else {
						fprintf(stderr, "[JIT-XLFH-SELFTEST] case=multi-fast/stmw-cached-uncached PASS\n");
					}
					s_xl_multi_fast = saved_multi;
				}
			}
		}
		s_xl_msr_hoist_test_drop = old_mh_drop;
	}
	/* #3493 Step 3B: compile-time contiguous sequential-base XLATE coalescing tests + 3 required-RED mutants. */
	if (mutant < 0 && mh_mutant == 0 && !wp3_fixture) {
		const int old_seq_mut = s_xl_seq_coalesce_mutant;
		const int saved_seq = s_xl_seq_coalesce;
		s_xl_seq_coalesce_mutant = seq_mutant;
		auto run_seq_prog = [&](const uint32_t *insns, unsigned n_insns, uint32_t base_r,
		                        uint32_t base_val, uint32_t msr_v, bool fill_tlb, bool readonly_v,
		                        bool aperture_miss_v, int arm_seq,
		                        uint32_t *regs_out, uint8_t *f_out, uint8_t *p_out,
		                        uint64_t &miss_out, uint64_t &slow_out, bool &nzcv_ok_out) -> bool {
			seed_mem();
			s_xl_seq_coalesce = arm_seq;
			s_xlfh_fx_page[0] = P; s_xlfh_fx_frame[0] = host_of + F;
			s_xlfh_fx_page[1] = P2; s_xlfh_fx_frame[1] = host_of + F2;
			s_xlfh_fx_readonly = readonly_v;
			s_xlfh_fx_msr = &raw[PPCR_MSR / 4];
			tlb_clear();
			if (fill_tlb) {
				fill_entry(P, msr_v, F, false);
				if (!readonly_v) fill_entry(P, msr_v, F, true);
			}
			for (unsigned k = 0; k < n_insns; ++k) put(CODE + k * 4u, insns[k]);
			put(CODE + n_insns * 4u, 0x4E800020u); /* blr */
			ppc_jit_aarch64_flush();
			memset(raw, 0, PPCR_MSR + 4);
			raw[PPCR_GPR(base_r) / 4] = base_val;
			raw[PPCR_GPR(6) / 4] = 0x11223344u;
			raw[PPCR_GPR(7) / 4] = 0x55667788u;
			raw[PPCR_GPR(8) / 4] = 0x99aabbccu;
			raw[PPCR_GPR(9) / 4] = 0xddeeff00u;
			raw[PPCR_PC / 4] = CODE;
			raw[PPCR_MSR / 4] = msr_v;
			ppc_jit_block b = {};
			ppc_jit_aarch64_xlate_prepare(CODE, (CODE & 0xfffff000u) | 1u, host_of + (CODE & 0xfffff000u));
			bool cok = ppc_jit_aarch64_compile(CODE, ram, size, &b) && b.code;
			ppc_jit_aarch64_xlate_done(CODE, (CODE & 0xfffff000u) | 1u);
			if (!cok) return false;
			s_xlfh_fx_aperture = aperture_miss_v;
			uint64_t m0, fi0, sl0, m1, fi1, sl1;
			counts(m0, fi0, sl0);
			uint64_t nzcv_before = 0xA0000000ull, nzcv_after = 0;
			{
				register void *x0_r __asm__("x0") = regs;
				register void *x16_f __asm__("x16") = (void *)b.code;
				__asm__ volatile(
					"msr nzcv, %2\n blr x16\n mrs %1, nzcv\n"
					: "+r"(x0_r), "=r"(nzcv_after)
					: "r"(nzcv_before), "r"(x16_f)
					: "x1","x2","x3","x4","x5","x6","x7","x8","x9","x10","x11","x12",
					  "x13","x14","x15","x17",
#if !defined(__APPLE__)
					  "x18",
#endif
					  "x30","memory","cc");
			}
			s_xlfh_fx_aperture = false;
			counts(m1, fi1, sl1);
			miss_out = m1 - m0;
			slow_out = sl1 - sl0;
			nzcv_ok_out = ((nzcv_after & 0xF0000000ull) == nzcv_before);
			memcpy(regs_out, raw, PPCR_MSR + 4);
			memcpy(f_out, host_of + F, 4096);
			memcpy(p_out, host_of + P, 4096);
			return true;
		};
		static uint8_t sf_on[4096], sf_off[4096], sp_on[4096], sp_off[4096];
		uint32_t sr_on[PPCR_MSR / 4 + 1], sr_off[PPCR_MSR / 4 + 1];
		uint64_t sm_on = 0, ssl_on = 0, sm_off = 0, ssl_off = 0;
		bool snz_on = false, snz_off = false;

		/* 1. Pattern 1: straight-line load & store runs (mixed widths + unaligned offsets + straddle) */
		{
			const uint32_t prog_ld[] = {
				D(32, 6, 5, 0),   /* lwz r6, 0(r5) */
				D(40, 7, 5, 5),   /* lhz r7, 5(r5) -- odd offset tests LDURH */
				D(42, 8, 5, 8),   /* lha r8, 8(r5) -- sign-extended */
				D(34, 9, 5, 11),  /* lbz r9, 11(r5) */
			};
			const uint32_t prog_st[] = {
				D(36, 6, 5, 0),   /* stw r6, 0(r5) */
				D(44, 7, 5, 5),   /* sth r7, 5(r5) -- odd offset tests STURH */
				D(38, 8, 5, 9),   /* stb r8, 9(r5) */
				D(36, 9, 5, 12),  /* stw r9, 12(r5) */
			};
			bool p1_ok = true;
			/* 1a: hit + DR=0 keep on loads & stores */
			for (int dr = 0; dr < 2; ++dr) {
				const uint32_t msr_v = dr ? MSR_BASE : (MSR_BASE & ~DR);
				p1_ok &= run_seq_prog(prog_ld, 4, 5, P + 0x100u, msr_v, true, false, false, 0, sr_off, sf_off, sp_off, sm_off, ssl_off, snz_off) &&
				         run_seq_prog(prog_ld, 4, 5, P + 0x100u, msr_v, true, false, false, 1, sr_on,  sf_on,  sp_on,  sm_on,  ssl_on,  snz_on);
				p1_ok &= memcmp(sr_on, sr_off, sizeof sr_on) == 0 && snz_on;
				p1_ok &= run_seq_prog(prog_st, 4, 5, P + 0x100u, msr_v, true, false, false, 0, sr_off, sf_off, sp_off, sm_off, ssl_off, snz_off) &&
				         run_seq_prog(prog_st, 4, 5, P + 0x100u, msr_v, true, false, false, 1, sr_on,  sf_on,  sp_on,  sm_on,  ssl_on,  snz_on);
				p1_ok &= memcmp(sf_on, sf_off, 4096) == 0 && memcmp(sp_on, sp_off, 4096) == 0 && snz_on;
			}
			/* 1b: straddle at P + 0xff8 (span 16 crosses 0x1000 -> MUST miss & slow!) */
			p1_ok &= run_seq_prog(prog_ld, 4, 5, P + 0xff8u, MSR_BASE, true, false, false, 1, sr_on, sf_on, sp_on, sm_on, ssl_on, snz_on);
			p1_ok &= (sm_on == 1 && ssl_on == 1);
			if (!p1_ok) {
				mh_ok = false;
				fprintf(stderr, "[JIT-XLFH-SELFTEST] FAIL case=seq-coalesce/pattern1-and-straddle sm=%llu ssl=%llu\n",
				        (unsigned long long)sm_on, (unsigned long long)ssl_on);
			} else {
				fprintf(stderr, "[JIT-XLFH-SELFTEST] case=seq-coalesce/pattern1-and-straddle PASS\n");
			}
		}

		/* 2. Pattern 2: negative-offset BlockMove lwz+lwzu and stw+stwu pairs (hit + slow pre-update rA) */
		if (mh_ok) {
			const uint32_t prog_bm_ld[] = {
				D(32, 6, 3, -4),  /* lwz r6, -4(r3) */
				D(33, 7, 3, -8),  /* lwzu r7, -8(r3) */
			};
			const uint32_t prog_bm_st[] = {
				D(36, 6, 5, -4),  /* stw r6, -4(r5) */
				D(37, 7, 5, -8),  /* stwu r7, -8(r5) */
			};
			bool p2_ok = true;
			p2_ok &= run_seq_prog(prog_bm_ld, 2, 3, P + 0x108u, MSR_BASE, true, false, false, 0, sr_off, sf_off, sp_off, sm_off, ssl_off, snz_off) &&
			         run_seq_prog(prog_bm_ld, 2, 3, P + 0x108u, MSR_BASE, true, false, false, 1, sr_on,  sf_on,  sp_on,  sm_on,  ssl_on,  snz_on);
			p2_ok &= memcmp(sr_on, sr_off, sizeof sr_on) == 0 && sr_on[PPCR_GPR(3) / 4] == P + 0x100u && sm_on == 0;
			p2_ok &= run_seq_prog(prog_bm_st, 2, 5, P + 0x108u, MSR_BASE, true, false, false, 0, sr_off, sf_off, sp_off, sm_off, ssl_off, snz_off) &&
			         run_seq_prog(prog_bm_st, 2, 5, P + 0x108u, MSR_BASE, true, false, false, 1, sr_on,  sf_on,  sp_on,  sm_on,  ssl_on,  snz_on);
			p2_ok &= memcmp(sr_on, sr_off, sizeof sr_on) == 0 && memcmp(sf_on, sf_off, 4096) == 0 && sr_on[PPCR_GPR(5) / 4] == P + 0x100u && sm_on == 0;
			/* Straddle at P + 0x004: EA_lo = P - 4 crosses page -> slow exit executes op0 (lwz -4(r3)) WITHOUT updating r3! */
			p2_ok &= run_seq_prog(prog_bm_ld, 2, 3, P + 0x004u, MSR_BASE, true, false, false, 1, sr_on, sf_on, sp_on, sm_on, ssl_on, snz_on);
			p2_ok &= (sm_on == 1 && ssl_on == 1 && sr_on[PPCR_GPR(3) / 4] == P + 0x004u);
			if (!p2_ok) {
				mh_ok = false;
				fprintf(stderr, "[JIT-XLFH-SELFTEST] FAIL case=seq-coalesce/pattern2-blockmove r3=%08x sm=%llu ssl=%llu\n",
				        sr_on[PPCR_GPR(3) / 4], (unsigned long long)sm_on, (unsigned long long)ssl_on);
			} else {
				fprintf(stderr, "[JIT-XLFH-SELFTEST] case=seq-coalesce/pattern2-blockmove PASS\n");
			}
		}

		/* 3. Store-after-load on read-only page MUST NOT reuse load table[0] (kills seq_coalesce_store_after_load) */
		if (mh_ok) {
			const uint32_t prog_ro[] = {
				D(32, 6, 5, 0),   /* lwz r6, 0(r5) -- hits read table[0] */
				D(36, 7, 5, 4),   /* stw r7, 4(r5) -- MUST fault/slow on read-only page! */
			};
			bool ro_ok = run_seq_prog(prog_ro, 2, 5, P + 0x100u, MSR_BASE, true, true, false, 1, sr_on, sf_on, sp_on, sm_on, ssl_on, snz_on);
			ro_ok &= (sm_on == 1 && ssl_on == 1);
			if (!ro_ok) {
				mh_ok = false;
				fprintf(stderr, "[JIT-XLFH-SELFTEST] FAIL case=seq-coalesce/store-after-load-ro sm=%llu ssl=%llu\n",
				        (unsigned long long)sm_on, (unsigned long long)ssl_on);
			} else {
				fprintf(stderr, "[JIT-XLFH-SELFTEST] case=seq-coalesce/store-after-load-ro PASS\n");
			}
		}

		/* 4. keep_from_miss (fh.keep_beq) MUST restore NZCV (kills seq_coalesce_keep_nzcv_restore) */
		if (mh_ok) {
			const uint32_t prog_nz[] = {
				D(32, 6, 5, 0),
				D(32, 7, 5, 4),
			};
			bool nz_ok = run_seq_prog(prog_nz, 2, 5, P + 0x100u, MSR_BASE, false, false, true, 1, sr_on, sf_on, sp_on, sm_on, ssl_on, snz_on);
			nz_ok &= snz_on;
			if (!nz_ok) {
				mh_ok = false;
				fprintf(stderr, "[JIT-XLFH-SELFTEST] FAIL case=seq-coalesce/keep-nzcv-restore\n");
			} else {
				fprintf(stderr, "[JIT-XLFH-SELFTEST] case=seq-coalesce/keep-nzcv-restore PASS\n");
			}
		}

		/* 5. Cold keep: loop k >= 1 slow exit + jit_mmio_site_pc_map exact PC attribution */
		if (mh_ok && seq_mutant == 0) {
			const uint32_t prog_keep_k1[] = {
				D(14, 6, 6, 0),   /* addi r6, r6, 0 -- pre-cache r6 (hR >= 0) before coalesced run */
				D(32, 6, 5, 0),   /* k=0: lwz r6, 0(r5) at CODE+4 -> succeeds in keep:, must flush r6 to RSTATE */
				D(32, 7, 5, 4),   /* k=1: lwz r7, 4(r5) at CODE+8 -> faults in keep: -> slow exit at CODE+8! */
			};
			s_xlfh_fx_span_aperture_ea = P + 0xffcu;
			s_xlfh_fx_fault_ea = P + 0x1000u;
			bool k1_ok = run_seq_prog(prog_keep_k1, 3, 5, P + 0xffcu, MSR_BASE, false, false, false, 1, sr_on, sf_on, sp_on, sm_on, ssl_on, snz_on);
			s_xlfh_fx_span_aperture_ea = 0;
			s_xlfh_fx_fault_ea = 0;
			/* k=0 loaded word at F+0xffc (big-endian) into cached r6 and flushed it to RSTATE before k=1's slow exit.
			 * k=1's slow exit re-executed CODE+8 (not CODE+4), publishing PC == CODE+12. */
			const uint32_t expect_r6 = ((uint32_t)host_of[F + 0xffcu] << 24) | ((uint32_t)host_of[F + 0xffdu] << 16) |
			                           ((uint32_t)host_of[F + 0xffeu] << 8) | (uint32_t)host_of[F + 0xfffu];
			k1_ok &= (ssl_on == 1 && sr_on[PPCR_PC / 4] == CODE + 12u && sr_on[PPCR_GPR(6) / 4] == expect_r6);
			if (!k1_ok) {
				mh_ok = false;
				fprintf(stderr, "[JIT-XLFH-SELFTEST] FAIL case=seq-coalesce/keep-k1-slow pc=%08x r6=%08x expect_r6=%08x ssl=%llu\n",
				        sr_on[PPCR_PC / 4], sr_on[PPCR_GPR(6) / 4], expect_r6, (unsigned long long)ssl_on);
			} else {
				fprintf(stderr, "[JIT-XLFH-SELFTEST] case=seq-coalesce/keep-k1-slow PASS\n");
			}

			/* Verify jit_mmio_site_pc_map attributes exact it.pc for both k=0 and k=1 inside fast_path/keep */
			seed_mem();
			s_xl_seq_coalesce = 1;
			put(CODE, D(32, 6, 5, 0));
			put(CODE + 4u, D(32, 7, 5, 4));
			put(CODE + 8u, 0x4E800020u);
			ppc_jit_aarch64_flush();
			ppc_jit_block mb = {};
			ppc_jit_aarch64_xlate_prepare(CODE, (CODE & 0xfffff000u) | 1u, host_of + (CODE & 0xfffff000u));
			bool mb_ok = ppc_jit_aarch64_compile(CODE, ram, size, &mb) && mb.code;
			ppc_jit_aarch64_xlate_done(CODE, (CODE & 0xfffff000u) | 1u);
			unsigned seen_pc0 = 0, seen_pc1 = 0;
			if (mb_ok) {
				for (uint32_t wi = 0; wi < mb.code_size / 4u; ++wi) {
					uint32_t gpc = 0;
					if (jit_mmio_site_pc_map.lookup((uintptr_t)(mb.code + wi), &gpc)) {
						if (gpc == CODE) ++seen_pc0;
						else if (gpc == CODE + 4u) ++seen_pc1;
					}
				}
			}
			if (!mb_ok || seen_pc0 == 0 || seen_pc1 == 0) {
				mh_ok = false;
				fprintf(stderr, "[JIT-XLFH-SELFTEST] FAIL case=seq-coalesce/mmio-site-pc seen=%u,%u\n", seen_pc0, seen_pc1);
			} else {
				fprintf(stderr, "[JIT-XLFH-SELFTEST] case=seq-coalesce/mmio-site-pc PASS seen=%u,%u\n", seen_pc0, seen_pc1);
			}

			/* #3493 observer-gate parity: verify jit_xlate_multi_lanes_refused() refuses both
			 * lmw/stmw and seq-coalesce when opt-in observers (ns_shadow_jit_probe_enabled /
			 * jit_fatal_map_armed) are armed, latches cleanly from cold-start (-1), and
			 * verify seq-coalesce also refuses when jit_pointer_chase_armed is set. */
			const int saved_sjp = s_shadow_jit_probe;
			const bool saved_pc_armed = jit_pointer_chase_armed;
			const bool saved_fm_armed = jit_fatal_map_armed;
			s_shadow_jit_probe = -1;
			bool op_ok = !jit_xlate_multi_lanes_refused(false) && !jit_xlate_multi_lanes_refused(true) &&
			             s_shadow_jit_probe == 0;
			s_shadow_jit_probe = 1;
			op_ok &= jit_xlate_multi_lanes_refused(false) && jit_xlate_multi_lanes_refused(true);
			const uint64_t lmw_before = s_xl_multi_lmw_sites, lmw_ref_before = s_xl_multi_refused;
			const uint64_t seq_before = s_xl_seq_runs, seq_ref_before = s_xl_seq_refused;
			seed_mem();
			s_xl_seq_coalesce = 1;
			put(CODE, D(46, 28, 5, 0)); /* lmw r28, 0(r5) */
			put(CODE + 4u, 0x4E800020u);
			ppc_jit_aarch64_flush();
			ppc_jit_block ob1 = {};
			ppc_jit_aarch64_xlate_prepare(CODE, (CODE & 0xfffff000u) | 1u, host_of + (CODE & 0xfffff000u));
			op_ok &= ppc_jit_aarch64_compile(CODE, ram, size, &ob1) && ob1.code != NULL;
			ppc_jit_aarch64_xlate_done(CODE, (CODE & 0xfffff000u) | 1u);
			op_ok &= (s_xl_multi_lmw_sites == lmw_before && s_xl_multi_refused > lmw_ref_before);
			put(CODE, D(32, 6, 5, 0));
			put(CODE + 4u, D(32, 7, 5, 4));
			put(CODE + 8u, 0x4E800020u);
			ppc_jit_aarch64_flush();
			ppc_jit_block ob2 = {};
			ppc_jit_aarch64_xlate_prepare(CODE, (CODE & 0xfffff000u) | 1u, host_of + (CODE & 0xfffff000u));
			op_ok &= ppc_jit_aarch64_compile(CODE, ram, size, &ob2) && ob2.code != NULL;
			ppc_jit_aarch64_xlate_done(CODE, (CODE & 0xfffff000u) | 1u);
			op_ok &= (s_xl_seq_runs == seq_before && s_xl_seq_refused > seq_ref_before);
			s_shadow_jit_probe = saved_sjp;
			jit_fatal_map_armed = true;
			op_ok &= jit_xlate_multi_lanes_refused(false) && jit_xlate_multi_lanes_refused(true);
			const uint64_t seq_before_fm = s_xl_seq_runs, seq_ref_before_fm = s_xl_seq_refused;
			ppc_jit_aarch64_flush();
			ppc_jit_block ob_fm = {};
			ppc_jit_aarch64_xlate_prepare(CODE, (CODE & 0xfffff000u) | 1u, host_of + (CODE & 0xfffff000u));
			op_ok &= ppc_jit_aarch64_compile(CODE, ram, size, &ob_fm) && ob_fm.code != NULL;
			ppc_jit_aarch64_xlate_done(CODE, (CODE & 0xfffff000u) | 1u);
			op_ok &= (s_xl_seq_runs == seq_before_fm && s_xl_seq_refused > seq_ref_before_fm);
			jit_fatal_map_armed = saved_fm_armed;
			jit_pointer_chase_armed = true;
			const uint64_t seq_before2 = s_xl_seq_runs, seq_ref_before2 = s_xl_seq_refused;
			ppc_jit_aarch64_flush();
			ppc_jit_block ob3 = {};
			ppc_jit_aarch64_xlate_prepare(CODE, (CODE & 0xfffff000u) | 1u, host_of + (CODE & 0xfffff000u));
			op_ok &= ppc_jit_aarch64_compile(CODE, ram, size, &ob3) && ob3.code != NULL;
			ppc_jit_aarch64_xlate_done(CODE, (CODE & 0xfffff000u) | 1u);
			op_ok &= (s_xl_seq_runs == seq_before2 && s_xl_seq_refused > seq_ref_before2);
			jit_pointer_chase_armed = saved_pc_armed;
			if (!op_ok) {
				mh_ok = false;
				fprintf(stderr, "[JIT-XLFH-SELFTEST] FAIL case=seq-coalesce/observer-parity\n");
			} else {
				fprintf(stderr, "[JIT-XLFH-SELFTEST] case=seq-coalesce/observer-parity PASS\n");
			}

			/* #15: Stage 6 EDP activation + page-crossing guard (must coalesce when
			 * ns_edp_stage6_armed is true, and route spanning 0x68ffeffc..0x68fff003 to
			 * per-op keep: without falsely triggering ns_edp_stage6_reject_span). */
			bool s6_ok = true;
			const bool saved_s6 = ns_edp_stage6_armed;
			const uint8_t saved_edp_a = ns_edp_redirect_armed;
			const uint64_t saved_edp_b = ns_edp_redirect_jit_base;
			const uint64_t runs_s6_before = s_xl_seq_runs;
			ns_edp_stage6_armed = true;
			ns_edp_redirect_armed = 1;
			ns_edp_redirect_jit_base = (uint64_t)(uintptr_t)(host_of + F) - NS_EDP_REDIRECT_FORGE_EDP;
			const uint32_t prog_s6[] = {
				D(32, 6, 5, -4), /* lwz r6, -4(r5) -> 0x68ffeffc (below EDP page) */
				D(32, 7, 5, 0),  /* lwz r7,  0(r5) -> 0x68fff000 (inside EDP page) */
			};
			/* Run at DR=0 so 0x68ffeffc uses flat host_of (Wait: 0x68ffeffc is outside RAM
			 * in the 16 MiB fixture, so test straddle at P + 0x1000 with DR=1 where P and P2
			 * are both mapped, plus in-page EDP hit at 0x68fff000 with DR=0!). */
			const uint32_t prog_s6_in[] = {
				D(32, 6, 5, 0), /* lwz r6, 0(r5) */
				D(32, 7, 5, 4), /* lwz r7, 4(r5) */
			};
			s6_ok &= run_seq_prog(prog_s6_in, 2, 5, NS_EDP_REDIRECT_FORGE_EDP, MSR_BASE & ~DR,
			                      false, false, false, 1, sr_on, sf_on, sp_on, sm_on, ssl_on, snz_on);
			const uint32_t want_f0 = ((uint32_t)host_of[F + 0] << 24) | ((uint32_t)host_of[F + 1] << 16) |
			                         ((uint32_t)host_of[F + 2] << 8) | (uint32_t)host_of[F + 3];
			const uint32_t want_f1 = ((uint32_t)host_of[F + 4] << 24) | ((uint32_t)host_of[F + 5] << 16) |
			                         ((uint32_t)host_of[F + 6] << 8) | (uint32_t)host_of[F + 7];
			s6_ok &= (s_xl_seq_runs > runs_s6_before) &&
			         (sr_on[PPCR_GPR(6) / 4] == want_f0 && sr_on[PPCR_GPR(7) / 4] == want_f1 && snz_on);
			/* Cross-page span at P + 0x1000 (EA_lo = P + 0xffc, EA_hi = P2 + 0):
			 * Under Stage 6, stage6_straddle_br routes to per-op keep: before
			 * emit_xlate_fast_hit can call ns_xlate_jit_miss on the straddling span,
			 * so sm_on == sm_off == 1 (only P2 misses; P hits; 0 slow exits). */
			s6_ok &= run_seq_prog(prog_s6, 2, 5, P2, MSR_BASE, true, false, false, 0, sr_off, sf_off, sp_off, sm_off, ssl_off, snz_off) &&
			         run_seq_prog(prog_s6, 2, 5, P2, MSR_BASE, true, false, false, 1, sr_on,  sf_on,  sp_on,  sm_on,  ssl_on,  snz_on);
			s6_ok &= (memcmp(sr_on, sr_off, sizeof sr_on) == 0 && sm_on == sm_off && sm_on == 1 && ssl_on == 0 && snz_on);
			ns_edp_stage6_armed = saved_s6;
			ns_edp_redirect_armed = saved_edp_a;
			ns_edp_redirect_jit_base = saved_edp_b;
			if (!s6_ok) {
				mh_ok = false;
				fprintf(stderr, "[JIT-XLFH-SELFTEST] FAIL case=seq-coalesce/stage6-edp-straddle\n");
			} else {
				fprintf(stderr, "[JIT-XLFH-SELFTEST] case=seq-coalesce/stage6-edp-straddle PASS\n");
			}

			/* #15: widened halfword/byte update pairs + multi-op updates + bridged pure ALU gaps. */
			bool wide_ok = true;
			const uint64_t alu_before = s_xl_seq_alu_bridged;
			const uint32_t prog_hupd[] = {
				D(40, 6, 5, 0),  /* lhz  r6, 0(r5) */
				D(42, 7, 5, 2),  /* lha  r7, 2(r5) */
				D(41, 8, 5, 6),  /* lhzu r8, 6(r5) */
			};
			const uint32_t prog_bupd[] = {
				D(38, 6, 5, 0),  /* stb  r6, 0(r5) */
				D(44, 7, 5, 2),  /* sth  r7, 2(r5) */
				D(39, 8, 5, 4),  /* stbu r8, 4(r5) */
			};
			const uint32_t prog_alu_ld[] = {
				D(32, 6, 5, 0),       /* lwz  r6, 0(r5) */
				D(14, 6, 6, 7),       /* addi r6, r6, 7 */
				X(444, 6, 10, 9, 0),  /* or   r10, r6, r9 */
				D(40, 7, 5, 4),       /* lhz  r7, 4(r5) */
				X(40, 11, 7, 6, 0),   /* subf r11, r7, r6 (= r6 - r7) */
				D(33, 8, 5, 8),       /* lwzu r8, 8(r5) */
			};
			const uint32_t prog_alu_st[] = {
				D(36, 6, 5, 0),       /* stw  r6, 0(r5) */
				D(14, 6, 6, 0x123),   /* addi r6, r6, 0x123 */
				D(24, 6, 6, 0x0005),  /* ori  r6, r6, 5 */
				D(45, 6, 5, 4),       /* sthu r6, 4(r5) */
			};
			/* ALU writing base r5 MUST break the run (not corrupt r5!). */
			const uint32_t prog_alu_clobber_ra[] = {
				D(32, 6, 5, 0),       /* lwz  r6, 0(r5) */
				D(14, 5, 5, 4),       /* addi r5, r5, 4 (clobbers r5!) */
				D(32, 7, 5, 0),       /* lwz  r7, 0(r5) -> reads old r5 + 4! */
			};
			for (int mode = 0; mode < 3; ++mode) {
				const uint32_t msr_v = (mode == 1) ? (MSR_BASE & ~DR) : MSR_BASE;
				const bool ap_v = (mode == 2);
				const bool fill_v = (mode == 0);
				wide_ok &= run_seq_prog(prog_hupd, 3, 5, P + 0x100u, msr_v, fill_v, false, ap_v, 0, sr_off, sf_off, sp_off, sm_off, ssl_off, snz_off) &&
				           run_seq_prog(prog_hupd, 3, 5, P + 0x100u, msr_v, fill_v, false, ap_v, 1, sr_on,  sf_on,  sp_on,  sm_on,  ssl_on,  snz_on) &&
				           memcmp(sr_on, sr_off, sizeof sr_on) == 0 && snz_on;
				wide_ok &= run_seq_prog(prog_bupd, 3, 5, P + 0x100u, msr_v, fill_v, false, ap_v, 0, sr_off, sf_off, sp_off, sm_off, ssl_off, snz_off) &&
				           run_seq_prog(prog_bupd, 3, 5, P + 0x100u, msr_v, fill_v, false, ap_v, 1, sr_on,  sf_on,  sp_on,  sm_on,  ssl_on,  snz_on) &&
				           memcmp(sr_on, sr_off, sizeof sr_on) == 0 && memcmp(sf_on, sf_off, 4096) == 0 &&
				           memcmp(sp_on, sp_off, 4096) == 0 && snz_on;
				wide_ok &= run_seq_prog(prog_alu_ld, 6, 5, P + 0x100u, msr_v, fill_v, false, ap_v, 0, sr_off, sf_off, sp_off, sm_off, ssl_off, snz_off) &&
				           run_seq_prog(prog_alu_ld, 6, 5, P + 0x100u, msr_v, fill_v, false, ap_v, 1, sr_on,  sf_on,  sp_on,  sm_on,  ssl_on,  snz_on) &&
				           memcmp(sr_on, sr_off, sizeof sr_on) == 0 && snz_on;
				wide_ok &= run_seq_prog(prog_alu_st, 4, 5, P + 0x100u, msr_v, fill_v, false, ap_v, 0, sr_off, sf_off, sp_off, sm_off, ssl_off, snz_off) &&
				           run_seq_prog(prog_alu_st, 4, 5, P + 0x100u, msr_v, fill_v, false, ap_v, 1, sr_on,  sf_on,  sp_on,  sm_on,  ssl_on,  snz_on) &&
				           memcmp(sr_on, sr_off, sizeof sr_on) == 0 && memcmp(sf_on, sf_off, 4096) == 0 &&
				           memcmp(sp_on, sp_off, 4096) == 0 && snz_on;
				wide_ok &= run_seq_prog(prog_alu_clobber_ra, 3, 5, P + 0x100u, msr_v, fill_v, false, ap_v, 0, sr_off, sf_off, sp_off, sm_off, ssl_off, snz_off) &&
				           run_seq_prog(prog_alu_clobber_ra, 3, 5, P + 0x100u, msr_v, fill_v, false, ap_v, 1, sr_on,  sf_on,  sp_on,  sm_on,  ssl_on,  snz_on) &&
				           memcmp(sr_on, sr_off, sizeof sr_on) == 0 && snz_on;
			}
			/* Fault on k=3 (on page P2) after bridged ALU on keep: must flush post-ALU r6 & r10 before slow-exit! */
			s_xlfh_fx_span_aperture_ea = P + 0xffcu;
			s_xlfh_fx_fault_ea = P2;
			wide_ok &= run_seq_prog(prog_alu_ld, 6, 5, P + 0xffcu, MSR_BASE, false, false, false, 1, sr_on, sf_on, sp_on, sm_on, ssl_on, snz_on);
			s_xlfh_fx_span_aperture_ea = 0;
			s_xlfh_fx_fault_ea = 0;
			const uint32_t w_pffc = ((uint32_t)host_of[F + 0xffcu] << 24) | ((uint32_t)host_of[F + 0xffdu] << 16) |
			                        ((uint32_t)host_of[F + 0xffeu] << 8) | (uint32_t)host_of[F + 0xfffu];
			wide_ok &= (ssl_on == 1 && sr_on[PPCR_GPR(6) / 4] == w_pffc + 7u &&
			            sr_on[PPCR_GPR(10) / 4] == ((w_pffc + 7u) | 0xddeeff00u) &&
			            sr_on[PPCR_PC / 4] == CODE + 16u);
			wide_ok &= (s_xl_seq_alu_bridged > alu_before);
			if (!wide_ok) {
				mh_ok = false;
				fprintf(stderr, "[JIT-XLFH-SELFTEST] FAIL case=seq-coalesce/widened-updates-and-alu-gaps alu=%llu ssl=%llu pc=%08x\n",
				        (unsigned long long)(s_xl_seq_alu_bridged - alu_before),
				        (unsigned long long)ssl_on, sr_on[PPCR_PC / 4]);
			} else {
				fprintf(stderr, "[JIT-XLFH-SELFTEST] case=seq-coalesce/widened-updates-and-alu-gaps PASS alu=%llu\n",
				        (unsigned long long)(s_xl_seq_alu_bridged - alu_before));
			}

			/* #36 item 4: scalar FP lfd/lfdu/stfd/stfdu/lfs/lfsu/stfs/stfsu seq-coalesce.
			 * Covers fast-hit, DR=0, aperture, update pairs, frD==rA (FPR5 off GPR5),
			 * SNaN payload preservation on lfs, PEM D.7 double->single store conversion,
			 * RO-page DSI with zero partial stores, and keep: fault on k=1 flushing k=0 FPR. */
			bool fp_seq_ok = true;
			const uint64_t fp_runs_before = s_xl_seq_runs;
			const uint64_t fp_saved_before = s_xl_seq_ops_saved;
			auto seed_fp_regs = [&](uint32_t *r) {
				const uint64_t vals[4] = {
					0x400921fb54442d18ull, /* pi (normal double) */
					0x36a0000000000000ull, /* 2^-149 (binary32 min subnormal, PEM D.7 denorm path) */
					0x7ff0008000000005ull, /* SNaN with low payload bits */
					0x8000000000000000ull, /* -0.0 */
				};
				for (int fi = 0; fi < 4; ++fi)
					memcpy(r + PPCR_FPR(5 + fi) / 4, &vals[fi], 8);
			};
			/* Place big-endian binary32 SNaN (0x7f800001) and normal float (0x3fc00000) in
			 * P+0x100..P+0x11f via a custom wrapper around run_seq_prog's seed_mem. */
			const uint32_t prog_fp_ld[] = {
				D(50, 5, 5, 0),   /* lfd  f5, 0(r5)  -- frD==rA must NOT reject FP load! */
				D(48, 6, 5, 8),   /* lfs  f6, 8(r5) */
				D(51, 7, 5, 16),  /* lfdu f7, 16(r5) */
			};
			const uint32_t prog_fp_st[] = {
				D(54, 5, 5, 0),   /* stfd  f5, 0(r5) */
				D(52, 6, 5, 8),   /* stfs  f6, 8(r5) */
				D(55, 7, 5, 16),  /* stfdu f7, 16(r5) */
			};
			const uint32_t prog_fp_s_ld_st[] = {
				D(48, 5, 5, 0),   /* lfs  f5, 0(r5) */
				D(49, 6, 5, 4),   /* lfsu f6, 4(r5) */
			};
			const uint32_t prog_fp_s_st[] = {
				D(52, 5, 5, 0),   /* stfs  f5, 0(r5) */
				D(53, 6, 5, 4),   /* stfsu f6, 4(r5) */
			};
			auto run_fp_seq = [&](const uint32_t *insns, unsigned n_insns, uint32_t base_val,
			                      uint32_t msr_v, bool fill_tlb, bool readonly_v, bool ap_v,
			                      int arm_seq, uint32_t *regs_out, uint8_t *f_out, uint8_t *p_out,
			                      uint64_t &miss_out, uint64_t &slow_out, bool &nzcv_ok_out) -> bool {
				seed_mem();
				/* Write BE SNaN (0x7f800001) at F+0x108 and P+0x108 so lfs tests SNaN payload preservation. */
				const uint8_t snan_be[4] = { 0x7f, 0x80, 0x00, 0x01 };
				memcpy(host_of + F + 0x108u, snan_be, 4);
				memcpy(host_of + P + 0x108u, snan_be, 4);
				s_xl_seq_coalesce = arm_seq;
				s_xlfh_fx_page[0] = P; s_xlfh_fx_frame[0] = host_of + F;
				s_xlfh_fx_page[1] = P2; s_xlfh_fx_frame[1] = host_of + F2;
				s_xlfh_fx_readonly = readonly_v;
				s_xlfh_fx_msr = &raw[PPCR_MSR / 4];
				tlb_clear();
				if (fill_tlb) {
					fill_entry(P, msr_v, F, false);
					if (!readonly_v) fill_entry(P, msr_v, F, true);
				}
				for (unsigned k = 0; k < n_insns; ++k) put(CODE + k * 4u, insns[k]);
				put(CODE + n_insns * 4u, 0x4E800020u); /* blr */
				ppc_jit_aarch64_flush();
				memset(raw, 0, PPCR_MSR + 4);
				raw[PPCR_GPR(5) / 4] = base_val;
				seed_fp_regs(raw);
				raw[PPCR_PC / 4] = CODE;
				raw[PPCR_MSR / 4] = msr_v;
				ppc_jit_block b = {};
				ppc_jit_aarch64_xlate_prepare(CODE, (CODE & 0xfffff000u) | 1u, host_of + (CODE & 0xfffff000u));
				bool cok = ppc_jit_aarch64_compile(CODE, ram, size, &b) && b.code;
				ppc_jit_aarch64_xlate_done(CODE, (CODE & 0xfffff000u) | 1u);
				if (!cok) return false;
				s_xlfh_fx_aperture = ap_v;
				uint64_t m0, fi0, sl0, m1, fi1, sl1;
				counts(m0, fi0, sl0);
				uint64_t nzcv_before = 0xA0000000ull, nzcv_after = 0;
				{
					register void *x0_r __asm__("x0") = regs;
					register void *x16_f __asm__("x16") = (void *)b.code;
					__asm__ volatile(
						"msr nzcv, %2\n blr x16\n mrs %1, nzcv\n"
						: "+r"(x0_r), "=r"(nzcv_after)
						: "r"(nzcv_before), "r"(x16_f)
						: "x1","x2","x3","x4","x5","x6","x7","x8","x9","x10","x11","x12",
						  "x13","x14","x15","x17",
#if !defined(__APPLE__)
						  "x18",
#endif
						  "x30","memory","cc");
				}
				s_xlfh_fx_aperture = false;
				counts(m1, fi1, sl1);
				miss_out = m1 - m0;
				slow_out = sl1 - sl0;
				nzcv_ok_out = ((nzcv_after & 0xF0000000ull) == nzcv_before);
				memcpy(regs_out, raw, PPCR_MSR + 4);
				memcpy(f_out, host_of + F, 4096);
				memcpy(p_out, host_of + P, 4096);
				return true;
			};
			for (int mode = 0; mode < 3; ++mode) {
				const uint32_t msr_v = (mode == 1) ? (MSR_BASE & ~DR) : MSR_BASE;
				const bool ap_v = (mode == 2);
				const bool fill_v = (mode == 0);
				fp_seq_ok &= run_fp_seq(prog_fp_ld, 3, P + 0x100u, msr_v, fill_v, false, ap_v, 0, sr_off, sf_off, sp_off, sm_off, ssl_off, snz_off) &&
				             run_fp_seq(prog_fp_ld, 3, P + 0x100u, msr_v, fill_v, false, ap_v, 1, sr_on,  sf_on,  sp_on,  sm_on,  ssl_on,  snz_on) &&
				             memcmp(sr_on, sr_off, sizeof sr_on) == 0 && snz_on;
				fp_seq_ok &= run_fp_seq(prog_fp_st, 3, P + 0x100u, msr_v, fill_v, false, ap_v, 0, sr_off, sf_off, sp_off, sm_off, ssl_off, snz_off) &&
				             run_fp_seq(prog_fp_st, 3, P + 0x100u, msr_v, fill_v, false, ap_v, 1, sr_on,  sf_on,  sp_on,  sm_on,  ssl_on,  snz_on) &&
				             memcmp(sr_on, sr_off, sizeof sr_on) == 0 && memcmp(sf_on, sf_off, 4096) == 0 &&
				             memcmp(sp_on, sp_off, 4096) == 0 && snz_on;
				fp_seq_ok &= run_fp_seq(prog_fp_s_ld_st, 2, P + 0x108u, msr_v, fill_v, false, ap_v, 0, sr_off, sf_off, sp_off, sm_off, ssl_off, snz_off) &&
				             run_fp_seq(prog_fp_s_ld_st, 2, P + 0x108u, msr_v, fill_v, false, ap_v, 1, sr_on,  sf_on,  sp_on,  sm_on,  ssl_on,  snz_on) &&
				             memcmp(sr_on, sr_off, sizeof sr_on) == 0 && snz_on;
				fp_seq_ok &= run_fp_seq(prog_fp_s_st, 2, P + 0x100u, msr_v, fill_v, false, ap_v, 0, sr_off, sf_off, sp_off, sm_off, ssl_off, snz_off) &&
				             run_fp_seq(prog_fp_s_st, 2, P + 0x100u, msr_v, fill_v, false, ap_v, 1, sr_on,  sf_on,  sp_on,  sm_on,  ssl_on,  snz_on) &&
				             memcmp(sr_on, sr_off, sizeof sr_on) == 0 && memcmp(sf_on, sf_off, 4096) == 0 &&
				             memcmp(sp_on, sp_off, 4096) == 0 && snz_on;
			}
			/* RO-page store DSI: zero partial stores and r5 unmodified! */
			fp_seq_ok &= run_fp_seq(prog_fp_st, 3, P + 0x100u, MSR_BASE, true, true, false, 0, sr_off, sf_off, sp_off, sm_off, ssl_off, snz_off) &&
			             run_fp_seq(prog_fp_st, 3, P + 0x100u, MSR_BASE, true, true, false, 1, sr_on,  sf_on,  sp_on,  sm_on,  ssl_on,  snz_on) &&
			             ssl_on == 1 && sr_on[PPCR_GPR(5) / 4] == P + 0x100u &&
			             memcmp(sf_on, sf_off, 4096) == 0 && memcmp(sp_on, sp_off, 4096) == 0;
			/* keep: fault on k=1 (lfd f6 at P2) after k=0 (lfd f5 at P+0xff8) MUST flush f5 to RSTATE and leave r5 unmodified! */
			const uint32_t prog_fp_k1_fault[] = {
				D(50, 5, 5, 0),   /* lfd  f5, 0(r5)  -> P+0xff8 (succeeds on keep:) */
				D(51, 6, 5, 8),   /* lfdu f6, 8(r5)  -> P2 (faults -> slow exit at CODE+4) */
			};
			s_xlfh_fx_span_aperture_ea = P + 0xff8u;
			s_xlfh_fx_span_min_width = 8u;
			s_xlfh_fx_fault_ea = P2;
			fp_seq_ok &= run_fp_seq(prog_fp_k1_fault, 2, P + 0xff8u, MSR_BASE, false, false, false, 1, sr_on, sf_on, sp_on, sm_on, ssl_on, snz_on);
			s_xlfh_fx_span_aperture_ea = 0;
			s_xlfh_fx_span_min_width = 4u;
			s_xlfh_fx_fault_ea = 0;
			uint64_t want_f5 = 0, got_f5 = 0;
			for (int bi = 0; bi < 8; ++bi)
				want_f5 = (want_f5 << 8) | (uint64_t)host_of[F + 0xff8u + bi];
			memcpy(&got_f5, sr_on + PPCR_FPR(5) / 4, 8);
			/* Slow exit at k=1 (CODE+4) hands lfdu f6,8(r5) to the interpreter with
			 * DR=0, which advances PC -> CODE+8 and r5 -> P+0x1000 while preserving
			 * the k=0 translated load of f5 (from F+0xff8) flushed to RSTATE. */
			fp_seq_ok &= (ssl_on == 1 && got_f5 == want_f5 &&
			              sr_on[PPCR_GPR(5) / 4] == P + 0x1000u &&
			              sr_on[PPCR_PC / 4] == CODE + 8u);
			if (jit_scalar_fp_fast_enabled())
				fp_seq_ok &= (s_xl_seq_runs > fp_runs_before && s_xl_seq_ops_saved > fp_saved_before);
			if (!fp_seq_ok) {
				mh_ok = false;
				fprintf(stderr, "[JIT-XLFH-SELFTEST] FAIL case=seq-coalesce/fp-loads-stores runs=%llu saved=%llu ssl=%llu pc=%08x f5=%016llx want=%016llx\n",
				        (unsigned long long)(s_xl_seq_runs - fp_runs_before),
				        (unsigned long long)(s_xl_seq_ops_saved - fp_saved_before),
				        (unsigned long long)ssl_on, sr_on[PPCR_PC / 4],
				        (unsigned long long)got_f5, (unsigned long long)want_f5);
			} else {
				fprintf(stderr, "[JIT-XLFH-SELFTEST] case=seq-coalesce/fp-loads-stores PASS runs=%llu saved=%llu\n",
				        (unsigned long long)(s_xl_seq_runs - fp_runs_before),
				        (unsigned long long)(s_xl_seq_ops_saved - fp_saved_before));
			}
		}
		/* 9. NS_JIT_SEQ_SPAN_EXT targeted edge-case vectors:
		 *    (a) Mixed load+store RMW + leading update + rlwinm bridging (DR=1 hit, DR=0 keep, RO fault, straddle);
		 *    (b) Chained lwzu x4 and stwu x4 updates (DR=1 hit, DR=0 keep, straddle);
		 *    (c) Aliasing across mixed widths (stw/lhz/stb/lwz/lbz on same base);
		 *    (d) Base-register clobber (stwu r5,4(r5); stwu r5,4(r5); lwzu+ALU-reading-r5+lwz; lwz overwriting r5). */
		if (mh_ok && seq_mutant == 0) {
			const int saved_ext = s_xl_seq_ext;
			const uint64_t ext_runs_before = s_xl_seq_ext_runs;
			const uint64_t ext_rmw_before = s_xl_seq_ext_rmw_runs;
			const uint64_t ext_upd_before = s_xl_seq_ext_update_runs;
			auto rlwinm_op = [](uint32_t ra_r, uint32_t rs_r, uint32_t sh, uint32_t mb, uint32_t me) -> uint32_t {
				return (21u << 26) | (rs_r << 21) | (ra_r << 16) | (sh << 11) | (mb << 6) | (me << 1);
			};
			bool ext_ok = true;
			unsigned ext_fail_mask = 0;
			/* (a) Mixed RMW + leading update + rlwinm bridging */
			const uint32_t prog_rmw[] = {
				D(33, 6, 5, 4),                /* lwzu r6, 4(r5) */
				rlwinm_op(6, 6, 2, 0, 29),     /* slwi r6, r6, 2 */
				D(14, 6, 6, 7),                /* addi r6, r6, 7 */
				D(36, 6, 5, 0),                /* stw r6, 0(r5) */
				D(33, 7, 5, 4),                /* lwzu r7, 4(r5) */
				D(14, 7, 7, 11),               /* addi r7, r7, 11 */
				D(36, 7, 5, 0),                /* stw r7, 0(r5) */
			};
			for (int dr = 0; dr < 2; ++dr) {
				const uint32_t msr_v = dr ? MSR_BASE : (MSR_BASE & ~DR);
				s_xl_seq_ext = 0;
				bool sub = run_seq_prog(prog_rmw, 7, 5, P + 0x100u, msr_v, true, false, false, 0, sr_off, sf_off, sp_off, sm_off, ssl_off, snz_off);
				s_xl_seq_ext = 1;
				sub &= run_seq_prog(prog_rmw, 7, 5, P + 0x100u, msr_v, true, false, false, 1, sr_on, sf_on, sp_on, sm_on, ssl_on, snz_on);
				sub &= memcmp(sr_on, sr_off, sizeof sr_on) == 0 &&
				       memcmp(sf_on, sf_off, 4096) == 0 && memcmp(sp_on, sp_off, 4096) == 0 && snz_on;
				if (dr) sub &= (sm_on == 0 && sr_on[PPCR_GPR(5) / 4] == P + 0x108u);
				if (!sub) { ext_ok = false; ext_fail_mask |= (1u << dr); }
			}
			/* (a2) RO page fault: load-then-store must miss & slow-exit without corrupting r5/frame */
			s_xl_seq_ext = 1;
			{
				bool sub = run_seq_prog(prog_rmw, 7, 5, P + 0x100u, MSR_BASE, true, true, false, 1, sr_on, sf_on, sp_on, sm_on, ssl_on, snz_on);
				sub &= (sm_on == 1 && ssl_on == 1);
				if (!sub) { ext_ok = false; ext_fail_mask |= (1u << 2); }
			}
			/* (a3) Page boundary straddle at P + 0xff8: span [P+0xffc, P+0x1004) crosses page ->
			 * must miss & slow-exit at op0 (lwzu r6, 4(r5)), so interpreter executes op0 once
			 * (r5 becomes P+0xffc, PC becomes CODE+4) and never executes op4 on the wrong page. */
			{
				bool sub = run_seq_prog(prog_rmw, 7, 5, P + 0xff8u, MSR_BASE, true, false, false, 1, sr_on, sf_on, sp_on, sm_on, ssl_on, snz_on);
				sub &= (sm_on == 1 && ssl_on == 1 && sr_on[PPCR_GPR(5) / 4] == P + 0xffcu && sr_on[PPCR_PC / 4] == CODE + 4u);
				if (!sub) { ext_ok = false; ext_fail_mask |= (1u << 3); }
			}

			/* (b) Chained lwzu x4 and stwu x4 updates */
			const uint32_t prog_chain_ld[] = {
				D(33, 6, 5, 4), D(33, 7, 5, 4), D(33, 8, 5, 4), D(33, 9, 5, 4),
			};
			const uint32_t prog_chain_st[] = {
				D(37, 6, 5, 4), D(37, 7, 5, 4), D(37, 8, 5, 4), D(37, 9, 5, 4),
			};
			for (int dr = 0; dr < 2; ++dr) {
				const uint32_t msr_v = dr ? MSR_BASE : (MSR_BASE & ~DR);
				s_xl_seq_ext = 0;
				bool sub1 = run_seq_prog(prog_chain_ld, 4, 5, P + 0x100u, msr_v, true, false, false, 0, sr_off, sf_off, sp_off, sm_off, ssl_off, snz_off);
				s_xl_seq_ext = 1;
				sub1 &= run_seq_prog(prog_chain_ld, 4, 5, P + 0x100u, msr_v, true, false, false, 1, sr_on, sf_on, sp_on, sm_on, ssl_on, snz_on);
				sub1 &= memcmp(sr_on, sr_off, sizeof sr_on) == 0 && snz_on && sr_on[PPCR_GPR(5) / 4] == P + 0x110u;
				if (!sub1) { ext_ok = false; ext_fail_mask |= (1u << (4 + dr)); }
				s_xl_seq_ext = 0;
				bool sub2 = run_seq_prog(prog_chain_st, 4, 5, P + 0x100u, msr_v, true, false, false, 0, sr_off, sf_off, sp_off, sm_off, ssl_off, snz_off);
				s_xl_seq_ext = 1;
				sub2 &= run_seq_prog(prog_chain_st, 4, 5, P + 0x100u, msr_v, true, false, false, 1, sr_on, sf_on, sp_on, sm_on, ssl_on, snz_on);
				sub2 &= memcmp(sr_on, sr_off, sizeof sr_on) == 0 &&
				        memcmp(sf_on, sf_off, 4096) == 0 && memcmp(sp_on, sp_off, 4096) == 0 && snz_on;
				if (!sub2) { ext_ok = false; ext_fail_mask |= (1u << (6 + dr)); }
			}
			/* (c) Aliasing across mixed widths */
			const uint32_t prog_alias[] = {
				D(36, 6, 5, 0),  /* stw r6, 0(r5) */
				D(40, 7, 5, 0),  /* lhz r7, 0(r5) */
				D(40, 8, 5, 2),  /* lhz r8, 2(r5) */
				D(38, 9, 5, 1),  /* stb r9, 1(r5) */
				D(32, 10, 5, 0), /* lwz r10, 0(r5) */
				D(34, 11, 5, 1), /* lbz r11, 1(r5) */
			};
			{
				s_xl_seq_ext = 0;
				bool sub = run_seq_prog(prog_alias, 6, 5, P + 0x100u, MSR_BASE, true, false, false, 0, sr_off, sf_off, sp_off, sm_off, ssl_off, snz_off);
				s_xl_seq_ext = 1;
				sub &= run_seq_prog(prog_alias, 6, 5, P + 0x100u, MSR_BASE, true, false, false, 1, sr_on, sf_on, sp_on, sm_on, ssl_on, snz_on);
				sub &= memcmp(sr_on, sr_off, sizeof sr_on) == 0 && memcmp(sf_on, sf_off, 4096) == 0 && sm_on == 0 && snz_on;
				if (!sub) { ext_ok = false; ext_fail_mask |= (1u << 8); }
			}

			/* (d) Base-register clobber & ALU reading rA after update */
			const uint32_t prog_clobber[] = {
				D(37, 5, 5, 4),  /* stwu r5, 4(r5): stores old r5, updates r5 */
				D(37, 5, 5, 4),  /* stwu r5, 4(r5): must NOT coalesce with stale pre-update r5! */
				D(33, 6, 5, 4),  /* lwzu r6, 4(r5) */
				D(14, 7, 5, 1),  /* addi r7, r5, 1: reads updated r5! */
				D(32, 8, 5, 0),  /* lwz r8, 0(r5) */
				D(32, 9, 5, 4),  /* lwz r9, 4(r5) */
				D(32, 5, 5, 0),  /* lwz r5, 0(r5): overwrites base r5 */
			};
			{
				s_xl_seq_ext = 0;
				bool sub = run_seq_prog(prog_clobber, 7, 5, P + 0x100u, MSR_BASE, true, false, false, 0, sr_off, sf_off, sp_off, sm_off, ssl_off, snz_off);
				s_xl_seq_ext = 1;
				sub &= run_seq_prog(prog_clobber, 7, 5, P + 0x100u, MSR_BASE, true, false, false, 1, sr_on, sf_on, sp_on, sm_on, ssl_on, snz_on);
				sub &= memcmp(sr_on, sr_off, sizeof sr_on) == 0 && memcmp(sf_on, sf_off, 4096) == 0 && snz_on;
				if (!sub) { ext_ok = false; ext_fail_mask |= (1u << 9); }
			}

			if (!(s_xl_seq_ext_runs > ext_runs_before &&
			      s_xl_seq_ext_rmw_runs > ext_rmw_before &&
			      s_xl_seq_ext_update_runs > ext_upd_before)) {
				ext_ok = false; ext_fail_mask |= (1u << 10);
			}
			s_xl_seq_ext = saved_ext;
			if (!ext_ok) {
				mh_ok = false;
				fprintf(stderr, "[JIT-XLFH-SELFTEST] FAIL case=seq-coalesce/ext-edge-cases mask=0x%x runs=%llu rmw=%llu upd=%llu\n",
				        ext_fail_mask,
				        (unsigned long long)(s_xl_seq_ext_runs - ext_runs_before),
				        (unsigned long long)(s_xl_seq_ext_rmw_runs - ext_rmw_before),
				        (unsigned long long)(s_xl_seq_ext_update_runs - ext_upd_before));
			} else {
				fprintf(stderr, "[JIT-XLFH-SELFTEST] case=seq-coalesce/ext-edge-cases PASS runs=%llu rmw=%llu upd=%llu\n",
				        (unsigned long long)(s_xl_seq_ext_runs - ext_runs_before),
				        (unsigned long long)(s_xl_seq_ext_rmw_runs - ext_rmw_before),
				        (unsigned long long)(s_xl_seq_ext_update_runs - ext_upd_before));
			}
		}
		{
			/* #36 item 6: tight XLATE self-loop register persistence:
			 *  (a) 1-load lwzu+add+bdnz crossing into fault page P2 on iter 3 -> proves
			 *      iter>=1 dirty-register marking + back-edge CTR writeback parity vs =0;
			 *  (b) 1-store stbu+addi+bdnz over 80 iters (crosses 64-iter poll boundary) ->
			 *      proves 1-mem-op MSR/TLB hoist + exact memory/register parity vs =0;
			 *  (c) AltiVec lvx+vadduwm+stvx+addi+addi+bdnz crossing into P2 on iter 2 ->
			 *      proves VR RA dirty-marking + iter>=1 fault parity under XLATE. */
			const int saved_sl = s_jit_self_loop_persist;
			const uint64_t sl_blocks_before = s_sl_blocks;
			const uint64_t sl_mem_before = s_sl_mem_loops;
			bool sl_ok = true;

			auto run_sl_xlate = [&](const uint32_t *insns, unsigned n_insns,
			                        uint32_t r3_init, uint32_t r4_init, uint32_t r5_init,
			                        uint32_t r6_init, uint32_t ctr_init, uint32_t fault_ea,
			                        int arm_sl, uint32_t *regs_out, uint8_t *f_out,
			                        uint64_t &hoist_delta, uint64_t &slow_delta) -> bool {
				seed_mem();
				s_jit_self_loop_persist = arm_sl;
				s_xlfh_fx_page[0] = P; s_xlfh_fx_frame[0] = host_of + F;
				s_xlfh_fx_page[1] = P2; s_xlfh_fx_frame[1] = host_of + F2;
				s_xlfh_fx_readonly = false;
				s_xlfh_fx_fault_ea = fault_ea;
				s_xlfh_fx_msr = &raw[PPCR_MSR / 4];
				tlb_clear();
				fill_entry(P, MSR_BASE, F, false);
				fill_entry(P, MSR_BASE, F, true);
				for (unsigned k = 0; k < n_insns; ++k) put(CODE + k * 4u, insns[k]);
				put(CODE + n_insns * 4u, 0x00000000u); /* zero sentinel so =0 and =1 both stop at CODE + n*4 */
				ppc_jit_aarch64_flush();
				memset(raw, 0, PPCR_MSR + 4);
				raw[PPCR_GPR(3) / 4] = r3_init;
				raw[PPCR_GPR(4) / 4] = r4_init;
				raw[PPCR_GPR(5) / 4] = r5_init;
				raw[PPCR_GPR(6) / 4] = r6_init;
				raw[PPCR_CTR / 4] = ctr_init;
				raw[PPCR_LR / 4] = 0x12340000u;
				raw[PPCR_PC / 4] = CODE;
				raw[PPCR_MSR / 4] = MSR_BASE;
				const uint64_t h0 = s_xl_msr_hoist_blocks;
				ppc_jit_block b = {};
				ppc_jit_aarch64_xlate_prepare(CODE, (CODE & 0xfffff000u) | 1u, host_of + (CODE & 0xfffff000u));
				bool cok = ppc_jit_aarch64_compile(CODE, ram, size, &b) && b.code;
				ppc_jit_aarch64_xlate_done(CODE, (CODE & 0xfffff000u) | 1u);
				hoist_delta = s_xl_msr_hoist_blocks - h0;
				if (!cok) { s_xlfh_fx_fault_ea = 0; return false; }
				uint64_t m0, fi0, sl0, m1, fi1, sl1;
				counts(m0, fi0, sl0);
				for (int step = 0; step < 256 && raw[PPCR_PC / 4] == CODE; ++step)
					ppc_jit_invoke((ppc_jit_entry_fn)(void *)b.code, regs);
				counts(m1, fi1, sl1);
				s_xlfh_fx_fault_ea = 0;
				slow_delta = sl1 - sl0;
				memcpy(regs_out, raw, PPCR_MSR + 4);
				memcpy(f_out, host_of + F, 4096);
				return true;
			};

			/* (a) 1-load lwzu + add + bdnz: iter 0..2 hit F+0xff4..0xffc, iter 3 faults at P2! */
			const uint32_t sl_lwzu[] = {
				D(33, 4, 3, 4),                              /* lwzu r4, 4(r3) */
				(31u << 26) | (5u << 21) | (5u << 16) | (4u << 11) | (266u << 1), /* add r5, r5, r4 */
				(16u << 26) | (16u << 21) | (0xFFF8u),       /* bdnz -8 */
			};
			uint64_t hd_off = 0, sd_off = 0, hd_on = 0, sd_on = 0;
			const bool a_ok =
			    run_sl_xlate(sl_lwzu, 3, P + 0xff0u, 0, 0, 0, 10, P2, 0, sr_off, sf_off, hd_off, sd_off) &&
			    run_sl_xlate(sl_lwzu, 3, P + 0xff0u, 0, 0, 0, 10, P2, 1, sr_on,  sf_on,  hd_on,  sd_on) &&
			    memcmp(sr_on, sr_off, sizeof sr_on) == 0 &&
			    sd_on == 1 && hd_on >= 1 && sr_on[PPCR_CTR / 4] == 7u;

			/* (b) 1-store stbu + addi + bdnz over 80 iterations (crosses 64-iter poll boundary). */
			const uint32_t sl_stbu[] = {
				D(39, 4, 3, 1),                              /* stbu r4, 1(r3) */
				D(14, 4, 4, 1),                              /* addi r4, r4, 1 */
				(16u << 26) | (16u << 21) | (0xFFF8u),       /* bdnz -8 */
			};
			const bool b_ok =
			    run_sl_xlate(sl_stbu, 3, P + 0x100u - 1u, 0x21u, 0, 0, 80, 0, 0, sr_off, sf_off, hd_off, sd_off) &&
			    run_sl_xlate(sl_stbu, 3, P + 0x100u - 1u, 0x21u, 0, 0, 80, 0, 1, sr_on,  sf_on,  hd_on,  sd_on) &&
			    memcmp(sr_on, sr_off, sizeof sr_on) == 0 &&
			    memcmp(sf_on, sf_off, 4096) == 0 &&
			    hd_on >= 1 && sr_on[PPCR_CTR / 4] == 0u;

			/* (c) AltiVec lvx + vadduwm + stvx + addi + addi + bdnz faulting on iter 2 at P2! */
			const uint32_t sl_vec[] = {
				(31u << 26) | (4u << 21) | (0u << 16) | (3u << 11) | (103u << 1), /* lvx v4, 0, r3 */
				(4u << 26)  | (5u << 21) | (5u << 16) | (4u << 11) | 128u,        /* vadduwm v5, v5, v4 */
				(31u << 26) | (5u << 21) | (0u << 16) | (6u << 11) | (231u << 1), /* stvx v5, 0, r6 */
				D(14, 3, 3, 16),                                                  /* addi r3, r3, 16 */
				D(14, 6, 6, 16),                                                  /* addi r6, r6, 16 */
				(16u << 26) | (16u << 21) | (0xFFECu),                            /* bdnz -20 */
			};
			s_xlfh_fx_span_min_width = 16u;
			const bool c_ok =
			    run_sl_xlate(sl_vec, 6, P + 0xfe0u, 0, 0, P + 0x200u, 6, P2, 0, sr_off, sf_off, hd_off, sd_off) &&
			    run_sl_xlate(sl_vec, 6, P + 0xfe0u, 0, 0, P + 0x200u, 6, P2, 1, sr_on,  sf_on,  hd_on,  sd_on) &&
			    memcmp(sr_on, sr_off, sizeof sr_on) == 0 &&
			    memcmp(sf_on, sf_off, 4096) == 0 &&
			    sd_on == 1 && sr_on[PPCR_CTR / 4] == 4u;
			s_xlfh_fx_span_min_width = 4u;

			sl_ok = a_ok && b_ok && c_ok &&
			        (s_sl_blocks >= sl_blocks_before + 3u && s_sl_mem_loops >= sl_mem_before + 3u);
			s_jit_self_loop_persist = saved_sl;
			if (!sl_ok) {
				mh_ok = false;
				fprintf(stderr, "[JIT-XLFH-SELFTEST] FAIL case=self-loop/xlate-fault-and-hoist a=%d b=%d c=%d blocks=%llu mem=%llu ctr=%u sd=%llu hd=%llu\n",
				        a_ok ? 1 : 0, b_ok ? 1 : 0, c_ok ? 1 : 0,
				        (unsigned long long)(s_sl_blocks - sl_blocks_before),
				        (unsigned long long)(s_sl_mem_loops - sl_mem_before),
				        sr_on[PPCR_CTR / 4], (unsigned long long)sd_on, (unsigned long long)hd_on);
			} else {
				fprintf(stderr, "[JIT-XLFH-SELFTEST] case=self-loop/xlate-fault-and-hoist PASS blocks=%llu mem=%llu\n",
				        (unsigned long long)(s_sl_blocks - sl_blocks_before),
				        (unsigned long long)(s_sl_mem_loops - sl_mem_before));
			}

			/* (d) Speedometer-shape diamond + DR=1 XLATE + ctr_cold_flush fault parity:
			 * lhau r5,2(r3); lhau r6,2(r4); cmpw cr0,r5,r6; ble cr0,+16;
			 * addi r7,r5,0; sthu r6,0(r3); sthu r7,0(r4); bdnz -28.
			 * Tests: both fast-skip & swap arms across P -> P2 page crossing,
			 * ctr_cold flush on RO sthu fault, and NS_JIT_SELF_LOOP_DIAMOND=0 parity. */
			{
				const int saved_sl2 = s_jit_self_loop_persist;
				const int saved_dia = s_jit_self_loop_diamond;
				const int saved_cf2 = s_xl_cold_flush;
				const uint64_t dia_b0 = s_sl_diamond_blocks;
				const uint64_t ctr_c0 = s_sl_ctr_cold_flush_blocks;
				const uint32_t sl_diamond[] = {
					D(43, 5, 3, 2),                                         /* lhau r5, 2(r3) */
					D(43, 6, 4, 2),                                         /* lhau r6, 2(r4) */
					(31u << 26) | (0u << 23) | (5u << 16) | (6u << 11),     /* cmpw cr0, r5, r6 */
					(16u << 26) | (4u << 21) | (1u << 16) | 16u,            /* ble cr0, +16 -> bdnz */
					D(14, 7, 5, 0),                                         /* addi r7, r5, 0 */
					D(45, 6, 3, 0),                                         /* sthu r6, 0(r3) */
					D(45, 7, 4, 0),                                         /* sthu r7, 0(r4) */
					(16u << 26) | (16u << 21) | 0xFFE4u,                    /* bdnz -28 */
				};
				auto run_diamond_xlate = [&](const uint32_t *insns, unsigned n_insns,
				                             uint32_t r3_i, uint32_t r4_i, uint32_t ctr_i,
				                             bool ro_mode, int sl_on,
				                             uint32_t regs_out[PPCR_MSR / 4 + 1],
				                             uint8_t f_out[4096], uint8_t f2_out[4096],
				                             uint64_t &slow_delta, bool stop_at_fault = false,
				                             unsigned poll_iter = 0, bool fault_load = false) -> bool {
					s_jit_self_loop_persist = sl_on;
					s_jit_self_loop_diamond = sl_on;
					s_xl_cold_flush = 1;
					seed_mem();
					/* Put alternating sorted/unsorted big-endian s16 pairs straddling P -> P2. */
					static const int16_t pairs_a[8] = { 10, 50, 20, -3, 100, 15, 7, 99 };
					static const int16_t pairs_b[8] = { 20, 12, 20, -9,  80, 15, 8, 11 };
					for (int k = 0; k < 8; ++k) {
						const uint32_t ea_a = (uint32_t)(r3_i + 2 + k * 2);
						const uint32_t ea_b = (uint32_t)(r4_i + 2 + k * 2);
						auto wr16 = [&](uint32_t ea, int16_t v) {
							uint8_t *dst = ((ea & 0xfffff000u) == P) ? (host_of + F + (ea & 0xfffu))
							                                          : (host_of + F2 + (ea & 0xfffu));
							uint16_t u = (uint16_t)v;
							dst[0] = (uint8_t)(u >> 8);
							dst[1] = (uint8_t)(u & 0xffu);
						};
						wr16(ea_a, pairs_a[k]);
						wr16(ea_b, pairs_b[k]);
					}
					s_xlfh_fx_page[0] = P;  s_xlfh_fx_frame[0] = host_of + F;
					s_xlfh_fx_page[1] = P2; s_xlfh_fx_frame[1] = host_of + F2;
					s_xlfh_fx_readonly = ro_mode;
					s_xlfh_fx_fault_ea = fault_load ? P2 : 0;
					s_xlfh_fx_msr = &raw[PPCR_MSR / 4];
					tlb_clear();
					fill_entry(P, MSR_BASE, F, false);
					if (!ro_mode) fill_entry(P, MSR_BASE, F, true);
					for (unsigned k = 0; k < n_insns; ++k) put(CODE + k * 4u, insns[k]);
					put(CODE + n_insns * 4u, 0x00000000u);
					ppc_jit_aarch64_flush();
					memset(raw, 0, PPCR_MSR + 4);
					raw[PPCR_GPR(3) / 4] = r3_i;
					raw[PPCR_GPR(4) / 4] = r4_i;
					raw[PPCR_CTR / 4] = ctr_i;
					raw[PPCR_PC / 4] = CODE;
					raw[PPCR_MSR / 4] = MSR_BASE;
					ns_xlate_armed = 1;
					bool saw_poll = false;
					ppc_jit_block blk_cache[16] = {};
					uint64_t m0, fi0, sl0, m1, fi1, sl1;
					counts(m0, fi0, sl0);
					for (int step = 0; step < 256; ++step) {
						const uint32_t cur = raw[PPCR_PC / 4];
						if (cur < CODE || cur >= CODE + n_insns * 4u)
							break;
						const uint32_t bidx = (cur - CODE) / 4u;
						if (!blk_cache[bidx].code) {
							ppc_jit_aarch64_xlate_prepare(cur, (CODE & 0xfffff000u) | 1u, host_of + (CODE & 0xfffff000u));
							bool cok = ppc_jit_aarch64_compile(cur, ram, size, &blk_cache[bidx]) && blk_cache[bidx].code;
							ppc_jit_aarch64_xlate_done(cur, (CODE & 0xfffff000u) | 1u);
							if (!cok) return false;
						}
						if (poll_iter && !saw_poll) {
							s_xlfh_fx_poll_flags = &raw[PPCR_SPCFLAGS / 4];
							s_xlfh_fx_poll_ea = P2;
						}
						ppc_jit_invoke((ppc_jit_entry_fn)(void *)blk_cache[bidx].code, regs);
						s_xlfh_fx_poll_flags = nullptr;
						if (poll_iter && (raw[PPCR_SPCFLAGS / 4] & 1u)) {
							// Iteration five swaps 100 and 80. Six skips the stores
							// on equality and must retain the previous swap's r7.
							const bool swap = poll_iter == 5;
							if (saw_poll || raw[PPCR_PC / 4] != CODE ||
							    raw[PPCR_GPR(3) / 4] != P2 ||
							    raw[PPCR_GPR(4) / 4] != r4_i + poll_iter * 2 ||
							    raw[PPCR_GPR(7) / 4] != 100 ||
							    raw[PPCR_GPR(10) / 4] != poll_iter ||
							    raw[PPCR_GPR(12) / 4] != poll_iter + 2 ||
							    (raw[PPCR_CR / 4] >> 28) != 8 ||
							    host_of[F2] != 0 || host_of[F2 + 1] != (swap ? 80 : 15))
								return false;
							saw_poll = true;
							raw[PPCR_SPCFLAGS / 4] &= ~1u;
						}
						// The fault fixture clears MSR.DR. Re-entering here would
						// execute the remaining guest instructions in real mode.
						if (stop_at_fault && !(raw[PPCR_MSR / 4] & 0x10u))
							break;
					}
					counts(m1, fi1, sl1);
					slow_delta = sl1 - sl0;
					memcpy(regs_out, raw, PPCR_MSR + 4);
					memcpy(f_out, host_of + F, 4096);
					memcpy(f2_out, host_of + F2, 4096);
					s_xlfh_fx_fault_ea = 0;
					s_xlfh_fx_readonly = false;
					return !poll_iter || saw_poll;
				};
				static uint8_t df_off[4096], df2_off[4096], df_on[4096], df2_on[4096];
				uint32_t dr_off[PPCR_MSR / 4 + 1], dr_on[PPCR_MSR / 4 + 1];
				uint64_t dsl_off = 0, dsl_on = 0;
				/* 1) RW cross-page P+0xff6..P2+0x006 (8 iterations crossing page boundary). */
				const bool d1_ok =
				    run_diamond_xlate(sl_diamond, 8, P + 0xff4u, P + 0xfd4u, 8u, false, 0, dr_off, df_off, df2_off, dsl_off) &&
				    run_diamond_xlate(sl_diamond, 8, P + 0xff4u, P + 0xfd4u, 8u, false, 1, dr_on,  df_on,  df2_on,  dsl_on) &&
				    memcmp(dr_on, dr_off, sizeof dr_on) == 0 &&
				    memcmp(df_on, df_off, 4096) == 0 &&
				    memcmp(df2_on, df2_off, 4096) == 0 &&
				    dr_on[PPCR_CTR / 4] == 0u && dsl_on == 0u;
				/* 2) RO fault with ctr_cold_flush: iter 0 skips (10<=20), iter 1 swaps (50>12) ->
				 * sthu cold_miss -> slow_exit (dsl==1) must flush CTR matching =0 arm. */
				uint32_t d2r_off[PPCR_MSR / 4 + 1], d2r_on[PPCR_MSR / 4 + 1];
				uint64_t d2sl_off = 0, d2sl_on = 0;
				const bool d2_ok =
				    run_diamond_xlate(sl_diamond, 8, P + 0x100u, P + 0x200u, 8u, true, 0, d2r_off, df_off, df2_off, d2sl_off) &&
				    run_diamond_xlate(sl_diamond, 8, P + 0x100u, P + 0x200u, 8u, true, 1, d2r_on,  df_on,  df2_on,  d2sl_on) &&
				    memcmp(d2r_on, d2r_off, sizeof d2r_on) == 0 &&
				    memcmp(df_on, df_off, 4096) == 0 &&
				    d2sl_on == 1u;
				const bool d_cnt_ok = (s_sl_diamond_blocks > dia_b0) &&
				                      (s_sl_ctr_cold_flush_blocks > ctr_c0);
				// Only the skipped region contains stores. The first pair skips it,
				// the second enters it. On a read-only page the first store must
				// fault with the current iteration's dirty locals still visible.
				if (jit_self_loop_segmented_enabled()) {
					const uint32_t wide[] = {
						D(14, 3, 3, 2), D(14, 4, 4, 2),
						(31u << 26) | (5u << 21) | (3u << 11) | (343u << 1),
						(31u << 26) | (6u << 21) | (4u << 11) | (343u << 1),
						sl_diamond[2],
						(16u << 26) | (4u << 21) | (1u << 16) | 24u,
						D(14, 7, 5, 0), D(14, 8, 6, 0), D(14, 9, 7, 0),
						D(44, 8, 3, 0), D(44, 9, 4, 0),
						D(14, 10, 10, 1), D(14, 11, 10, 1), D(14, 12, 11, 1),
						D(11, 0, 10, 8), (16u << 26) | (12u << 21) | 0xffc4u,
					};
					for (int ro = 0; ro <= 1; ++ro) {
						auto run = [&](int enabled, uint32_t *r, uint8_t *f, uint8_t *f2, uint64_t &slow) {
							return run_diamond_xlate(wide, sizeof wide / sizeof *wide,
							                         P + 0xff4u, P + 0xfd4u, 0, ro, enabled, r, f, f2, slow, ro);
						};
						const bool baseline = run(0, dr_off, df_off, df2_off, dsl_off);
						const uint64_t before = s_sl_segmented_blocks;

						const bool ok = baseline && run(1, dr_on, df_on, df2_on, dsl_on) &&
						    s_sl_segmented_blocks == before + 1 &&
						    dsl_on == (uint64_t)ro && dsl_off == dsl_on &&
						    dr_on[PPCR_GPR(10) / 4] == (ro ? 1u : 8u) &&
						    !memcmp(dr_on, dr_off, sizeof dr_on) &&
						    !memcmp(df_on, df_off, sizeof df_on) && !memcmp(df2_on, df2_off, sizeof df2_on);
						fprintf(stderr, "[JIT-XLFH-SELFTEST] case=segmented ro=%d %s slow=%llu count=%u\n",
						        ro, ok ? "PASS" : "FAIL",
						        (unsigned long long)dsl_on, dr_on[PPCR_GPR(10) / 4]);
						if (!ok) mh_ok = false;
					}
					// On the fifth iteration force lha r5,0(r5) through the
					// slow exit. The fixture replays the load with DR clear, so
					// it needs the old r5 (P2) as its base and must read the
					// flat sentinel 0xc0c5, not the translated value 100.
					const uint32_t loads[] = {
						wide[0], wide[1], D(14, 5, 3, 0), D(42, 5, 5, 0),
						wide[3], wide[4], (16u << 26) | (4u << 21) | (1u << 16) | 20u,
						wide[6], wide[7], wide[9], D(44, 7, 4, 0),
						wide[11], wide[12], wide[13], wide[14], wide[15],
					};
					auto load_fault = [&](int enabled, uint32_t *r, uint8_t *f, uint8_t *f2, uint64_t &slow) {
						return run_diamond_xlate(loads, sizeof loads / sizeof *loads,
						                         P + 0xff6u, P + 0xfd4u, 0, false, enabled, r, f, f2, slow, true, 0, true);
					};
					const uint64_t load_before = s_sl_segmented_blocks;
					const bool load_ok = load_fault(0, dr_off, df_off, df2_off, dsl_off) &&
					    load_fault(1, dr_on, df_on, df2_on, dsl_on) &&
					    s_sl_segmented_blocks == load_before + 1 && dsl_off == 1 && dsl_on == 1 &&
					    dr_on[PPCR_GPR(3) / 4] == P2 && dr_on[PPCR_GPR(5) / 4] == 0xffffc0c5u &&
					    dr_on[PPCR_GPR(10) / 4] == 4 &&
					    !memcmp(dr_on, dr_off, sizeof dr_on) &&
					    !memcmp(df_on, df_off, sizeof df_on) && !memcmp(df2_on, df2_off, sizeof df2_on);
					fprintf(stderr, "[JIT-XLFH-SELFTEST] case=segmented-load-fault %s r5=%08x/%08x count=%u\n",
					        load_ok ? "PASS" : "FAIL", dr_on[PPCR_GPR(5) / 4], dr_off[PPCR_GPR(5) / 4],
					        dr_on[PPCR_GPR(10) / 4]);
					if (!load_ok) mh_ok = false;
					// The load now advances r3 itself. Replay must see the
					// pre-update base (P2-2) and, for lhaux, the old index in r5.
					for (bool indexed : {false, true}) {
						const uint32_t update[] = {
							wide[1], D(14, 5, 0, 2),
							indexed ? ((31u << 26) | (5u << 21) | (3u << 16) | (5u << 11) | (375u << 1))
							        : D(43, 5, 3, 2),
							wide[3], wide[4], wide[5], wide[6], wide[7], wide[8], wide[9], wide[10],
							wide[11], wide[12], wide[13], wide[14], wide[15],
						};
						auto fault = [&](int enabled, uint32_t *r, uint8_t *f, uint8_t *f2, uint64_t &slow) {
							return run_diamond_xlate(update, sizeof update / sizeof *update,
							                         P2 - 10u, P + 0xfd4u, 0, false, enabled, r, f, f2, slow, true, 0, true);
						};
						const uint64_t before = s_sl_segmented_blocks;
						const bool ok = fault(0, dr_off, df_off, df2_off, dsl_off) &&
						    fault(1, dr_on, df_on, df2_on, dsl_on) &&
						    s_sl_segmented_blocks == before + 1 && dsl_off == 1 && dsl_on == 1 &&
						    dr_on[PPCR_GPR(3) / 4] == P2 && dr_on[PPCR_GPR(5) / 4] == 0xffffc0c5u &&
						    dr_on[PPCR_GPR(10) / 4] == 4 &&
						    !memcmp(dr_on, dr_off, sizeof dr_on) &&
						    !memcmp(df_on, df_off, sizeof df_on) && !memcmp(df2_on, df2_off, sizeof df2_on);
						// Both runs above share the same signed-load policy. Compare
						// the complete synthetic snapshot across processes as well.
						uint64_t digest = 14695981039346656037ull;
						auto mix = [&](const void *data, size_t size) {
							const uint8_t *bytes = static_cast<const uint8_t *>(data);
							for (size_t i = 0; i < size; ++i)
								digest = (digest ^ bytes[i]) * 1099511628211ull;
						};
						if (ok) {
							mix(dr_on, sizeof dr_on);
							mix(df_on, sizeof df_on);
							mix(df2_on, sizeof df2_on);
						}
						fprintf(stderr, "[JIT-XLFH-SELFTEST] case=update-fault indexed=%d %s base=%08x result=%08x count=%u digest=%016llx\n",
						        indexed, ok ? "PASS" : "FAIL", dr_on[PPCR_GPR(3) / 4],
						        dr_on[PPCR_GPR(5) / 4], dr_on[PPCR_GPR(10) / 4], (unsigned long long)digest);
						if (!ok) mh_ok = false;
					}
					// Shift the data-page crossing by one iteration to exercise
					// both paths. Compare resumed execution to the uninterrupted
					// nonpersistent loop, including both complete data pages.
					for (unsigned iter : {5u, 6u}) {
						const uint32_t start = P2 - 2 * iter;
						const unsigned n = sizeof wide / sizeof *wide;
						const uint64_t before = s_sl_segmented_blocks;
						const bool ok =
						    run_diamond_xlate(wide, n, start, P + 0xfd4u, 0, false, 0,
						                      dr_off, df_off, df2_off, dsl_off) &&
						    run_diamond_xlate(wide, n, start, P + 0xfd4u, 0, false, 1,
						                      dr_on, df_on, df2_on, dsl_on, false, iter) &&
						    s_sl_segmented_blocks == before + 1 && !dsl_on && !dsl_off &&
						    dr_on[PPCR_GPR(10) / 4] == 8 && dr_on[PPCR_PC / 4] == CODE + n * 4 &&
						    !memcmp(dr_on, dr_off, sizeof dr_on) &&
						    !memcmp(df_on, df_off, sizeof df_on) && !memcmp(df2_on, df2_off, sizeof df2_on);
						fprintf(stderr, "[JIT-XLFH-SELFTEST] case=segmented-poll iter=%u %s\n",
						        iter, ok ? "PASS" : "FAIL");
						if (!ok) mh_ok = false;
					}
				}
				s_jit_self_loop_persist = saved_sl2;
				s_jit_self_loop_diamond = saved_dia;
				s_xl_cold_flush = saved_cf2;
				if (!d1_ok || !d2_ok || !d_cnt_ok) {
					mh_ok = false;
					int d2_diff_idx = -1;
					for (int ri = 0; ri <= (int)(PPCR_MSR / 4); ++ri) {
						if (d2r_on[ri] != d2r_off[ri]) { d2_diff_idx = ri; break; }
					}
					fprintf(stderr, "[JIT-XLFH-SELFTEST] FAIL case=self-loop/diamond-and-ctr-cold "
					        "d1=%d d2=%d cnt=%d d2ctr=%u/%u d2sl=%llu/%llu d2diff=%d(%x/%x) d2f=%d\n",
					        d1_ok ? 1 : 0, d2_ok ? 1 : 0, d_cnt_ok ? 1 : 0,
					        d2r_on[PPCR_CTR / 4], d2r_off[PPCR_CTR / 4],
					        (unsigned long long)d2sl_on, (unsigned long long)d2sl_off,
					        d2_diff_idx, d2_diff_idx >= 0 ? d2r_on[d2_diff_idx] : 0u,
					        d2_diff_idx >= 0 ? d2r_off[d2_diff_idx] : 0u,
					        memcmp(df_on, df_off, 4096) == 0 ? 1 : 0);
				} else {
					fprintf(stderr, "[JIT-XLFH-SELFTEST] case=self-loop/diamond-and-ctr-cold PASS "
					        "dia=%llu ctr_cold=%llu\n",
					        (unsigned long long)(s_sl_diamond_blocks - dia_b0),
					        (unsigned long long)(s_sl_ctr_cold_flush_blocks - ctr_c0));
				}
			}

			/* (e) Non-deferred inline emit_xlate_fast_hit() slow-exit CTR flush regression test:
			 * 12 x stvx (vec_fast=0, force_far=1) + 40 x addi r6,r6,1 + addi r4,r4,0x200 + stw + bdnz.
			 * 48 cold tails + hot padding land ~28.3K before stw, forcing defer_cold=false on stw while
			 * keeping inline stw below 28672 so SelfLoopPlan completes to bdnz (ctr_cold_flush=1).
			 * On iter 0 r4=P+0xe00 succeeds and bdnz updates CTR 4->3 only in W28; on iter 1
			 * r4=P2 misses TLB to s_xlfh_fx_fault_ea and takes inline slow exit -> flushes CTR=3. */
			{
				const int saved_sl3 = s_jit_self_loop_persist;
				const int saved_cf3 = s_xl_cold_flush;
				const int saved_vf3 = s_xl_vec_fast;
				const int saved_far3 = s_xl_ool_legacy_force_far;
				const uint64_t ref_before = s_xl_hot_cold_refused;
				const uint64_t ctr_before = s_sl_ctr_cold_flush_blocks;
				uint32_t sl_inline[41];
				for (int k = 0; k < 12; ++k)
					sl_inline[k] = (31u << 26) | (0u << 21) | (0u << 16) | (3u << 11) | (231u << 1); /* stvx v0, 0, r3 */
				sl_inline[12] = D(36, 5, 3, 0);                       /* stw r5, 0(r3) */
				for (int k = 13; k < 38; ++k)
					sl_inline[k] = D(14, 6, 6, 1);                       /* addi r6, r6, 1 */
				sl_inline[38] = D(14, 4, 4, 0x200);                   /* addi r4, r4, 0x200 */
				sl_inline[39] = D(36, 5, 4, 0);                       /* stw r5, 0(r4) */
				sl_inline[40] = (16u << 26) | (16u << 21) | ((uint32_t)(-40 * 4) & 0xFFFCu); /* bdnz -160 */
				auto run_inline_ctr = [&](int sl_on, uint32_t regs_out[PPCR_MSR / 4 + 1],
				                          uint64_t &slow_delta) -> bool {
					s_jit_self_loop_persist = sl_on;
					s_xl_cold_flush = 1;
					s_xl_vec_fast = 0;
					s_xl_ool_legacy_force_far = 1;
					seed_mem();
					s_xlfh_fx_page[0] = P;  s_xlfh_fx_frame[0] = host_of + F;
					s_xlfh_fx_page[1] = P2; s_xlfh_fx_frame[1] = host_of + F2;
					s_xlfh_fx_readonly = false;
					s_xlfh_fx_fault_ea = P2;
					s_xlfh_fx_msr = &raw[PPCR_MSR / 4];
					tlb_clear();
					fill_entry(P, MSR_BASE, F, true);
					for (unsigned k = 0; k < 41u; ++k) put(CODE + k * 4u, sl_inline[k]);
					put(CODE + 41u * 4u, 0x00000000u);
					ppc_jit_aarch64_flush();
					memset(raw, 0, PPCR_MSR + 4);
					raw[PPCR_GPR(3) / 4] = P + 0x100u;
					raw[PPCR_GPR(4) / 4] = P + 0xc00u;
					raw[PPCR_GPR(5) / 4] = 0xCAFEBABEu;
					raw[PPCR_CTR / 4] = 4u;
					raw[PPCR_PC / 4] = CODE;
					raw[PPCR_MSR / 4] = MSR_BASE;
					ns_xlate_armed = 1;
					ppc_jit_block blk_cache[64] = {};
					uint64_t m0, fi0, sl0, m1, fi1, sl1;
					counts(m0, fi0, sl0);
					for (int step = 0; step < 128; ++step) {
						const uint32_t cur = raw[PPCR_PC / 4];
						if (cur < CODE || cur >= CODE + 41u * 4u)
							break;
						const uint32_t bidx = (cur - CODE) / 4u;
						if (!blk_cache[bidx].code) {
							ppc_jit_aarch64_xlate_prepare(cur, (CODE & 0xfffff000u) | 1u, host_of + (CODE & 0xfffff000u));
							bool cok = ppc_jit_aarch64_compile(cur, ram, size, &blk_cache[bidx]) && blk_cache[bidx].code;
							ppc_jit_aarch64_xlate_done(cur, (CODE & 0xfffff000u) | 1u);
							if (!cok) {
								s_xlfh_fx_fault_ea = 0;
								return false;
							}
						}
						uint64_t sm0, sfi0, ssl0, sm1, sfi1, ssl1;
						counts(sm0, sfi0, ssl0);
						ppc_jit_invoke((ppc_jit_entry_fn)(void *)blk_cache[bidx].code, regs);
						counts(sm1, sfi1, ssl1);
						if (ssl1 > ssl0)
							break;
					}
					counts(m1, fi1, sl1);
					slow_delta = sl1 - sl0;
					memcpy(regs_out, raw, PPCR_MSR + 4);
					s_xlfh_fx_fault_ea = 0;
					return true;
				};
				uint32_t ir_off[PPCR_MSR / 4 + 1], ir_on[PPCR_MSR / 4 + 1];
				uint64_t isl_off = 0, isl_on = 0;
				const bool e_run_ok = run_inline_ctr(0, ir_off, isl_off) &&
				                      run_inline_ctr(1, ir_on, isl_on);
				const bool e_ok = e_run_ok &&
				                  memcmp(ir_on, ir_off, sizeof ir_on) == 0 &&
				                  ir_on[PPCR_CTR / 4] == 3u &&
				                  isl_on == 1u &&
				                  s_xl_hot_cold_refused > ref_before &&
				                  s_sl_ctr_cold_flush_blocks > ctr_before;
				s_jit_self_loop_persist = saved_sl3;
				s_xl_cold_flush = saved_cf3;
				s_xl_vec_fast = saved_vf3;
				s_xl_ool_legacy_force_far = saved_far3;
				if (!e_ok) {
					mh_ok = false;
					fprintf(stderr, "[JIT-XLFH-SELFTEST] FAIL case=self-loop/inline-slow-ctr-flush "
					        "run=%d ctr=%u/%u sl=%llu/%llu ref=%llu ctr_blk=%llu\n",
					        e_run_ok ? 1 : 0, ir_on[PPCR_CTR / 4], ir_off[PPCR_CTR / 4],
					        (unsigned long long)isl_on, (unsigned long long)isl_off,
					        (unsigned long long)(s_xl_hot_cold_refused - ref_before),
					        (unsigned long long)(s_sl_ctr_cold_flush_blocks - ctr_before));
				} else {
					fprintf(stderr, "[JIT-XLFH-SELFTEST] case=self-loop/inline-slow-ctr-flush PASS "
					        "ctr=%u ref=%llu ctr_cold=%llu\n",
					        ir_on[PPCR_CTR / 4],
					        (unsigned long long)(s_xl_hot_cold_refused - ref_before),
					        (unsigned long long)(s_sl_ctr_cold_flush_blocks - ctr_before));
				}
			}
		}

		s_xl_seq_coalesce = saved_seq;
		s_xl_seq_coalesce_mutant = old_seq_mut;
	}
	/* #3493 Track 2: exact per-site icache invalidation & batched patch_chain_sites + =0 rollback parity */
	if (mutant < 0 && mh_mutant == 0 && seq_mutant == 0 && !wp3_fixture) {
		const int saved_exact = s_jit_exact_icache_flush;
		auto run_icache_case = [&](int exact_arm, ppc_jit_invalidation_effect &out_eff,
		                           uint32_t out_r3_chained[3], uint32_t out_pc_reverted[3]) -> bool {
			s_jit_exact_icache_flush = exact_arm;
			ns_xlate_armed = 0;
			ppc_jit_aarch64_flush();
			const uint32_t C0 = CODE + 0x000u;
			const uint32_t F0 = CODE + 0x040u;
			const uint32_t C1 = CODE + 0x100u;
			const uint32_t F1 = CODE + 0x140u;
			const uint32_t C2 = CODE + 0x200u;
			const uint32_t TGT = CODE + 0x300u;
			const uint32_t callers[3] = { C0, C1, C2 };
			/* Each caller sets r3 = 10 + k and branches unconditionally to TGT. */
			for (int k = 0; k < 3; ++k) {
				put(callers[k], D(14, 3, 0, 10 + k)); /* li r3, 10+k */
				const uint32_t rel = (TGT - (callers[k] + 4u)) & 0x03fffffcu;
				put(callers[k] + 4u, 0x48000000u | rel); /* b TGT */
			}
			/* Filler blocks between callers push patch_loc addresses > 64 bytes apart. */
			for (uint32_t fi = 0; fi < 8u; ++fi) {
				put(F0 + fi * 4u, D(14, 4, 4, 1));
				put(F1 + fi * 4u, D(14, 4, 4, 1));
			}
			put(F0 + 32u, 0x4E800020u);
			put(F1 + 32u, 0x4E800020u);
			/* Target adds 100 to r3 and returns via blr (LR = 0xdead0000). */
			put(TGT, D(14, 3, 3, 100));
			put(TGT + 4u, 0x4E800020u);
			ppc_jit_block bc[3] = {}, bf[2] = {}, bt = {};
			if (!ppc_jit_aarch64_compile(C0, ram, size, &bc[0]) || !bc[0].code) return false;
			if (!ppc_jit_aarch64_compile(F0, ram, size, &bf[0]) || !bf[0].code) return false;
			if (!ppc_jit_aarch64_compile(C1, ram, size, &bc[1]) || !bc[1].code) return false;
			if (!ppc_jit_aarch64_compile(F1, ram, size, &bf[1]) || !bf[1].code) return false;
			if (!ppc_jit_aarch64_compile(C2, ram, size, &bc[2]) || !bc[2].code) return false;
			/* Compiling TGT triggers patch_chain_sites() across all 3 scattered callers. */
			if (!ppc_jit_aarch64_compile(TGT, ram, size, &bt) || !bt.code) return false;
			for (int k = 0; k < 3; ++k) {
				memset(raw, 0, PPCR_MSR + 4);
				raw[PPCR_LR / 4] = 0x12340000u;
				raw[PPCR_PC / 4] = callers[k];
				ppc_jit_invoke((ppc_jit_entry_fn)(void *)bc[k].code, regs);
				out_r3_chained[k] = raw[PPCR_GPR(3) / 4];
			}
			out_eff = {};
			ppc_jit_aarch64_invalidate_range_profiled(TGT, TGT + 8u, &out_eff);
			for (int k = 0; k < 3; ++k) {
				memset(raw, 0, PPCR_MSR + 4);
				raw[PPCR_LR / 4] = 0x12340000u;
				raw[PPCR_PC / 4] = callers[k];
				ppc_jit_invoke((ppc_jit_entry_fn)(void *)bc[k].code, regs);
				out_pc_reverted[k] = raw[PPCR_PC / 4];
			}
			return true;
		};
		ppc_jit_invalidation_effect eff_exact = {}, eff_legacy = {};
		uint32_t r3_ex[3] = {}, r3_leg[3] = {}, pc_ex[3] = {}, pc_leg[3] = {};
		bool ic_ok = run_icache_case(1, eff_exact, r3_ex, pc_ex) &&
		             run_icache_case(0, eff_legacy, r3_leg, pc_leg);
		const uint32_t TGT = CODE + 0x300u;
		ic_ok &= (eff_exact.chains_reverted == 3 && eff_legacy.chains_reverted == 3 &&
		          eff_exact.blocks_invalidated == 1 && eff_legacy.blocks_invalidated == 1 &&
		          eff_exact.flushed_bytes == 12u && eff_legacy.flushed_bytes > eff_exact.flushed_bytes);
		for (int k = 0; k < 3; ++k)
			ic_ok &= (r3_ex[k] == (uint32_t)(110 + k) && r3_leg[k] == (uint32_t)(110 + k) &&
			          pc_ex[k] == TGT && pc_leg[k] == TGT);
		/* Multi-site xl_guard == 1 cross-page patch_chain_sites regression test:
		 * two callers on CODE branch to XTGT on CODE+0x1000 under IR=1 (xl_guard==1).
		 * Without deferring *lit = tk into patch_chain_sites()'s open W^X window,
		 * the second site's ns_xl_repatch_refused() closes W^X and SIGSEGVs on *patch_loc. */
		for (int exact_arm = 1; exact_arm >= 0 && ic_ok; --exact_arm) {
			s_jit_exact_icache_flush = exact_arm;
			ns_xlate_armed = 1;
			const int saved_cross = s_xl_cross_enabled;
			s_xl_cross_enabled = 1;
			ppc_jit_aarch64_flush();
			const uint32_t X0 = CODE + 0x000u;
			const uint32_t X1 = CODE + 0x040u;
			const uint32_t XTGT = CODE + 0x1000u;
			put(X0, D(14, 3, 0, 21));
			put(X0 + 4u, 0x48000000u | ((XTGT - (X0 + 4u)) & 0x03fffffcu));
			put(X1, D(14, 3, 0, 22));
			put(X1 + 4u, 0x48000000u | ((XTGT - (X1 + 4u)) & 0x03fffffcu));
			put(XTGT, D(14, 3, 3, 100));
			put(XTGT + 4u, 0x4E800020u);
			ppc_jit_block bx0 = {}, bx1 = {}, bxt = {};
			const uint32_t key_src = (CODE & 0xfffff000u) | 1u;
			const uint32_t key_tgt = (XTGT & 0xfffff000u) | 1u;
			ppc_jit_aarch64_xlate_prepare(X0, key_src, host_of + (CODE & 0xfffff000u));
			ic_ok &= ppc_jit_aarch64_compile(X0, ram, size, &bx0) && bx0.code != NULL;
			ppc_jit_aarch64_xlate_done(X0, key_src);
			ppc_jit_aarch64_xlate_prepare(X1, key_src, host_of + (CODE & 0xfffff000u));
			ic_ok &= ppc_jit_aarch64_compile(X1, ram, size, &bx1) && bx1.code != NULL;
			ppc_jit_aarch64_xlate_done(X1, key_src);
			/* Compiling XTGT triggers patch_chain_sites() across BOTH xl_guard==1 sites. */
			ppc_jit_aarch64_xlate_prepare(XTGT, key_tgt, host_of + (XTGT & 0xfffff000u));
			ic_ok &= ppc_jit_aarch64_compile(XTGT, ram, size, &bxt) && bxt.code != NULL;
			ppc_jit_aarch64_xlate_done(XTGT, key_tgt);
			/* Verify both sites were patched and their key literals hold key_tgt. */
			int patched_guards = 0;
			for (int si = 0; si < chain_site_pool_next; ++si) {
				const jit_chain_site *s = &chain_site_pool[si];
				if (s->active && s->target_pc == XTGT && s->xl_guard == 1 && s->patched) {
					if (s->patch_loc[JIT_XL_CROSS_LIT_WORDS] == key_tgt)
						++patched_guards;
				}
			}
			ic_ok &= (patched_guards == 2);
			s_xl_cross_enabled = saved_cross;
		}
		s_jit_exact_icache_flush = saved_exact;
		ns_xlate_armed = 1;
		if (!ic_ok) {
			mh_ok = false;
			fprintf(stderr, "[JIT-XLFH-SELFTEST] FAIL case=exact-icache-flush exact_bytes=%llu legacy_bytes=%llu rev=%llu,%llu\n",
			        (unsigned long long)eff_exact.flushed_bytes, (unsigned long long)eff_legacy.flushed_bytes,
			        (unsigned long long)eff_exact.chains_reverted, (unsigned long long)eff_legacy.chains_reverted);
		} else {
			fprintf(stderr, "[JIT-XLFH-SELFTEST] case=exact-icache-flush PASS exact_bytes=%llu legacy_bytes=%llu\n",
			        (unsigned long long)eff_exact.flushed_bytes, (unsigned long long)eff_legacy.flushed_bytes);
		}
	}
	if (mh_ok && mutant < 0) {
		/* #3493 Wave 13 Track 2: NS_JIT_COMPLETE_SPLIT_BLOCKS=1 keeps clean
		 * byte-limit and insn-limit splits complete=true so they execute natively
		 * and resume cleanly into their continuation block at cur_pc, while =0
		 * preserves legacy complete=false rollback. */
		const int saved_split = s_jit_complete_split_blocks;
		const size_t saved_byte_limit = bound_fixture_byte_limit;
		bool sp_ok = true;
		const uint32_t split_key = (CODE & 0xfffff000u) | 1u;

		/* Subcase A: jit_compile_byte_limit split under XLATE (64 addi + blr) */
		for (unsigned k = 0; k < 64u; ++k) put(CODE + k * 4u, D(14, 3, 3, 1));
		put(CODE + 64u * 4u, 0x4E800020u); /* blr */

		s_jit_complete_split_blocks = 1;
		bound_fixture_byte_limit = 256;
		ppc_jit_aarch64_flush();
		ppc_jit_block sb1 = {}, sb2 = {}, sboff = {};
		ppc_jit_aarch64_xlate_prepare(CODE, split_key, host_of + (CODE & 0xfffff000u));
		sp_ok &= ppc_jit_aarch64_compile(CODE, ram, size, &sb1) && sb1.code != NULL;
		ppc_jit_aarch64_xlate_done(CODE, split_key);
		sp_ok &= sb1.complete && sb1.chain_code != NULL && sb1.n_insns > 0 && sb1.n_insns < 64 &&
		         sb1.ppc_end_pc == CODE + 4u * (uint32_t)sb1.n_insns;
		if (sp_ok) {
			memset(raw, 0, PPCR_MSR + 4);
			raw[PPCR_GPR(3) / 4] = 100u;
			raw[PPCR_PC / 4] = CODE;
			raw[PPCR_MSR / 4] = MSR_BASE;
			ppc_jit_invoke((ppc_jit_entry_fn)(void *)sb1.code, regs);
			sp_ok &= (raw[PPCR_GPR(3) / 4] == 100u + (uint32_t)sb1.n_insns) &&
			         (raw[PPCR_PC / 4] == sb1.ppc_end_pc);
			bound_fixture_byte_limit = 0;
			ppc_jit_aarch64_xlate_prepare(sb1.ppc_end_pc, split_key, host_of + (CODE & 0xfffff000u));
			sp_ok &= ppc_jit_aarch64_compile(sb1.ppc_end_pc, ram, size, &sb2) && sb2.code != NULL;
			ppc_jit_aarch64_xlate_done(sb1.ppc_end_pc, split_key);
			sp_ok &= sb2.complete && sb2.chain_code != NULL;
			if (sp_ok) {
				ppc_jit_invoke((ppc_jit_entry_fn)(void *)sb2.code, regs);
				sp_ok &= (raw[PPCR_GPR(3) / 4] == 164u) && (raw[PPCR_PC / 4] == 0u);
			}
		}

		/* Rollback =0 on byte-limit split */
		s_jit_complete_split_blocks = 0;
		bound_fixture_byte_limit = 256;
		ppc_jit_aarch64_flush();
		ppc_jit_aarch64_xlate_prepare(CODE, split_key, host_of + (CODE & 0xfffff000u));
		sp_ok &= ppc_jit_aarch64_compile(CODE, ram, size, &sboff) && sboff.code != NULL;
		ppc_jit_aarch64_xlate_done(CODE, split_key);
		sp_ok &= !sboff.complete && sboff.chain_code == NULL && sboff.n_insns > 0 && sboff.n_insns < 64;
		bound_fixture_byte_limit = saved_byte_limit;

		/* Subcase B: compile_insn_limit (512) split under XLATE (516 addi + blr, same 4 KiB page) */
		for (unsigned k = 0; k < 516u; ++k) put(CODE + k * 4u, D(14, 3, 3, 1));
		put(CODE + 516u * 4u, 0x4E800020u); /* blr */

		s_jit_complete_split_blocks = 1;
		ppc_jit_aarch64_flush();
		ppc_jit_block ib1 = {}, ib2 = {}, iboff = {};
		ppc_jit_aarch64_xlate_prepare(CODE, split_key, host_of + (CODE & 0xfffff000u));
		sp_ok &= ppc_jit_aarch64_compile(CODE, ram, size, &ib1) && ib1.code != NULL;
		ppc_jit_aarch64_xlate_done(CODE, split_key);
		sp_ok &= ib1.complete && ib1.chain_code != NULL &&
		         ib1.n_insns == PPC_JIT_AARCH64_MAX_BLOCK_INSNS &&
		         ib1.ppc_end_pc == CODE + 4u * (uint32_t)PPC_JIT_AARCH64_MAX_BLOCK_INSNS;
		if (sp_ok) {
			memset(raw, 0, PPCR_MSR + 4);
			raw[PPCR_GPR(3) / 4] = 10u;
			raw[PPCR_PC / 4] = CODE;
			raw[PPCR_MSR / 4] = MSR_BASE;
			ppc_jit_invoke((ppc_jit_entry_fn)(void *)ib1.code, regs);
			sp_ok &= (raw[PPCR_GPR(3) / 4] == 10u + (uint32_t)PPC_JIT_AARCH64_MAX_BLOCK_INSNS) &&
			         (raw[PPCR_PC / 4] == ib1.ppc_end_pc);
			ppc_jit_aarch64_xlate_prepare(ib1.ppc_end_pc, split_key, host_of + (CODE & 0xfffff000u));
			sp_ok &= ppc_jit_aarch64_compile(ib1.ppc_end_pc, ram, size, &ib2) && ib2.code != NULL;
			ppc_jit_aarch64_xlate_done(ib1.ppc_end_pc, split_key);
			sp_ok &= ib2.complete && ib2.chain_code != NULL && ib2.n_insns == 5;
			if (sp_ok) {
				ppc_jit_invoke((ppc_jit_entry_fn)(void *)ib2.code, regs);
				sp_ok &= (raw[PPCR_GPR(3) / 4] == 526u) && (raw[PPCR_PC / 4] == 0u);
			}
		}

		/* Rollback =0 on insn-limit split */
		s_jit_complete_split_blocks = 0;
		ppc_jit_aarch64_flush();
		ppc_jit_aarch64_xlate_prepare(CODE, split_key, host_of + (CODE & 0xfffff000u));
		sp_ok &= ppc_jit_aarch64_compile(CODE, ram, size, &iboff) && iboff.code != NULL;
		ppc_jit_aarch64_xlate_done(CODE, split_key);
		sp_ok &= !iboff.complete && iboff.chain_code == NULL &&
		         iboff.n_insns == PPC_JIT_AARCH64_MAX_BLOCK_INSNS;

		s_jit_complete_split_blocks = saved_split;
		bound_fixture_byte_limit = saved_byte_limit;
		if (!sp_ok) {
			mh_ok = false;
			fprintf(stderr, "[JIT-XLFH-SELFTEST] FAIL case=complete-split-blocks sb1=%d/%d sboff=%d ib1=%d/%d iboff=%d\n",
			        sb1.complete ? 1 : 0, sb1.n_insns, sboff.complete ? 1 : 0,
			        ib1.complete ? 1 : 0, ib1.n_insns, iboff.complete ? 1 : 0);
		} else {
			fprintf(stderr, "[JIT-XLFH-SELFTEST] case=complete-split-blocks PASS byte_split_n=%d insn_split_n=%d\n",
			        sb1.n_insns, ib1.n_insns);
		}
	}
	if (mh_ok && mutant < 0 && s_xl_ool_legacy == 1) {
		/* #15: out-of-line legacy base-selection stub selftests:
		 *  (1) Direct stub checks for VM-shadow boundaries, EDP redirect active/inactive/lane
		 *      counters, NZCV restoration from X9, and preservation of W12/X0..X8/X13..X15/X19..X28.
		 *  (2) End-to-end compiled blocks exercising ADRP+ADD+BLR and imm64+BLR far-call fallbacks
		 *      plus live EDP redirect under DR=0 and aperture miss->keep_beq with hoisted W12. */
		ppc_jit_aarch64_flush();
		bool ool_direct_ok = (s_xl_legacy_stub != NULL && s_xl_legacy_stub_words > 0);
		if (ool_direct_ok) {
			/* Build a tiny caller trampoline in the code cache:
			 *   fn(uint64_t ea, uint64_t desc, uint64_t nzcv_in, uint64_t membase,
			 *      powerpc_registers *r, uint64_t *out)
			 * Loads sentinels into x5..x8, w12, x13..x15, calls s_xl_legacy_stub, and
			 * writes out[0]=x10, out[1]=nzcv_out, out[2]=w12, out[3]=x5^x6^x7^x8^x13^x14^x15. */
			jit_cache_begin_write();
			jit.emit.code_ptr = jit_cache_wp;
			uint32_t *tramp = jit.emit.code_ptr;
			a64_stp_pre(jit.emit, A64_FP, A64_LR, A64_SP, -16);
			a64_stp_pre(jit.emit, 19, 20, A64_SP, -16);
			a64_stp_pre(jit.emit, 21, 22, A64_SP, -16);
			a64_mov_reg(jit.emit, 21, 5);                            /* X21 = out */
			a64_mov_reg(jit.emit, 19, 3);                            /* X19 = membase */
			a64_mov_reg(jit.emit, 20, 4);                            /* X20 = regs */
			emit32(jit, 0x2A0003E0u | (0u << 16) | 16u);        /* MOV W16, W0 (zero-ext EA) */
			emit32(jit, 0x2A0003E0u | (1u << 16) | 17u);        /* MOV W17, W1 (desc) */
			a64_mov_reg(jit.emit, 9, 2);                             /* X9 = saved NZCV */
			/* Poison hardware NZCV with inverted flags before calling stub; stub must restore X9. */
			emit32(jit, 0xCA2203E8u);                           /* MVN X8, X2 */
			emit32(jit, 0xD51B4208u);                           /* MSR NZCV, X8 */
			emit_load_imm64(jit, 12, 0x00000000CAFEBABEull);    /* W12 = hoisted MSR sentinel */
			emit_load_imm64(jit, 6, 0x1122334455667788ull);
			emit_load_imm64(jit, 7, 0x99AABBCCDDEEFF00ull);
			emit_load_imm64(jit, 8, 0x0F1E2D3C4B5A6978ull);
			emit_load_imm64(jit, 13, 0xA1B2C3D4E5F60718ull);
			emit_load_imm64(jit, 14, 0x2468ACE013579BDFull);
			emit_load_imm64(jit, 15, 0xFEDCBA9876543210ull);
			emit_xl_legacy_stub_call(jit);
			a64_str_imm(jit.emit, 10, 21, 0);                        /* out[0] = X10 (selected base) */
			emit32(jit, 0xD53B4200u | 11u);                     /* MRS X11, NZCV */
			a64_str_imm(jit.emit, 11, 21, 8);                        /* out[1] = NZCV */
			a64_str_imm(jit.emit, 12, 21, 16);                       /* out[2] = X12 */
			emit32(jit, 0xCA0700C6u);                           /* EOR X6, X6, X7 */
			emit32(jit, 0xCA0800C6u);                           /* EOR X6, X6, X8 */
			emit32(jit, 0xCA0D00C6u);                           /* EOR X6, X6, X13 */
			emit32(jit, 0xCA0E00C6u);                           /* EOR X6, X6, X14 */
			emit32(jit, 0xCA0F00C6u);                           /* EOR X6, X6, X15 */
			a64_str_imm(jit.emit, 6, 21, 24);                        /* out[3] = XOR checksum */
			a64_ldp_post(jit.emit, 21, 22, A64_SP, 16);
			a64_ldp_post(jit.emit, 19, 20, A64_SP, 16);
			a64_ldp_post(jit.emit, A64_FP, A64_LR, A64_SP, 16);
			a64_ret(jit.emit);
			const size_t tramp_bytes = (size_t)(jit.emit.code_ptr - tramp) * 4u;
			jit_cache_wp = jit.emit.code_ptr;
			jit_cache_flush(tramp, tramp_bytes);
			jit_cache_end_write(tramp, tramp_bytes);
			using StubCallFn = void (*)(uint64_t, uint64_t, uint64_t, uint64_t,
			                            powerpc_registers *, uint64_t *);
			auto call_stub = (StubCallFn)(void *)tramp;
			const uint64_t want_xor = 0x1122334455667788ull ^ 0x99AABBCCDDEEFF00ull ^
			                          0x0F1E2D3C4B5A6978ull ^ 0xA1B2C3D4E5F60718ull ^
			                          0x2468ACE013579BDFull ^ 0xFEDCBA9876543210ull;
			const uint64_t MEMB = 0x400000000000ull;
			const uint64_t EMUB = 0x440000000000ull;
			const uint64_t EDPB = 0x5555666677770000ull;

			const uint32_t saved_shadow_flag = ns_m18_vm_shadow_active_flag;
			const NsVmShadowActiveGeometry saved_geom = ns_m18_vm_shadow_geometry;
			const uint64_t saved_emu_base = ns_m18_natmem_emu_base;
			const uint64_t saved_edp_base = ns_edp_redirect_jit_base;
			uint64_t saved_edp_cnt[4];
			for (int l = 0; l < 4; ++l)
				saved_edp_cnt[l] = ns_edp_redirect_count[NS_EDP_REDIRECT_W_J_LEGACY_NATMEM + l][0];

			/* 1a. VM shadow predicate boundaries */
			ns_m18_vm_shadow_active_flag = 1;
			ns_m18_vm_shadow_geometry = {};
			ns_m18_vm_shadow_geometry.ea = 0x00375000u;
			ns_m18_vm_shadow_geometry.union_end = 0x00385000u;
			ns_m18_natmem_emu_base = EMUB;
			ns_edp_redirect_jit_base = 0;
			struct ShadowCase { uint32_t msr, ea, width; uint64_t nzcv, want_base; };
			const ShadowCase scases[] = {
				{ 0x0000u, 0x00375000u, 4u, 0xA0000000ull, MEMB }, /* DR=0 -> fallback */
				{ 0x0010u, 0x00374ffcu, 4u, 0x50000000ull, MEMB }, /* ea+w == g.ea -> fallback */
				{ 0x0010u, 0x00374ffdu, 4u, 0xA0000000ull, EMUB }, /* ea+w == g.ea+1 -> shadow */
				{ 0x0010u, 0x00375000u, 4u, 0x30000000ull, EMUB }, /* inside -> shadow */
				{ 0x0010u, 0x00384fffu, 1u, 0xC0000000ull, EMUB }, /* ea == union_end-1 -> shadow */
				{ 0x0010u, 0x00385000u, 4u, 0x60000000ull, MEMB }, /* ea == union_end -> fallback */
				{ 0x0010u, 0xfffffffcu, 8u, 0x90000000ull, MEMB }, /* 64-bit ea+w does not wrap */
			};
			for (const auto &sc : scases) {
				raw[PPCR_MSR / 4] = sc.msr;
				uint64_t out[4] = {};
				call_stub(sc.ea, sc.width, sc.nzcv, MEMB, regs, out);
				ool_direct_ok &= (out[0] == sc.want_base && out[1] == sc.nzcv &&
				                  out[2] == 0xCAFEBABEull && out[3] == want_xor);
			}
			ns_m18_vm_shadow_active_flag = 0;
			raw[PPCR_MSR / 4] = 0x0010u;
			{
				uint64_t out[4] = {};
				call_stub(0x00375000u, 4u, 0xA0000000ull, MEMB, regs, out);
				ool_direct_ok &= (out[0] == MEMB && out[1] == 0xA0000000ull &&
				                  out[2] == 0xCAFEBABEull && out[3] == want_xor);
			}

			/* 1b. EDP redirect active/inactive/boundaries/lanes */
			bool ool_edp_ok = true;
			ns_edp_redirect_jit_base = 0;
			for (uint32_t lane = 0; lane < 4u; ++lane) {
				const uint64_t c0 = ns_edp_redirect_count[NS_EDP_REDIRECT_W_J_LEGACY_NATMEM + lane][0];
				uint64_t out[4] = {};
				const uint32_t desc = 4u | (lane << 8) | (1u << 10);
				call_stub(0x68fff000u, desc, 0x50000000ull, MEMB, regs, out);
				ool_edp_ok &= (out[0] == MEMB && out[1] == 0x50000000ull &&
				               out[2] == 0xCAFEBABEull && out[3] == want_xor &&
				               ns_edp_redirect_count[NS_EDP_REDIRECT_W_J_LEGACY_NATMEM + lane][0] == c0);
			}
			ns_edp_redirect_jit_base = EDPB;
			for (uint32_t lane = 0; lane < 4u; ++lane) {
				const uint64_t c0 = ns_edp_redirect_count[NS_EDP_REDIRECT_W_J_LEGACY_NATMEM + lane][0];
				uint64_t out[4] = {};
				const uint32_t desc = 4u | (lane << 8) | (1u << 10);
				call_stub(0x68fff000u, desc, 0xA0000000ull, MEMB, regs, out);
				ool_edp_ok &= (out[0] == EDPB && out[1] == 0xA0000000ull &&
				               out[2] == 0xCAFEBABEull && out[3] == want_xor &&
				               ns_edp_redirect_count[NS_EDP_REDIRECT_W_J_LEGACY_NATMEM + lane][0] == c0 + 1u);
				/* Last valid 4-byte word inside page: 0x68fffffc */
				call_stub(0x68fffffcu, desc, 0x30000000ull, MEMB, regs, out);
				ool_edp_ok &= (out[0] == EDPB && out[1] == 0x30000000ull &&
				               ns_edp_redirect_count[NS_EDP_REDIRECT_W_J_LEGACY_NATMEM + lane][0] == c0 + 2u);
				/* Just outside (below and above, stage6=0): must keep MEMB, no bump */
				call_stub(0x68ffeffcu, desc, 0x90000000ull, MEMB, regs, out);
				ool_edp_ok &= (out[0] == MEMB && out[1] == 0x90000000ull &&
				               ns_edp_redirect_count[NS_EDP_REDIRECT_W_J_LEGACY_NATMEM + lane][0] == c0 + 2u);
				call_stub(0x69000000u, desc, 0xC0000000ull, MEMB, regs, out);
				ool_edp_ok &= (out[0] == MEMB && out[1] == 0xC0000000ull &&
				               ns_edp_redirect_count[NS_EDP_REDIRECT_W_J_LEGACY_NATMEM + lane][0] == c0 + 2u);
				/* Straddling upper edge with stage6=0: outside -> keep MEMB, no bump */
				call_stub(0x68fffffdu, desc, 0x60000000ull, MEMB, regs, out);
				ool_edp_ok &= (out[0] == MEMB && out[1] == 0x60000000ull &&
				               ns_edp_redirect_count[NS_EDP_REDIRECT_W_J_LEGACY_NATMEM + lane][0] == c0 + 2u);
			}
			/* 1c. S1a low-memory view (bit 12 of W17: ea < s1::LOW_END -> DR=1: EMUB, DR=0: JIT_MEM_BASE) */
			bool ool_s1_ok = true;
			ns_m18_vm_shadow_active_flag = 0;
			ns_m18_natmem_emu_base = EMUB;
			ns_edp_redirect_jit_base = 0;
			const uint32_t s1_desc = 4u | (1u << 12);
			{
				uint64_t out[4] = {};
				/* ea < LOW_END, DR=1 -> EMUB (even when RMEMBASE == MEMB) */
				raw[PPCR_MSR / 4] = 0x0010u;
				call_stub(0x00001000u, s1_desc, 0xA0000000ull, MEMB, regs, out);
				ool_s1_ok &= (out[0] == EMUB && out[1] == 0xA0000000ull &&
				              out[2] == 0xCAFEBABEull && out[3] == want_xor);
				/* ea < LOW_END, DR=0 -> JIT_MEM_BASE (even when RMEMBASE == EMUB) */
				raw[PPCR_MSR / 4] = 0x0000u;
				call_stub(s1::LOW_END - 4u, s1_desc, 0x50000000ull, EMUB, regs, out);
				ool_s1_ok &= (out[0] == (uint64_t)JIT_MEM_BASE && out[1] == 0x50000000ull &&
				              out[2] == 0xCAFEBABEull && out[3] == want_xor);
				/* ea >= LOW_END, DR=1 and DR=0 -> keeps RMEMBASE */
				raw[PPCR_MSR / 4] = 0x0010u;
				call_stub(s1::LOW_END, s1_desc, 0x30000000ull, MEMB, regs, out);
				ool_s1_ok &= (out[0] == MEMB && out[1] == 0x30000000ull);
				raw[PPCR_MSR / 4] = 0x0000u;
				call_stub(s1::LOW_END, s1_desc, 0x60000000ull, EMUB, regs, out);
				ool_s1_ok &= (out[0] == EMUB && out[1] == 0x60000000ull);
				/* bit 12 clear -> S1a inactive, keeps RMEMBASE even below LOW_END */
				raw[PPCR_MSR / 4] = 0x0010u;
				call_stub(0x00001000u, 4u, 0x90000000ull, MEMB, regs, out);
				ool_s1_ok &= (out[0] == MEMB && out[1] == 0x90000000ull);
			}
			/* End-to-end compile under ns_s1_jit_mode=1 must NOT refuse OOL legacy */
			{
				const int saved_s1_mode = ns_s1_jit_mode;
				const uint64_t s1_sites0 = ns_s1_jit_sites;
				const uint64_t ool_sites0 = s_xl_ool_legacy_sites;
				const uint64_t ool_ref0 = s_xl_ool_legacy_refused;
				ns_s1_jit_mode = 1;
				put(CODE, D(32, 3, 4, 0));
				put(CODE + 4u, 0x4E800020u);
				ppc_jit_aarch64_flush();
				ppc_jit_block s1b = {};
				ppc_jit_aarch64_xlate_prepare(CODE, (CODE & 0xfffff000u) | 1u, host_of + (CODE & 0xfffff000u));
				ool_s1_ok &= ppc_jit_aarch64_compile(CODE, ram, size, &s1b) && s1b.code != NULL;
				ppc_jit_aarch64_xlate_done(CODE, (CODE & 0xfffff000u) | 1u);
				ool_s1_ok &= (s_xl_ool_legacy_sites > ool_sites0 &&
				              s_xl_ool_legacy_refused == ool_ref0 &&
				              ns_s1_jit_sites > s1_sites0);
				ns_s1_jit_mode = saved_s1_mode;
			}
			/* Restore globals */
			ns_m18_vm_shadow_active_flag = saved_shadow_flag;
			ns_m18_vm_shadow_geometry = saved_geom;
			ns_m18_natmem_emu_base = saved_emu_base;
			ns_edp_redirect_jit_base = saved_edp_base;
			for (int l = 0; l < 4; ++l)
				ns_edp_redirect_count[NS_EDP_REDIRECT_W_J_LEGACY_NATMEM + l][0] = saved_edp_cnt[l];

			if (!ool_direct_ok) {
				mh_ok = false;
				fprintf(stderr, "[JIT-XLFH-SELFTEST] FAIL case=ool-legacy/vm-shadow-and-regs\n");
			} else {
				fprintf(stderr, "[JIT-XLFH-SELFTEST] case=ool-legacy/vm-shadow-and-regs PASS\n");
			}
			if (!ool_edp_ok) {
				mh_ok = false;
				fprintf(stderr, "[JIT-XLFH-SELFTEST] FAIL case=ool-legacy/edp-redirect\n");
			} else {
				fprintf(stderr, "[JIT-XLFH-SELFTEST] case=ool-legacy/edp-redirect PASS\n");
			}
			if (!ool_s1_ok) {
				mh_ok = false;
				fprintf(stderr, "[JIT-XLFH-SELFTEST] FAIL case=ool-legacy/s1-lowmem-view\n");
			} else {
				fprintf(stderr, "[JIT-XLFH-SELFTEST] case=ool-legacy/s1-lowmem-view PASS\n");
			}
		} else {
			mh_ok = false;
			fprintf(stderr, "[JIT-XLFH-SELFTEST] FAIL case=ool-legacy/vm-shadow-and-regs no_stub\n");
		}

		/* 2. Far-call fallbacks (ADRP+ADD+BLR and imm64+BLR) + end-to-end EDP redirect in compiled block */
		bool ool_far_ok = true;
		const int saved_far = s_xl_ool_legacy_force_far;
		const uint8_t saved_edp_armed = ns_edp_redirect_armed;
		const uint64_t saved_edp_base2 = ns_edp_redirect_jit_base;
		const uint64_t saved_edp_cnt0 = ns_edp_redirect_count[NS_EDP_REDIRECT_W_J_LEGACY_NATMEM][0];
		const uint64_t blr_before = s_xl_ool_legacy_blr;
		for (int far_mode = 1; far_mode <= 2; ++far_mode) {
			s_xl_ool_legacy_force_far = far_mode;
			seed_mem();
			tlb_clear();
			ns_edp_redirect_armed = 1;
			ns_edp_redirect_jit_base = (uint64_t)(uintptr_t)(host_of + F) - NS_EDP_REDIRECT_FORGE_EDP;
			/* Two lwz ops so W12 MSR hoist is active and checked across the OOL legacy call. */
			put(CODE, D(32, 3, 4, 0));
			put(CODE + 4u, D(32, 5, 4, 4));
			put(CODE + 8u, 0x4E800020u);
			ppc_jit_aarch64_flush();
			ppc_jit_block fb = {};
			ppc_jit_aarch64_xlate_prepare(CODE, (CODE & 0xfffff000u) | 1u, host_of + (CODE & 0xfffff000u));
			ool_far_ok &= ppc_jit_aarch64_compile(CODE, ram, size, &fb) && fb.code != NULL;
			ppc_jit_aarch64_xlate_done(CODE, (CODE & 0xfffff000u) | 1u);
			if (ool_far_ok) {
				const uint32_t want0 = ((uint32_t)host_of[F + 0] << 24) | ((uint32_t)host_of[F + 1] << 16) |
				                       ((uint32_t)host_of[F + 2] << 8) | (uint32_t)host_of[F + 3];
				const uint32_t want1 = ((uint32_t)host_of[F + 4] << 24) | ((uint32_t)host_of[F + 5] << 16) |
				                       ((uint32_t)host_of[F + 6] << 8) | (uint32_t)host_of[F + 7];
				/* DR=0 (to_keep[0]) -> OOL stub -> EDP redirect reads frame F */
				memset(raw, 0, PPCR_MSR + 4);
				raw[PPCR_GPR(4) / 4] = NS_EDP_REDIRECT_FORGE_EDP;
				raw[PPCR_PC / 4] = CODE;
				raw[PPCR_MSR / 4] = MSR_BASE & ~DR;
				ppc_jit_invoke((ppc_jit_entry_fn)(void *)fb.code, regs);
				ool_far_ok &= (raw[PPCR_GPR(3) / 4] == want0 && raw[PPCR_GPR(5) / 4] == want1);
				/* DR=1 aperture miss (keep_beq) -> OOL stub -> EDP redirect reads frame F */
				s_xlfh_fx_aperture = true;
				tlb_clear();
				memset(raw, 0, PPCR_MSR + 4);
				raw[PPCR_GPR(4) / 4] = NS_EDP_REDIRECT_FORGE_EDP;
				raw[PPCR_PC / 4] = CODE;
				raw[PPCR_MSR / 4] = MSR_BASE;
				ppc_jit_invoke((ppc_jit_entry_fn)(void *)fb.code, regs);
				s_xlfh_fx_aperture = false;
				ool_far_ok &= (raw[PPCR_GPR(3) / 4] == want0 && raw[PPCR_GPR(5) / 4] == want1);
			}
		}
		ool_far_ok &= (s_xl_ool_legacy_blr >= blr_before + 4u);
		s_xl_ool_legacy_force_far = saved_far;
		ns_edp_redirect_armed = saved_edp_armed;
		ns_edp_redirect_jit_base = saved_edp_base2;
		ns_edp_redirect_count[NS_EDP_REDIRECT_W_J_LEGACY_NATMEM][0] = saved_edp_cnt0;
		if (!ool_far_ok) {
			mh_ok = false;
			fprintf(stderr, "[JIT-XLFH-SELFTEST] FAIL case=ool-legacy/far-blr-and-e2e-edp\n");
		} else {
			fprintf(stderr, "[JIT-XLFH-SELFTEST] case=ool-legacy/far-blr-and-e2e-edp PASS blr=%llu\n",
			        (unsigned long long)(s_xl_ool_legacy_blr - blr_before));
		}
	}
	if (mh_ok && mutant < 0 && s_xl_ool_legacy == 1 && s_xl_hot_cold == 1) {
		/* #15: hot/cold XLATE split selftests:
		 *  (1) Tight multi-access block (interleaved non-coalesced loads/stores) verifies hot
		 *      body spacing is compact and executes hit, miss->fill, DR=0, aperture, and straddle.
		 *  (2) Oversized block (> XL_COLD_MAX memory ops) verifies TBZ/cap refusal falls back
		 *      to inline cold cleanly without aborting and computes exact guest results. */
		bool hc_ok = true;
		seed_mem();
		tlb_clear();
		s_xlfh_fx_page[0] = P; s_xlfh_fx_page[1] = P2;
		s_xlfh_fx_frame[0] = host_of + F; s_xlfh_fx_frame[1] = host_of + F2;
		s_xlfh_fx_readonly = false;
		s_xlfh_fx_aperture = false;
		/* Four separate bases (r4, r5, r6, r7) so seq-coalesce does not merge them. */
		put(CODE + 0u,  D(32, 8,  4, 0));  /* lwz r8,  0(r4) */
		put(CODE + 4u,  D(32, 9,  5, 4));  /* lwz r9,  4(r5) */
		put(CODE + 8u,  D(34, 10, 6, 8));  /* lbz r10, 8(r6) */
		put(CODE + 12u, D(36, 8,  7, 12)); /* stw r8, 12(r7) */
		put(CODE + 16u, 0x4E800020u);      /* blr */
		ppc_jit_aarch64_flush();
		const uint64_t hc_sites0 = s_xl_hot_cold_sites;
		const uint64_t hc_hot0 = s_xl_hot_cold_hot_bytes;
		ppc_jit_block hcb = {};
		ppc_jit_aarch64_xlate_prepare(CODE, (CODE & 0xfffff000u) | 1u, host_of + (CODE & 0xfffff000u));
		hc_ok &= ppc_jit_aarch64_compile(CODE, ram, size, &hcb) && hcb.code != NULL;
		ppc_jit_aarch64_xlate_done(CODE, (CODE & 0xfffff000u) | 1u);
		const uint64_t hc_dsites = s_xl_hot_cold_sites - hc_sites0;
		const uint64_t hc_dhot = s_xl_hot_cold_hot_bytes - hc_hot0;
		/* 4 sites, hoisted W12 -> 3 * 44B + 1 * 40B = 172 B hot (<= 48 B/site). */
		hc_ok &= (hc_dsites == 4u && hc_dhot <= 4u * 48u);
		if (hc_ok) {
			/* Cold miss -> fill -> execute all 4 ops */
			memset(raw, 0, PPCR_MSR + 4);
			raw[PPCR_GPR(4) / 4] = P; raw[PPCR_GPR(5) / 4] = P;
			raw[PPCR_GPR(6) / 4] = P; raw[PPCR_GPR(7) / 4] = P;
			raw[PPCR_PC / 4] = CODE;
			raw[PPCR_MSR / 4] = MSR_BASE;
			ppc_jit_invoke((ppc_jit_entry_fn)(void *)hcb.code, regs);
			const uint32_t want0 = ((uint32_t)host_of[F + 0] << 24) | ((uint32_t)host_of[F + 1] << 16) |
			                       ((uint32_t)host_of[F + 2] << 8) | (uint32_t)host_of[F + 3];
			const uint32_t want1 = ((uint32_t)host_of[F + 4] << 24) | ((uint32_t)host_of[F + 5] << 16) |
			                       ((uint32_t)host_of[F + 6] << 8) | (uint32_t)host_of[F + 7];
			const uint32_t stored = ((uint32_t)host_of[F + 12] << 24) | ((uint32_t)host_of[F + 13] << 16) |
			                        ((uint32_t)host_of[F + 14] << 8) | (uint32_t)host_of[F + 15];
			hc_ok &= (raw[PPCR_GPR(8) / 4] == want0 && raw[PPCR_GPR(9) / 4] == want1 &&
			          raw[PPCR_GPR(10) / 4] == host_of[F + 8] && stored == want0);
			/* Second run: pure fast hits (zero misses) */
			uint64_t m0, f0, s0, m1, f1, s1;
			counts(m0, f0, s0);
			raw[PPCR_GPR(8) / 4] = 0; raw[PPCR_GPR(9) / 4] = 0; raw[PPCR_GPR(10) / 4] = 0;
			raw[PPCR_PC / 4] = CODE;
			ppc_jit_invoke((ppc_jit_entry_fn)(void *)hcb.code, regs);
			counts(m1, f1, s1);
			hc_ok &= (m1 == m0 && raw[PPCR_GPR(8) / 4] == want0 &&
			          raw[PPCR_GPR(9) / 4] == want1 && raw[PPCR_GPR(10) / 4] == host_of[F + 8]);
			/* DR=0 run -> flat page P */
			raw[PPCR_PC / 4] = CODE;
			raw[PPCR_MSR / 4] = MSR_BASE & ~DR;
			ppc_jit_invoke((ppc_jit_entry_fn)(void *)hcb.code, regs);
			const uint32_t flat0 = ((uint32_t)host_of[P + 0] << 24) | ((uint32_t)host_of[P + 1] << 16) |
			                       ((uint32_t)host_of[P + 2] << 8) | (uint32_t)host_of[P + 3];
			hc_ok &= (raw[PPCR_GPR(8) / 4] == flat0 && raw[PPCR_GPR(10) / 4] == host_of[P + 8]);
		}
		if (!hc_ok) {
			mh_ok = false;
			fprintf(stderr, "[JIT-XLFH-SELFTEST] FAIL case=hot-cold/tight-multi-access dsites=%llu dhot=%llu\n",
			        (unsigned long long)hc_dsites, (unsigned long long)hc_dhot);
		} else {
			fprintf(stderr, "[JIT-XLFH-SELFTEST] case=hot-cold/tight-multi-access PASS dsites=%llu dhot=%llu\n",
			        (unsigned long long)hc_dsites, (unsigned long long)hc_dhot);
		}

		/* 2. Oversized block (> XL_COLD_MAX=64 sites): exercises refusal fallback safely */
		bool cap_ok = true;
		seed_mem();
		tlb_clear();
		const int saved_seq = s_xl_seq_coalesce;
		s_xl_seq_coalesce = 0;
		const unsigned n_ops = 72u;
		for (unsigned k = 0; k < n_ops; ++k)
			put(CODE + k * 4u, D(34, 8, 4, (int32_t)(k & 0xffu))); /* lbz r8, (k&0xff)(r4) */
		put(CODE + n_ops * 4u, 0x4E800020u); /* blr */
		ppc_jit_aarch64_flush();
		const uint64_t ref0 = s_xl_hot_cold_refused;
		memset(raw, 0, PPCR_MSR + 4);
		raw[PPCR_GPR(4) / 4] = P;
		raw[PPCR_PC / 4] = CODE;
		raw[PPCR_MSR / 4] = MSR_BASE;
		/* Execute to blr (may split cleanly into >1 block under heavy observers such as
		 * wp3-arena-census via xl_cold_tbz_near_limit, exercising both XL_COLD_MAX and
		 * TBZ imm14 split guards). */
		for (int step = 0; step < 8 && raw[PPCR_PC / 4] != 0u; ++step) {
			const uint32_t spc = raw[PPCR_PC / 4];
			ppc_jit_block capb = {};
			ppc_jit_aarch64_xlate_prepare(spc, (spc & 0xfffff000u) | 1u, host_of + (spc & 0xfffff000u));
			cap_ok &= ppc_jit_aarch64_compile(spc, ram, size, &capb) && capb.code != NULL;
			ppc_jit_aarch64_xlate_done(spc, (spc & 0xfffff000u) | 1u);
			if (!cap_ok) break;
			ppc_jit_invoke((ppc_jit_entry_fn)(void *)capb.code, regs);
		}
		cap_ok &= (s_xl_hot_cold_refused > ref0 && raw[PPCR_PC / 4] == 0u &&
		           raw[PPCR_GPR(8) / 4] == host_of[F + ((n_ops - 1u) & 0xffu)]);
		s_xl_seq_coalesce = saved_seq;
		if (!cap_ok) {
			mh_ok = false;
			fprintf(stderr, "[JIT-XLFH-SELFTEST] FAIL case=hot-cold/tbz-range-cap refused=%llu\n",
			        (unsigned long long)(s_xl_hot_cold_refused - ref0));
		} else {
			fprintf(stderr, "[JIT-XLFH-SELFTEST] case=hot-cold/tbz-range-cap PASS refused=%llu\n",
			        (unsigned long long)(s_xl_hot_cold_refused - ref0));
		}

		/* 3. Live Mac OS 9.2.2 S1a low-memory view (ns_s1_jit_mode=1): must NOT refuse
		 * hot/cold deferral and must route DR=1 aperture < LOW_END to ns_m18_natmem_emu_base
		 * while keeping >= LOW_END on RMEMBASE/JIT_MEM_BASE through the deferred cold tail. */
		bool hc_s1_ok = true;
		seed_mem();
		tlb_clear();
		const uint32_t low_ea = 0x00004000u; /* < s1::LOW_END (0x00c00000) */
		const uint32_t saved_s1_mode2 = ns_s1_jit_mode;
		const uint64_t saved_emu_base2 = ns_m18_natmem_emu_base;
		const uint64_t hc_s1_sites0 = s_xl_hot_cold_sites;
		const uint64_t ool_s1_ref0 = s_xl_ool_legacy_refused;
		const uint64_t s1_cnt0 = ns_s1_jit_sites;
		ns_s1_jit_mode = 1;
		ns_m18_natmem_emu_base = (uint64_t)(uintptr_t)(host_of + F2) - (uint64_t)low_ea;
		put(CODE + 0u, D(32, 8, 4, 0)); /* lwz r8, 0(r4) */
		put(CODE + 4u, 0x4E800020u);    /* blr */
		ppc_jit_aarch64_flush();
		ppc_jit_block hcs1b = {};
		ppc_jit_aarch64_xlate_prepare(CODE, (CODE & 0xfffff000u) | 1u, host_of + (CODE & 0xfffff000u));
		hc_s1_ok &= ppc_jit_aarch64_compile(CODE, ram, size, &hcs1b) && hcs1b.code != NULL;
		ppc_jit_aarch64_xlate_done(CODE, (CODE & 0xfffff000u) | 1u);
		hc_s1_ok &= (s_xl_hot_cold_sites == hc_s1_sites0 + 1u &&
		             s_xl_ool_legacy_refused == ool_s1_ref0 &&
		             ns_s1_jit_sites == s1_cnt0 + 1u);
		if (hc_s1_ok) {
			const uint32_t want_f2 = ((uint32_t)host_of[F2 + 0] << 24) | ((uint32_t)host_of[F2 + 1] << 16) |
			                         ((uint32_t)host_of[F2 + 2] << 8) | (uint32_t)host_of[F2 + 3];
			const uint32_t want_p  = ((uint32_t)host_of[P + 0] << 24) | ((uint32_t)host_of[P + 1] << 16) |
			                         ((uint32_t)host_of[P + 2] << 8) | (uint32_t)host_of[P + 3];
			/* DR=1 aperture miss on low_ea < LOW_END -> deferred legacy_body -> S1a DR=1 -> F2 */
			s_xlfh_fx_aperture = true;
			tlb_clear();
			memset(raw, 0, PPCR_MSR + 4);
			raw[PPCR_GPR(4) / 4] = low_ea;
			raw[PPCR_PC / 4] = CODE;
			raw[PPCR_MSR / 4] = MSR_BASE;
			ppc_jit_invoke((ppc_jit_entry_fn)(void *)hcs1b.code, regs);
			hc_s1_ok &= (raw[PPCR_GPR(8) / 4] == want_f2);
			/* DR=1 aperture miss on P >= LOW_END -> deferred legacy_body -> RMEMBASE -> P */
			tlb_clear();
			memset(raw, 0, PPCR_MSR + 4);
			raw[PPCR_GPR(4) / 4] = P;
			raw[PPCR_PC / 4] = CODE;
			raw[PPCR_MSR / 4] = MSR_BASE;
			ppc_jit_invoke((ppc_jit_entry_fn)(void *)hcs1b.code, regs);
			s_xlfh_fx_aperture = false;
			hc_s1_ok &= (raw[PPCR_GPR(8) / 4] == want_p);
			/* DR=0 on P -> deferred dr0c/keep -> RMEMBASE -> P */
			memset(raw, 0, PPCR_MSR + 4);
			raw[PPCR_GPR(4) / 4] = P;
			raw[PPCR_PC / 4] = CODE;
			raw[PPCR_MSR / 4] = MSR_BASE & ~DR;
			ppc_jit_invoke((ppc_jit_entry_fn)(void *)hcs1b.code, regs);
			hc_s1_ok &= (raw[PPCR_GPR(8) / 4] == want_p);
		}
		ns_s1_jit_mode = saved_s1_mode2;
		ns_m18_natmem_emu_base = saved_emu_base2;
		if (!hc_s1_ok) {
			mh_ok = false;
			fprintf(stderr, "[JIT-XLFH-SELFTEST] FAIL case=hot-cold/s1-lowmem-view\n");
		} else {
			fprintf(stderr, "[JIT-XLFH-SELFTEST] case=hot-cold/s1-lowmem-view PASS\n");
		}
	}
	/* #15: XLATE fast-hit tightening (packed W12 DR/PR, hoisted X13/X14 TLB bases, cold EA-wrap)
	 * + 2 required-RED mutants (ea_wrap_cold_drop, tlb_hoist_clobber). */
	if (mutant < 0 && mh_mutant == 0 && seq_mutant == SEQ_COAL_MUT_NONE && !wp3_fixture &&
	    ns_xl_fast_tight_enabled() && ns_xl_hot_cold_enabled() && ns_xl_ool_legacy_enabled()) {
		const int old_ft_mut = s_xl_fast_tight_mutant;
		ns_xlate_armed = 1;
		s_xl_fast_hit = 1;
		s_xlfh_test_drop = -1;
		/* Case 1: fast-tight/ea-wrap-cold: 2-load block with EA=0xfffffffe (width 4) crossing
		 * 2^32 between 0xfffff000->F and 0x00000000->F2. Cold wrap handler resolves byte-by-byte
		 * with miss=0, slow=0; ea_wrap_cold_drop skips the cold wrap guard and falls into miss/slow. */
		{
			s_xl_fast_tight_mutant = (ft_mutant == 1) ? 1 : 0;
			bool ew_ok = true;
			seed_mem();
			tlb_clear();
			s_xlfh_fx_page[0] = 0xfffff000u; s_xlfh_fx_frame[0] = host_of + F;
			s_xlfh_fx_page[1] = 0x00000000u; s_xlfh_fx_frame[1] = host_of + F2;
			s_xlfh_fx_readonly = false;
			const uint32_t want_wrap =
				((uint32_t)host_of[F + 0xffeu] << 24) | ((uint32_t)host_of[F + 0xfffu] << 16) |
				((uint32_t)host_of[F2 + 0x000u] << 8) | (uint32_t)host_of[F2 + 0x001u];
			const int saved_seq = s_xl_seq_coalesce;
			s_xl_seq_coalesce = 0;
			put(CODE + 0u, D(32, 3, 4, 0));    /* lwz r3, 0(r4) */
			put(CODE + 4u, D(32, 6, 5, 0));    /* lwz r6, 0(r5) */
			put(CODE + 8u, 0x48000000u | 0x100u);
			ppc_jit_aarch64_flush();
			ppc_jit_block ewb = {};
			const uint64_t wa0 = s_xl_fast_tight_wrap_absorbed;
			ppc_jit_aarch64_xlate_prepare(CODE, (CODE & 0xfffff000u) | 1u, host_of + (CODE & 0xfffff000u));
			ew_ok &= ppc_jit_aarch64_compile(CODE, ram, size, &ewb) && ewb.code != NULL;
			ppc_jit_aarch64_xlate_done(CODE, (CODE & 0xfffff000u) | 1u);
			s_xl_seq_coalesce = saved_seq;
			ew_ok &= (s_xl_fast_tight_wrap_absorbed >= wa0 + 2u);
			memset(raw, 0, PPCR_MSR + 4);
			raw[PPCR_GPR(4) / 4] = 0xfffffffeu;
			raw[PPCR_GPR(5) / 4] = 0x00000000u;
			raw[PPCR_PC / 4] = CODE;
			raw[PPCR_MSR / 4] = MSR_BASE;
			fill_entry(0x00000000u, MSR_BASE, F2, false);
			uint64_t m0, fi0, sl0, m1, fi1, sl1;
			counts(m0, fi0, sl0);
			fprintf(stderr, "[JIT-XLFH-SELFTEST] RUNNING case=fast-tight/ea-wrap-cold\n");
			fflush(stderr);
			if (ew_ok) ppc_jit_invoke((ppc_jit_entry_fn)(void *)ewb.code, regs);
			fprintf(stderr, "[JIT-XLFH-SELFTEST] DONE case=fast-tight/ea-wrap-cold\n");
			counts(m1, fi1, sl1);
			ew_ok &= (m1 == m0 && sl1 == sl0 && raw[PPCR_GPR(3) / 4] == want_wrap);
			if (!ew_ok) {
				mh_ok = false;
				fprintf(stderr, "[JIT-XLFH-SELFTEST] FAIL case=fast-tight/ea-wrap-cold got=%08x want=%08x miss=%llu slow=%llu\n",
				        raw[PPCR_GPR(3) / 4], want_wrap, (unsigned long long)(m1 - m0), (unsigned long long)(sl1 - sl0));
			} else {
				fprintf(stderr, "[JIT-XLFH-SELFTEST] case=fast-tight/ea-wrap-cold PASS\n");
			}
		}
		/* Case 2: fast-tight/tlb-hoist-poison: 2-load + 2-store block invoked with X13/X14
		 * poisoned to a valid zeroed 32 KiB dummy buffer; hoisted ADRP X13 + ADD X14 must
		 * overwrite both registers so all 4 ops hit with miss=0. tlb_hoist_clobber drops the
		 * hoist emission, leaving X13/X14 on the dummy buffer (miss > 0 -> FAIL). */
		{
			s_xl_fast_tight_mutant = (ft_mutant == 2) ? 2 : 0;
			alignas(4096) static ns_xlate_jit_tlb_tables_t dummy_tlb;
			memset(&dummy_tlb, 0, sizeof(dummy_tlb));
			bool th_ok = true;
			seed_mem();
			tlb_clear();
			s_xlfh_fx_page[0] = P; s_xlfh_fx_frame[0] = host_of + F;
			s_xlfh_fx_page[1] = P2; s_xlfh_fx_frame[1] = host_of + F2;
			s_xlfh_fx_readonly = false;
			fill_entry(P, MSR_BASE, F, true);
			fill_entry(P2, MSR_BASE, F2, true);
			const int saved_seq = s_xl_seq_coalesce;
			s_xl_seq_coalesce = 0;
			put(CODE + 0u,  D(32, 3, 4, 0));   /* lwz r3, 0(r4) */
			put(CODE + 4u,  D(32, 6, 5, 0));   /* lwz r6, 0(r5) */
			put(CODE + 8u,  D(36, 3, 4, 16));  /* stw r3, 16(r4) */
			put(CODE + 12u, D(36, 6, 5, 16));  /* stw r6, 16(r5) */
			put(CODE + 16u, 0x48000000u | 0x100u);
			ppc_jit_aarch64_flush();
			ppc_jit_block thb = {};
			const uint64_t th0 = s_xl_fast_tight_tlb_hoisted;
			ppc_jit_aarch64_xlate_prepare(CODE, (CODE & 0xfffff000u) | 1u, host_of + (CODE & 0xfffff000u));
			th_ok &= ppc_jit_aarch64_compile(CODE, ram, size, &thb) && thb.code != NULL;
			ppc_jit_aarch64_xlate_done(CODE, (CODE & 0xfffff000u) | 1u);
			s_xl_seq_coalesce = saved_seq;
			th_ok &= (s_xl_fast_tight_tlb_hoisted >= th0 + 4u);
			memset(raw, 0, PPCR_MSR + 4);
			raw[PPCR_GPR(4) / 4] = P + 0x100u;
			raw[PPCR_GPR(5) / 4] = P2 + 0x100u;
			raw[PPCR_PC / 4] = CODE;
			raw[PPCR_MSR / 4] = MSR_BASE;
			const uint32_t want_a = ((uint32_t)host_of[F + 0x100u] << 24) | ((uint32_t)host_of[F + 0x101u] << 16) |
			                        ((uint32_t)host_of[F + 0x102u] << 8) | host_of[F + 0x103u];
			const uint32_t want_b = ((uint32_t)host_of[F2 + 0x100u] << 24) | ((uint32_t)host_of[F2 + 0x101u] << 16) |
			                        ((uint32_t)host_of[F2 + 0x102u] << 8) | host_of[F2 + 0x103u];
			uint64_t m0, fi0, sl0, m1, fi1, sl1;
			counts(m0, fi0, sl0);
			if (th_ok) {
				register void *x0_r __asm__("x0") = regs;
				register void *x13_p __asm__("x13") = (void *)&dummy_tlb.ld[0];
				register void *x14_p __asm__("x14") = (void *)&dummy_tlb.st[0];
				register void *x16_f __asm__("x16") = (void *)thb.code;
				__asm__ volatile("blr x16"
				                 : "+r"(x0_r), "+r"(x13_p), "+r"(x14_p)
				                 : "r"(x16_f)
				                 : "x1","x2","x3","x4","x5","x6","x7","x8","x9","x10","x11",
				                   "x12","x15","x17",
#if !defined(__APPLE__)
				                   "x18",
#endif
				                   "x30","memory","cc");
			}
			counts(m1, fi1, sl1);
			const uint32_t got_sa = ((uint32_t)host_of[F + 0x110u] << 24) | ((uint32_t)host_of[F + 0x111u] << 16) |
			                        ((uint32_t)host_of[F + 0x112u] << 8) | host_of[F + 0x113u];
			const uint32_t got_sb = ((uint32_t)host_of[F2 + 0x110u] << 24) | ((uint32_t)host_of[F2 + 0x111u] << 16) |
			                        ((uint32_t)host_of[F2 + 0x112u] << 8) | host_of[F2 + 0x113u];
			th_ok &= (m1 == m0 && raw[PPCR_GPR(3) / 4] == want_a && raw[PPCR_GPR(6) / 4] == want_b &&
			          got_sa == want_a && got_sb == want_b);
			if (!th_ok) {
				mh_ok = false;
				fprintf(stderr, "[JIT-XLFH-SELFTEST] FAIL case=fast-tight/tlb-hoist-poison miss=%llu got=%08x,%08x\n",
				        (unsigned long long)(m1 - m0), raw[PPCR_GPR(3) / 4], raw[PPCR_GPR(6) / 4]);
			} else {
				fprintf(stderr, "[JIT-XLFH-SELFTEST] case=fast-tight/tlb-hoist-poison PASS\n");
			}
		}
		/* Case 3: fast-tight/tlb-asym-2048-512 (#36 Item 10.2b):
		 * - P and P + 4 MiB coexist in the 2048-entry LD table (miss=0);
		 * - P and P + 2 MiB coexist in the 2048-entry LD table (miss=0), while filling
		 *   P + 2 MiB in the 512-entry ST table evicts P's ST slot (ST miss=1, LD miss=0). */
		if (ft_mutant == 0) {
			s_xl_fast_tight_mutant = 0;
			bool asym_ok = true;
			const uint32_t P_4M = P + 0x00400000u;
			const uint32_t P_2M = P + 0x00200000u;
			seed_mem();
			tlb_clear();
			s_xlfh_fx_page[0] = P; s_xlfh_fx_frame[0] = host_of + F;
			s_xlfh_fx_page[1] = P_4M; s_xlfh_fx_frame[1] = host_of + F2;
			s_xlfh_fx_readonly = false;
			fill_entry(P, MSR_BASE, F, false);
			fill_entry(P_4M, MSR_BASE, F2, false);
			const int saved_seq = s_xl_seq_coalesce;
			s_xl_seq_coalesce = 0;
			put(CODE + 0u,  D(32, 3, 4, 0));   /* lwz r3, 0(r4) */
			put(CODE + 4u,  D(32, 6, 5, 0));   /* lwz r6, 0(r5) */
			put(CODE + 8u,  0x48000000u | 0x100u);
			ppc_jit_aarch64_flush();
			ppc_jit_block ab = {};
			ppc_jit_aarch64_xlate_prepare(CODE, (CODE & 0xfffff000u) | 1u, host_of + (CODE & 0xfffff000u));
			asym_ok &= ppc_jit_aarch64_compile(CODE, ram, size, &ab) && ab.code != NULL;
			ppc_jit_aarch64_xlate_done(CODE, (CODE & 0xfffff000u) | 1u);
			memset(raw, 0, PPCR_MSR + 4);
			raw[PPCR_GPR(4) / 4] = P + 0x100u;
			raw[PPCR_GPR(5) / 4] = P_4M + 0x100u;
			raw[PPCR_PC / 4] = CODE;
			raw[PPCR_MSR / 4] = MSR_BASE;
			const uint32_t want_a = ((uint32_t)host_of[F + 0x100u] << 24) | ((uint32_t)host_of[F + 0x101u] << 16) |
			                        ((uint32_t)host_of[F + 0x102u] << 8) | host_of[F + 0x103u];
			const uint32_t want_b = ((uint32_t)host_of[F2 + 0x100u] << 24) | ((uint32_t)host_of[F2 + 0x101u] << 16) |
			                        ((uint32_t)host_of[F2 + 0x102u] << 8) | host_of[F2 + 0x103u];
			uint64_t m0, fi0, sl0, m1, fi1, sl1;
			counts(m0, fi0, sl0);
			if (asym_ok) ppc_jit_invoke((ppc_jit_entry_fn)(void *)ab.code, regs);
			counts(m1, fi1, sl1);
			asym_ok &= (m1 == m0 && raw[PPCR_GPR(3) / 4] == want_a && raw[PPCR_GPR(6) / 4] == want_b);

			/* Now check ST 512-entry (2 MiB) alias vs LD 2048-entry (8 MiB) coexistence. */
			tlb_clear();
			s_xlfh_fx_page[0] = P; s_xlfh_fx_frame[0] = host_of + F;
			s_xlfh_fx_page[1] = P_2M; s_xlfh_fx_frame[1] = host_of + F2;
			fill_entry(P, MSR_BASE, F, true);
			fill_entry(P_2M, MSR_BASE, F2, true); /* evicts P in ST[slot], coexists in LD */
			put(CODE + 0u,  D(32, 3, 4, 0));   /* lwz r3, 0(r4) -> P LD hit */
			put(CODE + 4u,  D(32, 6, 5, 0));   /* lwz r6, 0(r5) -> P_2M LD hit */
			put(CODE + 8u,  D(36, 3, 4, 16));  /* stw r3, 16(r4) -> P ST miss+refill */
			put(CODE + 12u, 0x48000000u | 0x100u);
			ppc_jit_aarch64_flush();
			ppc_jit_block ab2 = {};
			ppc_jit_aarch64_xlate_prepare(CODE, (CODE & 0xfffff000u) | 1u, host_of + (CODE & 0xfffff000u));
			asym_ok &= ppc_jit_aarch64_compile(CODE, ram, size, &ab2) && ab2.code != NULL;
			ppc_jit_aarch64_xlate_done(CODE, (CODE & 0xfffff000u) | 1u);
			s_xl_seq_coalesce = saved_seq;
			memset(raw, 0, PPCR_MSR + 4);
			raw[PPCR_GPR(4) / 4] = P + 0x100u;
			raw[PPCR_GPR(5) / 4] = P_2M + 0x100u;
			raw[PPCR_PC / 4] = CODE;
			raw[PPCR_MSR / 4] = MSR_BASE;
			counts(m0, fi0, sl0);
			if (asym_ok) ppc_jit_invoke((ppc_jit_entry_fn)(void *)ab2.code, regs);
			counts(m1, fi1, sl1);
			const uint32_t got_st = ((uint32_t)host_of[F + 0x110u] << 24) | ((uint32_t)host_of[F + 0x111u] << 16) |
			                        ((uint32_t)host_of[F + 0x112u] << 8) | host_of[F + 0x113u];
			asym_ok &= ((m1 - m0) == 1u && (fi1 - fi0) == 1u &&
			            raw[PPCR_GPR(3) / 4] == want_a && raw[PPCR_GPR(6) / 4] == want_b &&
			            got_st == want_a);
			if (!asym_ok) {
				mh_ok = false;
				fprintf(stderr, "[JIT-XLFH-SELFTEST] FAIL case=fast-tight/tlb-asym-2048-512 miss=%llu fill=%llu\n",
				        (unsigned long long)(m1 - m0), (unsigned long long)(fi1 - fi0));
			} else {
				fprintf(stderr, "[JIT-XLFH-SELFTEST] case=fast-tight/tlb-asym-2048-512 PASS\n");
			}
		}
		/* Case 4: leaf-fastfill/tier1-no-simd-clobber (#36 Item 10.2b):
		 * Drive the real Tier-1 -mgeneral-regs-only leaf path AND Tier-2 fallback directly
		 * through ns_xlate_jit_miss_stub with live 128-bit canary values in all Q0..Q31,
		 * non-zero FPCR/FPSR, and NZCV, proving bit-exact preservation on both tiers. */
		if (ft_mutant == 0) {
			bool lf_ok = true;
			const uint32_t saved_lf_armed = ns_xlate_leaf_fastfill_armed;
			const uint32_t saved_ls_armed = ns_xlate_leaf_straddle_armed;
			auto *const saved_td = ns_xlate_jit_test_data;
			const uint64_t saved_clear_lo = mmio_fast_clear_lo;
			void (*const saved_mmio_hook)(void) = mmio_registry_change_hook;
			const uint32_t saved_s1 = ns_s1_low_armed;
			const bool was_ready = guest_xlate_adapter_ready();
			alignas(16) static uint8_t dummy_rom[0x1000];
			if (!was_ready) {
				using namespace newsheep::nkdr::internal;
				GuestDataMmuPhysicalGeometry geo;
				geo.ram[geo.ram_count++] = GuestDataMmuPhysicalExtent(base, (uint32_t)size, (uintptr_t)ram);
				geo.rom = GuestDataMmuPhysicalExtent(0x50000000u, (uint32_t)sizeof(dummy_rom), (uintptr_t)dummy_rom);
				lf_ok &= (guest_data_mmu_live_register_geometry(geo) || ns_xlate_leaf_geo_state.valid != 0) &&
				         guest_xlate_arm();
			}
			/* Seed C-TLB READ/WRITE entries for P (above S1 LOW_END) -> F, clear JIT TLB. */
			const uint32_t LF_EA = base + 0x00c20000u; /* > 0x00c00000, in 16 MiB fixture RAM */
			const uint32_t LF_PA = base + 0x00c30000u;
			const uint32_t LF_EA1 = LF_EA + 0x1000u;
			const uint32_t LF_PA1 = LF_PA + 0x1000u;
			if (LF_PA - base + 0x3000u > size) {
				/* Fallback to low page identity mapping if fixture RAM < 13 MiB. */
				lf_ok = false;
			}
			guest_tlb_t *const ctlb = ns_xlate_leaf_tlb_ptr;
			const uint32_t cslot = (LF_EA >> 12) & (GUEST_TLB_ENTRIES - 1u);
			const uint32_t cslot1 = (LF_EA1 >> 12) & (GUEST_TLB_ENTRIES - 1u);
			guest_tlb_entry_t saved_ctlb_rd[GUEST_TLB_DATA_WAYS];
			guest_tlb_entry_t saved_ctlb_wr[GUEST_TLB_DATA_WAYS];
			guest_tlb_entry_t saved_ctlb1_rd[GUEST_TLB_DATA_WAYS];
			guest_tlb_entry_t saved_ctlb1_wr[GUEST_TLB_DATA_WAYS];
			memcpy(saved_ctlb_rd, ctlb->table[GUEST_TLB_READ][cslot], sizeof(saved_ctlb_rd));
			memcpy(saved_ctlb_wr, ctlb->table[GUEST_TLB_WRITE][cslot], sizeof(saved_ctlb_wr));
			memcpy(saved_ctlb1_rd, ctlb->table[GUEST_TLB_READ][cslot1], sizeof(saved_ctlb1_rd));
			memcpy(saved_ctlb1_wr, ctlb->table[GUEST_TLB_WRITE][cslot1], sizeof(saved_ctlb1_wr));
			const uint8_t saved_1way = ctlb->data_1way_mode;
			const ns_xlate_leaf_geo_t saved_leaf_geo = ns_xlate_leaf_geo_state;
			uint64_t saved_eager_bmp[4];
			memcpy(saved_eager_bmp, ctlb->eager_chunk_bitmap, sizeof(saved_eager_bmp));
			if (lf_ok) {
				memset(ctlb->table[GUEST_TLB_READ][cslot], 0, sizeof(saved_ctlb_rd));
				memset(ctlb->table[GUEST_TLB_WRITE][cslot], 0, sizeof(saved_ctlb_wr));
				memset(ctlb->table[GUEST_TLB_READ][cslot1], 0, sizeof(saved_ctlb1_rd));
				memset(ctlb->table[GUEST_TLB_WRITE][cslot1], 0, sizeof(saved_ctlb1_wr));
				ctlb->data_1way_mode = 0u;
				ctlb->table[GUEST_TLB_READ][cslot][0].tag = (LF_EA & 0xfffff000u) | 1u;
				ctlb->table[GUEST_TLB_READ][cslot][0].pa_page = LF_PA & 0xfffff000u;
				ctlb->table[GUEST_TLB_READ][cslot][0].route = GUEST_TLB_ROUTE_PTE;
				ctlb->table[GUEST_TLB_WRITE][cslot][0].tag = (LF_EA & 0xfffff000u) | 1u;
				ctlb->table[GUEST_TLB_WRITE][cslot][0].pa_page = LF_PA & 0xfffff000u;
				ctlb->table[GUEST_TLB_WRITE][cslot][0].route = GUEST_TLB_ROUTE_PTE;
				ns_xlate_jit_test_data = NULL;
				mmio_fast_clear_lo = 0x80000000ull;
				mmio_registry_change_hook = ns_xlate_leaf_expected_mmio_hook;
				ns_xlate_armed = 1;
				raw[PPCR_MSR / 4] = MSR_BASE;
				auto invoke_miss_stub_canary = [&](uint32_t ea_arg, uint32_t flags_arg, uint64_t &out_base) -> bool {
					alignas(16) uint8_t q_in[32 * 16], q_out[32 * 16];
					for (size_t i = 0; i < sizeof(q_in); ++i)
						q_in[i] = (uint8_t)(0x37u ^ (i * 29u + (i >> 4) * 13u));
					memset(q_out, 0, sizeof(q_out));
					uint64_t saved_fpcr = 0, saved_fpsr = 0;
					uint64_t want_fpcr = 0, want_fpsr = 0;
					uint64_t got_fpcr = 0, got_fpsr = 0, got_nzcv = 0;
					const uint64_t want_nzcv = 0xA0000000ull; /* N=1, Z=0, C=1, V=0 */
					uint64_t ret_x10 = 0;
					__asm__ volatile(
						"mrs %[sfpcr], fpcr\n"
						"mrs %[sfpsr], fpsr\n"
						"orr x9, %[sfpcr], #(1 << 25)\n" /* DN=1 canary bit */
						"msr fpcr, x9\n"
						"mrs %[wfpcr], fpcr\n"
						"orr x9, %[sfpsr], #0x1f\n"      /* IOC..IXC canary bits */
						"msr fpsr, x9\n"
						"mrs %[wfpsr], fpsr\n"
						"ldp q0,  q1,  [%[qin], #0]\n"
						"ldp q2,  q3,  [%[qin], #32]\n"
						"ldp q4,  q5,  [%[qin], #64]\n"
						"ldp q6,  q7,  [%[qin], #96]\n"
						"ldp q8,  q9,  [%[qin], #128]\n"
						"ldp q10, q11, [%[qin], #160]\n"
						"ldp q12, q13, [%[qin], #192]\n"
						"ldp q14, q15, [%[qin], #224]\n"
						"ldp q16, q17, [%[qin], #256]\n"
						"ldp q18, q19, [%[qin], #288]\n"
						"ldp q20, q21, [%[qin], #320]\n"
						"ldp q22, q23, [%[qin], #352]\n"
						"ldp q24, q25, [%[qin], #384]\n"
						"ldp q26, q27, [%[qin], #416]\n"
						"ldp q28, q29, [%[qin], #448]\n"
						"ldp q30, q31, [%[qin], #480]\n"
						"mov w16, %w[ea]\n"
						"mov w17, %w[fl]\n"
						"mov x20, %[rp]\n"
						"msr nzcv, %[wnzcv]\n"
						"blr %[stub]\n"
						"mov %[rx10], x10\n"
						"mrs %[gnzcv], nzcv\n"
						"mrs %[gfpcr], fpcr\n"
						"mrs %[gfpsr], fpsr\n"
						"stp q0,  q1,  [%[qout], #0]\n"
						"stp q2,  q3,  [%[qout], #32]\n"
						"stp q4,  q5,  [%[qout], #64]\n"
						"stp q6,  q7,  [%[qout], #96]\n"
						"stp q8,  q9,  [%[qout], #128]\n"
						"stp q10, q11, [%[qout], #160]\n"
						"stp q12, q13, [%[qout], #192]\n"
						"stp q14, q15, [%[qout], #224]\n"
						"stp q16, q17, [%[qout], #256]\n"
						"stp q18, q19, [%[qout], #288]\n"
						"stp q20, q21, [%[qout], #320]\n"
						"stp q22, q23, [%[qout], #352]\n"
						"stp q24, q25, [%[qout], #384]\n"
						"stp q26, q27, [%[qout], #416]\n"
						"stp q28, q29, [%[qout], #448]\n"
						"stp q30, q31, [%[qout], #480]\n"
						"msr fpcr, %[sfpcr]\n"
						"msr fpsr, %[sfpsr]\n"
						: [sfpcr]"=&r"(saved_fpcr), [sfpsr]"=&r"(saved_fpsr),
						  [wfpcr]"=&r"(want_fpcr), [wfpsr]"=&r"(want_fpsr),
						  [gfpcr]"=&r"(got_fpcr), [gfpsr]"=&r"(got_fpsr),
						  [gnzcv]"=&r"(got_nzcv), [rx10]"=&r"(ret_x10)
						: [qin]"r"(q_in), [qout]"r"(q_out),
						  [ea]"r"(ea_arg), [fl]"r"(flags_arg), [rp]"r"(regs),
						  [wnzcv]"r"(want_nzcv), [stub]"r"((const void *)&ns_xlate_jit_miss_stub)
						: "x9", "x10", "x16", "x17",
#if !defined(__APPLE__)
						  "x18",
#endif
						  "x20", "x30",
						  "v0","v1","v2","v3","v4","v5","v6","v7",
						  "v8","v9","v10","v11","v12","v13","v14","v15",
						  "v16","v17","v18","v19","v20","v21","v22","v23",
						  "v24","v25","v26","v27","v28","v29","v30","v31",
						  "memory", "cc");
					out_base = ret_x10;
					return memcmp(q_in, q_out, sizeof(q_in)) == 0 &&
					       got_fpcr == want_fpcr && got_fpsr == want_fpsr &&
					       got_nzcv == want_nzcv;
				};
				const uint64_t want_base = (uint64_t)(uintptr_t)(host_of + LF_PA) - (uint64_t)LF_EA;
				/* 1) Tier-1 armed: load hit + store hit (store also primes LD slot). */
				tlb_clear();
				ns_xlate_leaf_fastfill_armed = 1u;
				ns_xlate_leaf_straddle_armed = 1u;
				const uint64_t lh0 = ns_xlate_leaf_hits, lfb0 = ns_xlate_leaf_fallbacks;
				const uint64_t lsh0 = ns_xlate_leaf_straddle_hits, lsfb0 = ns_xlate_leaf_straddle_fallbacks;
				uint64_t got_b = 0;
				lf_ok &= invoke_miss_stub_canary(LF_EA + 0x20u, 4u, got_b) && got_b == want_base;
				lf_ok &= (ns_xlate_leaf_hits == lh0 + 1u && ns_xlate_leaf_fallbacks == lfb0);
				lf_ok &= (ns_xlate_jit_tlb.ld[(LF_EA >> 12) & (NS_XLATE_JIT_TLB_LD_ENTRIES - 1u)].base == want_base);
				tlb_clear();
				lf_ok &= invoke_miss_stub_canary(LF_EA + 0x40u, 0x104u, got_b) && got_b == want_base;
				lf_ok &= (ns_xlate_leaf_hits == lh0 + 2u && ns_xlate_leaf_fallbacks == lfb0);
				lf_ok &= (ns_xlate_jit_tlb.st[(LF_EA >> 12) & (NS_XLATE_JIT_TLB_ST_ENTRIES - 1u)].base == want_base &&
				          ns_xlate_jit_tlb.ld[(LF_EA >> 12) & (NS_XLATE_JIT_TLB_LD_ENTRIES - 1u)].base == want_base);
				/* 2) Tier-1 armed cold-page1 straddle -> falls back cleanly to Tier-2 (returns 0). */
				lf_ok &= invoke_miss_stub_canary(LF_EA + 0xffeu, 4u, got_b) && got_b == 0u;
				lf_ok &= (ns_xlate_leaf_hits == lh0 + 2u && ns_xlate_leaf_fallbacks == lfb0 + 1u);
				lf_ok &= (ns_xlate_leaf_straddle_hits == lsh0 && ns_xlate_leaf_straddle_fallbacks == lsfb0 + 1u);
				/* 3) Rollback knob NS_JIT_XLATE_LEAF_FASTFILL=0 -> skips Tier-1, Tier-2 returns same base. */
				tlb_clear();
				ns_xlate_leaf_fastfill_armed = 0u;
				lf_ok &= invoke_miss_stub_canary(LF_EA + 0x20u, 4u, got_b) && got_b == want_base;
				lf_ok &= (ns_xlate_leaf_hits == lh0 + 2u && ns_xlate_leaf_fallbacks == lfb0 + 1u);
				lf_ok &= (ns_xlate_jit_tlb.ld[(LF_EA >> 12) & (NS_XLATE_JIT_TLB_LD_ENTRIES - 1u)].base == want_base);

				/* 4) Wave 3 W3-B1 + W3-B2: Contiguous-PA 4 KiB page straddle + 4-way C-TLB leaf tests. */
				bool ls_ok = true;
				ns_xlate_leaf_fastfill_armed = 1u;
				ns_xlate_leaf_straddle_armed = 1u;
				ctlb->table[GUEST_TLB_READ][cslot1][0].tag = (LF_EA1 & 0xfffff000u) | 1u;
				ctlb->table[GUEST_TLB_READ][cslot1][0].pa_page = LF_PA1 & 0xfffff000u;
				ctlb->table[GUEST_TLB_READ][cslot1][0].route = GUEST_TLB_ROUTE_PTE;
				ctlb->table[GUEST_TLB_WRITE][cslot1][0].tag = (LF_EA1 & 0xfffff000u) | 1u;
				ctlb->table[GUEST_TLB_WRITE][cslot1][0].pa_page = LF_PA1 & 0xfffff000u;
				ctlb->table[GUEST_TLB_WRITE][cslot1][0].route = GUEST_TLB_ROUTE_PTE;
				/* 4a) Scalar 4B load + 64B lmw-style load + 8B store + 64B stmw-style store:
				 *     all hit Tier-1 with Q0..Q31/FPCR/FPSR/NZCV intact and do NOT populate JIT TLB. */
				tlb_clear();
				const uint64_t sh0 = ns_xlate_leaf_straddle_hits, sfb0 = ns_xlate_leaf_straddle_fallbacks;
				ls_ok &= invoke_miss_stub_canary(LF_EA + 0xffeu, 4u, got_b) && got_b == want_base;
				ls_ok &= invoke_miss_stub_canary(LF_EA + 0xfd0u, 64u, got_b) && got_b == want_base;
				ls_ok &= invoke_miss_stub_canary(LF_EA + 0xffcu, 0x108u, got_b) && got_b == want_base;
				ls_ok &= invoke_miss_stub_canary(LF_EA + 0xfd0u, 0x140u, got_b) && got_b == want_base;
				ls_ok &= (ns_xlate_leaf_straddle_hits == sh0 + 4u && ns_xlate_leaf_straddle_fallbacks == sfb0);
				ls_ok &= (ns_xlate_jit_tlb.ld[(LF_EA >> 12) & (NS_XLATE_JIT_TLB_LD_ENTRIES - 1u)].ftag == 0u &&
				          ns_xlate_jit_tlb.st[(LF_EA >> 12) & (NS_XLATE_JIT_TLB_ST_ENTRIES - 1u)].ftag == 0u);
				/* 4b) Discontiguous PA (page1 -> LF_PA + 0x2000) -> MUST reject cleanly to Tier-2. */
				ctlb->table[GUEST_TLB_READ][cslot1][0].pa_page = (LF_PA + 0x2000u) & 0xfffff000u;
				ctlb->table[GUEST_TLB_WRITE][cslot1][0].pa_page = (LF_PA + 0x2000u) & 0xfffff000u;
				ls_ok &= invoke_miss_stub_canary(LF_EA + 0xffeu, 4u, got_b) && got_b == 0u;
				ls_ok &= invoke_miss_stub_canary(LF_EA + 0xffcu, 0x108u, got_b) && got_b == 0u;
				ls_ok &= (ns_xlate_leaf_straddle_hits == sh0 + 4u && ns_xlate_leaf_straddle_fallbacks == sfb0 + 2u);
				/* Restore contiguous page1 PA. */
				ctlb->table[GUEST_TLB_READ][cslot1][0].pa_page = LF_PA1 & 0xfffff000u;
				ctlb->table[GUEST_TLB_WRITE][cslot1][0].pa_page = LF_PA1 & 0xfffff000u;
				/* 4c) PR mismatch on page1 (page1 PR=1 while MSR PR=0) -> MUST reject cleanly. */
				ctlb->table[GUEST_TLB_READ][cslot1][0].tag = (LF_EA1 & 0xfffff000u) | 0x3u;
				ls_ok &= invoke_miss_stub_canary(LF_EA + 0xffeu, 4u, got_b) && got_b == 0u;
				ls_ok &= (ns_xlate_leaf_straddle_fallbacks == sfb0 + 3u);
				ctlb->table[GUEST_TLB_READ][cslot1][0].tag = (LF_EA1 & 0xfffff000u) | 1u;
				/* 4d) Cross-RAM-extent boundary (ram[0] ends right after page0 PA) -> MUST reject. */
				ns_xlate_leaf_geo_state.ram[0].size = (LF_PA - base) + 0x1000u;
				ls_ok &= invoke_miss_stub_canary(LF_EA + 0xffeu, 4u, got_b) && got_b == 0u;
				ls_ok &= (ns_xlate_leaf_straddle_fallbacks == sfb0 + 4u);
				ns_xlate_leaf_geo_state = saved_leaf_geo;
				/* 4e) Eager-aperture chunk entered by ea_end -> MUST reject cleanly. */
				const uint32_t edge_ea = 0x00fffffeu; /* crosses 0x00ffffff -> 0x01000000 (chunk 1) */
				const uint32_t edge_p0 = edge_ea & 0xfffff000u;
				const uint32_t edge_p1 = edge_p0 + 0x1000u;
				const uint32_t eslot0 = (edge_p0 >> 12) & (GUEST_TLB_ENTRIES - 1u);
				const uint32_t eslot1 = (edge_p1 >> 12) & (GUEST_TLB_ENTRIES - 1u);
				guest_tlb_entry_t saved_e0[GUEST_TLB_DATA_WAYS], saved_e1[GUEST_TLB_DATA_WAYS];
				memcpy(saved_e0, ctlb->table[GUEST_TLB_READ][eslot0], sizeof(saved_e0));
				memcpy(saved_e1, ctlb->table[GUEST_TLB_READ][eslot1], sizeof(saved_e1));
				memset(ctlb->table[GUEST_TLB_READ][eslot0], 0, sizeof(saved_e0));
				memset(ctlb->table[GUEST_TLB_READ][eslot1], 0, sizeof(saved_e1));
				ctlb->table[GUEST_TLB_READ][eslot0][0] = { edge_p0 | 1u, LF_PA & 0xfffff000u, GUEST_TLB_ROUTE_PTE };
				ctlb->table[GUEST_TLB_READ][eslot1][0] = { edge_p1 | 1u, LF_PA1 & 0xfffff000u, GUEST_TLB_ROUTE_PTE };
				const uint64_t want_edge_base = (uint64_t)(uintptr_t)(host_of + LF_PA) - (uint64_t)edge_p0;
				ctlb->eager_chunk_bitmap[edge_p1 >> 30] &= ~(UINT64_C(1) << ((edge_p1 >> 24) & 63u));
				ls_ok &= invoke_miss_stub_canary(edge_ea, 4u, got_b) && got_b == want_edge_base;
				ls_ok &= (ns_xlate_leaf_straddle_hits == sh0 + 5u);
				ctlb->eager_chunk_bitmap[edge_p1 >> 30] |= UINT64_C(1) << ((edge_p1 >> 24) & 63u);
				ls_ok &= invoke_miss_stub_canary(edge_ea, 4u, got_b) && got_b == 0u;
				ls_ok &= (ns_xlate_leaf_straddle_fallbacks == sfb0 + 5u);
				memcpy(ctlb->eager_chunk_bitmap, saved_eager_bmp, sizeof(saved_eager_bmp));
				memcpy(ctlb->table[GUEST_TLB_READ][eslot0], saved_e0, sizeof(saved_e0));
				memcpy(ctlb->table[GUEST_TLB_READ][eslot1], saved_e1, sizeof(saved_e1));
				/* 4f) W3-B2: 4-way C-TLB hit on non-zero ways (page0 in way 2, page1 in way 3),
				 *     plus data_1way_mode=1 rollback ignoring non-zero ways. */
				memset(ctlb->table[GUEST_TLB_READ][cslot], 0, sizeof(saved_ctlb_rd));
				memset(ctlb->table[GUEST_TLB_READ][cslot1], 0, sizeof(saved_ctlb1_rd));
				ctlb->table[GUEST_TLB_READ][cslot][2] = { (LF_EA & 0xfffff000u) | 1u, LF_PA & 0xfffff000u, GUEST_TLB_ROUTE_PTE };
				ctlb->table[GUEST_TLB_READ][cslot1][3] = { (LF_EA1 & 0xfffff000u) | 1u, LF_PA1 & 0xfffff000u, GUEST_TLB_ROUTE_PTE };
				tlb_clear();
				const uint64_t lh_4w = ns_xlate_leaf_hits, sh_4w = ns_xlate_leaf_straddle_hits;
				ls_ok &= invoke_miss_stub_canary(LF_EA + 0x20u, 4u, got_b) && got_b == want_base;
				ls_ok &= invoke_miss_stub_canary(LF_EA + 0xffeu, 4u, got_b) && got_b == want_base;
				ls_ok &= (ns_xlate_leaf_hits == lh_4w + 2u && ns_xlate_leaf_straddle_hits == sh_4w + 1u);
				/* With 1-way rollback armed, way 2/3 must NOT match in Tier-1. */
				ctlb->data_1way_mode = 1u;
				const uint64_t lfb_1w = ns_xlate_leaf_fallbacks;
				ls_ok &= invoke_miss_stub_canary(LF_EA + 0xffeu, 4u, got_b) && got_b == 0u;
				ls_ok &= (ns_xlate_leaf_fallbacks == lfb_1w + 1u);
				ctlb->data_1way_mode = 0u;
				/* Restore way 0 for 4g rollback check. */
				ctlb->table[GUEST_TLB_READ][cslot][0] = { (LF_EA & 0xfffff000u) | 1u, LF_PA & 0xfffff000u, GUEST_TLB_ROUTE_PTE };
				ctlb->table[GUEST_TLB_READ][cslot1][0] = { (LF_EA1 & 0xfffff000u) | 1u, LF_PA1 & 0xfffff000u, GUEST_TLB_ROUTE_PTE };
				/* 4g) Rollback knob NS_JIT_XLATE_LEAF_STRADDLE=0 -> straddle falls back, single-page still hits. */
				ns_xlate_leaf_straddle_armed = 0u;
				const uint64_t sfb_pre = ns_xlate_leaf_straddle_fallbacks;
				ls_ok &= invoke_miss_stub_canary(LF_EA + 0xffeu, 4u, got_b) && got_b == 0u;
				ls_ok &= (ns_xlate_leaf_straddle_fallbacks == sfb_pre + 1u);
				tlb_clear();
				const uint64_t lh_pre = ns_xlate_leaf_hits;
				ls_ok &= invoke_miss_stub_canary(LF_EA + 0x20u, 4u, got_b) && got_b == want_base;
				ls_ok &= (ns_xlate_leaf_hits == lh_pre + 1u);
				if (!ls_ok) {
					mh_ok = false;
					fprintf(stderr, "[JIT-XLFH-SELFTEST] FAIL case=leaf-straddle/contiguous-pa-parity\n");
				} else {
					fprintf(stderr, "[JIT-XLFH-SELFTEST] case=leaf-straddle/contiguous-pa-parity PASS\n");
				}
			}
			memcpy(ctlb->table[GUEST_TLB_READ][cslot], saved_ctlb_rd, sizeof(saved_ctlb_rd));
			memcpy(ctlb->table[GUEST_TLB_WRITE][cslot], saved_ctlb_wr, sizeof(saved_ctlb_wr));
			memcpy(ctlb->table[GUEST_TLB_READ][cslot1], saved_ctlb1_rd, sizeof(saved_ctlb1_rd));
			memcpy(ctlb->table[GUEST_TLB_WRITE][cslot1], saved_ctlb1_wr, sizeof(saved_ctlb1_wr));
			ctlb->data_1way_mode = saved_1way;
			ns_xlate_leaf_geo_state = saved_leaf_geo;
			memcpy(ctlb->eager_chunk_bitmap, saved_eager_bmp, sizeof(saved_eager_bmp));
			ns_xlate_jit_test_data = saved_td;
			mmio_fast_clear_lo = saved_clear_lo;
			mmio_registry_change_hook = saved_mmio_hook;
			ns_s1_low_armed = saved_s1;
			ns_xlate_leaf_fastfill_armed = saved_lf_armed;
			ns_xlate_leaf_straddle_armed = saved_ls_armed;
			if (!was_ready)
				guest_xlate_reset_boot();
			tlb_clear();
			if (!lf_ok) {
				mh_ok = false;
				fprintf(stderr, "[JIT-XLFH-SELFTEST] FAIL case=leaf-fastfill/tier1-no-simd-clobber\n");
			} else {
				fprintf(stderr, "[JIT-XLFH-SELFTEST] case=leaf-fastfill/tier1-no-simd-clobber PASS\n");
			}
		}
		s_xl_fast_tight_mutant = old_ft_mut;
	}
	/* #36: single-probe 128-bit lvx/lvxl/stvx/stvxl XLATE fast path differential tests:
	 * (1) lvx + vadduwm + lvxl + stvxl + stvx with unaligned low EA bits, VR RA coherence
	 *     across hit/fill/DR=0/aperture/PR-flip/RO-fault and both VR RA on & off;
	 * (2) lvebx/lvehx/lvewx/stvebx/stvehx/stvewx untouched (zero vec_fast sites);
	 * (3) hot-path 128-bit LDR/STR Q + REV32.16B emission and cold 4-word MMIO site-PC map. */
	if (mutant < 0 && mh_mutant == 0 && seq_mutant == SEQ_COAL_MUT_NONE && ft_mutant == 0 && !wp3_fixture) {
		const int saved_vec = s_xl_vec_fast;
		const int saved_vr_ra = s_jit_vr_ra;
		auto VX = [](uint32_t vxo, uint32_t vd, uint32_t va, uint32_t vb) {
			return (4u << 26) | (vd << 21) | (va << 16) | (vb << 11) | (vxo & 0x7ffu);
		};
		auto run_vec_prog = [&](const uint32_t *insns, size_t n_insns, uint32_t ea_base,
		                        uint32_t msr_fill, uint32_t msr_run, bool fill_tlb, bool aperture_tlb,
		                        bool readonly_v, int vec_arm, int vr_ra_arm,
		                        uint32_t out_regs[PPCR_MSR / 4 + 1], uint8_t out_f[4096],
		                        uint8_t out_p[4096], uint64_t &out_miss, uint64_t &out_slow,
		                        ppc_jit_block *blk_out = NULL) -> bool {
			seed_mem();
			tlb_clear();
			s_xlfh_fx_page[0] = P; s_xlfh_fx_page[1] = P2;
			s_xlfh_fx_frame[0] = host_of + F; s_xlfh_fx_frame[1] = host_of + F2;
			s_xlfh_fx_readonly = readonly_v;
			if (aperture_tlb) {
				ns_xlate_jit_tlb_put(0u, P, msr_fill, 0);
				ns_xlate_jit_tlb_put(1u, P, msr_fill, 0);
			} else if (fill_tlb) {
				fill_entry(P, msr_fill, F, !readonly_v);
				fill_entry(P2, msr_fill, F2, !readonly_v);
			}
			for (size_t i = 0; i < n_insns; ++i) put(CODE + (uint32_t)i * 4u, insns[i]);
			put(CODE + (uint32_t)n_insns * 4u, 0x48000000u | 0x100u);
			ppc_jit_aarch64_flush();
			memset(raw, 0, PPCR_MSR);
			raw[PPCR_GPR(4) / 4] = ea_base;
			raw[PPCR_GPR(5) / 4] = 0x07u;  /* unaligned: masks to +0x00 */
			raw[PPCR_GPR(6) / 4] = 0x1du;  /* unaligned: masks to +0x10 */
			raw[PPCR_GPR(7) / 4] = 0x43u;  /* unaligned: masks to +0x40 */
			raw[PPCR_GPR(8) / 4] = 0x5fu;  /* unaligned: masks to +0x50 */
			for (int v = 0; v < 4; ++v)
				for (int w = 0; w < 4; ++w)
					raw[PPCR_VR(v) / 4 + w] = 0x55000000u | ((uint32_t)v << 16) | (uint32_t)(w + 1);
			raw[PPCR_PC / 4] = CODE;
			raw[PPCR_MSR / 4] = msr_run;
			ns_xlate_armed = 1;
			s_xl_fast_hit = 1;
			s_xlfh_test_drop = -1;
			s_xl_vec_fast = vec_arm;
			s_jit_vr_ra = vr_ra_arm;
			ppc_jit_block b = {};
			ppc_jit_aarch64_xlate_prepare(CODE, (CODE & 0xfffff000u) | 1u, host_of + (CODE & 0xfffff000u));
			const bool ok = ppc_jit_aarch64_compile(CODE, ram, size, &b) && b.code;
			ppc_jit_aarch64_xlate_done(CODE, (CODE & 0xfffff000u) | 1u);
			if (!ok) return false;
			if (blk_out) *blk_out = b;
			uint64_t m0, fi0, sl0, m1, fi1, sl1;
			counts(m0, fi0, sl0);
			ppc_jit_invoke((ppc_jit_entry_fn)(void *)b.code, regs);
			counts(m1, fi1, sl1);
			out_miss = m1 - m0; out_slow = sl1 - sl0;
			memcpy(out_regs, raw, sizeof(uint32_t) * (PPCR_MSR / 4 + 1));
			memcpy(out_f, host_of + F, 4096);
			memcpy(out_p, host_of + P, 4096);
			return true;
		};
		/* Case 1: lvx/lvxl + vadduwm + stvxl/stvx across hit/fill/dr0/aperture/pr-flip/ro + VR RA on/off. */
		{
			const uint32_t prog_vec[] = {
				X(103, 1, 4, 5),  /* lvx v1, r4, r5   (EA & ~15 = P+0x100) */
				VX(128, 2, 1, 1), /* vadduwm v2, v1, v1 (reads v1 directly from VR RA) */
				X(359, 3, 4, 6),  /* lvxl v3, r4, r6  (EA & ~15 = P+0x110) */
				X(487, 2, 4, 7),  /* stvxl v2, r4, r7 (EA & ~15 = P+0x140, reads cached v2) */
				X(231, 3, 4, 8),  /* stvx v3, r4, r8  (EA & ~15 = P+0x150, reads cached v3) */
				X(231, 0, 4, 6),  /* stvx v0, r4, r6  (uncached v0 store -> P+0x110) */
			};
			static uint8_t f_on[4096], f_off[4096], p_on[4096], p_off[4096];
			uint32_t r_on[PPCR_MSR / 4 + 1], r_off[PPCR_MSR / 4 + 1];
			uint64_t m_on = 0, sl_on = 0, m_off = 0, sl_off = 0;
			bool vec_ok = true;
			for (int vr_ra = 1; vr_ra >= 0; --vr_ra) {
				for (int mode = 0; mode < 6; ++mode) {
					const uint32_t msr_fill = (mode == 4) ? (MSR_BASE & ~PR) : MSR_BASE;
					const uint32_t msr_run = (mode == 2) ? (MSR_BASE & ~DR) :
					                         (mode == 4) ? (MSR_BASE | PR) : MSR_BASE;
					const bool fill_v = (mode == 0 || mode == 2 || mode == 4 || mode == 5);
					const bool ap_v = (mode == 3);
					const bool ro_v = (mode == 5);
					bool ok = run_vec_prog(prog_vec, 6, P + 0x100u, msr_fill, msr_run, fill_v, ap_v, ro_v, 0, vr_ra, r_off, f_off, p_off, m_off, sl_off) &&
					          run_vec_prog(prog_vec, 6, P + 0x100u, msr_fill, msr_run, fill_v, ap_v, ro_v, 1, vr_ra, r_on,  f_on,  p_on,  m_on,  sl_on);
					if (!ok) { vec_ok = false; continue; }
					if (memcmp(r_on, r_off, sizeof r_on) != 0 ||
					    memcmp(f_on, f_off, 4096) != 0 ||
					    memcmp(p_on, p_off, 4096) != 0)
						vec_ok = false;
					if (mode == 0 && (m_on != 0 || sl_on != 0)) vec_ok = false;
					if (mode == 1 && (m_on == 0 || sl_on != 0)) vec_ok = false;
					if (mode == 4 && (m_on == 0 || sl_on != 0)) vec_ok = false;
					if (mode == 5 && (sl_on != 1 || sl_off != 1)) vec_ok = false;
				}
			}
			if (!vec_ok) {
				mh_ok = false;
				fprintf(stderr, "[JIT-XLFH-SELFTEST] FAIL case=vec-fast/lvx-stvx-ra-and-align\n");
			} else {
				fprintf(stderr, "[JIT-XLFH-SELFTEST] case=vec-fast/lvx-stvx-ra-and-align PASS\n");
			}
		}
		/* Case 2: lvebx/lvehx/lvewx/stvebx/stvehx/stvewx stay on scalar element path (zero vec_fast sites). */
		{
			const uint32_t prog_lve[] = {
				X(7,   1, 4, 5), /* lvebx v1, r4, r5 */
				X(39,  1, 4, 6), /* lvehx v1, r4, r6 */
				X(71,  1, 4, 7), /* lvewx v1, r4, r7 */
				X(135, 1, 4, 5), /* stvebx v1, r4, r5 */
				X(167, 1, 4, 6), /* stvehx v1, r4, r6 */
				X(199, 1, 4, 7), /* stvewx v1, r4, r7 */
			};
			static uint8_t f_on[4096], f_off[4096], p_on[4096], p_off[4096];
			uint32_t r_on[PPCR_MSR / 4 + 1], r_off[PPCR_MSR / 4 + 1];
			uint64_t m_on = 0, sl_on = 0, m_off = 0, sl_off = 0;
			const uint64_t lvx0 = s_xl_vec_lvx_sites, stvx0 = s_xl_vec_stvx_sites;
			bool lve_ok = true;
			for (int mode = 0; mode < 3; ++mode) {
				const uint32_t msr_run = (mode == 1) ? (MSR_BASE & ~DR) : MSR_BASE;
				const bool fill_v = (mode != 2);
				const bool ap_v = (mode == 2);
				bool ok = run_vec_prog(prog_lve, 6, P + 0x100u, MSR_BASE, msr_run, fill_v, ap_v, false, 0, 1, r_off, f_off, p_off, m_off, sl_off) &&
				          run_vec_prog(prog_lve, 6, P + 0x100u, MSR_BASE, msr_run, fill_v, ap_v, false, 1, 1, r_on,  f_on,  p_on,  m_on,  sl_on);
				if (!ok || memcmp(r_on, r_off, sizeof r_on) != 0 ||
				    memcmp(f_on, f_off, 4096) != 0 || memcmp(p_on, p_off, 4096) != 0)
					lve_ok = false;
			}
			if (s_xl_vec_lvx_sites != lvx0 || s_xl_vec_stvx_sites != stvx0)
				lve_ok = false;
			if (!lve_ok) {
				mh_ok = false;
				fprintf(stderr, "[JIT-XLFH-SELFTEST] FAIL case=vec-fast/lve-untouched\n");
			} else {
				fprintf(stderr, "[JIT-XLFH-SELFTEST] case=vec-fast/lve-untouched PASS\n");
			}
		}
		/* Case 3: verify hot 128-bit LDR/STR Q + REV32.16B and cold 4-word MMIO site-PC map. */
		{
			const uint32_t prog_code[] = {
				X(103, 1, 4, 5), /* CODE+0: lvx v1, r4, r5 */
				X(231, 1, 4, 6), /* CODE+4: stvx v1, r4, r6 */
			};
			static uint8_t f_on[4096], p_on[4096];
			uint32_t r_on[PPCR_MSR / 4 + 1];
			uint64_t m_on = 0, sl_on = 0;
			ppc_jit_block blk = {};
			bool code_ok = run_vec_prog(prog_code, 2, P + 0x100u, MSR_BASE, MSR_BASE, true, false, false, 1, 1,
			                            r_on, f_on, p_on, m_on, sl_on, &blk);
			unsigned ldr_q = 0, str_q = 0, rev32 = 0, mmio_ld = 0, mmio_st = 0;
			if (code_ok && blk.code && blk.code_size >= 16) {
				const uint32_t n_words = blk.code_size / 4u;
				for (uint32_t i = 0; i < n_words; ++i) {
					const uint32_t w = blk.code[i];
					if ((w & 0xFFFFFFE0u) == 0x3CE04940u) ++ldr_q;       /* LDR Q*, [X10, W0, UXTW] */
					if ((w & 0xFFFFFFE0u) == 0x3CA04940u) ++str_q;       /* STR Q*, [X10, W0, UXTW] */
					if ((w & 0xFFFFFC00u) == 0x6E200800u) ++rev32;       /* REV32 Vd.16B, Vn.16B */
					A64MemAccess acc = {};
					if (A64DecodeMMIOAccess(w, &acc)) {
						uint32_t gpc = 0;
						if (ppc_jit_mmio_site_guest_pc(&blk.code[i], &gpc) == MMIO_SITE_PC_EXACT) {
							if (acc.is_load && gpc == CODE) ++mmio_ld;
							if (!acc.is_load && gpc == CODE + 4u) ++mmio_st;
						}
					}
				}
			}
			code_ok &= (ldr_q == 1 && str_q == 1 && rev32 == 2 && mmio_ld == 4 && mmio_st == 4 && m_on == 0 && sl_on == 0);
			if (!code_ok) {
				mh_ok = false;
				fprintf(stderr, "[JIT-XLFH-SELFTEST] FAIL case=vec-fast/hot-code-and-mmio-site-pc ldrq=%u strq=%u rev32=%u mmio=%u,%u\n",
				        ldr_q, str_q, rev32, mmio_ld, mmio_st);
			} else {
				fprintf(stderr, "[JIT-XLFH-SELFTEST] case=vec-fast/hot-code-and-mmio-site-pc PASS\n");
			}
		}
		s_xl_vec_fast = saved_vec;
		s_jit_vr_ra = saved_vr_ra;
	}
	/* #36 Item #5: cold XLATE dirty-register flush + deferred update-form rA writeback tests
	 * + 2 required-RED mutants (cold_flush_drop_slow, cold_flush_update_clobber). */
	if (mutant < 0 && mh_mutant == 0 && seq_mutant == SEQ_COAL_MUT_NONE && ft_mutant == 0 && !wp3_fixture) {
		const int old_cf_mut = s_xl_cold_flush_mutant;
		const int saved_cf = s_xl_cold_flush;
		s_xl_cold_flush_mutant = cf_mutant;
		auto VX = [](uint32_t vxo, uint32_t vd, uint32_t va, uint32_t vb) {
			return (4u << 26) | (vd << 21) | (va << 16) | (vb << 11) | (vxo & 0x7ffu);
		};
		auto run_cf_prog = [&](const uint32_t *insns, size_t n_insns, uint32_t ea_base,
		                       uint32_t msr_run, bool fill_tlb, bool aperture_tlb, bool readonly_v,
		                       int cf_arm, uint32_t out_regs[PPCR_MSR / 4 + 1], uint8_t out_f[4096],
		                       uint8_t out_p[4096], uint64_t &out_slow, uint64_t &out_saved_stores) -> bool {
			seed_mem();
			tlb_clear();
			s_xlfh_fx_page[0] = P; s_xlfh_fx_page[1] = P2;
			s_xlfh_fx_frame[0] = host_of + F; s_xlfh_fx_frame[1] = host_of + F2;
			s_xlfh_fx_readonly = readonly_v;
			if (aperture_tlb) {
				ns_xlate_jit_tlb_put(0u, P, MSR_BASE, 0);
				ns_xlate_jit_tlb_put(1u, P, MSR_BASE, 0);
			} else if (fill_tlb) {
				fill_entry(P, MSR_BASE, F, !readonly_v);
				fill_entry(P2, MSR_BASE, F2, !readonly_v);
			}
			for (size_t i = 0; i < n_insns; ++i) put(CODE + (uint32_t)i * 4u, insns[i]);
			put(CODE + (uint32_t)n_insns * 4u, 0x48000000u | 0x100u);
			ppc_jit_aarch64_flush();
			memset(raw, 0, PPCR_MSR);
			raw[PPCR_GPR(3) / 4] = 0x12345678u;
			raw[PPCR_GPR(4) / 4] = ea_base;
			raw[PPCR_GPR(5) / 4] = 0u;
			raw[PPCR_GPR(10) / 4] = 0x00100000u;
			raw[PPCR_FPR(1) / 4] = 0x3ff80000u; raw[PPCR_FPR(1) / 4 + 1] = 0x00000000u; /* 1.5 */
			raw[PPCR_FPR(5) / 4] = 0x40240000u; raw[PPCR_FPR(5) / 4 + 1] = 0x11223344u; /* sentinel */
			raw[PPCR_FPR(6) / 4] = 0x40340000u; raw[PPCR_FPR(6) / 4 + 1] = 0x55667788u; /* sentinel */
			for (int w = 0; w < 4; ++w)
				raw[PPCR_VR(1) / 4 + w] = 0x01020304u * (uint32_t)(w + 1);
			raw[PPCR_PC / 4] = CODE;
			raw[PPCR_MSR / 4] = msr_run;
			ns_xlate_armed = 1;
			s_xl_fast_hit = 1;
			s_xlfh_test_drop = -1;
			s_xl_cold_flush = cf_arm;
			const uint64_t saved0 = s_xl_cold_flush_hot_stores_saved;
			ppc_jit_block b = {};
			ppc_jit_aarch64_xlate_prepare(CODE, (CODE & 0xfffff000u) | 1u, host_of + (CODE & 0xfffff000u));
			const bool ok = ppc_jit_aarch64_compile(CODE, ram, size, &b) && b.code;
			ppc_jit_aarch64_xlate_done(CODE, (CODE & 0xfffff000u) | 1u);
			if (!ok) return false;
			out_saved_stores = s_xl_cold_flush_hot_stores_saved - saved0;
			uint64_t m0, fi0, sl0, m1, fi1, sl1;
			counts(m0, fi0, sl0);
			ppc_jit_invoke((ppc_jit_entry_fn)(void *)b.code, regs);
			counts(m1, fi1, sl1);
			out_slow = sl1 - sl0;
			memcpy(out_regs, raw, sizeof(uint32_t) * (PPCR_MSR / 4 + 1));
			memcpy(out_f, host_of + F, 4096);
			memcpy(out_p, host_of + P, 4096);
			return true;
		};
		/* Case 1: dirty GPR + FPR + VR + dirty rA before faulting stwu/lwzu/stvx (RO store & straddle slow exit). */
		{
			const uint32_t fadd_2_1_1 = (63u << 26) | (2u << 21) | (1u << 16) | (1u << 11) | (21u << 1);
			const uint32_t prog_stwu_ro[] = {
				D(14, 10, 10, 0x123), /* addi r10, r10, 0x123 (dirties GPR r10) */
				D(14, 4, 4, 16),      /* addi r4, r4, 16      (dirties update base r4) */
				fadd_2_1_1,           /* fadd f2, f1, f1      (dirties FPR f2) */
				VX(128, 2, 1, 1),     /* vadduwm v2, v1, v1   (dirties VR v2) */
				D(37, 3, 4, 4),       /* stwu r3, 4(r4)       (RO -> slow exit, or hit!) */
			};
			const uint32_t prog_lwzu_straddle[] = {
				D(14, 10, 10, 0x456), /* addi r10, r10, 0x456 */
				D(14, 4, 4, 0),       /* addi r4, r4, 0       (dirties r4) */
				fadd_2_1_1,           /* fadd f2, f1, f1 */
				VX(128, 2, 1, 1),     /* vadduwm v2, v1, v1 */
				D(33, 3, 4, 4),       /* lwzu r3, 4(r4)       (straddle -> slow exit!) */
			};
			const uint32_t prog_stwu_rs_eq_ra[] = {
				D(14, 4, 4, 16),      /* addi r4, r4, 16 */
				D(37, 4, 4, 8),       /* stwu r4, 8(r4)       (rS == rA, hit & RO fault) */
			};
			static uint8_t f_on[4096], f_off[4096], p_on[4096], p_off[4096];
			uint32_t r_on[PPCR_MSR / 4 + 1], r_off[PPCR_MSR / 4 + 1];
			uint64_t sl_on = 0, sl_off = 0, sv_on = 0, sv_off = 0;
			bool cf_ok = true;
			/* 1a: stwu on RO page (slow exit) + writable RAM (hit) */
			for (int ro = 0; ro <= 1; ++ro) {
				bool ok = run_cf_prog(prog_stwu_ro, 5, P + 0x100u, MSR_BASE, true, false, ro != 0, 0, r_off, f_off, p_off, sl_off, sv_off) &&
				          run_cf_prog(prog_stwu_ro, 5, P + 0x100u, MSR_BASE, true, false, ro != 0, 1, r_on,  f_on,  p_on,  sl_on,  sv_on);
				if (!ok || sv_on < 4 || memcmp(r_on, r_off, sizeof r_on) != 0 ||
				    memcmp(f_on, f_off, 4096) != 0 || memcmp(p_on, p_off, 4096) != 0 ||
				    sl_on != (uint64_t)ro)
					cf_ok = false;
			}
			/* 1b: lwzu straddling page boundary (slow exit) */
			{
				bool ok = run_cf_prog(prog_lwzu_straddle, 5, P + 0xffau, MSR_BASE, true, false, false, 0, r_off, f_off, p_off, sl_off, sv_off) &&
				          run_cf_prog(prog_lwzu_straddle, 5, P + 0xffau, MSR_BASE, true, false, false, 1, r_on,  f_on,  p_on,  sl_on,  sv_on);
				if (!ok || sv_on < 4 || memcmp(r_on, r_off, sizeof r_on) != 0 ||
				    sl_on != 1 || sl_off != 1)
					cf_ok = false;
			}
			/* 1c: stwu rS == rA on hit and RO fault */
			for (int ro = 0; ro <= 1; ++ro) {
				bool ok = run_cf_prog(prog_stwu_rs_eq_ra, 2, P + 0x100u, MSR_BASE, true, false, ro != 0, 0, r_off, f_off, p_off, sl_off, sv_off) &&
				          run_cf_prog(prog_stwu_rs_eq_ra, 2, P + 0x100u, MSR_BASE, true, false, ro != 0, 1, r_on,  f_on,  p_on,  sl_on,  sv_on);
				if (!ok || memcmp(r_on, r_off, sizeof r_on) != 0 ||
				    memcmp(f_on, f_off, 4096) != 0 || sl_on != (uint64_t)ro)
					cf_ok = false;
			}
			if (!cf_ok) {
				mh_ok = false;
				fprintf(stderr, "[JIT-XLFH-SELFTEST] FAIL case=cold-flush/dirty-gpr-fpr-vr-slow-exit\n");
			} else {
				fprintf(stderr, "[JIT-XLFH-SELFTEST] case=cold-flush/dirty-gpr-fpr-vr-slow-exit PASS\n");
			}
		}
		/* Case 2: dirty VR before stvx across hit, DR=0 keep:, aperture keep:, and RO slow exit. */
		{
			const uint32_t prog_stvx_dirty[] = {
				VX(128, 2, 1, 1), /* vadduwm v2, v1, v1 (v2 dirty in VR RA, RSTATE.vr[2] stale!) */
				X(231, 2, 4, 5),  /* stvx v2, r4, r5 */
			};
			static uint8_t f_on[4096], f_off[4096], p_on[4096], p_off[4096];
			uint32_t r_on[PPCR_MSR / 4 + 1], r_off[PPCR_MSR / 4 + 1];
			uint64_t sl_on = 0, sl_off = 0, sv_on = 0, sv_off = 0;
			bool dv_ok = true;
			for (int mode = 0; mode < 4; ++mode) {
				const uint32_t msr_v = (mode == 1) ? (MSR_BASE & ~DR) : MSR_BASE;
				const bool fill_v = (mode != 2);
				const bool ap_v = (mode == 2);
				const bool ro_v = (mode == 3);
				bool ok = run_cf_prog(prog_stvx_dirty, 2, P + 0x100u, msr_v, fill_v, ap_v, ro_v, 0, r_off, f_off, p_off, sl_off, sv_off) &&
				          run_cf_prog(prog_stvx_dirty, 2, P + 0x100u, msr_v, fill_v, ap_v, ro_v, 1, r_on,  f_on,  p_on,  sl_on,  sv_on);
				if (!ok || sv_on < 1 || memcmp(r_on, r_off, sizeof r_on) != 0 ||
				    memcmp(f_on, f_off, 4096) != 0 || memcmp(p_on, p_off, 4096) != 0 ||
				    sl_on != (uint64_t)(ro_v ? 1 : 0))
					dv_ok = false;
			}
			if (!dv_ok) {
				mh_ok = false;
				fprintf(stderr, "[JIT-XLFH-SELFTEST] FAIL case=cold-flush/stvx-dirty-vr-keep\n");
			} else {
				fprintf(stderr, "[JIT-XLFH-SELFTEST] case=cold-flush/stvx-dirty-vr-keep PASS\n");
			}
		}
		/* Case 3: coalesced FP loads (lfd f5, 0(r4); lfd f6, 8(r4)) with dirty f2
		 * in FP RA and uncached f5/f6 sentinels in RSTATE. Verifies pre-allocated
		 * clean FP slots never flush stale host registers over RSTATE->fpr[] on
		 * whole-span slow exit or partial keep: slow exit on op 2. */
		{
			const uint32_t fadd_2_1_1 = (63u << 26) | (2u << 21) | (1u << 16) | (1u << 11) | (21u << 1);
			const uint32_t prog_seq_fp[] = {
				fadd_2_1_1,       /* fadd f2, f1, f1  (dirties f2 in FP RA) */
				D(50, 5, 4, 0),   /* lfd f5, 0(r4)    (uncached; pre-allocated clean) */
				D(50, 6, 4, 8),   /* lfd f6, 8(r4)    (uncached; pre-allocated clean) */
			};
			static uint8_t f_on[4096], f_off[4096], p_on[4096], p_off[4096];
			uint32_t r_on[PPCR_MSR / 4 + 1], r_off[PPCR_MSR / 4 + 1];
			uint64_t sl_on = 0, sl_off = 0, sv_on = 0, sv_off = 0;
			bool seq_cf_ok = true;
			/* 3a: RAM hit, 3b: straddle at P+0xff8 (span straddles -> slow exit on op 1:
			 * f2 must flush, f6 must keep its sentinel and never get stale prealloc host reg),
			 * 3c: straddle at P+0xffc (op 1 itself straddles -> slow exit on op 1). */
			const uint32_t eas[3] = { P + 0x100u, P + 0xff8u, P + 0xffcu };
			for (int ci = 0; ci < 3; ++ci) {
				bool ok = run_cf_prog(prog_seq_fp, 3, eas[ci], MSR_BASE, true, false, false, 0, r_off, f_off, p_off, sl_off, sv_off) &&
				          run_cf_prog(prog_seq_fp, 3, eas[ci], MSR_BASE, true, false, false, 1, r_on,  f_on,  p_on,  sl_on,  sv_on);
				if (!ok || sv_on < 1 || memcmp(r_on, r_off, sizeof r_on) != 0 || sl_on != sl_off) {
					fprintf(stderr, "[JIT-XLFH-SELFTEST]   seq-fp subcase %d mismatch ok=%d sv=%llu sl=%llu/%llu\n",
					        ci, (int)ok, (unsigned long long)sv_on, (unsigned long long)sl_on, (unsigned long long)sl_off);
					seq_cf_ok = false;
				}
				const bool expect_op1_straddle = (ci == 2) || (ci == 1 && jit_seq_span_coalesce_enabled());
				if (expect_op1_straddle && (sl_on != 1 || r_on[PPCR_FPR(6) / 4] != 0x40340000u)) {
					fprintf(stderr, "[JIT-XLFH-SELFTEST]   seq-fp subcase %d f6=%08x sl=%llu\n",
					        ci, r_on[PPCR_FPR(6) / 4], (unsigned long long)sl_on);
					seq_cf_ok = false;
				}
			}
			/* 3d: partial keep: (span at P+0xff8 returns APERTURE -> keep:, op 1 lfd f5 hits P,
			 * op 2 lfd f6 at P2 faults -> slow exit on op 2 with f2+f5 intact). */
			{
				s_xlfh_fx_span_aperture_ea = P + 0xff8u;
				s_xlfh_fx_span_min_width = 8u;
				s_xlfh_fx_fault_ea = P2;
				bool ok = run_cf_prog(prog_seq_fp, 3, P + 0xff8u, MSR_BASE, false, false, false, 0, r_off, f_off, p_off, sl_off, sv_off) &&
				          run_cf_prog(prog_seq_fp, 3, P + 0xff8u, MSR_BASE, false, false, false, 1, r_on,  f_on,  p_on,  sl_on,  sv_on);
				s_xlfh_fx_span_aperture_ea = 0;
				s_xlfh_fx_span_min_width = 4u;
				s_xlfh_fx_fault_ea = 0;
				if (!ok || sv_on < 1 || memcmp(r_on, r_off, sizeof r_on) != 0 ||
				    sl_on != 1 || sl_off != 1) {
					fprintf(stderr, "[JIT-XLFH-SELFTEST]   seq-fp subcase 3d mismatch ok=%d sv=%llu sl=%llu/%llu\n",
					        (int)ok, (unsigned long long)sv_on, (unsigned long long)sl_on, (unsigned long long)sl_off);
					seq_cf_ok = false;
				}
			}
			if (!seq_cf_ok) {
				mh_ok = false;
				fprintf(stderr, "[JIT-XLFH-SELFTEST] FAIL case=cold-flush/seq-fp-prealloc-slow-exit\n");
			} else {
				fprintf(stderr, "[JIT-XLFH-SELFTEST] case=cold-flush/seq-fp-prealloc-slow-exit PASS\n");
			}
		}
		/* Case 4 (#36 Item #9): 24-reg V8..V31 RA ABI check (callee-saved D8..D15
		 * preservation once at the C->JIT boundary via ppc_jit_invoke, ZERO per-block
		 * code-cache bloat) AND full 128-bit Q8..Q15 survival across XLATE TLB miss
		 * (ns_xlate_jit_miss_stub) + cold-flush dirty_snap of V8..V15 on RO slow exit. */
		if (jit_fp_vr_24reg_enabled()) {
			struct InvokeBridge {
				__attribute__((noinline)) static void run(ppc_jit_entry_fn fn, void *arg) {
					ppc_jit_invoke(fn, arg);
				}
				__attribute__((noinline)) static bool check_d8_d15(ppc_jit_entry_fn fn, void *arg) {
					static const uint64_t d_in[8] = {
						0x3ff1234567890008ull, 0x3ff1234567890009ull,
						0x3ff123456789000aull, 0x3ff123456789000bull,
						0x3ff123456789000cull, 0x3ff123456789000dull,
						0x3ff123456789000eull, 0x3ff123456789000full,
					};
					uint64_t d_out[8] = {};
					uint64_t d_save[8] = {};
					const uint64_t *p_in = d_in;
					uint64_t *p_out = d_out;
					uint64_t *p_sv = d_save;
					typedef void (*bridge_fn_t)(ppc_jit_entry_fn, void *);
					bridge_fn_t p_br = &InvokeBridge::run;
					asm volatile(
						"stp d8,  d9,  [%[sv], #0]\n"
						"stp d10, d11, [%[sv], #16]\n"
						"stp d12, d13, [%[sv], #32]\n"
						"stp d14, d15, [%[sv], #48]\n"
						"ldp d8,  d9,  [%[in], #0]\n"
						"ldp d10, d11, [%[in], #16]\n"
						"ldp d12, d13, [%[in], #32]\n"
						"ldp d14, d15, [%[in], #48]\n"
						"stp %[out], %[sv], [sp, #-16]!\n"
						"stp %[fn],  %[arg], [sp, #-16]!\n"
						"mov x17, %[br]\n"
						"ldp x0,  x1,  [sp], #16\n"
						"blr x17\n"
						"ldp x10, x11, [sp], #16\n"
						"stp d8,  d9,  [x10, #0]\n"
						"stp d10, d11, [x10, #16]\n"
						"stp d12, d13, [x10, #32]\n"
						"stp d14, d15, [x10, #48]\n"
						"ldp d8,  d9,  [x11, #0]\n"
						"ldp d10, d11, [x11, #16]\n"
						"ldp d12, d13, [x11, #32]\n"
						"ldp d14, d15, [x11, #48]\n"
						:
						: [fn] "r"(fn), [arg] "r"(arg), [br] "r"(p_br), [in] "r"(p_in), [out] "r"(p_out), [sv] "r"(p_sv)
						: "x0","x1","x2","x3","x4","x5","x6","x7","x8","x9","x10","x11","x12","x13","x14","x15","x16","x17",
#if !defined(__APPLE__)
						  "x18",
#endif
						  "x30",
						  "v0","v1","v2","v3","v4","v5","v6","v7",
						  "v16","v17","v18","v19","v20","v21","v22","v23",
						  "v24","v25","v26","v27","v28","v29","v30","v31",
						  "cc","memory"
					);
					if (memcmp(d_in, d_out, sizeof d_in) != 0) {
						fprintf(stderr,
						        "[JIT-XLFH-SELFTEST]   d8..d15 mismatch "
						        "d8=%016llx d9=%016llx d10=%016llx d11=%016llx "
						        "d12=%016llx d13=%016llx d14=%016llx d15=%016llx\n",
						        (unsigned long long)d_out[0], (unsigned long long)d_out[1],
						        (unsigned long long)d_out[2], (unsigned long long)d_out[3],
						        (unsigned long long)d_out[4], (unsigned long long)d_out[5],
						        (unsigned long long)d_out[6], (unsigned long long)d_out[7]);
						return false;
					}
					return true;
				}
			};
			/* Build a 22-VR block with distinct non-zero 128-bit lanes across V8..V29,
			 * an XLATE TLB-miss load (ns_xlate_jit_miss_stub), and post-miss consumers. */
			auto vspltisw = [](uint32_t vd, int simm5) {
				return (4u << 26) | (vd << 21) | (((uint32_t)simm5 & 31u) << 16) | 908u;
			};
			auto vsldoi = [](uint32_t vd, uint32_t va, uint32_t vb, uint32_t sh) {
				return (4u << 26) | (vd << 21) | (va << 16) | (vb << 11) | ((sh & 15u) << 6) | 44u;
			};
			uint32_t prog_24reg_miss[68];
			size_t np = 0;
			prog_24reg_miss[np++] = vspltisw(1, 3);
			prog_24reg_miss[np++] = vspltisw(2, -5);
			for (uint32_t v = 3; v <= 22; ++v)
				prog_24reg_miss[np++] = vsldoi(v, v - 2, v - 1, (v & 7u) + 1u);
			prog_24reg_miss[np++] = D(32, 3, 4, 0); /* lwz r3, 0(r4) -> XLATE TLB miss! */
			for (uint32_t v = 1; v <= 22; ++v)
				prog_24reg_miss[np++] = VX(128, 0, 0, v); /* vadduwm v0, v0, v */
			uint32_t prog_24reg_slow[26];
			size_t ns = 0;
			prog_24reg_slow[ns++] = vspltisw(1, 7);
			prog_24reg_slow[ns++] = vspltisw(2, -9);
			for (uint32_t v = 3; v <= 22; ++v)
				prog_24reg_slow[ns++] = vsldoi(v, v - 2, v - 1, (v & 7u) + 1u);
			prog_24reg_slow[ns++] = D(37, 3, 4, 4); /* stwu r3, 4(r4) on RO -> slow exit stub! */

			bool ok24 = true;
			for (int kind = 0; kind < 2; ++kind) {
				const uint32_t *insns = (kind == 0) ? prog_24reg_miss : prog_24reg_slow;
				const size_t n_insns = (kind == 0) ? np : ns;
				const bool ro_v = (kind == 1);
				static uint8_t f_on[4096], f_off[4096], p_on[4096], p_off[4096];
				uint32_t r_on[PPCR_MSR / 4 + 1], r_off[PPCR_MSR / 4 + 1];
				uint64_t sl_on = 0, sl_off = 0, sv_on = 0, sv_off = 0;
				bool ok_off = run_cf_prog(insns, n_insns, P + 0x100u, MSR_BASE, ro_v, false, ro_v, 0, r_off, f_off, p_off, sl_off, sv_off);
				/* Run arm=1 via inline-asm D8..D15 ABI check wrapper! */
				seed_mem();
				tlb_clear();
				s_xlfh_fx_page[0] = P; s_xlfh_fx_page[1] = P2;
				s_xlfh_fx_frame[0] = host_of + F; s_xlfh_fx_frame[1] = host_of + F2;
				s_xlfh_fx_readonly = ro_v;
				if (ro_v) {
					fill_entry(P, MSR_BASE, F, false);
					fill_entry(P2, MSR_BASE, F2, false);
				}
				for (size_t i = 0; i < n_insns; ++i) put(CODE + (uint32_t)i * 4u, insns[i]);
				put(CODE + (uint32_t)n_insns * 4u, 0x48000000u | 0x100u);
				ppc_jit_aarch64_flush();
				memset(raw, 0, PPCR_MSR);
				raw[PPCR_GPR(3) / 4] = 0x12345678u;
				raw[PPCR_GPR(4) / 4] = P + 0x100u;
				raw[PPCR_GPR(5) / 4] = 0u;
				raw[PPCR_GPR(10) / 4] = 0x00100000u;
				raw[PPCR_FPR(1) / 4] = 0x3ff80000u;
				raw[PPCR_FPR(5) / 4] = 0x40240000u; raw[PPCR_FPR(5) / 4 + 1] = 0x11223344u;
				raw[PPCR_FPR(6) / 4] = 0x40340000u; raw[PPCR_FPR(6) / 4 + 1] = 0x55667788u;
				for (int w = 0; w < 4; ++w)
					raw[PPCR_VR(1) / 4 + w] = 0x01020304u * (uint32_t)(w + 1);
				raw[PPCR_PC / 4] = CODE;
				raw[PPCR_MSR / 4] = MSR_BASE;
				ns_xlate_armed = 1; s_xl_fast_hit = 1; s_xlfh_test_drop = -1; s_xl_cold_flush = 1;
				ppc_jit_block b = {};
				ppc_jit_aarch64_xlate_prepare(CODE, (CODE & 0xfffff000u) | 1u, host_of + (CODE & 0xfffff000u));
				bool ok_on = ppc_jit_aarch64_compile(CODE, ram, size, &b) && b.code;
				ppc_jit_aarch64_xlate_done(CODE, (CODE & 0xfffff000u) | 1u);
				bool d_ok = false;
				uint64_t m0 = 0, fi0 = 0, sl0 = 0, m1 = 0, fi1 = 0, sl1 = 0;
				counts(m0, fi0, sl0);
				if (ok_on) d_ok = InvokeBridge::check_d8_d15((ppc_jit_entry_fn)(void *)b.code, regs);
				counts(m1, fi1, sl1);
				sl_on = sl1 - sl0;
				memcpy(r_on, raw, sizeof(uint32_t) * (PPCR_MSR / 4 + 1));
				memcpy(f_on, host_of + F, 4096);
				memcpy(p_on, host_of + P, 4096);
				if (!ok_off || !ok_on || !d_ok || memcmp(r_on, r_off, sizeof r_on) != 0 ||
				    memcmp(f_on, f_off, 4096) != 0 || memcmp(p_on, p_off, 4096) != 0 ||
				    sl_on != (uint64_t)(ro_v ? 1 : 0) || (kind == 0 && (m1 - m0) < 1)) {
					fprintf(stderr, "[JIT-XLFH-SELFTEST]   24reg subcase %d FAIL ok=%d/%d d_ok=%d eq=%d sl=%llu sl0=%llu sl1=%llu miss=%llu\n",
					        kind, (int)ok_off, (int)ok_on, (int)d_ok,
					        memcmp(r_on, r_off, sizeof r_on) == 0 ? 1 : 0,
					        (unsigned long long)sl_on, (unsigned long long)sl0, (unsigned long long)sl1,
					        (unsigned long long)(m1 - m0));
					ok24 = false;
				}
			}
			/* Zero per-block code-cache bloat check (#36 Item #9): an integer-only
			 * block must emit identical size with 24reg=1 vs 24reg=0 (0 STP/LDP D8..D15
			 * inside compiled blocks; D8..D15 are saved once at C->JIT via ppc_jit_invoke). */
			{
				const int saved_24 = s_jit_fp_vr_24reg;
				put(CODE, 0x38630001u); /* addi r3, r3, 1 */
				put(CODE + 4u, 0x48000000u | 0x100u);
				ppc_jit_block b24_on = {}, b24_off = {};
				s_jit_fp_vr_24reg = 1;
				ppc_jit_aarch64_flush();
				bool c_on = ppc_jit_aarch64_compile(CODE, ram, size, &b24_on) && b24_on.code;
				bool has_d8_save = false;
				if (c_on) {
					for (size_t wi = 0; wi < b24_on.code_size / 4; ++wi) {
						const uint32_t w = b24_on.code[wi];
						if (w == 0x6DBF27E8u || w == 0x6CC127E8u) has_d8_save = true;
					}
				}
				s_jit_fp_vr_24reg = 0;
				ppc_jit_aarch64_flush();
				bool c_off = ppc_jit_aarch64_compile(CODE, ram, size, &b24_off) && b24_off.code;
				s_jit_fp_vr_24reg = saved_24;
				ppc_jit_aarch64_flush();
				if (!c_on || !c_off || has_d8_save || b24_on.code_size != b24_off.code_size) {
					fprintf(stderr, "[JIT-XLFH-SELFTEST]   24reg zero-bloat FAIL on=%zu off=%zu d8=%d\n",
					        b24_on.code_size, b24_off.code_size, (int)has_d8_save);
					ok24 = false;
				}
			}
			if (!ok24) {
				mh_ok = false;
				fprintf(stderr, "[JIT-XLFH-SELFTEST] FAIL case=24reg/d8-d15-abi-and-xlate-miss\n");
			} else {
				fprintf(stderr, "[JIT-XLFH-SELFTEST] case=24reg/d8-d15-abi-and-xlate-miss PASS\n");
			}
		}
		s_xl_cold_flush_mutant = old_cf_mut;
		s_xl_cold_flush = saved_cf;
	}
	bool canonical_ok = true;
	if (wp3_fixture) canonical_ok = wp3_canonical_direct_fixture(jit, ram, regs);
	ppc_jit_aarch64_flush();
	tlb_clear();
	ns_xlate_jit_test_data = NULL;
	s_wp3_arena_fixture_force = old_wp3_force;
	s_wp3_arena_fixture_drop = old_wp3_drop;
	s_xl_fast_hit = old_fast;
	s_xlfh_test_drop = old_drop;
	ns_xlate_armed = old_armed;
	fprintf(stderr, "[JIT-XLFH-SELFTEST] cases=%d pass=%d fail=%d mutant=%d\n", n_cases, n_pass, n_fail, mutant);
	fprintf(stderr, "[JIT-XLFH-SELFTEST] sites fast=%llu adrp=%llu abs_table=%llu bytes_per_site=%.1f "
	        "overlay=%llu overlay_bytes_per_site=%.1f\n", (unsigned long long)s_xlfh_sites,
	        (unsigned long long)s_xlfh_sites_adrp, (unsigned long long)s_xlfh_sites_abs,
	        s_xlfh_sites ? (double)s_xlfh_bytes / (double)s_xlfh_sites : 0.0,
	        (unsigned long long)s_xlfh_overlay_sites,
	        s_xlfh_overlay_sites ? (double)s_xlfh_overlay_bytes / (double)s_xlfh_overlay_sites : 0.0);
	fprintf(stderr, "[JIT-XLFH-SELFTEST] dr0_keep armed=%d sites=%llu refused_arena=%llu refused_lane=%llu\n",
	        s_dr0c, (unsigned long long)s_dr0c_sites, (unsigned long long)s_dr0c_refused_arena,
	        (unsigned long long)s_dr0c_refused_lane);
	fprintf(stderr, "[JIT-XLFH-SELFTEST] msr_hoist armed=%d blocks=%llu sites=%llu reloads=%llu\n",
	        s_xl_msr_hoist, (unsigned long long)s_xl_msr_hoist_blocks, (unsigned long long)s_xl_msr_hoist_sites,
	        (unsigned long long)s_xl_msr_hoist_reloads);
	fprintf(stderr, "[JIT-XLFH-SELFTEST] multi_fast armed=%d lmw=%llu stmw=%llu words_saved=%llu refused=%llu\n",
	        s_xl_multi_fast, (unsigned long long)s_xl_multi_lmw_sites, (unsigned long long)s_xl_multi_stmw_sites,
	        (unsigned long long)s_xl_multi_words_saved, (unsigned long long)s_xl_multi_refused);
	fprintf(stderr, "[JIT-XLFH-SELFTEST] vec_fast armed=%d lvx=%llu stvx=%llu probes_saved=%llu cold_split=%llu refused=%llu\n",
	        s_xl_vec_fast, (unsigned long long)s_xl_vec_lvx_sites, (unsigned long long)s_xl_vec_stvx_sites,
	        (unsigned long long)s_xl_vec_probes_saved, (unsigned long long)s_xl_vec_cold_split,
	        (unsigned long long)s_xl_vec_refused);
	fprintf(stderr, "[JIT-XLFH-SELFTEST] cold_flush armed=%d sites=%llu hot_stores_saved=%llu cold_stores=%llu fallback=%llu\n",
	        s_xl_cold_flush, (unsigned long long)s_xl_cold_flush_sites,
	        (unsigned long long)s_xl_cold_flush_hot_stores_saved,
	        (unsigned long long)s_xl_cold_flush_cold_stores,
	        (unsigned long long)s_xl_cold_flush_fallback);
	fprintf(stderr, "[JIT-XLFH-SELFTEST] seq_coalesce armed=%d runs=%llu ops_saved=%llu update_pairs=%llu alu_bridged=%llu refused=%llu\n",
	        s_xl_seq_coalesce, (unsigned long long)s_xl_seq_runs, (unsigned long long)s_xl_seq_ops_saved,
	        (unsigned long long)s_xl_seq_update_pairs, (unsigned long long)s_xl_seq_alu_bridged,
	        (unsigned long long)s_xl_seq_refused);
	fprintf(stderr, "[JIT-XLFH-SELFTEST] ool_legacy armed=%d sites=%llu bl=%llu blr=%llu refused=%llu stub_words=%llu\n",
	        s_xl_ool_legacy, (unsigned long long)s_xl_ool_legacy_sites,
	        (unsigned long long)s_xl_ool_legacy_bl, (unsigned long long)s_xl_ool_legacy_blr,
	        (unsigned long long)s_xl_ool_legacy_refused, (unsigned long long)s_xl_legacy_stub_words);
	fprintf(stderr, "[JIT-XLFH-SELFTEST] hot_cold armed=%d sites=%llu hot_bytes_per_site=%.1f cold_bytes_per_site=%.1f "
	        "slow_stub=%llu miss_bl=%llu refused=%llu\n",
	        s_xl_hot_cold, (unsigned long long)s_xl_hot_cold_sites,
	        s_xl_hot_cold_sites ? (double)s_xl_hot_cold_hot_bytes / (double)s_xl_hot_cold_sites : 0.0,
	        s_xl_hot_cold_sites ? (double)s_xl_hot_cold_cold_bytes / (double)s_xl_hot_cold_sites : 0.0,
	        (unsigned long long)s_xl_hot_cold_slow_stub, (unsigned long long)s_xl_hot_cold_miss_bl,
	        (unsigned long long)s_xl_hot_cold_refused);
	fprintf(stderr, "[JIT-XLFH-SELFTEST] fast_tight armed=%d sites=%llu tlb_hoisted=%llu wrap_absorbed=%llu\n",
	        s_xl_fast_tight, (unsigned long long)s_xl_fast_tight_sites,
	        (unsigned long long)s_xl_fast_tight_tlb_hoisted,
	        (unsigned long long)s_xl_fast_tight_wrap_absorbed);
	if (wp3_fixture) {
		fprintf(stderr, "[JIT-WP3-ARENA-SELFTEST] checks=%u failures=%u\n", wp3_checks, wp3_failures);
		if (wp3_checks < 16 || wp3_failures || wp3_diff_checks != 16 || wp3_diff_failures || !canonical_ok) return false;
	}
	return n_fail == 0 && n_pass == n_cases && mh_ok;
}
