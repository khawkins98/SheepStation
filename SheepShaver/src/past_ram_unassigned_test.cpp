// #2620: standalone vectors for past_ram_unassigned.h (the classifier behind
// NS_PAST_RAM_UNASSIGNED). Build/run: make -C SheepShaver past-ram-unassigned-test
// The live end-to-end check through the real handler is jit-test/run-past-ram-unassigned.sh.
#include "past_ram_unassigned.h"
#include <cstdio>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

static const uint64_t NATMEM = 0x400000000000ull;
static const uint64_t EMU = 0x440000000000ull;
static const uint32_t RAM_BASE = 0, RAM_SIZE = 0x10000000;            // 256 MiB, 9.2.2 lane
static const uint32_t ROM_BASE = 0x40800000, ROM_AREA = 0x500000;

static PastRamDecision run(uint32_t insn, uint64_t fault, uint64_t base, uint32_t ea,
                           bool jit = true, bool unmapped = true, bool vm_on = false)
{
	uint64_t x[31] = {0};
	// Decode fields of the forms below: rt=1, rn=10, rm=0.
	x[10] = base;
	x[0] = 0xffffffff00000000ull | ea;   // upper bits must be ignored (UXTW)
	x[1] = 0x1122334455667788ull;
	return past_ram_unassigned_classify(insn, fault, NATMEM, x, jit, unmapped, vm_on,
	                                    RAM_BASE, RAM_SIZE, ROM_BASE, ROM_AREA);
}

int main()
{
	const uint32_t LDRB = 0x38604941;   // ldrb w1,[x10,w0,uxtw]  -- the #2620 fault insn
	const uint32_t LDRH = 0x78604941;   // ldrh w1,[x10,w0,uxtw]
	const uint32_t STRW = 0xB8204941;   // str  w1,[x10,w0,uxtw]
	const uint32_t LDR_IMM = 0x39400141; // ldrb w1,[x10]  (not a JIT register-offset form)

	// The #2620 observation: ea 0xdedce9db on a 256 MiB guest, VM off -> claimed load, 1 byte.
	PastRamDecision d = run(LDRB, NATMEM + 0xdedce9dbull, NATMEM, 0xdedce9db);
	CHECK(d.verdict == PRU_CLAIM);
	CHECK(d.acc.is_load && d.acc.size_log2 == 0 && d.acc.rt == 1);
	CHECK(d.guest_ea == 0xdedce9db);

	d = run(LDRH, NATMEM + 0x9421ffd4ull, NATMEM, 0x9421ffd4);
	CHECK(d.verdict == PRU_CLAIM && d.acc.size_log2 == 1);
	d = run(STRW, NATMEM + 0x9421ffd4ull, NATMEM, 0x9421ffd4);
	CHECK(d.verdict == PRU_CLAIM && !d.acc.is_load && d.acc.size_log2 == 2);
	// First byte past RAM is past RAM.
	CHECK(run(LDRB, NATMEM + RAM_SIZE, NATMEM, RAM_SIZE).verdict == PRU_CLAIM);

	// Refusals, each naming the bound that keeps the fault fatal.
	CHECK(run(LDRB, NATMEM + 0xdedce9dbull, NATMEM, 0xdedce9db, false).verdict == PRU_NOT_JIT);
	CHECK(run(LDR_IMM, NATMEM + 0xdedce9dbull, NATMEM, 0xdedce9db).verdict == PRU_UNDECODED);
	// NATMEM_EMU (68k arena realm) is a different address space: never claimed.
	CHECK(run(LDRB, EMU + 0xdedce9dbull, EMU, 0xdedce9db).verdict == PRU_FOREIGN_BASE);
	// Fault address not equal to base + index (e.g. a straddle into the next page).
	CHECK(run(LDRB, NATMEM + 0xdedce9dcull, NATMEM, 0xdedce9db).verdict == PRU_FOREIGN_BASE);
	// Inside RAM: a protected RAM page has its own owner.
	CHECK(run(LDRB, NATMEM + 0x00411ffcull, NATMEM, 0x00411ffc).verdict == PRU_IN_RAM_OR_ROM);
	// Halfword straddling the RAM top overlaps RAM.
	CHECK(run(LDRH, NATMEM + RAM_SIZE - 1, NATMEM, RAM_SIZE - 1).verdict == PRU_IN_RAM_OR_ROM);
	CHECK(run(STRW, NATMEM + ROM_BASE + 0x10, NATMEM, ROM_BASE + 0x10).verdict == PRU_IN_RAM_OR_ROM);
	// Host page mapped (protection fault): not unbacked.
	CHECK(run(LDRB, NATMEM + 0xdedce9dbull, NATMEM, 0xdedce9db, true, false).verdict == PRU_HOST_MAPPED);
	// Guest VM on: translation unknown on this lane, stay fatal.
	CHECK(run(LDRB, NATMEM + 0xdedce9dbull, NATMEM, 0xdedce9db, true, true, true).verdict == PRU_VM_ON);

	// Switch parsing: default on, "0" is the rollback, junk is refused and keeps the default.
	bool refused = true;
	CHECK(past_ram_unassigned_enabled(nullptr, &refused) && !refused);
	CHECK(past_ram_unassigned_enabled("", &refused) && !refused);
	CHECK(past_ram_unassigned_enabled("1", &refused) && !refused);
	CHECK(!past_ram_unassigned_enabled("0", &refused) && !refused);
	CHECK(past_ram_unassigned_enabled("off", &refused) && refused);

	// Receipt rate limit: 1..8, then powers of two.
	CHECK(past_ram_should_report(1) && past_ram_should_report(8) && !past_ram_should_report(9));
	CHECK(past_ram_should_report(16) && !past_ram_should_report(17) && past_ram_should_report(1024));

	if (failures) { std::printf("past_ram_unassigned_test: %d FAIL\n", failures); return 1; }
	std::printf("past_ram_unassigned_test: PASS\n");
	return 0;
}
