/* #2967 NS_JIT_FLUSH_GAP_CENSUS runtime (included once, by ppc-cpu.cpp, after the deferred
 * flush latch helper).  Counting core and contract: ns_jit_flush_gap.h.  Emitted counters:
 * ppc-jit.cpp (jit_fgap_codegen).
 *
 * DEFAULT OFF.  ns_jit_flush_gap_on is latched once from the environment at static
 * initialisation; every C-side hook tests that one byte (predicted not taken) and does nothing
 * when it is clear, and with it clear the JIT emits no census instruction (ppc-jit.cpp tests
 * the same switch at compile time).  The census never changes a latch, a flag or a flush: it
 * only reads counters and frame records.  Plain terms: off means not there.
 *
 * Request origin (question 1 of #2967).  The JIT prologue saves x29/x30 but sets up no frame
 * record, so the first frame record (walking up from the request) whose saved return address
 * lies in the JIT code cache belongs to the C function that generated code called (call it Fc).
 * execute() records its own frame record per depth while the census is on.  Then
 *   Fc newer (lower address) than the innermost execute() frame -> generated code of the
 *     innermost execute called C, and resumes (and can chain) when C returns: jit_direct;
 *   Fc older than it -> a nested execute() sits between the request and generated code (the
 *     nested scope's own dispatcher runs first): jit_nested;
 *   no such frame within 64 records -> c (or walk_limit when the walk was cut, not ended);
 *   not the CPU thread -> foreign (the MMIO-registry hook can run on another thread).
 * Limits: a frame without a frame record (leaf code) is invisible to the walk, but every C
 * function on arm64 macOS keeps one (the platform ABI requires x29 frame records); generated
 * code that does not call C (pure chained code) cannot make a request at all. */
#include <pthread.h>

static bool ns_jit_flush_gap_env(void)
{
	const char *e = getenv("NS_JIT_FLUSH_GAP_CENSUS");
	if (!e || !*e || strcmp(e, "0") == 0)
		return false;
	if (strcmp(e, "1") != 0) {
		fprintf(stderr, "[JIT-FLUSH-GAP] ignoring NS_JIT_FLUSH_GAP_CENSUS='%s' (expected 1)\n", e);
		return false;
	}
	fprintf(stderr, "[JIT-FLUSH-GAP] ARMED NS_JIT_FLUSH_GAP_CENSUS=1 (#2967; census codegen: "
	        "emitted block-entry counters; receipt at READY and exit)\n");
	return true;
}
extern "C" { bool ns_jit_flush_gap_on = ns_jit_flush_gap_env(); }

static ns_fgap::State s_fgap;
static const void *s_fgap_exec_frame[64];   /* execute() frame record per depth (census only) */
static powerpc_cpu *s_fgap_cpu;
static pthread_t s_fgap_cpu_thread;
static bool s_fgap_cpu_thread_known;
static int s_fgap_test_depth = -1;          /* fixture override of the current execute depth */
static volatile powerpc_registers *s_fgap_test_regs;   /* fixture: the harness's register file */
static inline volatile powerpc_registers *ns_fgap_regs(void)
{
	return s_fgap_test_regs ? s_fgap_test_regs : s_active_regs;
}
static const char *const s_fgap_names[NS_JIT_LATCH_COUNT] = {
	"vm_shadow", "s1a", "xl_arm", "xl_alias", "xl_mmio", "nks", "vec_gate", "fl" };

#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
extern "C" void ppc_jit_aarch64_fgap_snapshot(uint64_t out[5]);   /* ppc-jit.cpp */
#endif
static ns_fgap::Snap ns_fgap_snap(void)
{
	uint64_t v[5] = { 0, 0, 0, 0, 0 };
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	ppc_jit_aarch64_fgap_snapshot(v);
#endif
	ns_fgap::Snap s = { v[0], v[1], v[2], v[3], v[4] };
	return s;
}
/* The live BAT/SDR1 image, for the alias window's net-change test (NULL = no CPU yet). */
static const uint32_t *ns_fgap_bats(uint32_t *sdr1)
{
	volatile powerpc_registers *r = ns_fgap_regs();
	if (!r) { *sdr1 = 0; return NULL; }
	*sdr1 = r->sdr1;
	return (const uint32_t *)r->bat;
}

/* MSR[IR] of the live register file (2 = no register file yet).  C side only: read at the
 * request and at the consumption, never per block. */
static uint8_t ns_fgap_ir(void)
{
	volatile powerpc_registers *r = ns_fgap_regs();
	return r ? (uint8_t)((r->msr >> 5) & 1u) : (uint8_t)2;
}
extern "C" void ns_jit_flush_gap_note_execute(void *cpu, int depth, const void *frame)
{
	s_fgap_cpu = (powerpc_cpu *)cpu;
	if (!s_fgap_cpu_thread_known) {
		s_fgap_cpu_thread = pthread_self();
		s_fgap_cpu_thread_known = true;
	}
	if (depth >= 0 && depth < 64)
		s_fgap_exec_frame[depth] = frame;
}
/* Fixture only: pose as the CPU thread at `depth` whose execute() frame is `frame`; depth -1
 * restores production behaviour. */
