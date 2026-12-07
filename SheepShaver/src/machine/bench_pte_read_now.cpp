/* Offline #1164 physical PTE reader microbench. Real GDM/MMIO source, synthetic RAM. */
#include "guest_data_mmu_live.hpp"
#include "../kpx_cpu/guest_data_mmu_live_platform.h"
#include "paged_mmu_live.h"

#include <mach/mach_time.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

using namespace newsheep::nkdr::internal;

namespace newsheep { namespace nkdr { namespace internal {
bool guest_data_mmu_live_capture_cpu_snapshot(GuestDataMmuCpuSnapshot *)
{
	return false; /* Not used by physical-only reader. */
}
}}}

static uint8_t ram[4096];
static uint8_t rom[4096];
static volatile uint32_t sink;

typedef bool (*reader_t)(uint32_t, uint32_t *);

static bool receipt_reader(uint32_t pa, uint32_t *value)
{
	GuestDataMmuBe32RamWordReceipt receipt;
	if (!guest_data_mmu_live_capture_be32_ram_word(pa, &receipt) ||
	    !guest_data_mmu_live_be32_ram_word_current(&receipt))
		return false;
	*value = receipt.value();
	return true;
}

static uint64_t measure(reader_t read, uint32_t pa, unsigned iterations)
{
	uint32_t value = 0;
	const uint64_t start = mach_absolute_time();
	for (unsigned i = 0; i < iterations; ++i) {
		if (!read(pa, &value))
			abort();
		sink ^= value;
	}
	return mach_absolute_time() - start;
}

int main()
{
	GuestDataMmuPhysicalGeometry geometry;
	geometry.ram[0] = GuestDataMmuPhysicalExtent(
		0x10000000u, sizeof(ram), reinterpret_cast<uintptr_t>(ram));
	geometry.ram_count = 1;
	geometry.rom = GuestDataMmuPhysicalExtent(
		0x50000000u, sizeof(rom), reinterpret_cast<uintptr_t>(rom));
	if (!guest_data_mmu_live_register_geometry(geometry))
		abort();
	ram[0] = 0x12; ram[1] = 0x34; ram[2] = 0x56; ram[3] = 0x78;
	uint32_t a = 0, b = 0;
	if (!receipt_reader(0x10000000u, &a) ||
	    !guest_data_mmu_live_read_be32_ram_word_now(0x10000000u, &b) ||
	    a != 0x12345678u || b != a)
		abort();
	const unsigned iterations = 200000;
	mach_timebase_info_data_t scale = {};
	mach_timebase_info(&scale);
	const double ns_per_tick = double(scale.numer) / double(scale.denom);
	for (unsigned trial = 0; trial < 5; ++trial) {
		const bool reverse = trial & 1u;
		uint64_t first = measure(reverse ? guest_data_mmu_live_read_be32_ram_word_now : receipt_reader,
		                         0x10000000u, iterations);
		uint64_t second = measure(reverse ? receipt_reader : guest_data_mmu_live_read_be32_ram_word_now,
		                          0x10000000u, iterations);
		const double old_ns = (reverse ? second : first) * ns_per_tick / iterations;
		const double new_ns = (reverse ? first : second) * ns_per_tick / iterations;
		fprintf(stderr, "[pte-read-cost] trial=%u order=%s receipt_ns=%.2f fused_ns=%.2f sink=%08x\n",
		        trial, reverse ? "fused-first" : "receipt-first", old_ns, new_ns, sink);
	}
}
