#include "ppc-jit-internal.h"

#ifdef __aarch64__

bool jit_mmio_site_pc_staged = false;



extern "C" int ppc_jit_mmio_site_guest_pc(const void *host_pc, uint32_t *guest_pc_out)
{
	return (int)jit_mmio_site_pc_map.lookup((uintptr_t)host_pc, guest_pc_out);
}

/* Intra-block mtlr rS -> bclr/blr forwarding (#36): tracks which PPC GPR
 * currently holds the architectural PPCR_LR value written by mtlr in this
 * straight-line basic block (-1 = unknown/invalidated).  mtlr still stores
 * PPCR_LR to RSTATE so any intervening faulting load/store or observer sees
 * exact architectural LR; bclr/blr reads the live host RA reg via MOV instead
 * of LDR [RSTATE, #PPCR_LR] to eliminate the store-to-load forwarding stall. */
int s_lr_shadow_ppc = -1;
bool ra_r1r2_dirty[2] = { false, false };

void ra_reset(void) {
	for (int i = 0; i < 32; i++) ra_ppc_to_host[i] = -1;
	for (int i = 0; i < RA_NUM_REGS; i++) {
		ra_host_to_ppc[i] = -1;
		ra_dirty[i] = false;
		ra_lru[i] = 0;
	}
	ra_clock = 0;
	ra_r1r2_dirty[0] = ra_r1r2_dirty[1] = false;
	s_lr_shadow_ppc = -1;
	gs_r24_note_reset();
}

/* NS_JIT_CR_TRACE=0xPC:0xR24 — runtime CR-at-the-branch trace (diagnostic, default-off).
 * When compiling the conditional branch at PPC PC, emit code that (at RUNTIME, gated on
 * gpr(24)==R24) stores the exact CR field the branch tests into g_crtrace_cr, with a hit
 * count. Cracks the static-vs-runtime CR contradiction in the HEAVY arena word-flag bug:
 * shows the value the bne ACTUALLY reads at the failing 68k beq. Dumped atexit. */
extern "C" { volatile uint32_t g_crtrace_cr = 0; }
extern "C" { volatile uint32_t g_crtrace_n = 0; }
uint32_t s_crtrace_pc = 0, s_crtrace_r24 = 0;
int s_crtrace_checked = 0;
void crtrace_dump_atexit(void) {
	if (s_crtrace_pc)
		fprintf(stderr, "[CR-TRACE] pc=0x%08x r24=0x%08x hits=%u last_CR=0x%08x\n",
		        s_crtrace_pc, s_crtrace_r24, (unsigned)g_crtrace_n, (unsigned)g_crtrace_cr);
}

/* Exact Deus Ex SFX teardown observer. The guest polls this queue hundreds of
 * millions of times when sound teardown stalls, so crossing into C on every
 * iteration would manufacture a second performance wall. The generated probe
 * below records directly into this single-CPU latch and publishes `captured`
 * last; unset/0 emits no native instructions. The exact PC+word pair prevents
 * a relocated or changed game binary from being mislabeled as this queue. */
struct alignas(8) jit_sfx_queue_probe_state {
	uint64_t visits;
	uint32_t captured;
	uint32_t r0;
	uint32_t r4;
	uint32_t ea;
};
static_assert(offsetof(jit_sfx_queue_probe_state, visits) == 0, "probe visits ABI");
static_assert(offsetof(jit_sfx_queue_probe_state, captured) == 8, "probe latch ABI");
static_assert(offsetof(jit_sfx_queue_probe_state, r0) == 12, "probe r0 ABI");
static_assert(offsetof(jit_sfx_queue_probe_state, r4) == 16, "probe r4 ABI");
static_assert(offsetof(jit_sfx_queue_probe_state, ea) == 20, "probe ea ABI");
static volatile struct jit_sfx_queue_probe_state s_sfx_queue_probe = {};
uint32_t s_sfx_queue_probe_compile_matches = 0;
uint32_t s_sfx_queue_probe_resolved_pc = 0;
static uint64_t s_sfx_process_probe_visits = 0;
uint32_t s_sfx_process_probe_compile_matches = 0;
uint32_t s_sfx_process_probe_resolved_pc = 0;
int s_sfx_queue_probe_enabled = 0;

bool jit_sfx_queue_probe_matches_runtime(uint32_t pc, uint32_t opcode)
{
	/* Compile-time reads only: the four-word signature is unique in the verified
	 * Deus Ex PEF and survives CFM heap placement, unlike an absolute guest PC. */
	return jit_sfx_queue_probe_site_matches(
		opcode, vm_read_memory_4(pc - 4u), vm_read_memory_4(pc + 4u),
		vm_read_memory_4(pc + 8u));
}

bool jit_sfx_process_probe_matches_runtime(uint32_t pc, uint32_t opcode)
{
	/* This is the producer that clears SFX commands, not the FreeSFX queue scan.
	 * Its four-word entry signature is unique in the verified Deus Ex PEF, so a
	 * relocated or different binary cannot manufacture producer liveness. */
	return jit_sfx_process_probe_site_matches(
		opcode, vm_read_memory_4(pc + 4u), vm_read_memory_4(pc + 8u),
		vm_read_memory_4(pc + 12u));
}

static void jit_sfx_queue_probe_dump_atexit(void)
{
	const uint64_t visits = s_sfx_queue_probe.visits;
	const uint32_t captured = s_sfx_queue_probe.captured;
	const uint32_t pef_base = s_sfx_queue_probe_resolved_pc ?
		s_sfx_queue_probe_resolved_pc - JIT_SFX_QUEUE_PEF_OFFSET : 0;
	fprintf(stderr,
	        "[SFX-QUEUE-PROBE] summary resolved_pc=%08x pef_base=%08x opcode=%08x compile_matches=%u "
	        "visits=%llu captured=%u process={pc:%08x,offset:%08x,compile:%u,visits:%llu}\n",
	        s_sfx_queue_probe_resolved_pc,
	        pef_base,
	        JIT_SFX_QUEUE_PROBE_OPCODE,
	        s_sfx_queue_probe_compile_matches, (unsigned long long)visits,
	        captured ? 1u : 0u, s_sfx_process_probe_resolved_pc,
	        JIT_SFX_PROCESS_PEF_OFFSET, s_sfx_process_probe_compile_matches,
	        (unsigned long long)s_sfx_process_probe_visits);
	if (!s_sfx_queue_probe_compile_matches) {
		fprintf(stderr, "[SFX-QUEUE-PROBE] NO COMPILE MATCH; probe tested nothing\n");
		return;
	}
	if (!visits) {
		fprintf(stderr, "[SFX-QUEUE-PROBE] compile matched but runtime liveness is ZERO\n");
		return;
	}
	if (!captured) {
		fprintf(stderr, "[SFX-QUEUE-PROBE] LIVE but no nonzero queue byte observed\n");
		return;
	}
	const uint32_t r0 = s_sfx_queue_probe.r0;
	const uint32_t r4 = s_sfx_queue_probe.r4;
	const uint32_t ea = s_sfx_queue_probe.ea;
	const uint32_t r6 = jit_sfx_queue_probe_r6(r4, ea);
	fprintf(stderr,
	        "[SFX-QUEUE-PROBE] last-nonzero r0=%08x r4=%08x r6=%08x "
	        "slot=%u ea=%08x\n",
	        r0, r4, r6, jit_sfx_queue_probe_slot(r4),
	        jit_sfx_queue_probe_ea(r4, r6));
}

void jit_sfx_queue_probe_init(void)
{
	const char *e = getenv("NS_JIT_SFX_QUEUE_PROBE");
	if (!e || !*e || strcmp(e, "0") == 0)
		return;
	if (!jit_sfx_queue_probe_env_enabled(e)) {
		fprintf(stderr,
		        "[SFX-QUEUE-PROBE] REFUSED NS_JIT_SFX_QUEUE_PROBE='%s' "
		        "(expected exact 1; probe disabled)\n", e);
		return;
	}
	s_sfx_queue_probe_enabled = 1;
	atexit(jit_sfx_queue_probe_dump_atexit);
	fprintf(stderr,
	        "[SFX-QUEUE-PROBE] ARMED relocation-safe signature opcode=%08x last-nonzero\n",
	        JIT_SFX_QUEUE_PROBE_OPCODE);
}

extern "C" int ppc_jit_aarch64_sfx_queue_get_latest(
	uint32_t *captured, uint32_t *r0, uint32_t *r4, uint32_t *ea,
	uint64_t *visits)
{
	if (!captured || !r0 || !r4 || !ea || !visits)
		return 0;
	/* Called only after the capsule spcflag has returned generated execution to
	 * the emulation thread. `captured` was published last by the inline latch. */
	*visits = s_sfx_queue_probe.visits;
	*captured = s_sfx_queue_probe.captured;
	*r0 = s_sfx_queue_probe.r0;
	*r4 = s_sfx_queue_probe.r4;
	*ea = s_sfx_queue_probe.ea;
	return s_sfx_queue_probe_enabled;
}

extern "C" void ppc_jit_aarch64_sfx_queue_reset_latest(void)
{
	/* ARM calls this only after generated code has obeyed the capsule spcflag.
	 * Clearing the whole tuple here prevents ordinary launch audio from being
	 * misreported as evidence produced after the authenticated quit modal. */
	s_sfx_queue_probe.visits = 0;
	s_sfx_queue_probe.captured = 0;
	s_sfx_queue_probe.r0 = 0;
	s_sfx_queue_probe.r4 = 0;
	s_sfx_queue_probe.ea = 0;
}

/* Forward declarations — lazy CR0 must be materialized before evicting
 * the register it depends on. Defined in the lazy CR0 section below.
 * Live host carry (s_live_ca) must be materialized before any NZCV-clobbering
 * boundary, XLATE flush, branch, C-call, or block exit. */
bool lazy_cr0_valid = false;
int  lazy_cr0_reg = -1;

/* Evict one slot: write back if dirty, mark free.
 * If the evicted register is lazy_cr0_reg, materialize CR0 first
 * (otherwise the deferred re-CMP would read a wrong value). */
void ra_evict(JitCompilerState &jit, int slot) {
	int host = RA_FIRST_REG + slot;
	if (lazy_cr0_valid && lazy_cr0_reg == host)
		emit_materialize_cr0(jit);
	int ppc = ra_host_to_ppc[slot];
	if (ppc >= 0) {
		if (ra_dirty[slot])
			a64_str_w_imm(jit.emit, host, RSTATE, PPCR_GPR(ppc));
		gs_r24_note_evict(jit, ppc);
		ra_ppc_to_host[ppc] = -1;
		if (ppc == s_lr_shadow_ppc)
			s_lr_shadow_ppc = -1;
	}
	ra_host_to_ppc[slot] = -1;
	ra_dirty[slot] = false;
}

/* #3493 Track 1 Step 2 + #36: pin hot DR 68k GPRs (r24->x21, r27->x22, r29->x23,
 * r3->x24, r4->x25) across arena->arena chained jumps, keeping x26..x28 as 3
 * dynamic LRU slots (>= max 3 GPR operands of any PPC integer op). */
bool s_arena_pin_active = false;
static constexpr int ARENA_PIN_PPC[ARENA_PIN_COUNT] = { 24, 27, 29, 3, 4 };
static inline bool ra_slot_is_pinned(int slot)
{
	return s_arena_pin_active && slot >= 0 && slot < ARENA_PIN_COUNT;
}
void emit_arena_pin_preload(JitCompilerState &jit)
{
	if (!s_arena_pin_active) return;
	if (__builtin_expect(s_arena_pin_mutant == ARENA_PIN_MUT_DROP_CODESTART_PRELOAD, 0)) return;
	for (int i = 0; i < ARENA_PIN_COUNT; ++i)
		a64_ldr_w_imm(jit.emit, RA_FIRST_REG + i, RSTATE, PPCR_GPR(ARENA_PIN_PPC[i]));
}
void ra_bind_arena_pins(void)
{
	if (!s_arena_pin_active) return;
	for (int i = 0; i < ARENA_PIN_COUNT; ++i) {
		const int ppc = ARENA_PIN_PPC[i];
		ra_ppc_to_host[ppc] = RA_FIRST_REG + i;
		ra_host_to_ppc[i] = ppc;
		ra_dirty[i] = false;
		ra_lru[i] = ++ra_clock;
	}
}
void emit_arena_pin_flush(JitCompilerState &jit, bool update_gs_r24)
{
	if (!s_arena_pin_active) return;
	for (int i = 0; i < ARENA_PIN_COUNT; ++i) {
		a64_str_w_imm(jit.emit, RA_FIRST_REG + i, RSTATE, PPCR_GPR(ARENA_PIN_PPC[i]));
		/* r24 is slot 0 (W21); transition gs_r24 as soon as its STR retires. */
		if (update_gs_r24 && i == 0)
			gs_r24_set(jit, GS_R24_MEM_X20);
	}
	if (s_arena_disp_opt_active)
		emit_arena_disp_flush_hits(jit);
}
bool s_r1r2_pin_active = false;
int s_pin_r1_r2_enabled = -1;
void emit_r1r2_pin_preload(JitCompilerState &jit)
{
	if (!s_r1r2_pin_active) return;
	a64_ldr_w_imm(jit.emit, RA_R1_HOST, RSTATE, PPCR_GPR(1));
	a64_ldr_w_imm(jit.emit, RA_R2_HOST, RSTATE, PPCR_GPR(2));
}
void ra_bind_r1r2_pins(void)
{
	if (!s_r1r2_pin_active) return;
	ra_ppc_to_host[1] = RA_R1_HOST;
	ra_ppc_to_host[2] = RA_R2_HOST;
	ra_r1r2_dirty[0] = false;
	ra_r1r2_dirty[1] = false;
}
void emit_r1r2_pin_flush_raw(JitCompilerState &jit)
{
	a64_str_w_imm(jit.emit, RA_R1_HOST, RSTATE, PPCR_GPR(1));
	a64_str_w_imm(jit.emit, RA_R2_HOST, RSTATE, PPCR_GPR(2));
}
void emit_r1r2_pin_flush(JitCompilerState &jit)
{
	if (!s_r1r2_pin_active) return;
	emit_r1r2_pin_flush_raw(jit);
}
void ra_flush_nonpinned(JitCompilerState &jit)
{
	const int first = s_arena_pin_active ? ARENA_PIN_COUNT : 0;
	for (int i = first; i < RA_NUM_REGS; i++) {
		if (ra_host_to_ppc[i] >= 0 && ra_dirty[i])
			a64_str_w_imm(jit.emit, RA_FIRST_REG + i, RSTATE, PPCR_GPR(ra_host_to_ppc[i]));
	}
	if (!s_arena_pin_active)
		gs_r24_note_flush_all(jit);
}

/* Find LRU slot to evict */
static int ra_find_lru(void) {
	const int first = s_arena_pin_active ? ARENA_PIN_COUNT : 0;
	int best = first;
	for (int i = first + 1; i < RA_NUM_REGS; i++)
		if (ra_lru[i] < ra_lru[best]) best = i;
	return best;
}

