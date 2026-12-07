/* Actual kernel allocation/helper tests. Each case starts in a fresh child;
 * there is no test root constructor, fake creator, or caller-success receipt. */
#include "fresh_placement_history.hpp"
#include "vm_alloc.h"
#include "rom_decode.hpp"
#include <vector>
#include <stdlib.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <sys/wait.h>
#include <unistd.h>
#include <assert.h>
#include <stdio.h>
#include <stdint.h>
namespace newsheep { namespace placement {
struct SyntheticLifecycle {
    static void begin() { history().begin_init(); }
    static void bind() { history().bind_rom(); }
    static void seal() { history().seal(); }
};
}}
using namespace newsheep::placement;
static const uintptr_t base = UINT64_C(0x480000000000);
static const uintptr_t alias = UINT64_C(0x480068000000);
static const size_t bytes = 0x1000000;
static void acquire() {
    assert(vm_init() == 0);
    assert(acquire_main_ram(0, (void *)base, bytes) == 0);
    assert(history().summary().roots == 1);
    *(volatile uint32_t *)base = 0x12345678;
    assert(*(volatile uint32_t *)base == 0x12345678);
}
static vm_prot_t protection(uintptr_t host) {
    mach_vm_address_t a = host; mach_vm_size_t size = 0;
    vm_region_basic_info_data_64_t info = {};
    mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64;
    mach_port_t object = MACH_PORT_NULL;
    assert(mach_vm_region(mach_task_self(), &a, &size, VM_REGION_BASIC_INFO_64,
        (vm_region_info_t)&info, &count, &object) == KERN_SUCCESS);
    if (object != MACH_PORT_NULL) mach_port_deallocate(mach_task_self(), object);
    assert(a <= host && host - a < size);
    return info.protection;
}
static void run(int which) {
    acquire();
    if (which == 0) {
        assert(protection(base) == (VM_PROT_READ | VM_PROT_WRITE));
        int stage = 0, error = 0;
        assert(map_arena((void *)(base + 0xf00000), (void *)alias, 0x100000, &stage, &error));
        assert(error == KERN_SUCCESS && stage == 3);
        assert(history().summary().roots == 2);
        assert(protection(base + 0xf00000) == (VM_PROT_READ | VM_PROT_WRITE));
        assert(protection(alias) == (VM_PROT_READ | VM_PROT_EXECUTE));
        *(volatile uint32_t *)(base + 0xf00000) = 0xabcdef01;
        assert(*(volatile uint32_t *)alias == 0xabcdef01);
        SyntheticLifecycle::begin();
        assert(history().summary().open && !history().summary().poisoned);
        history().before_replacement((void *)(base + bytes), 0x4000);
        assert(history().summary().open);
        SyntheticLifecycle::seal();
        assert(history().summary().sealed && !history().summary().open);
        SyntheticLifecycle::begin();
        assert(history().summary().poisoned && !history().summary().sealed);
    } else if (which == 1) {
        SyntheticLifecycle::begin();
        history().before_replacement((void *)(base + 0x100), 1);
        assert(history().summary().poisoned);
    } else if (which == 2) {
        int stage = 0, error = 0;
        // Establish every eligibility predicate before the real effects: one
        // fresh root, exact owned RW slice, disjoint nonoverflowing RX target.
        assert(!history().summary().poisoned && history().summary().roots == 1);
        assert(!history().summary().open);
        assert(UINT64_C(0xffff000000000000) <= UINTPTR_MAX - 0x100000);
        assert(UINT64_C(0xffff000000000000) > base + bytes);
        // RW replacement succeeds, impossible upper-address RX mapping fails.
        assert(!map_arena((void *)(base + 0xf00000), (void *)UINT64_C(0xffff000000000000),
            0x100000, &stage, &error));
        assert(stage == 3 && error != KERN_SUCCESS);
        assert(protection(base + 0xf00000) == (VM_PROT_READ | VM_PROT_WRITE));
        *(volatile uint32_t *)(base + 0xf00000) = 0x98765432;
        assert(*(volatile uint32_t *)(base + 0xf00000) == 0x98765432);
        assert(history().summary().poisoned && history().summary().roots == 1);
    } else if (which == 3) {
        assert(acquire_main_ram(0, (void *)base, bytes) < 0);
        assert(history().summary().poisoned);
    } else if (which == 4) {
        SyntheticLifecycle::begin(); SyntheticLifecycle::bind(); SyntheticLifecycle::bind();
        assert(history().summary().poisoned);
    } else if (which == 6) {
        int stage = 0, error = 0;
        assert(map_arena((void *)(base + 0xf00000), (void *)(base + 0x4000),
            0x100000, &stage, &error));
        assert(history().summary().poisoned && history().summary().roots == 1);
    } else {
        history().retire(); SyntheticLifecycle::begin();
        assert(history().summary().poisoned && !history().summary().open);
    }
}
static std::vector<uint8_t> read_file(const char *path) {
    FILE *f = fopen(path, "rb"); assert(f);
    assert(fseek(f, 0, SEEK_END) == 0); long n = ftell(f); assert(n > 0);
    rewind(f); std::vector<uint8_t> b((size_t)n);
    assert(fread(b.data(), 1, b.size(), f) == b.size()); fclose(f); return b;
}
struct Translation { int mode, calls; };
static uint8_t *actual_copy_destination(uint32_t guest, void *context) {
    Translation &t = *(Translation *)context;
    if (t.mode == 1 && ++t.calls == 2) return NULL;
    return (uint8_t *)(base + guest + (t.mode == 2 ? 0x4000 : 0));
}
static void placement_case(int which, const char *rom) {
    acquire();
    std::vector<uint8_t> container = read_file(rom), decoded(ROM_DECODE_SIZE);
    assert(decode_rom_image(container.data(), container.size(), decoded.data(), decoded.size(), NULL));
    assert(TrampolineLoaderBindRomIdentity(decoded.data(), decoded.size(), container.data(), container.size()));
    assert(TrampolineLoaderActiveRomIsExactV0228());
    if (which == 4 || which == 5) {
        int stage = 0, error = 0;
        assert(map_arena((void *)(base + 0xf00000), (void *)alias, 0x100000, &stage, &error));
    }
    SyntheticLifecycle::begin();
    TrampImage image = {};
    image.n_seg = 2;
    image.seg[0] = {0x2000, 0, 8, 0x8000, 6};
    image.seg[1] = {0x210000, 8, 8, 0x4000, 5};
    const uint8_t payload[16] = {1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16};
    Translation translation = {which == 1 ? 1 : which == 2 ? 2 : 0, 0};
    uint32_t top = bytes;
    if (which == 3) {
        // Actual adjacent allocation is deliberately NOT a credited main root.
        assert(vm_acquire_fixed((void *)(base + bytes), 0x4000) == 0);
        image.n_seg = 1;
        image.seg[0].vaddr = bytes - 0x4000;
        top += 0x4000;
    }
    if (which == 4 || which == 5) {
        image.n_seg = 1;
        image.seg[0].vaddr = which == 4 ? 0xf04000 : 0xefc000;
    }
    if (which == 6) SyntheticLifecycle::seal();
    char error[160] = {};
    const int rc = tramp_place_image(payload, sizeof(payload), &image,
        actual_copy_destination, &translation, top, error, sizeof(error));
    assert(rc == (which == 1 ? -1 : 0));
    HistoricalSpan span = {};
    if (which == 0 || which == 4 || which == 7) {
        assert(history().summary().segments == (unsigned)image.n_seg);
        for (int i = 0; i < image.n_seg; ++i) {
            assert(history().segment(i, span));
            assert(span.guest == image.seg[i].vaddr && span.size == image.seg[i].memsz);
            assert(span.elf_flags == image.seg[i].flags);
            assert(span.actual_host == base + span.guest);
            assert(span.allocation_id == (which == 4 ? 2u : 1u));
            assert(!memcmp((void *)span.actual_host, payload + image.seg[i].off, image.seg[i].filesz));
            for (uint32_t j = image.seg[i].filesz; j < span.size; ++j)
                assert(((uint8_t *)span.actual_host)[j] == 0);
        }
        if (which == 7) {
            assert(TrampolineLoaderBindRomIdentity(decoded.data(), decoded.size(), container.data(), container.size()));
            assert(history().summary().poisoned && !history().segment(0, span));
        } else {
            SyntheticLifecycle::seal();
            assert(history().summary().sealed && history().segment(0, span));
        }
    } else {
        assert(history().summary().segments == 0 && !history().segment(0, span));
        assert(history().summary().poisoned == (which != 6));
    }
}
int main(int argc, char **argv) {
    const bool placement = argc == 2;
    const int count = placement ? 8 : 7;
    for (int i = 0; i < count; ++i) {
        pid_t pid = fork(); assert(pid >= 0);
        if (!pid) { if (placement) placement_case(i, argv[1]); else run(i); _exit(0); }
        int status = 0; assert(waitpid(pid, &status, 0) == pid);
        assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    }
    printf("fresh-placement: %d %s cases PASS; lifecycle reducer events SYNTHETIC\n",
        count, placement ? "real-ROM admission/actual-copy" : "actual-kernel");
}
