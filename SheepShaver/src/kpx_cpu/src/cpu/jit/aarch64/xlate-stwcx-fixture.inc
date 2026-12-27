/* Wave 2 Slice 2A: XLATE stwcx. slow-exit, real-PTE RO fault, and CR0 fixture
 * (asset-free, no boot; NS_TEST_JIT_XLATE_STWCX=1).
 *
 * Exercises ppc-jit case 150 (stwcx.) through powerpc_cpu::execute() with real
 * HTAB PTEs under NsOpcodeTestV0227DataMmuScope + ns_xlate_armed:
 *   1. PP=RO PTE (PP=3, Ks=1): same-block (lwarx; stwcx.) and split-block
 *      (lwarx then stwcx.) must take the XLATE slow exit and raise DSI with
 *      DSISR[store] (0x0a000000), DAR=EA, SRR0=stwcx_pc, leaving [PA], CR0, and
 *      reserve_valid intact rather than silently clearing reserve_valid and
 *      skipping both store and DSI.
 *   2. PP=RW PTE (PP=2) TLB-miss -> slow exit (GUEST_XLATE_UNSERVED): store must
 *      land iff reserve_valid && reserve_addr==EA, CR0 must reflect real outcome
 *      {0,0,EQ,XER.SO} without rebuilding from clobbered caller-saved regs, and
 *      reserve_valid must clear to 0.
 *   3. PP=RW PTE (PP=2) TLB-miss -> fast-fill served + lwarx; stwcx.; bne- fusion.
 */
#include <signal.h>
#include <sys/mman.h>
#include <unistd.h>
#if defined(__APPLE__) && defined(__MACH__)
#include <sys/ucontext.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <mach/thread_status.h>
#else
#include <ucontext.h>
#endif

extern "C" {
extern guest_xlate_status_t (*ns_xlate_jit_test_data)(uint32_t ea, uint32_t width, bool store,
                                                      uint32_t msr, uint8_t **host);
void ns_xlate_jit_test_counts(uint64_t out[4]);
}

static uint64_t s_xlstwcx_unserved_calls = 0;

/* #205 Section 2: hardware write-trap observer for stwu/stwux PTE-repair retry.
 * Protects the isolated host page containing PA as PROT_READ while keeping a
 * writable alias (Darwin mach_vm_remap) or toggling mprotect (Linux), so EVERY
 * store transaction to PA traps once — catching duplicate same-value writes that
 * final-memory assertions cannot distinguish. */
struct XlStwcxWriteWatch {
	uintptr_t page_lo;
	uintptr_t page_hi;
	uintptr_t alias_lo;
	uintptr_t target_host;
	volatile uint32_t writes_target;
	volatile uint32_t writes_other;
	volatile uint32_t last_val_be;
	volatile uint32_t bad_insn;
	volatile uintptr_t last_pc;
	bool active;
	struct sigaction prev_bus;
	struct sigaction prev_segv;
};

static XlStwcxWriteWatch s_xlstwcx_ww = {};