/* RA HOST-REGISTER INVARIANT (#1925): a host register that caches a 32-bit PPC
 * GPR holds that value ZERO-EXTENDED -- bits 63:32 are always 0.
 *
 * Why it has to be an invariant rather than "upper half undefined": several
 * emitters read the full X register of a cached GPR and are only correct when
 * the upper half is clean -- srw's 64-bit LSRV (which gives 0 for counts of
 * 32..63 only because the upper half is 0), addme/subfme's 64-bit carry sum
 * (bit 32 is the carry), and the VM-shadow intersection test's
 * `ADD X10,Xea,#width; CMP X10,X11`, whose Xea is a 64-bit a64_mov_reg() copy
 * of the base register when the displacement is 0.  (The guest access itself
 * uses `[Xbase, Wea, UXTW]` and ignores the upper half -- a dirty base is not
 * an out-of-range host access, only a wrong shadow-routing decision.)
 * In plain terms: one op that leaves stray bits above bit 31 silently corrupts
 * a later op in the same block (slw then srw returned 0x0fffffff instead of
 * 0x00ffffff), while the stored guest value still looks right.
 *
 * So every emitter that writes a cached GPR must produce a zero-extended value:
 * any W-form data-processing op or LDR W does this for free; a 64-bit (X-form)
 * result must be narrowed with `MOV Wd,Wn` (ORR Wd,WZR,Wn) before it lands in
 * the host register.  ra_load() satisfies it with LDR W.  What this does NOT
 * cover: the G5 doubleword helpers emit_load_gpr64/emit_store_gpr64 bypass the
 * RA cache entirely (see the COHERENCE WARNING there). */

/* Get ARM64 reg for reading PPC GPR n (loads from struct if not cached) */
int ra_load(JitCompilerState &jit, int n) {
	int host = ra_ppc_to_host[n];
	if (host >= 0) {
		if (!ra_host_is_r1r2(host))
			ra_lru[host - RA_FIRST_REG] = ++ra_clock;
		return host;
	}
	/* Not cached — load from struct and cache it */
	const int first = s_arena_pin_active ? ARENA_PIN_COUNT : 0;
	int slot = -1;
	for (int i = first; i < RA_NUM_REGS; i++) {
		if (ra_host_to_ppc[i] < 0) { slot = i; break; }
	}
	if (slot < 0) {
		slot = ra_find_lru();
		ra_evict(jit, slot);
	}
	host = RA_FIRST_REG + slot;
	a64_ldr_w_imm(jit.emit, host, RSTATE, PPCR_GPR(n));
	gs_r24_note_load(jit, n, host);
	ra_ppc_to_host[n] = host;
	ra_host_to_ppc[slot] = n;
	ra_dirty[slot] = false;
	ra_lru[slot] = ++ra_clock;
	return host;
}

/* Get ARM64 reg for writing PPC GPR n (marks dirty, allocates if needed) */
int ra_store(JitCompilerState &jit, int n) {
	if (n == s_lr_shadow_ppc &&
	    __builtin_expect(s_arena_pin_mutant != ARENA_PIN_MUT_LR_FWD_STALE, 1))
		s_lr_shadow_ppc = -1;
	int host = ra_ppc_to_host[n];
	if (host >= 0) {
		if (ra_host_is_r1r2(host)) {
			ra_r1r2_dirty[host - RA_R1_HOST] = true;
			return host;
		}
		int slot = host - RA_FIRST_REG;
		ra_dirty[slot] = true;
		ra_lru[slot] = ++ra_clock;
		gs_r24_note_store(n, host);
		return host;
	}
	/* Allocate — same as load but don't bother loading old value */
	const int first = s_arena_pin_active ? ARENA_PIN_COUNT : 0;
	int slot = -1;
	for (int i = first; i < RA_NUM_REGS; i++) {
		if (ra_host_to_ppc[i] < 0) { slot = i; break; }
	}
	if (slot < 0) {
		slot = ra_find_lru();
		ra_evict(jit, slot);
	}
	host = RA_FIRST_REG + slot;
	ra_ppc_to_host[n] = host;
	ra_host_to_ppc[slot] = n;
	ra_dirty[slot] = true;
	ra_lru[slot] = ++ra_clock;
	gs_r24_note_store(n, host);
	return host;
}

/* Reserve a host register for writing PPC GPR n WITHOUT binding or marking it
 * dirty yet.  If n is already cached, returns its current host register (which
 * still holds n's pre-instruction value and dirty bit).  Otherwise allocates a
 * free slot (evicting LRU if full) and leaves the slot unbound (ra_host_to_ppc
 * == -1, ra_dirty == false) so an intervening memory access that faults or
 * takes an xlate cold-miss slow-exit sees the exact pre-instruction RA state.
 * Call ra_commit_store(jit, n, host) immediately after the load succeeds. */
int ra_reserve_store(JitCompilerState &jit, int n) {
	int host = ra_ppc_to_host[n];
	if (host >= 0)
		return host;
	const int first = s_arena_pin_active ? ARENA_PIN_COUNT : 0;
	int slot = -1;
	for (int i = first; i < RA_NUM_REGS; i++) {
		if (ra_host_to_ppc[i] < 0) { slot = i; break; }
	}
	if (slot < 0) {
		slot = ra_find_lru();
		ra_evict(jit, slot);
	}
	return RA_FIRST_REG + slot;
}

void ra_commit_store(JitCompilerState &jit, int n, int host) {
	(void)jit;
	if (n == s_lr_shadow_ppc &&
	    __builtin_expect(s_arena_pin_mutant != ARENA_PIN_MUT_LR_FWD_STALE, 1))
		s_lr_shadow_ppc = -1;
	if (ra_host_is_r1r2(host)) {
		ra_ppc_to_host[n] = host;
		ra_r1r2_dirty[host - RA_R1_HOST] = true;
		return;
	}
	int slot = host - RA_FIRST_REG;
	ra_ppc_to_host[n] = host;
	ra_host_to_ppc[slot] = n;
	ra_dirty[slot] = true;
	ra_lru[slot] = ++ra_clock;
	gs_r24_note_store(n, host);
}


/* Flush all dirty cached regs back to struct (call at block exit). Also flushes the
 * FP RA — int and FP barriers coincide (every block-terminating site flushes both),
 * so coupling here guarantees FP dirty values reach the struct at every exit/chain/
 * interp-call without needing a separate call at each of the 6 ra_flush_all sites. */
void ra_flush_all(JitCompilerState &jit) {
	if (s_arena_pin_active) {
		if (__builtin_expect(s_arena_pin_mutant != ARENA_PIN_MUT_DROP_BLR_FLUSH, 1))
			emit_arena_pin_flush(jit, true);
		ra_flush_nonpinned(jit);
		ra_fp_flush_all(jit);
		return;
	}
	if (s_r1r2_pin_active)
		emit_r1r2_pin_flush(jit);
	for (int i = 0; i < RA_NUM_REGS; i++) {
		if (ra_host_to_ppc[i] >= 0 && ra_dirty[i])
			a64_str_w_imm(jit.emit, RA_FIRST_REG + i, RSTATE, PPCR_GPR(ra_host_to_ppc[i]));
	}
	gs_r24_note_flush_all(jit);
	ra_fp_flush_all(jit);
}

/* Materialize only state consumed by an inline diagnostic helper. Unlike a
 * full RA flush this leaves unrelated cached GPRs untouched; the generated C
 * call is bounded to one exact store and the block exits immediately after it. */
void ra_materialize_gpr(JitCompilerState &jit, int ppc)
{
	const int host = ra_ppc_to_host[ppc];
	if (host >= 0 && (ra_host_is_r1r2(host) ||
	                  ra_dirty[host - RA_FIRST_REG] ||
	                  (ra_slot_is_pinned(host - RA_FIRST_REG) &&
	                   __builtin_expect(s_arena_pin_mutant != ARENA_PIN_MUT_DROP_BLR_FLUSH, 1))))
		a64_str_w_imm(jit.emit, host, RSTATE, PPCR_GPR(ppc));
}


/* Record the first nonzero byte produced by the exact guest lbzx. This stays
 * inline because the teardown wall can execute the load hundreds of millions
 * of times: a helper call would perturb the observable and require a full lazy
 * state barrier. Only the three values consumed below are materialized. */
void emit_sfx_queue_probe(JitCompilerState &jit, int value_reg, int r4_reg, int ea_reg)
{
	emit_load_imm64(jit, 16, (uint64_t)(uintptr_t)&s_sfx_queue_probe);
	emit32(jit, 0xF9400000 | (16 << 5) | 17);                    /* LDR X17,[X16] */
	emit32(jit, 0x91000400 | (17 << 5) | 17);                    /* ADD X17,X17,#1 */
	emit32(jit, 0xF9000000 | (16 << 5) | 17);                    /* STR X17,[X16] */
	uint32_t *zero_skip = jit.emit.code_ptr; emit32(jit, 0);          /* CBZ Wvalue,done */
	emit32(jit, 0xB9000000 | (3 << 10) | (16 << 5) | value_reg); /* STR Wvalue,[X16,#12] */
	emit32(jit, 0xB9000000 | (4 << 10) | (16 << 5) | r4_reg);    /* STR Wr4,[X16,#16] */
	emit32(jit, 0xB9000000 | (5 << 10) | (16 << 5) | ea_reg);    /* STR Wea,[X16,#20] */
	emit_load_imm32(jit, 17, 1);
	/* Publish last so the exit reader cannot describe a partial tuple. */
	emit32(jit, 0xB9000000 | (2 << 10) | (16 << 5) | 17);        /* STR W17,[X16,#8] */
	const int32_t zero_off =
		(int32_t)((uint8_t *)jit.emit.code_ptr - (uint8_t *)zero_skip);
	*zero_skip = 0x34000000 | (((zero_off >> 2) & 0x7ffff) << 5) | value_reg;
}

void emit_sfx_process_probe(JitCompilerState &jit)
{
	/* One inline counter at the authentic drain producer entry. Calling C here
	 * would perturb the audio callback cadence whose liveness this measures. */
	emit_load_imm64(jit, 16, (uint64_t)(uintptr_t)&s_sfx_process_probe_visits);
	emit32(jit, 0xF9400000 | (16 << 5) | 17); /* LDR X17,[X16] */
	emit32(jit, 0x91000400 | (17 << 5) | 17); /* ADD X17,X17,#1 */
	emit32(jit, 0xF9000000 | (16 << 5) | 17); /* STR X17,[X16] */
}

/* RA-aware GPR access for unconverted instruction handlers.
 * If the GPR is already cached in the RA, emit a MOV from/to the RA register
 * (keeping the cache coherent).  Otherwise fall back to direct struct LDR/STR.
 * Converted handlers call ra_load/ra_store directly for zero-copy access. */
void emit_load_gpr(JitCompilerState &jit, int rd, int n) {
	int host = ra_ppc_to_host[n];
	if (host >= 0) {
		if (host != rd) a64_mov_reg(jit.emit, rd, host);
		if (!ra_host_is_r1r2(host))
			ra_lru[host - RA_FIRST_REG] = ++ra_clock;
	} else {
		a64_ldr_w_imm(jit.emit, rd, RSTATE, PPCR_GPR(n));
	}
}

static void emit_store_gpr(JitCompilerState &jit, int rs, int n) {
	if (n == s_lr_shadow_ppc &&
	    __builtin_expect(s_arena_pin_mutant != ARENA_PIN_MUT_LR_FWD_STALE, 1))
		s_lr_shadow_ppc = -1;
	int host = ra_ppc_to_host[n];
	if (host >= 0) {
		if (host != rs) a64_mov_reg(jit.emit, host, rs);
		if (ra_host_is_r1r2(host)) {
			ra_r1r2_dirty[host - RA_R1_HOST] = true;
		} else {
			ra_dirty[host - RA_FIRST_REG] = true;
			ra_lru[host - RA_FIRST_REG] = ++ra_clock;
		}
	} else {
		a64_str_w_imm(jit.emit, rs, RSTATE, PPCR_GPR(n));
	}
}

/* ---- Unified FP/VR register allocator functions (V16-V31) ----
 * Structural copy of the integer RA, but: (a) evicts via raw STR Dn (FPR) or
 * STR Qn (VR) -- no GP temp / RTMP / NZCV touched, so the integer
 * RTMP-across-ra_store landmine cannot recur here; (b) no lazy-CR0 hook.
 * Disjoint from V0-V7 scratch and the int RA's x21-x28. */
void ra_fp_reset(JitCompilerState &jit) {
	for (int i = 0; i < 32; i++) {
		ra_fp_ppc_to_host[i] = -1;
		ra_vr_ppc_to_host[i] = -1;
	}
	for (int i = 0; i < RA_VEC_NUM_REGS; i++) {
		ra_vec_kind[i] = RA_VEC_FREE;
		ra_vec_host_to_ppc[i] = -1;
		ra_vec_dirty[i] = false;
		ra_vec_lru[i] = 0;
	}
	ra_vec_clock = 0;
	ra_vr_nj_clean_mask = 0;
	s_vscr_sat_qc_armed = false;
	if (s_vscr_hoisted)
		a64_ldr_w_imm(jit.emit, RSHADOW_VSCR, RSTATE, PPCR_VSCR);
}

void ra_vec_evict(JitCompilerState &jit, int slot) {
	if (s_vfp_spec_unfixed_mask != 0) {
		const uint32_t hbit = 1u << (uint32_t)(RA_VEC_FIRST_REG + slot);
		if ((s_vfp_spec_unfixed_mask | s_vfp_spec_live_in_mask | s_vfp_spec_snap_pool_mask) & hbit)
			emit_vfp_spec_flush_nan(jit);
	}
	int ppc = ra_vec_host_to_ppc[slot];
	if (ppc >= 0) {
		int host = RA_VEC_FIRST_REG + slot;
		if (ra_vec_kind[slot] == RA_VEC_FPR) {
			if (ra_vec_dirty[slot])
				emit_store_fpr_raw(jit, host, ppc);
			ra_fp_ppc_to_host[ppc] = -1;
		} else if (ra_vec_kind[slot] == RA_VEC_VR) {
			if (ra_vec_dirty[slot])
				emit_store_vr_raw(jit, host, ppc);
			ra_vr_ppc_to_host[ppc] = -1;
		}
	}
	ra_vec_kind[slot] = RA_VEC_FREE;
	ra_vec_host_to_ppc[slot] = -1;
	ra_vec_dirty[slot] = false;
	ra_vr_nj_clean_mask &= ~(1u << slot);
}

/* Allocate a free slot in [lo, hi), or evict the LRU non-pinned slot in [lo, hi).
 * Callers with multiple live operands pass pin_mask so later operand allocations
 * can never evict an operand already allocated for the same instruction. */
int ra_vec_alloc_slot(JitCompilerState &jit, int lo, int hi, uint32_t pin_mask) {
	for (int i = lo; i < hi; i++)
		if (ra_vec_kind[i] == RA_VEC_FREE &&
		    !(s_vfp_spec_snap_pool_mask & (1u << (uint32_t)(RA_VEC_FIRST_REG + i))))
			return i;
	for (int i = lo; i < hi; i++)
		if (ra_vec_kind[i] == RA_VEC_FREE) {
			emit_vfp_spec_flush_nan(jit);
			return i;
		}
	int best = -1;
	for (int i = lo; i < hi; i++) {
		if (pin_mask & (1u << i))
			continue;
		if (best < 0 || ra_vec_lru[i] < ra_vec_lru[best])
			best = i;
	}
	ra_vec_evict(jit, best);
	return best;
}

/* Get the V-reg holding FPR n for READING (loads from struct if not cached). */
int ra_fp_load(JitCompilerState &jit, int n, uint32_t pin_mask) {
	int host = ra_fp_ppc_to_host[n];
	if (host >= 0) {
		ra_vec_lru[host - RA_VEC_FIRST_REG] = ++ra_vec_clock;
		return host;
	}
	int lo, hi;
	ra_fp_pool_range(lo, hi);
	int slot = ra_vec_alloc_slot(jit, lo, hi, pin_mask);
	host = RA_VEC_FIRST_REG + slot;
	emit_load_fpr_raw(jit, host, n);
	ra_fp_ppc_to_host[n] = host;
	ra_vec_kind[slot] = RA_VEC_FPR;
	ra_vec_host_to_ppc[slot] = n;
	ra_vec_dirty[slot] = false;
	ra_vec_lru[slot] = ++ra_vec_clock;
	return host;
}