extern "C" void ns_jit_flush_gap_test_set_exec(int depth, const void *frame)
{
	s_fgap_test_depth = depth;
	if (depth >= 0 && depth < 64) {
		s_fgap_exec_frame[depth] = frame;
		s_fgap_cpu_thread = pthread_self();
		s_fgap_cpu_thread_known = true;
	}
}
extern "C" void ns_jit_flush_gap_test_set_regs(void *regs)
{
	s_fgap_test_regs = (volatile powerpc_registers *)regs;
}
extern "C" void ns_jit_flush_gap_test_reset(int on)
{
	ns_fgap::reset(s_fgap);
	ns_jit_flush_gap_on = on != 0;
}
extern "C" const void *ns_jit_flush_gap_test_state(void) { return &s_fgap; }

/* Classify the request origin; *k = frame records walked before Fc. */
static uint8_t ns_fgap_classify(unsigned *k)
{
	*k = 0;
	if (s_fgap_cpu_thread_known && !pthread_equal(pthread_self(), s_fgap_cpu_thread))
		return ns_fgap::IN_FOREIGN;
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	const uintptr_t *fp = (const uintptr_t *)__builtin_frame_address(0);
	for (unsigned i = 0; i < 64; ++i) {
		if (!fp || ((uintptr_t)fp & 7u) != 0)
			return ns_fgap::IN_C;
		const uintptr_t ret = fp[1];
		if (ret && ppc_jit_aarch64_code_contains((const void *)ret)) {
			*k = i;
			const int depth = s_fgap_test_depth >= 0 ? s_fgap_test_depth
			                : s_fgap_cpu ? s_fgap_cpu->current_execute_depth() : 0;
			const void *e = depth >= 0 && depth < 64 ? s_fgap_exec_frame[depth] : NULL;
			/* No recorded execute() frame: generated code was entered outside execute()
			 * (only fixtures do that); call it direct, nothing nested is known. */
			if (!e || (const void *)fp < e)
				return ns_fgap::IN_JIT_DIRECT;
			return ns_fgap::IN_JIT_NESTED;
		}
		const uintptr_t *next = (const uintptr_t *)fp[0];
		if (next <= fp)
			return ns_fgap::IN_C;
		fp = next;
	}
	return ns_fgap::IN_WALK_LIMIT;
#else
	return ns_fgap::IN_C;
#endif
}

extern "C" void ns_jit_flush_gap_on_request(unsigned id)
{
	if (!ns_jit_flush_gap_on)
		return;
	unsigned k = 0;
	const uint8_t inner = ns_fgap_classify(&k);
	volatile powerpc_registers *r = ns_fgap_regs();
	const uint32_t pc = r ? (uint32_t)r->pc : 0;   /* last published PC (block leader or bridged insn) */
	uint32_t sdr1 = 0;
	const uint32_t *bats = ns_fgap_bats(&sdr1);
	ns_fgap::on_request(s_fgap, id, inner, k, pc, ns_fgap_snap(), bats, sdr1,
	                    NS_JIT_LATCH_XL_ALIAS, ns_fgap_ir());
}
extern "C" void ns_jit_flush_gap_on_consume(unsigned id, unsigned change, uint32_t pc)
{
	if (!ns_jit_flush_gap_on)
		return;
	if (!pc) {
		volatile powerpc_registers *r = ns_fgap_regs();
		pc = r ? (uint32_t)r->pc : 0;
	}
	uint32_t sdr1 = 0;
	const uint32_t *bats = ns_fgap_bats(&sdr1);
	const ns_fgap::Snap now = ns_fgap_snap();
	const uint8_t ir = ns_fgap_ir();   /* the consuming dispatch's MSR (fetch class reads the same) */
	ns_fgap::on_consume(s_fgap, id, change, pc, now, bats, sdr1, ir);
	/* XL_ARM and XL_ALIAS share one latch: an arm request overwrites a pending alias request,
	 * and its flush ends that alias window too. */
	if (id == NS_JIT_LATCH_XL_ARM && s_fgap.w[NS_JIT_LATCH_XL_ALIAS].open)
		ns_fgap::on_consume(s_fgap, NS_JIT_LATCH_XL_ALIAS, NS_FGAP_CH_FLUSH, pc, now, bats, sdr1, ir);
}
extern "C" void ns_jit_flush_gap_note_mapping_write(unsigned kind, unsigned idx, uint32_t old_v, uint32_t new_v)
{
	if (!ns_jit_flush_gap_on)
		return;
	ns_fgap::note_write(s_fgap, kind, idx, old_v, new_v, NS_JIT_LATCH_XL_ALIAS);
}
extern "C" void ns_jit_flush_gap_note_alias(int alias_ok)
{
	if (!ns_jit_flush_gap_on)
		return;
	if (alias_ok) ++s_fgap.alias_ok; else ++s_fgap.alias_moved;
}
extern "C" void ns_jit_flush_gap_report(const char *when)
{
	if (!ns_jit_flush_gap_on)
		return;
	const ns_fgap::Snap now = ns_fgap_snap();
	/* In-band witness: the emitted body counter itself.  Zero means no census code ran (the
	 * codegen was not armed or no block executed), so every window count would read 0 without
	 * measuring anything. */
	ns_fgap::report(stderr, s_fgap, when, now, now.body != 0, s_fgap_names);
}
