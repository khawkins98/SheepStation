/*
 *  test_emu_lowmem_alias.cpp - B2 step-4 (HEAVY 68k low-mem regime) de-risk spike
 *  (Operation NewSheep). Standalone PASS/FALSIFY probe in the model of
 *  test_arena_alias.cpp / test_shm_arena_spike.cpp - no SS wiring, no NK, no
 *  kpx_cpu link.
 *
 *  THE QUESTION step-4 RESTS ON: the aarch64 JIT direct-addresses guest memory
 *  as host = RMEMBASE + EA, with RMEMBASE = NATMEM_OFFSET loaded ONCE PER BLOCK.
 *  The arena 68LC040 emulator's low-mem accesses (vectors via VBR=0, globals via
 *  direct An) land identity -> NATMEM | [0..0x3000] = the SAME host region the
 *  PPC NanoKernel uses for its real-mode exception vector page. That collision is
 *  the illegal-instruction storm. The designed fix is a per-BLOCK RMEMBASE swap:
 *  emulator blocks load a SECOND base (NATMEM_EMU) that mirrors NATMEM EVERYWHERE
 *  EXCEPT the first 0x3000, which is re-backed by a dedicated 68k-low-mem page;
 *  NK blocks keep loading NATMEM. The PPC phys-0 vector page stays intact.
 *
 *  This probes the MEMORY PRIMITIVE the fix rests on (NOT the per-block base
 *  selection, which is just emitting a different constant into x19 - trivial):
 *    1. Can we build a second base NATMEM_EMU that MIRRORS an existing anonymous
 *       NATMEM (so we do NOT have to change how NATMEM is allocated) - via
 *       mach_vm_remap(copy=FALSE)?
 *    2. Can we then OVERLAY just [0..WINDOW] of NATMEM_EMU with a separate page
 *       so that base is SEPARATE there but COHERENT above WINDOW?
 *  Falsifier: writes through NATMEM[0x10] and NATMEM_EMU[0x10] must be INDEPENDENT
 *  (the 68k page is distinct from the PPC vector page); writes above WINDOW must
 *  be SHARED both directions (the emulator's RAM/ROM still alias NATMEM).  The
 *  same primitive also supplies translation-aware logical-page aliases such as
 *  the Info Record Page: only NATMEM_EMU[logical] is redirected to NATMEM[live],
 *  while NATMEM[logical] remains intact bootstrap/page-descriptor backing.
 *
 *  BACKPORT HYGIENE: synthetic probe, reimplemented-to-spec; models the macOS
 *  mach idioms the real fix will use (mach_vm_remap for the mirror, the step-1
 *  named-entry + mach_vm_map dual-view for the overlay; cf. test_arena_alias.cpp
 *  and Dolphin Source/Core/Common/MemArena.cpp). Status: feasibility attestation.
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
#include <signal.h>
#include <setjmp.h>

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
#define GUARD_BEGIN(faulted, sigout) do { (faulted)=0; (sigout)=0; int _s=sigsetjmp(g_jb,1); \
	if (_s) { (faulted)=1; (sigout)=_s; g_armed=0; } else { g_armed=1;
#define GUARD_END() g_armed=0; } } while(0)

static const uint64_t NATMEM_OFFSET = 0x400000000000ULL;

#define BACK_SZ   (16u * 1024 * 1024)   // 16 MiB backing - models the low 68k RAM span
#define WINDOW    (0x3000u)             // the PPC vector page extent = the collision zone
#define LOW_OFF   (0x10u)               // 68k vector 4 (illegal) offset
#define HI_OFF    (0x4000u)             // above the window: emulator RAM (must stay shared)
#define HI_OFF2   (0x8000u)             // a second above-window probe

static uint32_t rd32(uint64_t va) { return *(volatile uint32_t *)va; }
static void     wr32(uint64_t va, uint32_t v) { *(volatile uint32_t *)va = v; }

// ---------------------------------------------------------------------------
// Mechanism: NATMEM (anonymous) -> NATMEM_EMU = mach_vm_remap mirror, then
// overlay [0..WINDOW] of NATMEM_EMU with a fresh named-entry page.
// fixed_va: bonus attempt at the real host geometry (NATMEM_OFFSET-relative).
// Returns 1 on full PASS; sets *why on falsification.
// ---------------------------------------------------------------------------
static int mech_remap_overlay(int fixed_va, const char **why)
{
	*why = "";
	kern_return_t kr;

	// 1) NATMEM analog: a plain anonymous RW reservation (exactly how the real
	//    NATMEM is acquired - we must NOT have to change that).
	mach_vm_address_t natmem = fixed_va ? (NATMEM_OFFSET) : 0;
	kr = mach_vm_allocate(mach_task_self(), &natmem, BACK_SZ,
	                      fixed_va ? VM_FLAGS_FIXED : VM_FLAGS_ANYWHERE);
	if (kr != KERN_SUCCESS) { *why = "NATMEM mach_vm_allocate failed"; printf("    natmem alloc kr=%d (%s)\n", kr, mach_error_string(kr)); return 0; }

	// 2) NATMEM_EMU: mirror NATMEM by remapping its pages (copy=FALSE => shared
	//    physical). This is the non-invasive primitive: NATMEM stays anonymous.
	mach_vm_address_t emu = fixed_va ? (NATMEM_OFFSET + BACK_SZ) : 0;
	vm_prot_t cur = 0, max = 0;
	kr = mach_vm_remap(mach_task_self(), &emu, BACK_SZ, 0,
	                   fixed_va ? VM_FLAGS_FIXED : VM_FLAGS_ANYWHERE,
	                   mach_task_self(), natmem, FALSE /*copy*/, &cur, &max, VM_INHERIT_NONE);
	if (kr != KERN_SUCCESS) { *why = "NATMEM_EMU mach_vm_remap(mirror) failed"; printf("    emu remap kr=%d (%s)\n", kr, mach_error_string(kr)); return 0; }

	// 3) Overlay [0..WINDOW] of NATMEM_EMU with a fresh, separate page (the 68k
	//    low-mem page). Named-entry + mach_vm_map(FIXED|OVERWRITE) - the step-1
	//    idiom. RW only (low-mem is data, no execute -> no W^X interaction).
	memory_object_size_t esz = WINDOW;
	mem_entry_name_port_t ent = MACH_PORT_NULL;
	kr = mach_make_memory_entry_64(mach_task_self(), &esz, 0,
	    MAP_MEM_NAMED_CREATE | VM_PROT_READ | VM_PROT_WRITE, &ent, MACH_PORT_NULL);
	if (kr != KERN_SUCCESS || esz < WINDOW) { *why = "68k-low-mem make_memory_entry failed"; printf("    lowmem entry kr=%d (%s) esz=0x%llx\n", kr, mach_error_string(kr), (unsigned long long)esz); return 0; }
	mach_vm_address_t ov = emu;   // overlay at NATMEM_EMU + 0
	kr = mach_vm_map(mach_task_self(), &ov, WINDOW, 0,
	                 VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, ent, 0, FALSE,
	                 VM_PROT_READ | VM_PROT_WRITE, VM_PROT_READ | VM_PROT_WRITE, VM_INHERIT_NONE);
	if (kr != KERN_SUCCESS) { *why = "68k-low-mem overlay mach_vm_map(OVERWRITE) failed"; printf("    overlay map kr=%d (%s)\n", kr, mach_error_string(kr)); return 0; }

	printf("    natmem=0x%llx emu=0x%llx overlay=0x%llx (cur=%c%c%c)\n",
	       (unsigned long long)natmem, (unsigned long long)emu, (unsigned long long)ov,
	       (cur & VM_PROT_READ) ? 'r':'-', (cur & VM_PROT_WRITE) ? 'w':'-', (cur & VM_PROT_EXECUTE) ? 'x':'-');

	// ---- Coherence / separation tests ----
	int faulted, fsig, ok = 1;
	GUARD_BEGIN(faulted, fsig);
		// (T1) Below WINDOW must be SEPARATE: emulator's [0x10] != PPC vectors' [0x10].
		wr32(natmem + LOW_OFF, 0x4e800021);   // PPC vector garbage (what the NK installs)
		wr32(emu    + LOW_OFF, 0x60004e75);   // a "68k vector" sentinel in the 68k page
		uint32_t n_lo = rd32(natmem + LOW_OFF), e_lo = rd32(emu + LOW_OFF);
		int t1 = (n_lo == 0x4e800021u) && (e_lo == 0x60004e75u);
		printf("    [T1 below-window SEPARATE] NATMEM[0x10]=%08x EMU[0x10]=%08x -> %s\n", n_lo, e_lo, t1 ? "PASS" : "FAIL");
		ok &= t1;

		// (T2) Above WINDOW must be SHARED (NATMEM write visible via EMU).
		wr32(natmem + HI_OFF, 0xCAFEF00D);
		uint32_t e_hi = rd32(emu + HI_OFF);
		int t2 = (e_hi == 0xCAFEF00Du);
		printf("    [T2 above-window SHARED  ] NATMEM[0x4000]=CAFEF00D EMU[0x4000]=%08x -> %s\n", e_hi, t2 ? "PASS" : "FAIL");
		ok &= t2;

		// (T3) Above WINDOW shared the OTHER direction (EMU write visible via NATMEM).
		wr32(emu + HI_OFF2, 0xBADC0FFE);
		uint32_t n_hi = rd32(natmem + HI_OFF2);
		int t3 = (n_hi == 0xBADC0FFEu);
		printf("    [T3 above-window SHARED  ] EMU[0x8000]=BADC0FFE NATMEM[0x8000]=%08x -> %s\n", n_hi, t3 ? "PASS" : "FAIL");
		ok &= t3;

		// (T4) The overlay must not have leaked below-WINDOW writes the other way:
		//      writing the 68k page must NOT change the PPC vector page.
		wr32(emu + LOW_OFF, 0x12345678);
		uint32_t n_lo2 = rd32(natmem + LOW_OFF);
		int t4 = (n_lo2 == 0x4e800021u);   // PPC vector page unchanged
		printf("    [T4 PPC vec page intact  ] after EMU[0x10]=12345678, NATMEM[0x10]=%08x -> %s\n", n_lo2, t4 ? "PASS" : "FAIL");
		ok &= t4;
	GUARD_END();
	if (faulted) { *why = "fault during coherence test"; printf("    FAULT during tests (sig=%d)\n", fsig); ok = 0; }

	// cleanup (best-effort)
	mach_vm_deallocate(mach_task_self(), emu, BACK_SZ);
	mach_vm_deallocate(mach_task_self(), natmem, BACK_SZ);
	mach_port_deallocate(mach_task_self(), ent);
	if (!ok && !**why) *why = "a coherence sub-test failed";
	return ok;
}