/* Get the V-reg for WRITING FPR n (marks dirty, allocates if needed). */
int ra_fp_store(JitCompilerState &jit, int n, uint32_t pin_mask) {
	int host = ra_fp_ppc_to_host[n];
	if (host >= 0) {
		int slot = host - RA_VEC_FIRST_REG;
		ra_vec_dirty[slot] = true;
		ra_vec_lru[slot] = ++ra_vec_clock;
		return host;
	}
	int lo, hi;
	ra_fp_pool_range(lo, hi);
	int slot = ra_vec_alloc_slot(jit, lo, hi, pin_mask);
	host = RA_VEC_FIRST_REG + slot;
	ra_fp_ppc_to_host[n] = host;
	ra_vec_kind[slot] = RA_VEC_FPR;
	ra_vec_host_to_ppc[slot] = n;
	ra_vec_dirty[slot] = true;
	ra_vec_lru[slot] = ++ra_vec_clock;
	return host;
}

/* Flush all dirty cached FPRs and VRs back to RSTATE (call at every
 * block-terminating site, paired 1:1 with ra_flush_all). Retains mappings
 * and dirty bits for conditional-branch / passive-observer continuations. */
void ra_fp_flush_all(JitCompilerState &jit) {
	emit_vfp_spec_flush_nan(jit);
	for (int i = 0; i < RA_VEC_NUM_REGS; i++) {
		if (ra_vec_host_to_ppc[i] < 0 || !ra_vec_dirty[i])
			continue;
		int host = RA_VEC_FIRST_REG + i;
		if (ra_vec_kind[i] == RA_VEC_FPR)
			emit_store_fpr_raw(jit, host, ra_vec_host_to_ppc[i]);
		else if (ra_vec_kind[i] == RA_VEC_VR)
			emit_store_vr_raw(jit, host, ra_vec_host_to_ppc[i]);
	}
	emit_vscr_sat_qc_flush(jit);
}

void ra_vec_flush_and_invalidate_all(JitCompilerState &jit) {
	bool any_occupied = false;
	for (int i = 0; i < RA_VEC_NUM_REGS; i++) {
		if (ra_vec_host_to_ppc[i] >= 0) {
			any_occupied = true;
			break;
		}
	}
	if (any_occupied) {
		ra_fp_flush_all(jit);
		for (int i = 0; i < RA_VEC_NUM_REGS; i++) {
			if (ra_vec_host_to_ppc[i] >= 0)
				ra_vec_evict(jit, i);
		}
	}
}

/* B-prime XLATE overlay: ra_flush_all() plus marking every cached register clean, so the
 * architectural register file matches the instruction boundary (see the compile loop). */
void ns_xl_flush_and_clean(JitCompilerState &jit) {
	emit_vfp_spec_flush_nan(jit);
	emit_flush_live_ca(jit);
	/* #3493 Step 2: pinned arena GPRs (W21..W24) are flushed only on the cold XLATE slow
	 * exit arm (not before every hot hit/served access), with pinned update-form writebacks
	 * deferred until after emit_guest_* completes. */
	const int first = s_arena_pin_active ? ARENA_PIN_COUNT : 0;
	for (int i = first; i < RA_NUM_REGS; i++)
		if (ra_host_to_ppc[i] >= 0 && ra_dirty[i]) {
			a64_str_w_imm(jit.emit, RA_FIRST_REG + i, RSTATE, PPCR_GPR(ra_host_to_ppc[i]));
			ra_dirty[i] = false;
		}
	for (int i = 0; i < RA_VEC_NUM_REGS; i++) {
		if (ra_vec_host_to_ppc[i] < 0 || !ra_vec_dirty[i])
			continue;
		int host = RA_VEC_FIRST_REG + i;
		if (ra_vec_kind[i] == RA_VEC_FPR)
			emit_store_fpr_raw(jit, host, ra_vec_host_to_ppc[i]);
		else if (ra_vec_kind[i] == RA_VEC_VR)
			emit_store_vr_raw(jit, host, ra_vec_host_to_ppc[i]);
		ra_vec_dirty[i] = false;
	}
}

/* 64-bit GPR access for G5/PPC64 instructions.
   Uses gpr[n] (low 32) + gpr_hi[n] (high 32) as a split 64-bit register.
   On little-endian ARM64: load low word, load high word, combine.
 *
 * COHERENCE WARNING: these helpers access PPCR_GPR(n) (the low word) directly,
 * bypassing the RA cache.  If a preceding RA-converted instruction dirtied GPR n
 * in an RA register (x21-x28), the load here reads the STALE struct value, and
 * the store side leaves the RA's cached copy stale.  Safe today ONLY because
 * every caller is a PPC64 doubleword op (sld/srd/ld/std/cntlzd/lwa/...) that a
 * 32-bit Mac OS 8/9 guest never issues — so the hole is currently UNREACHABLE.
 *
 * WHY THIS ISN'T FIXED YET: with no reachable workload the fix is both
 * unprofitable (fixes a bug nobody can hit) and unverifiable.  The opcode
 * harness runs interpreter-vs-interpreter by default, so it cannot catch a
 * JIT-only coherence bug, and a booted 32-bit guest never executes these
 * opcodes.  Fixing now = changing a hot helper with no test able to catch a
 * slip.  Deferred to whenever a G5/PPC64 guest path is added — at that point it
 * becomes BOTH reachable AND verifiable (NS_JIT_VERIFY=1 diffs every JIT block
 * against the interpreter).  Tracked: docs/planning/OPTIMIZATION-PLAN.md, item P1a #3.
 *
 * FOR THE FUTURE IMPLEMENTER — the obvious fix has a trap.  You CANNOT simply
 * route the low word through emit_load_gpr/emit_store_gpr: their cached path
 * uses a64_mov_reg, which is a 64-bit `ORR Xd,XZR,Xn`.  RA host registers are
 * required to hold their value zero-extended (see the RA HOST-REGISTER INVARIANT
 * at ra_load, #1925), but a 32-bit-only emitter that ever broke that rule would
 * drag stray upper bits into the `ORR Xd, Xd, Xtmp LSL #32` combine below and
 * corrupt the HIGH word.  Prefer a 32-bit zero-extending move
 * (`ORR Wd,WZR,Wn`) on the cached low-word path so this helper does not depend
 * on it.  The high word
 * (PPCR_GPR_HI) stays a direct struct access — the RA never caches it.  Then
 * validate with a JIT-mode coherence vector the default harness won't cover:
 * dirty Rn with a 32-bit op, follow with a 64-bit op that reads Rn, run under
 * NS_TEST_JIT=1, and diff against the interpreter. */
void emit_load_gpr64_tmp(JitCompilerState &jit, int xd, int n, int tmp) {
	/* LDR Wd, [RSTATE, #gpr_lo] — low 32 bits, zero-extends to Xd */
	a64_ldr_w_imm(jit.emit, xd, RSTATE, PPCR_GPR(n));
	/* LDR Wtmp, [RSTATE, #gpr_hi] — high 32 bits, zero-extends to Xtmp */
	a64_ldr_w_imm(jit.emit, tmp, RSTATE, PPCR_GPR_HI(n));
	/* Combine into 64-bit Xd: Xd = (hi << 32) | lo
	 * ORR Xd, Xd, Xtmp, LSL #32: imm6=32 at bits 15-10 of the ORR shifted-reg form */
	emit32(jit, 0xAA000000 | (tmp << 16) | (0x20 << 10) | (xd << 5) | xd);
	/* NOTE: the ORR above is the correct and complete 64-bit combine.
	 * No BFI needed here. */
}

void emit_load_gpr64(JitCompilerState &jit, int xd, int n) {
	int tmp = (xd == RTMP0) ? RTMP1 : RTMP0;
	emit_load_gpr64_tmp(jit, xd, n, tmp);
}

/* See COHERENCE WARNING on emit_load_gpr64_tmp above — same applies here. */
void emit_store_gpr64(JitCompilerState &jit, int xs, int n) {
	if (n == s_lr_shadow_ppc)
		s_lr_shadow_ppc = -1;
	/* Store low 32: STR Ws, [RSTATE, #gpr_lo] */
	a64_str_w_imm(jit.emit, xs, RSTATE, PPCR_GPR(n));
	/* Store high 32: LSR Xtmp, Xs, #32; STR Wtmp, [RSTATE, #gpr_hi]
	 * LSR Xd,Xn,#32 = UBFM Xd,Xn,#immr=32,#imms=63 = 0xD360FC00|(Xn<<5)|Xd */
	int tmp = (xs == RTMP0) ? RTMP1 : RTMP0;
	emit32(jit, 0xD360FC00 | (xs << 5) | tmp); /* LSR Xtmp, Xs, #32 */
	a64_str_w_imm(jit.emit, tmp, RSTATE, PPCR_GPR_HI(n));
}

/* Emit LSL Xd,Xn,#imm (64-bit logical shift left, 1 <= imm <= 63) */
void emit_lsl64_imm(JitCompilerState &jit, int rd, int rn, int imm) {
	if (imm <= 0 || imm >= 64) return;
	int immr = (64 - imm) & 63;
	int imms = 63 - imm;
	emit32(jit, 0xD3400000 | (immr << 16) | (imms << 10) | (rn << 5) | rd);
}

/* Emit LSR Xd,Xn,#imm (64-bit logical shift right, 1 <= imm <= 63) */
void emit_lsr64_imm(JitCompilerState &jit, int rd, int rn, int imm) {
	if (imm <= 0 || imm >= 64) return;
	emit32(jit, 0xD3400000 | (imm << 16) | (63 << 10) | (rn << 5) | rd);
}

/* Load a 64-bit immediate into a 64-bit register (MOVZ + up to 3 MOVK) */
void emit_load_imm64(JitCompilerState &jit, int rd, uint64_t imm) {
	static int codegen_only = -1;
	if (codegen_only < 0) {
		const char *v = getenv("NS_TEST_JIT_CODEGEN_ONLY");
		codegen_only = (v && *v && strcmp(v, "0") != 0) ? 1 : 0;
	}
	uint16_t p[4];
	for (int i = 0; i < 4; i++) p[i] = (imm >> (i * 16)) & 0xFFFF;
	if (codegen_only &&
	    (imm >> 32) != 0 && (imm >> 48) == 0 &&
	    (imm & 0xFFFFFFFFULL) != 0) {
		/* Under NS_TEST_JIT_CODEGEN_ONLY (offline golden codegen gate), emit a
		 * fixed 3-word MOVZ/MOVK/MOVK for 48-bit host pointers so macOS ASLR
		 * 64 KiB boundary slides (p[0]==0) never drop a halfword and shift
		 * cold counts/branch offsets. Zero effect on production codegen;
		 * (imm & 0xFFFFFFFFULL) != 0 keeps 1-word NATMEM_OFFSET intact. */
		a64_movz(jit.emit, rd, p[0], 0);
		a64_movk(jit.emit, rd, p[1], 1);
		a64_movk(jit.emit, rd, p[2], 2);
		return;
	}
	int first = 0;
	for (int i = 0; i < 4; i++) { if (p[i]) { first = i; break; } }
	a64_movz(jit.emit, rd, p[first], first);
	for (int i = 0; i < 4; i++)
		if (i != first && p[i]) a64_movk(jit.emit, rd, p[i], i);
}

/* Audit #2: when lo == 0 && hi != 0, emit 1-insn MOVZ Xd, #hi, LSL #16 instead
 * of MOVZ Xd, #0 + MOVK Xd, #hi, LSL #16 (identical 64-bit zero-extended result).
 * Default ON; NS_JIT_IMM32_LO0_OPT=0 disables for A/B comparison. */
static int s_jit_imm32_lo0_opt = -1;
static inline bool jit_imm32_lo0_opt_enabled(void) {
	if (__builtin_expect(s_jit_imm32_lo0_opt < 0, 0)) {
		const char *e = getenv("NS_JIT_IMM32_LO0_OPT");
		s_jit_imm32_lo0_opt = (e && *e) ? (strcmp(e, "0") != 0) : 1;
	}
	return s_jit_imm32_lo0_opt == 1;
}

void emit_load_imm32(JitCompilerState &jit, int rd, int32_t imm) {
	uint32_t u = (uint32_t)imm;
	uint16_t lo = u & 0xFFFF;
	uint16_t hi = (u >> 16) & 0xFFFF;
	if (imm >= 0 && imm < 65536) {
		a64_movz(jit.emit, rd, lo, 0);
	} else if (imm < 0 && imm >= -65536) {
		emit32(jit, 0x12800000 | ((uint32_t)(uint16_t)(~u) << 5) | rd); /* MOVN Wd, #~u */
	} else if (lo == 0 && jit_imm32_lo0_opt_enabled()) {
		a64_movz(jit.emit, rd, hi, 1); /* MOVZ Xd, #hi, LSL #16 (hi != 0; zero-extends upper 32) */
	} else {
		a64_movz(jit.emit, rd, lo, 0);
		if (hi) a64_movk(jit.emit, rd, hi, 1);
	}
}

/* AND Wd, Wn, #mask — try ARM64 bitmask-immediate first (1 insn), fall back
 * to emit_load_imm32 + AND-register (2-3 insns) for non-encodable masks.
 * Technique: ARM64 logical-immediate encoding (B2, inspired by Dolphin's
 * JitArm64 and VIXL's LogicalImmediate).  992/1024 PPC masks are encodable.
 * Encoder in ppc-logical-imm.hpp. */
void emit_and_imm32(JitCompilerState &jit, int wd, int wn, uint32_t mask, int scratch) {
	uint32_t enc;
	if (a64_encode_logical_imm(mask, false, &enc)) {
		emit32(jit, 0x12000000 | enc | (wn << 5) | wd); /* AND Wd, Wn, #mask */
	} else {
		emit_load_imm32(jit, scratch, (int32_t)mask);
		emit32(jit, 0x0A000000 | (scratch << 16) | (wn << 5) | wd); /* AND Wd, Wn, Wscratch */
	}
}

/* ORR Wd, Wn, #imm -- 1-insn ARM64 logical immediate when encodable, else MOV+ORR. */
void emit_orr_imm32(JitCompilerState &jit, int wd, int wn, uint32_t imm, int scratch) {
	uint32_t enc;
	if (a64_encode_logical_imm(imm, false, &enc)) {
		emit32(jit, 0x32000000u | enc | ((uint32_t)wn << 5) | (uint32_t)wd); /* ORR Wd, Wn, #imm */
	} else {
		emit_load_imm32(jit, scratch, (int32_t)imm);
		emit32(jit, 0x2A000000u | ((uint32_t)scratch << 16) | ((uint32_t)wn << 5) | (uint32_t)wd); /* ORR Wd, Wn, Wscratch */
	}
}

/* EOR Wd, Wn, #imm -- 1-insn ARM64 logical immediate when encodable, else MOV+EOR. */
void emit_eor_imm32(JitCompilerState &jit, int wd, int wn, uint32_t imm, int scratch) {
	uint32_t enc;
	if (a64_encode_logical_imm(imm, false, &enc)) {
		emit32(jit, 0x52000000u | enc | ((uint32_t)wn << 5) | (uint32_t)wd); /* EOR Wd, Wn, #imm */
	} else {
		emit_load_imm32(jit, scratch, (int32_t)imm);
		emit32(jit, 0x4A000000u | ((uint32_t)scratch << 16) | ((uint32_t)wn << 5) | (uint32_t)wd); /* EOR Wd, Wn, Wscratch */
	}
}

/* Flag-setting ANDS Wd, Wn, #mask (sets N/Z from result, C=0, V=0).
 * Used by andi./andis. so CR0 update needs no trailing CMP Wn, #0. */
