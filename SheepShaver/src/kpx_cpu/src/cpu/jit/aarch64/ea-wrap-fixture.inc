/* #3730: 32-bit guest EA wrap past 2^32 (0x100000000), private NS_TEST_JIT_EA_WRAP fixture
 * (no guest OS, ROM, or disk media).
 *
 * Maps host backing at NATMEM_OFFSET + 0x0 (lo_host) and NATMEM_OFFSET + (2^32 - hpg)
 * (hi_host), plus a PROT_NONE guard wall at NATMEM_OFFSET + 0x100000000 (the exact host
 * fault address FAR_EL1=0x400100000000 observed in #3730). Also binds discontiguous
 * test_ram frames F_hi / poison / F_lo through ns_xlate_jit_test_data to exercise:
 *   - flat        (XLATE=0): D-form/X-form/update/byte-rev/FP/lwarx/stwcx./lmw/stmw/lswi/stswi/lq/seq/cr0
 *   - xlate-ap    (XLATE=1, DR=1, aperture KEEP on both 0xfffff000 and 0x00000000; fast_hit=0 & 1)
 *   - xlate-paged (XLATE=1, DR=1, 0xfffff000->F_hi, 0x00000000->F_lo separated by poison page)
 *   - xlate-mixed (XLATE=1, DR=1, hi=KEEP/lo=F_lo and hi=F_hi/lo=KEEP)
 *   - vm-shadow   (ns_m18_vm_shadow_active_flag=1 at arena PC 0x68000000 for scalar + lq EA+8 bit-32 wrap)
 *   - s1-low      (ns_s1_jit_mode=1 low-memory <0x00c00000 split across NATMEM/NATMEM_EMU)
 *   - interp-flat (cpu->jit_interp_one under XLATE=0 across 2^32 wrap)
 */
#include <sys/mman.h>
#include <unistd.h>

static struct EaWrapFxState {
	uint8_t *host_lo;
	uint8_t *host_hi;
	uint8_t *frame_hi;
	uint8_t *frame_lo;
	uint32_t hi_page;
	uint32_t lo_page;
	int mode; /* 0=unused, 1=aperture, 2=paged, 3=mixed_hi_keep, 4=mixed_lo_keep */
	const uint32_t *msr_ptr;
} s_ea_wrap_fx = {};

static guest_xlate_status_t ea_wrap_fx_data(uint32_t ea, uint32_t width, bool /*store*/,
                                            uint32_t msr, uint8_t **host)
{
	if (!(msr & 0x10u))
		return GUEST_XLATE_APERTURE;
	const uint32_t page = ea & 0xfffff000u;
	if (width > 1u && (ea & 0xfffu) + width > 0x1000u) {
		/* Non-aperture straddles must split rather than overflow past frame_hi. */
		const bool hi_ap = (s_ea_wrap_fx.mode == 1 || s_ea_wrap_fx.mode == 3);
		const bool lo_ap = (s_ea_wrap_fx.mode == 1 || s_ea_wrap_fx.mode == 4);
		if (!(page == s_ea_wrap_fx.hi_page && hi_ap && lo_ap))
			return GUEST_XLATE_STRADDLE;
	}
	if (page == s_ea_wrap_fx.hi_page) {
		if (s_ea_wrap_fx.mode == 1 || s_ea_wrap_fx.mode == 3) {
			if (host) *host = nullptr;
			return GUEST_XLATE_APERTURE;
		}
		if (host) *host = s_ea_wrap_fx.frame_hi + (ea & 0xfffu);
		return GUEST_XLATE_OK;
	}
	if (page == s_ea_wrap_fx.lo_page) {
		if (s_ea_wrap_fx.mode == 1 || s_ea_wrap_fx.mode == 4) {
			if (host) *host = nullptr;
			return GUEST_XLATE_APERTURE;
		}
		if (host) *host = s_ea_wrap_fx.frame_lo + (ea & 0xfffu);
		return GUEST_XLATE_OK;
	}
	return GUEST_XLATE_APERTURE;
}