static void xlstwcx_write_watch_handler(int sig, siginfo_t *si, void *uctx)
{
	const uintptr_t fault = si ? (uintptr_t)si->si_addr : 0u;
	if (!s_xlstwcx_ww.active || fault < s_xlstwcx_ww.page_lo || fault >= s_xlstwcx_ww.page_hi) {
		struct sigaction sa = (sig == SIGBUS) ? s_xlstwcx_ww.prev_bus : s_xlstwcx_ww.prev_segv;
		sigaction(sig, &sa, NULL);
		return;
	}
	ucontext_t *uc = static_cast<ucontext_t *>(uctx);
#if defined(__APPLE__) && defined(__MACH__) && defined(_STRUCT_ARM_THREAD_STATE64)
	uintptr_t pc = (uintptr_t)arm_thread_state64_get_pc(uc->uc_mcontext->__ss);
	uint64_t *x = uc->uc_mcontext->__ss.__x;
#elif defined(__linux__) && defined(__aarch64__)
	uintptr_t pc = (uintptr_t)uc->uc_mcontext.pc;
	uint64_t *x = reinterpret_cast<uint64_t *>(uc->uc_mcontext.regs);
#else
	(void)uc;
	s_xlstwcx_ww.bad_insn = 0xffffffffu;
	mprotect((void *)s_xlstwcx_ww.page_lo, s_xlstwcx_ww.page_hi - s_xlstwcx_ww.page_lo,
	         PROT_READ | PROT_WRITE);
	return;
#endif
	const uint32_t insn = *(const uint32_t *)pc;
	const bool is_str_uimm = (insn & 0xFFC00000u) == 0xB9000000u; /* STR Wt, [Xn, #uimm] */
	const bool is_str_reg  = (insn & 0xFFE00C00u) == 0xB8200800u; /* STR Wt, [Xn, Xm/Wm, ext] */
	const bool is_stur     = (insn & 0xFFE00C00u) == 0xB8000000u; /* STUR Wt, [Xn, #simm9] */
	const bool is_stlr     = (insn & 0xFFFFFC00u) == 0x889FFC00u; /* STLR Wt, [Xn] */
	if (!is_str_uimm && !is_str_reg && !is_stur && !is_stlr) {
		s_xlstwcx_ww.bad_insn = insn;
		mprotect((void *)s_xlstwcx_ww.page_lo, s_xlstwcx_ww.page_hi - s_xlstwcx_ww.page_lo,
		         PROT_READ | PROT_WRITE);
		return;
	}
	const unsigned rt = insn & 31u;
	const uint32_t val = (rt == 31u) ? 0u : (uint32_t)x[rt];
	if (s_xlstwcx_ww.alias_lo) {
		*(volatile uint32_t *)(s_xlstwcx_ww.alias_lo + (fault - s_xlstwcx_ww.page_lo)) = val;
	} else {
		mprotect((void *)s_xlstwcx_ww.page_lo, s_xlstwcx_ww.page_hi - s_xlstwcx_ww.page_lo,
		         PROT_READ | PROT_WRITE);
		*(volatile uint32_t *)fault = val;
		mprotect((void *)s_xlstwcx_ww.page_lo, s_xlstwcx_ww.page_hi - s_xlstwcx_ww.page_lo,
		         PROT_READ);
	}
	if (fault == s_xlstwcx_ww.target_host) {
		s_xlstwcx_ww.writes_target++;
		s_xlstwcx_ww.last_val_be = val;
		s_xlstwcx_ww.last_pc = pc;
	} else {
		s_xlstwcx_ww.writes_other++;
	}
#if defined(__APPLE__) && defined(__MACH__) && defined(_STRUCT_ARM_THREAD_STATE64)
	arm_thread_state64_set_pc_fptr(uc->uc_mcontext->__ss, (void *)(pc + 4u));
#elif defined(__linux__) && defined(__aarch64__)
	uc->uc_mcontext.pc = pc + 4u;
#endif
}

static bool xlstwcx_write_watch_arm(uint8_t *low_ram, uint32_t pa, size_t host_pg)
{
	memset(&s_xlstwcx_ww, 0, sizeof s_xlstwcx_ww);
	const uintptr_t page_off = (uintptr_t)pa & ~(host_pg - 1u);
	s_xlstwcx_ww.page_lo = (uintptr_t)(low_ram + page_off);
	s_xlstwcx_ww.page_hi = s_xlstwcx_ww.page_lo + host_pg;
	s_xlstwcx_ww.target_host = (uintptr_t)(low_ram + pa);
#if defined(__APPLE__) && defined(__MACH__)
	mach_vm_address_t alias = 0;
	vm_prot_t cur_prot = 0, max_prot = 0;
	if (mach_vm_remap(mach_task_self(), &alias, (mach_vm_size_t)host_pg, 0,
	                  VM_FLAGS_ANYWHERE, mach_task_self(),
	                  (mach_vm_address_t)s_xlstwcx_ww.page_lo, FALSE,
	                  &cur_prot, &max_prot, VM_INHERIT_NONE) != KERN_SUCCESS)
		return false;
	if (mprotect((void *)(uintptr_t)alias, host_pg, PROT_READ | PROT_WRITE) != 0) {
		mach_vm_deallocate(mach_task_self(), alias, (mach_vm_size_t)host_pg);
		return false;
	}
	s_xlstwcx_ww.alias_lo = (uintptr_t)alias;
#endif
	struct sigaction sa = {};
	sa.sa_sigaction = xlstwcx_write_watch_handler;
	sa.sa_flags = SA_SIGINFO;
	sigemptyset(&sa.sa_mask);
	if (sigaction(SIGBUS, &sa, &s_xlstwcx_ww.prev_bus) != 0 ||
	    sigaction(SIGSEGV, &sa, &s_xlstwcx_ww.prev_segv) != 0) {
#if defined(__APPLE__) && defined(__MACH__)
		if (s_xlstwcx_ww.alias_lo)
			mach_vm_deallocate(mach_task_self(), (mach_vm_address_t)s_xlstwcx_ww.alias_lo,
			                   (mach_vm_size_t)host_pg);
#endif
		return false;
	}
	s_xlstwcx_ww.active = true;
	if (mprotect((void *)s_xlstwcx_ww.page_lo, host_pg, PROT_READ) != 0) {
		s_xlstwcx_ww.active = false;
		sigaction(SIGBUS, &s_xlstwcx_ww.prev_bus, NULL);
		sigaction(SIGSEGV, &s_xlstwcx_ww.prev_segv, NULL);
#if defined(__APPLE__) && defined(__MACH__)
		if (s_xlstwcx_ww.alias_lo)
			mach_vm_deallocate(mach_task_self(), (mach_vm_address_t)s_xlstwcx_ww.alias_lo,
			                   (mach_vm_size_t)host_pg);
#endif
		return false;
	}
	return true;
}