void emit_ands_imm32(JitCompilerState &jit, int wd, int wn, uint32_t mask, int scratch) {
	uint32_t enc;
	if (a64_encode_logical_imm(mask, false, &enc)) {
		emit32(jit, 0x72000000 | enc | (wn << 5) | wd); /* ANDS Wd, Wn, #mask */
	} else {
		emit_load_imm32(jit, scratch, (int32_t)mask);
		emit32(jit, 0x6A000000 | (scratch << 16) | (wn << 5) | wd); /* ANDS Wd, Wn, Wscratch */
	}
}

/* ADD Wd, Wn, #simm — optimize 32-bit addition with immediate.
 * Emits 1 instruction when simm == 0 (MOV) or |simm| <= 4095 (ADD/SUB imm12).
 * Falls back to emit_load_imm32 + ADD Wd, Wn, Wm (2-3 insns) for larger immediates.
 * Carefully avoids clobbering rn, rd, or RTMP1 (which may hold a pending store value). */

/* CMP Wn, #simm — optimize 32-bit signed compare with immediate.
 * Emits 1 instruction when simm >= 0 && simm <= 4095 (CMP #imm12 = SUBS WZR, Wn, #imm12)
 * or simm < 0 && simm >= -4095 (CMN #imm12 = ADDS WZR, Wn, #imm12).
 * Preserves exact N/V signed condition codes across signed overflow boundaries.
 * Falls back to emit_load_imm32(scratch, simm) + SUBS WZR, Wn, Wscratch. */

/* CMP Wn, #uimm — optimize 32-bit unsigned compare with immediate.
 * Emits 1 instruction when uimm <= 4095 (CMP #imm12 = SUBS WZR, Wn, #imm12).
 * Preserves exact unsigned CC (carry clear = unsigned less) condition code.
 * Falls back to emit_load_imm32(scratch, uimm) + SUBS WZR, Wn, Wscratch. */


/* Update CR0 based on a 32-bit result in ARM64 register 'rd'.
   CR0: bit31=LT(negative), bit30=GT(positive nonzero), bit29=EQ(zero), bit28=SO(from XER) */
/* Read XER[SO] (byte at offset PPCR_XER_SO) into register rd as 0 or 1 */
void emit_read_xer_so(JitCompilerState &jit, int rd) {
	emit32(jit, 0x39400000 | (PPCR_XER_SO << 10) | (RSTATE << 5) | rd); /* LDRB Wt, [Xn, #off] */
}

/* NS_JIT_CR0W_LOG=LO-HI (68k r24 window, hex): log every arena CR0 write (compile pc + the
 * resulting CR) while the 68k PC (gpr24) is in [LO,HI). Finds the cross-block CR0 clobber that
 * PC-gating can't (prefetch offsets r24, per-opcode handlers scatter the beq): one boot shows the
 * tst.w stub write CR0=EQ then the bug-op write CR0=GT = the clobber pc. Diagnostic, default-OFF. */
extern "C" { volatile uint32_t g_cr0w_log[8192]; volatile uint32_t g_cr0w_r24[4096]; volatile uint32_t g_cr0w_n = 0; }
uint32_t s_cr0w_compile_pc = 0;
static int s_cr0w_enabled = -1;
static uint32_t s_cr0w_lo = 0, s_cr0w_hi = 0;
static void cr0w_dump_atexit(void) {
	fprintf(stderr, "[CR0W] %u writes logged (window %08x-%08x)\n",
	        (unsigned)g_cr0w_n, s_cr0w_lo, s_cr0w_hi);
	for (uint32_t i = 0; i < g_cr0w_n && i < 4096; i++)
		fprintf(stderr, "[CR0W] #%u pc=%08x CR=%08x (CR0nib=%x) r24=%08x\n",
		        i, g_cr0w_log[i*2], g_cr0w_log[i*2+1], (g_cr0w_log[i*2+1] >> 28) & 0xf, g_cr0w_r24[i]);
}
bool cr0w_enabled(void) {
	if (__builtin_expect(s_cr0w_enabled < 0, false)) {
		s_cr0w_enabled = 0;
		const char *e = getenv("NS_JIT_CR0W_LOG");
		if (e && *e) {
			s_cr0w_lo = (uint32_t)strtoul(e, NULL, 16);
			const char *d = strchr(e, '-');
			if (d) { s_cr0w_hi = (uint32_t)strtoul(d + 1, NULL, 16);
				s_cr0w_enabled = 1; atexit(cr0w_dump_atexit); }
		}
	}
	return s_cr0w_enabled == 1;
}

/* Intra-block live-NZCV state for compare/record-form + conditional branch fusion,
 * and dead-CR-field mask for intra-block dead-CR elision.
 *
 * Contract for NZCV fusion:
 *  - s_live_nzcv_code_ptr records jit_code_ptr immediately after the CR-writing
 *    instruction finished emitting (emit_cr_field_from_nzcv_core preserves NZCV).
 *  - A following branch may branch directly on NZCV only when
 *    jit_code_ptr == s_live_nzcv_code_ptr (proving zero ARM64 instructions,
 *    except explicitly tracked flag-preserving flushes, ran in between) and the
 *    branch tests a non-SO bit of s_live_nzcv_crd.
 *  - JIT_NZCV_RESULT_NZ comes from ADDS/SUBS/NEGS where V may be 1 on signed
 *    overflow, so only LT (MI, N==1) and EQ (Z==1) and their complements fuse;
 *    GT/LE fall back to CR bit test. CMP #0 and ANDS/BICS guarantee V==0, so
 *    they publish JIT_NZCV_SIGNED_CMP and fuse all six signed predicates.
 *  - Architectural CR[crd] is STILL materialized by the producer whenever live,
 *    so fall-through and taken targets always observe exact PPC CR + XER.SO.
 *
 * Contract for dead-CR elision:
 *  - s_dead_cr_mask bit crd is set by compile_block() only after proving that
 *    every intervening instruction up to an unconditional overwrite of crd is
 *    natively compiled, non-faulting, non-branching, non-CR-reading, within the
 *    same XLATE page and well inside code-cache headroom. */
JitNzcvKind s_live_nzcv_kind = JIT_NZCV_NONE;
uint32_t s_live_nzcv_crd = 0;
uint32_t *s_live_nzcv_code_ptr = NULL;
uint32_t *s_live_mftb_code_ptr = NULL;
uint8_t s_live_mftb_reuses = 0;
uint8_t s_dead_cr_mask = 0;
bool s_jit_skip_any_armed = false;
SlSinkCrState s_sl_sink_cr = {};

/* Bisect switch NS_JIT_NO_OE=1: fall back to interpreter for all OE=1 arithmetic. */

/* Intra-block live host carry (NZCV.C tracks XER[CA]) and dead-XER[CA] elision.
 *
 * Contract for live host carry (s_live_ca):
 *  - JIT_CA_MEM:        XER[CA] is authoritative in PPCR_XER_CA only.
 *  - JIT_CA_LIVE_CLEAN: NZCV.C == XER[CA] and PPCR_XER_CA already matches.
 *  - JIT_CA_LIVE_DIRTY: NZCV.C == XER[CA], NOT yet materialized to PPCR_XER_CA.
 *  - emit_flush_live_ca() MUST run before any NZCV clobber, faulting memory op,
 *    trap, branch, C-call, block exit, or PPCR_XER_CA reader (mfxer/mcrxr).
 *  - Defense in depth: lazy_flush_cr0(), ns_xl_flush_and_clean(), epilogues,
 *    and the conservative allowlist gate at the top of compile_one() all flush
 *    dirty live carry before emitting any non-allowlisted code.
 *  - emit_flush_live_ca() emits CSET+STRB (which preserves NZCV) and advances
 *    s_live_nzcv_code_ptr when it was live at jit_code_ptr, keeping live-NZCV
 *    branch fusion (e.g. addic. + bne) intact across the flush.
 *
 * Contract for dead-XER[CA] elision (s_dead_xer_ca):
 *  - Mirrors s_dead_cr_mask: set by compile_block() only when every intervening
 *    op before an unconditional XER[CA] overwrite (PPC_CA_KILL) is guaranteed-
 *    native, non-faulting, non-exiting, and does not read XER[CA] (PPC_CA_PASS),
 *    within the same XLATE page and well inside code-cache headroom. */
JitLiveCaState s_live_ca = JIT_CA_MEM;
bool s_dead_xer_ca = false;




/* Per-block out-of-line cold tail queue for divw (rB == 0 or INT_MIN / -1).
 * Emitted in compile_block() AFTER emit_xl_cold_tails() so XLATE TBZ imm14
 * reach is never widened. Pure PC-relative intra-block branches keep every
 * block compatible with jit_content_reuse. */
DivwColdEntry s_divw_cold[DIVW_COLD_MAX];
int s_divw_cold_count = 0;
bool s_divw_cold_enabled = false;
void emit_divw_cold_body(JitCompilerState &jit, int hA, int hD) {
	/* Entered with W0 = rB + 1 in {0 (rB==-1), 1 (rB==0)} and hA untouched.
	 * NEGS sets V=1 iff rA == INT_MIN; CCMP compares W0 vs 0 when VC, else
	 * forces NZCV=#2 (Z=0 -> NE). Thus EQ holds iff (rB==-1 && rA!=INT_MIN). */
	emit32(jit, 0x6B0003E0u | ((uint32_t)hA << 16) | RTMP1);                              /* NEGS W1, W(hA) */
	emit32(jit, 0x131F7C00u | ((uint32_t)hA << 5) | RTMP2);                               /* ASR W2, W(hA), #31 */
	emit32(jit, 0x7A407802u | ((uint32_t)RTMP0 << 5));                                    /* CCMP W0, #0, #2, VC */
	emit32(jit, 0x1A800000u | (RTMP2 << 16) | (0x0u << 12) | (RTMP1 << 5) | (uint32_t)hD);/* CSEL W(hD), W1, W2, EQ */
}
void emit_divw_cold_tails(JitCompilerState &jit) {
	for (int i = 0; i < s_divw_cold_count; ++i) {
		const DivwColdEntry &e = s_divw_cold[i];
		uint32_t *cold = jit.emit.code_ptr;
		const int32_t br_off = (int32_t)((uint8_t *)cold - (uint8_t *)e.br_cold);
		*e.br_cold = 0x54000009u | (((uint32_t)(br_off >> 2) & 0x7FFFFu) << 5);      /* B.LS cold */
		emit_divw_cold_body(jit, e.hA, e.hD);
		const int32_t ret_off = (int32_t)((uint8_t *)e.after_sdiv - (uint8_t *)jit.emit.code_ptr);
		emit32(jit, 0x14000000u | ((uint32_t)(ret_off >> 2) & 0x03FFFFFFu));              /* B after_sdiv */
	}
	s_divw_cold_count = 0;
}

/* Classify whether a PPC instruction is a guaranteed-native, non-faulting,
 * non-exiting, non-CR-reading integer op for intra-block dead-CR lookahead.
 * Sets *killed_cr_mask to the bitmask of CR fields unconditionally overwritten. */

#if !defined(PPC_ENABLE_FPU_EXCEPTIONS) || !PPC_ENABLE_FPU_EXCEPTIONS
/* Classify whether a PPC instruction is a guaranteed-native, non-faulting,
 * non-exiting, non-FPRF-reading op for intra-block dead-FPRF lookahead.
 * Bit 0 of *killed_mask = FPSCR[FPCC] (bits 15..12);
 * Bit 1 of *killed_mask = FPSCR[FPRF.C] (bit 16).
 * Deliberate bound: fcmpu/fcmpo overwrite ONLY bits 15..12 (0x1) and preserve
 * bit 16, so they never kill a preceding arithmetic op's full 5-bit FPRF (0x3).
 * Memory ops, branches, traps, AltiVec ops, Rc=1 forms, and FPSCR readers/writers
 * (mffs/mcrfs/mtfs*) all return false so FPRF stays live across them. */
#endif

/* True if op writes XER[CA] natively (producer for intra-block dead-XER[CA] scan). */

/* Classify a subsequent instruction for intra-block dead-XER[CA] lookahead.
 * PPC_CA_KILL: guaranteed-native, non-faulting, unconditionally overwrites XER[CA]
 *              without reading it.
 * PPC_CA_PASS: guaranteed-native, non-faulting, neither reads nor writes XER[CA].
 * PPC_CA_BARRIER: anything that may read XER[CA] (adde/subfe/addze/subfze/addme/
 *                 subfme/mfxer/mcrxr), fault (any memory op), trap, branch, exit,
 *                 or fall back to the interpreter. */

/* Classify how compile_one(op) interacts with live host carry in NZCV.C.
 * Only proven non-NZCV-clobbering Rc=0 ALU ops return LIVE_CA_PRESERVE; only
 * carry-consuming ops return LIVE_CA_CONSUME; only guaranteed-native carry-
 * overwriting ops return LIVE_CA_OVERWRITE. Every other op flushes eagerly. */

/* Core 9-instruction (8 when so_reg >= 0) CR-field write from live NZCV.
 * Maps mutually exclusive (LT, GT, EQ) -> shift (2, 1, 0) via CSET + CSINC,
 * then (2 << shift) yields (8, 4, 2) | XER.SO. Preserves NZCV.
 * When so_reg >= 0 (e.g. RTMP3 just computed by emit_write_xer_ov_so_from_overflow),
 * skips the redundant LDRB [RSTATE, #XER_SO] and its store-forwarding stall.
 * Caller guarantees lt_cond and EQ are mutually exclusive (holds for signed LT,
 * unsigned CC, and MI on any 32-bit flag-setting op) and so_reg != RTMP0/1/2. */
static void emit_cr_field_from_nzcv_core(JitCompilerState &jit, uint32_t crd, uint32_t lt_cond, int so_reg = -1) {
	a64_movz(jit.emit, RTMP1, 2, 0);                                                 /* MOV W1, #2 */
	emit32(jit, 0x1A9F07E0 | ((lt_cond ^ 1u) << 12) | RTMP0);                   /* CSET W0, lt_cond */
	emit32(jit, 0x1A800400 | (RTMP0 << 16) | (0x0u << 12) | (RTMP0 << 5) | RTMP2); /* CSINC W2, W0, W0, EQ */
	emit32(jit, 0x1AC02000 | (RTMP2 << 16) | (RTMP1 << 5) | RTMP2);             /* LSLV W2, W1, W2 -> {8,4,2} */
	if (so_reg < 0) {
		emit_read_xer_so(jit, RTMP0);                                           /* LDRB W0, [RSTATE, #XER_SO] */
		so_reg = RTMP0;
	}
	emit32(jit, 0x2A000000 | ((uint32_t)so_reg << 16) | (RTMP2 << 5) | RTMP2);  /* ORR W2, W2, W(so_reg) */
	uint32_t lsb = (7u - crd) * 4u;
	a64_ldr_w_imm(jit.emit, RTMP0, RSTATE, PPCR_CR);
	emit32(jit, 0x33000000 | (((32u - lsb) & 31u) << 16) | (3u << 10) | (RTMP2 << 5) | RTMP0); /* BFI */
	a64_str_w_imm(jit.emit, RTMP0, RSTATE, PPCR_CR);
}

void emit_cr_field_from_nzcv_core_pub(JitCompilerState &jit, uint32_t crd, uint32_t lt_cond, int so_reg) {
	emit_cr_field_from_nzcv_core(jit, crd, lt_cond, so_reg);
}

/* Update CR0 from live N/Z flags (already set by ADDS/SUBS/ANDS/BICS/NEGS/CMP #0).
 * Uses MI (N==1) so V=1 on signed arithmetic overflow never corrupts CR0.LT/GT.
 * 9 instructions total (8 when so_reg >= 0; was 11 with trailing CMP Wn, #0). */