/* #290 safe logical-low mapping: the primary NATMEM address at LOGICAL models the
 * live NK page-descriptor backing and must remain untouched. Only the emulator's
 * context-specific mirror at EMU+LOGICAL is remapped to physical low memory. */
static int mech_context_low_alias(const char **why)
{
	static const mach_vm_size_t SZ = 0x40000;
	static const mach_vm_size_t LEN = 0x4000;
	static const mach_vm_address_t LOGICAL = 0x10000;
	static const mach_vm_address_t IRP_LOGICAL = 0x20000;
	static const mach_vm_address_t IRP_LIVE = 0x8000;
	*why = "";
	mach_vm_address_t natmem = 0;
	kern_return_t kr = mach_vm_allocate(mach_task_self(), &natmem, SZ, VM_FLAGS_ANYWHERE);
	if (kr != KERN_SUCCESS) { *why = "NATMEM allocation failed"; return 0; }
	mach_vm_address_t emu = 0;
	vm_prot_t cur = 0, mx = 0;
	kr = mach_vm_remap(mach_task_self(), &emu, SZ, 0, VM_FLAGS_ANYWHERE,
	                   mach_task_self(), natmem, FALSE, &cur, &mx, VM_INHERIT_NONE);
	if (kr != KERN_SUCCESS) {
		*why = "NATMEM_EMU mirror failed";
		mach_vm_deallocate(mach_task_self(), natmem, SZ);
		return 0;
	}

	wr32(natmem + 0x3f80, 0x00250024);               // guest-built lookup table
	wr32(natmem + LOGICAL, 0xD35C0001);              // live page-descriptor sentinel
	wr32(natmem + LOGICAL + 0x100, 0xD35C0002);
	mach_vm_address_t dst = emu + LOGICAL;
	kr = mach_vm_remap(mach_task_self(), &dst, LEN, 0,
	                   VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE,
	                   mach_task_self(), natmem, FALSE, &cur, &mx, VM_INHERIT_NONE);
	if (kr != KERN_SUCCESS) {
		*why = "context-only logical alias failed";
		mach_vm_deallocate(mach_task_self(), emu, SZ);
		mach_vm_deallocate(mach_task_self(), natmem, SZ);
		return 0;
	}

	int ok = 1;
	uint32_t lookup = rd32(emu + LOGICAL + 0x3f80);
	uint32_t desc = rd32(natmem + LOGICAL);
	ok &= lookup == 0x00250024u;
	ok &= desc == 0xD35C0001u;
	wr32(emu + LOGICAL + 0x100, 0xA11A5001);
	uint32_t low_shared = rd32(natmem + 0x100);
	uint32_t desc_next = rd32(natmem + LOGICAL + 0x100);
	ok &= low_shared == 0xA11A5001u;
	ok &= desc_next == 0xD35C0002u;
	printf("    [context alias] lookup=%08x descriptor=%08x low-shared=%08x "
	       "descriptor+100=%08x -> %s\n", lookup, desc, low_shared, desc_next,
	       ok ? "PASS" : "FAIL");

	// A second context-only mapping models logical IRP -> live physical IRP.
	// The emulator must see and update the live record, while the bootstrap
	// record at NATMEM[IRP_LOGICAL] remains byte-identical.
	wr32(natmem + IRP_LOGICAL + 0x28, 0xF04E0000);  // stale forge PendingInts
	wr32(natmem + IRP_LIVE + 0x28, 0x50000000);     // live NK PendingInts
	dst = emu + IRP_LOGICAL;
	kr = mach_vm_remap(mach_task_self(), &dst, 0x1000, 0,
	                   VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE,
	                   mach_task_self(), natmem + IRP_LIVE, FALSE,
	                   &cur, &mx, VM_INHERIT_NONE);
	if (kr != KERN_SUCCESS) {
		*why = "context-only IRP alias failed";
		mach_vm_deallocate(mach_task_self(), emu, SZ);
		mach_vm_deallocate(mach_task_self(), natmem, SZ);
		return 0;
	}
	uint32_t irp_seen = rd32(emu + IRP_LOGICAL + 0x28);
	wr32(emu + IRP_LOGICAL + 0x2c, 0x0D15CAFE);
	uint32_t irp_live_written = rd32(natmem + IRP_LIVE + 0x2c);
	uint32_t irp_forge_unchanged = rd32(natmem + IRP_LOGICAL + 0x28);
	int irp_ok = irp_seen == 0x50000000u &&
	             irp_live_written == 0x0D15CAFEu &&
	             irp_forge_unchanged == 0xF04E0000u;
	ok &= irp_ok;
	printf("    [context IRP alias] seen=%08x live-write=%08x forge=%08x -> %s\n",
	       irp_seen, irp_live_written, irp_forge_unchanged,
	       irp_ok ? "PASS" : "FAIL");

	mach_vm_deallocate(mach_task_self(), emu, SZ);
	mach_vm_deallocate(mach_task_self(), natmem, SZ);
	if (!ok) *why = "context alias changed primary backing or lost live-page coherence";
	return ok;
}

