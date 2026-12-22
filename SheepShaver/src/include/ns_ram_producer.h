#ifndef NS_RAM_PRODUCER_H
#define NS_RAM_PRODUCER_H

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static inline bool ns_ram_producer_coherent_pagemap_enabled(
    uint32_t ram_base,
    uint32_t ram_size,
    bool producer_only,
    bool (*requires_pagemap_fn)(uint32_t),
    bool (*allowed_for_fn)(uint32_t, uint32_t))
{
    const char *xlate = getenv("NS_M18_XLATE");
    return ram_base == 0 &&
           (requires_pagemap_fn(ram_size) ||
            (producer_only && allowed_for_fn(ram_base, ram_size))) &&
           xlate != NULL && strcmp(xlate, "1") == 0;
}

template <typename SetenvFn>
static inline void ns_ram_producer_require_interpreter_entry_impl(
    bool producer_requested,
    uint32_t rom_virt_planned,
    SetenvFn setenv_fn)
{
    if (!producer_requested)
        return;
    const uint32_t entry = rom_virt_planned + 0x310000u;
    char range[40];
    snprintf(range, sizeof range, "%08x-%08x", entry, entry + 0x10u);
    const char *existing = getenv("NS_JIT_INTERP_RANGE");
    if (existing && strcmp(existing, range) != 0) {
        fprintf(stderr, "[RAM-PRODUCER] REFUSED: conflicting interpreter range\n");
        exit(78);
    }
    if (setenv_fn("NS_JIT_INTERP_RANGE", range, 1) != 0) {
        fprintf(stderr, "[RAM-PRODUCER] REFUSED: cannot install mandatory interpreter range\n");
        exit(78);
    }
    fprintf(stderr, "[RAM-PRODUCER] mandatory interpreter entry=%08x range=%s\n", entry, range);
}

template <typename Read32Fn, typename MarkFn>
static inline void ns_ram_producer_capture_trampoline_hwinfo_impl(
    uint32_t block_pc,
    uint32_t r3_config_info,
    uint32_t r4_processor_info,
    uint32_t r5_system_info,
    uint32_t r9_hwinfo,
    bool producer_only,
    uint32_t ram_base,
    uint32_t ram_size,
    bool loader_ran,
    uint32_t rom_virt,
    bool exact_v0228,
    bool (*allowed_for_fn)(uint32_t, uint32_t),
    Read32Fn read32_fn,
    MarkFn mark_fn,
    uint32_t *out_hwinfo,
    uint32_t *out_processor_info)
{
    if ((*out_hwinfo && *out_processor_info && !producer_only) || !loader_ran)
        return;
    if (!rom_virt || block_pc != rom_virt + 0x310000u)
        return;
    if (producer_only) {
        auto in_ram = [ram_size](uint32_t address, uint32_t bytes) {
            return (address & 3u) == 0 && address != 0 &&
                   address < ram_size && bytes <= ram_size - address;
        };
        const bool valid = allowed_for_fn(ram_base, ram_size) &&
                exact_v0228 &&
                in_ram(r3_config_info, 0x364u) &&
                in_ram(r4_processor_info, 0x60u) &&
                in_ram(r5_system_info, 0x140u);
        fprintf(stderr, "[RAM-PRODUCER] ENTRY capacity=%08x pc=%08x r3=%08x r4=%08x r5=%08x r9=%08x bounds=%s\n",
                ram_size, block_pc, r3_config_info, r4_processor_info, r5_system_info,
                r9_hwinfo, valid ? "PASS" : "REFUSED");
        if (valid) {
            fprintf(stderr, "[RAM-PRODUCER] raw-entry relocation_delta=%08x page_size=%08x\n",
                    read32_fn(r3_config_info + 0x360u),
                    read32_fn(r4_processor_info + 0x10u));
            for (uint32_t off = 0; off < 0x140u; off += 16u)
                fprintf(stderr, "[RAM-PRODUCER] SYSINFO +%03x %08x %08x %08x %08x\n", off,
                        read32_fn(r5_system_info + off),
                        read32_fn(r5_system_info + off + 4u),
                        read32_fn(r5_system_info + off + 8u),
                        read32_fn(r5_system_info + off + 12u));
            for (unsigned slot = 0; slot < 26; ++slot) {
                const uint32_t bank = r5_system_info + 0x30u + slot * 8u;
                fprintf(stderr, "[RAM-PRODUCER] BANK slot=%u start=%08x size=%08x\n",
                        slot, read32_fn(bank), read32_fn(bank + 4u));
            }
        }
        fprintf(stderr, "[RAM-PRODUCER] STOP before first NK instruction; NOT a boot/support verdict\n");
        fflush(stderr);
        exit(78);
    }
    const bool hwinfo_valid =
            (r9_hwinfo & 3u) == 0 && r9_hwinfo <= ram_size &&
            ram_size - r9_hwinfo >= 0xc0u &&
            read32_fn(r9_hwinfo + 0x70u) == 0x486e666fu &&
            read32_fn(r9_hwinfo + 0x00u) == rom_virt &&
            read32_fn(r9_hwinfo + 0x04u) != 0 &&
            read32_fn(r9_hwinfo + 0x08u) != 0;
    if (!hwinfo_valid) {
        fprintf(stderr, "[TRAMP-HWINFO] REFUSED r9=%08x at NK entry %08x: "
                "record is out of RAM or fails Hnfo/ROM/pointer validation\n",
                r9_hwinfo, block_pc);
        fflush(stderr);
    } else {
        *out_hwinfo = r9_hwinfo;
        fprintf(stderr, "[TRAMP-HWINFO] captured producer r9=%08x at NK entry %08x: "
                "MacROM=%08x DeviceTreeBase=%08x UniversalInfoTableBase=%08x\n",
                r9_hwinfo, block_pc, read32_fn(r9_hwinfo),
                read32_fn(r9_hwinfo + 0x04u),
                read32_fn(r9_hwinfo + 0x08u));
        fflush(stderr);
        mark_fn("trampoline_entry");
    }
    const uint32_t processor_version =
            ((r4_processor_info & 3u) == 0 && r4_processor_info <= ram_size &&
             ram_size - r4_processor_info >= 0x60u)
                ? read32_fn(r4_processor_info + 0x00u) : 0;
    const uint32_t page_size = processor_version
                ? read32_fn(r4_processor_info + 0x10u) : 0;
    if (!processor_version || page_size < 0x1000u || page_size > 0x10000u ||
        (page_size & (page_size - 1u)) != 0) {
        fprintf(stderr, "[TRAMP-PROCINFO] REFUSED r4=%08x at NK entry %08x: "
                "record is out of RAM or fails PVR/page-size validation "
                "(pvr=%08x page=%08x)\n",
                r4_processor_info, block_pc, processor_version, page_size);
        fflush(stderr);
    } else {
        *out_processor_info = r4_processor_info;
        fprintf(stderr, "[TRAMP-PROCINFO] captured producer r4=%08x at NK entry %08x: "
                "PVR=%08x PageSize=%08x\n",
                r4_processor_info, block_pc, processor_version, page_size);
        fflush(stderr);
    }
}

#endif