void emit_update_cr0_from_nz(JitCompilerState &jit, bool flags_clean_v, int so_reg) {
	const bool cr0w = __builtin_expect(cr0w_enabled(), false);
	if (!cr0w && (s_dead_cr_mask & 1u) != 0)
		return;
	const bool can_sink_cr0 = !cr0w && s_sl_sink_cr.armed &&
	    (s_sl_sink_cr.target_bi >> 2) == 0u &&
	    (s_sl_sink_cr.target_bi & 3u) != 3u &&
	    (flags_clean_v || (s_sl_sink_cr.target_bi & 3u) != 1u);
	if (can_sink_cr0) {
		s_sl_sink_cr.sunk = true;
		s_sl_sink_cr.sunk_crd = 0u;
		s_sl_sink_cr.sunk_lt_cond = 0x4u; /* MI: N==1, ignores V */
	} else {
		emit_cr_field_from_nzcv_core(jit, 0, 0x4u /* MI: N==1, ignores V */, so_reg);
	}

	/* NS_JIT_CR0W_LOG: log (compile_pc, CR) when 68k r24 in [lo,hi). RTMP0/1/2 are free here
	 * (next insn reloads them); X16/X17 are call-scratch; NZCV is clobbered when logging,
	 * so live-NZCV fusion is only published when !cr0w. */
	if (cr0w) {
		a64_ldr_w_imm(jit.emit, RTMP0, RSTATE, PPCR_GPR(24));          /* W0 = r24 */
		emit_load_imm32(jit, RTMP1, (int32_t)s_cr0w_lo);          /* W1 = lo */
		emit32(jit, 0x4B010000 | (RTMP0 << 5) | RTMP0);           /* SUB W0, W0, W1 */
		emit_load_imm32(jit, RTMP1, (int32_t)(s_cr0w_hi - s_cr0w_lo));
		emit32(jit, 0x6B01001F | (RTMP0 << 5));                   /* CMP W0, W1 */
		uint32_t *skip = jit.emit.code_ptr; emit32(jit, 0);            /* B.HS skip (out of window) */
		emit_load_imm64(jit, 16, (uint64_t)(uintptr_t)&g_cr0w_n); /* X16 = &n */
		emit32(jit, 0xB9400200 | (16 << 5));                      /* LDR W0, [X16] = n */
		emit_load_imm32(jit, RTMP1, 4096);
		emit32(jit, 0x6B01001F | (RTMP0 << 5));                   /* CMP W0(n), W1(4096) */
		uint32_t *skip2 = jit.emit.code_ptr; emit32(jit, 0);           /* B.HS skip2 (log full) */
		emit_load_imm64(jit, 17, (uint64_t)(uintptr_t)g_cr0w_log);/* X17 = &log */
		emit32(jit, 0x8B000E31);                                  /* ADD X17, X17, X0 LSL #3 */
		emit_load_imm32(jit, RTMP1, (int32_t)s_cr0w_compile_pc);  /* W1 = pc */
		emit32(jit, 0xB9000221);                                  /* STR W1, [X17] */
		a64_ldr_w_imm(jit.emit, RTMP1, RSTATE, PPCR_CR);               /* W1 = CR */
		emit32(jit, 0xB9000621);                                  /* STR W1, [X17, #4] */
		emit_load_imm64(jit, 17, (uint64_t)(uintptr_t)g_cr0w_r24);/* X17 = &r24arr (W0 still = n) */
		emit32(jit, 0x8B000A31);                                  /* ADD X17, X17, X0 LSL #2 (n*4) */
		a64_ldr_w_imm(jit.emit, RTMP1, RSTATE, PPCR_GPR(24));          /* W1 = r24 */
		emit32(jit, 0xB9000221);                                  /* STR W1, [X17] */
		emit32(jit, 0xB9400200 | (16 << 5));                      /* LDR W0, [X16] = n */
		emit32(jit, 0x11000400 | (RTMP0 << 5) | RTMP0);           /* ADD W0, W0, #1 */
		emit32(jit, 0xB9000200 | (16 << 5));                      /* STR W0, [X16] */
		int32_t o2 = (int32_t)((uint8_t *)jit.emit.code_ptr - (uint8_t *)skip2);
		*skip2 = 0x54000002 | (((o2 >> 2) & 0x7FFFF) << 5);  /* B.HS */
		int32_t o1 = (int32_t)((uint8_t *)jit.emit.code_ptr - (uint8_t *)skip);
		*skip = 0x54000002 | (((o1 >> 2) & 0x7FFFF) << 5);   /* B.HS */
	} else {
		s_live_nzcv_kind = flags_clean_v ? JIT_NZCV_SIGNED_CMP : JIT_NZCV_RESULT_NZ;
		s_live_nzcv_crd = 0;
		s_live_nzcv_code_ptr = jit.emit.code_ptr;
	}
}

static void emit_update_cr0(JitCompilerState &jit, int result_reg) {
	if (!__builtin_expect(cr0w_enabled(), false) && (s_dead_cr_mask & 1u) != 0)
		return;
	emit32(jit, 0x7100001F | (result_reg << 5)); /* CMP Wn, #0 (sets N,Z; V=0) */
	emit_update_cr0_from_nz(jit, true);
}


/* ---- L3 trace DB: JIT-INLINE (arena) store logger (NS_M18_TRACEDB_JIT) ----
 * Emitted by the integer-store codegen IMMEDIATELY AFTER the guest store, when armed.
 * Captures (pc, ea, value, r24, sz) into the host ring in arena_tracedb.h with NO BL --
 * modelled on NS_JIT_CR0W_LOG above. See arena_tracedb.h for the why/seam/scope.
 *
 * PRECONDITION at the call site (holds for every hooked case): X0 (RTMP0) = guest EA, and
 * `val_reg` holds the value source (byte stores: hS, still valid; word/half stores: RTMP1
 * = the REV/REV16 of the value). `rev` un-does that byte-swap to recover the logical value:
 *   rev==0 -> MOV (val already logical), rev==1 -> REV32, rev==2 -> REV16.
 * X0 is input/read-only and is preserved as the guest EA; scratch written is X1, X2, X3,
 * X16, X17. NONE is an RA-window reg (x21-x28), RSTATE(x20), or RMEMBASE(x19), so the JIT
 * register cache (#138) is untouched. Preserving X0 is part of the helper contract: multiword
 * emitters may advance it after logging the current lane. Host NZCV is clobbered but the JIT
 * never carries NZCV across PPC-instruction boundaries (the store case returns immediately
 * after). When DISARMED this emits nothing -> byte-identical output. */
static void emit_arena_prehistory_append(JitCompilerState &jit, uint32_t sz)
{
	/* Generated sidecar protocol. No helper, lock, or I/O executes in guest
	 * context. The host freeze publishes accepting=false, then waits for this
	 * in-flight count to settle before reading the release-published local head. */
	auto atomic_add_inflight = [&](bool increment) {
		emit_load_imm64(jit, 17,
		    (uint64_t)(uintptr_t)&s_arena_prehistory_inflight);
		uint32_t *retry = jit.emit.code_ptr;
		emit32(jit, 0xC85FFC00 | (17 << 5) | 16);                 /* LDAXR X16,[X17] */
		emit32(jit, (increment ? 0x91000610 : 0xD1000610));       /* ADD/SUB X16,X16,#1 */
		emit32(jit, 0xC800FC00 | (3 << 16) | (17 << 5) | 16);    /* STLXR W3,X16,[X17] */
		const int32_t delta = (int32_t)((uint8_t *)retry -
		    (uint8_t *)jit.emit.code_ptr);
		emit32(jit, 0x35000003 | (((delta >> 2) & 0x7ffff) << 5)); /* CBNZ W3,retry */
	};

	/* Enter the in-flight set before testing admission. Checking acceptance
	 * first leaves a gap in which freeze can observe zero and finish while this
	 * writer is about to increment. A writer missed before this increment sees
	 * accepting=false and exits without publishing a record. */
	atomic_add_inflight(true);
	emit_load_imm64(jit, 17,
	    (uint64_t)(uintptr_t)&s_arena_prehistory_accepting);
	emit32(jit, 0x88DFFC00 | (17 << 5) | 16);                   /* LDAR W16,[X17] */
	uint32_t *not_accepting = jit.emit.code_ptr; emit32(jit, 0);     /* CBZ W16,cleanup */

	/* Store-span membership, not start-address membership: a byte/half/word
	 * crossing into a selected range belongs to the sidecar. X0 is a zero-
	 * extended guest EA; rejecting end > 2^32 makes wrap explicit. */
	emit32(jit, 0x91000010 | (sz << 10));                       /* ADD X16,X0,#sz */
	emit_load_imm64(jit, 1, 0x100000000ull);
	emit32(jit, 0xEB01021F);                                    /* CMP X16,X1 */
	uint32_t *wrapped = jit.emit.code_ptr; emit32(jit, 0);           /* B.HI cleanup */
	uint32_t *next_region[NS_M18_TRACEDB_JIT_PREHISTORY_MAX_REGIONS];
	uint32_t *inside_region[NS_M18_TRACEDB_JIT_PREHISTORY_MAX_REGIONS];
	uint32_t *region_start[NS_M18_TRACEDB_JIT_PREHISTORY_MAX_REGIONS];
	for (int region = 0; region < s_arena_prehistory_region_count; region++) {
		region_start[region] = jit.emit.code_ptr;
		emit_load_imm64(jit, 1, s_arena_prehistory_region_hi[region]);
		emit32(jit, 0xEB01001F);                                  /* CMP X0,X1 */
		next_region[region] = jit.emit.code_ptr; emit32(jit, 0);        /* B.HS next/cleanup */
		emit_load_imm64(jit, 1, s_arena_prehistory_region_lo[region]);
		emit32(jit, 0xEB01021F);                                  /* CMP X16,X1 */
		inside_region[region] = jit.emit.code_ptr; emit32(jit, 0);      /* B.HI matched */
	}
	uint32_t *no_region = jit.emit.code_ptr; emit32(jit, 0);          /* B cleanup */
	uint32_t *matched = jit.emit.code_ptr;
	for (int region = 0; region < s_arena_prehistory_region_count; region++) {
		int32_t delta = (int32_t)((uint8_t *)matched -
		    (uint8_t *)inside_region[region]);
		*inside_region[region] = 0x54000008 |
		    (((delta >> 2) & 0x7ffff) << 5);                 /* B.HI matched */
		if (region + 1 < s_arena_prehistory_region_count) {
			delta = (int32_t)((uint8_t *)region_start[region + 1] -
			    (uint8_t *)next_region[region]);
			*next_region[region] = 0x54000002 |
			    (((delta >> 2) & 0x7ffff) << 5);              /* B.HS next */
		}
	}

	/* Local fill-stop ring. The primary ring's regions, PC filter, head and
	 * fullness never participate. Record fields publish before the local head. */
	emit_load_imm64(jit, 17, (uint64_t)(uintptr_t)&s_arena_prehistory_head);
	emit32(jit, 0xC8DFFC00 | (17 << 5) | 16);                   /* LDAR X16,[X17] */
	emit_load_imm64(jit, 1, s_arena_prehistory_cap);
	emit32(jit, 0xEB01021F);                                    /* CMP X16,X1 */
	uint32_t *full = jit.emit.code_ptr; emit32(jit, 0);              /* B.HS overflow */
	emit_load_imm64(jit, 1, (uint64_t)(uintptr_t)s_arena_prehistory_ring);
	emit32(jit, 0x8B101421);                                    /* ADD X1,X1,X16,LSL#5 */
	emit_load_imm32(jit, RTMP3, (int32_t)s_arena_compile_pc);
	a64_str_w_imm(jit.emit, RTMP3, 1, 0);
	a64_str_w_imm(jit.emit, RTMP0, 1, 4);
	a64_str_w_imm(jit.emit, RTMP2, 1, 8);
	a64_ldr_w_imm(jit.emit, RTMP3, RSTATE, PPCR_GPR(24));
	a64_str_w_imm(jit.emit, RTMP3, 1, 12);
	emit_load_imm32(jit, RTMP3, (int32_t)sz);
	a64_str_w_imm(jit.emit, RTMP3, 1, 16);
	emit32(jit, 0x91000610);                                    /* ADD X16,X16,#1 */
	emit32(jit, 0xC89FFC00 | (17 << 5) | 16);                   /* STLR X16,[X17] */
	uint32_t *published = jit.emit.code_ptr; emit32(jit, 0);         /* B cleanup */

	uint32_t *overflow = jit.emit.code_ptr;
	emit_load_imm64(jit, 17, (uint64_t)(uintptr_t)&s_arena_prehistory_overflow);
	emit_load_imm64(jit, 16, 1u);
	emit32(jit, 0xC89FFC00 | (17 << 5) | 16);                   /* STLR X16,[X17] */
	uint32_t *cleanup = jit.emit.code_ptr;
	atomic_add_inflight(false);
	uint32_t *end = jit.emit.code_ptr;

	auto patch_b = [](uint32_t *at, uint32_t *to) {
		const int32_t delta = (int32_t)((uint8_t *)to - (uint8_t *)at);
		*at = 0x14000000 | ((delta >> 2) & 0x03ffffff);
	};
	auto patch_cbz_w16 = [](uint32_t *at, uint32_t *to) {
		const int32_t delta = (int32_t)((uint8_t *)to - (uint8_t *)at);
		*at = 0x34000010 | (((delta >> 2) & 0x7ffff) << 5);
	};
	patch_cbz_w16(not_accepting, cleanup);
	int32_t delta = (int32_t)((uint8_t *)cleanup - (uint8_t *)wrapped);
	*wrapped = 0x54000008 | (((delta >> 2) & 0x7ffff) << 5); /* B.HI */
	delta = (int32_t)((uint8_t *)cleanup -
	    (uint8_t *)next_region[s_arena_prehistory_region_count - 1]);
	*next_region[s_arena_prehistory_region_count - 1] =
	    0x54000002 | (((delta >> 2) & 0x7ffff) << 5);       /* B.HS */
	patch_b(no_region, cleanup);
	delta = (int32_t)((uint8_t *)overflow - (uint8_t *)full);
	*full = 0x54000002 | (((delta >> 2) & 0x7ffff) << 5);  /* B.HS */
	patch_b(published, cleanup);
}