static void xlstwcx_write_watch_disarm(size_t host_pg)
{
	if (s_xlstwcx_ww.page_lo)
		mprotect((void *)s_xlstwcx_ww.page_lo, host_pg, PROT_READ | PROT_WRITE);
	s_xlstwcx_ww.active = false;
	sigaction(SIGBUS, &s_xlstwcx_ww.prev_bus, NULL);
	sigaction(SIGSEGV, &s_xlstwcx_ww.prev_segv, NULL);
#if defined(__APPLE__) && defined(__MACH__)
	if (s_xlstwcx_ww.alias_lo)
		mach_vm_deallocate(mach_task_self(), (mach_vm_address_t)s_xlstwcx_ww.alias_lo,
		                   (mach_vm_size_t)host_pg);
#endif
	memset(&s_xlstwcx_ww, 0, sizeof s_xlstwcx_ww);
}

static guest_xlate_status_t xlstwcx_unserved_once(uint32_t ea, uint32_t width, bool store,
                                                  uint32_t msr, uint8_t **host)
{
	(void)ea; (void)width; (void)store; (void)msr; (void)host;
	++s_xlstwcx_unserved_calls;
	/* Clear immediately so the inline interpreter retry (execute_stwcx)
	 * walks the real HTAB PTE rather than hitting this JIT-miss hook. */
	ns_xlate_jit_test_data = NULL;
	return GUEST_XLATE_UNSERVED;
}

