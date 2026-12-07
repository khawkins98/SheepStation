/*
 *  test_arena_alias.cpp - B2 HEAVY/arena EXECUTABLE-alias feasibility spike
 *  (Operation NewSheep, B2 de-risk). Standalone PASS/FALSIFY probe in the model
 *  of test_shm_arena_spike.cpp — no SS wiring, no NK, no kpx_cpu link.
 *
 *  THE QUESTION B2 RESTS ON: can macOS arm64 give us ONE physical backing mapped
 *  at TWO virtual views where one view is the JIT's direct-addressing "arena"
 *  window AND is EXECUTABLE? The existing test_shm_arena_spike proves RW<->RW
 *  alias coherence + safe re-alias, but NEVER executes from an aliased view.
 *  That executable-alias step is the part that may not port (W^X / hardened
 *  runtime / code-signing restrictions on shm-backed executable mappings).
 *
 *  Real geometry being modelled (from the B2 SIGSEGV recon):
 *    - The NK's RW view: host VA = NATMEM_OFFSET | guest phys 0x00f00000
 *    - The JIT's arena view (must be EXECUTABLE): host VA = NATMEM_OFFSET | 0x68000000
 *    Both must alias ONE physical backing. Today only the phys window is backed,
 *    so the arena VA faults (SIGSEGV ea=0x40006806e904 = NATMEM | 0x6806e904).
 *
 *  This probes the PRIMITIVE feasibility (alias + executability), not the exact
 *  VAs (the FIXED-VA attempt is a bonus; ANYWHERE fallback still proves the
 *  primitive). The test writes ARM64 machine code through the RW view and CALLS
 *  it through the executable arena view: if it returns the expected value, the
 *  same backing is both writable (one view) and executable (the other view).
 *
 *  BACKPORT HYGIENE: synthetic probe, reimplemented-to-spec; models the macOS
 *  mach idioms Dolphin uses (Source/Core/Common/MemArena.cpp,
 *  mach_make_memory_entry_64 / mach_vm_map) + Apple's MAP_JIT W^X model.
 *  Dolphin repo https://github.com/dolphin-emu/dolphin (GPLv2) SHA
 *  144d19433aa734c19c34e5978a1b817d2aa12663. Status: feasibility attestation.
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>

#if defined(__APPLE__) && defined(__MACH__) && defined(__aarch64__)
#define SPIKE_ON_TARGET 1
#else
#define SPIKE_ON_TARGET 0
#endif

#if SPIKE_ON_TARGET
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <sys/mman.h>
#include <pthread.h>
#include <signal.h>
#include <setjmp.h>
#include <libkern/OSCacheControl.h>   // sys_icache_invalidate

// Fault guard: a SIGBUS/SIGSEGV inside a risky step (a forbidden write or an
// exec on a non-executable alias) longjmps back so we can REPORT which step
// faulted instead of killing the process.
static sigjmp_buf g_jb;
static volatile int g_armed = 0;
static void fault_handler(int sig) { if (g_armed) { g_armed = 0; siglongjmp(g_jb, sig); } }
static void install_fault_handler(void)
{
	struct sigaction sa; memset(&sa, 0, sizeof sa);
	sa.sa_handler = fault_handler; sigemptyset(&sa.sa_mask); sa.sa_flags = 0;
	sigaction(SIGBUS,  &sa, NULL);
	sigaction(SIGSEGV, &sa, NULL);
}
// TRY(label): run the following block; if it faults, set 'faulted' and the signal.
#define GUARD_BEGIN(faulted, sigout) do { (faulted)=0; (sigout)=0; int _s=sigsetjmp(g_jb,1); \
	if (_s) { (faulted)=1; (sigout)=_s; g_armed=0; } else { g_armed=1;
#define GUARD_END() g_armed=0; } } while(0)

// NATMEM_OFFSET as the real emulator uses it (sysdeps.h, macOS arm64 build).
static const uint64_t NATMEM_OFFSET = 0x400000000000ULL;
// Arena geometry (guest VAs); host VA = NATMEM_OFFSET | guest.
static const uint64_t GUEST_PHYS   = 0x00f00000ULL;   // NK RW view target
static const uint64_t GUEST_ARENA  = 0x68000000ULL;   // JIT executable view target

#define N_BACK   (2u * 1024 * 1024)   // 2 MiB backing — enough for code + data
#define CODE_OFF (0x6e8c0u)           // mirrors the real arena code offset (0x6806e8c0 - 0x68000000)
#define RETVAL   0x1234u

// Emit: movz w0, #0x1234 ; ret  -> a function that returns 0x1234.
//   movz w0,#imm16 (32-bit) = 0x52800000 | (imm16<<5) | Rd(=0)
//   ret                     = 0xD65F03C0
static void emit_retconst(uint32_t *p, uint16_t imm)
{
	p[0] = 0x52800000u | ((uint32_t)imm << 5);  // movz w0, #imm
	p[1] = 0xD65F03C0u;                          // ret
}

typedef uint32_t (*fn_t)(void);

static const char *prot_str(vm_prot_t p)
{
	static char b[8];
	b[0] = (p & VM_PROT_READ) ? 'r' : '-';
	b[1] = (p & VM_PROT_WRITE) ? 'w' : '-';
	b[2] = (p & VM_PROT_EXECUTE) ? 'x' : '-';
	b[3] = 0;
	return b;
}

// ---------------------------------------------------------------------------
// Baseline: does plain MAP_JIT exec work AT ALL on this host? (single region;
// proves the binary is permitted to execute generated code — isolates
// "exec forbidden entirely" from "aliased exec forbidden".)
// ---------------------------------------------------------------------------
static int baseline_mapjit_exec(void)
{
	void *m = mmap(NULL, N_BACK, PROT_READ | PROT_WRITE | PROT_EXEC,
	               MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
	if (m == MAP_FAILED) { printf("  [base] MAP_JIT mmap failed errno=%d (%s)\n", errno, strerror(errno)); return 0; }
	int faulted, fsig; uint32_t r = 0;
	GUARD_BEGIN(faulted, fsig);
		pthread_jit_write_protect_np(0);              // make writable
		emit_retconst((uint32_t *)m, 0x4321);
		pthread_jit_write_protect_np(1);              // make executable
		sys_icache_invalidate(m, 8);
		r = ((fn_t)m)();
	GUARD_END();
	munmap(m, N_BACK);
	if (faulted) { printf("  [base] MAP_JIT single-region exec: FAULT (sig=%d)\n", fsig); return 0; }
	int ok = (r == 0x4321);
	printf("  [base] MAP_JIT single-region exec: %s (returned 0x%x)\n", ok ? "OK" : "WRONG", r);
	return ok;
}

// ---------------------------------------------------------------------------
// Mechanism A: named mem entry with R|W|X max prot, mapped at TWO views:
//   view_rw (R|W)   = the NK's phys view (writable)
//   view_x  (R|X)   = the JIT's arena view (executable)
// Write code via view_rw, execute via view_x.
// fixed_va: if non-zero, attempt VM_FLAGS_FIXED at the real-geometry host VAs.
// ---------------------------------------------------------------------------
static int mech_named_entry(int fixed_va, const char **why)
{
	memory_object_size_t esz = N_BACK;
	mem_entry_name_port_t ent = MACH_PORT_NULL;
	kern_return_t kr = mach_make_memory_entry_64(
	    mach_task_self(), &esz, 0,
	    MAP_MEM_NAMED_CREATE | VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXECUTE,
	    &ent, MACH_PORT_NULL);
	if (kr != KERN_SUCCESS || esz < N_BACK) {
		*why = "mach_make_memory_entry_64(R|W|X) refused";
		printf("    make_memory_entry(RWX) kr=%d (%s) esz=0x%llx\n", kr, mach_error_string(kr), (unsigned long long)esz);
		return 0;
	}

	mach_vm_address_t rw = fixed_va ? (NATMEM_OFFSET | GUEST_PHYS)  : 0;
	mach_vm_address_t xv = fixed_va ? (NATMEM_OFFSET | GUEST_ARENA) : 0;
	int flags_rw = fixed_va ? (VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE) : VM_FLAGS_ANYWHERE;
	int flags_x  = fixed_va ? (VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE) : VM_FLAGS_ANYWHERE;

	kr = mach_vm_map(mach_task_self(), &rw, N_BACK, 0, flags_rw, ent, 0, FALSE,
	                 VM_PROT_READ | VM_PROT_WRITE,
	                 VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXECUTE, VM_INHERIT_NONE);
	if (kr != KERN_SUCCESS) {
		*why = "map RW view failed";
		printf("    map RW view (fixed=%d) kr=%d (%s)\n", fixed_va, kr, mach_error_string(kr));
		mach_port_deallocate(mach_task_self(), ent); return 0;
	}
	kr = mach_vm_map(mach_task_self(), &xv, N_BACK, 0, flags_x, ent, 0, FALSE,
	                 VM_PROT_READ | VM_PROT_EXECUTE,
	                 VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXECUTE, VM_INHERIT_NONE);
	if (kr != KERN_SUCCESS) {
		*why = "map R|X (executable) view failed — THE crux";
		printf("    map RX view (fixed=%d) kr=%d (%s)  <== executable aliasing rejected here\n",
		       fixed_va, kr, mach_error_string(kr));
		mach_vm_deallocate(mach_task_self(), rw, N_BACK);
		mach_port_deallocate(mach_task_self(), ent); return 0;
	}

	uint8_t *vrw = (uint8_t *)rw, *vx = (uint8_t *)xv;
	printf("    views: rw=%p  x=%p  (aliased named entry, RWX max)\n", vrw, vx);

	// Report granted protections on the executable view.
	{
		mach_vm_address_t qa = xv; mach_vm_size_t qsz = 0;
		vm_region_basic_info_data_64_t info; mach_msg_type_number_t cnt = VM_REGION_BASIC_INFO_COUNT_64;
		mach_port_t obj = MACH_PORT_NULL;
		if (mach_vm_region(mach_task_self(), &qa, &qsz, VM_REGION_BASIC_INFO_64,
		                   (vm_region_info_t)&info, &cnt, &obj) == KERN_SUCCESS)
			printf("    x-view granted cur=%s max=%s\n", prot_str(info.protection), prot_str(info.max_protection));
	}

	// 1) ALIAS COHERENCE: write via RW, read via X.
	int faulted, fsig, coh1 = 0;
	GUARD_BEGIN(faulted, fsig);
		*(volatile uint32_t *)(vrw + 0x40) = 0xCAFEBABEu;
		coh1 = (*(volatile uint32_t *)(vx + 0x40) == 0xCAFEBABEu);
	GUARD_END();
	if (faulted) printf("    coherence write/read FAULTED (sig=%d)\n", fsig);
	printf("    coherence: rw->x=%d\n", coh1);

	// 2) EXECUTABILITY via the alias: write code via RW view, run via X view.
	uint32_t r = 0; int exec_ok = 0, efaulted, efsig;
	emit_retconst((uint32_t *)(vrw + CODE_OFF), RETVAL);
	sys_icache_invalidate(vx + CODE_OFF, 8);
	GUARD_BEGIN(efaulted, efsig);
		r = ((fn_t)(vx + CODE_OFF))();
		exec_ok = (r == RETVAL);
	GUARD_END();
	if (efaulted)
		printf("    EXEC via alias: FAULT (sig=%d) <== executing the aliased view is forbidden\n", efsig);
	else
		printf("    EXEC via alias: %s (wrote code via RW@+0x%x, ran via X-view, returned 0x%x)\n",
		       exec_ok ? "OK" : "WRONG", CODE_OFF, r);

	mach_vm_deallocate(mach_task_self(), rw, N_BACK);
	mach_vm_deallocate(mach_task_self(), xv, N_BACK);
	mach_port_deallocate(mach_task_self(), ent);

	if (coh1 && exec_ok) { *why = NULL; return 1; }
	*why = exec_ok ? "coherence failed" : "exec via alias failed";
	return 0;
}

// ---------------------------------------------------------------------------
// Mechanism C: MAP_JIT region + mach_vm_remap a second aliased view of it with
// execute. (If the named-entry route is blocked, can we alias a MAP_JIT
// backing — which IS permitted to be executable — to a second VA?)
// ---------------------------------------------------------------------------
static int mech_mapjit_remap_alias(const char **why)
{
	void *base = mmap(NULL, N_BACK, PROT_READ | PROT_WRITE | PROT_EXEC,
	                  MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
	if (base == MAP_FAILED) { *why = "MAP_JIT mmap failed"; return 0; }

	mach_vm_address_t alias = 0; vm_prot_t cur = 0, max = 0;
	kern_return_t kr = mach_vm_remap(mach_task_self(), &alias, N_BACK, 0,
	                                 VM_FLAGS_ANYWHERE, mach_task_self(),
	                                 (mach_vm_address_t)base, /*copy=*/FALSE,
	                                 &cur, &max, VM_INHERIT_NONE);
	if (kr != KERN_SUCCESS) {
		*why = "mach_vm_remap of MAP_JIT region failed";
		printf("    vm_remap kr=%d (%s)\n", kr, mach_error_string(kr));
		munmap(base, N_BACK); return 0;
	}
	printf("    MAP_JIT base=%p  remap-alias=%p  (cur=%s max=%s)\n",
	       base, (void *)alias, prot_str(cur), prot_str(max));

	// Try to make the alias executable.
	kr = mach_vm_protect(mach_task_self(), alias, N_BACK, FALSE, VM_PROT_READ | VM_PROT_EXECUTE);
	int prot_ok = (kr == KERN_SUCCESS);
	if (!prot_ok) printf("    vm_protect(alias, R|X) kr=%d (%s)\n", kr, mach_error_string(kr));

	uint8_t *vrw = (uint8_t *)base, *vx = (uint8_t *)alias;
	int faulted, fsig, coh = 0;
	GUARD_BEGIN(faulted, fsig);
		pthread_jit_write_protect_np(0);
		*(volatile uint32_t *)(vrw + 0x40) = 0xCAFEBABEu;
		emit_retconst((uint32_t *)(vrw + CODE_OFF), RETVAL);
		pthread_jit_write_protect_np(1);
		coh = (*(volatile uint32_t *)(vx + 0x40) == 0xCAFEBABEu);
	GUARD_END();
	if (faulted) printf("    write/coherence FAULTED (sig=%d)\n", fsig);

	sys_icache_invalidate(vx + CODE_OFF, 8);
	uint32_t r = 0; int exec_ok = 0, efaulted = 0, efsig = 0;
	if (prot_ok) {
		GUARD_BEGIN(efaulted, efsig);
			r = ((fn_t)(vx + CODE_OFF))(); exec_ok = (r == RETVAL);
		GUARD_END();
	}
	printf("    coherence(rw->alias)=%d  EXEC via alias=%s (0x%x)\n", coh,
	       efaulted ? "FAULT" : (exec_ok ? "OK" : (prot_ok ? "WRONG" : "N/A")), r);

	mach_vm_deallocate(mach_task_self(), alias, N_BACK);
	munmap(base, N_BACK);
	if (coh && exec_ok) { *why = NULL; return 1; }
	*why = !prot_ok ? "could not grant R|X on the alias" : (exec_ok ? "coherence failed" : "exec via alias failed");
	return 0;
}