void emit_arena_stlog(JitCompilerState &jit, uint32_t sz, int val_reg, int rev)
{
	/* After the environment gates have been parsed, an exact writer-PC filter
	 * can reject unrelated stores before re-entering either large arm routine.
	 * Keep the first call and every prehistory configuration on the original
	 * path; otherwise a fast diagnostic would silently skip an unparsed sidecar. */
	if (__builtin_expect(s_arena_state == 1 && s_arena_pc_filter &&
	    s_arena_prehistory_state == -1 &&
	    !arena_stlog_pc_allowed(s_arena_compile_pc), true))
		return;
	const bool primary = arena_stlog_armed() &&
	    arena_stlog_pc_allowed(s_arena_compile_pc);
	const bool prehistory = arena_prehistory_armed();
	if (__builtin_expect(!primary && !prehistory, true))
		return;
	/* 1) Snapshot the logical value into W2 while val_reg is still valid. */
	if (rev == 1)      emit32(jit, 0x5AC00800 | (val_reg << 5) | RTMP2);       /* REV   W2, W(val_reg) */
	else if (rev == 2) emit32(jit, 0x5AC00400 | (val_reg << 5) | RTMP2);       /* REV16 W2, W(val_reg) */
	else               emit32(jit, 0x2A0003E0 | (val_reg << 16) | RTMP2);      /* MOV   W2, W(val_reg) */
	if (sz == 1)       emit32(jit, 0x12001C00 | (RTMP2 << 5) | RTMP2);         /* AND W2, W2, #0xff   */
	else if (sz == 2)  emit32(jit, 0x12003C00 | (RTMP2 << 5) | RTMP2);         /* AND W2, W2, #0xffff */

	if (primary) {
	/* 2) Region check on EA (W0). Up to four disjoint ranges are deliberately
	 * evaluated inline so a control and multiple targets can share one temporal
	 * ring without logging noisy address gaps. This code exists only when the
	 * default-off gate passed above; disarmed generated code remains byte-identical. */
	uint32_t *range_start[NS_M18_TRACEDB_JIT_MAX_REGIONS];
	uint32_t *below_range[NS_M18_TRACEDB_JIT_MAX_REGIONS];
	uint32_t *inside_range[NS_M18_TRACEDB_JIT_MAX_REGIONS];
	for (int region = 0; region < s_arena_region_count; region++) {
		range_start[region] = jit.emit.code_ptr;
		emit_load_imm32(jit, RTMP1, (int32_t)s_arena_region_lo[region]);
		emit32(jit, 0x6B01001F);                                                /* CMP W0, W1 */
		below_range[region] = jit.emit.code_ptr; emit32(jit, 0);                     /* B.LO next/end */
		emit_load_imm32(jit, RTMP1, (int32_t)s_arena_region_hi[region]);
		emit32(jit, 0x6B01001F);                                                /* CMP W0, W1 */
		inside_range[region] = jit.emit.code_ptr; emit32(jit, 0);                    /* B.LO matched */
	}
	uint32_t *above_last = jit.emit.code_ptr; emit32(jit, 0);                       /* B.HS end */
	uint32_t *matched = jit.emit.code_ptr;
	for (int region = 0; region < s_arena_region_count; region++) {
		int32_t o = (int32_t)((uint8_t *)matched - (uint8_t *)inside_range[region]);
		*inside_range[region] = 0x54000000 | (((o >> 2) & 0x7FFFF) << 5) | 0x3;
		if (region + 1 < s_arena_region_count) {
			o = (int32_t)((uint8_t *)range_start[region + 1] -
			    (uint8_t *)below_range[region]);
			*below_range[region] = 0x54000000 | (((o >> 2) & 0x7FFFF) << 5) | 0x3;
		}
	}

	/* 3) Capacity check: skip when the ring is full (fill-then-stop, preserve earliest). */
	emit_load_imm64(jit, 17, (uint64_t)(uintptr_t)&g_arena_head);              /* X17 = &head */
	a64_ldr_imm(jit.emit, 16, 17, 0);                                               /* LDR X16, [X17] = head */
	emit_load_imm32(jit, RTMP1, (int32_t)g_arena_cap);
	emit32(jit, 0x6B01021F);                                                   /* CMP W16, W1 (head vs cap) */
	uint32_t *skip_full = jit.emit.code_ptr; emit32(jit, 0);                        /* B.HS end */

	/* 4) entry = ring + head*32 ; write the 5 fields. */
	emit_load_imm64(jit, 1, (uint64_t)(uintptr_t)g_arena_ring);                /* X1 = ring base */
	emit32(jit, 0x8B101421);                                                   /* ADD X1, X1, X16, LSL #5 */
	/* Use this instrument's compile cursor, not NS_JIT_CR0W_LOG's adjacent
	 * cursor. They are assigned together today, but coupling them makes exact
	 * writer attribution silently depend on an unrelated diagnostic's future. */
	emit_load_imm32(jit, RTMP3, (int32_t)s_arena_compile_pc);                  /* W3 = exact store pc */
	a64_str_w_imm(jit.emit, RTMP3, 1, 0);                                           /* STR W3, [X1,#0]  pc   */
	a64_str_w_imm(jit.emit, RTMP0, 1, 4);                                           /* STR W0, [X1,#4]  addr */
	a64_str_w_imm(jit.emit, RTMP2, 1, 8);                                           /* STR W2, [X1,#8]  val  */
	a64_ldr_w_imm(jit.emit, RTMP3, RSTATE, PPCR_GPR(24));                           /* W3 = r24 */
	a64_str_w_imm(jit.emit, RTMP3, 1, 12);                                          /* STR W3, [X1,#12] r24  */
	emit_load_imm32(jit, RTMP3, (int32_t)sz);
	a64_str_w_imm(jit.emit, RTMP3, 1, 16);                                          /* STR W3, [X1,#16] sz   */

	/* 5) head++ */
	emit32(jit, 0x91000610);                                                   /* ADD X16, X16, #1 */
	a64_str_imm(jit.emit, 16, 17, 0);                                               /* STR X16, [X17]  */

	/* Patch the region rejections and full-ring branch to here (end). */
	int32_t o;
	o = (int32_t)((uint8_t *)jit.emit.code_ptr -
	    (uint8_t *)below_range[s_arena_region_count - 1]);
	*below_range[s_arena_region_count - 1] =
	    0x54000000 | (((o >> 2) & 0x7FFFF) << 5) | 0x3;                   /* B.LO */
	o = (int32_t)((uint8_t *)jit.emit.code_ptr - (uint8_t *)above_last);
	*above_last = 0x54000000 | (((o >> 2) & 0x7FFFF) << 5) | 0x2;         /* B.HS */
	o = (int32_t)((uint8_t *)jit.emit.code_ptr - (uint8_t *)skip_full);
	*skip_full = 0x54000000 | (((o >> 2) & 0x7FFFF) << 5) | 0x2;          /* B.HS */
	}
	if (prehistory)
		emit_arena_prehistory_append(jit, sz);
}


/* Read XER.CA byte into ARM64 register rd (0 or 1) */
void emit_read_xer_ca(JitCompilerState &jit, int rd) {
	emit32(jit, 0x39400000 | (PPCR_XER_CA << 10) | (RSTATE << 5) | rd); /* LDRB Wt, [Xn, #off] */
}

/* Write ARM64 carry flag (from last ADDS/SUBS/ADCS) into XER.CA byte.
 * Preserves NZCV (CSET and STRB do not modify flags). */
void emit_write_xer_ca_from_carry(JitCompilerState &jit) {
	/* CSET Wd, CS (carry set) — Wd = 1 if C=1, else 0 */
	emit32(jit, 0x1A9F37E0 | RTMP2); /* CSET W(RTMP2), CS = CSINC WZR, WZR, CC */
	emit32(jit, 0x39000000 | (PPCR_XER_CA << 10) | (RSTATE << 5) | RTMP2); /* STRB */
}

/* Materialize any deferred live host carry (NZCV.C) back to PPCR_XER_CA.
 * Preserves NZCV and advances s_live_nzcv_code_ptr if it was live right here,
 * so live-NZCV branch fusion (e.g. addic. + bne) stays intact across a flush. */
void emit_flush_live_ca(JitCompilerState &jit) {
	if (s_live_ca == JIT_CA_LIVE_DIRTY) {
		const bool preserve_nzcv = (s_live_nzcv_kind != JIT_NZCV_NONE &&
		                            jit.emit.code_ptr == s_live_nzcv_code_ptr);
		emit_write_xer_ca_from_carry(jit);
		if (preserve_nzcv)
			s_live_nzcv_code_ptr = jit.emit.code_ptr;
	}
	s_live_ca = JIT_CA_MEM;
}

/* Ensure host NZCV.C holds architectural XER[CA] before ADCS.
 * Zero instructions when XER[CA] is already live in NZCV.C.
 * Clobbers RTMP2 only when loading from PPCR_XER_CA; preserves RTMP0/RTMP1. */

/* Record carry produced in NZCV.C by the just-emitted ADDS/SUBS/ADCS:
 *  - s_dead_xer_ca: proven dead before next overwrite -> 0 insns, JIT_CA_MEM.
 *  - !cr0_will_clobber_nzcv: keep live in NZCV.C -> 0 insns, JIT_CA_LIVE_DIRTY.
 *  - cr0_will_clobber_nzcv (cr0w diagnostic armed): materialize now, JIT_CA_MEM. */

/* Flag-setting 32-bit add with signed 16-bit immediate (addic / addic.).
 * For simm in [0, 4095], ADDS #simm sets exact N, Z, V, C (carry-out of Wn+simm).
 * For simm in [-4095, -1], let k = -simm in [1, 4095]: unsigned Wn + (2^32 - k)
 * carries out iff Wn >= k, which equals ARM64 SUBS #k carry (!borrow), with
 * identical N, Z, V. Clobbers RTMP1 only when |simm| > 4095. */

/* Set XER.CA byte to a specific value (0 or 1) */
void emit_set_xer_ca(JitCompilerState &jit, int val) {
	if (val) {
		emit_load_imm32(jit, RTMP0, 1);
		emit32(jit, 0x39000000u | (PPCR_XER_CA << 10) | (RSTATE << 5) | RTMP0); /* STRB W0 */
	} else {
		emit32(jit, 0x3900001Fu | (PPCR_XER_CA << 10) | (RSTATE << 5));         /* STRB WZR */
	}
}

/* Write ARM64 overflow flag (from the last ADDS/SUBS) into XER.OV and
 * accumulate it into the sticky XER.SO byte.  Used by OE=1 arithmetic
 * (addco/subfco/addo...) — the 68k emulator inside the Mac ROM leans on
 * these to compute 68k condition codes, so they are extremely hot.
 * Must run while NZCV still holds the arithmetic flags (i.e. before any
 * CMP / flag-setting instruction such as emit_update_cr0).
 * Clobbers RTMP2 and RTMP3; leaves updated XER.SO (0 or 1) in RTMP3 so a
 * following emit_update_cr0_from_nz(..., RTMP3) skips reloading XER.SO;
 * preserves RTMP0, RTMP1, and NZCV. */
void emit_write_xer_ov_so_from_overflow(JitCompilerState &jit) {
	/* CSET Wd, VS — Wd = 1 if V=1 (signed overflow) */
	emit32(jit, 0x1A9F77E0 | RTMP2); /* CSET W(RTMP2), VS = CSINC WZR,WZR,VC */
	emit32(jit, 0x39000000 | (PPCR_XER_OV << 10) | (RSTATE << 5) | RTMP2); /* STRB → OV */
	/* SO is sticky: SO |= OV */
	emit32(jit, 0x39400000 | (PPCR_XER_SO << 10) | (RSTATE << 5) | RTMP3); /* LDRB ← SO */
	emit32(jit, 0x2A000000 | (RTMP2 << 16) | (RTMP3 << 5) | RTMP3);        /* ORR */
	emit32(jit, 0x39000000 | (PPCR_XER_SO << 10) | (RSTATE << 5) | RTMP3); /* STRB → SO */
}

/* Load effective address: if rA==0, use 0; otherwise load GPR[rA].
   Always puts result in RTMP0.  RA-aware: reads from RA cache if available. */
void emit_load_ea_base(JitCompilerState &jit, int ra_num) {
	if (ra_num == 0) {
		a64_movz(jit.emit, RTMP0, 0, 0);
	} else {
		int hA = ra_load(jit, ra_num);
		emit_mov_ea32(jit, RTMP0, hA);
	}
}

/* ---- AltiVec Vector Register helpers ---- */
/* VR[n] at offset 384 + n*16, each 128-bit (16 bytes) */

/* Load 128-bit vector register into ARM64 Q register (NEON).
 *
 * ======================== ALTIVEC BYTE-ORDER CONTRACT ========================
 * ⚠️ REAL NEWWORLD APP PATH — READ FIRST. The older 2026-06-07 OldWorld observation that no
 * booted app exercised AltiVec is obsolete for NewWorld 9.2.2: Photoshop 7.0.1's Adobe Color
 * Engine executes primary-opcode-4 vector code during first launch. It is therefore both a
 * correctness workload and a potential hot path. The historical detection work remains useful
 * context (PVR alone did not enable the OldWorld gestalt feature and no mtmsr was observed), but
 * must not be used to classify this code as dormant. The byte-order notes and differential vectors
 * below remain the local semantic contract; Photoshop's intermittent ACE failures are tracked as a
 * real-workload discriminator and are not yet attributed to one opcode.
 *
 * The VR is stored in the interpreter's *ev_mixed* byte order (ppc-operands.hpp):
 *     byte_element(i) = (i & ~3) + (3 - (i & 3))   // bytes reversed WITHIN each word
 *     half_element(i) = (i & ~1) + (1 - (i & 1))   // halfwords swapped within pairs
 *     word_element(i) = i                          // word order preserved
 * This raw `LDR Q` therefore puts PPC element `i` in NEON lane byte_element(i), NOT
 * lane `i`. Any op whose semantics depend on sub-word *position* sees the wrong
 * lanes. Status (verified by gen-altivec-vectors.py + tools/jit-diff-sweep.py):
 *   FIXED:  vspltb/vsplth (case 524/588 remap the DUP index via byte/half_element);
 *           vmrghw/vmrglw (140/396, ZIP.4S); vmrgh/l {b,h} and vpkuhum (emit_vmrg:
 *           REV32.16B normalize -> ZIP/UZP -> REV32.16B back); even/odd BYTE
 *           multiplies vmuloub/vmuleub + signed vmulosb/vmulesb (emit_vmul_byte,
 *           cases 8/520/264/776: REV32 -> UZP1/2 -> [SU]MULL.8H -> REV32.8H);
 *           the variable shift/rotate, saturating add/sub, and signed-average
 *           families (2026-06-06 sweep — 26 ops). Quarantine lane now empty.
 *   OK:     vspltw; native vsldoi (case 44) REV32.16B-normalizes both operands around
 *           EXT to avoid recreating the vperm byte-lane bug fixed 2026-07-07; and the
 *           element-symmetric arith/logical/compare ops;
 *           ALL packs — saturating vpk{sh,uh}{ss,us}/vpk{sw,uw}{ss,us} (emit_vpk_h2b/
 *           emit_vpk_w2h) + modulo vpkuwum (case 78, emit_vpk_w2h+XTN); ALL even/odd
 *           multiplies — byte vmul{o,e}{u,s}b (emit_vmul_byte) + halfword vmul{o,e}{u,s}h
 *           (72/328/584/840, emit_vmul_hword). The 1-5-5-5 PIXEL family — vpkpx (emit_vpkpx),
 *           vupkhpx/vupklpx (emit_vupkpx); sum-across vsum4ubs/vsum4sbs/vsum4shs/
 *           vsum2sws/vsumsws. All have full-result saturation/signedness/field-placement
 *           vectors. (The earlier "UQXTN" 0x2E212800 was
 *           actually SQXTUN; the unsigned halfword-mult 0x0E60A000 was not UMULL; and vcfsx/vcfux
 *           were at wrong XOs (846/910 vs 842/778) miscompiling vupkhpx — all fixed.)
 *   INTERPRETER-ROUTED / remaining native derivations (NOT pattern-extensions of the above;
 *           full worklist in docs/archive/2026-06/planning/ALTIVEC-SHIFT-ROTATE-BUGS.md):
 *           - scaled converts vcfsx/vcfux/vctsxs/vctuxs (UIMM scale factor) + estimates
 *             vexptefp/vlogefp (2^x/log2) have no correct native codegen yet -- all now
 *             ROUTE TO THE INTERPRETER (2026-07-07 audit: the old native paths silently
 *             computed the wrong thing; vctsxs/vctuxs ignored the UIMM scale, vexptefp/
 *             vlogefp emitted a round). Guarded interp==JIT by av_vct{s,u}xs_uimm/
 *             av_vexptefp/av_vlogefp. NB: vupk*s* and the 354/418/814+ cases were found to be
 *             at DEAD XOs -- the real ops (526/590/654/718; 394/458) are already interp-safe.
 *
 * FIX APPROACH — (B) per-op ev_mixed-aware codegen is the CHOSEN + SHIPPED one
 * (the splat remap, emit_vmrg, emit_vmul_byte all follow it). **(A) REJECTED — do
 * not re-attempt:** a global REV32.16B at load/store changes the in-JIT VR
 * convention for every op at once and re-breaks the already-correct ones (tried on a
 * throwaway branch 2026-06-04: all 9 quarantine vectors stayed xfail).
 * Repro vectors live in jit-test/gen-altivec-vectors.py. ========================
 */