bool ppc_jit_aarch64_test_xlate_stwcx(uint8_t *ram, size_t size, powerpc_registers *regs,
                                      const ppc_jit_xlate_stwcx_host *h)
{ JitCompilerState jit{};
	if (!ram || !regs || !h || !h->low_ram || !h->exec || !h->inv_cache ||
	    !h->set_pte_rw || !h->clear_fault_regs || !h->read_fault_regs)
		return false;

	const uint32_t base = jit_ram_guest_base(ram);
	const uint32_t EA = h->ea;
	const uint32_t PA = h->pa;
	const uint32_t SENTINEL = base + 0x8000u;
	const uint32_t CODE1 = base + 0x4000u;
	const uint32_t CODE2 = base + 0x5000u;
	const uint32_t CODE3 = base + 0x6000u;
	const uint32_t CODE4 = base + 0x7000u;
	const uint32_t CODE5 = base + 0x7080u;
	uint32_t *raw = (uint32_t *)(void *)regs;

	auto put_ram = [&](uint32_t addr, uint32_t w) {
		uint8_t *p = ram + (addr - base);
		p[0] = (uint8_t)(w >> 24); p[1] = (uint8_t)(w >> 16);
		p[2] = (uint8_t)(w >> 8);  p[3] = (uint8_t)w;
	};
	// This fixture holds a real data-MMU test lease. An environment flag
	// alone cannot exercise the canonical lwz/stw fallback in NS_TEST_HEX.
	if (jit_self_loop_segmented_enabled()) {
		const uint32_t pc = base + 0x7400u;
		auto scan = [&](uint32_t opcode) {
			auto add = [](unsigned rd, unsigned ra) {
				return (14u << 26) | (rd << 21) | (ra << 16) | 1u;
			};
			const uint32_t loop[] = {
				add(5, 26), add(6, 5), (11u << 26) | (26u << 16), // cmpwi r26,0
				0x40800010u, // bge over the memory arm
				(opcode << 26) | (7u << 21) | (25u << 16), add(8, 7), add(9, 8),
				add(26, 26), add(11, 26), add(12, 11),
				(11u << 26) | (26u << 16) | 65u, 0x4180ffd4u // blt to header
			};
			for (unsigned i = 0; i < sizeof loop / sizeof *loop; ++i)
				put_ram(pc + i * 4, loop[i]);
			SelfLoopPlan plan = {};
			return jit_self_loop_prescan(pc, 64, ram, size, false, false, 0, plan)
			       && plan.segmented;
		};
		const bool route = newsheep::nkdr::internal::guest_dsi_live_route_enabled();
		const bool control = scan(14), load = scan(32), store = scan(36);
		fprintf(stderr, "[JIT-XLSTWCX-SELFTEST] dsi=%d control=%d lwz=%d stw=%d\n",
		        route, control, load, store);
		if (!route || !control || load || store) return false;
	}
	auto put_low = [&](uint32_t pa, uint32_t w) {
		uint8_t *p = h->low_ram + pa;
		p[0] = (uint8_t)(w >> 24); p[1] = (uint8_t)(w >> 16);
		p[2] = (uint8_t)(w >> 8);  p[3] = (uint8_t)w;
	};
	auto get_low = [&](uint32_t pa) -> uint32_t {
		const uint8_t *p = h->low_ram + pa;
		return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
		       ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
	};
	auto flush_all = [&]() {
		guest_xlate_flush_all("xlate-stwcx-fixture");
		memset(&ns_xlate_jit_tlb, 0, sizeof ns_xlate_jit_tlb);
		ns_xlate_jit_tlb_clear_meta();
		ppc_jit_aarch64_flush();
		h->inv_cache(h->ctx);
	};
	auto prep = [&](uint32_t pc, uint32_t cr_init, uint32_t xer_so,
	                uint32_t res_valid, uint32_t res_addr, bool flush_caches) {
		if (flush_caches)
			flush_all();
		memset(raw, 0, PPCR_MSR);
		raw[PPCR_GPR(1) / 4] = base + (uint32_t)size - 0x4000u;
		raw[PPCR_GPR(4) / 4] = EA;
		raw[PPCR_GPR(5) / 4] = 0xdeadbeefu;
		raw[PPCR_CR / 4] = cr_init;
		((uint8_t *)raw)[PPCR_XER_SO] = (uint8_t)(xer_so ? 1u : 0u);
		raw[PPCR_LR / 4] = SENTINEL;
		raw[PPCR_PC / 4] = pc;
		raw[PPCR_RESERVE_VALID / 4] = res_valid;
		raw[PPCR_RESERVE_ADDR / 4] = res_addr;
		raw[PPCR_MSR / 4] = 0x00000010u;
		h->clear_fault_regs(h->ctx);
		put_low(h->kdp + 8u, 0xfeedfaceu);
		put_low(PA, 0x11223344u);
	};
	auto counts = [&](uint64_t &miss, uint64_t &fill, uint64_t &slow) {
		uint64_t c[4] = {};
		ns_xlate_jit_test_counts(c);
		miss = c[0]; fill = c[1]; slow = c[3];
	};

	const uint32_t LWARX_R3_R4 = 0x7c602028u; /* lwarx  r3, 0, r4 */
	const uint32_t STWCX_R5_R4 = 0x7ca0212du; /* stwcx. r5, 0, r4 */
	const uint32_t LI_R7_1     = 0x38e00001u; /* li     r7, 1 */
	const uint32_t LI_R7_2     = 0x38e00002u; /* li     r7, 2 */
	const uint32_t BLR         = 0x4e800020u;
	const uint32_t BNE_M8      = 0x4082fff8u; /* bne-   -8 */
	const uint32_t BNE_P40     = 0x40820040u; /* bne-   +0x40 */

	put_ram(CODE1 + 0, LWARX_R3_R4);
	put_ram(CODE1 + 4, STWCX_R5_R4);
	put_ram(CODE1 + 8, LI_R7_1);
	put_ram(CODE1 + 12, BLR);

	put_ram(CODE2 + 0, LWARX_R3_R4);
	put_ram(CODE2 + 4, BLR);

	put_ram(CODE3 + 0, STWCX_R5_R4);
	put_ram(CODE3 + 4, LI_R7_1);
	put_ram(CODE3 + 8, BLR);

	put_ram(CODE4 + 0, LWARX_R3_R4);
	put_ram(CODE4 + 4, STWCX_R5_R4);
	put_ram(CODE4 + 8, BNE_M8);
	put_ram(CODE4 + 12, LI_R7_1);
	put_ram(CODE4 + 16, BLR);

	put_ram(CODE5 + 0, STWCX_R5_R4);
	put_ram(CODE5 + 4, BNE_P40);
	put_ram(CODE5 + 8, LI_R7_1);
	put_ram(CODE5 + 12, BLR);
	put_ram(CODE5 + 0x44u, LI_R7_2);
	put_ram(CODE5 + 0x48u, BLR);

	int n_pass = 0, n_fail = 0;
	auto check_case = [&](const char *cname, bool ok, const char *detail) {
		if (ok) {
			++n_pass;
			fprintf(stderr, "[JIT-XLSTWCX-SELFTEST] case=%s PASS (%s)\n", cname, detail);
		} else {
			++n_fail;
			fprintf(stderr, "[JIT-XLSTWCX-SELFTEST] case=%s FAIL (%s)\n", cname, detail);
		}
		return ok;
	};

	const bool fast_hit_on = ns_xl_fast_hit_enabled();
	const bool cold_flush_on = ns_xl_cold_flush_enabled();
	fprintf(stderr, "[JIT-XLSTWCX-SELFTEST] config fast_hit=%d cold_flush=%d\n",
	        fast_hit_on ? 1 : 0, cold_flush_on ? 1 : 0);

	/* 1. Real PTE PP=RO (PP=3, Ks=1): both same-block and split-block lwarx; stwcx.
	 * must raise DSI with DSISR[store] rather than clearing reserve_valid and skipping. */
	ns_xlate_jit_test_data = NULL;
	h->set_pte_rw(h->ctx, false);

	/* 1a: same block (lwarx; stwcx.; li r7,1; blr) */
	{
		prep(CODE1, 0x12340000u, 0u, 0u, 0u, true);
		h->exec(h->ctx, CODE1);
		uint32_t dsisr = 0, dar = 0, srr0 = 0, srr1 = 0;
		h->read_fault_regs(h->ctx, &dsisr, &dar, &srr0, &srr1);
		const uint32_t hsave = get_low(h->kdp + 8u);
		const uint32_t mem_pa = get_low(PA);
		const uint32_t r3 = raw[PPCR_GPR(3) / 4];
		const uint32_t r7 = raw[PPCR_GPR(7) / 4];
		const uint32_t cr = raw[PPCR_CR / 4];
		const uint32_t rv = raw[PPCR_RESERVE_VALID / 4];
		char detail[160];
		snprintf(detail, sizeof detail,
		         "hsave=%08x dsisr=%08x dar=%08x srr0=%08x r3=%08x r7=%u mem=%08x rv=%u cr=%08x",
		         hsave, dsisr, dar, srr0, r3, r7, mem_pa, rv, cr);
		const bool ok = (hsave == 0u) && (dsisr == 0x0a000000u) && (dar == EA) &&
		                (srr0 == CODE1 + 4u) && (r3 == 0x11223344u) && (r7 == 0u) &&
		                (mem_pa == 0x11223344u) && (rv == 1u) && (cr == 0x12340000u);
		check_case("ro-same-block", ok, detail);
	}

	/* 1b: split block (lwarx; blr then stwcx.; li r7,1; blr) */
	{
		prep(CODE2, 0x12340000u, 0u, 0u, 0u, true);
		h->exec(h->ctx, CODE2);
		const uint32_t after_lwarx_r3 = raw[PPCR_GPR(3) / 4];
		const uint32_t after_lwarx_rv = raw[PPCR_RESERVE_VALID / 4];
		const uint32_t after_lwarx_ra = raw[PPCR_RESERVE_ADDR / 4];
		raw[PPCR_CR / 4] = 0x12340000u;
		raw[PPCR_GPR(7) / 4] = 0u;
		raw[PPCR_LR / 4] = SENTINEL;
		raw[PPCR_PC / 4] = CODE3;
		raw[PPCR_MSR / 4] = 0x00000010u;
		h->clear_fault_regs(h->ctx);
		put_low(h->kdp + 8u, 0xfeedfaceu);
		h->exec(h->ctx, CODE3);
		uint32_t dsisr = 0, dar = 0, srr0 = 0, srr1 = 0;
		h->read_fault_regs(h->ctx, &dsisr, &dar, &srr0, &srr1);
		const uint32_t hsave = get_low(h->kdp + 8u);
		const uint32_t mem_pa = get_low(PA);
		const uint32_t r7 = raw[PPCR_GPR(7) / 4];
		const uint32_t cr = raw[PPCR_CR / 4];
		const uint32_t rv = raw[PPCR_RESERVE_VALID / 4];
		char detail[192];
		snprintf(detail, sizeof detail,
		         "lwarx=(%08x,%u,%08x) hsave=%08x dsisr=%08x dar=%08x srr0=%08x r7=%u mem=%08x rv=%u cr=%08x",
		         after_lwarx_r3, after_lwarx_rv, after_lwarx_ra,
		         hsave, dsisr, dar, srr0, r7, mem_pa, rv, cr);
		const bool ok = (after_lwarx_r3 == 0x11223344u) && (after_lwarx_rv == 1u) &&
		                (after_lwarx_ra == EA) && (hsave == 0u) && (dsisr == 0x0a000000u) &&
		                (dar == EA) && (srr0 == CODE3) && (r7 == 0u) &&
		                (mem_pa == 0x11223344u) && (rv == 1u) && (cr == 0x12340000u);
		check_case("ro-split-block", ok, detail);
	}

	/* 2. Real PTE PP=RW (PP=2), TLB-miss forced to slow exit (GUEST_XLATE_UNSERVED):
	 * verify store lands iff reserve_valid && reserve_addr==EA, CR0 reflects
	 * real {0,0,EQ,XER.SO} without clobbering across emit_inline_interp_call. */
	h->set_pte_rw(h->ctx, true);
	struct SlowCase {
		const char *name;
		uint32_t rv, ra, so;
		bool want_store;
	} slow_cases[] = {
		{"rw-slow-match-so0",    1u, EA,      0u, true},
		{"rw-slow-match-so1",    1u, EA,      1u, true},
		{"rw-slow-invalid-so0",  0u, EA,      0u, false},
		{"rw-slow-invalid-so1",  0u, EA,      1u, false},
		{"rw-slow-mismatch-so0", 1u, EA + 4u, 0u, false},
		{"rw-slow-mismatch-so1", 1u, EA + 4u, 1u, false},
	};
	for (const SlowCase &sc : slow_cases) {
		prep(CODE3, 0x12340000u, sc.so, sc.rv, sc.ra, true);
		s_xlstwcx_unserved_calls = 0;
		ns_xlate_jit_test_data = xlstwcx_unserved_once;
		uint64_t m0 = 0, f0 = 0, sl0 = 0, m1 = 0, f1 = 0, sl1 = 0;
		counts(m0, f0, sl0);
		h->exec(h->ctx, CODE3);
		counts(m1, f1, sl1);
		ns_xlate_jit_test_data = NULL;
		const uint32_t mem_pa = get_low(PA);
		const uint32_t cr = raw[PPCR_CR / 4];
		const uint32_t rv = raw[PPCR_RESERVE_VALID / 4];
		const uint32_t r7 = raw[PPCR_GPR(7) / 4];
		const uint32_t hsave = get_low(h->kdp + 8u);
		const uint32_t want_cr0 = (sc.want_store ? 2u : 0u) | (sc.so ? 1u : 0u);
		const uint32_t want_cr = (want_cr0 << 28) | 0x02340000u;
		const uint32_t want_mem = sc.want_store ? 0xdeadbeefu : 0x11223344u;
		const bool route_ok = !sc.want_store ||
		                      (s_xlstwcx_unserved_calls == 1u && (m1 - m0) >= 1u && (sl1 - sl0) >= 1u);
		char detail[160];
		snprintf(detail, sizeof detail,
		         "mem=%08x cr=%08x want_cr=%08x rv=%u r7=%u hsave=%08x calls=%llu miss=%llu slow=%llu",
		         mem_pa, cr, want_cr, rv, r7, hsave,
		         (unsigned long long)s_xlstwcx_unserved_calls,
		         (unsigned long long)(m1 - m0), (unsigned long long)(sl1 - sl0));
		const bool ok = route_ok && (mem_pa == want_mem) && (cr == want_cr) &&
		                (rv == 0u) && (r7 == 1u) && (hsave == 0xfeedfaceu);
		check_case(sc.name, ok, detail);
	}

	/* 3. Real PTE PP=RW (PP=2), TLB-miss -> fast-fill served + bne- branch fusion. */
	{
		prep(CODE4, 0x12340000u, 0u, 0u, 0u, true);
		uint64_t m0 = 0, f0 = 0, sl0 = 0, m1 = 0, f1 = 0, sl1 = 0;
		counts(m0, f0, sl0);
		h->exec(h->ctx, CODE4);
		counts(m1, f1, sl1);
		const uint32_t mem_pa = get_low(PA);
		const uint32_t cr = raw[PPCR_CR / 4];
		const uint32_t rv = raw[PPCR_RESERVE_VALID / 4];
		const uint32_t r3 = raw[PPCR_GPR(3) / 4];
		const uint32_t r7 = raw[PPCR_GPR(7) / 4];
		char detail[160];
		snprintf(detail, sizeof detail,
		         "r3=%08x mem=%08x cr=%08x rv=%u r7=%u miss=%llu fill=%llu slow=%llu",
		         r3, mem_pa, cr, rv, r7,
		         (unsigned long long)(m1 - m0), (unsigned long long)(f1 - f0),
		         (unsigned long long)(sl1 - sl0));
		const bool ok = (r3 == 0x11223344u) && (mem_pa == 0xdeadbeefu) &&
		                (cr == 0x22340000u) && (rv == 0u) && (r7 == 1u) &&
		                ((m1 - m0) >= 2u) && ((f1 - f0) >= 2u) && ((sl1 - sl0) == 0u);
		check_case("rw-fill-lwarx-stwcx-bne", ok, detail);
	}

	for (int match = 0; match < 2; ++match) {
		prep(CODE5, 0x12340000u, 1u, 1u, match ? EA : (EA + 4u), true);
		uint64_t m0 = 0, f0 = 0, sl0 = 0, m1 = 0, f1 = 0, sl1 = 0;
		counts(m0, f0, sl0);
		h->exec(h->ctx, CODE5);
		counts(m1, f1, sl1);
		const uint32_t mem_pa = get_low(PA);
		const uint32_t cr = raw[PPCR_CR / 4];
		const uint32_t rv = raw[PPCR_RESERVE_VALID / 4];
		const uint32_t r7 = raw[PPCR_GPR(7) / 4];
		const uint32_t want_cr = match ? 0x32340000u : 0x12340000u;
		const uint32_t want_mem = match ? 0xdeadbeefu : 0x11223344u;
		const uint32_t want_r7 = match ? 1u : 2u;
		const bool route_ok = !match || ((m1 - m0) == 1u && (f1 - f0) == 1u && (sl1 - sl0) == 0u);
		char detail[160];
		snprintf(detail, sizeof detail,
		         "mem=%08x cr=%08x rv=%u r7=%u miss=%llu fill=%llu slow=%llu",
		         mem_pa, cr, rv, r7,
		         (unsigned long long)(m1 - m0), (unsigned long long)(f1 - f0),
		         (unsigned long long)(sl1 - sl0));
		const bool ok = route_ok && (mem_pa == want_mem) && (cr == want_cr) &&
		                (rv == 0u) && (r7 == want_r7);
		check_case(match ? "rw-fill-branch-match-so1" : "rw-skip-branch-mismatch-so1", ok, detail);
	}

	/* Red-Team Defect #2: under guest_dsi_live_route_enabled(), NS_JIT_REV_CANCEL
	 * MUST stay disabled so (lwz|lwzu)+(stw|stwu) never silently vaporize or store
	 * byte-reversed stale rT. */
	{
		bool rc_guard_ok = true;
		const uint32_t CODE_RC = base + 0x7500u;
		struct { uint32_t op0, op1; uint32_t src_off, dst_off; uint32_t exp_r3, exp_r4; const char *name; } rc_cases[3] = {
			{ 0x80a30000u, 0x90a40000u, 0u, 4u, EA,      EA + 4u, "lwz+stw"  },
			{ 0x80a30000u, 0x94a40004u, 0u, 0u, EA,      EA + 4u, "lwz+stwu" },
			{ 0x84a30004u, 0x90a40000u, 4u, 8u, EA + 4u, EA + 8u, "lwzu+stw" },
		};
		for (int ci = 0; ci < 3; ++ci) {
			const uint32_t case_pc = CODE_RC + (uint32_t)ci * 0x40u;
			put_ram(case_pc + 0u,  rc_cases[ci].op0);
			put_ram(case_pc + 4u,  rc_cases[ci].op1);
			put_ram(case_pc + 8u,  0x38a01234u); /* li r5, 0x1234 (kills r5) */
			put_ram(case_pc + 12u, BLR);
			h->inv_cache(h->ctx);
			h->set_pte_rw(h->ctx, true);
			raw[PPCR_GPR(3) / 4] = EA;
			raw[PPCR_GPR(4) / 4] = EA + rc_cases[ci].dst_off;
			raw[PPCR_GPR(5) / 4] = 0xdeadbeefu;
			raw[PPCR_LR / 4] = SENTINEL;
			raw[PPCR_PC / 4] = case_pc;
			raw[PPCR_MSR / 4] = 0x00000010u;
			h->clear_fault_regs(h->ctx);
			put_low(PA + rc_cases[ci].src_off, 0x11223344u);
			put_low(PA + ((ci == 1) ? 4u : rc_cases[ci].dst_off), 0u);
			const uint64_t p0 = s_rev_cancel_pairs;
			h->exec(h->ctx, case_pc);
			const uint32_t got_mem = get_low(PA + ((ci == 1) ? 4u : rc_cases[ci].dst_off));
			const bool ok = (s_rev_cancel_pairs == p0) && (got_mem == 0x11223344u) &&
			                (raw[PPCR_GPR(5) / 4] == 0x1234u) &&
			                (raw[PPCR_GPR(3) / 4] == rc_cases[ci].exp_r3) &&
			                (raw[PPCR_GPR(4) / 4] == rc_cases[ci].exp_r4);
			fprintf(stderr, "[JIT-XLSTWCX-SELFTEST] rev_cancel_dsi_%s=%s (pairs=%llu mem=%08x r5=%08x r3=%08x r4=%08x)\n",
			        rc_cases[ci].name, ok ? "PASS" : "FAIL",
			        (unsigned long long)(s_rev_cancel_pairs - p0),
			        got_mem, raw[PPCR_GPR(5) / 4], raw[PPCR_GPR(3) / 4], raw[PPCR_GPR(4) / 4]);
			if (!ok) rc_guard_ok = false;
		}
		if (!rc_guard_ok) return false;
	}

	/* #205: unlike independent fault and hit trials, resume this same CPU
	 * through rfi. With rS == rA, premature writeback changes the stored
	 * value and a second execution hits a guard word. We also arm a real
	 * PROT_READ hardware write-trap on PA's isolated host page to count
	 * every store transaction during the fault and rfi retry phases
	 * separately, excluding a duplicate store with the same final value.
	 *
	 * Explicit negative controls (unset in normal runs):
	 *   JIT_SELFTEST_STWU_MUTANT=dup-retry-write   (emits extra same-value stw after update)
	 *   JIT_SELFTEST_STWU_MUTANT=fault-phase-write (writes unchanged value to PA on RO fault)
	 */
	const char *stwu_mutant = getenv("JIT_SELFTEST_STWU_MUTANT");
	const bool mut_dup_retry = stwu_mutant && strcmp(stwu_mutant, "dup-retry-write") == 0;
	const bool mut_fault_write = stwu_mutant && strcmp(stwu_mutant, "fault-phase-write") == 0;
	const size_t host_pg = (size_t)sysconf(_SC_PAGESIZE);

	for (bool indexed : {false, true}) {
		const uint32_t pc = base + (indexed ? 0x7900u : 0x7800u);
		const uint32_t resume = pc + 0x40u;
		const uint32_t delta = indexed ? 8u : 4u;
		const uint32_t before = EA - delta;
		put_ram(pc, indexed ? 0x7c84296eu : 0x94840004u); // stwux r4,r4,r5 or stwu r4,4(r4)
		if (mut_dup_retry) {
			/* Duplicate same-value store to EA after r4 updated to EA (r3 == before).
			 * Final memory [PA], r4, r5, r7, and guard words stay identical to clean run;
			 * only the hardware write-count trap catches writes_retry==2. */
			put_ram(pc + 4,  0x90640000u); // stw r3, 0(r4)
			put_ram(pc + 8,  0x38e70001u); // addi r7,r7,1
			put_ram(pc + 12, BLR);
		} else {
			put_ram(pc + 4, 0x38e70001u); // addi r7,r7,1 counts completions
			put_ram(pc + 8, BLR);
		}
		put_ram(resume, 0x4c000064u); // rfi uses the fault's SRR0/SRR1
		h->set_pte_rw(h->ctx, false);
		prep(pc, 0u, 0u, 0u, 0u, true);
		raw[PPCR_GPR(3) / 4] = before;
		raw[PPCR_GPR(4) / 4] = before;
		raw[PPCR_GPR(5) / 4] = 8;
		put_low(PA - delta, 0xaabbccddu);
		put_low(PA + delta, 0x55667788u);
		auto guards_ok = [&]() {
			return raw[PPCR_GPR(5) / 4] == 8 &&
			       get_low(PA - delta) == 0xaabbccddu && get_low(PA + delta) == 0x55667788u;
		};
		const bool watch_ok = xlstwcx_write_watch_arm(h->low_ram, PA, host_pg);
		uint32_t writes_fault = 0, other_fault = 0, bad_fault = 0;
		uint32_t writes_retry = 0, other_retry = 0, bad_retry = 0, retry_val = 0;
		uint32_t dsisr = 0, dar = 0, srr0 = 0, srr1 = 0;
		uint32_t fault_ra = 0, fault_mem = 0;
		bool fault_ok = false;
		if (watch_ok) {
			h->exec(h->ctx, pc);
			if (mut_fault_write) {
				/* Same-value write to PA during RO fault leaves fault_mem == 0x11223344. */
				*(volatile uint32_t *)(h->low_ram + PA) = __builtin_bswap32(0x11223344u);
			}
			writes_fault = s_xlstwcx_ww.writes_target;
			other_fault = s_xlstwcx_ww.writes_other;
			bad_fault = s_xlstwcx_ww.bad_insn;
			h->read_fault_regs(h->ctx, &dsisr, &dar, &srr0, &srr1);
			fault_ra = raw[PPCR_GPR(4) / 4];
			fault_mem = get_low(PA);
			fault_ok = dsisr == 0x0a000000u && dar == EA && srr0 == pc &&
			           (srr1 & 0x10u) && fault_ra == before && fault_mem == 0x11223344u &&
			           raw[PPCR_GPR(7) / 4] == 0 && guards_ok() &&
			           writes_fault == 0u && other_fault == 0u && bad_fault == 0u;
			if (fault_ok) {
				s_xlstwcx_ww.writes_target = 0;
				s_xlstwcx_ww.writes_other = 0;
				s_xlstwcx_ww.last_val_be = 0;
				s_xlstwcx_ww.bad_insn = 0;
				h->set_pte_rw(h->ctx, true);
				flush_all();
				h->exec(h->ctx, resume);
				writes_retry = s_xlstwcx_ww.writes_target;
				other_retry = s_xlstwcx_ww.writes_other;
				bad_retry = s_xlstwcx_ww.bad_insn;
				retry_val = __builtin_bswap32(s_xlstwcx_ww.last_val_be);
			}
			xlstwcx_write_watch_disarm(host_pg);
		}
		const uint32_t final_ra = raw[PPCR_GPR(4) / 4];
		const uint32_t completed = raw[PPCR_GPR(7) / 4];
		char detail[288];
		snprintf(detail, sizeof detail,
		         "dsisr=%08x dar=%08x srr0=%08x srr1=%08x fault_ra=%08x fault_mem=%08x ra=%08x mem=%08x done=%u writes_fault=%u writes_retry=%u other=%u bad=%08x",
		         dsisr, dar, srr0, srr1, fault_ra, fault_mem, final_ra, get_low(PA), completed,
		         writes_fault, writes_retry, other_fault + other_retry, bad_fault | bad_retry);
		check_case(indexed ? "stwux-retry" : "stwu-retry",
		           watch_ok && fault_ok && final_ra == EA && get_low(PA) == before &&
		           completed == 1 && guards_ok() && writes_fault == 0u && writes_retry == 1u &&
		           other_retry == 0u && bad_retry == 0u && retry_val == before, detail);
	}


	ns_xlate_jit_test_data = NULL;
	fprintf(stderr, "[JIT-XLSTWCX-SELFTEST] summary pass=%d fail=%d\n", n_pass, n_fail);
	return n_fail == 0 && n_pass == 13;
}