bool ppc_jit_aarch64_test_ea_wrap(uint8_t *ram, size_t size, powerpc_registers *regs,
                                  void (*interp_one)(void *ctx, uint32_t op, uint32_t pc),
                                  void *interp_ctx)
{ JitCompilerState jit{};
	const char *env = getenv("NS_TEST_JIT_EA_WRAP");
	if (!env || !*env)
		return false;
	const bool list_only = (strcmp(env, "list") == 0);
	const bool run_all = (strcmp(env, "1") == 0 || strcmp(env, "all") == 0);

	const uint32_t base = jit_ram_guest_base(ram);
	if (size < 0x00400000u) {
		fprintf(stderr, "[JIT-EA-WRAP] FAIL reason=ram_too_small\n");
		return false;
	}
	const long pgl = sysconf(_SC_PAGESIZE);
	if (pgl <= 0 || (pgl & (pgl - 1)) != 0 || (uint64_t)pgl > 0x01000000ULL) {
		fprintf(stderr, "[JIT-EA-WRAP] FAIL reason=bad_pagesize pagesize=%ld\n", pgl);
		return false;
	}
	const size_t hpg = (size_t)pgl;
	const size_t guard_sz = hpg < 0x10000u ? 0x10000u : hpg;
	uint8_t *const host_of = ram - base;
	uint8_t *const emu_of = host_of + 0x000200000000ULL;
	const uint32_t AB = 0x68000000u;
	void *const want_lo = (void *)host_of;
	void *const want_hi = (void *)(host_of + (0x100000000ULL - hpg));
	void *const want_guard = (void *)(host_of + 0x100000000ULL);
	void *const want_arena = (void *)(host_of + AB);
	void *const want_emu_lo = (void *)emu_of;
	void *const want_emu_hi = (void *)(emu_of + (0x100000000ULL - hpg));
	void *const want_emu_guard = (void *)(emu_of + 0x100000000ULL);

	void *map_lo = MAP_FAILED, *map_hi = MAP_FAILED, *map_guard = MAP_FAILED;
	void *map_arena = MAP_FAILED, *map_emu_lo = MAP_FAILED, *map_emu_hi = MAP_FAILED, *map_emu_guard = MAP_FAILED;
	auto cleanup_maps = [&]() {
		if (map_lo != MAP_FAILED) munmap(map_lo, hpg);
		if (map_hi != MAP_FAILED) munmap(map_hi, hpg);
		if (map_guard != MAP_FAILED) munmap(map_guard, guard_sz);
		if (map_arena != MAP_FAILED) munmap(map_arena, hpg);
		if (map_emu_lo != MAP_FAILED) munmap(map_emu_lo, hpg);
		if (map_emu_hi != MAP_FAILED) munmap(map_emu_hi, hpg);
		if (map_emu_guard != MAP_FAILED) munmap(map_emu_guard, guard_sz);
	};
	if (!list_only) {
		map_lo = mmap(want_lo, hpg, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
		map_hi = mmap(want_hi, hpg, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
		map_guard = mmap(want_guard, guard_sz, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
		map_arena = mmap(want_arena, hpg, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
		map_emu_lo = mmap(want_emu_lo, hpg, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
		map_emu_hi = mmap(want_emu_hi, hpg, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
		map_emu_guard = mmap(want_emu_guard, guard_sz, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
		if (map_lo != want_lo || map_hi != want_hi || map_guard != want_guard ||
		    map_arena != want_arena || map_emu_lo != want_emu_lo ||
		    map_emu_hi != want_emu_hi || map_emu_guard != want_emu_guard) {
			fprintf(stderr,
			        "[JIT-EA-WRAP] FAIL reason=mmap_hint lo=%p(want=%p) hi=%p(want=%p) guard=%p(want=%p) "
			        "arena=%p(want=%p) emu_lo=%p(want=%p) emu_hi=%p(want=%p) emu_guard=%p(want=%p)\n",
			        map_lo, want_lo, map_hi, want_hi, map_guard, want_guard,
			        map_arena, want_arena, map_emu_lo, want_emu_lo, map_emu_hi, want_emu_hi,
			        map_emu_guard, want_emu_guard);
			cleanup_maps();
			return false;
		}
		/* Allow arena blocks (0x68000000) to compile emit_shadow_base natively under vm_shadow=1
		 * before first call to jit_arena_postpublish_enabled() caches its static latch. */
		setenv("NS_JIT_ARENA_POSTPUBLISH", "0", 1);
	}

	const uint32_t CODE = base + 0x00100000u;
	const uint32_t CODE_ARENA = AB;
	uint8_t *const arena_code = (uint8_t *)map_arena;
	uint8_t *const frame_hi = ram + 0x00200000u;
	uint8_t *const frame_poison = ram + 0x00201000u;
	uint8_t *const frame_lo = ram + 0x00202000u;
	uint8_t *const flat_hi_page = host_of + 0xfffff000u;
	uint8_t *const flat_lo_page = host_of + 0x00000000u;
	uint8_t *const emu_hi_page = emu_of + 0xfffff000u;
	uint8_t *const emu_lo_page = emu_of + 0x00000000u;

	s_ea_wrap_fx.host_lo = flat_lo_page;
	s_ea_wrap_fx.host_hi = flat_hi_page;
	s_ea_wrap_fx.frame_hi = frame_hi;
	s_ea_wrap_fx.frame_lo = frame_lo;
	s_ea_wrap_fx.hi_page = 0xfffff000u;
	s_ea_wrap_fx.lo_page = 0x00000000u;

	uint32_t *const raw = (uint32_t *)(void *)regs;
	s_ea_wrap_fx.msr_ptr = &raw[PPCR_MSR / 4];

	const uint32_t old_armed = ns_xlate_armed;
	const int old_fast_hit = s_xl_fast_hit;
	const int old_multi_fast = s_xl_multi_fast;
	const int old_seq_coalesce = s_xl_seq_coalesce;
	auto *const old_td = ns_xlate_jit_test_data;
	const uint32_t old_shadow_flag = ns_m18_vm_shadow_active_flag;
	const NsVmShadowActiveGeometry old_shadow_geo = ns_m18_vm_shadow_geometry;
	const uint64_t old_emu_base = ns_m18_natmem_emu_base;
	const uint32_t old_s1_mode = ns_s1_jit_mode;
	const int old_sjp = s_shadow_jit_probe;
	const uint32_t old_sjp_ea = ns_m18_shadow_jit_probe_ea;

	auto restore_globals = [&]() {
		ns_xlate_armed = old_armed;
		s_xl_fast_hit = old_fast_hit;
		s_xl_multi_fast = old_multi_fast;
		s_xl_seq_coalesce = old_seq_coalesce;
		ns_xlate_jit_test_data = old_td;
		ns_m18_vm_shadow_active_flag = old_shadow_flag;
		ns_m18_vm_shadow_geometry = old_shadow_geo;
		ns_m18_natmem_emu_base = old_emu_base;
		ns_s1_jit_mode = old_s1_mode;
		s_shadow_jit_probe = old_sjp;
		ns_m18_shadow_jit_probe_ea = old_sjp_ea;
		memset(&ns_xlate_jit_tlb, 0, sizeof(ns_xlate_jit_tlb));
		ns_xlate_jit_tlb_clear_meta();
		s_ea_wrap_fx.mode = 0;
		s_ea_wrap_fx.msr_ptr = nullptr;
	};

	auto D = [](uint32_t op, uint32_t rt, uint32_t ra, int16_t disp) -> uint32_t {
		return ((op & 0x3fu) << 26) | ((rt & 0x1fu) << 21) | ((ra & 0x1fu) << 16) |
		       ((uint32_t)(uint16_t)disp);
	};
	auto X = [](uint32_t op, uint32_t rt, uint32_t ra, uint32_t rb, uint32_t xo) -> uint32_t {
		return ((op & 0x3fu) << 26) | ((rt & 0x1fu) << 21) | ((ra & 0x1fu) << 16) |
		       ((rb & 0x1fu) << 11) | ((xo & 0x3ffu) << 1);
	};
	auto put_insn = [&](uint32_t at, uint32_t w) {
		uint8_t *p = (at >= AB && at < AB + hpg) ? arena_code + (at - AB) : ram + (at - base);
		p[0] = (uint8_t)(w >> 24);
		p[1] = (uint8_t)(w >> 16);
		p[2] = (uint8_t)(w >> 8);
		p[3] = (uint8_t)w;
	};

	auto clear_tlb = [&]() {
		memset(&ns_xlate_jit_tlb, 0, sizeof(ns_xlate_jit_tlb));
		ns_xlate_jit_tlb_clear_meta();
	};
	auto seed_backing = [&](bool clear_stores) {
		memset(frame_poison, 0xdd, 4096);
		/* Fill high page [0xfffff000..0xffffffff] and low page [0x00000000..0x00000fff]
		 * with recognizable per-byte patterns across 0xfffffff0..0x0000001f. Distinct emu
		 * seeds detect wrong-base reads/writes across NATMEM vs NATMEM_EMU boundaries. */
		auto fill_region = [&](uint8_t *hi_p, uint8_t *lo_p, uint8_t hi_base, uint8_t lo_base) {
			memset(hi_p, 0x55, 4096);
			memset(lo_p, 0x66, 4096);
			if (!clear_stores) {
				for (uint32_t o = 0xfd0u; o < 0x1000u; ++o)
					hi_p[o] = (uint8_t)(hi_base + (o - 0xfd0u));
				for (uint32_t o = 0; o < 0x30u; ++o)
					lo_p[o] = (uint8_t)(lo_base + o);
			}
		};
		fill_region(flat_hi_page, flat_lo_page, 0xa0u, 0x30u);
		fill_region(frame_hi, frame_lo, 0xa0u, 0x30u);
		fill_region(emu_hi_page, emu_lo_page, 0xb0u, 0x80u);
	};

	auto active_hi_page = [&](int xlate_mode, int vm_shadow) -> uint8_t * {
		if (vm_shadow == 1 || vm_shadow == 2) return emu_hi_page;
		if (vm_shadow == 3) return flat_hi_page;
		return (xlate_mode == 2 || xlate_mode == 4) ? frame_hi : flat_hi_page;
	};
	auto active_lo_page = [&](int xlate_mode, int vm_shadow) -> uint8_t * {
		if (vm_shadow == 1 || vm_shadow == 2 || vm_shadow == 3) return emu_lo_page;
		return (xlate_mode == 2 || xlate_mode == 3) ? frame_lo : flat_lo_page;
	};
	auto guest_ptr_for = [&](uint32_t ea, int xlate_mode, int vm_shadow) -> uint8_t * {
		const uint32_t page = ea & 0xfffff000u;
		const uint32_t off = ea & 0xfffu;
		return (page == 0xfffff000u ? active_hi_page(xlate_mode, vm_shadow)
		                            : active_lo_page(xlate_mode, vm_shadow)) + off;
	};

	auto write_be_n = [&](uint32_t ea, uint32_t n, uint64_t v, int xlate_mode, int vm_shadow) {
		for (uint32_t i = 0; i < n; ++i)
			*guest_ptr_for((uint32_t)(ea + i), xlate_mode, vm_shadow) =
				(uint8_t)((v >> ((n - 1u - i) * 8u)) & 0xffu);
	};
	auto check_neighbors = [&](uint32_t ea, uint32_t width, int xlate_mode, int vm_shadow,
	                           uint8_t *hi_exp, uint8_t *lo_exp, const char *name) -> bool {
		/* Apply same byte updates to shadow reference copies, then byte-compare full pages. */
		(void)ea; (void)width;
		uint8_t *hi_act = active_hi_page(xlate_mode, vm_shadow);
		uint8_t *lo_act = active_lo_page(xlate_mode, vm_shadow);
		if (memcmp(hi_act, hi_exp, 4096) != 0) {
			fprintf(stderr, "[JIT-EA-WRAP] FAIL case=%s reason=hi_page_corrupt\n", name);
			return false;
		}
		if (memcmp(lo_act, lo_exp, 4096) != 0) {
			fprintf(stderr, "[JIT-EA-WRAP] FAIL case=%s reason=lo_page_corrupt\n", name);
			return false;
		}
		if (vm_shadow == 3) {
			/* Verify S1 low-memory (<0x00c00000, DR=1) did NOT touch flat NATMEM low page. */
			uint8_t s1_untouched_lo[4096];
			memset(s1_untouched_lo, 0x66, 4096);
			for (uint32_t o = 0; o < 0x30u; ++o)
				s1_untouched_lo[o] = (uint8_t)(0x30u + o);
			if (memcmp(flat_lo_page, s1_untouched_lo, 4096) != 0) {
				fprintf(stderr, "[JIT-EA-WRAP] FAIL case=%s reason=s1_wrote_natmem_lo\n", name);
				return false;
			}
		}
		for (size_t i = 0; i < 4096; ++i) {
			if (frame_poison[i] != 0xdd) {
				fprintf(stderr, "[JIT-EA-WRAP] FAIL case=%s reason=poison_page_touched off=%zu\n", name, i);
				return false;
			}
		}
		return true;
	};

	auto seed_regs = [&]() {
		memset(raw, 0, PPCR_SPCFLAGS);
		memset((uint8_t *)raw + PPCR_RESERVE_VALID, 0, PPCR_VSCR - PPCR_RESERVE_VALID + 4u);
		for (uint32_t i = 0; i < 32; ++i)
			raw[PPCR_GPR(i) / 4] = 0x10203040u ^ (i * 0x01010101u);
		for (uint32_t i = 0; i < 32; ++i) {
			uint64_t fv = UINT64_C(0x3ff0000000000000) + ((uint64_t)i << 32) + i;
			raw[PPCR_FPR(i) / 4] = (uint32_t)fv;
			raw[PPCR_FPR(i) / 4 + 1] = (uint32_t)(fv >> 32);
		}
		for (uint32_t i = 0; i < 32 * 4; ++i)
			raw[PPCR_VR(0) / 4 + i] = 0xa5a50000u + i;
		raw[PPCR_CR / 4] = 0x2468ace0u;
		raw[PPCR_LR / 4] = 0x12345678u;
		raw[PPCR_CTR / 4] = 0x9abcdef0u;
		raw[PPCR_XER / 4] = 0;
		raw[PPCR_PC / 4] = CODE;
		raw[PPCR_MSR / 4] = 0x00000030u; /* DR=1, IR=1 */
		raw[PPCR_RESERVE_VALID / 4] = 0;
		raw[PPCR_RESERVE_ADDR / 4] = 0;
	};

	struct SetupCfg {
		const char *name;
		uint32_t op0;
		uint32_t op1;     /* 0 = single insn; nonzero = 2nd insn (or cmpw before op0 for cr0) */
		uint32_t kind;    /* 0=normal, 1=cmpw+op0+beq, 2=seq2, 3=interp_only */
		uint32_t ea;      /* nominal start EA */
		uint32_t r3_val;
		uint32_t r4_val;
		uint32_t r5_val;
		uint32_t r6_val;
		uint32_t r7_val;
		uint64_t f1_val;
		uint32_t f32_bits;
		int xlate_mode;   /* 0=flat, 1=aperture, 2=paged, 3=mixed_hi_keep, 4=mixed_lo_keep */
		int fast_hit;
		int multi_fast;
		int seq_coalesce;
		int warm_tlb;
		int vm_shadow;    /* 0=off, 1=arena+shadow_out+probe, 2=arena+shadow_lo+probe, 3=s1_low */
	};

	/* Reference oracle executes exact PowerPC big-endian byte wrap semantics on
	 * a copy of registers + pages, independent of both JIT and interpreter codegen. */
	auto run_case = [&](const SetupCfg &c) -> bool {
		if (list_only) {
			fprintf(stderr, "[JIT-EA-WRAP] case=%s\n", c.name);
			return true;
		}
		if (!run_all && strcmp(env, c.name) != 0)
			return true;

		fprintf(stderr, "[JIT-EA-WRAP] RUNNING case=%s\n", c.name);
		fflush(stderr);

		seed_backing(false);
		clear_tlb();
		ns_xlate_armed = c.xlate_mode ? 1u : 0u;
		s_xl_fast_hit = c.fast_hit;
		s_xl_multi_fast = c.multi_fast;
		s_xl_seq_coalesce = c.seq_coalesce;
		s_ea_wrap_fx.mode = c.xlate_mode;
		ns_xlate_jit_test_data = c.xlate_mode ? ea_wrap_fx_data : nullptr;
		ns_m18_natmem_emu_base = (c.vm_shadow != 0) ? (uint64_t)(uintptr_t)emu_of : 0ULL;
		ns_s1_jit_mode = (c.vm_shadow == 3) ? 1u : 0u;
		ns_m18_vm_shadow_active_flag = (c.vm_shadow == 1 || c.vm_shadow == 2) ? 1u : 0u;
		if (c.vm_shadow == 1) {
			ns_m18_vm_shadow_geometry = {
				0x20000000u, 0x21000000u, 0x1000u, 0x21001000u,
				NS_VM_SHADOW_ACTIVE_HOST_ALIAS, 0, 0
			};
			s_shadow_jit_probe = 1;
			ns_m18_shadow_jit_probe_ea = 0xdeadbeefu;
		} else if (c.vm_shadow == 2) {
			ns_m18_vm_shadow_geometry = {
				0x00000000u, 0x00000000u, 0x1000u, 0x00001000u,
				NS_VM_SHADOW_ACTIVE_HOST_ALIAS, 0, 0
			};
			s_shadow_jit_probe = 1;
			ns_m18_shadow_jit_probe_ea = 0xdeadbeefu;
		} else {
			ns_m18_vm_shadow_geometry = old_shadow_geo;
			s_shadow_jit_probe = 0;
		}

		if (c.xlate_mode && c.warm_tlb) {
			if (c.xlate_mode == 1) {
				ns_xlate_jit_tlb_put(0u, 0xfffff000u, 0x30u, 0);
				ns_xlate_jit_tlb_put(1u, 0xfffff000u, 0x30u, 0);
				ns_xlate_jit_tlb_put(0u, 0x00000000u, 0x30u, 0);
				ns_xlate_jit_tlb_put(1u, 0x00000000u, 0x30u, 0);
			} else if (c.xlate_mode == 2) {
				ns_xlate_jit_tlb_put(0u, 0xfffff000u, 0x30u, (uint64_t)(uintptr_t)frame_hi - 0xfffff000u);
				ns_xlate_jit_tlb_put(1u, 0xfffff000u, 0x30u, (uint64_t)(uintptr_t)frame_hi - 0xfffff000u);
				ns_xlate_jit_tlb_put(0u, 0x00000000u, 0x30u, (uint64_t)(uintptr_t)frame_lo - 0x00000000u);
				ns_xlate_jit_tlb_put(1u, 0x00000000u, 0x30u, (uint64_t)(uintptr_t)frame_lo - 0x00000000u);
			}
		}

		/* Special sentinel for lha negative/positive sign-extend & lfs/lfd float load */
		if (c.f32_bits != 0) {
			write_be_n(c.ea, 4, c.f32_bits, c.xlate_mode, c.vm_shadow);
		}
		if (!strcmp(c.name, "flat_lha_neg_wrap") || !strcmp(c.name, "xl_paged_lha_neg_wrap") ||
		    !strcmp(c.name, "interp_flat_lha_neg_wrap")) {
			write_be_n(c.ea, 2, 0x8001u, c.xlate_mode, c.vm_shadow);
		} else if (!strcmp(c.name, "flat_lha_pos_wrap")) {
			write_be_n(c.ea, 2, 0x7fffu, c.xlate_mode, c.vm_shadow);
		} else if (!strcmp(c.name, "flat_lfd_wrap") || !strcmp(c.name, "xl_ap_lfd_wrap") ||
		           !strcmp(c.name, "xl_paged_lfd_wrap") || !strcmp(c.name, "vm_shadow_lfd_wrap")) {
			write_be_n(c.ea, 8, UINT64_C(0x400921fb54442d18), c.xlate_mode, c.vm_shadow);
		}

		seed_regs();
		const uint32_t cur_code = (c.vm_shadow == 1 || c.vm_shadow == 2) ? CODE_ARENA : CODE;
		raw[PPCR_PC / 4] = cur_code;
		raw[PPCR_GPR(0) / 4] = 0x0badf00du;
		raw[PPCR_GPR(3) / 4] = c.r3_val;
		raw[PPCR_GPR(4) / 4] = c.r4_val;
		raw[PPCR_GPR(5) / 4] = c.r5_val;
		raw[PPCR_GPR(6) / 4] = c.r6_val;
		raw[PPCR_GPR(7) / 4] = c.r7_val;
		raw[PPCR_GPR(28) / 4] = 0x28282801u;
		raw[PPCR_GPR(29) / 4] = 0x29292902u;
		raw[PPCR_GPR(30) / 4] = 0x30303003u;
		raw[PPCR_GPR(31) / 4] = 0x31313104u;
		raw[PPCR_FPR(1) / 4] = (uint32_t)c.f1_val;
		raw[PPCR_FPR(1) / 4 + 1] = (uint32_t)(c.f1_val >> 32);
		if ((c.op0 >> 26) == 31u && ((c.op0 >> 1) & 0x3ffu) == 150u) {
			/* stwcx. requires matching reservation */
			raw[PPCR_RESERVE_VALID / 4] = 1u;
			raw[PPCR_RESERVE_ADDR / 4] = c.ea;
		}
		if ((c.op0 >> 26) == 31u && (((c.op0 >> 1) & 0x3ffu) == 533u || ((c.op0 >> 1) & 0x3ffu) == 661u)) {
			/* lswx/stswx wrap cases transfer 8 bytes across 0xfffffffd..0x00000004 */
			raw[PPCR_XER / 4] = 8u << 24;
		}
		if (c.xlate_mode == 0 && c.vm_shadow == 0)
			raw[PPCR_MSR / 4] = 0x00000000u;

		/* Compute reference hi/lo pages BEFORE running DUT */
		uint8_t hi_ref[4096], lo_ref[4096];
		memcpy(hi_ref, active_hi_page(c.xlate_mode, c.vm_shadow), 4096);
		memcpy(lo_ref, active_lo_page(c.xlate_mode, c.vm_shadow), 4096);

		uint32_t insns[4] = {};
		uint32_t n_insns = 0;
		if (c.kind == 1) {
			insns[0] = X(31, 0, 6, 7, 0);        /* cmpw cr0, r6, r7 */
			insns[1] = c.op0;
			insns[2] = 0x41820040u;              /* beq +0x40 */
			insns[3] = 0x48000100u;              /* b +0x100 */
			n_insns = 4;
		} else if (c.kind == 2) {
			insns[0] = c.op0;
			insns[1] = c.op1;
			insns[2] = 0x48000100u;
			n_insns = 3;
		} else {
			insns[0] = c.op0;
			insns[1] = 0x48000100u;
			n_insns = 2;
		}
		for (uint32_t i = 0; i < n_insns; ++i)
			put_insn(cur_code + i * 4u, insns[i]);

		/* Compute oracle expectation on a copy of initial registers & bytes */
		constexpr uint32_t kRegWords = (PPCR_VSCR + 4u) / 4u;
		uint32_t exp_raw[kRegWords];
		memcpy(exp_raw, raw, sizeof(exp_raw));
		auto ref_byte = [&](uint32_t addr) -> uint8_t * {
			return ((addr & 0xfffff000u) == 0xfffff000u) ? (hi_ref + (addr & 0xfffu))
			                                             : (lo_ref + (addr & 0xfffu));
		};
		auto ref_read_be = [&](uint32_t addr, uint32_t w) -> uint64_t {
			uint64_t v = 0;
			for (uint32_t i = 0; i < w; ++i) v = (v << 8) | *ref_byte((uint32_t)(addr + i));
			return v;
		};
		auto ref_read_le = [&](uint32_t addr, uint32_t w) -> uint32_t {
			uint32_t v = 0;
			for (uint32_t i = 0; i < w; ++i) v |= (uint32_t)(*ref_byte((uint32_t)(addr + i))) << (i * 8u);
			return v;
		};
		auto ref_write_be = [&](uint32_t addr, uint32_t w, uint64_t v) {
			for (uint32_t i = 0; i < w; ++i)
				*ref_byte((uint32_t)(addr + i)) = (uint8_t)((v >> ((w - 1u - i) * 8u)) & 0xffu);
		};
		auto ref_write_le = [&](uint32_t addr, uint32_t w, uint32_t v) {
			for (uint32_t i = 0; i < w; ++i)
				*ref_byte((uint32_t)(addr + i)) = (uint8_t)((v >> (i * 8u)) & 0xffu);
		};

		auto apply_oracle_op = [&](uint32_t op, uint32_t cur_pc, uint32_t &next_pc) {
			const uint32_t opc = op >> 26;
			const uint32_t rt = (op >> 21) & 0x1fu;
			const uint32_t ra = (op >> 16) & 0x1fu;
			const uint32_t rb = (op >> 11) & 0x1fu;
			const int32_t simm = (int32_t)(int16_t)(op & 0xffffu);
			uint32_t ea = (opc == 31u)
				? ((ra == 0 ? 0u : exp_raw[PPCR_GPR(ra) / 4]) + exp_raw[PPCR_GPR(rb) / 4])
				: ((ra == 0 ? 0u : exp_raw[PPCR_GPR(ra) / 4]) + (uint32_t)simm);
			if (opc == 32u || opc == 33u) { /* lwz / lwzu */
				exp_raw[PPCR_GPR(rt) / 4] = (uint32_t)ref_read_be(ea, 4);
				if (opc == 33u) exp_raw[PPCR_GPR(ra) / 4] = ea;
			} else if (opc == 36u || opc == 37u) { /* stw / stwu */
				ref_write_be(ea, 4, exp_raw[PPCR_GPR(rt) / 4]);
				if (opc == 37u) exp_raw[PPCR_GPR(ra) / 4] = ea;
			} else if (opc == 40u || opc == 41u) { /* lhz / lhzu */
				exp_raw[PPCR_GPR(rt) / 4] = (uint32_t)ref_read_be(ea, 2);
				if (opc == 41u) exp_raw[PPCR_GPR(ra) / 4] = ea;
			} else if (opc == 42u) { /* lha */
				exp_raw[PPCR_GPR(rt) / 4] = (uint32_t)(int32_t)(int16_t)ref_read_be(ea, 2);
			} else if (opc == 44u || opc == 45u) { /* sth / sthu */
				ref_write_be(ea, 2, exp_raw[PPCR_GPR(rt) / 4] & 0xffffu);
				if (opc == 45u) exp_raw[PPCR_GPR(ra) / 4] = ea;
			} else if (opc == 46u) { /* lmw */
				for (uint32_t r = rt; r < 32u; ++r, ea += 4u)
					exp_raw[PPCR_GPR(r) / 4] = (uint32_t)ref_read_be(ea, 4);
			} else if (opc == 47u) { /* stmw */
				for (uint32_t r = rt; r < 32u; ++r, ea += 4u)
					ref_write_be(ea, 4, exp_raw[PPCR_GPR(r) / 4]);
			} else if (opc == 48u || opc == 49u) { /* lfs / lfsu */
				const uint32_t u = (uint32_t)ref_read_be(ea, 4);
				float f; memcpy(&f, &u, 4);
				double d = (double)f;
				uint64_t du; memcpy(&du, &d, 8);
				exp_raw[PPCR_FPR(rt) / 4] = (uint32_t)du;
				exp_raw[PPCR_FPR(rt) / 4 + 1] = (uint32_t)(du >> 32);
				if (opc == 49u) exp_raw[PPCR_GPR(ra) / 4] = ea;
			} else if (opc == 50u || opc == 51u) { /* lfd / lfdu */
				const uint64_t du = ref_read_be(ea, 8);
				exp_raw[PPCR_FPR(rt) / 4] = (uint32_t)du;
				exp_raw[PPCR_FPR(rt) / 4 + 1] = (uint32_t)(du >> 32);
				if (opc == 51u) exp_raw[PPCR_GPR(ra) / 4] = ea;
			} else if (opc == 52u || opc == 53u) { /* stfs / stfsu */
				const uint64_t du = ((uint64_t)exp_raw[PPCR_FPR(rt) / 4 + 1] << 32) |
				                    exp_raw[PPCR_FPR(rt) / 4];
				double d; memcpy(&d, &du, 8);
				float f = (float)d;
				uint32_t u; memcpy(&u, &f, 4);
				ref_write_be(ea, 4, u);
				if (opc == 53u) exp_raw[PPCR_GPR(ra) / 4] = ea;
			} else if (opc == 54u || opc == 55u) { /* stfd / stfdu */
				const uint64_t du = ((uint64_t)exp_raw[PPCR_FPR(rt) / 4 + 1] << 32) |
				                    exp_raw[PPCR_FPR(rt) / 4];
				ref_write_be(ea, 8, du);
				if (opc == 55u) exp_raw[PPCR_GPR(ra) / 4] = ea;
			} else if (opc == 56u) { /* lq */
				const uint64_t hi64 = ref_read_be(ea, 8);
				const uint64_t lo64 = ref_read_be((uint32_t)(ea + 8u), 8);
				exp_raw[PPCR_GPR(rt) / 4] = (uint32_t)hi64;
				exp_raw[PPCR_GPR_HI(rt) / 4] = (uint32_t)(hi64 >> 32);
				exp_raw[PPCR_GPR(rt + 1u) / 4] = (uint32_t)lo64;
				exp_raw[PPCR_GPR_HI(rt + 1u) / 4] = (uint32_t)(lo64 >> 32);
			} else if (opc == 31u) {
				const uint32_t xo = (op >> 1) & 0x3ffu;
				if (xo == 0u) { /* cmpw cr0, rA, rB */
					const int32_t a = (int32_t)exp_raw[PPCR_GPR(ra) / 4];
					const int32_t b = (int32_t)exp_raw[PPCR_GPR(rb) / 4];
					const uint32_t cr0 = (a < b ? 8u : (a > b ? 4u : 2u)) |
					                     ((exp_raw[PPCR_XER / 4] & 0x80000000u) ? 1u : 0u);
					exp_raw[PPCR_CR / 4] = (exp_raw[PPCR_CR / 4] & 0x0fffffffu) | (cr0 << 28);
				} else if (xo == 23u || xo == 55u) { /* lwzx / lwzux */
					exp_raw[PPCR_GPR(rt) / 4] = (uint32_t)ref_read_be(ea, 4);
					if (xo == 55u) exp_raw[PPCR_GPR(ra) / 4] = ea;
				} else if (xo == 20u) { /* lwarx */
					exp_raw[PPCR_GPR(rt) / 4] = (uint32_t)ref_read_be(ea, 4);
					exp_raw[PPCR_RESERVE_VALID / 4] = 1u;
					exp_raw[PPCR_RESERVE_ADDR / 4] = ea;
				} else if (xo == 151u || xo == 183u) { /* stwx / stwux */
					ref_write_be(ea, 4, exp_raw[PPCR_GPR(rt) / 4]);
					if (xo == 183u) exp_raw[PPCR_GPR(ra) / 4] = ea;
				} else if (xo == 150u) { /* stwcx. */
					const bool hit = exp_raw[PPCR_RESERVE_VALID / 4] != 0 &&
					                 exp_raw[PPCR_RESERVE_ADDR / 4] == ea;
					if (hit) ref_write_be(ea, 4, exp_raw[PPCR_GPR(rt) / 4]);
					exp_raw[PPCR_RESERVE_VALID / 4] = 0;
					const uint32_t cr0 = (hit ? 2u : 0u) | ((exp_raw[PPCR_XER / 4] >> 31) & 1u);
					exp_raw[PPCR_CR / 4] = (exp_raw[PPCR_CR / 4] & 0x0fffffffu) | (cr0 << 28);
				} else if (xo == 534u) { /* lwbrx */
					exp_raw[PPCR_GPR(rt) / 4] = ref_read_le(ea, 4);
				} else if (xo == 662u) { /* stwbrx */
					ref_write_le(ea, 4, exp_raw[PPCR_GPR(rt) / 4]);
				} else if (xo == 279u) { /* lhzx */
					exp_raw[PPCR_GPR(rt) / 4] = (uint32_t)ref_read_be(ea, 2);
				} else if (xo == 343u) { /* lhax */
					exp_raw[PPCR_GPR(rt) / 4] = (uint32_t)(int32_t)(int16_t)ref_read_be(ea, 2);
				} else if (xo == 407u) { /* sthx */
					ref_write_be(ea, 2, exp_raw[PPCR_GPR(rt) / 4] & 0xffffu);
				} else if (xo == 790u) { /* lhbrx */
					exp_raw[PPCR_GPR(rt) / 4] = ref_read_le(ea, 2);
				} else if (xo == 918u) { /* sthbrx */
					ref_write_le(ea, 2, exp_raw[PPCR_GPR(rt) / 4] & 0xffffu);
				} else if (xo == 535u) { /* lfsx */
					const uint32_t u = (uint32_t)ref_read_be(ea, 4);
					float f; memcpy(&f, &u, 4);
					double d = (double)f;
					uint64_t du; memcpy(&du, &d, 8);
					exp_raw[PPCR_FPR(rt) / 4] = (uint32_t)du;
					exp_raw[PPCR_FPR(rt) / 4 + 1] = (uint32_t)(du >> 32);
				} else if (xo == 663u) { /* stfsx */
					const uint64_t du = ((uint64_t)exp_raw[PPCR_FPR(rt) / 4 + 1] << 32) |
					                    exp_raw[PPCR_FPR(rt) / 4];
					double d; memcpy(&d, &du, 8);
					float f = (float)d;
					uint32_t u; memcpy(&u, &f, 4);
					ref_write_be(ea, 4, u);
				} else if (xo == 599u) { /* lfdx */
					const uint64_t du = ref_read_be(ea, 8);
					exp_raw[PPCR_FPR(rt) / 4] = (uint32_t)du;
					exp_raw[PPCR_FPR(rt) / 4 + 1] = (uint32_t)(du >> 32);
				} else if (xo == 727u) { /* stfdx */
					const uint64_t du = ((uint64_t)exp_raw[PPCR_FPR(rt) / 4 + 1] << 32) |
					                    exp_raw[PPCR_FPR(rt) / 4];
					ref_write_be(ea, 8, du);
				} else if (xo == 597u || xo == 533u) { /* lswi / lswx */
					const uint32_t nb = (xo == 597u) ? ((rb == 0) ? 32u : rb)
					                                 : ((exp_raw[PPCR_XER / 4] >> 24) & 0x7fu);
					const uint32_t base_ea = ((ra == 0) ? 0u : exp_raw[PPCR_GPR(ra) / 4]) +
					                         ((xo == 533u) ? exp_raw[PPCR_GPR(rb) / 4] : 0u);
					uint32_t r = rt - 1u, i = 0;
					for (uint32_t k = 0; k < nb; ++k) {
						if (i == 0) { r = (r + 1u) & 31u; exp_raw[PPCR_GPR(r) / 4] = 0; }
						exp_raw[PPCR_GPR(r) / 4] |= (uint32_t)(*ref_byte((uint32_t)(base_ea + k))) << (24u - i);
						i = (i + 8u) & 24u;
					}
				} else if (xo == 725u || xo == 661u) { /* stswi / stswx */
					const uint32_t nb = (xo == 725u) ? ((rb == 0) ? 32u : rb)
					                                 : ((exp_raw[PPCR_XER / 4] >> 24) & 0x7fu);
					const uint32_t base_ea = ((ra == 0) ? 0u : exp_raw[PPCR_GPR(ra) / 4]) +
					                         ((xo == 661u) ? exp_raw[PPCR_GPR(rb) / 4] : 0u);
					uint32_t r = rt - 1u, i = 0;
					for (uint32_t k = 0; k < nb; ++k) {
						if (i == 0) r = (r + 1u) & 31u;
						*ref_byte((uint32_t)(base_ea + k)) =
							(uint8_t)((exp_raw[PPCR_GPR(r) / 4] >> (24u - i)) & 0xffu);
						i = (i + 8u) & 24u;
					}
				}
			}
			next_pc = cur_pc + 4u;
		};

		if (c.kind == 1) {
			uint32_t npc = cur_code;
			apply_oracle_op(insns[0], cur_code, npc);
			apply_oracle_op(insns[1], cur_code + 4u, npc);
			const bool eq = ((exp_raw[PPCR_CR / 4] >> 29) & 1u) != 0;
			exp_raw[PPCR_PC / 4] = eq
				? (cur_code + 8u + 0x40u)
				: (jit_same_page_ebb_enabled() ? (cur_code + 12u + 0x100u) : (cur_code + 12u));
		} else if (c.kind == 2) {
			uint32_t npc = cur_code;
			apply_oracle_op(insns[0], cur_code, npc);
			apply_oracle_op(insns[1], cur_code + 4u, npc);
			exp_raw[PPCR_PC / 4] = cur_code + 8u + 0x100u;
		} else {
			uint32_t npc = cur_code;
			apply_oracle_op(insns[0], cur_code, npc);
			const bool is_string_x = ((c.op0 >> 26) == 31u) &&
			                         ((((c.op0 >> 1) & 0x3ffu) == 533u) ||
			                          (((c.op0 >> 1) & 0x3ffu) == 661u));
			const bool is_xl_string_i = (c.xlate_mode != 0) && ((c.op0 >> 26) == 31u) &&
			                            ((((c.op0 >> 1) & 0x3ffu) == 597u) ||
			                             (((c.op0 >> 1) & 0x3ffu) == 725u));
			/* lswx/stswx (always) and XLATE DR=1 straddling lswi/stswi take slow_exit
			 * (emit_inline_interp_call), returning at cur_code + 4. */
			exp_raw[PPCR_PC / 4] = (is_string_x || is_xl_string_i)
				? (cur_code + 4u) : (cur_code + 4u + 0x100u);
		}

		const bool is_xl_string_i = (c.xlate_mode != 0) && ((c.op0 >> 26) == 31u) &&
		                            ((((c.op0 >> 1) & 0x3ffu) == 597u) ||
		                             (((c.op0 >> 1) & 0x3ffu) == 725u));
		uint8_t paged_hi_snap[4096], paged_lo_snap[4096];
		if (is_xl_string_i && c.xlate_mode == 2) {
			memcpy(paged_hi_snap, frame_hi, 4096);
			memcpy(paged_lo_snap, frame_lo, 4096);
		}

		if (c.kind == 3) {
			if (!interp_one) {
				fprintf(stderr, "[JIT-EA-WRAP] FAIL case=%s reason=missing_interp_cb\n", c.name);
				return false;
			}
			interp_one(interp_ctx, c.op0, cur_code);
			exp_raw[PPCR_PC / 4] = cur_code + 4u;
		} else {
			ppc_jit_aarch64_flush();
			ppc_jit_block b = {};
			if (c.xlate_mode)
				ppc_jit_aarch64_xlate_prepare(cur_code, (cur_code & 0xfffff000u) | 1u,
				                              ram + ((cur_code & 0xfffff000u) - base));
			const bool compiled = ppc_jit_aarch64_compile(cur_code, ram, size, &b) && b.code;
			if (c.xlate_mode)
				ppc_jit_aarch64_xlate_done(cur_code, (cur_code & 0xfffff000u) | 1u);
			if (!compiled) {
				fprintf(stderr, "[JIT-EA-WRAP] FAIL case=%s reason=compile_failed\n", c.name);
				return false;
			}
			/* Disarm ns_xlate_armed AFTER compile for XLATE straddling lswi/stswi
			 * so the interpreter retry completes on flat host backing (this fixture
			 * has no real guest HTAB; real paged-HTAB lswi/stswi straddles are tested
			 * in xlate-straddle-fixture.inc). */
			if (is_xl_string_i)
				ns_xlate_armed = 0u;
			ppc_jit_invoke((ppc_jit_entry_fn)(void *)b.code, regs);
			if (is_xl_string_i)
				ns_xlate_armed = 1u;
		}

		if (is_xl_string_i && c.xlate_mode == 2) {
			/* Upfront DR=1 straddle slow-exit must exit at cur_code + 4 before
			 * mutating translated frame_hi / frame_lo. */
			const bool ok_str = (raw[PPCR_PC / 4] == cur_code + 4u) &&
			                    (memcmp(frame_hi, paged_hi_snap, 4096) == 0) &&
			                    (memcmp(frame_lo, paged_lo_snap, 4096) == 0);
			if (!ok_str) {
				fprintf(stderr, "[JIT-EA-WRAP] FAIL case=%s reason=xl_swi_slow_exit pc=%08x(exp=%08x)\n",
				        c.name, raw[PPCR_PC / 4], cur_code + 4u);
				return false;
			}
			fprintf(stderr, "[JIT-EA-WRAP] PASS case=%s\n", c.name);
			return true;
		}

		bool ok = true;
		for (uint32_t i = 0; i < 32; ++i) {
			if (raw[PPCR_GPR(i) / 4] != exp_raw[PPCR_GPR(i) / 4]) {
				fprintf(stderr, "[JIT-EA-WRAP] FAIL case=%s reason=gpr_mismatch r%u got=%08x exp=%08x\n",
				        c.name, i, raw[PPCR_GPR(i) / 4], exp_raw[PPCR_GPR(i) / 4]);
				ok = false;
				break;
			}
			if ((c.op0 >> 26) == 56u && raw[PPCR_GPR_HI(i) / 4] != exp_raw[PPCR_GPR_HI(i) / 4]) {
				fprintf(stderr, "[JIT-EA-WRAP] FAIL case=%s reason=gpr_hi_mismatch r%u got=%08x exp=%08x\n",
				        c.name, i, raw[PPCR_GPR_HI(i) / 4], exp_raw[PPCR_GPR_HI(i) / 4]);
				ok = false;
				break;
			}
		}
		if (ok) {
			for (uint32_t i = 0; i < 32; ++i) {
				if (raw[PPCR_FPR(i) / 4] != exp_raw[PPCR_FPR(i) / 4] ||
				    raw[PPCR_FPR(i) / 4 + 1] != exp_raw[PPCR_FPR(i) / 4 + 1]) {
					fprintf(stderr, "[JIT-EA-WRAP] FAIL case=%s reason=fpr_mismatch f%u got=%08x%08x exp=%08x%08x\n",
					        c.name, i, raw[PPCR_FPR(i) / 4], raw[PPCR_FPR(i) / 4 + 1],
					        exp_raw[PPCR_FPR(i) / 4], exp_raw[PPCR_FPR(i) / 4 + 1]);
					ok = false;
					break;
				}
			}
		}
		if (ok) {
			for (uint32_t i = 0; i < 32 * 4; ++i) {
				if (raw[PPCR_VR(0) / 4 + i] != exp_raw[PPCR_VR(0) / 4 + i]) {
					fprintf(stderr, "[JIT-EA-WRAP] FAIL case=%s reason=vr_mismatch word=%u\n", c.name, i);
					ok = false;
					break;
				}
			}
		}
		if (ok && (raw[PPCR_CR / 4] != exp_raw[PPCR_CR / 4] ||
		           raw[PPCR_PC / 4] != exp_raw[PPCR_PC / 4] ||
		           raw[PPCR_LR / 4] != exp_raw[PPCR_LR / 4] ||
		           raw[PPCR_CTR / 4] != exp_raw[PPCR_CTR / 4])) {
			fprintf(stderr,
			        "[JIT-EA-WRAP] FAIL case=%s reason=ctrl_mismatch cr=%08x(exp=%08x) pc=%08x(exp=%08x) lr=%08x(exp=%08x)\n",
			        c.name, raw[PPCR_CR / 4], exp_raw[PPCR_CR / 4], raw[PPCR_PC / 4], exp_raw[PPCR_PC / 4],
			        raw[PPCR_LR / 4], exp_raw[PPCR_LR / 4]);
			ok = false;
		}
		if (ok && ((c.op0 >> 26) == 31u && (((c.op0 >> 1) & 0x3ffu) == 20u || ((c.op0 >> 1) & 0x3ffu) == 150u))) {
			if (raw[PPCR_RESERVE_VALID / 4] != exp_raw[PPCR_RESERVE_VALID / 4] ||
			    raw[PPCR_RESERVE_ADDR / 4] != exp_raw[PPCR_RESERVE_ADDR / 4]) {
				fprintf(stderr,
				        "[JIT-EA-WRAP] FAIL case=%s reason=reserve_mismatch valid=%u(exp=%u) addr=%08x(exp=%08x)\n",
				        c.name, raw[PPCR_RESERVE_VALID / 4], exp_raw[PPCR_RESERVE_VALID / 4],
				        raw[PPCR_RESERVE_ADDR / 4], exp_raw[PPCR_RESERVE_ADDR / 4]);
				ok = false;
			}
		}
		if (ok && !check_neighbors(c.ea, 4, c.xlate_mode, c.vm_shadow, hi_ref, lo_ref, c.name))
			ok = false;
		if (ok && c.vm_shadow == 1 && ns_m18_shadow_jit_probe_ea != 0xdeadbeefu) {
			fprintf(stderr, "[JIT-EA-WRAP] FAIL case=%s reason=shadow_bit32_false_hit got=%08x\n",
			        c.name, ns_m18_shadow_jit_probe_ea);
			ok = false;
		}
		if (ok && !strcmp(c.name, "vm_shadow_lq_hit_wrap") && ns_m18_shadow_jit_probe_ea != 0x00000000u) {
			fprintf(stderr, "[JIT-EA-WRAP] FAIL case=%s reason=shadow_probe_miss got=%08x\n",
			        c.name, ns_m18_shadow_jit_probe_ea);
			ok = false;
		}

		if (ok)
			fprintf(stderr, "[JIT-EA-WRAP] PASS case=%s\n", c.name);
		return ok;
	};

	static constexpr uint64_t kPi = UINT64_C(0x400921fb54442d18);
	const SetupCfg cases[] = {
		/* Exact #3730 shape first (0xfffffffe lwz via disp=0, disp=-4, disp=2, and aperture/flat). */
		{ "xl_ap_lwz_exact_3730", D(32, 3, 4, 0), 0, 0, 0xfffffffeu, 2u, 0xfffffffeu, 0, 5u, 9u, kPi, 0, 1, 1, 0, 0, 0, 0 },
		{ "flat_lwz_wrap_neg2", D(32, 3, 4, 0), 0, 0, 0xfffffffeu, 2u, 0xfffffffeu, 0, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 0 },
		{ "flat_lwz_neg_disp", D(32, 3, 4, -4), 0, 0, 0xfffffffeu, 0x11223344u, 2u, 0, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 0 },
		{ "flat_lwz_pos_disp", D(32, 3, 4, 2), 0, 0, 0xfffffffeu, 0x11223344u, 0xfffffffcu, 0, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 0 },
		{ "flat_lwz_r0_neg_disp", D(32, 3, 0, -2), 0, 0, 0xfffffffeu, 0x11223344u, 0x12345678u, 0, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 0 },
		{ "flat_lwz_straddle_ffd", D(32, 3, 4, -3), 0, 0, 0xfffffffdu, 0, 0, 0, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 0 },
		{ "flat_lwz_straddle_fff", D(32, 3, 4, -1), 0, 0, 0xffffffffu, 0, 0, 0, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 0 },
		{ "flat_lwzx_wrap_32", X(31, 3, 4, 5, 23), 0, 0, 0xfffffffeu, 0, 0x80000000u, 0x7ffffffeu, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 0 },
		{ "flat_lwzx_r0_base", X(31, 3, 0, 5, 23), 0, 0, 0xfffffffeu, 0, 0, 0xfffffffeu, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 0 },
		{ "flat_lwzu_wrap", D(33, 3, 4, -4), 0, 0, 0xfffffffeu, 0, 2u, 0, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 0 },
		{ "flat_lwbrx_wrap", X(31, 3, 4, 5, 534), 0, 0, 0xfffffffeu, 0, 0, 0xfffffffeu, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 0 },

		/* 2-byte loads across 2^32 */
		{ "flat_lhz_wrap", D(40, 3, 4, -1), 0, 0, 0xffffffffu, 0, 0, 0, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 0 },
		{ "flat_lhzx_wrap", X(31, 3, 4, 5, 279), 0, 0, 0xffffffffu, 0, 0x80000000u, 0x7fffffffu, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 0 },
		{ "flat_lhzu_wrap", D(41, 3, 4, -1), 0, 0, 0xffffffffu, 0, 0, 0, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 0 },
		{ "flat_lha_neg_wrap", D(42, 3, 4, -1), 0, 0, 0xffffffffu, 0, 0, 0, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 0 },
		{ "flat_lha_pos_wrap", D(42, 3, 4, -1), 0, 0, 0xffffffffu, 0, 0, 0, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 0 },
		{ "flat_lhbrx_wrap", X(31, 3, 4, 5, 790), 0, 0, 0xffffffffu, 0, 0, 0xffffffffu, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 0 },

		/* FP 4/8-byte loads and lwarx */
		{ "flat_lfs_wrap", D(48, 1, 4, -2), 0, 0, 0xfffffffeu, 0, 0, 0, 5u, 9u, kPi, 0x3fc00000u, 0, 0, 0, 0, 0, 0 },
		{ "flat_lfsx_wrap", X(31, 1, 4, 5, 535), 0, 0, 0xfffffffeu, 0, 0x80000000u, 0x7ffffffeu, 5u, 9u, kPi, 0xc0200000u, 0, 0, 0, 0, 0, 0 },
		{ "flat_lfd_wrap", D(50, 1, 4, -4), 0, 0, 0xfffffffcu, 0, 0, 0, 5u, 9u, 0, 0, 0, 0, 0, 0, 0, 0 },
		{ "flat_lfdx_wrap", X(31, 1, 4, 5, 599), 0, 0, 0xfffffffeu, 0, 0, 0xfffffffeu, 5u, 9u, 0, 0, 0, 0, 0, 0, 0, 0 },
		{ "flat_lwarx_wrap", X(31, 3, 4, 5, 20), 0, 0, 0xfffffffeu, 0, 0, 0xfffffffeu, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 0 },

		/* 4/2/8-byte stores across 2^32 */
		{ "flat_stw_wrap_neg2", D(36, 3, 4, 0), 0, 0, 0xfffffffeu, 0xdeadbeefu, 0xfffffffeu, 0, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 0 },
		{ "flat_stw_neg_disp", D(36, 3, 4, -4), 0, 0, 0xfffffffeu, 0xcafebabeu, 2u, 0, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 0 },
		{ "flat_stw_straddle_ffd", D(36, 3, 4, -3), 0, 0, 0xfffffffdu, 0x11223344u, 0, 0, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 0 },
		{ "flat_stw_straddle_fff", D(36, 3, 4, -1), 0, 0, 0xffffffffu, 0x55667788u, 0, 0, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 0 },
		{ "flat_stwx_wrap_32", X(31, 3, 4, 5, 151), 0, 0, 0xfffffffeu, 0xa1b2c3d4u, 0x80000000u, 0x7ffffffeu, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 0 },
		{ "flat_stwu_wrap", D(37, 3, 4, -4), 0, 0, 0xfffffffeu, 0x99887766u, 2u, 0, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 0 },
		{ "flat_stwbrx_wrap", X(31, 3, 4, 5, 662), 0, 0, 0xfffffffeu, 0x12345678u, 0, 0xfffffffeu, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 0 },
		{ "flat_sth_wrap", D(44, 3, 4, -1), 0, 0, 0xffffffffu, 0x0badbeefu, 0, 0, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 0 },
		{ "flat_sthx_wrap", X(31, 3, 4, 5, 407), 0, 0, 0xffffffffu, 0x1234abcdu, 0x80000000u, 0x7fffffffu, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 0 },
		{ "flat_sthu_wrap", D(45, 3, 4, -1), 0, 0, 0xffffffffu, 0xfeedfaceu, 0, 0, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 0 },
		{ "flat_sthbrx_wrap", X(31, 3, 4, 5, 918), 0, 0, 0xffffffffu, 0xa1b2u, 0, 0xffffffffu, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 0 },
		{ "flat_stfs_wrap", D(52, 1, 4, -2), 0, 0, 0xfffffffeu, 0, 0, 0, 5u, 9u, UINT64_C(0x3ff8000000000000), 0, 0, 0, 0, 0, 0, 0 },
		{ "flat_stfd_wrap", D(54, 1, 4, -4), 0, 0, 0xfffffffcu, 0, 0, 0, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 0 },
		{ "flat_stfdx_wrap", X(31, 1, 4, 5, 727), 0, 0, 0xfffffffeu, 0, 0, 0xfffffffeu, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 0 },
		{ "flat_stwcx_wrap", X(31, 3, 4, 5, 150) | 1u, 0, 0, 0xfffffffeu, 0x76543210u, 0, 0xfffffffeu, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 0 },

		/* Multi-word / string / lq / coalesced pairs */
		{ "flat_lmw_aligned_wrap", D(46, 28, 4, -8), 0, 0, 0xfffffff8u, 0, 0, 0, 5u, 9u, kPi, 0, 0, 0, 1, 0, 0, 0 },
		{ "flat_lmw_straddle_wrap", D(46, 29, 4, -2), 0, 0, 0xfffffffeu, 0, 0, 0, 5u, 9u, kPi, 0, 0, 0, 1, 0, 0, 0 },
		{ "flat_stmw_aligned_wrap", D(47, 28, 4, -8), 0, 0, 0xfffffff8u, 0, 0, 0, 5u, 9u, kPi, 0, 0, 0, 1, 0, 0, 0 },
		{ "flat_stmw_straddle_wrap", D(47, 29, 4, -2), 0, 0, 0xfffffffeu, 0, 0, 0, 5u, 9u, kPi, 0, 0, 0, 1, 0, 0, 0 },
		{ "flat_lswi_wrap", X(31, 6, 4, 8, 597), 0, 0, 0xfffffffdu, 0, 0xfffffffdu, 0, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 0 },
		{ "flat_stswi_wrap", X(31, 28, 4, 8, 725), 0, 0, 0xfffffffdu, 0, 0xfffffffdu, 0, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 0 },
		{ "flat_lswx_wrap", X(31, 6, 4, 5, 533), 0, 0, 0xfffffffdu, 0, 0xfffffffdu, 0, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 0 },
		{ "flat_stswx_wrap", X(31, 28, 4, 5, 661), 0, 0, 0xfffffffdu, 0, 0xfffffffdu, 0, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 0 },
		{ "flat_lq_wrap", D(56, 6, 4, 0), 0, 0, 0xfffffff8u, 0, 0xfffffff8u, 0, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 0 },
		{ "flat_lq_straddle_wrap", D(56, 6, 4, 0), 0, 0, 0xfffffffcu, 0, 0xfffffffcu, 0, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 0 },
		{ "xl_ap_lq_wrap", D(56, 6, 4, 0), 0, 0, 0xfffffffcu, 0, 0xfffffffcu, 0, 5u, 9u, kPi, 0, 1, 1, 0, 0, 0, 0 },
		{ "flat_seq_lwz_boundary", D(32, 3, 4, -4), D(32, 5, 4, 0), 2, 0xfffffffcu, 0, 0, 0, 5u, 9u, kPi, 0, 0, 0, 0, 1, 0, 0 },
		{ "flat_seq_lwz_straddle", D(32, 3, 4, -2), D(32, 5, 4, 2), 2, 0xfffffffeu, 0, 0, 0, 5u, 9u, kPi, 0, 0, 0, 0, 1, 0, 0 },
		{ "flat_seq_stw_boundary", D(36, 3, 4, -4), D(36, 5, 4, 0), 2, 0xfffffffcu, 0x11223344u, 0, 0x55667788u, 5u, 9u, kPi, 0, 0, 0, 0, 1, 0, 0 },
		{ "flat_seq_stw_straddle", D(36, 3, 4, -2), D(36, 5, 4, 2), 2, 0xfffffffeu, 0x11223344u, 0, 0x55667788u, 5u, 9u, kPi, 0, 0, 0, 0, 1, 0, 0 },

		/* NZCV / CR0 preservation across wrap slow path */
		{ "flat_cr0_eq_lwz_wrap", D(32, 3, 4, -4), 0, 1, 0xfffffffeu, 0, 2u, 0, 5u, 5u, kPi, 0, 0, 0, 0, 0, 0, 0 },
		{ "flat_cr0_ne_lwz_wrap", D(32, 3, 4, -4), 0, 1, 0xfffffffeu, 0, 2u, 0, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 0 },
		{ "flat_cr0_eq_stw_wrap", D(36, 3, 4, -4), 0, 1, 0xfffffffeu, 0xdeadbeefu, 2u, 0, 5u, 5u, kPi, 0, 0, 0, 0, 0, 0, 0 },
		{ "flat_cr0_ne_stfd_wrap", D(54, 1, 4, -4), 0, 1, 0xfffffffcu, 0, 0, 0, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 0 },

		/* XLATE aperture (mode=1, cold/warm TLB, fast_hit=0 & 1) */
		{ "xl_ap_lwz_fast0", D(32, 3, 4, 0), 0, 0, 0xfffffffeu, 2u, 0xfffffffeu, 0, 5u, 9u, kPi, 0, 1, 0, 0, 0, 0, 0 },
		{ "xl_ap_lwz_warm_tlb", D(32, 3, 4, 0), 0, 0, 0xfffffffeu, 2u, 0xfffffffeu, 0, 5u, 9u, kPi, 0, 1, 1, 0, 0, 1, 0 },
		{ "xl_ap_stw_fast1", D(36, 3, 4, -4), 0, 0, 0xfffffffeu, 0xfeedbeefu, 2u, 0, 5u, 9u, kPi, 0, 1, 1, 0, 0, 1, 0 },
		{ "xl_ap_lhz_fast1", D(40, 3, 4, -1), 0, 0, 0xffffffffu, 0, 0, 0, 5u, 9u, kPi, 0, 1, 1, 0, 0, 1, 0 },
		{ "xl_ap_sth_fast1", D(44, 3, 4, -1), 0, 0, 0xffffffffu, 0x4567u, 0, 0, 5u, 9u, kPi, 0, 1, 1, 0, 0, 1, 0 },
		{ "xl_ap_lfd_wrap", D(50, 1, 4, -4), 0, 0, 0xfffffffcu, 0, 0, 0, 5u, 9u, 0, 0, 1, 1, 0, 0, 0, 0 },
		{ "xl_ap_stfd_wrap", D(54, 1, 4, -4), 0, 0, 0xfffffffcu, 0, 0, 0, 5u, 9u, kPi, 0, 1, 1, 0, 0, 0, 0 },
		{ "xl_ap_lmw_wrap", D(46, 28, 4, -8), 0, 0, 0xfffffff8u, 0, 0, 0, 5u, 9u, kPi, 0, 1, 1, 1, 0, 1, 0 },
		{ "xl_ap_stmw_wrap", D(47, 29, 4, -2), 0, 0, 0xfffffffeu, 0, 0, 0, 5u, 9u, kPi, 0, 1, 1, 1, 0, 1, 0 },
		{ "xl_ap_lswi_wrap", X(31, 6, 4, 8, 597), 0, 0, 0xfffffffdu, 0, 0xfffffffdu, 0, 5u, 9u, kPi, 0, 1, 1, 0, 0, 0, 0 },
		{ "xl_ap_seq_lwz", D(32, 3, 4, -4), D(32, 5, 4, 0), 2, 0xfffffffcu, 0, 0, 0, 5u, 9u, kPi, 0, 1, 1, 0, 1, 1, 0 },
		{ "xl_ap_cr0_eq_lwz", D(32, 3, 4, -4), 0, 1, 0xfffffffeu, 0, 2u, 0, 5u, 5u, kPi, 0, 1, 1, 0, 0, 1, 0 },

		/* XLATE paged (mode=2, cold/warm TLB, F_hi / poison / F_lo) */
		{ "xl_paged_lwz_cold", D(32, 3, 4, -4), 0, 0, 0xfffffffeu, 0, 2u, 0, 5u, 9u, kPi, 0, 2, 1, 0, 0, 0, 0 },
		{ "xl_paged_lwz_warm", D(32, 3, 4, -4), 0, 0, 0xfffffffeu, 0, 2u, 0, 5u, 9u, kPi, 0, 2, 1, 0, 0, 1, 0 },
		{ "xl_paged_lwz_fast0", D(32, 3, 4, 0), 0, 0, 0xfffffffeu, 0, 0xfffffffeu, 0, 5u, 9u, kPi, 0, 2, 0, 0, 0, 0, 0 },
		{ "xl_paged_stw_warm", D(36, 3, 4, -4), 0, 0, 0xfffffffeu, 0xabcdef01u, 2u, 0, 5u, 9u, kPi, 0, 2, 1, 0, 0, 1, 0 },
		{ "xl_paged_lha_neg_wrap", D(42, 3, 4, -1), 0, 0, 0xffffffffu, 0, 0, 0, 5u, 9u, kPi, 0, 2, 1, 0, 0, 1, 0 },
		{ "xl_paged_sth_warm", D(44, 3, 4, -1), 0, 0, 0xffffffffu, 0x1357u, 0, 0, 5u, 9u, kPi, 0, 2, 1, 0, 0, 1, 0 },
		{ "xl_paged_lfd_wrap", D(50, 1, 4, -4), 0, 0, 0xfffffffcu, 0, 0, 0, 5u, 9u, 0, 0, 2, 1, 0, 0, 1, 0 },
		{ "xl_paged_stfd_wrap", D(54, 1, 4, -4), 0, 0, 0xfffffffcu, 0, 0, 0, 5u, 9u, kPi, 0, 2, 1, 0, 0, 1, 0 },
		{ "xl_paged_lmw_wrap", D(46, 28, 4, -8), 0, 0, 0xfffffff8u, 0, 0, 0, 5u, 9u, kPi, 0, 2, 1, 1, 0, 1, 0 },
		{ "xl_paged_stmw_wrap", D(47, 29, 4, -2), 0, 0, 0xfffffffeu, 0, 0, 0, 5u, 9u, kPi, 0, 2, 1, 1, 0, 1, 0 },
		{ "xl_paged_lswi_wrap", X(31, 6, 4, 8, 597), 0, 0, 0xfffffffdu, 0, 0xfffffffdu, 0, 5u, 9u, kPi, 0, 2, 1, 0, 0, 1, 0 },
		{ "xl_paged_stswi_wrap", X(31, 28, 4, 8, 725), 0, 0, 0xfffffffdu, 0, 0xfffffffdu, 0, 5u, 9u, kPi, 0, 2, 1, 0, 0, 1, 0 },
		{ "xl_paged_seq_lwz", D(32, 3, 4, -2), D(32, 5, 4, 2), 2, 0xfffffffeu, 0, 0, 0, 5u, 9u, kPi, 0, 2, 1, 0, 1, 1, 0 },
		{ "xl_paged_seq_stw", D(36, 3, 4, -4), D(36, 5, 4, 0), 2, 0xfffffffcu, 0x12131415u, 0, 0x16171819u, 5u, 9u, kPi, 0, 2, 1, 0, 1, 1, 0 },
		{ "xl_paged_cr0_eq_stw", D(36, 3, 4, -4), 0, 1, 0xfffffffeu, 0x77665544u, 2u, 0, 5u, 5u, kPi, 0, 2, 1, 0, 0, 1, 0 },

		/* XLATE mixed (mode=3 hi=KEEP / lo=paged, mode=4 hi=paged / lo=KEEP) */
		{ "xl_mixed_hi_keep_lwz", D(32, 3, 4, -4), 0, 0, 0xfffffffeu, 0, 2u, 0, 5u, 9u, kPi, 0, 3, 1, 0, 0, 0, 0 },
		{ "xl_mixed_hi_keep_stw", D(36, 3, 4, -4), 0, 0, 0xfffffffeu, 0x31415926u, 2u, 0, 5u, 9u, kPi, 0, 3, 1, 0, 0, 0, 0 },
		{ "xl_mixed_lo_keep_lwz", D(32, 3, 4, -4), 0, 0, 0xfffffffeu, 0, 2u, 0, 5u, 9u, kPi, 0, 4, 1, 0, 0, 0, 0 },
		{ "xl_mixed_lo_keep_stw", D(36, 3, 4, -4), 0, 0, 0xfffffffeu, 0x27182818u, 2u, 0, 5u, 9u, kPi, 0, 4, 1, 0, 0, 0, 0 },

		/* Non-straddling sanity regression (stays inside 0xfffff000 or 0x00000000 page) */
		{ "xl_non_straddle_hi", D(32, 3, 4, -16), 0, 0, 0xfffffff0u, 0, 0, 0, 5u, 9u, kPi, 0, 2, 1, 0, 0, 1, 0 },
		{ "xl_non_straddle_lo", D(36, 3, 4, 4), 0, 0, 0x00000004u, 0xdeadc0deu, 0, 0, 5u, 9u, kPi, 0, 2, 1, 0, 0, 1, 0 },

		/* Interpreter parity across 2^32 (XLATE=0 flat via cpu->jit_interp_one) */
		{ "interp_flat_lwz_wrap", D(32, 3, 4, -4), 0, 3, 0xfffffffeu, 0, 2u, 0, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 0 },
		{ "interp_flat_stw_wrap", D(36, 3, 4, -4), 0, 3, 0xfffffffeu, 0x01020304u, 2u, 0, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 0 },
		{ "interp_flat_lha_neg_wrap", D(42, 3, 4, -1), 0, 3, 0xffffffffu, 0, 0, 0, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 0 },
		{ "interp_flat_lwbrx_wrap", X(31, 3, 4, 5, 534), 0, 3, 0xfffffffeu, 0, 0, 0xfffffffeu, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 0 },
		{ "interp_flat_stwbrx_wrap", X(31, 3, 4, 5, 662), 0, 3, 0xfffffffeu, 0x11223344u, 0, 0xfffffffeu, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 0 },
		{ "interp_flat_stfd_wrap", D(54, 1, 4, -4), 0, 3, 0xfffffffcu, 0, 0, 0, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 0 },

		/* VM-shadow / S1 arena wrap cases (bit-32 emit_shadow_base wrap + NATMEM_EMU parity) */
		{ "vm_shadow_lq_ea8_bit32_wrap", D(56, 6, 4, 0), 0, 0, 0xfffffff8u, 0, 0xfffffff8u, 0, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 1 },
		{ "vm_shadow_lq_hit_wrap", D(56, 6, 4, 0), 0, 0, 0xfffffff8u, 0, 0xfffffff8u, 0, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 2 },
		{ "vm_shadow_lq_straddle_wrap", D(56, 6, 4, 0), 0, 0, 0xfffffffcu, 0, 0xfffffffcu, 0, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 2 },
		{ "vm_shadow_lwz_wrap", D(32, 3, 4, -2), 0, 0, 0xfffffffeu, 0, 0, 0, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 2 },
		{ "vm_shadow_stw_wrap", D(36, 3, 4, -2), 0, 0, 0xfffffffeu, 0xcafebabeu, 0, 0, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 2 },
		{ "vm_shadow_lhz_wrap", D(40, 3, 4, -1), 0, 0, 0xffffffffu, 0, 0, 0, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 2 },
		{ "vm_shadow_sth_wrap", D(44, 3, 4, -1), 0, 0, 0xffffffffu, 0x1234u, 0, 0, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 2 },
		{ "vm_shadow_lfd_wrap", D(50, 1, 4, -4), 0, 0, 0xfffffffcu, 0, 0, 0, 5u, 9u, 0, 0, 0, 0, 0, 0, 0, 2 },
		{ "vm_shadow_stfd_wrap", D(54, 1, 4, -4), 0, 0, 0xfffffffcu, 0, 0, 0, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 2 },
		{ "s1_low_lwz_wrap", D(32, 3, 4, -2), 0, 0, 0xfffffffeu, 0, 0, 0, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 3 },
		{ "s1_low_stw_wrap", D(36, 3, 4, -2), 0, 0, 0xfffffffeu, 0x89abcdefu, 0, 0, 5u, 9u, kPi, 0, 0, 0, 0, 0, 0, 3 },
	};

	uint32_t ran = 0, passed = 0, failed = 0;
	for (const SetupCfg &c : cases) {
		if (!list_only && !run_all && strcmp(env, c.name) != 0)
			continue;
		++ran;
		if (run_case(c))
			++passed;
		else
			++failed;
	}

	if (list_only) {
		fprintf(stderr, "[JIT-EA-WRAP] case=lswx_xlate\n");
		++ran;
	} else if (run_all || strcmp(env, "lswx_xlate") == 0) {
		++ran;
		/* Dedicated XLATE lswx/stswx verification suite:
		 * exercises warm TLB hit, cold fill, refill-hit, nb=0..127, unaligned EA,
		 * exact page end, page straddle short-circuit, r30->r31->r0 and 32-reg wrap,
		 * rA==0 literal-0, lswx rA/rB overlap, trailing-byte zeroing, mid-block RA
		 * coherence, BlockMove lswx+stswx pair, nb==0 on faulting EA, DR=0, LE=1,
		 * PR mismatch, RO/unmapped DSI slow-exit, and aperture base==0 slow-exit. */
		static struct LswxFx {
			uint32_t p1, p2;
			uint8_t *f1, *f2;
			bool readonly, aperture, unmapped;
			uint32_t *msr_ptr;
		} s_lswx_fx = {};
		auto lswx_fx_data = [](uint32_t ea, uint32_t width, bool store, uint32_t msr,
		                       uint8_t **host) -> guest_xlate_status_t {
			(void)msr;
			if ((ea & 0xfffu) + width > 0x1000u) {
				*s_lswx_fx.msr_ptr &= ~0x10u;
				return GUEST_XLATE_STRADDLE;
			}
			if (s_lswx_fx.unmapped) {
				*s_lswx_fx.msr_ptr &= ~0x10u;
				return GUEST_XLATE_FAULT;
			}
			if (store && s_lswx_fx.readonly) {
				*s_lswx_fx.msr_ptr &= ~0x10u;
				return GUEST_XLATE_FAULT;
			}
			if (s_lswx_fx.aperture) {
				*s_lswx_fx.msr_ptr &= ~0x10u;
				return GUEST_XLATE_APERTURE;
			}
			const uint32_t pg = ea & 0xfffff000u;
			if (pg == s_lswx_fx.p1) { *host = s_lswx_fx.f1 + (ea & 0xfffu); return GUEST_XLATE_OK; }
			if (pg == s_lswx_fx.p2) { *host = s_lswx_fx.f2 + (ea & 0xfffu); return GUEST_XLATE_OK; }
			*s_lswx_fx.msr_ptr &= ~0x10u;
			return GUEST_XLATE_FAULT;
		};
		const uint32_t LCODE = base + 0x00240000u;
		const uint32_t LP1 = base + 0x00310000u, LP2 = LP1 + 0x1000u;
		uint8_t *const LF1 = ram + 0x00340000u;
		uint8_t *const LF2 = ram + 0x00350000u;
		uint8_t *const LFLAT1 = ram + (LP1 - base);
		uint8_t *const LFLAT2 = ram + (LP2 - base);
		s_lswx_fx = { LP1, LP2, LF1, LF2, false, false, false, &raw[PPCR_MSR / 4] };

		auto lswx_compile = [&](const uint32_t *words, uint32_t count, ppc_jit_block &blk) -> bool {
			for (uint32_t i = 0; i < count; ++i) put_insn(LCODE + i * 4u, words[i]);
			put_insn(LCODE + count * 4u, 0u);
			ppc_jit_aarch64_flush();
			ppc_jit_aarch64_xlate_prepare(LCODE, (LCODE & 0xfffff000u) | 1u,
			                              ram + ((LCODE & 0xfffff000u) - base));
			const bool ok_c = ppc_jit_aarch64_compile(LCODE, ram, size, &blk) && blk.code;
			ppc_jit_aarch64_xlate_done(LCODE, (LCODE & 0xfffff000u) | 1u);
			return ok_c;
		};

		bool lswx_ok = true;
		auto fail_lx = [&](const char *sub, const char *why) {
			fprintf(stderr, "[JIT-EA-WRAP] FAIL case=lswx_xlate sub=%s reason=%s\n", sub, why);
			lswx_ok = false;
		};

		ns_xlate_armed = 1u;
		s_xl_fast_hit = 1;
		s_xl_multi_fast = 1;
		s_xl_seq_coalesce = 1;
		ns_m18_natmem_emu_base = 0;
		ns_m18_vm_shadow_active_flag = 0;
		ns_s1_jit_mode = 0;
		s_shadow_jit_probe = 0;
		ns_xlate_jit_test_data = lswx_fx_data;

		/* Seed deterministic distinct patterns in LF1/LF2 (translated) and LFLAT1/LFLAT2 (flat). */
		for (uint32_t i = 0; i < 4096u; ++i) {
			LF1[i] = (uint8_t)(((i * 37u) ^ (i >> 3) ^ 0x5au) & 0xffu);
			LF2[i] = (uint8_t)(((i * 53u) ^ (i >> 2) ^ 0xa5u) & 0xffu);
			LFLAT1[i] = (uint8_t)(0x11u ^ (i & 0xffu));
			LFLAT2[i] = (uint8_t)(0x22u ^ (i & 0xffu));
		}

		/* 1. nb sweep {0,1,2,3,4,5,7,8,15,16,31,32,64,127} on warm TLB hit:
		 *    - For nb<=64 (non-overlapping r3/r4/r5): test BlockMove-style back-to-back
		 *      lswx + stswx + addi in ONE JIT block (0 misses, 0 slow exits).
		 *    - For r30->r31->r0 wrap (nb=32) and nb=127 (all 32 GPRs): test stswx and
		 *      lswx in separate blocks so lswx's register wrap does not clobber dst_ea. */
		const uint32_t nbs[] = {0, 1, 2, 3, 4, 5, 7, 8, 15, 16, 31, 32, 64, 127};
		for (uint32_t nb : nbs) {
			if (!lswx_ok) break;
			const uint32_t off = (nb & 3u) + 0x20u; /* exercises aligned + unaligned +1/+2/+3 */
			const uint32_t src_ea = LP1 + off;
			const uint32_t dst_ea = LP2 + ((nb + 1u) & 3u) + 0x40u;
			const uint32_t dst_off = dst_ea & 0xfffu;
			if (nb <= 64u) {
				const uint32_t rd_start = 8u; /* touches at most r8..r23 (disjoint from r3/r4/r5) */
				const uint32_t block_words[3] = {
					X(31, rd_start, 0, 3, 533), /* lswx  r8, 0, r3 */
					X(31, rd_start, 0, 4, 661), /* stswx r8, 0, r4 */
					D(14, 5, 5, 1),             /* addi  r5, r5, 1 (proves stayed in block!) */
				};
				ppc_jit_block blk = {};
				if (!lswx_compile(block_words, 3, blk)) { fail_lx("nb_sweep", "compile"); break; }
				clear_tlb();
				ns_xlate_jit_tlb_put(0u, LP1, 0x30u, (uint64_t)(uintptr_t)LF1 - LP1);
				ns_xlate_jit_tlb_put(1u, LP2, 0x30u, (uint64_t)(uintptr_t)LF2 - LP2);
				uint8_t f2_before[4096];
				memcpy(f2_before, LF2, 4096);
				seed_regs();
				for (uint32_t r = 0; r < 32u; ++r) raw[PPCR_GPR(r) / 4] = 0xfeed0000u | r;
				raw[PPCR_GPR(0) / 4] = 0xdeadbeefu; /* rA==0 must ignore gpr[0] */
				raw[PPCR_GPR(3) / 4] = src_ea;
				raw[PPCR_GPR(4) / 4] = dst_ea;
				raw[PPCR_GPR(5) / 4] = 0x100u;
				raw[PPCR_XER / 4] = (nb & 0x7fu) << 24;
				raw[PPCR_MSR / 4] = 0x30u;
				raw[PPCR_PC / 4] = LCODE;
				uint32_t exp_gpr[32];
				for (uint32_t r = 0; r < 32u; ++r) exp_gpr[r] = raw[PPCR_GPR(r) / 4];
				for (uint32_t i = 0; i < nb; ++i) {
					const uint32_t r = (rd_start + (i >> 2)) & 31u;
					const uint32_t b = LF1[off + i];
					if ((i & 3u) == 0u) exp_gpr[r] = b << 24;
					else exp_gpr[r] |= b << (24u - 8u * (i & 3u));
				}
				exp_gpr[5] = exp_gpr[5] + 1u;
				uint8_t exp_f2[4096];
				memcpy(exp_f2, f2_before, 4096);
				for (uint32_t i = 0; i < nb; ++i) exp_f2[dst_off + i] = LF1[off + i];

				uint64_t c0[4] = {}, c1[4] = {};
				ns_xlate_jit_test_counts(c0);
				ppc_jit_invoke((ppc_jit_entry_fn)(void *)blk.code, regs);
				ns_xlate_jit_test_counts(c1);
				if (c1[0] != c0[0] || c1[1] != c0[1] || c1[3] != c0[3])
					fail_lx("nb_sweep", "unexpected_tlb_miss_or_slow");
				if (raw[PPCR_PC / 4] != LCODE + 12u)
					fail_lx("nb_sweep", "exited_block_early");
				for (uint32_t r = 0; r < 32u && lswx_ok; ++r)
					if (raw[PPCR_GPR(r) / 4] != exp_gpr[r]) {
						fprintf(stderr, "[JIT-EA-WRAP] FAIL case=lswx_xlate sub=nb_%u r%u got=%08x exp=%08x\n",
						        nb, r, raw[PPCR_GPR(r) / 4], exp_gpr[r]);
						lswx_ok = false;
					}
				if (lswx_ok && memcmp(LF2, exp_f2, 4096) != 0)
					fail_lx("nb_sweep", "dst_frame_mismatch");
			}
		}

		/* 1b. Register wraparound on warm TLB hit: rd=30 nb=32 (r30->r31->r0..r5) and rd=24 nb=127 (all 32 GPRs) */
		const struct { const char *name; uint32_t rd_start, nb; } wrap_cases[] = {
			{ "wrap_r30_nb32",  30u,  32u },
			{ "wrap_r24_nb127", 24u, 127u },
		};
		for (const auto &wc : wrap_cases) {
			if (!lswx_ok) break;
			const uint32_t off = 0x23u;
			const uint32_t dst_off = 0x101u;
			/* lswx block */
			{
				const uint32_t words[2] = {
					X(31, wc.rd_start, 0, 12, 533), /* lswx rStart, 0, r12 */
					D(14, 13, 13, 1),               /* addi r13, r13, 1 */
				};
				ppc_jit_block blk = {};
				if (!lswx_compile(words, 2, blk)) { fail_lx(wc.name, "compile_load"); break; }
				clear_tlb();
				ns_xlate_jit_tlb_put(0u, LP1, 0x30u, (uint64_t)(uintptr_t)LF1 - LP1);
				seed_regs();
				for (uint32_t r = 0; r < 32u; ++r) raw[PPCR_GPR(r) / 4] = 0xfeed0000u | r;
				raw[PPCR_GPR(12) / 4] = LP1 + off;
				raw[PPCR_XER / 4] = wc.nb << 24;
				raw[PPCR_MSR / 4] = 0x30u;
				raw[PPCR_PC / 4] = LCODE;
				uint32_t exp_gpr[32];
				for (uint32_t r = 0; r < 32u; ++r) exp_gpr[r] = raw[PPCR_GPR(r) / 4];
				for (uint32_t i = 0; i < wc.nb; ++i) {
					const uint32_t r = (wc.rd_start + (i >> 2)) & 31u;
					const uint32_t b = LF1[off + i];
					if ((i & 3u) == 0u) exp_gpr[r] = b << 24;
					else exp_gpr[r] |= b << (24u - 8u * (i & 3u));
				}
				exp_gpr[13] = exp_gpr[13] + 1u;
				uint64_t c0[4] = {}, c1[4] = {};
				ns_xlate_jit_test_counts(c0);
				ppc_jit_invoke((ppc_jit_entry_fn)(void *)blk.code, regs);
				ns_xlate_jit_test_counts(c1);
				if (c1[0] != c0[0] || c1[3] != c0[3] || raw[PPCR_PC / 4] != LCODE + 8u)
					fail_lx(wc.name, "load_counts_or_pc");
				for (uint32_t r = 0; r < 32u && lswx_ok; ++r)
					if (raw[PPCR_GPR(r) / 4] != exp_gpr[r]) {
						fprintf(stderr, "[JIT-EA-WRAP] FAIL case=lswx_xlate sub=%s r%u got=%08x exp=%08x\n",
						        wc.name, r, raw[PPCR_GPR(r) / 4], exp_gpr[r]);
						lswx_ok = false;
					}
			}
			/* stswx block */
			if (lswx_ok) {
				const uint32_t words[2] = {
					X(31, wc.rd_start, 0, 12, 661), /* stswx rStart, 0, r12 */
					D(14, 13, 13, 1),               /* addi  r13, r13, 1 */
				};
				ppc_jit_block blk = {};
				if (!lswx_compile(words, 2, blk)) { fail_lx(wc.name, "compile_store"); break; }
				clear_tlb();
				ns_xlate_jit_tlb_put(1u, LP2, 0x30u, (uint64_t)(uintptr_t)LF2 - LP2);
				uint8_t exp_f2[4096];
				memcpy(exp_f2, LF2, 4096);
				seed_regs();
				for (uint32_t r = 0; r < 32u; ++r) raw[PPCR_GPR(r) / 4] = 0x10203000u | (r * 0x01010101u);
				raw[PPCR_GPR(12) / 4] = LP2 + dst_off;
				raw[PPCR_XER / 4] = wc.nb << 24;
				raw[PPCR_MSR / 4] = 0x30u;
				raw[PPCR_PC / 4] = LCODE;
				for (uint32_t i = 0; i < wc.nb; ++i) {
					const uint32_t r = (wc.rd_start + (i >> 2)) & 31u;
					exp_f2[dst_off + i] = (uint8_t)((raw[PPCR_GPR(r) / 4] >> (24u - 8u * (i & 3u))) & 0xffu);
				}
				uint64_t c0[4] = {}, c1[4] = {};
				ns_xlate_jit_test_counts(c0);
				ppc_jit_invoke((ppc_jit_entry_fn)(void *)blk.code, regs);
				ns_xlate_jit_test_counts(c1);
				if (c1[0] != c0[0] || c1[3] != c0[3] || raw[PPCR_PC / 4] != LCODE + 8u)
					fail_lx(wc.name, "store_counts_or_pc");
				if (memcmp(LF2, exp_f2, 4096) != 0)
					fail_lx(wc.name, "store_frame_mismatch");
			}
		}

		/* 2. Cold TLB fill (misses==1, fills==1, slow==0, stays in block) + refill-hit (misses==0) */
		if (lswx_ok) {
			const uint32_t words[2] = {
				X(31, 8, 0, 3, 533), /* lswx r8, 0, r3 */
				D(14, 5, 5, 7),      /* addi r5, r5, 7 */
			};
			ppc_jit_block blk = {};
			if (!lswx_compile(words, 2, blk)) fail_lx("cold_fill", "compile");
			else {
				clear_tlb();
				seed_regs();
				raw[PPCR_GPR(3) / 4] = LP1 + 0xfe0u; /* exact page end: 0xfe0 + 32 == 0x1000 */
				raw[PPCR_GPR(5) / 4] = 10u;
				raw[PPCR_XER / 4] = 32u << 24;
				raw[PPCR_MSR / 4] = 0x30u;
				raw[PPCR_PC / 4] = LCODE;
				uint64_t c0[4] = {}, c1[4] = {}, c2[4] = {};
				ns_xlate_jit_test_counts(c0);
				ppc_jit_invoke((ppc_jit_entry_fn)(void *)blk.code, regs);
				ns_xlate_jit_test_counts(c1);
				if (c1[0] - c0[0] != 1u || c1[1] - c0[1] != 1u || c1[3] != c0[3] ||
				    raw[PPCR_PC / 4] != LCODE + 8u || raw[PPCR_GPR(5) / 4] != 17u)
					fail_lx("cold_fill", "bad_counts_or_pc");
				/* Refill-hit on exact same block */
				raw[PPCR_PC / 4] = LCODE;
				ppc_jit_invoke((ppc_jit_entry_fn)(void *)blk.code, regs);
				ns_xlate_jit_test_counts(c2);
				if (c2[0] != c1[0] || c2[1] != c1[1] || c2[3] != c1[3] ||
				    raw[PPCR_GPR(5) / 4] != 24u)
					fail_lx("refill_hit", "bad_counts_or_pc");
				/* PR mismatch (0 -> 1): must miss + refill at PR=1 and stay in block */
				raw[PPCR_MSR / 4] = 0x4030u;
				raw[PPCR_PC / 4] = LCODE;
				uint64_t c3[4] = {};
				ppc_jit_invoke((ppc_jit_entry_fn)(void *)blk.code, regs);
				ns_xlate_jit_test_counts(c3);
				if (c3[0] - c2[0] != 1u || c3[1] - c2[1] != 1u || c3[3] != c2[3] ||
				    raw[PPCR_GPR(5) / 4] != 31u)
					fail_lx("pr_0to1", "bad_counts_or_pc");
			}
		}

		/* 3. lswx rA/rB overlap + mid-block dirty GPR RA coherence */
		if (lswx_ok) {
			const uint32_t words[5] = {
				D(14, 9, 0, 0x10),    /* li   r9, 0x10 (dirty RA) */
				D(14, 10, 3, 0),      /* addi r10, r3, 0 (dirty RA, LP1) */
				X(31, 8, 9, 10, 533), /* lswx r8, r9, r10 (nb=16 overwrites r8,r9,r10,r11!) */
				D(14, 6, 9, 1),       /* addi r6, r9, 1 (must read NEW r9, not stale RA!) */
				D(14, 7, 10, 2),      /* addi r7, r10, 2 (must read NEW r10!) */
			};
			ppc_jit_block blk = {};
			if (!lswx_compile(words, 5, blk)) fail_lx("ra_rb_overlap", "compile");
			else {
				clear_tlb();
				ns_xlate_jit_tlb_put(0u, LP1, 0x30u, (uint64_t)(uintptr_t)LF1 - LP1);
				seed_regs();
				raw[PPCR_GPR(3) / 4] = LP1;
				raw[PPCR_XER / 4] = 16u << 24;
				raw[PPCR_MSR / 4] = 0x30u;
				raw[PPCR_PC / 4] = LCODE;
				ppc_jit_invoke((ppc_jit_entry_fn)(void *)blk.code, regs);
				auto be32 = [&](uint32_t o) {
					return ((uint32_t)LF1[o] << 24) | ((uint32_t)LF1[o+1] << 16) |
					       ((uint32_t)LF1[o+2] << 8) | LF1[o+3];
				};
				if (raw[PPCR_GPR(8) / 4] != be32(0x10u) ||
				    raw[PPCR_GPR(9) / 4] != be32(0x14u) ||
				    raw[PPCR_GPR(10) / 4] != be32(0x18u) ||
				    raw[PPCR_GPR(11) / 4] != be32(0x1cu) ||
				    raw[PPCR_GPR(6) / 4] != be32(0x14u) + 1u ||
				    raw[PPCR_GPR(7) / 4] != be32(0x18u) + 2u)
					fail_lx("ra_rb_overlap", "reg_mismatch");
			}
		}

		/* 4. nb == 0 on UNMAPPED / READONLY / APERTURE EA: zero misses, zero faults, stays in block */
		if (lswx_ok) {
			const uint32_t words[3] = {
				X(31, 8, 0, 3, 533), /* lswx  r8, 0, r3 */
				X(31, 8, 0, 3, 661), /* stswx r8, 0, r3 */
				D(14, 5, 5, 1),      /* addi  r5, r5, 1 */
			};
			ppc_jit_block blk = {};
			if (!lswx_compile(words, 3, blk)) fail_lx("nb0_fault_skip", "compile");
			else {
				clear_tlb();
				s_lswx_fx.unmapped = true;
				seed_regs();
				raw[PPCR_GPR(3) / 4] = 0xdeadf000u; /* unmapped EA */
				raw[PPCR_GPR(5) / 4] = 41u;
				raw[PPCR_GPR(8) / 4] = 0x12345678u;
				raw[PPCR_XER / 4] = 0u; /* nb == 0 */
				raw[PPCR_MSR / 4] = 0x30u;
				raw[PPCR_PC / 4] = LCODE;
				uint64_t c0[4] = {}, c1[4] = {};
				ns_xlate_jit_test_counts(c0);
				ppc_jit_invoke((ppc_jit_entry_fn)(void *)blk.code, regs);
				ns_xlate_jit_test_counts(c1);
				s_lswx_fx.unmapped = false;
				if (c1[0] != c0[0] || c1[3] != c0[3] ||
				    raw[PPCR_PC / 4] != LCODE + 12u ||
				    raw[PPCR_GPR(5) / 4] != 42u ||
				    raw[PPCR_GPR(8) / 4] != 0x12345678u)
					fail_lx("nb0_fault_skip", "unexpected_fault_or_mutation");
			}
		}

		/* 5. Slow-exit safety: page straddle (0 misses!), RO stswx DSI, unmapped lswx DSI,
		 * aperture base==0, MSR[DR]=0, MSR[LE]=1 — all exit cleanly at cur_code+4 BEFORE mutating frame! */
		if (lswx_ok) {
			struct SlowCase {
				const char *name;
				bool is_store;
				uint32_t ea, nb, msr;
				bool warm_base0, readonly, unmapped, aperture;
				uint64_t exp_misses, exp_slow;
			};
			const SlowCase scases[] = {
				{ "straddle_lswx",  false, LP1 + 0xfe1u, 32u, 0x30u, false, false, false, false, 0u, 0u },
				{ "straddle_stswx", true,  LP1 + 0xfe1u, 32u, 0x30u, false, false, false, false, 0u, 0u },
				{ "readonly_stswx", true,  LP1 + 0x20u,  16u, 0x30u, false, true,  false, false, 1u, 1u },
				{ "unmapped_lswx",  false, LP1 + 0x20u,  16u, 0x30u, false, false, true,  false, 1u, 1u },
				{ "aperture_warm",  false, LP1 + 0x20u,  16u, 0x30u, true,  false, false, true,  0u, 0u },
				{ "aperture_miss",  true,  LP1 + 0x20u,  16u, 0x30u, false, false, false, true,  1u, 0u },
				{ "dr0_lswx",       false, LP1 + 0x20u,  16u, 0x00u, false, false, false, false, 0u, 0u },
				{ "le1_stswx",      true,  LP1 + 0x20u,  16u, 0x31u, false, false, false, false, 0u, 0u },
			};
			for (const SlowCase &sc : scases) {
				if (!lswx_ok) break;
				const uint32_t words[2] = {
					X(31, 8, 0, 3, sc.is_store ? 661u : 533u),
					D(14, 5, 5, 99), /* MUST NOT RUN on slow_exit! */
				};
				ppc_jit_block blk = {};
				if (!lswx_compile(words, 2, blk)) { fail_lx(sc.name, "compile"); break; }
				clear_tlb();
				if (sc.warm_base0)
					ns_xlate_jit_tlb_put(sc.is_store ? 1u : 0u, LP1, sc.msr, 0u);
				else if (!sc.readonly && !sc.unmapped && !sc.aperture && (sc.msr & 0x10u))
					ns_xlate_jit_tlb_put(sc.is_store ? 1u : 0u, LP1, sc.msr,
					                     (uint64_t)(uintptr_t)LF1 - LP1);
				s_lswx_fx.readonly = sc.readonly;
				s_lswx_fx.unmapped = sc.unmapped;
				s_lswx_fx.aperture = sc.aperture;
				uint8_t lf1_snap[4096];
				memcpy(lf1_snap, LF1, 4096);
				seed_regs();
				raw[PPCR_GPR(3) / 4] = sc.ea;
				raw[PPCR_GPR(5) / 4] = 5u;
				raw[PPCR_GPR(8) / 4] = 0xaabbccddu;
				raw[PPCR_XER / 4] = sc.nb << 24;
				raw[PPCR_MSR / 4] = sc.msr;
				raw[PPCR_PC / 4] = LCODE;
				/* Note: on 0-miss slow_exit under DR=1 (straddle, aperture_warm, le1),
				 * ppc_jit_interp_one calls execute_load/store_string which calls
				 * guest_xlate_data (real page table, empty here -> fail-stop) unless
				 * DR=0 or ns_xlate_armed==0. Temporarily disarm ns_xlate_armed AFTER
				 * compile (block already compiled with s_xl_jit_emit=1!) so the
				 * interpreter re-run completes cleanly against flat test_ram while
				 * the translated frame LF1 stays untouched. */
				if (sc.exp_misses == 0u && (sc.msr & 0x10u))
					ns_xlate_armed = 0u;
				uint64_t c0[4] = {}, c1[4] = {};
				ns_xlate_jit_test_counts(c0);
				ppc_jit_invoke((ppc_jit_entry_fn)(void *)blk.code, regs);
				ns_xlate_jit_test_counts(c1);
				ns_xlate_armed = 1u;
				s_lswx_fx.readonly = s_lswx_fx.unmapped = s_lswx_fx.aperture = false;
				if (c1[0] - c0[0] != sc.exp_misses || c1[3] - c0[3] != sc.exp_slow)
					fail_lx(sc.name, "miss_or_slow_count_mismatch");
				if (raw[PPCR_PC / 4] != LCODE + 4u || raw[PPCR_GPR(5) / 4] != 5u)
					fail_lx(sc.name, "did_not_exit_at_slow_exit");
				if (sc.is_store && memcmp(LF1, lf1_snap, 4096) != 0)
					fail_lx(sc.name, "mutated_translated_frame_before_slow_exit");
			}
		}

		if (lswx_ok) ++passed; else ++failed;
	}

	restore_globals();
	cleanup_maps();

	if (!list_only && ran == 0) {
		fprintf(stderr, "[JIT-EA-WRAP] FAIL reason=unknown_case name=%s\n", env);
		return false;
	}
	if (list_only) {
		fprintf(stderr, "[JIT-EA-WRAP] LIST count=%u\n", ran);
		return true;
	}
	fprintf(stderr, "[JIT-EA-WRAP] %s passed=%u failed=%u total=%u\n",
	        failed == 0 ? "PASS" : "FAIL", passed, failed, ran);
	return failed == 0;
}
