// Offline unit test for guest_fetch_fault.h (#1884). No emulator: pure predicate cases plus a
// REAL host fault taken through a private guest-shaped window, so the predicate is exercised
// with the kernel's own si_addr rather than a value the test made up.
// Build+run: make -C SheepShaver guest-fetch-fault-test
#include "guest_fetch_fault.h"

#include <csetjmp>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <sys/mman.h>
#include <unistd.h>

static int failures = 0;
static int checks = 0;
static void check(bool ok, const char *what)
{
	checks++;
	if (!ok) { printf("FAIL: %s\n", what); failures++; }
}

static const uint64_t kNatmem = 0x400000000000ull;   // NATMEM_OFFSET on macOS arm64

static void pure_cases()
{
	// The #1882 fault, from the retained log: pc 0x291928f8, ea 0x4000291928f8, host pc
	// inside the SheepShaver image (not the JIT cache), pc outside the ROM area.
	check(guest_fetch_fault_is_pc_fetch(0x4000291928f8ull, kNatmem, 0x291928f8u, false, false),
	      "#1882 retained fault is attributed as the pc fetch");

	// A data fault: the #1691 flat-accessor fault ea 0x4000102d64e8 while the guest pc is
	// elsewhere must stay generic.
	check(!guest_fetch_fault_is_pc_fetch(0x4000102d64e8ull, kNatmem, 0x0000abc0u, false, false),
	      "data fault at an address other than pc is not a fetch");

	// Predecode run-past (ea = pc + 4k) is deliberately NOT attributed.
	check(!guest_fetch_fault_is_pc_fetch(kNatmem + 0x29193000ull, kNatmem, 0x29192ffcu, false, false),
	      "ea > pc (predecode walk or in-block data load) is refused");
	check(!guest_fetch_fault_is_pc_fetch(kNatmem + 0x291928f4ull, kNatmem, 0x291928f8u, false, false),
	      "ea < pc is refused");

	// JIT-cache fault with ea == pc stays generic.
	check(!guest_fetch_fault_is_pc_fetch(0x4000291928f8ull, kNatmem, 0x291928f8u, true, false),
	      "fault from JIT code is never attributed as an interpreter fetch");

	// ROM area: readable, so an ea == pc fault there is a store, not a fetch.
	check(!guest_fetch_fault_is_pc_fetch(kNatmem + 0x50410000ull, kNatmem, 0x50410000u, false, true),
	      "ea == pc inside the read-only ROM area is refused (store to own pc)");

	// 68k emulator arena (NATMEM_EMU 0x440000000000): same low 32 bits, other window.
	check(!guest_fetch_fault_is_pc_fetch(0x440000000000ull + 0x68001000ull, kNatmem, 0x68001000u,
	                                     false, false),
	      "NATMEM_EMU fault with matching low bits is outside the guest window");
	// Below the window, and exactly at its top edge.
	check(!guest_fetch_fault_is_pc_fetch(0x1000ull, kNatmem, 0x1000u, false, false),
	      "host address below the guest window is refused");
	check(guest_fetch_fault_is_pc_fetch(kNatmem + 0xfffffffcull, kNatmem, 0xfffffffcu, false, false),
	      "last word of the 4 GiB window still matches");
	check(!guest_fetch_fault_is_pc_fetch(kNatmem + 0x1000000000ull, kNatmem, 0x0u, false, false),
	      "an address 64 GiB into the window range does not wrap onto pc 0");

	// Labels: descriptive only.
	check(strcmp(guest_fetch_fault_region_label(false, false, false), "outside-RAM-DRcache-arena") == 0,
	      "label outside every named region");
	check(strcmp(guest_fetch_fault_region_label(true, false, false), "inside-RAM") == 0,
	      "label inside RAM");
	check(strcmp(guest_fetch_fault_region_label(false, true, false), "inside-DR-cache") == 0,
	      "label inside DR cache");
	check(strcmp(guest_fetch_fault_region_label(false, false, true), "inside-68k-arena") == 0,
	      "label inside arena");
}