/* ---- Lazy CR0 flags ----
 * Instead of materializing CR0 on every Rc=1 instruction (~15 ARM64 insns),
 * we defer the computation until CR0 is actually read (branch, mfcr) or
 * the block exits. The last Rc=1 result is kept as a CMP against zero in
 * the ARM64 NZCV flags register — we just remember that NZCV is valid.
 *
 * lazy_cr0_valid: true if ARM64 NZCV currently reflects the last Rc=1 result
 * lazy_cr0_reg: the ARM64 register that was CMP'd (needed for re-CMP after
 *               any instruction that clobbers NZCV)
 */
/* lazy_cr0_valid and lazy_cr0_reg are declared above (near ra_evict)
 * for forward-reference reasons. */

/* Materialize CR0 from current NZCV state (call only when lazy_cr0_valid) */
void emit_materialize_cr0(JitCompilerState &jit) {
	emit_flush_live_ca(jit);
	if (!lazy_cr0_valid) return;
	/* Re-CMP if needed — NZCV may have been clobbered by intervening insns.
	 * For safety, always re-CMP the saved register. */
	if (lazy_cr0_reg >= 0)
		emit32(jit, 0x7100001F | (lazy_cr0_reg << 5)); /* CMP Wn, #0 */

	/* Build CR0 nibble from ARM64 condition codes:
	 * CR0.LT = N, CR0.GT = !N && !Z, CR0.EQ = Z, CR0.SO = XER.SO
	 * Same optimized CSET+ADD+BFI approach as emit_update_cr0. */
	emit32(jit, 0x1A9F07E0 | (0xA << 12) | RTMP0); /* CSET RTMP0, LT */
	emit32(jit, 0x1A9F07E0 | (0xD << 12) | RTMP1); /* CSET RTMP1, GT */
	emit32(jit, 0x0B000000 | (RTMP0 << 16) | (1 << 10) | (RTMP1 << 5) | RTMP2); /* ADD RTMP2, RTMP1, RTMP0 LSL #1 */
	emit32(jit, 0x1A9F07E0 | (0x1 << 12) | RTMP0); /* CSET RTMP0, EQ */
	emit32(jit, 0x0B000000 | (RTMP2 << 16) | (1 << 10) | (RTMP0 << 5) | RTMP2); /* ADD RTMP2, RTMP0, RTMP2 LSL #1 */
	emit_read_xer_so(jit, RTMP0);
	emit32(jit, 0x0B000000 | (RTMP2 << 16) | (1 << 10) | (RTMP0 << 5) | RTMP2); /* ADD RTMP2, RTMP0, RTMP2 LSL #1 */
	a64_ldr_w_imm(jit.emit, RTMP0, RSTATE, PPCR_CR);
	emit32(jit, 0x33000000 | (4 << 16) | (3 << 10) | (RTMP2 << 5) | RTMP0); /* BFI RTMP0, RTMP2, #28, #4 */
	a64_str_w_imm(jit.emit, RTMP0, RSTATE, PPCR_CR);
	lazy_cr0_valid = false;
	lazy_cr0_reg = -1;
	s_live_nzcv_kind = JIT_NZCV_NONE;
	s_live_nzcv_crd = 0;
	s_live_nzcv_code_ptr = NULL;
	s_live_mftb_code_ptr = NULL;
	s_live_mftb_reuses = 0;
	s_dead_cr_mask = 0;
}

/* Mark CR0 as pending — the result in 'reg' will be used to compute CR0 later.
 * DISABLED: crashes during early boot — a branch reads CR0 after an
 * intervening instruction clobbered NZCV, and the re-CMP from lazy_cr0_reg
 * produces the wrong flags (the RA may have evicted/reused the register).
 * Needs a deeper approach: either save the CMP result to a dedicated register
 * that survives RA pressure, or track NZCV-clobbering instructions and flush
 * eagerly.  See OPTIMIZATION-PLAN.md P0g for the full analysis. */
void lazy_update_cr0(JitCompilerState &jit, int result_reg) {
	emit_update_cr0(jit, result_reg);
}

/* Ensure CR0 and any live host carry are materialized -- call before branches, mfcr, observers, block exits */
void lazy_flush_cr0(JitCompilerState &jit) {
	emit_flush_live_ca(jit);
	if (lazy_cr0_valid)
		emit_materialize_cr0(jit);
}

/* Write CR field crd from the NZCV the caller's compare just set (#2206).
 *
 * Nibble = 8*LT + 4*GT + 2*EQ + SO, built with the CSET + shifted-ADD + BFI
 * sequence emit_update_cr0 uses: 11 instructions for crd 0..7, replacing the
 * MOVZ + 3x(MOVZ,CSEL) + LSLV + mask-load + AND + ORR chain (about 17).
 *
 * Why the sum equals the old CSEL chain: the chain let a later true condition
 * override an earlier one (0 -> 8 if LT -> 4 if GT -> 2 if EQ).  For every
 * caller at most one of lt_cond/GT/EQ holds -- an integer SUBS gives exactly
 * one -- so override and sum agree.  A caller whose conditions can overlap, or
 * that needs a bit-3 value other than XER[SO] (fcmpu/fcmpo put FU there), must
 * not use this helper.
 *
 * Contract: NZCV is live on entry, so the caller must lazy_flush_cr0() BEFORE
 * its compare -- materializing CR0 re-CMPs and clobbers NZCV and RTMP0-2.  The
 * old sites flushed after building the nibble in RTMP0/RTMP2, which was safe
 * only because lazy CR0 is never armed today.  The abort makes a future
 * re-enable fail at translation time instead of writing a wrong CR field.
 * Clobbers RTMP0-2; NZCV is preserved (CSET/ADD/LDRB/BFI do not set flags). */
void emit_cr_field_from_nzcv(JitCompilerState &jit, uint32_t crd, uint32_t lt_cond, uint32_t gt_cond)
{
	(void)gt_cond;
	if (lazy_cr0_valid) {
		fprintf(stderr, "PPC-JIT-A64: CR field write with lazy CR0 pending (flush before the compare)\n");
		abort();
	}
	const bool can_sink = s_sl_sink_cr.armed &&
	    (s_sl_sink_cr.target_bi >> 2) == crd &&
	    (s_sl_sink_cr.target_bi & 3u) != 3u &&
	    (lt_cond == 0xBu || lt_cond == 0x3u);
	if (can_sink) {
		s_sl_sink_cr.sunk = true;
		s_sl_sink_cr.sunk_crd = (uint8_t)crd;
		s_sl_sink_cr.sunk_lt_cond = (uint8_t)lt_cond;
	} else {
		emit_cr_field_from_nzcv_core(jit, crd, lt_cond);
	}
	if (lt_cond == 0xBu) {
		s_live_nzcv_kind = JIT_NZCV_SIGNED_CMP;
		s_live_nzcv_crd = crd;
		s_live_nzcv_code_ptr = jit.emit.code_ptr;
	} else if (lt_cond == 0x3u) {
		s_live_nzcv_kind = JIT_NZCV_UNSIGNED_CMP;
		s_live_nzcv_crd = crd;
		s_live_nzcv_code_ptr = jit.emit.code_ptr;
	}
}

/* Get ARM64 reg for writing PPC GPR n (marks dirty, allocates if needed) */

/* Find the ARM64 code offset for a PPC PC within the current block */
/* Find the ARM64 code pointer for a FORWARD intra-block branch target.
 *
 * MUST only be called with forward targets (target_pc > current instruction pc).
 * Backward targets must NOT be passed: insn_code_offset[] covers only the block
 * body (after the spcflags poll at chain_entry_start). Branching to an address in
 * this table for a backward target would skip the poll, creating a closed ARM64
 * loop that starves interrupt delivery. The name encodes this contract. */
uint32_t *find_forward_code_for_pc(JitCompilerState &jit, uint32_t target_pc) {
#if defined(PPC_JIT_STANDALONE_HARNESS)
    if (passive_fixture_forward_code && target_pc==passive_fixture_forward_pc) {
        if (passive_fixture_forward_limit)
            return (uint32_t*)((uintptr_t)jit.emit.code_ptr-(1u<<20)+32u);
        return passive_fixture_forward_code;
    }
#endif
	/* #1951 NS_ICOUNT_EXACT: a native branch that skipped instructions inside a block would
	 * make the count at a later exit depend on which way it went.  TODAY THIS NEVER HAPPENS:
	 * the table below holds only words already compiled (insn_count grows as the loop
	 * advances) and every caller passes target_pc > pc, so a forward target is never found
	 * and the branch always takes its ordinary exit.  Measured: forcing this guard off left
	 * the #1951 harness gate green (2026-09-24).  The guard is kept so that if this lookup is
	 * ever taught to patch forward targets, armed blocks stay straight-line -- the invariant
	 * every exit charge depends on. */
	if (ns_icount_armed())
		return NULL;
	for (int i = 0; i < insn_count; i++) {
		if (insn_ppc_pc[i] == target_pc)
			return insn_code_offset[i];
	}
	return NULL;
}


/* ---- Opcode miss tracking ---- */
uint32_t jit_miss_count[64] = {0};  /* primary opcode histogram */
uint32_t jit_xo_miss[1024] = {0};   /* XO opcode histogram for opc=31 */
uint32_t jit_total_miss = 0;
uint32_t jit_total_hit = 0;
uint32_t jit_blocks_attempted = 0;
uint32_t jit_blocks_complete = 0;
static uint32_t jit_last_fail_op = 0;
uint32_t jit_cum_fail_opc[64] = {0};
uint32_t jit_cum_fail_xo31[1024] = {0};
uint32_t jit_cum_fail_total = 0;

void jit_report_misses(void) {
	if (jit_total_miss == 0 && jit_total_hit == 0) return;
	double elapsed = pjit_elapsed_s();
	int mins = (int)(elapsed / 60);
	double secs = elapsed - mins * 60;
	fprintf(stderr, "PPC-JIT-A64: session %.0fs (%dm%04.1fs)\n", elapsed, mins, secs);
	fprintf(stderr, "PPC-JIT-A64: blocks=%u complete=%u (%.1f%%)\n",
		jit_blocks_attempted, jit_blocks_complete,
		jit_blocks_attempted ? jit_blocks_complete * 100.0 / jit_blocks_attempted : 0.0);
	fprintf(stderr, "PPC-JIT-A64: hit=%u miss=%u (%.1f%% coverage)\n",
		jit_total_hit, jit_total_miss,
		jit_total_hit * 100.0 / (jit_total_hit + jit_total_miss));
	fprintf(stderr, "PPC-JIT-A64: top missed primary opcodes:\n");
	/* Sort and print top 10 */
	for (int pass = 0; pass < 10; pass++) {
		uint32_t max_v = 0; int max_i = -1;
		for (int i = 0; i < 64; i++) {
			if (jit_miss_count[i] > max_v) { max_v = jit_miss_count[i]; max_i = i; }
		}
		if (max_i < 0 || max_v == 0) break;
		fprintf(stderr, "  opc=%d: %u misses\n", max_i, max_v);
		jit_miss_count[max_i] = 0; /* clear for next pass */
	}
	fprintf(stderr, "PPC-JIT-A64: top missed XO opcodes (opc=31):\n");
	for (int pass = 0; pass < 10; pass++) {
		uint32_t max_v = 0; int max_i = -1;
		for (int i = 0; i < 1024; i++) {
			if (jit_xo_miss[i] > max_v) { max_v = jit_xo_miss[i]; max_i = i; }
		}
		if (max_i < 0 || max_v == 0) break;
		fprintf(stderr, "  XO=%d: %u misses\n", max_i, max_v);
		jit_xo_miss[max_i] = 0;
	}
}

/* ---- #1248/#1249: pinned vector-custody sites on the JIT path -------------
 *
 * #2210 STATUS: the custody guard described below, and the research
 * NS_M18_VECTOR_LANE it served, were retired. The three pins, this bailout and
 * the audit are deliberately unchanged and stay unconditional under #2211:
 * a pinned word still always leaves native code for the interpreter handler,
 * which now simply executes it (what the default-off lane did when off).
 * Unpinning is a default change owned by #2211, not by this cleanup. The
 * "[VECTOR-PIN]" log text is kept byte-identical for existing receipts.
 * The historical rationale follows.
 *
 * WHY (technical): the vector-unavailable custody guard
 * (powerpc_cpu::ns_m18_vector_unavailable_guard) is called from INSIDE the
 * interpreter handlers execute_vector_load()/execute_vector_store(). A pinned
 * instruction therefore reaches the guard only when this compiler refuses to
 * emit native code for it: `return false` from compile_one() sends the word
 * through emit_inline_interp_call() -> ppc_jit_interp_one() ->
 * decode(op)->execute(), i.e. the guarded handler, and ends the block so no
 * decoded tail can run past a guard-changed PC.
 *
 * WHY (plain): the JIT is the default. If the JIT emits the four host stores
 * for a pinned site itself, custody is bypassed with NO fault and NO log line
 * at all -- the failure that cost #1249 its investigation. There is no
 * "protected by the interpreter" fallback to rely on here, because on a normal
 * boot the interpreter never sees the instruction.
 *
 * INVARIANT: every site pinned by ns_m18_vector::exact_instruction() must reach
 * the guard, which on this path means every pinned site must bail out of its
 * emitter. Two receipts keep that measurable rather than assumed:
 *   - pjit_vector_pin_bailout()   fires when a pin is refused (the correct
 *     path), so "did this JIT ever meet site 0x50318230?" is answerable from a
 *     plain boot log instead of being inferred.
 *   - pjit_vector_pin_audit()     fires when a pin is compiled NATIVELY (the
 *     bypass), from the single point where the block compiler accepts an
 *     instruction -- so it covers emitter paths beyond the two vector cases
 *     below, including any added later.
 * Both are compile-time only (block compilation, not the executed hot path)
 * and latched to one line per (pc, opcode), so they are bounded and free where
 * it matters. A compile-time sighting is NOT an execution count: it says the
 * JIT met the site in a block it compiled, nothing more. */
struct PjitVectorPinLatch {
	uint32_t pc[8];
	uint32_t op[8];
	unsigned n;
};
/* The two receipts hold SEPARATE latches on purpose: a bailout line for a site
 * must never be able to silence a later bypass line for that same site. */
static PjitVectorPinLatch pjit_vpin_bailout_latch;
static PjitVectorPinLatch pjit_vpin_bypass_latch;

/* Populated from whatever exact_instruction() actually pins -- deliberately not
 * a second copy of the site list. Benign race at worst duplicates one line. */
static bool pjit_vector_pin_first_sighting(PjitVectorPinLatch &latch,
                                           uint32_t pc, uint32_t op)
{
	for (unsigned i = 0; i < latch.n; i++)
		if (latch.pc[i] == pc && latch.op[i] == op)
			return false;
	if (latch.n < 8) {
		latch.pc[latch.n] = pc;
		latch.op[latch.n] = op;
		latch.n++;
	}
	return true;
}

/* Returns true when (pc, op) is pinned, i.e. the emitter must refuse it. */
bool pjit_vector_pin_bailout(uint32_t pc, uint32_t op)
{
	if (!ns_m18_vector::exact_instruction(pc, op))
		return false;
	if (pjit_vector_pin_first_sighting(pjit_vpin_bailout_latch, pc, op)) {
		fprintf(stderr, "[VECTOR-PIN] jit-bailout pc=%08x op=%08x "
		                "(routed to the guarded interpreter handler)\n",
		        pc, op);
		fflush(stderr);
	}
	return true;
}

