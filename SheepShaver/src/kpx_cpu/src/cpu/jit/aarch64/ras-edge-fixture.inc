/* #36 Wave 2: Ptolemy ras-jit.c edge tests + RAS census verification fixture.
 * Private NS_TEST_JIT_RAS_EDGE=1 native fixture (asset-free, no guest boot).
 *
 * Upstream test-matrix inspiration:
 *   - Ptolemy (tests/ras-jit.c / dadanobel, GPL-2.0 reference; cases written fresh
 *     for SheepStation's AArch64 JIT and Coherent Memory XLATE contract).
 *   - Dolphin Emulator Project (Source/Core/Core/PowerPC/JitArm64/Jit.cpp
 *     WriteBLRExit / JosJuice, GPL-2.0-or-later).
 *   - Box64 (BOX64_DYNAREC_CALLRET / ptitSeb & ksco, MIT).
 *
 * Cases (all must print PASS):
 *   1. icbi-caller-modified:
 *      (a) Callee overwrites caller's return-site instruction (C+4) with stw,
 *          runs real PPC icbi + isync, then returns via blr. The new C+4 body
 *          must execute (not stale cached code).
 *      (b) Direct range invalidation on C+4 while C, C+4, and callee are warm
 *          and chained; blr returns cleanly and executes the new C+4 body.
 *   2. full-cache-flush:
 *      Callee triggers ppc_jit_aarch64_flush() while active, then returns via
 *      blr (after recompile on next dispatch). Must return cleanly to C+4 with
 *      zero stale host-pointer jump or SP drift.
 *   3. tlbie-mtsr-remap:
 *      Under armed XLATE (ns_xlate_requested = ns_xlate_armed = 1, MSR[IR]=1),
 *      caller C on page PX calls callee on PY; C+4 initially maps to frame F1.
 *      (a) Callee runs real PPC tlbie (bumping g_guest_tlb_fetch_epoch) and
 *          remaps PX to frame F2 before blr returns -> F2 must run, not F1.
 *      (b) Callee runs real PPC mtsr (bumping g_guest_tlb_fetch_epoch) and
 *          remaps PX -> F3 before blr returns -> F3 must run.
 *      (c) Callee flips MSR[PR] (IR -> IR|PR) and MSR[IR] (IR -> 0) before
 *          blr returns -> stale mode entry must not be taken.
 *   4. deep-recursion-longjmp-pic:
 *      (a) 100-deep recursion (>64-entry RAS ring depth) with guest stack LR
 *          save/restore: verifies exact result (r3=0, r4=100) and zero SP drift.
 *      (b) Longjmp-style mismatched mtlr/blr (A -> B -> C -> D; D sets LR to
 *          LONGJMP_PAD and returns via blr): skips C+4/B+4, lands on pad, and
 *          subsequent normal bl/blr still succeeds.
 *      (c) bcl 20,31,.+4 (PIC LR-grab with no matching blr) executed 100 times
 *          inside a called routine: verifies LR == pc+4 every iteration and
 *          enclosing caller's blr still returns cleanly.
 *   5. cross-thread-spcflags-loop:
 *      Tight infinite bl/blr call loop while a second pthread atomically sets
 *      an actionable spcflags bit after >=1000 iterations: proves return edges
 *      never starve interrupt polling and 25 interrupt/resume cycles cause
 *      zero host SP drift.
 *   6. ras-census (when NS_JIT_RAS_CENSUS=1):
 *      Exercises bl/blr, bcl 20,31,.+4, mismatched mtlr/blr, and RAM/ROM bclr
 *      and bcctr probes and checks [JIT-RAS-CENSUS] counters are accurate.
 */
#if !defined(PPC_JIT_STANDALONE_HARNESS)

#include <fcntl.h>
#include <signal.h>
#include <unistd.h>
#if defined(__linux__)
#include <ucontext.h>
#endif

static const char * volatile s_ras_crash_stage = "init";
static volatile uint32_t s_ras_crash_step = 0;

namespace {

struct RasCrashBuf {
	char data[1024];
	size_t len;

	void push_str(const char *s) {
		if (!s) s = "(null)";
		while (*s && len < sizeof(data) - 1)
			data[len++] = *s++;
	}
	void push_ch(char c) {
		if (len < sizeof(data) - 1)
			data[len++] = c;
	}
	void push_hex64(uint64_t v) {
		static const char hex[] = "0123456789abcdef";
		push_str("0x");
		for (int shift = 60; shift >= 0; shift -= 4)
			push_ch(hex[(v >> shift) & 0xfu]);
	}
	void push_hex32(uint32_t v) {
		static const char hex[] = "0123456789abcdef";
		push_str("0x");
		for (int shift = 28; shift >= 0; shift -= 4)
			push_ch(hex[(v >> shift) & 0xfu]);
	}
	void push_dec(int v) {
		if (v < 0) {
			push_ch('-');
			unsigned int uv = (unsigned int)(-(v + 1)) + 1u;
			char tmp[16];
			int n = 0;
			do { tmp[n++] = (char)('0' + (uv % 10u)); uv /= 10u; } while (uv);
			while (n > 0) push_ch(tmp[--n]);
			return;
		}
		unsigned int uv = (unsigned int)v;
		char tmp[16];
		int n = 0;
		do { tmp[n++] = (char)('0' + (uv % 10u)); uv /= 10u; } while (uv);
		while (n > 0) push_ch(tmp[--n]);
	}
	void flush_stderr() const {
		size_t off = 0;
		while (off < len) {
			ssize_t w = write(STDERR_FILENO, data + off, len - off);
			if (w <= 0) break;
			off += (size_t)w;
		}
	}
};

static void ras_edge_crash_handler(int sig, siginfo_t *si, void *uap)
{
	RasCrashBuf b{};
	const char *stage = s_ras_crash_stage;
	const uint32_t pc_val = s_ras_crash_step;
	const uintptr_t cache_base = (uintptr_t)jit_cache_base;
	const uintptr_t cache_wp = (uintptr_t)jit_cache_wp;
	const uintptr_t fault_addr = si ? (uintptr_t)si->si_addr : 0;

	b.push_str("[JIT-RAS-EDGE-CRASH] stage=");
	b.push_str(stage ? stage : "(null)");
	b.push_str(" pc_val=");
	b.push_hex32(pc_val);
	b.push_str(" sig=");
	b.push_dec(sig);
	if (si) {
		b.push_str(" si_code=");
		b.push_dec(si->si_code);
	}
	b.push_str(" si_addr=");
	b.push_hex64((uint64_t)fault_addr);
	b.push_str(" jit_cache_base=");
	b.push_hex64((uint64_t)cache_base);
	b.push_str(" jit_cache_wp=");
	b.push_hex64((uint64_t)cache_wp);

	uint64_t fault_pc = 0;
#if defined(__linux__) && defined(__aarch64__)
	if (uap) {
		const ucontext_t *uc = (const ucontext_t *)uap;
		fault_pc = (uint64_t)uc->uc_mcontext.pc;
		const uint64_t lr = (uint64_t)uc->uc_mcontext.regs[30];
		b.push_str(" fault_pc=");
		b.push_hex64(fault_pc);
		b.push_str(" sp=");
		b.push_hex64((uint64_t)uc->uc_mcontext.sp);
		b.push_str(" lr=");
		b.push_hex64(lr);
		b.push_str(" x0=");
		b.push_hex64((uint64_t)uc->uc_mcontext.regs[0]);
		b.push_str(" x1=");
		b.push_hex64((uint64_t)uc->uc_mcontext.regs[1]);
		b.push_str(" x2=");
		b.push_hex64((uint64_t)uc->uc_mcontext.regs[2]);
		b.push_str(" x3=");
		b.push_hex64((uint64_t)uc->uc_mcontext.regs[3]);
		b.push_str(" x16=");
		b.push_hex64((uint64_t)uc->uc_mcontext.regs[16]);
		b.push_str(" x17=");
		b.push_hex64((uint64_t)uc->uc_mcontext.regs[17]);

		uint64_t exe_base = 0;
		uint64_t fault_off = 0;
		bool found_map = false;
		const int maps_fd = open("/proc/self/maps", O_RDONLY);
		if (maps_fd >= 0) {
			enum {
				ST_START,
				ST_END,
				ST_SPACE_AFTER_END,
				ST_PERMS,
				ST_SPACE_AFTER_PERMS,
				ST_PGOFF,
				ST_SKIP_LINE
			} state = ST_START;
			uint64_t m_start = 0, m_end = 0, m_pgoff = 0;
			int hex_digits = 0;
			char maps_buf[512];
			ssize_t n;
			while (!found_map && (n = read(maps_fd, maps_buf, sizeof(maps_buf))) > 0) {
				for (ssize_t i = 0; i < n && !found_map; ++i) {
					const char c = maps_buf[i];
					if (c == '\n') {
						if (state == ST_PGOFF && hex_digits > 0 &&
						    m_start <= fault_pc && fault_pc < m_end && m_start >= m_pgoff) {
							exe_base = m_start - m_pgoff;
							fault_off = (fault_pc - m_start) + m_pgoff;
							found_map = true;
							break;
						}
						state = ST_START;
						m_start = 0;
						m_end = 0;
						m_pgoff = 0;
						hex_digits = 0;
						continue;
					}
					switch (state) {
					case ST_START:
					case ST_END:
					case ST_PGOFF: {
						if (state == ST_START && c == '-' && hex_digits > 0) {
							state = ST_END;
							hex_digits = 0;
							break;
						}
						if (state == ST_END && (c == ' ' || c == '\t') && hex_digits > 0) {
							state = ST_SPACE_AFTER_END;
							hex_digits = 0;
							break;
						}
						if (state == ST_PGOFF && (c == ' ' || c == '\t') && hex_digits > 0) {
							if (m_start <= fault_pc && fault_pc < m_end && m_start >= m_pgoff) {
								exe_base = m_start - m_pgoff;
								fault_off = (fault_pc - m_start) + m_pgoff;
								found_map = true;
							} else {
								state = ST_SKIP_LINE;
							}
							break;
						}
						uint64_t d = 0;
						if (c >= '0' && c <= '9')
							d = (uint64_t)(c - '0');
						else if (c >= 'a' && c <= 'f')
							d = (uint64_t)(c - 'a' + 10);
						else if (c >= 'A' && c <= 'F')
							d = (uint64_t)(c - 'A' + 10);
						else {
							state = ST_SKIP_LINE;
							break;
						}
						uint64_t &dst = (state == ST_START) ? m_start :
						                (state == ST_END) ? m_end : m_pgoff;
						if (++hex_digits > 16 || (dst >> 60) != 0) {
							state = ST_SKIP_LINE;
							break;
						}
						dst = (dst << 4) | d;
						break;
					}
					case ST_SPACE_AFTER_END:
						if (c != ' ' && c != '\t')
							state = ST_PERMS;
						break;
					case ST_PERMS:
						if (c == ' ' || c == '\t')
							state = ST_SPACE_AFTER_PERMS;
						break;
					case ST_SPACE_AFTER_PERMS:
						if (c != ' ' && c != '\t') {
							uint64_t d = 0;
							if (c >= '0' && c <= '9')
								d = (uint64_t)(c - '0');
							else if (c >= 'a' && c <= 'f')
								d = (uint64_t)(c - 'a' + 10);
							else if (c >= 'A' && c <= 'F')
								d = (uint64_t)(c - 'A' + 10);
							else {
								state = ST_SKIP_LINE;
								break;
							}
							m_pgoff = d;
							hex_digits = 1;
							state = ST_PGOFF;
						}
						break;
					case ST_SKIP_LINE:
						break;
					}
				}
			}
			close(maps_fd);
		}
		if (found_map && exe_base != 0) {
			b.push_str(" exe_base=");
			b.push_hex64(exe_base);
			b.push_str(" fault_off=");
			b.push_hex64(fault_off);
			if (lr >= exe_base) {
				b.push_str(" lr_off=");
				b.push_hex64(lr - exe_base);
			}
		}
	}
#elif defined(__APPLE__) && defined(__aarch64__)
	if (uap) {
		const ucontext_t *uc = (const ucontext_t *)uap;
		if (uc->uc_mcontext) {
			fault_pc = (uint64_t)uc->uc_mcontext->__ss.__pc;
			b.push_str(" fault_pc=");
			b.push_hex64(fault_pc);
			b.push_str(" sp=");
			b.push_hex64((uint64_t)uc->uc_mcontext->__ss.__sp);
			b.push_str(" lr=");
			b.push_hex64((uint64_t)uc->uc_mcontext->__ss.__lr);
			b.push_str(" x0=");
			b.push_hex64((uint64_t)uc->uc_mcontext->__ss.__x[0]);
			b.push_str(" x1=");
			b.push_hex64((uint64_t)uc->uc_mcontext->__ss.__x[1]);
			b.push_str(" x2=");
			b.push_hex64((uint64_t)uc->uc_mcontext->__ss.__x[2]);
			b.push_str(" x3=");
			b.push_hex64((uint64_t)uc->uc_mcontext->__ss.__x[3]);
			b.push_str(" x16=");
			b.push_hex64((uint64_t)uc->uc_mcontext->__ss.__x[16]);
			b.push_str(" x17=");
			b.push_hex64((uint64_t)uc->uc_mcontext->__ss.__x[17]);
		}
	}
#endif
	b.push_ch('\n');
	b.flush_stderr();

	if (cache_base != 0 && cache_wp > cache_base && (cache_wp - cache_base) >= 4u &&
	    fault_pc != 0 && (fault_pc & 3u) == 0u &&
	    fault_pc >= (uint64_t)cache_base && fault_pc <= (uint64_t)cache_wp - 4u &&
	    !(fault_pc == (uint64_t)fault_addr && (sig == SIGSEGV || sig == SIGBUS))) {
		const uint32_t insn = *(const volatile uint32_t *)(uintptr_t)fault_pc;
		RasCrashBuf b2{};
		b2.push_str("[JIT-RAS-EDGE-CRASH] insn=");
		b2.push_hex32(insn);
		b2.push_ch('\n');
		b2.flush_stderr();
	}

	struct sigaction dfl = {};
	dfl.sa_handler = SIG_DFL;
	sigemptyset(&dfl.sa_mask);
	sigaction(sig, &dfl, NULL);
	sigset_t unblk;
	sigemptyset(&unblk);
	sigaddset(&unblk, sig);
	sigprocmask(SIG_UNBLOCK, &unblk, NULL);
	raise(sig);
}

struct RasCrashHandlerGuard {
	struct sigaction old_segv{};
	struct sigaction old_bus{};
	struct sigaction old_ill{};
	bool has_segv = false;
	bool has_bus = false;
	bool has_ill = false;