static int run(void)
{
	setvbuf(stdout, NULL, _IONBF, 0);   // unbuffered: a fault must not eat output
	install_fault_handler();
	long pg = sysconf(_SC_PAGESIZE);
	printf("[S0] host _SC_PAGESIZE=%ld  NATMEM=0x%llx\n", pg, (unsigned long long)NATMEM_OFFSET);

	int base_ok = baseline_mapjit_exec();
	if (!base_ok)
		printf("  [base] NOTE: single-region exec failed — this host forbids generated-code exec ENTIRELY (not just aliasing)\n");

	const char *why = NULL;
	int passA_any = 0, passA_fixed = 0, passC = 0;

	printf("[A] named memory entry, RW view + executable RX view (ANYWHERE VAs)\n");
	passA_any = mech_named_entry(/*fixed_va=*/0, &why);
	printf("[A] %s%s%s\n", passA_any ? "PASS" : "FAIL", why ? " — " : "", why ? why : "");

	printf("[A-fixed] same, at real-geometry FIXED host VAs (NATMEM|0x00f00000 RW, NATMEM|0x68000000 X)\n");
	passA_fixed = mech_named_entry(/*fixed_va=*/1, &why);
	printf("[A-fixed] %s%s%s\n", passA_fixed ? "PASS" : "FAIL", why ? " — " : "", why ? why : "");

	printf("[C] MAP_JIT backing + mach_vm_remap executable alias\n");
	passC = mech_mapjit_remap_alias(&why);
	printf("[C] %s%s%s\n", passC ? "PASS" : "FAIL", why ? " — " : "", why ? why : "");

	printf("---- arena-alias spike summary ----\n");
	printf("  baseline single-region exec : %s\n", base_ok ? "OK" : "FORBIDDEN");
	printf("  A  named-entry RWX alias     : %s\n", passA_any ? "PASS" : "FAIL");
	printf("  A* fixed real-geometry VAs   : %s\n", passA_fixed ? "PASS" : "FAIL");
	printf("  C  MAP_JIT+vm_remap alias    : %s\n", passC ? "PASS" : "FAIL");

	if (passA_any || passA_fixed || passC) {
		printf("ARENA-ALIAS SPIKE: PROVEN (executable alias works via %s) -> B2 backing primitive PORTS (weeks)\n",
		       passA_fixed ? "named-entry@fixed-VA" : passA_any ? "named-entry@anywhere" : "MAP_JIT+vm_remap");
		return 0;
	}
	printf("ARENA-ALIAS SPIKE: FALSIFIED (no mechanism gave an executable aliased view) -> B2 backing is HARD\n");
	return 1;
}
#endif // SPIKE_ON_TARGET

int main(void)
{
#if SPIKE_ON_TARGET
	return run();
#else
	printf("ARENA-ALIAS SPIKE: SKIP (non-macOS-arm64)\n");
	return 0;
#endif
}
