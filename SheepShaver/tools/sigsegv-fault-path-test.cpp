// #2042: pins the Mach fault-address latch in src/CrossPlatform/sigsegv.cpp.
//
// Two parts, both driven by tools/test_sigsegv_fault_path.py:
//
//   pure   (every host) - sigsegv_choose_fault_path() and the receipt text from
//          sigsegv_fault_path.h: with 32-bit exception codes a low first fault
//          must NOT latch the fast path, "fast" from the env is refused, and
//          the receipt carries no "SIGSEGV" substring (log parsers read that
//          word as a crash).
//   live   (macOS arm64, -DSIGSEGV_FAULT_PATH_LIVE, linked with the real
//          sigsegv.cpp) - installs the real Mach handler, takes a first fault
//          at 0x10 (inside __PAGEZERO) and skips it, then faults twice on a
//          PROT_NONE page above 4 GiB and checks sigsegv_get_fault_address()
//          returns the full 64-bit address both times. Upstream's latch fails
//          this: it trusts the truncated code[1] after the low first fault.
//
// What the live part does NOT establish: the emulator's own handler, its
// ignoresegv policy, or any path that reads SIP->addr without the getter.

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sigsegv_fault_path.h"

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static void pure_checks()
{
	// A first fault below 2^31 used to latch fast (FAR == sign-extended code[1]).
	sigsegv_fault_path_choice_t c = sigsegv_choose_fault_path(0x10, 0x10, NULL, false);
	CHECK(c.path == SIGSEGV_FAULT_PATH_SLOW);
	CHECK(!c.env_refused);
	CHECK(strcmp(c.reason, "truncated-codes") == 0);

	c = sigsegv_choose_fault_path(0x7ffff000, 0x7ffff000, NULL, false);
	CHECK(c.path == SIGSEGV_FAULT_PATH_SLOW);

	// An arena first fault was already slow; it must stay slow.
	c = sigsegv_choose_fault_path(0x440098000053ull, 0xffffffff98000053ull, NULL, false);
	CHECK(c.path == SIGSEGV_FAULT_PATH_SLOW);

	// "fast" cannot be honoured with truncating codes.
	c = sigsegv_choose_fault_path(0x10, 0x10, "fast", false);
	CHECK(c.path == SIGSEGV_FAULT_PATH_SLOW);
	CHECK(c.env_refused);
	CHECK(strcmp(c.reason, "env-fast-refused") == 0);

	c = sigsegv_choose_fault_path(0x10, 0x10, "slow", false);
	CHECK(c.path == SIGSEGV_FAULT_PATH_SLOW);
	CHECK(!c.env_refused);

	// Wide codes keep upstream's behaviour, so a later 64-bit-codes build
	// gets its fast path back without touching this logic.
	c = sigsegv_choose_fault_path(0x440098000053ull, 0x440098000053ull, NULL, true);
	CHECK(c.path == SIGSEGV_FAULT_PATH_FAST);
	c = sigsegv_choose_fault_path(0x440098000053ull, 0x98000053ull, NULL, true);
	CHECK(c.path == SIGSEGV_FAULT_PATH_SLOW);
	c = sigsegv_choose_fault_path(1, 2, "fast", true);
	CHECK(c.path == SIGSEGV_FAULT_PATH_FAST);
	CHECK(!c.env_refused);

	// Receipt text is an interface (grep target); pin it exactly.
	char buf[512];
	c = sigsegv_choose_fault_path(0x10, 0x10, NULL, false);
	sigsegv_format_fault_path_receipt(buf, sizeof(buf), c, 0x10, 0x10, NULL, 32);
	CHECK(strcmp(buf, "[MACH-FAULT-LATCH] path=slow first_far=0x0000000000000010 "
					  "code1=0x0000000000000010 codes=32 env=- reason=truncated-codes\n") == 0);
	CHECK(strstr(buf, "SIGSEGV") == NULL);

	c = sigsegv_choose_fault_path(0x440098000053ull, 0xffffffff98000053ull, "fast", false);
	sigsegv_format_fault_path_receipt(buf, sizeof(buf), c, 0x440098000053ull, 0xffffffff98000053ull, "fast", 32);
	static const char refused[] = "[MACH-FAULT-LATCH] REFUSED env=fast: 32-bit exception codes";
	CHECK(strncmp(buf, refused, sizeof(refused) - 1) == 0);
	CHECK(strstr(buf, "\n[MACH-FAULT-LATCH] path=slow first_far=0x0000440098000053 "
					  "code1=0xffffffff98000053 codes=32 env=fast reason=env-fast-refused\n") != NULL);
	CHECK(strstr(buf, "SIGSEGV") == NULL);
}

#ifdef SIGSEGV_FAULT_PATH_LIVE
#include <sys/mman.h>
#include "sigsegv.h"

static volatile uintptr_t seen[8];
static volatile int nseen = 0;

static sigsegv_return_t record_and_skip(sigsegv_info_t *sip)
{
	uintptr_t a = (uintptr_t)sigsegv_get_fault_address(sip);
	if (nseen < 8)
		seen[nseen] = a;
	nseen++;
	return SIGSEGV_RETURN_SKIP_INSTRUCTION;
}

// One plain, non-writeback load per fault. SKIP_INSTRUCTION only advances the
// PC, so a compiler-chosen pre/post-index load ("ldrb w, [x, #imm]!") would lose
// its base-register writeback and misplace every later address the fixture
// computes (seen on the first run of this test at -O1).
static inline void fault_load(uintptr_t addr)
{
	uint32_t v;
	__asm__ __volatile__("ldrb %w0, [%1]" : "=r"(v) : "r"(addr) : "memory");
	(void)v;
}

static void live_checks()
{
	const size_t len = 0x10000;
	// Hint at the 68k-arena prefix; any placement works as long as it is above
	// 4 GiB so the 32-bit code[1] differs from the full address.
	void *hint = (void *)(uintptr_t)0x440000000000ull;
	char *page = (char *)mmap(hint, len, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
	CHECK(page != (char *)MAP_FAILED);
	if (page == (char *)MAP_FAILED)
		return;
	CHECK((uintptr_t)page >= 0x100000000ull);

	if (!sigsegv_install_handler(record_and_skip)) {
		fprintf(stderr, "FAIL sigsegv_install_handler\n");
		failures++;
		return;
	}

	const uintptr_t low = 0x10;
	const uintptr_t a1 = (uintptr_t)(page + 0x53);
	const uintptr_t a2 = (uintptr_t)(page + 0x1234);
	fault_load(low);	// first fault: FAR 0x10 == code[1]; upstream latched fast here
	fault_load(a1);
	fault_load(a2);

	CHECK(nseen == 3);
	CHECK(seen[0] == 0x10);
	CHECK(seen[1] == a1);
	CHECK(seen[2] == a2);
	fprintf(stderr, "live: seen %#lx %#lx %#lx (expected 0x10 %#lx %#lx)\n",
			(unsigned long)seen[0], (unsigned long)seen[1], (unsigned long)seen[2],
			(unsigned long)a1, (unsigned long)a2);
}
#endif

int main()
{
	pure_checks();
#ifdef SIGSEGV_FAULT_PATH_LIVE
	live_checks();
#endif
	if (failures) {
		fprintf(stderr, "%d check(s) failed\n", failures);
		return 1;
	}
	printf("all checks passed\n");
	return 0;
}