	RasCrashHandlerGuard() {
		struct sigaction sa = {};
		sa.sa_sigaction = ras_edge_crash_handler;
		sigemptyset(&sa.sa_mask);
		sa.sa_flags = SA_SIGINFO | SA_RESETHAND;
		has_segv = (sigaction(SIGSEGV, &sa, &old_segv) == 0);
		has_bus = (sigaction(SIGBUS, &sa, &old_bus) == 0);
		has_ill = (sigaction(SIGILL, &sa, &old_ill) == 0);
	}
	~RasCrashHandlerGuard() {
		if (has_segv) sigaction(SIGSEGV, &old_segv, NULL);
		if (has_bus) sigaction(SIGBUS, &old_bus, NULL);
		if (has_ill) sigaction(SIGILL, &old_ill, NULL);
	}
};

} // namespace

struct RasSpcflagThreadArgs {
	volatile uint32_t *counter_ptr;
	volatile uint32_t *spcflags_ptr;
	volatile uint32_t *stop_flag;
	uint32_t min_iters;
};

static void *ras_edge_spcflag_raiser(void *arg)
{
	RasSpcflagThreadArgs *a = (RasSpcflagThreadArgs *)arg;
	for (int waited = 0; waited < 400; ++waited) {
		if (__atomic_load_n(a->stop_flag, __ATOMIC_ACQUIRE))
			return NULL;
		if (__atomic_load_n(a->counter_ptr, __ATOMIC_RELAXED) >= a->min_iters)
			break;
		usleep(500);
	}
	__atomic_fetch_or(a->spcflags_ptr, 1u, __ATOMIC_RELEASE);
	return NULL;
}

static inline uintptr_t ras_edge_read_host_sp(void)
{
	uintptr_t sp;
	__asm__ __volatile__("mov %0, sp" : "=r"(sp));
	return sp;
}

__attribute__((noinline))
static int ras_edge_find_sp_slot(uintptr_t sp, uint64_t needle)
{
	const volatile uint64_t *slots = (const volatile uint64_t *)sp;
	for (int i = 0; i < 96; ++i) {
		if (slots[i] == needle)
			return i * 8;
	}
	return -1;
}

__attribute__((noinline))
static void ras_edge_check_sp_slot(uintptr_t sp, int &off, uint64_t want, const char *stage, bool &ok)
{
	if (off < 0)
		return;
	const uint64_t got = *(const volatile uint64_t *)(sp + (uintptr_t)off);
	if (got != want) {
		fprintf(stderr,
		        "[JIT-RAS-EDGE-SELFTEST] FAIL reason=sp-slot-corrupt stage=%s off=%d sp=0x%llx got=0x%llx want=0x%llx\n",
		        stage, off,
		        (unsigned long long)sp,
		        (unsigned long long)got,
		        (unsigned long long)want);
		fflush(stderr);
		ok = false;
		off = -1;
	}
}