// Real fault: map a two-page private window, make the second page PROT_NONE, then do the
// same flat 32-bit read the interpreter does (*(base + pc)) at a pc in the unreadable page.
// The handler records si_addr and siglongjmps out; the predicate then sees the kernel's own
// fault address. A read of the readable page is the positive liveness control: no fault.
static sigjmp_buf s_jmp;
static volatile uintptr_t s_fault_addr = 0;
static volatile int s_faults = 0;

static void on_fault(int, siginfo_t *si, void *)
{
	s_fault_addr = (uintptr_t)si->si_addr;
	s_faults++;
	siglongjmp(s_jmp, 1);
}

static uint32_t flat_read_4(const volatile uint8_t *window_base, uint32_t guest_pc)
{
	return *(const volatile uint32_t *)(window_base + guest_pc);
}

static void real_fault_case()
{
	const long page = sysconf(_SC_PAGESIZE);
	uint8_t *win = (uint8_t *)mmap(NULL, (size_t)page * 2, PROT_READ | PROT_WRITE,
	                               MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (win == MAP_FAILED) {
		printf("FAIL: mmap for real-fault case\n");
		failures++;
		return;
	}
	if (mprotect(win + page, (size_t)page, PROT_NONE) != 0) {
		printf("FAIL: mprotect for real-fault case\n");
		failures++;
		munmap(win, (size_t)page * 2);
		return;
	}
	// Treat `win` as the guest window base (the NATMEM_OFFSET analogue), guest RAM = page 0.
	struct sigaction sa, old_segv, old_bus;
	memset(&sa, 0, sizeof sa);
	sa.sa_sigaction = on_fault;
	sa.sa_flags = SA_SIGINFO;
	sigemptyset(&sa.sa_mask);
	sigaction(SIGSEGV, &sa, &old_segv);
	sigaction(SIGBUS, &sa, &old_bus);   // macOS reports some protection faults as SIGBUS

	const uint32_t readable_pc = 0x10u;
	const uint32_t wild_pc = (uint32_t)page + 0x8f8u;   // word-aligned, inside the PROT_NONE page

	// Positive control: the readable page must not fault.
	s_faults = 0;
	if (sigsetjmp(s_jmp, 1) == 0)
		(void)flat_read_4(win, readable_pc);
	check(s_faults == 0, "control: flat read of a readable pc does not fault");

	// Treatment: the unreadable page must fault, and the predicate must name it.
	s_faults = 0;
	s_fault_addr = 0;
	if (sigsetjmp(s_jmp, 1) == 0)
		(void)flat_read_4(win, wild_pc);
	check(s_faults == 1, "treatment: flat read of an unreadable pc faults exactly once");
	check(s_fault_addr == (uintptr_t)win + wild_pc,
	      "kernel si_addr equals window base + pc (the exactness the predicate relies on)");
	check(guest_fetch_fault_is_pc_fetch((uint64_t)s_fault_addr, (uint64_t)(uintptr_t)win,
	                                    wild_pc, false, false),
	      "real fault is attributed as the pc fetch");
	// Same real fault, but the CPU's pc is the previous word: must stay generic.
	check(!guest_fetch_fault_is_pc_fetch((uint64_t)s_fault_addr, (uint64_t)(uintptr_t)win,
	                                     wild_pc - 4u, false, false),
	      "real fault with a different cpu pc is not attributed");

	sigaction(SIGSEGV, &old_segv, NULL);
	sigaction(SIGBUS, &old_bus, NULL);
	munmap(win, (size_t)page * 2);
}

int main()
{
	pure_cases();
	real_fault_case();
	if (failures) {
		printf("guest_fetch_fault_test: %d of %d checks FAILED\n", failures, checks);
		return 1;
	}
	printf("guest_fetch_fault_test: all %d checks passed\n", checks);
	return 0;
}
