/* Real-source endpoint microbenchmark; synthetic geometry is not guest speed. */
#include "guest_data_mmu_live.hpp"
#include "../kpx_cpu/guest_data_mmu_live_platform.h"
#include <mach/mach_time.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

using namespace newsheep::nkdr::internal;
namespace newsheep { namespace nkdr { namespace internal {
bool guest_data_mmu_live_capture_cpu_snapshot(GuestDataMmuCpuSnapshot *)
{ return false; } /* Physical endpoint operations must not call this. */
}}}
static uint8_t ram[4096], rom[4096];
static volatile uint32_t sink;

int main()
{
    GuestDataMmuPhysicalGeometry geometry;
    geometry.ram[0] = GuestDataMmuPhysicalExtent(0x10000000u, sizeof(ram),
        reinterpret_cast<uintptr_t>(ram));
    geometry.ram_count = 1;
    geometry.rom = GuestDataMmuPhysicalExtent(0x50000000u, sizeof(rom),
        reinterpret_cast<uintptr_t>(rom));
    if (!guest_data_mmu_live_register_geometry(geometry)) abort();
    uint32_t expected[32];
    for (unsigned i = 0; i < 32; ++i) {
        expected[i] = 0x12345678u;
        for (unsigned byte = 0; byte < 4; ++byte)
            ram[i * 4 + byte] = rom[i * 4 + byte] =
                uint8_t(expected[i] >> (24 - byte * 8));
    }
    mach_timebase_info_data_t scale = {};
    mach_timebase_info(&scale);
    const unsigned iterations = 200000;
    for (unsigned trial = 0; trial < 5; ++trial) {
        for (unsigned arm = 0; arm < 4; ++arm) {
            const unsigned selected = (trial & 1u) ? 3u - arm : arm;
            const bool is_rom = (selected & 1u) != 0;
            const bool batch = selected >= 2u;
            const uint32_t pa = is_rom ? 0x50000000u : 0x10000000u;
            GuestDataMmuReadableMemorySpanReceipt receipt;
            if (guest_data_mmu_live_capture_readable_memory_span(pa,
                    batch ? 128u : 4u, &receipt) !=
                GuestDataMmuMemorySpanStatus::Resolved) abort();
            const uint64_t start = mach_absolute_time();
            for (unsigned i = 0; i < iterations; ++i) {
                if (batch) {
                    if (!guest_data_mmu_live_verify_readable_span_words(
                            &receipt, expected, 32)) abort();
                    sink ^= expected[31];
                } else {
                    uint32_t value = 0;
                    if (!guest_data_mmu_live_read_be32_memory_span(&receipt, &value) ||
                        value != expected[0] ||
                        !guest_data_mmu_live_readable_memory_span_current(&receipt))
                        abort();
                    sink ^= value;
                }
            }
            const double ns = double(mach_absolute_time() - start) *
                scale.numer / scale.denom / iterations;
            fprintf(stderr, "[endpoint-cost] trial=%u kind=%s words=%u completed=%u ns_per_operation=%.2f sink=%08x\n",
                trial, is_rom ? "rom" : "ram", batch ? 32u : 1u,
                iterations, ns, sink);
            /* Prove changed bytes are rejected by the batch API, independent
             * of successful loop completion and the timing denominator. */
            if (batch) {
                expected[31] ^= 1u;
                if (guest_data_mmu_live_verify_readable_span_words(&receipt, expected, 32))
                    abort();
                expected[31] ^= 1u;
            }
        }
    }
}