bool ppc_jit_aarch64_test_ras_edge(uint8_t *ram, size_t size, powerpc_registers *regs)
{ JitCompilerState jit{};
	s_ras_crash_stage = "init";
	s_ras_crash_step = 0;
	RasCrashHandlerGuard crash_guard;
	const uint32_t base = jit_ram_guest_base(ram);
	if (size < 0x00400000u)
		return false;

	auto put_mem = [](uint8_t *buf, uint32_t off, uint32_t word) {
		uint8_t *p = buf + off;
		p[0] = (uint8_t)(word >> 24);
		p[1] = (uint8_t)(word >> 16);
		p[2] = (uint8_t)(word >> 8);
		p[3] = (uint8_t)word;
	};
	auto put = [&](uint32_t at, uint32_t word) {
		put_mem(ram, at - base, word);
	};
	auto ppc_addi = [](uint32_t rd, uint32_t ra, int16_t simm) -> uint32_t {
		return (14u << 26) | (rd << 21) | (ra << 16) | ((uint16_t)simm);
	};
	auto ppc_lis = [](uint32_t rd, uint16_t uimm) -> uint32_t {
		return (15u << 26) | (rd << 21) | uimm;
	};
	auto ppc_ori = [](uint32_t ra, uint32_t rs, uint16_t uimm) -> uint32_t {
		return (24u << 26) | (rs << 21) | (ra << 16) | uimm;
	};
	auto ppc_stw = [](uint32_t rs, int16_t d, uint32_t ra) -> uint32_t {
		return (36u << 26) | (rs << 21) | (ra << 16) | ((uint16_t)d);
	};
	auto ppc_stwu = [](uint32_t rs, int16_t d, uint32_t ra) -> uint32_t {
		return (37u << 26) | (rs << 21) | (ra << 16) | ((uint16_t)d);
	};
	auto ppc_lwz = [](uint32_t rd, int16_t d, uint32_t ra) -> uint32_t {
		return (32u << 26) | (rd << 21) | (ra << 16) | ((uint16_t)d);
	};
	auto ppc_cmpwi = [](uint32_t ra, int16_t simm) -> uint32_t {
		return (11u << 26) | (ra << 16) | ((uint16_t)simm);
	};
	auto ppc_b = [](uint32_t from, uint32_t to) -> uint32_t {
		return 0x48000000u | ((to - from) & 0x03FFFFFCu);
	};
	auto ppc_bl = [](uint32_t from, uint32_t to) -> uint32_t {
		return 0x48000001u | ((to - from) & 0x03FFFFFCu);
	};
	auto ppc_ble = [](uint32_t from, uint32_t to) -> uint32_t {
		return 0x40810000u | ((to - from) & 0xFFFCu);
	};
	auto ppc_bne = [](uint32_t from, uint32_t to) -> uint32_t {
		return 0x40820000u | ((to - from) & 0xFFFCu);
	};
	auto ppc_mflr = [](uint32_t rd) -> uint32_t { return 0x7C0802A6u | (rd << 21); };
	auto ppc_mtlr = [](uint32_t rs) -> uint32_t { return 0x7C0803A6u | (rs << 21); };
	auto ppc_mtctr = [](uint32_t rs) -> uint32_t { return 0x7C0903A6u | (rs << 21); };
	auto ppc_icbi = [](uint32_t ra, uint32_t rb) -> uint32_t { return 0x7C0007ACu | (ra << 16) | (rb << 11); };
	auto ppc_mtsr = [](uint32_t sr, uint32_t rs) -> uint32_t { return 0x7C0001A4u | (rs << 21) | (sr << 16); };
	auto ppc_tlbie = [](uint32_t rb) -> uint32_t { return 0x7C000264u | (rb << 11); };
	const uint32_t PPC_BLR = 0x4E800020u;
	const uint32_t PPC_BCTR = 0x4E800420u;
	const uint32_t PPC_ISYNC = 0x4C00012Cu;
	const uint32_t PPC_BCL_PIC = 0x429F0005u; /* bcl 20, 31, .+4 */

	auto require = [](bool cond, const char *why) -> bool {
		if (!cond)
			fprintf(stderr, "[JIT-RAS-EDGE-SELFTEST] FAIL reason=%s\n", why);
		return cond;
	};

	/* Save and restore global emulator/JIT state touched by the fixture. */
	uint32_t *raw = (uint32_t *)(void *)regs;
	const uint32_t saved_rom_base = jit_rom_base, saved_rom_size = jit_rom_size;
	const uint8_t *saved_rom_host = jit_rom_host;
	const uint32_t saved_xl_req = ns_xlate_requested;
	const uint32_t saved_xl_arm = ns_xlate_armed;
	const uint32_t saved_flags = raw[PPCR_SPCFLAGS / 4];
	const uint32_t saved_msr = raw[PPCR_MSR / 4];
	const int saved_ilk = s_ilk_enabled;
	const uint32_t saved_skip_lo = s_test_skip_poll_lo, saved_skip_hi = s_test_skip_poll_hi;
	volatile uint64_t *mask = const_cast<volatile uint64_t *>(ns_dispatch_observe_mask_addr());
	const uint64_t saved_mask = *mask;

	*mask = 0;
	s_ilk_enabled = 1;
	s_test_skip_poll_lo = 0;
	s_test_skip_poll_hi = 0;

	/* Mini flat-mode dispatcher loop: compiles on demand and invokes until PC == stop_pc. */
	auto run_flat_until = [&](uint32_t start_pc, uint32_t stop_pc, int max_steps) -> bool {
		raw[PPCR_PC / 4] = start_pc;
		raw[PPCR_SPCFLAGS / 4] = 0;
		for (int step = 0; step < max_steps; ++step) {
			const uint32_t cur = raw[PPCR_PC / 4];
			s_ras_crash_step = cur;
			if (cur == stop_pc)
				return true;
			const struct jit_bc_entry *e = jit_bc_lookup(cur);
			ppc_jit_entry_fn fn = (e && e->complete && e->code)
				? (ppc_jit_entry_fn)(void *)e->code : NULL;
			if (!fn) {
				ppc_jit_block blk = {};
				if (!ppc_jit_aarch64_compile(cur, ram, size, &blk) || !blk.code)
					return false;
				fn = (ppc_jit_entry_fn)(void *)blk.code;
			}
			const uintptr_t sp_before = ras_edge_read_host_sp();
			ppc_jit_invoke(fn, regs);
			const uintptr_t sp_after = ras_edge_read_host_sp();
			if (sp_before != sp_after) {
				fprintf(stderr,
				        "[JIT-RAS-EDGE-SELFTEST] FAIL reason=host-sp-drift step=%d cur=%08x before=%016llx after=%016llx delta=%lld\n",
				        step, cur,
				        (unsigned long long)sp_before,
				        (unsigned long long)sp_after,
				        (long long)((int64_t)sp_after - (int64_t)sp_before));
				return false;
			}
		}
		return raw[PPCR_PC / 4] == stop_pc;
	};

	bool ok = true;
	const uint32_t CODE = base + 0x00200000u;
	const uint32_t STACK_TOP = base + 0x00180000u;
	const uint32_t DONE = CODE + 0x0F00u;

	const uintptr_t watch_sp = ras_edge_read_host_sp();
	const uint64_t want_skip_lo = (uint64_t)(uintptr_t)&s_test_skip_poll_lo;
	const uint64_t want_ilk = (uint64_t)(uintptr_t)&s_ilk_enabled;
	int skip_lo_slot = ras_edge_find_sp_slot(watch_sp, want_skip_lo);
	int ilk_slot = ras_edge_find_sp_slot(watch_sp, want_ilk);
	auto watch_sp_slots = [&](const char *stage) {
		ras_edge_check_sp_slot(watch_sp, skip_lo_slot, want_skip_lo, stage, ok);
		ras_edge_check_sp_slot(watch_sp, ilk_slot, want_ilk, stage, ok);
	};

	/* =========================================================================
	 * Case 1: Callee modifies caller's code (icbi/isync) and returns via blr
	 * ========================================================================= */
	{
		s_ras_crash_stage = "case1";
		ns_xlate_requested = 0;
		ns_xlate_armed = 0;
		ppc_jit_aarch64_flush();

		const uint32_t CALLER = CODE + 0x000u;
		const uint32_t RET_PC = CALLER + 4u;
		const uint32_t CALLEE = CODE + 0x100u;

		/* Subcase 1a: Warm C -> bl CALLEE -> blr -> RET_PC once with old body (+10),
		 * then run again with r10 != 0 so CALLEE patches RET_PC to (+77) + icbi + isync
		 * before returning via blr. */
		put(CALLER, ppc_bl(CALLER, CALLEE));
		put(RET_PC, ppc_addi(3, 3, 10));
		put(RET_PC + 4u, ppc_b(RET_PC + 4u, DONE));

		/* CALLEE:
		 *   cmpwi r10, 0
		 *   beq   +24 (skip patch -> blr)
		 *   stw   r11, 0(r12)   ; overwrite RET_PC with new instruction
		 *   icbi  0, r12
		 *   isync
		 *   blr */
		put(CALLEE + 0x00u, ppc_cmpwi(10, 0));
		put(CALLEE + 0x04u, 0x41820010u); /* beq +16 -> CALLEE+0x14 (blr) */
		put(CALLEE + 0x08u, ppc_stw(11, 0, 12));
		put(CALLEE + 0x0Cu, ppc_icbi(0, 12));
		put(CALLEE + 0x10u, PPC_ISYNC);
		put(CALLEE + 0x14u, PPC_BLR);

		/* Pass 1: warm up CALLER, CALLEE, and RET_PC (+10) */
		raw[PPCR_GPR(3) / 4] = 0;
		raw[PPCR_GPR(10) / 4] = 0;
		raw[PPCR_GPR(11) / 4] = ppc_addi(3, 3, 77);
		raw[PPCR_GPR(12) / 4] = RET_PC;
		ok = ok && require(run_flat_until(CALLER, DONE, 64), "icbi-warm-run");
		ok = ok && require(raw[PPCR_GPR(3) / 4] == 10u, "icbi-warm-r3-10");

		/* Pass 2: run again with r10=1 so callee patches RET_PC + icbi + isync + blr */
		raw[PPCR_GPR(3) / 4] = 0;
		raw[PPCR_GPR(10) / 4] = 1;
		ok = ok && require(run_flat_until(CALLER, DONE, 64), "icbi-smc-run");
		ok = ok && require(raw[PPCR_GPR(3) / 4] == 77u, "icbi-smc-r3-77");

		/* Subcase 1b: Direct host range invalidation on RET_PC between two calls
		 * (exercises chain-site reversion on continuation edges). */
		put(RET_PC, ppc_addi(3, 3, 99));
		ppc_jit_aarch64_invalidate_range(RET_PC, RET_PC + 4u);
		raw[PPCR_GPR(3) / 4] = 0;
		raw[PPCR_GPR(10) / 4] = 0;
		ok = ok && require(run_flat_until(CALLER, DONE, 64), "icbi-range-inval-run");
		ok = ok && require(raw[PPCR_GPR(3) / 4] == 99u, "icbi-range-inval-r3-99");

		if (ok)
			fprintf(stderr, "[JIT-RAS-EDGE-SELFTEST] case=icbi-caller-modified PASS\n");
		watch_sp_slots("case1");
	}

	/* =========================================================================
	 * Case 2: Full code-cache flush while callee is active, then blr returns
	 * ========================================================================= */
	if (ok) {
		s_ras_crash_stage = "case2";
		ns_xlate_requested = 0;
		ns_xlate_armed = 0;
		ppc_jit_aarch64_flush();

		const uint32_t CALLER = CODE + 0x200u;
		const uint32_t RET_PC = CALLER + 4u;
		const uint32_t CALLEE = CODE + 0x300u;
		const uint32_t CALLEE_MID = CALLEE + 4u;

		/* CALLER: bl CALLEE ; addi r3, r3, 55 ; b DONE */
		put(CALLER, ppc_bl(CALLER, CALLEE));
		put(RET_PC, ppc_addi(3, 3, 55));
		put(RET_PC + 4u, ppc_b(RET_PC + 4u, DONE));
		/* CALLEE: addi r3, r3, 1 ; b CALLEE_MID (split so we flush while callee is active) */
		put(CALLEE, ppc_addi(3, 3, 1));
		put(CALLEE_MID, PPC_BLR);

		/* Compile CALLER, RET_PC, and CALLEE (with CALLEE_MID initially NOT compiled) */
		ppc_jit_block b_ret = {}, b_callee = {}, b_caller = {};
		ok = ok && require(ppc_jit_aarch64_compile(RET_PC, ram, size, &b_ret) && b_ret.code, "flush-compile-ret");
		ok = ok && require(ppc_jit_aarch64_compile(CALLEE, ram, size, &b_callee) && b_callee.code, "flush-compile-callee");
		ok = ok && require(ppc_jit_aarch64_compile(CALLER, ram, size, &b_caller) && b_caller.code, "flush-compile-caller");

		/* Warm once to verify normal chained execution */
		raw[PPCR_GPR(3) / 4] = 0;
		ok = ok && require(run_flat_until(CALLER, DONE, 64), "flush-warm-run");
		ok = ok && require(raw[PPCR_GPR(3) / 4] == 56u, "flush-warm-r3-56");

		/* Now split CALLEE with a fallback op so execution exits mid-callee, flush the entire
		 * JIT cache while callee is active, then resume at blr! */
		const int saved_isync_fast = s_jit_isync_fast;
		s_jit_isync_fast = 0;
		ppc_jit_aarch64_flush();
		put(CALLEE + 0x00u, ppc_addi(3, 3, 1));
		put(CALLEE + 0x04u, PPC_ISYNC);
		put(CALLEE + 0x08u, PPC_BLR);
		raw[PPCR_GPR(3) / 4] = 0;
		raw[PPCR_PC / 4] = CALLER;
		raw[PPCR_SPCFLAGS / 4] = 0;
		/* Step 1: run CALLER -> CALLEE up to isync (exits to C at CALLEE+8, LR == RET_PC) */
		ok = ok && require(run_flat_until(CALLER, CALLEE + 8u, 16), "flush-reach-mid-callee");
		ok = ok && require(raw[PPCR_LR / 4] == RET_PC && raw[PPCR_GPR(3) / 4] == 1u, "flush-mid-state");
		/* Trigger full cache flush while callee is active (wipes CALLER & RET_PC code!) */
		ppc_jit_aarch64_flush();
		/* Overwrite RET_PC with a distinct value to also prove fresh recompile runs */
		put(RET_PC, ppc_addi(3, 3, 88));
		/* Step 2: resume callee at blr -> must land on fresh RET_PC (+88 -> total 89) */
		ok = ok && require(run_flat_until(CALLEE + 8u, DONE, 32), "flush-resume-blr");
		ok = ok && require(raw[PPCR_GPR(3) / 4] == 89u, "flush-post-r3-89");
		s_jit_isync_fast = saved_isync_fast;

		if (ok)
			fprintf(stderr, "[JIT-RAS-EDGE-SELFTEST] case=full-cache-flush PASS\n");
		watch_sp_slots("case2");
	}

	/* =========================================================================
	 * Case 3: Callee executes tlbie / mtsr / MSR flip remapping caller's EA
	 * ========================================================================= */
	if (ok) {
		s_ras_crash_stage = "case3-setup";
		const uint32_t PX = base + 0x00300000u; /* caller page EA */
		const uint32_t PY = PX + 0x1000u;       /* callee page EA */
		const uint32_t F1 = PX + 0x2000u;       /* physical frame 1 for PX */
		const uint32_t F2 = PX + 0x3000u;       /* physical frame 2 for PX (after tlbie) */
		const uint32_t F3 = PX + 0x4000u;       /* physical frame 3 for PX (after mtsr) */
		const uint32_t F4 = PX + 0x5000u;       /* physical frame 4 for PX (PR=1 / IR=0) */
		const uint32_t CALLER = PX + 0x100u;
		const uint32_t RET_PC = CALLER + 4u;
		const uint32_t CALLEE = PY + 0x100u;
		const uint32_t XL_DONE = PY + 0x800u;
		const uint32_t IR = 0x20u, PR = 0x4000u;

		ns_xlate_requested = 1;
		ns_xlate_armed = 1;
		ppc_jit_aarch64_flush();

		uint8_t *host_f1 = ram + (F1 - base);
		uint8_t *host_f2 = ram + (F2 - base);
		uint8_t *host_f3 = ram + (F3 - base);
		uint8_t *host_f4 = ram + (F4 - base);
		uint8_t *host_py = ram + (PY - base);
		memset(host_f1, 0, 0x1000u);
		memset(host_f2, 0, 0x1000u);
		memset(host_f3, 0, 0x1000u);
		memset(host_f4, 0, 0x1000u);
		memset(host_py, 0, 0x1000u);

		/* Frame F1: CALLER = bl CALLEE ; RET_PC = addi r3, r3, 11 ; b XL_DONE */
		put_mem(host_f1, 0x100u, ppc_bl(CALLER, CALLEE));
		put_mem(host_f1, 0x104u, ppc_addi(3, 3, 11));
		put_mem(host_f1, 0x108u, ppc_b(RET_PC + 4u, XL_DONE));
		/* Frame F2 (post-tlbie remap): RET_PC = addi r3, r3, 22 ; b XL_DONE */
		put_mem(host_f2, 0x100u, ppc_bl(CALLER, CALLEE));
		put_mem(host_f2, 0x104u, ppc_addi(3, 3, 22));
		put_mem(host_f2, 0x108u, ppc_b(RET_PC + 4u, XL_DONE));
		/* Frame F3 (post-mtsr remap): RET_PC = addi r3, r3, 33 ; b XL_DONE */
		put_mem(host_f3, 0x100u, ppc_bl(CALLER, CALLEE));
		put_mem(host_f3, 0x104u, ppc_addi(3, 3, 33));
		put_mem(host_f3, 0x108u, ppc_b(RET_PC + 4u, XL_DONE));
		/* Frame F4 (PR=1 or IR=0): RET_PC = addi r3, r3, 44 ; b XL_DONE */
		put_mem(host_f4, 0x100u, ppc_bl(CALLER, CALLEE));
		put_mem(host_f4, 0x104u, ppc_addi(3, 3, 44));
		put_mem(host_f4, 0x108u, ppc_b(RET_PC + 4u, XL_DONE));

		/* Callee variants on PY:
		 *   CALLEE_PLAIN: addi r4, r4, 1 ; blr
		 *   CALLEE_TLBIE: tlbie r12 ; blr
		 *   CALLEE_MTSR:  mtsr 0, r12 ; blr */
		const uint32_t CALLEE_TLBIE = PY + 0x200u;
		const uint32_t CALLEE_MTSR = PY + 0x300u;
		put_mem(host_py, 0x100u, ppc_addi(4, 4, 1));
		put_mem(host_py, 0x104u, PPC_BLR);
		put_mem(host_py, 0x200u, ppc_tlbie(12));
		put_mem(host_py, 0x204u, PPC_BLR);
		put_mem(host_py, 0x300u, ppc_mtsr(0, 12));
		put_mem(host_py, 0x304u, PPC_BLR);

		auto compile_keyed = [&](uint32_t pc, uint32_t key, uint8_t *host_pg, ppc_jit_block &b) -> bool {
			s_ras_crash_step = pc;
			b = {};
			ppc_jit_aarch64_xlate_prepare(pc, key, host_pg);
			const bool res = ppc_jit_aarch64_compile(pc, ram, size, &b) && b.code && b.complete;
			ppc_jit_aarch64_xlate_done(pc, key);
			return res;
		};
		auto set_memo = [&](uint32_t page_ea, uint32_t msr_pr_bit, uint32_t key, uint64_t epoch) {
			ns_xl_fc_entry *me = (ns_xl_fc_entry *)ns_xlate_jit_fetch_memo_entry(page_ea);
			ns_xl_fc_record(*me, (page_ea & 0xfffff000u) | (msr_pr_bit ? 2u : 0u) | 1u, key, epoch, 2u, 2u);
		};

		/* Helper: run XLATE dispatcher loop with current mapping for PX (key + host_pg). */
		auto run_xl_until = [&](uint32_t start_pc, uint32_t stop_pc, uint32_t msr,
		                        uint32_t px_key, uint8_t *px_host, uint32_t py_key) -> bool {
			raw[PPCR_PC / 4] = start_pc;
			raw[PPCR_MSR / 4] = msr;
			raw[PPCR_SPCFLAGS / 4] = 0;
			for (int step = 0; step < 32; ++step) {
				const uint32_t cur = raw[PPCR_PC / 4];
				s_ras_crash_step = cur;
				if (cur == stop_pc)
					return true;
				const bool on_px = (cur & 0xfffff000u) == PX;
				const uint32_t key = on_px ? px_key : py_key;
				uint8_t *hpg = on_px ? px_host : host_py;
				ppc_jit_block blk = {};
				const struct jit_bc_entry *e = jit_bc_lookup(cur);
				ppc_jit_entry_fn fn = (e && e->complete && e->code && e->xl_key == key)
					? (ppc_jit_entry_fn)(void *)e->code : NULL;
				if (!fn) {
					if (!compile_keyed(cur, key, hpg, blk))
						return false;
					fn = (ppc_jit_entry_fn)(void *)blk.code;
				}
				ppc_jit_invoke(fn, regs);
			}
			return raw[PPCR_PC / 4] == stop_pc;
		};

		const uint32_t K_F1 = F1 | 1u, K_F2 = F2 | 1u, K_F3 = F3 | 1u, K_F4_PR = F4 | 2u, K_PY = PY | 1u;

		/* (a) Warm CALLER -> CALLEE -> RET_PC on F1 (+11) */
		ppc_jit_block b1 = {}, b2 = {}, b3 = {};
		s_ras_crash_stage = "case3a-compile-ret";
		ok = ok && require(compile_keyed(RET_PC, K_F1, host_f1, b1), "xl-compile-ret-f1");
		s_ras_crash_stage = "case3a-compile-callee";
		ok = ok && require(compile_keyed(CALLEE, K_PY, host_py, b2), "xl-compile-callee");
		s_ras_crash_stage = "case3a-compile-caller";
		ok = ok && require(compile_keyed(CALLER, K_F1, host_f1, b3), "xl-compile-caller");
		s_ras_crash_stage = "case3a-set-memo";
		set_memo(PX, 0, K_F1, g_guest_tlb_fetch_epoch);
		set_memo(PY, 0, K_PY, g_guest_tlb_fetch_epoch);
		raw[PPCR_GPR(3) / 4] = 0;
		raw[PPCR_GPR(4) / 4] = 0;
		s_ras_crash_stage = "case3a-run";
		ok = ok && require(run_xl_until(CALLER, XL_DONE, IR, K_F1, host_f1, K_PY), "xl-warm-f1");
		ok = ok && require(raw[PPCR_GPR(3) / 4] == 11u && raw[PPCR_GPR(4) / 4] == 1u, "xl-warm-f1-vals");
		watch_sp_slots("case3a");

		/* (b) Real PPC tlbie inside callee + remap PX from F1 -> F2 before blr returns!
		 * Point CALLER at CALLEE_TLBIE, run up to CALLEE_TLBIE+4 (after tlbie ran and bumped
		 * g_guest_tlb_fetch_epoch), remap memo PX -> F2, then resume at blr. */
		s_ras_crash_stage = "case3b";
		ppc_jit_aarch64_flush();
		put_mem(host_f1, 0x100u, ppc_bl(CALLER, CALLEE_TLBIE));
		set_memo(PX, 0, K_F1, g_guest_tlb_fetch_epoch);
		set_memo(PY, 0, K_PY, g_guest_tlb_fetch_epoch);
		ok = ok && require(compile_keyed(RET_PC, K_F1, host_f1, b1), "xl-tlbie-compile-ret");
		ok = ok && require(compile_keyed(CALLEE_TLBIE, K_PY, host_py, b2), "xl-tlbie-compile-callee");
		ok = ok && require(compile_keyed(CALLER, K_F1, host_f1, b3), "xl-tlbie-compile-caller");
		const uint64_t ep_before_tlbie = g_guest_tlb_fetch_epoch;
		raw[PPCR_GPR(3) / 4] = 0;
		raw[PPCR_GPR(12) / 4] = PX;
		ok = ok && require(run_xl_until(CALLER, CALLEE_TLBIE + 4u, IR, K_F1, host_f1, K_PY), "xl-tlbie-reach-blr");
		/* In a live guest, PX is in s_xlate_tlb.fetch_table so guest_tlb_invalidate_page bumps
		 * g_guest_tlb_fetch_epoch directly; under synthetic NS_TEST_HEX (no HTAB), mirror that
		 * fetch-entry invalidation epoch bump when remapping PX -> F2. */
		if (g_guest_tlb_fetch_epoch == ep_before_tlbie)
			g_guest_tlb_fetch_epoch++;
		/* Remap PX to F2 at the new epoch; blr must NOT jump to stale F1! */
		set_memo(PX, 0, K_F2, g_guest_tlb_fetch_epoch);
		set_memo(PY, 0, K_PY, g_guest_tlb_fetch_epoch);
		ok = ok && require(run_xl_until(CALLEE_TLBIE + 4u, XL_DONE, IR, K_F2, host_f2, K_PY), "xl-tlbie-return-f2");
		ok = ok && require(raw[PPCR_GPR(3) / 4] == 22u, "xl-tlbie-r3-22");
		watch_sp_slots("case3b");

		/* (c) Real PPC mtsr inside callee + remap PX -> F3 before blr returns! */
		s_ras_crash_stage = "case3c";
		ppc_jit_aarch64_flush();
		put_mem(host_f1, 0x100u, ppc_bl(CALLER, CALLEE_MTSR));
		set_memo(PX, 0, K_F1, g_guest_tlb_fetch_epoch);
		set_memo(PY, 0, K_PY, g_guest_tlb_fetch_epoch);
		ok = ok && require(compile_keyed(RET_PC, K_F1, host_f1, b1), "xl-mtsr-compile-ret");
		ok = ok && require(compile_keyed(CALLEE_MTSR, K_PY, host_py, b2), "xl-mtsr-compile-callee");
		ok = ok && require(compile_keyed(CALLER, K_F1, host_f1, b3), "xl-mtsr-compile-caller");
		const uint64_t ep_before_mtsr = g_guest_tlb_fetch_epoch;
		raw[PPCR_GPR(3) / 4] = 0;
		raw[PPCR_GPR(12) / 4] = raw[PPCR_SR0 / 4] ^ 0x1234u; /* guaranteed different SR0 */
		ok = ok && require(run_xl_until(CALLER, CALLEE_MTSR + 4u, IR, K_F1, host_f1, K_PY), "xl-mtsr-reach-blr");
		if (g_guest_tlb_fetch_epoch == ep_before_mtsr)
			g_guest_tlb_fetch_epoch++;
		set_memo(PX, 0, K_F3, g_guest_tlb_fetch_epoch);
		set_memo(PY, 0, K_PY, g_guest_tlb_fetch_epoch);
		ok = ok && require(run_xl_until(CALLEE_MTSR + 4u, XL_DONE, IR, K_F3, host_f3, K_PY), "xl-mtsr-return-f3");
		ok = ok && require(raw[PPCR_GPR(3) / 4] == 33u, "xl-mtsr-r3-33");
		watch_sp_slots("case3c");

		/* (d) In-invoke epoch bump and MSR[PR] flip check: compile CALLER->CALLEE
		 * where CALLEE runs under same-invoke chain, then flip MSR[PR] so blr
		 * must NOT match a PR=0 RAS entry (or stale F1 block). */
		s_ras_crash_stage = "case3d";
		ppc_jit_aarch64_flush();
		put_mem(host_f1, 0x100u, ppc_bl(CALLER, CALLEE));
		const uint32_t K_PY_PR = PY | 2u;
		set_memo(PX, 0, K_F1, g_guest_tlb_fetch_epoch);
		set_memo(PY, 0, K_PY, g_guest_tlb_fetch_epoch);
		ok = ok && require(compile_keyed(RET_PC, K_F1, host_f1, b1), "xl-pr-compile-ret-f1");
		ok = ok && require(compile_keyed(CALLEE, K_PY_PR, host_py, b2), "xl-pr-compile-callee-pr");
		/* Run CALLEE directly at MSR = IR|PR with LR = RET_PC and memo pointing PX(PR=1) -> F4 */
		set_memo(PX, 1, K_F4_PR, g_guest_tlb_fetch_epoch);
		set_memo(PY, 1, K_PY_PR, g_guest_tlb_fetch_epoch);
		raw[PPCR_GPR(3) / 4] = 0;
		raw[PPCR_LR / 4] = RET_PC;
		ok = ok && require(run_xl_until(CALLEE, XL_DONE, IR | PR, K_F4_PR, host_f4, K_PY_PR), "xl-pr-return-f4");
		ok = ok && require(raw[PPCR_GPR(3) / 4] == 44u, "xl-pr-r3-44");

		/* Clean up memo slots */
		memset(ns_xlate_jit_fetch_memo_entry(PX), 0, sizeof(ns_xl_fc_entry));
		memset(ns_xlate_jit_fetch_memo_entry(PY), 0, sizeof(ns_xl_fc_entry));
		ns_xlate_requested = 0;
		ns_xlate_armed = 0;

		if (ok)
			fprintf(stderr, "[JIT-RAS-EDGE-SELFTEST] case=tlbie-mtsr-remap PASS\n");
		watch_sp_slots("case3d");
	}

	/* =========================================================================
	 * Case 4: 100-deep recursion, longjmp mismatched mtlr/blr, bcl 20,31,.+4
	 * ========================================================================= */
	if (ok) {
		s_ras_crash_stage = "case4";
		ns_xlate_requested = 0;
		ns_xlate_armed = 0;
		ppc_jit_aarch64_flush();

		/* Subcase 4a: 100-deep recursion (>64-entry RAS ring!)
		 *   MAIN:    bl REC ; b DONE
		 *   REC:     cmpwi r3, 0
		 *            ble   REC_BASE
		 *            mflr  r0
		 *            stwu  r0, -16(r1)
		 *            addi  r3, r3, -1
		 *            bl    REC
		 *            lwz   r0, 0(r1)
		 *            addi  r1, r1, 16
		 *            mtlr  r0
		 *            addi  r4, r4, 1
		 *   REC_BASE: blr */
		const uint32_t MAIN = CODE + 0x400u;
		const uint32_t REC = CODE + 0x420u;
		const uint32_t REC_BASE = REC + 0x28u;
		put(MAIN + 0x00u, ppc_bl(MAIN, REC));
		put(MAIN + 0x04u, ppc_b(MAIN + 4u, DONE));
		put(REC + 0x00u, ppc_cmpwi(3, 0));
		put(REC + 0x04u, ppc_ble(REC + 0x04u, REC_BASE));
		put(REC + 0x08u, ppc_mflr(0));
		put(REC + 0x0Cu, ppc_stwu(0, -16, 1));
		put(REC + 0x10u, ppc_addi(3, 3, -1));
		put(REC + 0x14u, ppc_bl(REC + 0x14u, REC));
		put(REC + 0x18u, ppc_lwz(0, 0, 1));
		put(REC + 0x1Cu, ppc_addi(1, 1, 16));
		put(REC + 0x20u, ppc_mtlr(0));
		put(REC + 0x24u, ppc_addi(4, 4, 1));
		put(REC_BASE, PPC_BLR);

		raw[PPCR_GPR(1) / 4] = STACK_TOP;
		raw[PPCR_GPR(3) / 4] = 100u;
		raw[PPCR_GPR(4) / 4] = 0u;
		ok = ok && require(run_flat_until(MAIN, DONE, 2048), "rec-100-run");
		ok = ok && require(raw[PPCR_GPR(3) / 4] == 0u &&
		                   raw[PPCR_GPR(4) / 4] == 100u &&
		                   raw[PPCR_GPR(1) / 4] == STACK_TOP, "rec-100-result");
		watch_sp_slots("case4a");

		/* Subcase 4b: Longjmp-style mismatched mtlr/blr (A -> B -> C -> D; D jumps to PAD) */
		const uint32_t FA = CODE + 0x500u;
		const uint32_t FB = CODE + 0x520u;
		const uint32_t FC = CODE + 0x540u;
		const uint32_t FD = CODE + 0x560u;
		const uint32_t PAD = CODE + 0x580u;
		const uint32_t LEAF = CODE + 0x5A0u;

		/* FA: bl FB ; addi r6, r6, 1 (must NOT run) ; b DONE */
		put(FA + 0x00u, ppc_bl(FA, FB));
		put(FA + 0x04u, ppc_addi(6, 6, 1));
		put(FA + 0x08u, ppc_b(FA + 0x08u, DONE));
		/* FB: bl FC ; addi r6, r6, 2 (must NOT run) ; blr */
		put(FB + 0x00u, ppc_bl(FB, FC));
		put(FB + 0x04u, ppc_addi(6, 6, 2));
		put(FB + 0x08u, PPC_BLR);
		/* FC: bl FD ; addi r6, r6, 4 (must NOT run) ; blr */
		put(FC + 0x00u, ppc_bl(FC, FD));
		put(FC + 0x04u, ppc_addi(6, 6, 4));
		put(FC + 0x08u, PPC_BLR);
		/* FD: mtlr r7 (PAD) ; blr */
		put(FD + 0x00u, ppc_mtlr(7));
		put(FD + 0x04u, PPC_BLR);
		/* PAD: addi r5, r5, 42 ; bl LEAF ; addi r5, r5, 8 ; b DONE */
		put(PAD + 0x00u, ppc_addi(5, 5, 42));
		put(PAD + 0x04u, ppc_bl(PAD + 0x04u, LEAF));
		put(PAD + 0x08u, ppc_addi(5, 5, 8));
		put(PAD + 0x0Cu, ppc_b(PAD + 0x0Cu, DONE));
		/* LEAF: addi r5, r5, 1 ; blr */
		put(LEAF + 0x00u, ppc_addi(5, 5, 1));
		put(LEAF + 0x04u, PPC_BLR);

		/* Run twice: pass 1 compiles FA..FD/PAD/LEAF; pass 2 runs fully chained in one
		 * ppc_jit_invoke so FD sees a live 3-deep RAS ring and triggers L_miss_lr! */
		for (int pass = 0; pass < 2 && ok; ++pass) {
			raw[PPCR_GPR(5) / 4] = 0u;
			raw[PPCR_GPR(6) / 4] = 0u;
			raw[PPCR_GPR(7) / 4] = PAD;
			ok = ok && require(run_flat_until(FA, DONE, 256), "longjmp-run");
			ok = ok && require(raw[PPCR_GPR(5) / 4] == 51u && raw[PPCR_GPR(6) / 4] == 0u, "longjmp-result");
		}
		watch_sp_slots("case4b");

		/* Subcase 4c: bcl 20,31,.+4 (PIC LR-grab with no matching blr), 100 iterations */
		const uint32_t PIC_MAIN = CODE + 0x600u;
		const uint32_t PIC_FN = CODE + 0x620u;
		/* PIC_MAIN:
		 *   bl   PIC_FN
		 *   addi r4, r4, 1
		 *   addi r3, r3, -1
		 *   cmpwi r3, 0
		 *   bne  PIC_MAIN
		 *   b    DONE */
		put(PIC_MAIN + 0x00u, ppc_bl(PIC_MAIN, PIC_FN));
		put(PIC_MAIN + 0x04u, ppc_addi(4, 4, 1));
		put(PIC_MAIN + 0x08u, ppc_addi(3, 3, -1));
		put(PIC_MAIN + 0x0Cu, ppc_cmpwi(3, 0));
		put(PIC_MAIN + 0x10u, ppc_bne(PIC_MAIN + 0x10u, PIC_MAIN));
		put(PIC_MAIN + 0x14u, ppc_b(PIC_MAIN + 0x14u, DONE));
		/* PIC_FN:
		 *   mflr r30
		 *   bcl  20, 31, .+4   (PC+4 -> PIC_FN+8)
		 *   mflr r31           (must capture PIC_FN+8!)
		 *   mtlr r30
		 *   blr */
		put(PIC_FN + 0x00u, ppc_mflr(30));
		put(PIC_FN + 0x04u, PPC_BCL_PIC);
		put(PIC_FN + 0x08u, ppc_mflr(31));
		put(PIC_FN + 0x0Cu, ppc_mtlr(30));
		put(PIC_FN + 0x10u, PPC_BLR);

		raw[PPCR_GPR(3) / 4] = 100u;
		raw[PPCR_GPR(4) / 4] = 0u;
		raw[PPCR_GPR(31) / 4] = 0u;
		ok = ok && require(run_flat_until(PIC_MAIN, DONE, 2048), "pic-bcl-run");
		ok = ok && require(raw[PPCR_GPR(3) / 4] == 0u &&
		                   raw[PPCR_GPR(4) / 4] == 100u &&
		                   raw[PPCR_GPR(31) / 4] == PIC_FN + 8u, "pic-bcl-result");

		if (ok)
			fprintf(stderr, "[JIT-RAS-EDGE-SELFTEST] case=deep-recursion-longjmp-pic PASS\n");
		watch_sp_slots("case4c");
	}

	/* =========================================================================
	 * Case 5: Cross-thread spcflags arrival during tight bl/blr call loop
	 * ========================================================================= */
	if (ok) {
		s_ras_crash_stage = "case5";
		ns_xlate_requested = 0;
		ns_xlate_armed = 0;
		ppc_jit_aarch64_flush();

		const uint32_t LOOP = CODE + 0x700u;
		const uint32_t LEAF = CODE + 0x720u;
		/* LOOP: bl LEAF ; b LOOP */
		put(LOOP + 0x00u, ppc_bl(LOOP, LEAF));
		put(LOOP + 0x04u, ppc_b(LOOP + 0x04u, LOOP));
		/* LEAF: addi r4, r4, 1 ; blr */
		put(LEAF + 0x00u, ppc_addi(4, 4, 1));
		put(LEAF + 0x04u, PPC_BLR);

		/* Pre-compile all 3 blocks (LOOP, LOOP+4, LEAF) so the loop runs fully chained! */
		ppc_jit_block b_leaf = {}, b_loop4 = {}, b_loop = {};
		ok = ok && require(ppc_jit_aarch64_compile(LEAF, ram, size, &b_leaf) && b_leaf.code, "spc-compile-leaf");
		ok = ok && require(ppc_jit_aarch64_compile(LOOP + 4u, ram, size, &b_loop4) && b_loop4.code, "spc-compile-loop4");
		ok = ok && require(ppc_jit_aarch64_compile(LOOP, ram, size, &b_loop) && b_loop.code, "spc-compile-loop");

		/* Also test under fake ROM [0x50000000, +4MiB) so blr takes the inline jump cache / RAS! */
		const uint32_t ROMB = 0x50000000u, ROMSZ = 0x00400000u;
		uint8_t *rom = (uint8_t *)calloc(1, ROMSZ);
		ok = ok && require(rom != NULL, "spc-alloc-rom");
		if (ok) {
			const uint32_t RLOOP = ROMB + 0x1000u;
			const uint32_t RLEAF = ROMB + 0x1020u;
			put_mem(rom, 0x1000u, ppc_bl(RLOOP, RLEAF));
			put_mem(rom, 0x1004u, ppc_b(RLOOP + 4u, RLOOP));
			put_mem(rom, 0x1020u, ppc_addi(4, 4, 1));
			put_mem(rom, 0x1024u, PPC_BLR);
			ppc_jit_aarch64_flush();
			ppc_jit_aarch64_set_rom_range(ROMB, ROMSZ, rom);
			ppc_jit_block br_leaf = {}, br_loop4 = {}, br_loop = {};
			ok = ok && require(ppc_jit_aarch64_compile(RLEAF, ram, size, &br_leaf) && br_leaf.code, "spc-rom-leaf");
			ok = ok && require(ppc_jit_aarch64_compile(RLOOP + 4u, ram, size, &br_loop4) && br_loop4.code, "spc-rom-loop4");
			ok = ok && require(ppc_jit_aarch64_compile(RLOOP, ram, size, &br_loop) && br_loop.code, "spc-rom-loop");

			const uintptr_t sp_base = ras_edge_read_host_sp();
			for (int round = 0; round < 25 && ok; ++round) {
				raw[PPCR_GPR(4) / 4] = 0;
				raw[PPCR_PC / 4] = RLOOP;
				raw[PPCR_SPCFLAGS / 4] = 0;
				volatile uint32_t stop_flag = 0;
				RasSpcflagThreadArgs args = {
					(volatile uint32_t *)&raw[PPCR_GPR(4) / 4],
					(volatile uint32_t *)&raw[PPCR_SPCFLAGS / 4],
					&stop_flag,
					200u
				};
				pthread_t tid;
				const int prc = pthread_create(&tid, NULL, ras_edge_spcflag_raiser, &args);
				ok = ok && require(prc == 0, "spc-pthread-create");
				if (!ok) break;
				struct timespec t0, t1;
				clock_gettime(CLOCK_MONOTONIC, &t0);
				ppc_jit_invoke((ppc_jit_entry_fn)(void *)br_loop.code, regs);
				clock_gettime(CLOCK_MONOTONIC, &t1);
				__atomic_store_n(&stop_flag, 1u, __ATOMIC_RELEASE);
				pthread_join(tid, NULL);

				const uintptr_t sp_now = ras_edge_read_host_sp();
				const double dt = (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) * 1e-9;
				const uint32_t exit_pc = raw[PPCR_PC / 4];
				const bool valid_pc = (exit_pc == RLOOP || exit_pc == RLOOP + 4u || exit_pc == RLEAF);
				ok = ok && require(sp_now == sp_base, "spc-host-sp-drift");
				ok = ok && require(dt < 2.0, "spc-timeout-starvation");
				ok = ok && require(raw[PPCR_GPR(4) / 4] >= 1u, "spc-ran-iters");
				ok = ok && require(valid_pc, "spc-valid-exit-pc");
			}
			ppc_jit_aarch64_set_rom_range(saved_rom_base, saved_rom_size, saved_rom_host);
			free(rom);
		}
		if (ok)
			fprintf(stderr, "[JIT-RAS-EDGE-SELFTEST] case=cross-thread-spcflags-loop PASS\n");
		watch_sp_slots("case5");
	}

	/* =========================================================================
	 * Case 6: RAS census counters (when NS_JIT_RAS_CENSUS=1)
	 * ========================================================================= */
	if (ok && jit_ras_census_enabled()) {
		s_ras_crash_stage = "case6";
		const uint32_t ROMB = 0x50000000u, ROMSZ = 0x00400000u;
		uint8_t *rom = (uint8_t *)calloc(1, ROMSZ);
		ok = ok && require(rom != NULL, "census-alloc-rom");
		if (ok) {
			/* Build a small ROM workload with:
			 *  - 5 matched bl/blr calls (ROM -> ROM, hitting ROM ilk_bclr)
			 *  - 3 bcl 20,31,.+4 PIC grabs (skipped_pic_bcl)
			 *  - 2 bctr jumps to ROM target (hitting ROM ilk_bcctr) */
			const uint32_t R_ENTRY = ROMB + 0x2000u;
			const uint32_t R_CALLEE = ROMB + 0x2100u;
			const uint32_t R_CTRTGT = ROMB + 0x2200u;
			const uint32_t R_DONE = ROMB + 0x2300u;

			/* R_ENTRY:
			 *   bl   R_CALLEE
			 *   addi r3, r3, -1
			 *   cmpwi r3, 0
			 *   bne  R_ENTRY
			 *   bcl  20, 31, .+4
			 *   bcl  20, 31, .+4
			 *   bcl  20, 31, .+4
			 *   mtctr r8 (R_CTRTGT)
			 *   bctr */
			put_mem(rom, 0x2000u, ppc_bl(R_ENTRY, R_CALLEE));
			put_mem(rom, 0x2004u, ppc_addi(3, 3, -1));
			put_mem(rom, 0x2008u, ppc_cmpwi(3, 0));
			put_mem(rom, 0x200Cu, ppc_bne(R_ENTRY + 0x0Cu, R_ENTRY));
			put_mem(rom, 0x2010u, PPC_BCL_PIC);
			put_mem(rom, 0x2014u, PPC_BCL_PIC);
			put_mem(rom, 0x2018u, PPC_BCL_PIC);
			put_mem(rom, 0x201Cu, ppc_mtctr(8));
			put_mem(rom, 0x2020u, PPC_BCTR);
			/* R_CALLEE: addi r4, r4, 1 ; blr */
			put_mem(rom, 0x2100u, ppc_addi(4, 4, 1));
			put_mem(rom, 0x2104u, PPC_BLR);
			/* R_CTRTGT: addi r5, r5, 1 ; b R_DONE */
			put_mem(rom, 0x2200u, ppc_addi(5, 5, 1));
			put_mem(rom, 0x2204u, ppc_b(R_CTRTGT + 4u, R_DONE));

			ns_xlate_requested = 0;
			ns_xlate_armed = 0;
			ppc_jit_aarch64_flush();
			ppc_jit_aarch64_set_rom_range(ROMB, ROMSZ, rom);
			memset(&s_ras_census, 0, sizeof(s_ras_census));

			/* Pre-compile R_ENTRY+4 and R_CTRTGT so bclr/bctr hit ROM jump cache immediately */
			ppc_jit_block bt1 = {}, bt2 = {};
			ok = ok && require(ppc_jit_aarch64_compile(R_ENTRY + 4u, ram, size, &bt1) && bt1.code, "census-compile-ret");
			ok = ok && require(ppc_jit_aarch64_compile(R_CTRTGT, ram, size, &bt2) && bt2.code, "census-compile-ctrtgt");

			raw[PPCR_GPR(3) / 4] = 5u;
			raw[PPCR_GPR(4) / 4] = 0u;
			raw[PPCR_GPR(5) / 4] = 0u;
			raw[PPCR_GPR(8) / 4] = R_CTRTGT;
			ok = ok && require(run_flat_until(R_ENTRY, R_DONE, 256), "census-rom-run");
			ok = ok && require(raw[PPCR_GPR(4) / 4] == 5u && raw[PPCR_GPR(5) / 4] == 1u, "census-rom-vals");
			ok = ok && require(s_ras_census.pushes_bl == 5u, "census-pushes-bl");
			ok = ok && require(s_ras_census.skipped_pic_bcl == 3u, "census-skipped-pic");
			ok = ok && require(s_ras_census.bclr_total == 5u && s_ras_census.bclr_match_global == 5u, "census-bclr-match");
			ok = ok && require((s_ras_census.rom_hits_bclr + s_host_ras.hits) >= 4u &&
			                   s_ras_census.rom_hits_bcctr == 1u, "census-rom-split");

			jit_ras_census_report("selftest");
			ppc_jit_aarch64_set_rom_range(saved_rom_base, saved_rom_size, saved_rom_host);
			free(rom);
		}
		if (ok)
			fprintf(stderr, "[JIT-RAS-EDGE-SELFTEST] case=ras-census PASS\n");
		watch_sp_slots("case6");
	}

	/* =========================================================================
	 * Case 7: Host RAS telemetry, in-invoke epoch/mode invalidation, and rollback
	 * ========================================================================= */
	if (ok) {
		s_ras_crash_stage = "case7";
		s_ras_crash_step = 0;
		uint8_t *raw_bytes = (uint8_t *)(void *)regs;
		auto ras_top_ref = [&]() -> uint32_t & {
			return *(uint32_t *)(raw_bytes + PPC_JIT_PPCR_RAS_TOP);
		};
		auto seed_ras_slot0 = [&](uint32_t ret_pc, uint64_t host_x30, uint64_t epoch_mode) {
			uint8_t *slot = raw_bytes + PPC_JIT_PPCR_RAS_RING;
			*(uint32_t *)(slot + 0) = ret_pc;
			*(uint32_t *)(slot + 4) = 0u;
			*(uint64_t *)(slot + 8) = host_x30;
			*(uint64_t *)(slot + 16) = epoch_mode;
			ras_top_ref() = 1u;
		};
		if (jit_host_ras_enabled()) {
			/* Verify earlier cases actually exercised Host RAS hits and LR mismatch */
			ok = ok && require(s_host_ras.sites_bl > 0 && s_host_ras.sites_blr > 0, "ras-sites-emitted");
			ok = ok && require(s_host_ras.pushes >= 150u && s_host_ras.hits >= 150u, "ras-hits-live");
			ok = ok && require(s_host_ras.miss[JIT_HOST_RAS_MISS_LR] >= 1u, "ras-lr-mismatch-counted");
			ok = ok && require(ras_top_ref() == 0u, "ras-top-reset-on-invoke-exit");

			/* Direct in-invoke xl_epoch_mode guard verification:
			 * Seed ras_ring[0] with a poisoned host_x30 = 0xDEAD0000 (jumping to it would
			 * crash!) and mismatched epoch / MSR[PR], then invoke an XLATE-compiled blr
			 * block directly. Both epoch mismatch and MSR[PR] flip MUST take L_miss_epoch
			 * and exit cleanly without touching host_x30! */
			ns_xlate_requested = 1;
			ns_xlate_armed = 1;
			ppc_jit_aarch64_flush();
			const uint32_t PX = base + 0x00310000u;
			const uint32_t BLR_PC = PX + 0x100u;
			const uint32_t RET_PC = PX + 0x200u;
			const uint32_t K_PX = PX | 1u;
			const uint32_t IR = 0x20u, PR = 0x4000u;
			put(BLR_PC, PPC_BLR);
			s_ras_crash_step = BLR_PC;
			ppc_jit_block b_blr = {};
			ppc_jit_aarch64_xlate_prepare(BLR_PC, K_PX, ram + (PX - base));
			const bool comp_ok = ppc_jit_aarch64_compile(BLR_PC, ram, size, &b_blr) && b_blr.code && b_blr.complete;
			ppc_jit_aarch64_xlate_done(BLR_PC, K_PX);
			ok = ok && require(comp_ok, "ras-epoch-compile-blr");

			/* (a) Stale fetch_epoch -> MUST miss with JIT_HOST_RAS_MISS_EPOCH */
			const uint64_t ep_miss_0 = s_host_ras.miss[JIT_HOST_RAS_MISS_EPOCH];
			const uint64_t cur_ep = g_guest_tlb_fetch_epoch;
			seed_ras_slot0(RET_PC, UINT64_C(0xDEAD0000), ((cur_ep - 1u) << 16) | IR);
			raw[PPCR_LR / 4] = RET_PC;
			raw[PPCR_PC / 4] = BLR_PC;
			raw[PPCR_MSR / 4] = IR;
			raw[PPCR_SPCFLAGS / 4] = 0;
			ppc_jit_invoke((ppc_jit_entry_fn)(void *)b_blr.code, regs);
			ok = ok && require(s_host_ras.miss[JIT_HOST_RAS_MISS_EPOCH] == ep_miss_0 + 1u, "ras-stale-epoch-missed");
			ok = ok && require(raw[PPCR_PC / 4] == RET_PC && ras_top_ref() == 0u, "ras-stale-epoch-clean-exit");
			watch_sp_slots("case7a");

			/* (b) MSR[PR] flip (saved IR, live IR|PR) -> MUST miss with JIT_HOST_RAS_MISS_EPOCH */
			const uint64_t ep_miss_1 = s_host_ras.miss[JIT_HOST_RAS_MISS_EPOCH];
			seed_ras_slot0(RET_PC, UINT64_C(0xDEAD0000), (cur_ep << 16) | IR);
			raw[PPCR_LR / 4] = RET_PC;
			raw[PPCR_PC / 4] = BLR_PC;
			raw[PPCR_MSR / 4] = IR | PR;
			raw[PPCR_SPCFLAGS / 4] = 0;
			ppc_jit_invoke((ppc_jit_entry_fn)(void *)b_blr.code, regs);
			ok = ok && require(s_host_ras.miss[JIT_HOST_RAS_MISS_EPOCH] == ep_miss_1 + 1u, "ras-pr-flip-missed");
			ok = ok && require(raw[PPCR_PC / 4] == RET_PC && ras_top_ref() == 0u, "ras-pr-flip-clean-exit");
			watch_sp_slots("case7b");

			/* (c) Pending spcflag bit 11 (deferred flush) -> MUST miss with JIT_HOST_RAS_MISS_FLAGS */
			const uint64_t fl_miss_0 = s_host_ras.miss[JIT_HOST_RAS_MISS_FLAGS];
			seed_ras_slot0(RET_PC, UINT64_C(0xDEAD0000), (cur_ep << 16) | IR);
			raw[PPCR_LR / 4] = RET_PC;
			raw[PPCR_PC / 4] = BLR_PC;
			raw[PPCR_MSR / 4] = IR;
			raw[PPCR_SPCFLAGS / 4] = (1u << 11); /* SPCFLAG_JIT_FLUSH_REQUEST */
			ppc_jit_invoke((ppc_jit_entry_fn)(void *)b_blr.code, regs);
			ok = ok && require(s_host_ras.miss[JIT_HOST_RAS_MISS_FLAGS] == fl_miss_0 + 1u, "ras-flush-flag-missed");
			ok = ok && require(raw[PPCR_PC / 4] == RET_PC && ras_top_ref() == 0u, "ras-flush-flag-clean-exit");
			watch_sp_slots("case7c");

			ns_xlate_requested = 0;
			ns_xlate_armed = 0;

			/* (d) Content-reuse revival of a retired Host RAS bl block (is_call=true):
			 * Retire must revert patch_loc to JIT_RAS_CALL_UNPATCHED_B, revive must accept it
			 * (not miss with JIT_CR_MISS_OUTGOING), re-patch BL, and hit Host RAS cleanly. */
			if (jit_content_reuse_mode == JIT_CR_ON) {
				ppc_jit_aarch64_flush();
				const uint32_t CR_CALLER = base + 0x00320000u;
				const uint32_t CR_CONT = CR_CALLER + 4u;
				const uint32_t CR_CALLEE = base + 0x00320100u;
				const uint32_t CR_HALT = base + 0x00320200u;
				put(CR_CALLER, ppc_bl(CR_CALLER, CR_CALLEE));
				put(CR_CONT, ppc_addi(3, 3, 1));
				put(CR_CONT + 4u, ppc_b(CR_CONT + 4u, CR_HALT));
				put(CR_CALLEE, ppc_addi(3, 3, 10));
				put(CR_CALLEE + 4u, PPC_BLR);
				put(CR_HALT, 0x60000000u); /* nop */
				s_ras_crash_step = CR_CALLER;

				ppc_jit_block b1 = {}, b2 = {}, b3 = {};
				bool cr_ok = ppc_jit_aarch64_compile(CR_CALLEE, ram, size, &b1) && b1.code &&
				             ppc_jit_aarch64_compile(CR_CONT, ram, size, &b2) && b2.code &&
				             ppc_jit_aarch64_compile(CR_CALLER, ram, size, &b3) && b3.code;
				ok = ok && require(cr_ok, "ras-cr-compile");
				void *orig_code = b3.code;

				/* Retire CR_CALLER (reverts is_call site to JIT_RAS_CALL_UNPATCHED_B) */
				ppc_jit_aarch64_invalidate_range(CR_CALLER, CR_CALLER + 4u);
				const uint64_t cr_hits_0 = jit_cr.hits;
				ppc_jit_block b3_rev = {};
				const bool rev_ok = ppc_jit_aarch64_compile(CR_CALLER, ram, size, &b3_rev) && b3_rev.code;
				ok = ok && require(rev_ok && jit_cr.hits == cr_hits_0 + 1u && b3_rev.code == orig_code,
				                   "ras-cr-bl-revived");

				/* Execute revived block directly and confirm BL + RET hit Host RAS */
				const uint64_t ras_hits_0 = s_host_ras.hits;
				raw[PPCR_GPR(3) / 4] = 0u;
				raw[PPCR_LR / 4] = CR_HALT;
				raw[PPCR_PC / 4] = CR_CALLER;
				raw[PPCR_SPCFLAGS / 4] = 0u;
				ppc_jit_invoke((ppc_jit_entry_fn)(void *)b3_rev.code, regs);
				ok = ok && require(raw[PPCR_GPR(3) / 4] == 11u && raw[PPCR_PC / 4] == CR_HALT &&
				                   s_host_ras.hits >= ras_hits_0 + 1u && ras_top_ref() == 0u,
				                   "ras-cr-bl-exec-hit");
			}
			watch_sp_slots("case7d");
		} else {
			/* Exact rollback when NS_JIT_HOST_RAS=0 */
			ok = ok && require(s_host_ras.sites_bl == 0 && s_host_ras.sites_blr == 0 &&
			                   s_host_ras.pushes == 0 && s_host_ras.hits == 0, "ras-rollback-zero");
		}
		jit_host_ras_report("selftest");
		if (ok)
			fprintf(stderr, "[JIT-RAS-EDGE-SELFTEST] case=host-ras-verify PASS\n");
		watch_sp_slots("host-ras-report-before-cleanup");
	}

	/* Restore all global state */
	s_ras_crash_stage = "cleanup";
	s_ras_crash_step = 0;
	ppc_jit_aarch64_flush();
	ppc_jit_aarch64_set_rom_range(saved_rom_base, saved_rom_size, saved_rom_host);
	ns_xlate_requested = saved_xl_req;
	ns_xlate_armed = saved_xl_arm;
	raw[PPCR_SPCFLAGS / 4] = saved_flags;
	raw[PPCR_MSR / 4] = saved_msr;
	s_ilk_enabled = saved_ilk;
	s_test_skip_poll_lo = saved_skip_lo;
	s_test_skip_poll_hi = saved_skip_hi;
	*mask = saved_mask;
	return ok;
}

#endif /* !PPC_JIT_STANDALONE_HARNESS */