/* Called only when the block compiler has accepted an instruction as natively
 * compiled. Reaching this with a pinned site means custody was bypassed. It
 * does not abort: this is a diagnosability device, and stopping the world would
 * change behaviour the issue explicitly keeps out of scope. */
void pjit_vector_pin_audit(uint32_t pc, uint32_t op)
{
	if (__builtin_expect(!ns_m18_vector::exact_instruction(pc, op), true))
		return;
	if (pjit_vector_pin_first_sighting(pjit_vpin_bypass_latch, pc, op)) {
		fprintf(stderr, "[VECTOR-PIN] *** BYPASS: pinned vector-custody site "
		                "COMPILED NATIVELY pc=%08x op=%08x -- the guard in "
		                "execute_vector_load/store cannot see it ***\n",
		        pc, op);
		fflush(stderr);
	}
}

/* ---- #1286 / #2053: MSR[VEC] / MSR[FP] gate, native form -------------------
 *
 * WHAT (technical). While NS_VEC_GATE / NS_FP_GATE is armed, the first gated
 * word of each unit in a block is preceded by
 *     LDR  W16,[RSTATE,#PPCR_MSR]
 *     TBNZ W16,#bit,native            ; unit enabled: fall into native code
 *     <inline interpreter bridge for this word>   ; ends the block
 *   native:
 * and later gated words of the same unit in the same block carry no test.
 * The bridge reaches execute_vec_gated() through the decode table, which
 * delivers F20 / 0x800 to the NK exactly as the interpreter lanes do (or runs
 * the word permissively on a refusal), so there is still ONE delivery path.
 *
 * WHY ONE TEST PER BLOCK IS SOUND. MSR can change inside a compiled block only
 * through an instruction that ends it: mtmsr/mtsr/mtsrin, sc and rfi are never
 * compiled natively (compile_one's S1 invariant, case 146 and case 17 below;
 * rfi falls to the bridge, which ends the block), and every exception path
 * leaves the block. Blocks are straight-line: find_forward_code_for_pc() never
 * resolves a forward target (see its #1951 note), so no branch can enter the
 * block past the test, and the only backward edge re-enters at the block body
 * start, which re-runs the test. This is the Dolphin shape (one MSR[FP] check
 * per block at its first FP instruction); QEMU gets the same effect by keying
 * translation blocks on MSR[FP|VEC]. A PC-keyed cache plus an in-block test
 * needs no invalidation when MSR changes: a block compiled while FP was on is
 * reused while FP is off, and its test sends the word to the bridge.
 *
 * WHY (plain). The prototype refused every gated word to the interpreter, so
 * with a gate armed every FP or AltiVec instruction ended its block and ran
 * interpreted even when the unit was on, which is nearly always. Now the armed
 * cost is two host instructions per block per unit while the unit is on.
 *
 * LIMITS. If a future change lets a block continue past an MSR write, or lets
 * a forward branch land inside a block, this per-block elision becomes wrong:
 * reset pjit_unavail_gate_checked at that point. The state (lazy CR0, dirty
 * GPR/FPR caches) is written back before the test, on both paths, because the
 * bridge reads the register file; this costs one write-back per block per unit
 * and does not drop the register cache, since the native path stays live. */
bool pjit_unavail_gate_checked[2];   /* [0] AltiVec, [1] FP; per block */
#if defined(SHEEPSHAVER) && !defined(PPC_JIT_STANDALONE_HARNESS)
#else
uint64_t ns_vec_gate_jit_sites[2];
#endif

void pjit_unavail_gate_block_reset(void)
{
	pjit_unavail_gate_checked[0] = pjit_unavail_gate_checked[1] = false;
}

void pjit_unavail_gate_emit_check(JitCompilerState &jit, uint32_t op, uint32_t cur_pc)
{
	/* The FP and AltiVec opcode sets are disjoint; is_gated(op) already said
	 * this word's own gate is armed, so the two gates stay independent. */
	const unsigned unit = ns_vec_gate::is_gated_fp(op) ? 1u : 0u;
	if (pjit_unavail_gate_checked[unit])
		return;
	pjit_unavail_gate_checked[unit] = true;
	ns_vec_gate_jit_sites[unit]++;
	const uint32_t bit = unit ? 13u : 25u;   /* kMsrFp 0x2000, kMsrVec 0x02000000 */
	lazy_flush_cr0(jit);
	ra_flush_all(jit);
	a64_ldr_w_imm(jit.emit, 16, RSTATE, PPCR_MSR);
	uint32_t *tbnz = jit.emit.code_ptr;
	const uint8_t r24_gate_saved = gs_r24_save();
	emit32(jit, 0);                               /* TBNZ W16,#bit,native (patched) */
	emit_inline_interp_call(jit, op, cur_pc, JIT_EXIT_WHY_UNAVAIL_GATE);     /* disabled: deliver via the bridge */
	const int32_t off = (int32_t)((uint8_t *)jit.emit.code_ptr - (uint8_t *)tbnz);
	*tbnz = 0x37000000u | (bit << 19) | (((uint32_t)(off >> 2) & 0x3fffu) << 5) | 16u;
	gs_r24_restore(jit, r24_gate_saved);
}

/* ---- #2927 WP5 C2: native supervisor-register moves ----------------------------------------
 *
 * WHY (technical).  mfspr/mtspr SRR0/SRR1 (SPR 26/27) and SPRG0-3 (SPR 272-275), mfmsr,
 * mfsr and mfsrin used to return false from compile_one(), so each one went through
 * emit_inline_interp_call(): flush, BLR to ppc_jit_interp_one, bare epilogue, END OF BLOCK,
 * and a full C dispatcher round trip before the next word.  On a 9.2.2 boot to READY the
 * B1 census on #2927 counted 6.22M SRR reads, 6.22M SRR writes, 25.51M SPRG reads, 3.26M
 * SPRG writes, 0.30M mfmsr and 0.24M mfsr.
 * The interpreter handlers they reached are, with every observer below off, plain moves
 * between a GPR and one powerpc_registers field (ppc-execute.cpp, origin/main fe9c2e584):
 *   execute_mfspr  SRR0/1 -> regs().srr0/1, SPRG0-3 -> regs().sprg[n], nothing else
 *                  (the #1151 vector excursion observer was retired in #3380).
 *   execute_mtspr  SPRG0-3 -> regs().sprg[n] = s, nothing else.
 *   execute_mtspr  SRR0/1 -> regs().srr0/1 = s, plus ns_m18_2337_history_note (2337
 *                  history; the closing-rfi publication token was retired in #2210 and the
 *                  vector excursion observer in #3380).
 *   execute_mfmsr  rD = regs().msr.        execute_mfsr   rD = regs().sr[SR].
 *   execute_mfsrin rD = regs().sr[rB >> 28].
 * FORWARD HAZARD (what this does NOT establish): nothing keys these native SRR/SPRG/MSR/SR
 * sites on MSR[PR] today, at compile time or run time; problem-state code gets the same
 * lenient move the bridge gave it.  When the CPU-contract plan's stage that raises program
 * exceptions for privileged instructions lands
 * (docs/planning/2026-11-13-CPU-CONTRACT-UNIFICATION.md, WP4), every site gated by
 * jit_sysreg_native_allowed() must be re-gated (a compile-time MSR[PR]=0 key, or bridging)
 * or it will silently bypass the new trap.
 * None of them tests MSR[PR] (no privileged-instruction exception on this CPU model), none
 * touches spcflags, MSR[EE], memory, the XLATE/MMU state or the JIT cache.  The bridge
 * wrapper (powerpc_cpu::jit_interp_one) adds only default-off profiling and the jit ring.
 * All other writers of these fields (exception entry, rfi, mtmsr, mtsr, the observers) are C
 * code that runs at a bridge or dispatcher boundary, and the JIT never caches the fields in a
 * host register, so a native LDR/STR on RSTATE observes and publishes the same value the
 * handler would.
 *
 * WHY (plain).  Each of these instructions was costing a whole trip out of generated code
 * and back for what is one load or one store.  Doing the load/store in place lets the block
 * keep running.
 *
 * Deliberate limits (do NOT widen without re-reading the handler):
 *   - SPRG moves change the default-on retry-tail reuse's block shapes; its certificate
 *     table is chosen from the same switch (JIT_RETRY_TAIL_NATIVE_SPRG / _BRIDGED_SPRG).
 *   - Only SPR 26/27/272-275 plus mfmsr/mfsr/mfsrin.  DEC (VirtClock read, may latch an
 *     expiry), mftb (VirtClock), SDR1/BAT writes (PML notify, XLATE flush, remaps), DSISR/DAR,
 *     PVR, HID and every unknown SPR stay on the bridge, as do mtmsr (nap, EE edge), mtsr/
 *     mtsrin (XLATE flush), rfi, sc and tw.
 *   - An armed observer keeps the bridge: see jit_sysreg_srr_observed() and
 *     jit_sysreg_priv_observed().  Their gates are environment variables read once per
 *     process, so an observer cannot become armed after a block was compiled natively.
 *
 * What this does NOT establish.  It removes a block boundary after each moved word, so a
 * diagnostic that keys on an exact dispatcher block-start PC equal to "the word after one of
 * these moves" no longer sees that PC as a block start.  The dispatcher's exact-PC hooks on
 * origin/main (NS_M18_IDLE_R31_RESTORE PCs, the NK copy-entry audit, the arena 68k dispatch
 * hooks) are all default-off diagnostics; such a diagnostic must arm NS_JIT_CHAIN_BREAK_PC
 * or NS_JIT_NATIVE_SYSREG=0.  It also adds no new interrupt delivery point: an interrupt
 * pending during a moved word is taken at the next block boundary, exactly as for any other
 * natively compiled word.
 *
 * Kill switch: NS_JIT_NATIVE_SYSREG=0 restores the bridge for every class here (read once,
 * like NS_JIT_ARENA_POSTPUBLISH); all classes consult jit_sysreg_native_allowed().
 * NS_JIT_SKIP_SPR / NS_JIT_SKIP_XO still force a single SPR or XO to the bridge, because
 * compile_one() applies them before these emitters run. */
#if !defined(PPC_JIT_STANDALONE_HARNESS)
#endif

static bool jit_native_sysreg_enabled(void)
{
	static int enabled = -1;
	if (enabled < 0) {
		const char *e = getenv("NS_JIT_NATIVE_SYSREG");
		/* Literal "0" only, like NS_XLATE_CROSS_PAGE_CHAIN: "00" or "off" keep it on. */
		enabled = (e && strcmp(e, "0") == 0) ? 0 : 1;
		fprintf(stderr, "[JIT-NATIVE-SYSREG] %s (SRR0/1, SPRG0-3, mfmsr, mfsr, mfsrin; "
		        "NS_JIT_NATIVE_SYSREG=0 restores the interpreter bridge)\n",
		        enabled ? "on" : "off");
	}
	return enabled == 1;
}

/* Privilege/contract observers that must see EVERY system-register move (SRR, SPRG, MSR,
 * SR) in the interpreter handlers: #2943's NS_CONTRACT_TRIPWIRE.  Defined below, next to the
 * env helper it uses; declared here because the single gate below consults it. */
static bool jit_sysreg_priv_observed(void);   /* defined below, after jit_sysreg_env_is_one */

/* The single gate every native site here consults (mfspr/mtspr SRR and SPRG, mfmsr, mfsr,
 * mfsrin): kill switch and the all-class observer.  Per-class observers that hook only
 * some handlers (2337 history on mtspr SRR0/SRR1) are checked separately at their sites. */
bool jit_sysreg_native_allowed(void)
{
	return jit_native_sysreg_enabled() && !jit_sysreg_priv_observed();
}

#if !defined(PPC_JIT_STANDALONE_HARNESS)
/* The exact gate strings the observers themselves use (strict "1"). */
static bool jit_sysreg_env_is_one(const char *name)
{
	const char *e = getenv(name);
	return e && e[0] == '1' && e[1] == '\0';
}
#endif

/* mtspr SRR0/SRR1: 2337 history resolves NS_M18_2337_SHUTDOWN_HISTORY once at CPU init,
 * so "not observed now" stays true for the life of the process and no JIT flush is
 * required.  (The closing-rfi publication observer was retired in #2210 and the vector
 * excursion observer in #3380.) */
bool jit_sysreg_srr_observed(void)
{
#if defined(PPC_JIT_STANDALONE_HARNESS)
	return false;
#else
	static int history_env = -1;
	if (history_env < 0)
		history_env = jit_sysreg_env_is_one("NS_M18_2337_SHUTDOWN_HISTORY") ? 1 : 0;
	return history_env == 1 || ns_m18_2337_history_on != 0;
#endif
}

/* Every native site (SRR and SPRG0-3 reads and writes, mfmsr, mfsr, mfsrin), through
 * jit_sysreg_native_allowed(): NS_CONTRACT_TRIPWIRE's priv.pr1.* / spr.* rows count these
 * instructions in the interpreter handlers (execute_mfspr/mtspr/mfmsr/mfsr/mfsrin), so
 * compiled natively they would silently undercount.  Because the SPRG predicate (and with
 * it the retry-tail table choice) also goes through this, an armed tripwire runs the
 * original fully bridged NanoKernel block shapes and the original four-entry table.  Latched at the first compile and never armed later; the strict "1" env read
 * covers a compile that runs before ns_contract_tripwire_init(). */
static bool jit_sysreg_priv_observed(void)
{
#if defined(PPC_JIT_STANDALONE_HARNESS)
	return false;
#else
	static int latched = -1;
	if (latched < 0)
		latched = (jit_sysreg_env_is_one("NS_CONTRACT_TRIPWIRE") ||
		           ns_contract_tripwire_wants_sysreg_bridge() ||
		           /* #3117 privileged-exception trial: the PR check lives in the
		            * interpreter handlers, so a native mfmsr/mfsr/SRR/SPRG move at PR=1
		            * would skip it. Resolved in main() before any compile. */
		           ns_wp4_program_exc_state().privileged) ? 1 : 0;
	return latched == 1;
#endif
}

/* SPRG0-3 moves, read AND write, go native together or not at all so the retry-tail
 * certificate table (chosen from this same predicate) always matches the compiled shapes. */
bool jit_sysreg_sprg_native(void)
{
	return jit_sysreg_native_allowed();
}

#if !defined(PPC_JIT_STANDALONE_HARNESS)
/* Shared opt-in observer/policy gate for multi-word XLATE fast paths (#3529 lmw/stmw
 * and #3539 try_emit_seq_span_coalesce). Any armed observer or non-default lane must
 * fall back to the per-word path so zero opt-in diagnostics are bypassed, while
 * default execution pays zero hot-path overhead. */
bool s_xl_multi_test_allow_dsi_route = false;

bool jit_xlate_multi_lanes_refused(bool is_store)
{
	return wp3_arena_census_armed() || ns_fl_jit_armed != 0 ||
	       ns_shadow_access_census_enabled() || ns_shadow_jit_probe_enabled() ||
	       ns_m18_vm_shadow_active_flag != 0 || jit_fatal_map_armed ||
	       s_xlfh_test_drop >= 0 || wp4_native_requested() ||
	       (!s_xl_multi_test_allow_dsi_route &&
	        newsheep::nkdr::internal::guest_dsi_live_route_enabled()) ||
	       ns_core99_native_engine_active() ||
	       arena_stlog_armed() || arena_prehistory_armed() ||
	       (s_jit_compile_policy && s_jit_compile_policy->canonical) ||
	       (is_store && s_arena_state == 1);
}
#endif

#if !defined(PPC_JIT_STANDALONE_HARNESS)
#endif


#endif /* __aarch64__ */
