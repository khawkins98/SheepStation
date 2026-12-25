/* #2379 exploratory characterization, not a safe VM-on driver qualification.
 * Compile the COMPLETE production disk.cpp, including Prime wrapper/census.
 * Replace only CPU memory access and host I/O with a bounded fixture. This makes
 * premature accesses observable without crashing a real guest or touching media.
 * Known-gap assertions below must be retired/replaced when #1621 S3 repairs them;
 * their passing does not make the observed behavior an acceptance contract.
 */
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <sys/types.h>
#include <vector>

#define SYSDEPS_H
#define CPU_EMULATION_H
#define SHEEPSHAVER 1
typedef uint8_t uint8;
typedef uint16_t uint16;
typedef uint32_t uint32;
typedef uint64_t uint64;
typedef int8_t int8;
typedef int16_t int16;
typedef int32_t int32;
typedef int64_t int64;
typedef uintptr_t uintptr;
#ifndef __linux__
typedef int64_t loff_t;
#endif

static uint8 memory[0x20000];
static const uint32 pb = 0x1000, dce = 0x2000, status = 0x3000;
static const uint32 buffer = 0x4000, logical_buffer = 0x10004000;
static const uint32 in_ram_logical_buffer = 0x6000;
static uint32 inaccessible_begin, inaccessible_end;
static unsigned backend_calls, span_calls, vref_reads, field_writes;
static bool span_refused, buffer_readonly;
static std::vector<const char *> events;
static void *backend_pointer;
static uint8 backend_source_first;

static void check_access(uint32 addr, unsigned n, bool write)
{
    if (uint64(addr) + n > sizeof(memory) ||
        (addr < inaccessible_end && uint64(addr) + n > inaccessible_begin)) {
        events.push_back(write ? "unsafe-write" : "unsafe-read");
        throw std::runtime_error(write ? "unsafe-write" : "unsafe-read");
    }
    if (write) {
        events.push_back("field-write");
        ++field_writes; // count stores; this is not a permissions verdict
    }
}
static uint32 ReadMacInt8(uint32 addr)
{
    check_access(addr, 1, false);
    return memory[addr];
}
static uint32 ReadMacInt16(uint32 addr)
{
    check_access(addr, 2, false);
    if (addr == pb + 22) ++vref_reads;
    return (memory[addr] << 8) | memory[addr + 1];
}
static uint32 ReadMacInt32(uint32 addr)
{
    check_access(addr, 4, false);
    return (uint32(memory[addr]) << 24) | (uint32(memory[addr + 1]) << 16) |
           (memory[addr + 2] << 8) | memory[addr + 3];
}
static void WriteMacInt8(uint32 addr, uint32 value)
{
    check_access(addr, 1, true);
    memory[addr] = value;
}
static void WriteMacInt16(uint32 addr, uint32 value)
{
    check_access(addr, 2, true);
    memory[addr] = value >> 8; memory[addr + 1] = value;
}
static void WriteMacInt32(uint32 addr, uint32 value)
{
    check_access(addr, 4, true);
    for (unsigned i = 0; i < 4; ++i) memory[addr + i] = value >> (24 - 8 * i);
}
static uint8 *Mac2HostAddr(uint32 addr)
{
    check_access(addr, 1, false);
    return memory + addr;
}
static void Host2Mac_memcpy(uint32 addr, const void *src, size_t n)
{
    check_access(addr, n, true); memcpy(memory + addr, src, n);
}
/* #2847 B-prime: disk.cpp's XLATE span-staging path reads the guest buffer with this; the
 * staging hook is never installed here, so it is compiled, not exercised. */
[[maybe_unused]] static void Mac2Host_memcpy(void *dst, uint32 src, size_t n)
{
    check_access(src, n, false); memcpy(dst, memory + src, n);
}
static void Mac2Mac_memcpy(uint32 dst, uint32 src, size_t n)
{
    check_access(dst, n, true); check_access(src, n, false);
    memmove(memory + dst, memory + src, n);
}
static void Mac_memset(uint32 dst, int value, size_t n)
{
    check_access(dst, n, true); memset(memory + dst, value, n);
}
uint32 RAMBase = 0, RAMSize = sizeof(memory);
struct M68kRegisters;
void Execute68kTrap(uint16, M68kRegisters *);

// Fixture excludes production debug logging, which is not part of this contract.
#define DEBUG_H
#define D(x)
// Include the real implementation; no extracted copies or regex transcriptions.
#include "../../disk.cpp"