int main(void)
{
	printf("=== test_emu_lowmem_alias (B2 step-4 regime de-risk) ===\n");
	install_fault_handler();

	const char *why = "";
	printf("\n[mech] remap-mirror + low-mem overlay (ANYWHERE):\n");
	int any_ok = mech_remap_overlay(0, &why);
	printf("  -> %s%s%s\n", any_ok ? "PASS" : "FALSIFY", any_ok ? "" : " : ", why);

	// Bonus: real host geometry (NATMEM_OFFSET-relative). Non-fatal if it can't
	// reserve there (other mappings may occupy it in a bare spike) - the ANYWHERE
	// result proves the primitive.
	printf("\n[mech] remap-mirror + low-mem overlay (FIXED @ NATMEM_OFFSET, bonus):\n");
	const char *why2 = "";
	int fix_ok = mech_remap_overlay(1, &why2);
	printf("  -> %s%s%s (bonus; non-fatal)\n", fix_ok ? "PASS" : "INFO", fix_ok ? "" : " : ", why2);

	printf("\n[mech] context-only logical-low alias (page descriptors preserved):\n");
	const char *why3 = "";
	int ctx_ok = mech_context_low_alias(&why3);
	printf("  -> %s%s%s\n", ctx_ok ? "PASS" : "FALSIFY", ctx_ok ? "" : " : ", why3);

	printf("\n=== RESULT: %s ===\n", (any_ok && ctx_ok)
	       ? "PASS (per-block low-mem + safe logical alias are feasible)"
	       : "FALSIFY (mechanism does not port)");
	return (any_ok && ctx_ok) ? 0 : 1;
}

#else  // !SPIKE_ON_TARGET
int main(void)
{
	printf("test_emu_lowmem_alias: SKIP (not macOS arm64; spike is target-specific)\n");
	return 0;
}
#endif