int ns_m18_hle_guest_buffer_xlate_on(void) { return 1; }
uint8_t *ns_hle_guest_span(int site, uint32_t addr, uint32_t len)
{
    assert(site == NS_HLE_SITE_DISK_PRIME_BUF);
    events.push_back("resolve-buffer");
    ++span_calls;
    if (span_refused || uint64(addr) + len > 0x100000000ULL)
        return NULL;
    // Model the existing contiguous helper's no-permission contract. Do not
    // infer permission from this answer: buffer_readonly is deliberately ignored.
    const uint32 mapped = addr == logical_buffer || addr == in_ram_logical_buffer
        ? buffer : addr;
    if (uint64(mapped) + len > sizeof(memory)) return NULL;
    return memory + mapped;
}
int ns_hle_guest_fields_ok_access(int site, uint32_t addr, uint32_t len, int /*access*/)
{
    assert(site == NS_HLE_SITE_DISK_PRIME_BUF);
    if (span_refused || uint64(addr) + len > 0x100000000ULL)
        return 0;
    const uint32 mapped = addr == logical_buffer || addr == in_ram_logical_buffer
        ? buffer : addr;
    return (uint64(mapped) + len <= sizeof(memory)) ? 1 : 0;
}
static loff_t image_bytes = -1;
static uint8 apm[66][512];
static loff_t backend_offset;
loff_t SysGetFileSize(void *) { return image_bytes; }
size_t Sys_read(void *, void *out, loff_t offset, size_t len)
{
    if (image_bytes >= 0) {
        if (len != 512 || offset < 0 || offset >= image_bytes || offset >= loff_t(sizeof(apm))) return 0;
        memcpy(out, apm[offset / 512], len);
        return len;
    }
    events.push_back("backend-read"); ++backend_calls; backend_pointer = out;
    memset(out, 0xa5, len);
    return len;
}
size_t Sys_write(void *, void *in, loff_t offset, size_t len)
{
    backend_offset = offset;
    events.push_back("backend-write"); ++backend_calls; backend_pointer = in;
    if (len) backend_source_first = static_cast<const uint8 *>(in)[0];
    return len;
}

static unsigned cases;
static void reset(bool read = true, uint32 addr = buffer, uint32 length = 512)
{
    memset(memory, 0x5a, sizeof(memory));
    inaccessible_begin = inaccessible_end = 0;
    backend_calls = span_calls = vref_reads = field_writes = 0;
    backend_pointer = NULL; span_refused = buffer_readonly = false;
    backend_source_first = 0;
    disk_census_armed = false; drives.clear();
    disk_drive_info drive(reinterpret_cast<void *>(1), false);
    drive.io_bytes = 4096; drive.num = 7; drive.status = status; drives.push_back(drive);
    WriteMacInt8(status + dsDiskInPlace, 8);
    WriteMacInt16(pb + ioVRefNum, 7);
    WriteMacInt16(pb + ioTrap, read ? aRdCmd : aWrCmd);
    WriteMacInt16(pb + ioPosMode, 0);
    WriteMacInt32(pb + ioBuffer, addr);
    WriteMacInt32(pb + ioReqCount, length);
    WriteMacInt32(pb + ioActCount, 0x12345678);
    WriteMacInt32(dce + dCtlPosition, 0);
    field_writes = vref_reads = 0; events.clear();
}
static void case_done(const char *kind, const char *name)
{
    ++cases; printf("DISK-BOUNDARY %s: %s\n", kind, name);
}
static void expect_unsafe_access(uint32 begin, uint32 end, unsigned prior_writes,
                                 const char *name)
{
    inaccessible_begin = begin; inaccessible_end = end;
    bool threw = false;
    try { (void)DiskPrime(pb, dce); }
    catch (const std::runtime_error &) { threw = true; }
    assert(threw && span_calls == 0 && backend_calls == 0);
    assert(field_writes == prior_writes);
    case_done("KNOWN-GAP", name);
}

static void entry(unsigned index, uint32 count, uint32 first, uint32 blocks, const char *type)
{
    auto put = [=](unsigned off, uint32 value) {
        for (unsigned i = 0; i < 4; ++i)
            apm[index][off+i] = value >> (24 - 8*i);
    };
    memcpy(apm[index], "PM", 2);
    put(4, count); put(8, first); put(12, blocks);
    strcpy(reinterpret_cast<char *>(apm[index] + 48), type);
}

static void check_extent(loff_t bytes, uint64 position, bool allowed, loff_t expected_offset = 0)
{
    reset(false);
    image_bytes = bytes;
    find_hfs_partition(drives[0]);
    image_bytes = -1;
    WriteMacInt16(pb + ioPosMode, 0x100);
    WriteMacInt32(pb + ioWPosOffset, position >> 32);
    WriteMacInt32(pb + ioWPosOffset + 4, uint32(position));
    if (allowed) {
        assert(DiskPrime(pb, dce) == noErr && backend_calls == 1);
        assert(backend_offset == expected_offset && ReadMacInt32(pb + ioActCount) == 512);
    } else {
        assert(DiskPrime(pb, dce) == paramErr && backend_calls == 0 && span_calls == 0);
        assert(ReadMacInt32(pb + ioActCount) == 0 && ReadMacInt32(dce + dCtlPosition) == 0);
    }
}

int main()
{
    const loff_t two_tib = loff_t(1) << 41;
    check_extent(two_tib, two_tib - 512, true, two_tib - 512);
    check_extent(two_tib, two_tib, false);
    check_extent(two_tib, UINT64_MAX - 511, false);
    check_extent(0, 0, false);
    reset(true, buffer, 1024);
    WriteMacInt32(dce + dCtlPosition, 3584);
    assert(DiskPrime(pb, dce) == paramErr && !backend_calls && !span_calls);
    case_done("CONTROL", "flat size survives block count wrap and rejects overrun before I/O");

    entry(1, 3, 110, 10, "Apple_HFSX");
    entry(2, 3, 100, 2, "Apple_HFS");
    entry(3, 3, 105, 5, "Apple_HFS");
    check_extent(120*512, 4*512, true, 104*512);
    check_extent(120*512, 5*512, false);
    entry(3, 3, 1, 3, "Apple_partition_map");
    check_extent(120*512, 10*512, false);
    check_extent(101*512, 512, false);
    check_extent(99*512, 0, false);
    case_done("CONTROL", "understated APM extends only to nearest neighbour or backing end");

    for (unsigned i = 1; i < 65; ++i)
        entry(i, 65, i, 1, "Apple_Free");
    entry(2, 65, 100, 2, "Apple_HFS");
    check_extent(120*512, 2*512, false); // missing record
    entry(65, 65, 104, 8, "Apple_HFS");
    check_extent(120*512, 3*512, true, 103*512);
    check_extent(120*512, 4*512, false);
    case_done("CONTROL", "later APM record beyond HFS search and incomplete map fallback");

    reset();
    assert(DiskPrime(pb, dce) == noErr && backend_calls == 1 && span_calls == 1);
    assert(ReadMacInt32(pb + ioActCount) == 512);
    assert(ReadMacInt32(dce + dCtlPosition) == 512 && memory[buffer] == 0xa5);
    case_done("CONTROL", "identity read reaches real Prime and result publication");

    reset(true, logical_buffer);
    assert(DiskPrime(pb, dce) == noErr && backend_pointer == memory + buffer);
    assert(memory[buffer] == 0xa5 && memory[buffer + 512] == 0x5a);
    case_done("CONTROL", "above-RAM nonidentity buffer uses resolved backing");

    reset(true, in_ram_logical_buffer);
    assert(DiskPrime(pb, dce) == noErr && backend_pointer == memory + buffer);
    assert(memory[buffer] == 0xa5 && memory[in_ram_logical_buffer] == 0x5a);
    case_done("CONTROL", "in-RAM nonidentity buffer leaves flat decoy unchanged");

    reset(); expect_unsafe_access(pb, pb + SIZEOF_IOParam, 0,
        "wrapper accesses unavailable PB before buffer resolver");
    reset(); expect_unsafe_access(dce, dce + 64, 1,
        "unavailable DCE is read after ioActCount was cleared");
    reset(); expect_unsafe_access(status, status + SIZEOF_DrvSts, 1,
        "retained drive status is read before buffer resolver");

    reset(true, buffer + 0xf00, 1024); span_refused = true;
    assert(DiskPrime(pb, dce) == paramErr && backend_calls == 0);
    assert(span_calls == 1 && memory[buffer + 0xf00] == 0x5a);
    assert(ReadMacInt32(pb + ioActCount) == 0 && field_writes == 1);
    case_done("KNOWN-GAP", "injected whole-span refusal prevents I/O after an early PB write");

    reset(true, 0xffffff00, 512);
    assert(DiskPrime(pb, dce) == paramErr && backend_calls == 0 && span_calls == 0);
    assert(ReadMacInt32(pb + ioActCount) == 0 && field_writes == 1);
    case_done("KNOWN-GAP", "overflow refusal still follows early result write");

    reset(); buffer_readonly = true;
    assert(DiskPrime(pb, dce) == noErr && backend_calls == 1 && memory[buffer] == 0xa5);
    case_done("KNOWN-GAP", "directionless caller accepts permission-blind fixture destination");
    reset(false); buffer_readonly = true;
    assert(DiskPrime(pb, dce) == noErr && backend_calls == 1 && memory[buffer] == 0x5a);
    assert(backend_source_first == 0x5a);
    case_done("CONTROL", "readonly source is valid for disk write");

    reset(); disk_census_armed = true;
    assert(DiskPrime(pb, dce) == noErr && vref_reads == 2);
    case_done("KNOWN-GAP", "armed census rereads guest PB after completed I/O");

    reset(true, buffer, 0);
    assert(DiskPrime(pb, dce) == noErr && span_calls == 0 && backend_calls == 1);
    assert(ReadMacInt32(dce + dCtlPosition) == 0 && memory[buffer] == 0x5a);
    case_done("CONTROL", "zero-length request preserves existing no-copy behavior");

    printf("DISK-BOUNDARY characterization: %u cases PASS; VM-on safety UNMEASURED\n", cases);
}
