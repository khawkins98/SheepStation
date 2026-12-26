#ifdef NDEBUG
#error "Session tests require assertions"
#endif
#include "../../src/include/unclassic_bridge.h"
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <sys/mman.h>
#include <unordered_map>
#include <vector>

namespace {

struct MockGuestMemory {
    static constexpr uint32_t kPageSize = 0x1000u;
    static constexpr uint32_t kRamBase = 0x00000000u;
    static constexpr uint32_t kRamSize = 0x10000000u;
    static constexpr uint32_t kRomBase = 0x50000000u;
    static constexpr uint32_t kRomSize = 0x00500000u;
    static constexpr uint32_t kSheepMemBase = 0x51000000u;
    static constexpr uint32_t kSheepMemSize = 0x00100000u;
    static constexpr uint32_t kKernelDataAddr = 0x1fdfe000u;
    static constexpr uint32_t kKernelDataBase = 0x68ffe000u;
    static constexpr uint32_t kKernelData2Base = 0x5fffe000u;
    static constexpr uint32_t kKernelAreaSize = 0x2000u;
    static constexpr uint32_t kMmioInteriorBase = 0x02000400u;
    static constexpr uint32_t kMmioInteriorSize = 0x00000100u;

    uint8_t *ram_host = nullptr;
    std::vector<uint8_t> ram_mapped;
    std::map<uint32_t, std::vector<uint8_t>> extra_pages;
    std::unordered_map<uint32_t, uint32_t> va_to_pa;
    std::vector<uint32_t> mmio_pages;
    uint32_t next_phys_alloc = 0x04000000u;
    bool inject_flat_no_mmu = false;
    bool flip_second_resolution = false;
    int resolution_calls = 0;
    int last_access_seen = 0;

    MockGuestMemory() : ram_mapped(kRamSize / kPageSize, 0) {
        void *m = mmap(nullptr, kRamSize, PROT_READ | PROT_WRITE,
                       MAP_ANON | MAP_PRIVATE, -1, 0);
        assert(m != MAP_FAILED);
        ram_host = static_cast<uint8_t *>(m);
    }

    ~MockGuestMemory() {
        if (ram_host) munmap(ram_host, kRamSize);
    }

    uint8_t *physPagePtr(uint32_t pa_page) {
        if (pa_page < kRamSize) {
            if (!ram_mapped[pa_page >> 12]) return nullptr;
            return ram_host + pa_page;
        }
        auto it = extra_pages.find(pa_page);
        if (it == extra_pages.end()) return nullptr;
        return it->second.data();
    }

    const uint8_t *physPagePtr(uint32_t pa_page) const {
        if (pa_page < kRamSize) {
            if (!ram_mapped[pa_page >> 12]) return nullptr;
            return ram_host + pa_page;
        }
        auto it = extra_pages.find(pa_page);
        if (it == extra_pages.end()) return nullptr;
        return it->second.data();
    }

    void mapPhysPage(uint32_t p, uint8_t fill) {
        if (p < kRamSize) {
            const uint32_t idx = p >> 12;
            if (!ram_mapped[idx]) {
                ram_mapped[idx] = 1;
                memset(ram_host + p, fill, kPageSize);
            }
        } else if (extra_pages.find(p) == extra_pages.end()) {
            extra_pages[p] = std::vector<uint8_t>(kPageSize, fill);
        }
    }

    void mapDirectPhys(uint32_t pa, uint32_t len, uint8_t fill = 0x5Au) {
        uint32_t p = pa & ~(kPageSize - 1u);
        const uint64_t end = uint64_t(pa) + len;
        while (p < end) {
            mapPhysPage(p, fill);
            if (uint64_t(p) + kPageSize > 0xffffffffULL) break;
            p += kPageSize;
        }
    }

    void mapRange(uint32_t base, uint32_t len, uint8_t fill = 0x5Au) {
        uint32_t p = base & ~(kPageSize - 1u);
        const uint64_t end = uint64_t(base) + len;
        while (p < end) {
            if (p < kRamSize) {
                mapPhysPage(p, fill);
            } else if (va_to_pa.find(p) == va_to_pa.end()) {
                // Deliberately skip physical pages (+0x3000) so consecutive VA pages
                // sit on physically discontiguous RAM frames!
                const uint32_t pa = next_phys_alloc;
                next_phys_alloc += kPageSize * 3u;
                assert(pa + kPageSize <= kRamSize);
                mapPhysPage(pa, fill);
                va_to_pa[p] = pa;
            }
            if (uint64_t(p) + kPageSize > 0xffffffffULL) break;
            p += kPageSize;
        }
    }

    void mapAlias(uint32_t va_page, uint32_t pa_page) {
        va_to_pa[va_page & ~(kPageSize - 1u)] = pa_page & ~(kPageSize - 1u);
    }

    void unmapPage(uint32_t page_addr) {
        const uint32_t p = page_addr & ~(kPageSize - 1u);
        va_to_pa.erase(p);
        if (p < kRamSize) ram_mapped[p >> 12] = 0;
        extra_pages.erase(p);
    }

    uint32_t resolvePa(uint32_t va_page) const {
        auto it = va_to_pa.find(va_page);
        if (it != va_to_pa.end()) return it->second;
        return va_page;
    }

    void writeGuest(uint32_t addr, const void *src, uint32_t len) {
        const auto *p = static_cast<const uint8_t *>(src);
        uint32_t cur = addr, rem = len;
        while (rem > 0) {
            const uint32_t page = cur & ~(kPageSize - 1u);
            const uint32_t off = cur & (kPageSize - 1u);
            const uint32_t chunk = std::min(rem, kPageSize - off);
            uint8_t *pg = physPagePtr(resolvePa(page));
            assert(pg != nullptr);
            memcpy(pg + off, p, chunk);
            cur += chunk;
            p += chunk;
            rem -= chunk;
        }
    }

    std::vector<uint8_t> readGuest(uint32_t addr, uint32_t len) const {
        std::vector<uint8_t> out(len);
        uint32_t cur = addr, rem = len, dst_off = 0;
        while (rem > 0) {
            const uint32_t page = cur & ~(kPageSize - 1u);
            const uint32_t off = cur & (kPageSize - 1u);
            const uint32_t chunk = std::min(rem, kPageSize - off);
            const uint8_t *pg = physPagePtr(resolvePa(page));
            assert(pg != nullptr);
            memcpy(out.data() + dst_off, pg + off, chunk);
            cur += chunk;
            dst_off += chunk;
            rem -= chunk;
        }
        return out;
    }

    void assertFill(uint32_t pa_page, uint8_t expected) const {
        const uint8_t *pg = physPagePtr(pa_page);
        assert(pg != nullptr);
        for (uint32_t i = 0; i < kPageSize; ++i) assert(pg[i] == expected);
    }

    void assertCanariesIntact() const {
        assertFill(0x00000000u, 0xA5u);
        assertFill(0x00001000u, 0xA6u);
        assertFill(kRomBase, 0xB5u);
        assertFill(kSheepMemBase, 0xC5u);
        assertFill(kKernelDataAddr, 0xD5u);
        assertFill(kKernelDataBase, 0xD6u);
        assertFill(kKernelData2Base, 0xD7u);
        assertFill(0x20000000u, 0xE5u);
        assertFill(0x02000000u, 0xE6u);
    }
};

static MockGuestMemory *g_mem = nullptr;

static uint8_t *mockAccessEx(uint32_t addr, uint32_t len, int access,
                             int *out_reason, uint32_t *out_pa, int *out_arch) {
    if (out_reason) *out_reason = 0;
    if (out_pa) *out_pa = 0;
    if (out_arch) *out_arch = -1;
    if (!g_mem || len == 0 || uint64_t(addr) + len > 0x100000000ULL) return nullptr;
    g_mem->last_access_seen = access;
    ++g_mem->resolution_calls;
    if (g_mem->inject_flat_no_mmu) {
        if (out_reason) *out_reason = 10;
        return reinterpret_cast<uint8_t *>(uintptr_t(1));
    }
    if (g_mem->flip_second_resolution && g_mem->resolution_calls >= 2) {
        if (out_reason) *out_reason = 10;
        return reinterpret_cast<uint8_t *>(uintptr_t(1));
    }
    const uint32_t page = addr & ~(MockGuestMemory::kPageSize - 1u);
    const uint32_t off = addr & (MockGuestMemory::kPageSize - 1u);
    if (off + len > MockGuestMemory::kPageSize) return nullptr;
    if (page < MockGuestMemory::kRamSize) {
        auto vt = g_mem->va_to_pa.find(page);
        const uint32_t pa = (vt != g_mem->va_to_pa.end()) ? vt->second : page;
        uint8_t *pg = g_mem->physPagePtr(pa);
        if (!pg) return nullptr;
        if (out_reason) *out_reason = 0;
        return pg + off;
    }
    auto vt = g_mem->va_to_pa.find(page);
    if (vt == g_mem->va_to_pa.end()) return nullptr;
    uint8_t *pg = g_mem->physPagePtr(vt->second);
    if (!pg) return nullptr;
    if (out_reason) *out_reason = 1;
    if (out_pa) *out_pa = vt->second + off;
    return pg + off;
}

static bool mockIsMmio(uint32_t addr) {
    if (!g_mem) return false;
    const uint32_t page = addr & ~(MockGuestMemory::kPageSize - 1u);
    if (std::find(g_mem->mmio_pages.begin(), g_mem->mmio_pages.end(), page) !=
        g_mem->mmio_pages.end()) {
        return true;
    }
    return addr >= MockGuestMemory::kMmioInteriorBase &&
           addr < MockGuestMemory::kMmioInteriorBase + MockGuestMemory::kMmioInteriorSize;
}

static bool mockMmioIntersects(uint32_t addr, uint32_t len) {
    if (!g_mem || len == 0) return false;
    const uint64_t s0 = addr;
    const uint64_t s1 = s0 + len;
    if (s0 < uint64_t(MockGuestMemory::kMmioInteriorBase) + MockGuestMemory::kMmioInteriorSize &&
        uint64_t(MockGuestMemory::kMmioInteriorBase) < s1) {
        return true;
    }
    for (uint32_t mp : g_mem->mmio_pages) {
        if (s0 < uint64_t(mp) + MockGuestMemory::kPageSize && uint64_t(mp) < s1) {
            return true;
        }
    }
    return false;
}

static uint32_t mockRamBase() { return MockGuestMemory::kRamBase; }
static uint32_t mockRamSize() { return MockGuestMemory::kRamSize; }
static uintptr_t mockRamHostBase() { return g_mem ? reinterpret_cast<uintptr_t>(g_mem->ram_host) : 0; }
static uint32_t mockRomBase() { return MockGuestMemory::kRomBase; }
static uint32_t mockSheepMemBase() { return MockGuestMemory::kSheepMemBase; }
static uint32_t mockSheepMemSize() { return MockGuestMemory::kSheepMemSize; }
static uint32_t mockKernelDataAddr() { return MockGuestMemory::kKernelDataAddr; }

static Uc3GuestMemOps mockMemOps() {
    Uc3GuestMemOps ops{};
    ops.access_ex = mockAccessEx;
    ops.is_mmio = mockIsMmio;
    ops.mmio_intersects = mockMmioIntersects;
    ops.ram_base = mockRamBase;
    ops.ram_size = mockRamSize;
    ops.ram_host_base = mockRamHostBase;
    ops.rom_base = mockRomBase;
    ops.rom_size = MockGuestMemory::kRomSize;
    ops.sheepmem_base = mockSheepMemBase;
    ops.sheepmem_size = mockSheepMemSize;
    ops.kernel_data_addr = mockKernelDataAddr;
    ops.kernel_data_base = MockGuestMemory::kKernelDataBase;
    ops.kernel_data2_base = MockGuestMemory::kKernelData2Base;
    ops.kernel_area_size = MockGuestMemory::kKernelAreaSize;
    ops.access_read = 1;
    ops.access_write = 2;
    ops.reason_served_host_region = 0;
    ops.reason_served_translated = 1;
    ops.reason_served_flat_no_mmu = 10;
    return ops;
}

static std::vector<uint8_t> buildReq(uint8_t op, uint16_t flags,
                                     uint32_t session_id, uint32_t generation,
                                     uint32_t grant, const std::vector<uint8_t> &payload) {
    std::vector<uint8_t> pkt(UC3_HDR_LEN + payload.size());
    memcpy(pkt.data(), UC3_MAGIC, UC3_MAGIC_LEN);
    pkt[12] = UC3_ABI_VERSION;
    pkt[13] = op;
    uc3_put_be16(pkt.data() + 14, flags);
    uc3_put_be32(pkt.data() + 16, session_id);
    uc3_put_be32(pkt.data() + 20, generation);
    uc3_put_be32(pkt.data() + 24, grant);
    if (!payload.empty())
        memcpy(pkt.data() + UC3_HDR_LEN, payload.data(), payload.size());
    return pkt;
}

static std::vector<uint8_t> buildOpenPayload(uint32_t buf_addr, uint32_t buf_len,
                                             uint16_t w, uint16_t h, uint16_t rb,
                                             uint8_t depth, const char *app_id) {
    const uint8_t app_len = uint8_t(strlen(app_id));
    std::vector<uint8_t> p(16 + app_len);
    uc3_put_be32(p.data() + 0, buf_addr);
    uc3_put_be32(p.data() + 4, buf_len);
    uc3_put_be16(p.data() + 8, w);
    uc3_put_be16(p.data() + 10, h);
    uc3_put_be16(p.data() + 12, rb);
    p[14] = depth;
    p[15] = app_len;
    memcpy(p.data() + 16, app_id, app_len);
    return p;
}

static std::vector<uint8_t> buildHostPacket(uint16_t type, uint16_t flags,
                                            const std::vector<uint8_t> &payload) {
    std::vector<uint8_t> pkt(UC3_HOST_HDR_LEN + payload.size());
    uc3_put_be16(pkt.data() + 0, type);
    uc3_put_be16(pkt.data() + 2, flags);
    uc3_put_be32(pkt.data() + 4, uint32_t(payload.size()));
    if (!payload.empty())
        memcpy(pkt.data() + UC3_HOST_HDR_LEN, payload.data(), payload.size());
    return pkt;
}

struct HostPkt {
    uint16_t type = 0;
    uint16_t flags = 0;
    std::vector<uint8_t> payload;
};

static HostPkt recvHostPacket(int fd) {
    uint8_t hdr[UC3_HOST_HDR_LEN];
    ssize_t n = recv(fd, hdr, sizeof hdr, MSG_WAITALL);
    assert(n == ssize_t(sizeof hdr));
    HostPkt pkt;
    pkt.type = uc3_get_be16(hdr + 0);
    pkt.flags = uc3_get_be16(hdr + 2);
    const uint32_t len = uc3_get_be32(hdr + 4);
    pkt.payload.resize(len);
    if (len > 0) {
        n = recv(fd, pkt.payload.data(), len, MSG_WAITALL);
        assert(n == ssize_t(len));
    }
    return pkt;
}

static int makeListener(const char *dir, const char *name) {
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    snprintf(a.sun_path, sizeof a.sun_path, "%s/%s", dir, name);
    unlink(a.sun_path);
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    assert(fd >= 0);
    assert(bind(fd, reinterpret_cast<const sockaddr *>(&a), sizeof a) == 0);
    assert(listen(fd, 64) == 0);
    return fd;
}

static uint32_t callBridge(UnclassicBridge &b, const std::vector<uint8_t> &req, uint32_t (&regs)[8]) {
    assert(b.dispatch(reinterpret_cast<const char *>(req.data()), req.size(), regs));
    return regs[0];
}

} // namespace

int main() {
    alarm(60);
    MockGuestMemory mem;
    g_mem = &mem;

    char dir[] = "/tmp/uc3-test-XXXXXX";
    assert(mkdtemp(dir));

    unsetenv("NS_UNCLASSIC_SOCKET");
    unsetenv("NS_UNCLASSIC_DIR");
    unsetenv("NS_UNCLASSIC_PAIR");

    UnclassicBridge b;
    b.set_mem_ops(mockMemOps());
    uint32_t regs[8] = {};

    // Malformed / non-v3 strings handled safely.
    assert(b.dispatch("[UNCLASSIC3]", 12, regs) && regs[0] == 0);
    assert(!b.dispatch("[NOT-UNCLASSIC]", 15, regs));

    // Unknown opcode without an active session returns UC3_ERR_NO_SESSION.
    assert(callBridge(b, buildReq('?', 0, 0, 0, 0, {}), regs) ==
           uc3_make_err(UC3_ERR_NO_SESSION));

    // Above-RAM discontiguous guest address (like #1691: 0x102d5e00).
    constexpr uint32_t kFbAddr = 0x102d5e00u;
    constexpr uint16_t kW = 128, kH = 96, kRb = 128 * 4;
    constexpr uint32_t kFbLen = uint32_t(kRb) * kH;
    mem.mapRange(kFbAddr, kFbLen);

    // Transport absent -> Open returns D0 = 0.
    assert(callBridge(b,
                      buildReq(UC3_OP_OPEN, 0, 0, 0, 0,
                               buildOpenPayload(kFbAddr, kFbLen, kW, kH, kRb, 32, "org.test.app")),
                      regs) == 0);

    // Fallback to NS_UNCLASSIC_PAIR works when NS_UNCLASSIC_DIR is unset.
    int uc3_listener = makeListener(dir, UC3_SOCKET_NAME);
    setenv("NS_UNCLASSIC_PAIR", dir, 1);

    // If NS_UNCLASSIC_SOCKET is set, dir/pair mode refuses (returns 0).
    setenv("NS_UNCLASSIC_SOCKET", "/tmp/bogus", 1);
    assert(callBridge(b,
                      buildReq(UC3_OP_OPEN, 0, 0, 0, 0,
                               buildOpenPayload(kFbAddr, kFbLen, kW, kH, kRb, 32, "org.test.app")),
                      regs) == 0);
    unsetenv("NS_UNCLASSIC_SOCKET");

    // Open via NS_UNCLASSIC_PAIR fallback.
    assert(callBridge(b,
                      buildReq(UC3_OP_OPEN, 0, 0, 0, 0,
                               buildOpenPayload(kFbAddr, kFbLen, kW, kH, kRb, 32, "org.test.app")),
                      regs) == uc3_make_ok(0));
    const uint32_t s1_id = regs[1];
    const uint32_t s1_gen = regs[2];
    assert(s1_id >= 1 && s1_id <= UC3_MAX_SESSIONS && s1_gen != 0 && regs[3] == UC3_ABI_VERSION);
    int peer1 = accept(uc3_listener, nullptr, nullptr);
    assert(peer1 >= 0);
    HostPkt open_pkt = recvHostPacket(peer1);
    assert(open_pkt.type == UC3H_OPEN);
    assert(uc3_get_be32(open_pkt.payload.data() + 0) == s1_id);
    assert(uc3_get_be32(open_pkt.payload.data() + 4) == s1_gen);
    assert(uc3_get_be16(open_pkt.payload.data() + 8) == kW);
    assert(uc3_get_be16(open_pkt.payload.data() + 10) == kH);
    assert(open_pkt.payload[12] == 32);
    assert(open_pkt.payload[13] == 12);
    assert(memcmp(open_pkt.payload.data() + 14, "org.test.app", 12) == 0);

    // Fragmented non-blocking UC3H_FRAME across multiple Acquire calls + two dirty rects
    // spanning discontiguous 4 KiB pages above RAMSize.
    std::vector<uint8_t> frame_payload;
    frame_payload.resize(12);
    uc3_put_be32(frame_payload.data() + 0, 42u); // revision
    uc3_put_be16(frame_payload.data() + 4, kW);
    uc3_put_be16(frame_payload.data() + 6, kH);
    uc3_put_be16(frame_payload.data() + 8, UC3H_FRAME_FULL);
    uc3_put_be16(frame_payload.data() + 10, 2); // rect_count = 2

    // Rect 0: (x=10, y=2, w=4, h=3)
    auto appendRect = [&](uint16_t rx, uint16_t ry, uint16_t rw, uint16_t rh, uint8_t seed) {
        uint8_t rhdr[8];
        uc3_put_be16(rhdr + 0, rx);
        uc3_put_be16(rhdr + 2, ry);
        uc3_put_be16(rhdr + 4, rw);
        uc3_put_be16(rhdr + 6, rh);
        frame_payload.insert(frame_payload.end(), rhdr, rhdr + 8);
        for (uint16_t row = 0; row < rh; ++row) {
            for (uint16_t col = 0; col < rw; ++col) {
                uint8_t px[4] = {0xFF, uint8_t(seed + row), uint8_t(seed + col), uint8_t(row ^ col)};
                frame_payload.insert(frame_payload.end(), px, px + 4);
            }
        }
    };
    appendRect(10, 2, 4, 3, 0x10);
    // Rect 1: (x=100, y=50, w=8, h=4) (crosses page boundaries inside kFbAddr!)
    appendRect(100, 50, 8, 4, 0x40);

    std::vector<uint8_t> wire_frame = buildHostPacket(UC3H_FRAME, 0, frame_payload);
    // Send first half, Acquire must return ok(0) without blocking.
    const size_t split = wire_frame.size() / 2;
    assert(send(peer1, wire_frame.data(), split, 0) == ssize_t(split));
    assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, s1_id, s1_gen, 0, {}), regs) ==
           uc3_make_ok(0));
    // Send remainder, ONE Acquire delivers frame + union bounding rect!
    assert(send(peer1, wire_frame.data() + split, wire_frame.size() - split, 0) ==
           ssize_t(wire_frame.size() - split));
    assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, s1_id, s1_gen, 0, {}), regs) ==
           uc3_make_ok(UC3_ACQ_FRAME | UC3_ACQ_FULL));
    assert(regs[1] == 42u);
    assert(regs[2] == ((2u << 16) | 10u));   // top=2, left=10
    assert(regs[3] == ((54u << 16) | 108u)); // bottom=54, right=108

    // Verify exact pixel bytes written into discontiguous guest pages.
    for (uint16_t row = 0; row < 3; ++row) {
        auto got = mem.readGuest(kFbAddr + uint32_t(2 + row) * kRb + 10u * 4u, 4u * 4u);
        for (uint16_t col = 0; col < 4; ++col) {
            assert(got[col * 4 + 0] == 0xFF);
            assert(got[col * 4 + 1] == uint8_t(0x10 + row));
            assert(got[col * 4 + 2] == uint8_t(0x10 + col));
            assert(got[col * 4 + 3] == uint8_t(row ^ col));
        }
    }
    for (uint16_t row = 0; row < 4; ++row) {
        auto got = mem.readGuest(kFbAddr + uint32_t(50 + row) * kRb + 100u * 4u, 8u * 4u);
        for (uint16_t col = 0; col < 8; ++col) {
            assert(got[col * 4 + 0] == 0xFF);
            assert(got[col * 4 + 1] == uint8_t(0x40 + row));
            assert(got[col * 4 + 2] == uint8_t(0x40 + col));
            assert(got[col * 4 + 3] == uint8_t(row ^ col));
        }
    }

    // Present & Pause.
    std::vector<uint8_t> pres_p(4);
    uc3_put_be32(pres_p.data(), 42u);
    assert(callBridge(b, buildReq(UC3_OP_PRESENT, 0, s1_id, s1_gen, 0, pres_p), regs) ==
           uc3_make_ok(0));
    assert(regs[1] == 42u);
    assert(recvHostPacket(peer1).type == UC3H_PRESENT);

    assert(callBridge(b, buildReq(UC3_OP_PAUSE, 1, s1_id, s1_gen, 0, {}), regs) ==
           uc3_make_ok(0));
    assert(regs[1] == 1u);
    HostPkt pause_pkt = recvHostPacket(peer1);
    assert(pause_pkt.type == UC3H_PAUSE && pause_pkt.payload.size() == 1 && pause_pkt.payload[0] == 1);

    // Focus, grant enforcement, Input & MENU.
    std::vector<uint8_t> key_p = {0x0C, 0x01, 0x01, 0x00, 'q', 0x00};
    assert(callBridge(b, buildReq(UC3_OP_INPUT, UC3_INPUT_KEY_DOWN, s1_id, s1_gen, 0, key_p), regs) ==
           uc3_make_err(UC3_ERR_BAD_GRANT));

    assert(callBridge(b, buildReq(UC3_OP_FOCUS, 1, s1_id, s1_gen, 0, {}), regs) ==
           uc3_make_ok(0));
    const uint32_t grant1 = regs[1];
    assert(grant1 != 0);
    assert(recvHostPacket(peer1).type == UC3H_FOCUS);

    assert(callBridge(b, buildReq(UC3_OP_INPUT, UC3_INPUT_KEY_DOWN, s1_id, s1_gen, grant1, key_p), regs) ==
           uc3_make_ok(0));
    HostPkt in_pkt = recvHostPacket(peer1);
    assert(in_pkt.type == UC3H_INPUT && in_pkt.payload.size() == 8 &&
           in_pkt.payload[0] == UC3_INPUT_KEY_DOWN && in_pkt.payload[2] == 0x0C);

    std::vector<uint8_t> menu_p = {1, 0};
    assert(callBridge(b, buildReq(UC3_OP_INPUT, UC3_INPUT_MENU, s1_id, s1_gen, 0, menu_p), regs) ==
           uc3_make_ok(0));
    HostPkt menu_pkt = recvHostPacket(peer1);
    assert(menu_pkt.type == UC3H_MENU && menu_pkt.payload.size() == 1 && menu_pkt.payload[0] == 1);

    // ClipboardOp PUT, ARM_COPY, UC3H_CLIP_DATA, GET across discontiguous guest pages.
    constexpr uint32_t kClipAddr = 0x10400ff0u; // spans page boundary +16 bytes in
    mem.mapRange(kClipAddr, 256);
    const char clip_msg[] = "hello-unclassic-v3-clipboard";
    mem.writeGuest(kClipAddr, clip_msg, sizeof clip_msg - 1);
    std::vector<uint8_t> clip_put_p(8);
    uc3_put_be32(clip_put_p.data() + 0, kClipAddr);
    uc3_put_be32(clip_put_p.data() + 4, uint32_t(sizeof clip_msg - 1));
    // Clipboard ops without valid focus grant must fail closed with UC3_ERR_BAD_GRANT.
    assert(callBridge(b, buildReq(UC3_OP_CLIPBOARD, UC3_CLIP_PUT, s1_id, s1_gen, 0, clip_put_p), regs) ==
           uc3_make_err(UC3_ERR_BAD_GRANT));
    assert(callBridge(b, buildReq(UC3_OP_CLIPBOARD, UC3_CLIP_ARM_COPY, s1_id, s1_gen, 0, {}), regs) ==
           uc3_make_err(UC3_ERR_BAD_GRANT));
    assert(callBridge(b, buildReq(UC3_OP_CLIPBOARD, UC3_CLIP_PUT, s1_id, s1_gen, grant1, clip_put_p), regs) ==
           uc3_make_ok(0));
    assert(g_mem->last_access_seen == 1);
    HostPkt cput = recvHostPacket(peer1);
    assert(cput.type == UC3H_CLIP_PUT && cput.payload.size() == sizeof clip_msg - 1 &&
           memcmp(cput.payload.data(), clip_msg, sizeof clip_msg - 1) == 0);

    // Unarmed UC3H_CLIP_DATA must be discarded without raising UC3_ACQ_CLIP_READY.
    const char stray_clip[] = "unsolicited-cut-text";
    auto stray_pkt = buildHostPacket(
        UC3H_CLIP_DATA, 0, std::vector<uint8_t>(stray_clip, stray_clip + sizeof stray_clip - 1));
    assert(send(peer1, stray_pkt.data(), stray_pkt.size(), 0) == ssize_t(stray_pkt.size()));
    assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, s1_id, s1_gen, 0, {}), regs) ==
           uc3_make_ok(0));

    assert(callBridge(b, buildReq(UC3_OP_CLIPBOARD, UC3_CLIP_ARM_COPY, s1_id, s1_gen, grant1, {}), regs) ==
           uc3_make_ok(0));
    const uint16_t clip_req1 = uint16_t(regs[1]);
    assert(clip_req1 != 0);
    HostPkt arm1 = recvHostPacket(peer1);
    assert(arm1.type == UC3H_CLIP_ARM_COPY && arm1.flags == clip_req1);

    // Mismatched req_id or stale req_id after re-arm must be dropped!
    auto wrong_req_pkt = buildHostPacket(
        UC3H_CLIP_DATA, uint16_t(clip_req1 + 1u),
        std::vector<uint8_t>(stray_clip, stray_clip + sizeof stray_clip - 1));
    assert(send(peer1, wrong_req_pkt.data(), wrong_req_pkt.size(), 0) == ssize_t(wrong_req_pkt.size()));
    assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, s1_id, s1_gen, 0, {}), regs) ==
           uc3_make_ok(0));

    const char host_clip[] = "from-linux-clipboard-across-page";
    auto clip_data_pkt = buildHostPacket(
        UC3H_CLIP_DATA, clip_req1,
        std::vector<uint8_t>(host_clip, host_clip + sizeof host_clip - 1));
    assert(send(peer1, clip_data_pkt.data(), clip_data_pkt.size(), 0) == ssize_t(clip_data_pkt.size()));
    assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, s1_id, s1_gen, 0, {}), regs) ==
           uc3_make_ok(UC3_ACQ_CLIP_READY));

    constexpr uint32_t kClipGetAddr = 0x10410ff8u;
    mem.mapRange(kClipGetAddr, 128);
    std::vector<uint8_t> clip_get_p(8);
    uc3_put_be32(clip_get_p.data() + 0, kClipGetAddr);
    uc3_put_be32(clip_get_p.data() + 4, 128);
    assert(callBridge(b, buildReq(UC3_OP_CLIPBOARD, UC3_CLIP_GET, s1_id, s1_gen, 0, clip_get_p), regs) ==
           uc3_make_err(UC3_ERR_BAD_GRANT));
    assert(callBridge(b, buildReq(UC3_OP_CLIPBOARD, UC3_CLIP_GET, s1_id, s1_gen, grant1, clip_get_p), regs) ==
           uc3_make_ok(0));
    assert(g_mem->last_access_seen == 2);
    assert(regs[1] == sizeof host_clip - 1 && regs[2] == sizeof host_clip - 1);
    auto got_clip = mem.readGuest(kClipGetAddr, sizeof host_clip - 1);
    assert(memcmp(got_clip.data(), host_clip, sizeof host_clip - 1) == 0);

    // Host UC3H_RESIZED -> guest UC3_OP_RESIZE (16-bit RGB555).
    std::vector<uint8_t> resized_p(6);
    uc3_put_be16(resized_p.data() + 0, 160);
    uc3_put_be16(resized_p.data() + 2, 120);
    uc3_put_be16(resized_p.data() + 4, 0);
    auto resized_pkt = buildHostPacket(UC3H_RESIZED, 0, resized_p);
    assert(send(peer1, resized_pkt.data(), resized_pkt.size(), 0) == ssize_t(resized_pkt.size()));
    assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, s1_id, s1_gen, 0, {}), regs) ==
           uc3_make_ok(UC3_ACQ_RESIZED));
    assert(regs[1] == ((160u << 16) | 120u));

    constexpr uint32_t kFb16Addr = 0x10500800u;
    constexpr uint16_t kW2 = 160, kH2 = 120, kRb2 = 160 * 2;
    constexpr uint32_t kFb16Len = uint32_t(kRb2) * kH2;
    mem.mapRange(kFb16Addr, kFb16Len);
    std::vector<uint8_t> resize_req(16);
    uc3_put_be32(resize_req.data() + 0, kFb16Addr);
    uc3_put_be32(resize_req.data() + 4, kFb16Len);
    uc3_put_be16(resize_req.data() + 8, kW2);
    uc3_put_be16(resize_req.data() + 10, kH2);
    uc3_put_be16(resize_req.data() + 12, kRb2);
    resize_req[14] = 16;
    resize_req[15] = 0;
    assert(callBridge(b, buildReq(UC3_OP_RESIZE, 0, s1_id, s1_gen, 0, resize_req), regs) ==
           uc3_make_ok(0));
    const uint32_t s1_gen2 = regs[1];
    assert(s1_gen2 != s1_gen);
    assert(recvHostPacket(peer1).type == UC3H_RESIZE);
    // Old generation must now be rejected.
    assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, s1_id, s1_gen, 0, {}), regs) ==
           uc3_make_err(UC3_ERR_BAD_GENERATION));
    // Focus grant survived resize on the new generation.
    assert(callBridge(b, buildReq(UC3_OP_INPUT, UC3_INPUT_KEY_UP, s1_id, s1_gen2, grant1, key_p), regs) ==
           uc3_make_ok(0));
    assert(recvHostPacket(peer1).type == UC3H_INPUT);

    // 16-bit depth frame delivery (must carry resize_seq=1 in header flags).
    std::vector<uint8_t> frame16(12 + 8 + 4 * 2 * 2, 0x3C);
    uc3_put_be32(frame16.data() + 0, 77u);
    uc3_put_be16(frame16.data() + 4, kW2);
    uc3_put_be16(frame16.data() + 6, kH2);
    uc3_put_be16(frame16.data() + 8, UC3H_FRAME_DEPTH16);
    uc3_put_be16(frame16.data() + 10, 1);
    uc3_put_be16(frame16.data() + 12, 4);
    uc3_put_be16(frame16.data() + 14, 5);
    uc3_put_be16(frame16.data() + 16, 4);
    uc3_put_be16(frame16.data() + 18, 2);

    // Stale resize_seq (flags=0 != 1) must be dropped AND emit UC3H_PRESENT_DROPPED.
    auto wf16_stale = buildHostPacket(UC3H_FRAME, 0, frame16);
    assert(send(peer1, wf16_stale.data(), wf16_stale.size(), 0) == ssize_t(wf16_stale.size()));
    assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, s1_id, s1_gen2, 0, {}), regs) ==
           uc3_make_ok(0));
    HostPkt dropped_ack = recvHostPacket(peer1);
    assert(dropped_ack.type == UC3H_PRESENT && dropped_ack.flags == UC3H_PRESENT_DROPPED &&
           dropped_ack.payload.size() == 4 && uc3_get_be32(dropped_ack.payload.data()) == 77u);

    // Matching resize_seq=1 delivers frame.
    auto wf16 = buildHostPacket(UC3H_FRAME, 1, frame16);
    assert(send(peer1, wf16.data(), wf16.size(), 0) == ssize_t(wf16.size()));
    assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, s1_id, s1_gen2, 0, {}), regs) ==
           uc3_make_ok(UC3_ACQ_FRAME));
    assert(regs[1] == 77u);
    auto got16 = mem.readGuest(kFb16Addr + 5u * kRb2 + 4u * 2u, 8);
    for (uint8_t byte : got16) assert(byte == 0x3C);

    // Acquire refresh flag (flags=1) sends UC3H_REFRESH once until frame arrives;
    // invalid flags return UC3_ERR_INVALID_ARG.
    assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 2, s1_id, s1_gen2, 0, {}), regs) ==
           uc3_make_err(UC3_ERR_INVALID_ARG));
    assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 1, s1_id, s1_gen2, 0, {}), regs) ==
           uc3_make_ok(0));
    assert(recvHostPacket(peer1).type == UC3H_REFRESH);
    assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 1, s1_id, s1_gen2, 0, {}), regs) ==
           uc3_make_ok(0));
    // Sending another frame clears refresh_pending so a subsequent refresh request fires.
    assert(send(peer1, wf16.data(), wf16.size(), 0) == ssize_t(wf16.size()));
    assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, s1_id, s1_gen2, 0, {}), regs) ==
           uc3_make_ok(UC3_ACQ_FRAME));
    assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 1, s1_id, s1_gen2, 0, {}), regs) ==
           uc3_make_ok(0));
    assert(recvHostPacket(peer1).type == UC3H_REFRESH);

    // Forbidden range enforcement (LowMem, ROM, SheepMem, KernelDataAddr, KERNEL_DATA_BASE,
    // KERNEL_DATA2_BASE, MMIO, interior MMIO, physical alias) -> MUST refuse and write ZERO bytes!
    mem.mapDirectPhys(0x00000000u, 0x1000u, 0xA5u);
    mem.mapDirectPhys(0x00001000u, 0x1000u, 0xA6u);
    mem.mapDirectPhys(MockGuestMemory::kRomBase, 0x1000u, 0xB5u);
    mem.mapDirectPhys(MockGuestMemory::kSheepMemBase, 0x1000u, 0xC5u);
    mem.mapDirectPhys(MockGuestMemory::kKernelDataAddr, 0x1000u, 0xD5u);
    mem.mapDirectPhys(MockGuestMemory::kKernelDataBase, 0x1000u, 0xD6u);
    mem.mapDirectPhys(MockGuestMemory::kKernelData2Base, 0x1000u, 0xD7u);
    constexpr uint32_t kMmioAddr = 0x20000000u;
    mem.mapDirectPhys(kMmioAddr, 0x1000u, 0xE5u);
    mem.mmio_pages.push_back(kMmioAddr);
    mem.mapDirectPhys(0x02000000u, 0x1000u, 0xE6u);

    const uint32_t forbidden_addrs[] = {
        0x00001000u,                         // LowMem < 0x2000
        0x00001f00u,                         // Starts in LowMem, crosses 0x2000
        MockGuestMemory::kRomBase + 0x100u,  // ROM
        MockGuestMemory::kSheepMemBase,      // SheepMem
        MockGuestMemory::kKernelDataAddr,    // Live KernelDataAddr
        MockGuestMemory::kKernelDataBase,    // KERNEL_DATA_BASE
        MockGuestMemory::kKernelData2Base,   // KERNEL_DATA2_BASE
        kMmioAddr,                           // MMIO page
    };
    for (uint32_t bad : forbidden_addrs) {
        assert(callBridge(b,
                          buildReq(UC3_OP_OPEN, 0, 0, 0, 0,
                                   buildOpenPayload(bad, 64 * 64 * 4, 64, 64, 64 * 4, 32, "evil")),
                          regs) == uc3_make_err(UC3_ERR_FORBIDDEN_RANGE));
        std::vector<uint8_t> bad_resize(16);
        uc3_put_be32(bad_resize.data() + 0, bad);
        uc3_put_be32(bad_resize.data() + 4, 64 * 64 * 4);
        uc3_put_be16(bad_resize.data() + 8, 64);
        uc3_put_be16(bad_resize.data() + 10, 64);
        uc3_put_be16(bad_resize.data() + 12, 64 * 4);
        bad_resize[14] = 32;
        assert(callBridge(b, buildReq(UC3_OP_RESIZE, 0, s1_id, s1_gen2, 0, bad_resize), regs) ==
               uc3_make_err(UC3_ERR_FORBIDDEN_RANGE));

        std::vector<uint8_t> bad_clip(8);
        uc3_put_be32(bad_clip.data() + 0, bad);
        uc3_put_be32(bad_clip.data() + 4, 64);
        assert(callBridge(b, buildReq(UC3_OP_CLIPBOARD, UC3_CLIP_PUT, s1_id, s1_gen2, grant1, bad_clip), regs) ==
               uc3_make_err(UC3_ERR_FORBIDDEN_RANGE));
        assert(callBridge(b, buildReq(UC3_OP_CLIPBOARD, UC3_CLIP_GET, s1_id, s1_gen2, grant1, bad_clip), regs) ==
               uc3_make_err(UC3_ERR_FORBIDDEN_RANGE));
    }

    // Interior-only MMIO subrange (endpoints 0x02000000 and 0x020005ff are non-MMIO,
    // interior [0x02000400, 0x02000500) is MMIO) must be refused on every path.
    assert(callBridge(b,
                      buildReq(UC3_OP_OPEN, 0, 0, 0, 0,
                               buildOpenPayload(0x02000000u, 64 * 64 * 4, 64, 64, 64 * 4, 32, "mmio-in")),
                      regs) == uc3_make_err(UC3_ERR_FORBIDDEN_RANGE));
    {
        assert(callBridge(b, buildReq(UC3_OP_CLIPBOARD, UC3_CLIP_ARM_COPY, s1_id, s1_gen2, grant1, {}), regs) ==
               uc3_make_ok(0));
        const uint16_t clip_req2 = uint16_t(regs[1]);
        assert(clip_req2 != clip_req1);
        assert(recvHostPacket(peer1).type == UC3H_CLIP_ARM_COPY);
        std::vector<uint8_t> big_clip(0x600u, 'X');
        auto big_clip_pkt = buildHostPacket(UC3H_CLIP_DATA, clip_req2, big_clip);
        assert(send(peer1, big_clip_pkt.data(), big_clip_pkt.size(), 0) == ssize_t(big_clip_pkt.size()));
        assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, s1_id, s1_gen2, 0, {}), regs) ==
               uc3_make_ok(UC3_ACQ_CLIP_READY));

        std::vector<uint8_t> mmio_clip(8);
        uc3_put_be32(mmio_clip.data() + 0, 0x02000000u);
        uc3_put_be32(mmio_clip.data() + 4, 0x600u);
        assert(callBridge(b, buildReq(UC3_OP_CLIPBOARD, UC3_CLIP_PUT, s1_id, s1_gen2, grant1, mmio_clip), regs) ==
               uc3_make_err(UC3_ERR_FORBIDDEN_RANGE));
        assert(callBridge(b, buildReq(UC3_OP_CLIPBOARD, UC3_CLIP_GET, s1_id, s1_gen2, grant1, mmio_clip), regs) ==
               uc3_make_err(UC3_ERR_FORBIDDEN_RANGE));
        // Clear pending clip on valid buffer before continuing.
        std::vector<uint8_t> valid_drain(8);
        const uint32_t kDrainPage = 0x14200000u;
        mem.mapRange(kDrainPage, MockGuestMemory::kPageSize);
        uc3_put_be32(valid_drain.data() + 0, kDrainPage);
        uc3_put_be32(valid_drain.data() + 4, 0x600u);
        assert(callBridge(b, buildReq(UC3_OP_CLIPBOARD, UC3_CLIP_GET, s1_id, s1_gen2, grant1, valid_drain), regs) ==
               uc3_make_ok(0));
    }

    // Physical alias test: above-RAM VA mapped to physical LowMem page 0 (PA=0x0000) or
    // interior MMIO PA (0x02000000) must fail closed without touching physical backing!
    constexpr uint32_t kAliasVaLowMem = 0x18000000u;
    constexpr uint32_t kAliasVaMmio = 0x18010000u;
    mem.mapAlias(kAliasVaLowMem, 0x00000000u);
    mem.mapAlias(kAliasVaMmio, 0x02000000u);
    for (uint32_t alias_va : {kAliasVaLowMem, kAliasVaMmio}) {
        assert(callBridge(b,
                          buildReq(UC3_OP_OPEN, 0, 0, 0, 0,
                                   buildOpenPayload(alias_va, 64 * 64 * 4, 64, 64, 64 * 4, 32, "alias")),
                          regs) == uc3_make_err(UC3_ERR_FORBIDDEN_RANGE));
    }

    // Unbacked VMGB_SERVED_FLAT_NO_MMU pointer (non-null sentinel 0x1) must be refused
    // without dereferencing!
    mem.inject_flat_no_mmu = true;
    assert(callBridge(b,
                      buildReq(UC3_OP_OPEN, 0, 0, 0, 0,
                               buildOpenPayload(0x03000000u, 64 * 64 * 4, 64, 64, 64 * 4, 32, "flat")),
                      regs) == uc3_make_err(UC3_ERR_INVALID_BUFFER));
    mem.inject_flat_no_mmu = false;

    // Unmapped guest buffer -> UC3_ERR_INVALID_BUFFER.
    assert(callBridge(b,
                      buildReq(UC3_OP_OPEN, 0, 0, 0, 0,
                               buildOpenPayload(0x30000000u, 64 * 64 * 4, 64, 64, 64 * 4, 32, "unmapped")),
                      regs) == uc3_make_err(UC3_ERR_INVALID_BUFFER));

    // Single scanline straddling two physically discontiguous 4 KiB pages above RAMSize:
    // verify exact destination bytes and adjacent guard bytes.
    constexpr uint32_t kSplitFb = 0x12000ff0u; // starts 16 bytes before page boundary!
    constexpr uint16_t kSw = 64, kSh = 64, kSrb = 64 * 4;
    constexpr uint32_t kSlen = uint32_t(kSrb) * kSh;
    mem.mapRange(kSplitFb, kSlen, 0x22u);
    assert(callBridge(b,
                      buildReq(UC3_OP_OPEN, 0, 0, 0, 0,
                               buildOpenPayload(kSplitFb, kSlen, kSw, kSh, kSrb, 32, "split-line")),
                      regs) == uc3_make_ok(0));
    const uint32_t split_id = regs[1], split_gen = regs[2];
    int split_peer = accept(uc3_listener, nullptr, nullptr);
    assert(split_peer >= 0);
    assert(recvHostPacket(split_peer).type == UC3H_OPEN);

    std::vector<uint8_t> split_frame(12 + 8 + 16 * 4, 0x77u);
    uc3_put_be32(split_frame.data() + 0, 5u);
    uc3_put_be16(split_frame.data() + 4, kSw);
    uc3_put_be16(split_frame.data() + 6, kSh);
    uc3_put_be16(split_frame.data() + 8, 0);
    uc3_put_be16(split_frame.data() + 10, 1);
    uc3_put_be16(split_frame.data() + 12, 0);
    uc3_put_be16(split_frame.data() + 14, 0);
    uc3_put_be16(split_frame.data() + 16, 16); // 64 bytes -> 16 in page 0, 48 in page 1!
    uc3_put_be16(split_frame.data() + 18, 1);
    for (uint32_t px = 0; px < 16; ++px) {
        split_frame[20 + px * 4 + 0] = 0xFF;
        split_frame[20 + px * 4 + 1] = uint8_t(px);
        split_frame[20 + px * 4 + 2] = uint8_t(px ^ 0x55);
        split_frame[20 + px * 4 + 3] = 0x99;
    }
    auto w_split = buildHostPacket(UC3H_FRAME, 0, split_frame);
    assert(send(split_peer, w_split.data(), w_split.size(), 0) == ssize_t(w_split.size()));
    assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, split_id, split_gen, 0, {}), regs) ==
           uc3_make_ok(UC3_ACQ_FRAME));
    // Check adjacent guard byte before start (0xFFEF) and after end (0x12001030) stayed 0x22.
    assert(mem.readGuest(kSplitFb - 1u, 1)[0] == 0x22u);
    assert(mem.readGuest(kSplitFb + 64u, 1)[0] == 0x22u);
    auto split_got = mem.readGuest(kSplitFb, 64);
    assert(memcmp(split_got.data(), split_frame.data() + 20, 64) == 0);

    // Changed second resolution (Pass 1 succeeds, Pass 2 flips to FLAT_NO_MMU) fails closed!
    mem.resolution_calls = 0;
    mem.flip_second_resolution = true;
    uc3_put_be32(split_frame.data() + 0, 6u);
    memset(split_frame.data() + 20, 0xAA, 64);
    auto w_flip = buildHostPacket(UC3H_FRAME, 0, split_frame);
    assert(send(split_peer, w_flip.data(), w_flip.size(), 0) == ssize_t(w_flip.size()));
    assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, split_id, split_gen, 0, {}), regs) ==
           uc3_make_err(UC3_ERR_INVALID_BUFFER));
    mem.flip_second_resolution = false;
    assert(mem.readGuest(kSplitFb, 64) == split_got);

    // Oversized / unknown host packet fails fast with UC3_ERR_OVERFLOW.
    std::vector<uint8_t> bad_hdr(UC3_HOST_HDR_LEN + 16, 0);
    uc3_put_be16(bad_hdr.data() + 0, 999);
    uc3_put_be32(bad_hdr.data() + 4, 16);
    assert(send(split_peer, bad_hdr.data(), bad_hdr.size(), 0) == ssize_t(bad_hdr.size()));
    assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, split_id, split_gen, 0, {}), regs) ==
           uc3_make_err(UC3_ERR_OVERFLOW));

    assert(callBridge(b, buildReq(UC3_OP_CLOSE, 0, split_id, split_gen, 0, {}), regs) ==
           uc3_make_ok(0));
    close(split_peer);

    // Atomic Acquire refusal when a later page of the framebuffer becomes unmapped/MMIO:
    // neither rect 0 nor rect 1 may write ANY bytes!
    mem.writeGuest(kFb16Addr, std::vector<uint8_t>(kFb16Len, 0x11u).data(), kFb16Len);
    mem.unmapPage((kFb16Addr + 20u * kRb2) & ~0xfffu);
    std::vector<uint8_t> atomic_frame(12 + (8 + 8) + (8 + 8), 0xEE);
    uc3_put_be32(atomic_frame.data() + 0, 88u);
    uc3_put_be16(atomic_frame.data() + 4, kW2);
    uc3_put_be16(atomic_frame.data() + 6, kH2);
    uc3_put_be16(atomic_frame.data() + 8, UC3H_FRAME_DEPTH16);
    uc3_put_be16(atomic_frame.data() + 10, 2);
    uc3_put_be16(atomic_frame.data() + 12, 0);
    uc3_put_be16(atomic_frame.data() + 14, 0);
    uc3_put_be16(atomic_frame.data() + 16, 2);
    uc3_put_be16(atomic_frame.data() + 18, 2);
    uc3_put_be16(atomic_frame.data() + 28, 0);
    uc3_put_be16(atomic_frame.data() + 30, 20);
    uc3_put_be16(atomic_frame.data() + 32, 2);
    uc3_put_be16(atomic_frame.data() + 34, 2);
    auto wf_bad = buildHostPacket(UC3H_FRAME, 1, atomic_frame);
    assert(send(peer1, wf_bad.data(), wf_bad.size(), 0) == ssize_t(wf_bad.size()));
    assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, s1_id, s1_gen2, 0, {}), regs) ==
           uc3_make_err(UC3_ERR_INVALID_BUFFER));
    // Page 0 of kFb16Addr MUST still be 0x11 (zero bytes written from rect 0!).
    assert(mem.readGuest(kFb16Addr, 4) == std::vector<uint8_t>({0x11, 0x11, 0x11, 0x11}));
    mem.assertCanariesIntact();

    // Canonical app_id grammar: reject uppercase, leading punctuation, empty, >64.
    assert(callBridge(b,
                      buildReq(UC3_OP_OPEN, 0, 0, 0, 0,
                               buildOpenPayload(kFbAddr, kFbLen, 64, 64, 256, 32, "UpperCase")),
                      regs) == uc3_make_err(UC3_ERR_INVALID_ARG));
    assert(callBridge(b,
                      buildReq(UC3_OP_OPEN, 0, 0, 0, 0,
                               buildOpenPayload(kFbAddr, kFbLen, 64, 64, 256, 32, ".leadingdot")),
                      regs) == uc3_make_err(UC3_ERR_INVALID_ARG));

    // Geometry validation failures -> fail closed without opening a socket.
    assert(callBridge(b,
                      buildReq(UC3_OP_OPEN, 0, 0, 0, 0,
                               buildOpenPayload(kFbAddr, kFbLen, 32, 64, 128, 32, "too-narrow")),
                      regs) == uc3_make_err(UC3_ERR_INVALID_ARG));
    assert(callBridge(b,
                      buildReq(UC3_OP_OPEN, 0, 0, 0, 0,
                               buildOpenPayload(kFbAddr, kFbLen, 64, 64, 256, 24, "bad-depth")),
                      regs) == uc3_make_err(UC3_ERR_INVALID_ARG));
    assert(callBridge(b,
                      buildReq(UC3_OP_OPEN, 0, 0, 0, 0,
                               buildOpenPayload(kFbAddr, kFbLen, 64, 64, 258, 32, "unaligned-rb")),
                      regs) == uc3_make_err(UC3_ERR_INVALID_BUFFER));
    assert(callBridge(b,
                      buildReq(UC3_OP_OPEN, 0, 0, 0, 0,
                               buildOpenPayload(kFbAddr, 100, 64, 64, 256, 32, "short-buf")),
                      regs) == uc3_make_err(UC3_ERR_INVALID_BUFFER));
    assert(callBridge(b,
                      buildReq(UC3_OP_OPEN, 0, 0, 0, 0,
                               buildOpenPayload(kFbAddr, kFbLen, 64, 64, 0x4000u, 32, "huge-rb")),
                      regs) == uc3_make_err(UC3_ERR_INVALID_BUFFER));

    // Close session 1.
    assert(callBridge(b, buildReq(UC3_OP_CLOSE, 0, s1_id, s1_gen2, 0, {}), regs) ==
           uc3_make_ok(0));
    assert(recvHostPacket(peer1).type == UC3H_CLOSE);
    close(peer1);

    // Dynamic slots > 8 (all UC3_MAX_SESSIONS = 32 concurrent sessions!).
    // Prefer NS_UNCLASSIC_DIR over NS_UNCLASSIC_PAIR when both are set.
    setenv("NS_UNCLASSIC_DIR", dir, 1);
    setenv("NS_UNCLASSIC_PAIR", "/tmp/nonexistent-pair-dir", 1);

    struct LiveSession {
        uint32_t id = 0;
        uint32_t gen = 0;
        int peer = -1;
        uint32_t fb_addr = 0;
    };
    std::vector<LiveSession> live(UC3_MAX_SESSIONS);
    for (uint32_t i = 0; i < UC3_MAX_SESSIONS; ++i) {
        char app[32];
        snprintf(app, sizeof app, "app-%u", i + 1);
        const uint32_t va = 0x15000000u + i * 0x00020000u;
        mem.mapRange(va, kFbLen);
        assert(callBridge(b,
                          buildReq(UC3_OP_OPEN, 0, 0, 0, 0,
                                   buildOpenPayload(va, kFbLen, kW, kH, kRb, 32, app)),
                          regs) == uc3_make_ok(0));
        live[i].id = regs[1];
        live[i].gen = regs[2];
        live[i].fb_addr = va;
        live[i].peer = accept(uc3_listener, nullptr, nullptr);
        assert(live[i].peer >= 0);
        assert(recvHostPacket(live[i].peer).type == UC3H_OPEN);
    }
    assert(b.active_sessions() == UC3_MAX_SESSIONS);

    // 33rd session fails with UC3_ERR_BUSY.
    assert(callBridge(b,
                      buildReq(UC3_OP_OPEN, 0, 0, 0, 0,
                               buildOpenPayload(kFbAddr, kFbLen, kW, kH, kRb, 32, "app-33")),
                      regs) == uc3_make_err(UC3_ERR_BUSY));

    // Focus isolation + handoff sweep between 9th and 12th concurrent sessions.
    assert(callBridge(b, buildReq(UC3_OP_FOCUS, 1, live[8].id, live[8].gen, 0, {}), regs) ==
           uc3_make_ok(0));
    const uint32_t g9 = regs[1];
    assert(recvHostPacket(live[8].peer).type == UC3H_FOCUS);
    assert(callBridge(b, buildReq(UC3_OP_FOCUS, 1, live[11].id, live[11].gen, 0, {}), regs) ==
           uc3_make_ok(0));
    const uint32_t g12 = regs[1];
    // Session 9 must receive RELEASE_ALL (FOCUS_LOSS) + FOCUS(0) on handoff.
    HostPkt prev_rel = recvHostPacket(live[8].peer);
    assert(prev_rel.type == UC3H_INPUT && prev_rel.payload.size() == 4 &&
           prev_rel.payload[0] == UC3_INPUT_RELEASE_ALL &&
           uc3_get_be16(prev_rel.payload.data() + 2) == UC3_RELEASE_FOCUS_LOSS);
    HostPkt prev_unfocus = recvHostPacket(live[8].peer);
    assert(prev_unfocus.type == UC3H_FOCUS && prev_unfocus.payload.size() == 1 &&
           prev_unfocus.payload[0] == 0);
    assert(recvHostPacket(live[11].peer).type == UC3H_FOCUS);
    assert(callBridge(b, buildReq(UC3_OP_INPUT, UC3_INPUT_KEY_DOWN, live[8].id, live[8].gen, g9, key_p), regs) ==
           uc3_make_err(UC3_ERR_BAD_GRANT));
    assert(callBridge(b, buildReq(UC3_OP_INPUT, UC3_INPUT_KEY_DOWN, live[11].id, live[11].gen, g12, key_p), regs) ==
           uc3_make_ok(0));
    assert(recvHostPacket(live[11].peer).type == UC3H_INPUT);

    // Overlapping framebuffer registration against active session 12 must fail closed.
    assert(callBridge(b, buildReq(UC3_OP_CLOSE, 0, live[0].id, live[0].gen, 0, {}), regs) ==
           uc3_make_ok(0));
    close(live[0].peer);
    live[0].peer = -1;
    assert(callBridge(b,
                      buildReq(UC3_OP_OPEN, 0, 0, 0, 0,
                               buildOpenPayload(live[11].fb_addr, kFbLen, kW, kH, kRb, 32, "overlap")),
                      regs) == uc3_make_err(UC3_ERR_INVALID_BUFFER));

    // Re-open live[0] so host close test below exercises all 32 slots.
    assert(callBridge(b,
                      buildReq(UC3_OP_OPEN, 0, 0, 0, 0,
                               buildOpenPayload(live[0].fb_addr, kFbLen, kW, kH, kRb, 32, "app-1-reopen")),
                      regs) == uc3_make_ok(0));
    live[0].id = regs[1];
    live[0].gen = regs[2];
    live[0].peer = accept(uc3_listener, nullptr, nullptr);
    assert(live[0].peer >= 0);
    assert(recvHostPacket(live[0].peer).type == UC3H_OPEN);

    // Host UC3H_CLOSED delivery via Acquire, then guest Close.
    std::vector<uint8_t> closed_p(4);
    uc3_put_be32(closed_p.data(), 0u);
    auto closed_pkt = buildHostPacket(UC3H_CLOSED, 0, closed_p);
    assert(send(live[0].peer, closed_pkt.data(), closed_pkt.size(), 0) == ssize_t(closed_pkt.size()));
    assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, live[0].id, live[0].gen, 0, {}), regs) ==
           uc3_make_ok(UC3_ACQ_CLOSED));
    assert(callBridge(b, buildReq(UC3_OP_CLOSE, 0, live[0].id, live[0].gen, 0, {}), regs) ==
           uc3_make_ok(0));
    close(live[0].peer);
    live[0].peer = -1;
    assert(b.active_sessions() == UC3_MAX_SESSIONS - 1);

    // Warm restart: reset() retires all active sessions and re-arms!
    setenv("NS_UNCLASSIC_PAIR", dir, 1);
    b.reset();
    assert(b.active_sessions() == 0);
    char eof_buf[1];
    for (auto &ls : live) {
        if (ls.peer >= 0) {
            assert(recv(ls.peer, eof_buf, 1, 0) == 0);
            close(ls.peer);
        }
    }

    // Stale generation from before warm restart is refused.
    assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, live[11].id, live[11].gen, 0, {}), regs) ==
           uc3_make_err(UC3_ERR_NO_SESSION));

    // After warm restart, fresh v3 Open re-attaches!
    assert(callBridge(b,
                      buildReq(UC3_OP_OPEN, 0, 0, 0, 0,
                               buildOpenPayload(kFbAddr, kFbLen, kW, kH, kRb, 32, "post-restart")),
                      regs) == uc3_make_ok(0));
    const uint32_t post_id = regs[1], post_gen = regs[2];
    assert(post_gen != live[11].gen);
    int post_peer = accept(uc3_listener, nullptr, nullptr);
    assert(post_peer >= 0);
    assert(recvHostPacket(post_peer).type == UC3H_OPEN);

    assert(callBridge(b, buildReq(UC3_OP_CLOSE, 0, post_id, post_gen, 0, {}), regs) ==
           uc3_make_ok(0));
    close(post_peer);

    // Regression: truncated mid-packet EOF on uc3 must deliver UC3_ACQ_CLOSED
    // (not wedge UC3_OP_ACQUIRE returning UC3_OK(0) forever), and UC3_CLIP_GET
    // must only validate written bytes rather than full cap_len.
    assert(callBridge(b,
                      buildReq(UC3_OP_OPEN, 0, 0, 0, 0,
                               buildOpenPayload(kFbAddr, kFbLen, kW, kH, kRb, 32, "eof-tail")),
                      regs) == uc3_make_ok(0));
    const uint32_t eof_id = regs[1], eof_gen = regs[2];
    int eof_peer = accept(uc3_listener, nullptr, nullptr);
    assert(eof_peer >= 0);
    assert(recvHostPacket(eof_peer).type == UC3H_OPEN);

    // 1) Deliver small clip within the mapped page while cap_len spills into unmapped space.
    assert(callBridge(b, buildReq(UC3_OP_FOCUS, 1, eof_id, eof_gen, 0, {}), regs) ==
           uc3_make_ok(0));
    const uint32_t eof_grant = regs[1];
    assert(recvHostPacket(eof_peer).type == UC3H_FOCUS);
    assert(callBridge(b, buildReq(UC3_OP_CLIPBOARD, UC3_CLIP_ARM_COPY, eof_id, eof_gen, eof_grant, {}), regs) ==
           uc3_make_ok(0));
    const uint16_t eof_clip_req = uint16_t(regs[1]);
    assert(recvHostPacket(eof_peer).type == UC3H_CLIP_ARM_COPY);
    std::vector<uint8_t> small_clip = {'h', 'e', 'l', 'l', 'o'};
    std::vector<uint8_t> clip_pkt = buildHostPacket(UC3H_CLIP_DATA, eof_clip_req, small_clip);
    assert(send(eof_peer, clip_pkt.data(), clip_pkt.size(), 0) == ssize_t(clip_pkt.size()));
    assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, eof_id, eof_gen, 0, {}), regs) ==
           uc3_make_ok(UC3_ACQ_CLIP_READY));

    // Clip get whose 64 KiB cap_len ends past the mapped 4 KiB page still succeeds for 5 bytes.
    const uint32_t kIsolatedPage = 0x14000000u;
    mem.mapRange(kIsolatedPage, MockGuestMemory::kPageSize);
    const uint32_t kNearEndAddr = kIsolatedPage + 0xF00u;
    std::vector<uint8_t> clip_get_req(8);
    uc3_put_be32(clip_get_req.data() + 0, kNearEndAddr);
    uc3_put_be32(clip_get_req.data() + 4, 65536u);
    assert(callBridge(b, buildReq(UC3_OP_CLIPBOARD, UC3_CLIP_GET, eof_id, eof_gen, eof_grant, clip_get_req), regs) ==
           uc3_make_ok(0));
    assert(regs[1] == 5u && regs[2] == 5u);
    assert(memcmp(mem.physPagePtr(mem.resolvePa(kIsolatedPage)) + 0xF00u, "hello", 5) == 0);

    // 2) Send 5-byte truncated header (no body) and close peer immediately:
    // Acquire must deliver UC3_ACQ_CLOSED instead of wedging UC3_OK(0).
    const uint8_t trunc_hdr[5] = {0x00, 0x01, 0x00, 0x00, 0x00};
    assert(send(eof_peer, trunc_hdr, sizeof trunc_hdr, 0) == 5);
    close(eof_peer);

    assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, eof_id, eof_gen, 0, {}), regs) ==
           uc3_make_ok(UC3_ACQ_CLOSED));
    assert(regs[1] == UC3_CLOSE_TRANSPORT_EOF);
    assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, eof_id, eof_gen, 0, {}), regs) ==
           uc3_make_err(UC3_ERR_DISCONNECTED));

    assert(callBridge(b, buildReq(UC3_OP_CLOSE, 0, eof_id, eof_gen, 0, {}), regs) ==
           uc3_make_ok(0));

    // Alternate explicit CLOSE with abandoned slots, reusing the same pages.
    uint32_t abandoned = 0;
    for (int iter = 0; iter < 40; ++iter) {
        assert(callBridge(b,
                          buildReq(UC3_OP_OPEN, 0, 0, 0, 0,
                                   buildOpenPayload(kFbAddr, kFbLen, kW, kH, kRb, 32, "cycle-close")),
                          regs) == uc3_make_ok(0));
        const uint32_t cid = regs[1], cgen = regs[2];
        int cpeer = accept(uc3_listener, nullptr, nullptr);
        assert(cpeer >= 0);
        assert(recvHostPacket(cpeer).type == UC3H_OPEN);
        if (abandoned) {
            assert(callBridge(b, buildReq(UC3_OP_CLOSE, 0, cid, abandoned, 0, {}), regs) ==
                   uc3_make_ok(0));
            assert(b.active_sessions() == 1);
            abandoned = 0;
        }
        close(cpeer);
        assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, cid, cgen, 0, {}), regs) ==
               uc3_make_ok(UC3_ACQ_CLOSED));
        assert(regs[1] == UC3_CLOSE_TRANSPORT_EOF);
        if (iter % 2 == 0)
            abandoned = cgen;
        else
            assert(callBridge(b, buildReq(UC3_OP_CLOSE, 0, cid, cgen, 0, {}), regs) ==
                   uc3_make_ok(0));
        assert(b.active_sessions() == 0);
    }

    // Symlink at $dir/uc3 must be refused by connectUc3.
    close(uc3_listener);
    char uc3_path[256], symlink_target[256];
    snprintf(uc3_path, sizeof uc3_path, "%s/%s", dir, UC3_SOCKET_NAME);
    snprintf(symlink_target, sizeof symlink_target, "%s/U", dir);
    unlink(uc3_path);
    assert(symlink(symlink_target, uc3_path) == 0);
    assert(callBridge(b,
                      buildReq(UC3_OP_OPEN, 0, 0, 0, 0,
                               buildOpenPayload(kFbAddr, kFbLen, kW, kH, kRb, 32, "symlink-test")),
                      regs) == 0);
    unlink(uc3_path);

    // Re-bind uc3_listener for P0 #04/#17 and P1 #06/#09/#18 regression coverage.
    uc3_listener = makeListener(dir, UC3_SOCKET_NAME);

    // 1) In-RAM remap onto physical page 0 (0x0000) via host_region route must refuse!
    constexpr uint32_t kRemapBase = 0x05000000u;
    mem.mapRange(kRemapBase, kFbLen, 0x33u);
    mem.mapAlias(kRemapBase, 0x00000000u);
    assert(callBridge(b,
                      buildReq(UC3_OP_OPEN, 0, 0, 0, 0,
                               buildOpenPayload(kRemapBase, kFbLen, kW, kH, kRb, 32, "remap-zero")),
                      regs) == uc3_make_err(UC3_ERR_FORBIDDEN_RANGE));
    mem.va_to_pa.erase(kRemapBase);

    // 2) Permitted non-identity in-RAM mapping must succeed and write true physical backing.
    constexpr uint32_t kNonIdentVa = 0x05100000u;
    constexpr uint32_t kNonIdentPa = 0x06100000u;
    mem.mapRange(kNonIdentVa, kFbLen, 0x44u);
    mem.mapDirectPhys(kNonIdentPa, MockGuestMemory::kPageSize, 0x77u);
    mem.mapAlias(kNonIdentVa, kNonIdentPa);
    assert(callBridge(b,
                      buildReq(UC3_OP_OPEN, 0, 0, 0, 0,
                               buildOpenPayload(kNonIdentVa, kFbLen, kW, kH, kRb, 32, "nonident")),
                      regs) == uc3_make_ok(0));
    const uint32_t ni_id = regs[1], ni_gen = regs[2];
    int ni_peer = accept(uc3_listener, nullptr, nullptr);
    assert(ni_peer >= 0 && recvHostPacket(ni_peer).type == UC3H_OPEN);
    std::vector<uint8_t> ni_frame(12 + 8 + 4, 0);
    uc3_put_be32(ni_frame.data() + 0, 1u);
    uc3_put_be16(ni_frame.data() + 4, kW);
    uc3_put_be16(ni_frame.data() + 6, kH);
    uc3_put_be16(ni_frame.data() + 10, 1);
    uc3_put_be16(ni_frame.data() + 16, 1);
    uc3_put_be16(ni_frame.data() + 18, 1);
    ni_frame[20] = 0xFF; ni_frame[21] = 0x12; ni_frame[22] = 0x34; ni_frame[23] = 0x56;
    auto w_ni = buildHostPacket(UC3H_FRAME, 0, ni_frame);
    assert(send(ni_peer, w_ni.data(), w_ni.size(), 0) == ssize_t(w_ni.size()));
    assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, ni_id, ni_gen, 0, {}), regs) ==
           uc3_make_ok(UC3_ACQ_FRAME));
    assert(mem.physPagePtr(kNonIdentPa)[0] == 0xFF && mem.physPagePtr(kNonIdentPa)[1] == 0x12);
    assert(mem.physPagePtr(kNonIdentVa)[0] == 0x44u);

    // 3) Distinct logical buffer sharing kNonIdentPa across another session must be refused!
    constexpr uint32_t kAliasVa2 = 0x15200000u;
    mem.mapRange(kAliasVa2, kFbLen, 0x88u);
    mem.mapAlias(kAliasVa2, kNonIdentPa);
    assert(callBridge(b,
                      buildReq(UC3_OP_OPEN, 0, 0, 0, 0,
                               buildOpenPayload(kAliasVa2, kFbLen, kW, kH, kRb, 32, "phys-alias")),
                      regs) == uc3_make_err(UC3_ERR_INVALID_BUFFER));
    mem.va_to_pa.erase(kAliasVa2);

    // 4) Stalled partial large packets in slots 2..4 saturating shared RX must not starve unrelated draining session!
    constexpr uint32_t kBigBufLen = 22u * 1024u * 1024u;
    constexpr uint32_t kSlot2Fb = 0x07000000u, kSlot3Fb = 0x08800000u, kSlot4Fb = 0x0a000000u;
    mem.mapRange(kSlot2Fb, kBigBufLen, 0x11u);
    mem.mapRange(kSlot3Fb, kBigBufLen, 0x11u);
    mem.mapRange(kSlot4Fb, kBigBufLen, 0x11u);
    struct SInfo { uint32_t id, gen; int peer; } big[3]{};
    const uint32_t big_addrs[3] = {kSlot2Fb, kSlot3Fb, kSlot4Fb};
    for (int i = 0; i < 3; ++i) {
        assert(callBridge(b,
                          buildReq(UC3_OP_OPEN, 0, 0, 0, 0,
                                   buildOpenPayload(big_addrs[i], kBigBufLen, kW, kH, kRb, 32, "stall-test")),
                          regs) == uc3_make_ok(0));
        big[i] = {regs[1], regs[2], accept(uc3_listener, nullptr, nullptr)};
        assert(big[i].peer >= 0 && recvHostPacket(big[i].peer).type == UC3H_OPEN);
        int peer_buf = 4 * 1024 * 1024;
        setsockopt(big[i].peer, SOL_SOCKET, SO_SNDBUF, &peer_buf, sizeof peer_buf);
        // Send incomplete 22 MiB frame packet (~21 MiB each across 3 slots -> > 63 MiB buffered).
        std::vector<uint8_t> hdr_part(UC3_HOST_HDR_LEN + 4096u, 0xAA);
        uc3_put_be16(hdr_part.data() + 0, UC3H_FRAME);
        uc3_put_be32(hdr_part.data() + 4, kBigBufLen);
        assert(send(big[i].peer, hdr_part.data(), hdr_part.size(), 0) == ssize_t(hdr_part.size()));
        assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, big[i].id, big[i].gen, 0, {}), regs) ==
               uc3_make_ok(0));
        std::vector<uint8_t> chunk_3m(3u * 1024u * 1024u, 0xAA);
        for (int round = 0; round < 7; ++round) {
            assert(send(big[i].peer, chunk_3m.data(), chunk_3m.size(), 0) == ssize_t(chunk_3m.size()));
            assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, big[i].id, big[i].gen, 0, {}), regs) ==
                   uc3_make_ok(0));
        }
    }
    // Session ni_id must STILL drain a small packet from its guaranteed private quota!
    uc3_put_be32(ni_frame.data() + 0, 2u);
    ni_frame[21] = 0x77;
    auto w_ni2 = buildHostPacket(UC3H_FRAME, 0, ni_frame);
    assert(send(ni_peer, w_ni2.data(), w_ni2.size(), 0) == ssize_t(w_ni2.size()));
    assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, ni_id, ni_gen, 0, {}), regs) ==
           uc3_make_ok(UC3_ACQ_FRAME));
    assert(regs[1] == 2u && mem.physPagePtr(kNonIdentPa)[1] == 0x77);

    // 5) Present DROPPED control flag reaches peer with UC3H_PRESENT_DROPPED.
    std::vector<uint8_t> pd_p(4);
    uc3_put_be32(pd_p.data(), 2u);
    assert(callBridge(b, buildReq(UC3_OP_PRESENT, UC3_PRESENT_DROPPED, ni_id, ni_gen, 0, pd_p), regs) ==
           uc3_make_ok(0));
    HostPkt pd_pkt = recvHostPacket(ni_peer);
    assert(pd_pkt.type == UC3H_PRESENT && pd_pkt.flags == UC3H_PRESENT_DROPPED &&
           uc3_get_be32(pd_pkt.payload.data()) == 2u);

    // 6) Transactional Focus: if new session fd already disconnected, old session still loses grant!
    assert(callBridge(b, buildReq(UC3_OP_FOCUS, 1, ni_id, ni_gen, 0, {}), regs) == uc3_make_ok(0));
    const uint32_t ni_grant = regs[1];
    assert(recvHostPacket(ni_peer).type == UC3H_FOCUS);
    // Re-arming clipboard updates req_id cleanly.
    assert(callBridge(b, buildReq(UC3_OP_CLIPBOARD, UC3_CLIP_ARM_COPY, ni_id, ni_gen, ni_grant, {}), regs) ==
           uc3_make_ok(0));
    assert(recvHostPacket(ni_peer).type == UC3H_CLIP_ARM_COPY);
    close(big[0].peer);
    assert(callBridge(b, buildReq(UC3_OP_FOCUS, 1, big[0].id, big[0].gen, 0, {}), regs) ==
           uc3_make_err(UC3_ERR_DISCONNECTED));
    // Old ni_grant must NOW be revoked even though big[0] focus failed on EPIPE!
    assert(callBridge(b, buildReq(UC3_OP_INPUT, UC3_INPUT_MODIFIERS, ni_id, ni_gen, ni_grant, std::vector<uint8_t>(2, 0)), regs) ==
           uc3_make_err(UC3_ERR_BAD_GRANT));

    for (int i = 0; i < 3; ++i) {
        assert(callBridge(b, buildReq(UC3_OP_CLOSE, 0, big[i].id, big[i].gen, 0, {}), regs) ==
               uc3_make_ok(0));
        if (i > 0) close(big[i].peer);
    }
    assert(callBridge(b, buildReq(UC3_OP_CLOSE, 0, ni_id, ni_gen, 0, {}), regs) == uc3_make_ok(0));
    close(ni_peer);

    auto buildResizePayload = [](uint32_t buf_addr, uint32_t buf_len, uint16_t w, uint16_t h,
                               uint16_t rb, uint8_t depth) {
        std::vector<uint8_t> p(16, 0);
        uc3_put_be32(p.data() + 0, buf_addr);
        uc3_put_be32(p.data() + 4, buf_len);
        uc3_put_be16(p.data() + 8, w);
        uc3_put_be16(p.data() + 10, h);
        uc3_put_be16(p.data() + 12, rb);
        p[14] = depth;
        return p;
    };

    // 7) Wave E P0 #1: Unified 2048x2048 limit (2048x600 accepted; 2049x600 / 2100x600 refused synchronously).
    constexpr uint32_t kResVa = 0x05500000u;
    constexpr uint32_t kRes2048Len = 2048u * 4u * 600u;
    constexpr uint32_t kRes2100Len = 2100u * 4u * 600u;
    mem.mapRange(kResVa, kRes2100Len, 0x10u);
    // Open with 2049x600 must refuse immediately.
    assert(callBridge(b,
                      buildReq(UC3_OP_OPEN, 0, 0, 0, 0,
                               buildOpenPayload(kResVa, kRes2100Len, 2049u, 600u, 2049u * 4u, 32, "lim-over")),
                      regs) == uc3_make_err(UC3_ERR_INVALID_ARG));
    // Open valid 512x384 -> Resize 2049x600 & 2100x600 must fail without changing gen or emitting UC3H_RESIZE.
    assert(callBridge(b,
                      buildReq(UC3_OP_OPEN, 0, 0, 0, 0,
                               buildOpenPayload(kResVa, kRes2048Len, kW, kH, kRb, 32, "lim-ok")),
                      regs) == uc3_make_ok(0));
    const uint32_t lim_id = regs[1];
    uint32_t lim_gen = regs[2];
    int lim_peer = accept(uc3_listener, nullptr, nullptr);
    assert(lim_peer >= 0 && recvHostPacket(lim_peer).type == UC3H_OPEN);
    assert(callBridge(b,
                      buildReq(UC3_OP_RESIZE, 0, lim_id, lim_gen, 0,
                               buildResizePayload(kResVa, kRes2100Len, 2049u, 600u, 2049u * 4u, 32)),
                      regs) == uc3_make_err(UC3_ERR_INVALID_ARG));
    assert(callBridge(b,
                      buildReq(UC3_OP_RESIZE, 0, lim_id, lim_gen, 0,
                               buildResizePayload(kResVa, kRes2100Len, 2100u, 600u, 2100u * 4u, 32)),
                      regs) == uc3_make_err(UC3_ERR_INVALID_ARG));
    // Verify no spurious UC3H_RESIZE was queued (set nonblocking briefly or peek via poll).
    uint8_t peek_b = 0;
    assert(recv(lim_peer, &peek_b, 1, MSG_DONTWAIT) < 0 && (errno == EAGAIN || errno == EWOULDBLOCK));
    // Valid 2048x600 resize must succeed and advance generation.
    assert(callBridge(b,
                      buildReq(UC3_OP_RESIZE, 0, lim_id, lim_gen, 0,
                               buildResizePayload(kResVa, kRes2048Len, 2048u, 600u, 2048u * 4u, 32)),
                      regs) == uc3_make_ok(0));
    lim_gen = regs[1];
    assert(recvHostPacket(lim_peer).type == UC3H_RESIZE);

    // 8) Wave E P0 #2: Two-session Clipboard PUT/GET isolation (logical + physical alias + post-Open peer remap).
    constexpr uint32_t kPeer2Va = 0x06200000u;
    mem.mapRange(kPeer2Va, kFbLen, 0x22u);
    assert(callBridge(b,
                      buildReq(UC3_OP_OPEN, 0, 0, 0, 0,
                               buildOpenPayload(kPeer2Va, kFbLen, kW, kH, kRb, 32, "clip-peer")),
                      regs) == uc3_make_ok(0));
    const uint32_t p2_id = regs[1], p2_gen = regs[2];
    int p2_peer = accept(uc3_listener, nullptr, nullptr);
    assert(p2_peer >= 0 && recvHostPacket(p2_peer).type == UC3H_OPEN);

    assert(callBridge(b, buildReq(UC3_OP_FOCUS, 1, lim_id, lim_gen, 0, {}), regs) == uc3_make_ok(0));
    const uint32_t lim_grant = regs[1];
    assert(recvHostPacket(lim_peer).type == UC3H_FOCUS);

    // Clip PUT reading from p2's logical buffer -> refused; zero UC3H_CLIP_PUT sent.
    std::vector<uint8_t> cput_bad(8);
    uc3_put_be32(cput_bad.data() + 0, kPeer2Va);
    uc3_put_be32(cput_bad.data() + 4, 16u);
    assert(callBridge(b, buildReq(UC3_OP_CLIPBOARD, UC3_CLIP_PUT, lim_id, lim_gen, lim_grant, cput_bad), regs) ==
           uc3_make_err(UC3_ERR_INVALID_BUFFER));
    assert(recv(lim_peer, &peek_b, 1, MSG_DONTWAIT) < 0 && (errno == EAGAIN || errno == EWOULDBLOCK));

    // Arm + deliver clip_data to lim_id, then refuse GET targeting p2's buffer (or physical alias).
    assert(callBridge(b, buildReq(UC3_OP_CLIPBOARD, UC3_CLIP_ARM_COPY, lim_id, lim_gen, lim_grant, {}), regs) ==
           uc3_make_ok(0));
    const uint16_t lim_clip_req = uint16_t(regs[1]);
    assert(recvHostPacket(lim_peer).type == UC3H_CLIP_ARM_COPY);
    std::vector<uint8_t> secret_clip = {'s', 'e', 'c', 'r', 'e', 't'};
    auto w_clip = buildHostPacket(UC3H_CLIP_DATA, lim_clip_req, secret_clip);
    assert(send(lim_peer, w_clip.data(), w_clip.size(), 0) == ssize_t(w_clip.size()));
    assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, lim_id, lim_gen, 0, {}), regs) ==
           uc3_make_ok(UC3_ACQ_CLIP_READY));

    std::vector<uint8_t> cget_bad(8);
    uc3_put_be32(cget_bad.data() + 0, kPeer2Va);
    uc3_put_be32(cget_bad.data() + 4, 64u);
    assert(callBridge(b, buildReq(UC3_OP_CLIPBOARD, UC3_CLIP_GET, lim_id, lim_gen, lim_grant, cget_bad), regs) ==
           uc3_make_err(UC3_ERR_INVALID_BUFFER));
    mem.assertFill(kPeer2Va, 0x22u);

    constexpr uint32_t kPeer2Alias = 0x25000000u;
    mem.mapRange(kPeer2Alias, MockGuestMemory::kPageSize, 0x55u);
    mem.mapAlias(kPeer2Alias, kPeer2Va);
    uc3_put_be32(cput_bad.data() + 0, kPeer2Alias);
    assert(callBridge(b, buildReq(UC3_OP_CLIPBOARD, UC3_CLIP_PUT, lim_id, lim_gen, lim_grant, cput_bad), regs) ==
           uc3_make_err(UC3_ERR_INVALID_BUFFER));
    uc3_put_be32(cget_bad.data() + 0, kPeer2Alias);
    assert(callBridge(b, buildReq(UC3_OP_CLIPBOARD, UC3_CLIP_GET, lim_id, lim_gen, lim_grant, cget_bad), regs) ==
           uc3_make_err(UC3_ERR_INVALID_BUFFER));

    // Post-Open peer remap: move p2's page 0 onto kNewPeerPhysPa and verify live detection for Frame & Clip.
    constexpr uint32_t kNewPeerPhysPa = 0x06400000u;
    constexpr uint32_t kNewAliasVa = 0x26000000u;
    mem.mapDirectPhys(kNewPeerPhysPa, MockGuestMemory::kPageSize, 0x99u);
    mem.mapAlias(kPeer2Va, kNewPeerPhysPa);
    mem.mapRange(kNewAliasVa, MockGuestMemory::kPageSize, 0x55u);
    mem.mapAlias(kNewAliasVa, kNewPeerPhysPa);
    uc3_put_be32(cput_bad.data() + 0, kNewAliasVa);
    assert(callBridge(b, buildReq(UC3_OP_CLIPBOARD, UC3_CLIP_PUT, lim_id, lim_gen, lim_grant, cput_bad), regs) ==
           uc3_make_err(UC3_ERR_INVALID_BUFFER));
    uc3_put_be32(cget_bad.data() + 0, kNewAliasVa);
    assert(callBridge(b, buildReq(UC3_OP_CLIPBOARD, UC3_CLIP_GET, lim_id, lim_gen, lim_grant, cget_bad), regs) ==
           uc3_make_err(UC3_ERR_INVALID_BUFFER));
    // Also verify lim's own frame write rejects if lim page 0 is aliased onto p2's new live backing page!
    mem.mapAlias(kResVa, kNewPeerPhysPa);
    std::vector<uint8_t> bad_frame(12 + 8 + 4, 0);
    uc3_put_be32(bad_frame.data() + 0, 1u);
    uc3_put_be16(bad_frame.data() + 4, 2048u);
    uc3_put_be16(bad_frame.data() + 6, 600u);
    uc3_put_be16(bad_frame.data() + 10, 1);
    uc3_put_be16(bad_frame.data() + 16, 1);
    uc3_put_be16(bad_frame.data() + 18, 1);
    auto w_badf = buildHostPacket(UC3H_FRAME, 1u, bad_frame);
    assert(send(lim_peer, w_badf.data(), w_badf.size(), 0) == ssize_t(w_badf.size()));
    assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, lim_id, lim_gen, 0, {}), regs) ==
           uc3_make_err(UC3_ERR_INVALID_BUFFER));
    mem.assertFill(kNewPeerPhysPa, 0x99u);
    mem.va_to_pa.erase(kResVa);
    mem.va_to_pa.erase(kPeer2Va);
    mem.va_to_pa.erase(kPeer2Alias);
    mem.va_to_pa.erase(kNewAliasVa);

    // 9) Wave E P0 #3: UC3H_CLOSED reason propagation (0, 1, 2, 3) and malformed 2-byte CLOSED -> 1.
    constexpr uint32_t kClsVa = 0x06500000u;
    mem.mapRange(kClsVa, kFbLen, 0x10u);
    const uint32_t reasons[4] = {
        UC3_CLOSE_APP_EXIT_OK,
        UC3_CLOSE_ERROR,
        UC3_CLOSE_APP_FAILED,
        UC3_CLOSE_TRANSPORT_EOF,
    };
    for (uint32_t r : reasons) {
        assert(callBridge(b,
                          buildReq(UC3_OP_OPEN, 0, 0, 0, 0,
                                   buildOpenPayload(kClsVa, kFbLen, kW, kH, kRb, 32, "cls-r")),
                          regs) == uc3_make_ok(0));
        const uint32_t cid = regs[1], cgen = regs[2];
        int cpeer = accept(uc3_listener, nullptr, nullptr);
        assert(cpeer >= 0 && recvHostPacket(cpeer).type == UC3H_OPEN);
        std::vector<uint8_t> rp(4);
        uc3_put_be32(rp.data(), r);
        auto w_cls = buildHostPacket(UC3H_CLOSED, 0, rp);
        assert(send(cpeer, w_cls.data(), w_cls.size(), 0) == ssize_t(w_cls.size()));
        close(cpeer);
        assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, cid, cgen, 0, {}), regs) ==
               uc3_make_ok(UC3_ACQ_CLOSED));
        assert(regs[1] == r);
        assert(callBridge(b, buildReq(UC3_OP_CLOSE, 0, cid, cgen, 0, {}), regs) == uc3_make_ok(0));
    }
    // Malformed 2-byte UC3H_CLOSED must map to UC3_CLOSE_ERROR (1), never 0.
    assert(callBridge(b,
                      buildReq(UC3_OP_OPEN, 0, 0, 0, 0,
                               buildOpenPayload(kClsVa, kFbLen, kW, kH, kRb, 32, "cls-bad")),
                      regs) == uc3_make_ok(0));
    {
        const uint32_t cid = regs[1], cgen = regs[2];
        int cpeer = accept(uc3_listener, nullptr, nullptr);
        assert(cpeer >= 0 && recvHostPacket(cpeer).type == UC3H_OPEN);
        std::vector<uint8_t> bad2 = {0x00, 0x00};
        auto w_cls = buildHostPacket(UC3H_CLOSED, 0, bad2);
        assert(send(cpeer, w_cls.data(), w_cls.size(), 0) == ssize_t(w_cls.size()));
        close(cpeer);
        assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, cid, cgen, 0, {}), regs) ==
               uc3_make_ok(UC3_ACQ_CLOSED));
        assert(regs[1] == UC3_CLOSE_ERROR);
        assert(callBridge(b, buildReq(UC3_OP_CLOSE, 0, cid, cgen, 0, {}), regs) == uc3_make_ok(0));
    }

    assert(callBridge(b, buildReq(UC3_OP_CLOSE, 0, p2_id, p2_gen, 0, {}), regs) == uc3_make_ok(0));
    close(p2_peer);
    assert(callBridge(b, buildReq(UC3_OP_CLOSE, 0, lim_id, lim_gen, 0, {}), regs) == uc3_make_ok(0));
    close(lim_peer);

    // 10) Wave E P1: Stale-frame UC3H_PRESENT_DROPPED BUSY retry recovers after TX drains.
    assert(callBridge(b,
                      buildReq(UC3_OP_OPEN, 0, 0, 0, 0,
                               buildOpenPayload(kResVa, kFbLen, kW, kH, kRb, 32, "stale-busy")),
                      regs) == uc3_make_ok(0));
    const uint32_t sb_id = regs[1];
    uint32_t sb_gen = regs[2];
    int sb_peer = accept(uc3_listener, nullptr, nullptr);
    assert(sb_peer >= 0 && recvHostPacket(sb_peer).type == UC3H_OPEN);
    int small_rcv = 4096;
    setsockopt(sb_peer, SOL_SOCKET, SO_RCVBUF, &small_rcv, sizeof small_rcv);
    assert(callBridge(b, buildReq(UC3_OP_RESIZE, 0, sb_id, sb_gen, 0,
                                  buildResizePayload(kResVa, kFbLen, kW, kH, kRb, 32)),
                      regs) == uc3_make_ok(0));
    sb_gen = regs[1];
    // Saturate 2 MiB TX queue via UC3_CLIP_PUT (64 KiB each) until UC3_ERR_BUSY.
    assert(callBridge(b, buildReq(UC3_OP_FOCUS, 1, sb_id, sb_gen, 0, {}), regs) == uc3_make_ok(0));
    const uint32_t sb_grant = regs[1];
    constexpr uint32_t kBigClipVa = 0x06600000u;
    mem.mapRange(kBigClipVa, UC3_CLIP_MAX_BYTES, 0x41u);
    std::vector<uint8_t> cput64(8);
    uc3_put_be32(cput64.data() + 0, kBigClipVa);
    uc3_put_be32(cput64.data() + 4, UC3_CLIP_MAX_BYTES);
    bool hit_tx_busy = false;
    for (int i = 0; i < 256; ++i) {
        if (callBridge(b, buildReq(UC3_OP_CLIPBOARD, UC3_CLIP_PUT, sb_id, sb_gen, sb_grant, cput64), regs) ==
            uc3_make_err(UC3_ERR_BUSY)) {
            hit_tx_busy = true;
            break;
        }
    }
    assert(hit_tx_busy);
    // Top off remaining < 64 KiB headroom below (kMaxTxQueue - kControlReserve) with small CLIP_PUT,
    // then fill the 2 MiB control reserve itself with UC3_OP_PAUSE until UC3_ERR_BUSY.
    std::vector<uint8_t> cput64b(8);
    uc3_put_be32(cput64b.data() + 0, kBigClipVa);
    uc3_put_be32(cput64b.data() + 4, 64u);
    for (int i = 0; i < 1200; ++i) {
        if (callBridge(b, buildReq(UC3_OP_CLIPBOARD, UC3_CLIP_PUT, sb_id, sb_gen, sb_grant, cput64b), regs) ==
            uc3_make_err(UC3_ERR_BUSY)) {
            break;
        }
    }
    bool hit_ctrl_busy = false;
    for (int i = 0; i < 512; ++i) {
        if (callBridge(b, buildReq(UC3_OP_PAUSE, 0, sb_id, sb_gen, 0, {}), regs) ==
            uc3_make_err(UC3_ERR_BUSY)) {
            hit_ctrl_busy = true;
            break;
        }
    }
    assert(hit_ctrl_busy);
    // Enqueue 3 consecutive stale frames (revs 99, 100, 101) while TX + control reserve are full:
    // the bounded stale-drop queue must preserve all 3 revisions and flush them in FIFO order.
    std::vector<uint8_t> stale_f(12 + 8 + 4, 0);
    uc3_put_be16(stale_f.data() + 4, kW);
    uc3_put_be16(stale_f.data() + 6, kH);
    for (uint32_t srev : {99u, 100u, 101u}) {
        uc3_put_be32(stale_f.data() + 0, srev);
        auto w_stale = buildHostPacket(UC3H_FRAME, 0u /* stale seq != 1 */, stale_f);
        assert(send(sb_peer, w_stale.data(), w_stale.size(), 0) == ssize_t(w_stale.size()));
    }
    assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, sb_id, sb_gen, 0, {}), regs) == uc3_make_ok(0));
    // Verify deferred drop acks are NOT queued yet until control reserve drains;
    // drain queued packets until a PAUSE drains (control reserve free), then Acquire flushes drop acks.
    int pre_drain_pkts = 0;
    for (int i = 0; i < 2000; ++i) {
        HostPkt hp = recvHostPacket(sb_peer);
        ++pre_drain_pkts;
        assert(!(hp.type == UC3H_PRESENT && (hp.flags & UC3H_PRESENT_DROPPED)));
        assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, sb_id, sb_gen, 0, {}), regs) == uc3_make_ok(0));
        if (hp.type == UC3H_PAUSE) break;
    }
    assert(pre_drain_pkts > 0);
    std::vector<uint32_t> saw_stale_drops;
    for (int i = 0; i < 2000 && saw_stale_drops.size() < 3u; ++i) {
        HostPkt hp = recvHostPacket(sb_peer);
        if (hp.type == UC3H_PRESENT && (hp.flags & UC3H_PRESENT_DROPPED) &&
            hp.payload.size() == 4) {
            saw_stale_drops.push_back(uc3_get_be32(hp.payload.data()));
        }
        assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, sb_id, sb_gen, 0, {}), regs) == uc3_make_ok(0));
    }
    assert((saw_stale_drops == std::vector<uint32_t>{99u, 100u, 101u}));
    assert(callBridge(b, buildReq(UC3_OP_CLOSE, 0, sb_id, sb_gen, 0, {}), regs) == uc3_make_ok(0));
    close(sb_peer);

    // 11) Wave E P1 #4: Exact 4-slot 2048x2048x32bpp (16 MiB + 28B each) 64 MiB round-robin saturation!
    constexpr uint32_t kSatFbLen = 2048u * 4u * 2048u; // 16 MiB
    constexpr uint32_t kSatPlen = 12u + 8u + kSatFbLen; // frame + rect + pixels = 16 MiB + 20
    const uint32_t sat_addrs[4] = {0x0b800000u, 0x0c800000u, 0x0d800000u, 0x0e800000u};
    for (int phase = 0; phase < 2; ++phase) {
        struct SatSlot { uint32_t id, gen; int peer; };
        SatSlot sat[4]{};
        for (int i = 0; i < 4; ++i) {
            mem.mapRange(sat_addrs[i], kSatFbLen, 0x11u);
            assert(callBridge(b,
                              buildReq(UC3_OP_OPEN, 0, 0, 0, 0,
                                       buildOpenPayload(sat_addrs[i], kSatFbLen, 2048u, 2048u, 2048u * 4u, 32, "sat4")),
                              regs) == uc3_make_ok(0));
            sat[i] = {regs[1], regs[2], accept(uc3_listener, nullptr, nullptr)};
            assert(sat[i].peer >= 0 && recvHostPacket(sat[i].peer).type == UC3H_OPEN);
            int pbuf = 4 * 1024 * 1024;
            setsockopt(sat[i].peer, SOL_SOCKET, SO_SNDBUF, &pbuf, sizeof pbuf);
        }
        // Build exact 4 MiB chunks summing to 16 MiB per slot (= 64 MiB total, leaving every slot 28 bytes short).
        std::vector<uint8_t> first_4m(4u * 1024u * 1024u, 0x33u);
        uc3_put_be16(first_4m.data() + 0, UC3H_FRAME);
        uc3_put_be16(first_4m.data() + 2, 0u);
        uc3_put_be32(first_4m.data() + 4, kSatPlen);
        uc3_put_be32(first_4m.data() + UC3_HOST_HDR_LEN + 0, uint32_t(phase + 1)); // rev
        uc3_put_be16(first_4m.data() + UC3_HOST_HDR_LEN + 4, 2048u);
        uc3_put_be16(first_4m.data() + UC3_HOST_HDR_LEN + 6, 2048u);
        uc3_put_be16(first_4m.data() + UC3_HOST_HDR_LEN + 8, UC3H_FRAME_FULL);
        uc3_put_be16(first_4m.data() + UC3_HOST_HDR_LEN + 10, 1u);
        uc3_put_be16(first_4m.data() + UC3_HOST_HDR_LEN + 12, 0u);
        uc3_put_be16(first_4m.data() + UC3_HOST_HDR_LEN + 14, 0u);
        uc3_put_be16(first_4m.data() + UC3_HOST_HDR_LEN + 16, 2048u);
        uc3_put_be16(first_4m.data() + UC3_HOST_HDR_LEN + 18, 2048u);
        std::vector<uint8_t> mid_4m(4u * 1024u * 1024u, 0x33u);
        auto send_exact = [](int fd, const uint8_t *buf, size_t n) {
            size_t sent = 0;
            while (sent < n) {
                ssize_t w = send(fd, buf + sent, n - sent, 0);
                assert(w > 0);
                sent += size_t(w);
            }
        };
        for (int round = 0; round < 4; ++round) {
            for (int i = 0; i < 4; ++i) {
                const auto &chunk = (round == 0) ? first_4m : mid_4m;
                send_exact(sat[i].peer, chunk.data(), chunk.size());
                assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, sat[i].id, sat[i].gen, 0, {}), regs) ==
                       uc3_make_ok(0));
            }
        }
        // All 4 slots are now at 16 MiB (total = 64 MiB, each 28 bytes short)!
        std::vector<uint8_t> tail28(28u, 0x7Cu);
        if (phase == 0) {
            // Phase 0: all peers send final 28B -> deterministic completer finishes and unblocks all 4!
            for (int i = 0; i < 4; ++i) send_exact(sat[i].peer, tail28.data(), tail28.size());
            for (int i = 0; i < 4; ++i) {
                assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, sat[i].id, sat[i].gen, 0, {}), regs) ==
                       uc3_make_ok(UC3_ACQ_FRAME | UC3_ACQ_FULL));
                assert(regs[1] == uint32_t(phase + 1));
            }
        } else {
            // Phase 1 (Wave F P1): sat[0] stops polling Acquire (FD kept open, 28B short).
            // Never call Acquire on sat[0]; active slots sat[1..3] must finish cleanly via
            // bounded 4 MiB completion reserve while peak occupancy stays <= 68 MiB.
            size_t peak_rx = b.total_rx_buffered();
            assert(peak_rx <= 64u * 1024u * 1024u);
            for (int i = 1; i < 4; ++i) send_exact(sat[i].peer, tail28.data(), tail28.size());
            for (int i = 1; i < 4; ++i) {
                const uint32_t r =
                    callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, sat[i].id, sat[i].gen, 0, {}), regs);
                if (b.total_rx_buffered() > peak_rx) peak_rx = b.total_rx_buffered();
                assert(r == uc3_make_ok(UC3_ACQ_FRAME | UC3_ACQ_FULL));
                assert(regs[1] == uint32_t(phase + 1));
            }
            assert(peak_rx <= 68u * 1024u * 1024u);
            // Verify unpolled stalled sat[0] (still holding 16 MiB > private floor while total >= 32 MiB
            // if re-pressured) is evicted once sibling Acquire polls cross kMaxStalledGlobalPolls (64).
            // First test small packet on sat[1] succeeds immediately!
            std::vector<uint8_t> small2(12 + 8 + 4, 0x55u);
            uc3_put_be32(small2.data() + 0, 9u);
            uc3_put_be16(small2.data() + 4, 2048u);
            uc3_put_be16(small2.data() + 6, 2048u);
            uc3_put_be16(small2.data() + 8, 0u);
            uc3_put_be16(small2.data() + 10, 1u);
            uc3_put_be16(small2.data() + 12, 0u);
            uc3_put_be16(small2.data() + 14, 0u);
            uc3_put_be16(small2.data() + 16, 1u);
            uc3_put_be16(small2.data() + 18, 1u);
            auto w_sm = buildHostPacket(UC3H_FRAME, 0u, small2);
            send_exact(sat[1].peer, w_sm.data(), w_sm.size());
            assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, sat[1].id, sat[1].gen, 0, {}), regs) ==
                   uc3_make_ok(UC3_ACQ_FRAME));
            assert(regs[1] == 9u);

            // Now push sat[1] to 16 MiB too so total_rx_buffered_ >= 32 MiB, then poll sat[1] 70 times
            // without ever polling sat[0]; sibling polls must evict stalled unpolled sat[0] cleanly.
            for (int r = 0; r < 4; ++r) {
                const auto &chunk = (r == 0) ? first_4m : mid_4m;
                send_exact(sat[1].peer, chunk.data(), chunk.size());
                assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, sat[1].id, sat[1].gen, 0, {}), regs) ==
                       uc3_make_ok(0));
            }
            assert(b.total_rx_buffered() >= 32u * 1024u * 1024u);
            for (int p = 0; p < 70; ++p) {
                assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, sat[2].id, sat[2].gen, 0, {}), regs) ==
                       uc3_make_ok(0));
            }
            // Deliver sat[1] tail; sat[0] was evicted so total_rx_buffered_ is just ~16 MiB!
            send_exact(sat[1].peer, tail28.data(), tail28.size());
            assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, sat[1].id, sat[1].gen, 0, {}), regs) ==
                   uc3_make_ok(UC3_ACQ_FRAME | UC3_ACQ_FULL));
            assert(b.total_rx_buffered() == 0u);
            assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, sat[0].id, sat[0].gen, 0, {}), regs) ==
                   uc3_make_ok(UC3_ACQ_CLOSED));
            assert(regs[1] == UC3_CLOSE_TRANSPORT_EOF);
        }
        for (int i = 0; i < 4; ++i) {
            assert(callBridge(b, buildReq(UC3_OP_CLOSE, 0, sat[i].id, sat[i].gen, 0, {}), regs) ==
                   uc3_make_ok(0));
            close(sat[i].peer);
        }
    }

    // 12) Wave F P1: Failed Present write with UC3H_CLOSED(0) waiting in kernel recv queue
    // preserves clean close status 0 for subsequent Acquire.
    {
        assert(callBridge(b,
                          buildReq(UC3_OP_OPEN, 0, 0, 0, 0,
                                   buildOpenPayload(kResVa, kFbLen, kW, kH, kRb, 32, "present-close0")),
                          regs) == uc3_make_ok(0));
        const uint32_t pc_id = regs[1], pc_gen = regs[2];
        int pc_peer = accept(uc3_listener, nullptr, nullptr);
        assert(pc_peer >= 0 && recvHostPacket(pc_peer).type == UC3H_OPEN);

        std::vector<uint8_t> f1(12 + 8 + 4, 0x22u);
        uc3_put_be32(f1.data() + 0, 1u);
        uc3_put_be16(f1.data() + 4, kW);
        uc3_put_be16(f1.data() + 6, kH);
        uc3_put_be16(f1.data() + 8, 0u);
        uc3_put_be16(f1.data() + 10, 1u);
        uc3_put_be16(f1.data() + 12, 0u);
        uc3_put_be16(f1.data() + 14, 0u);
        uc3_put_be16(f1.data() + 16, 1u);
        uc3_put_be16(f1.data() + 18, 1u);
        auto wf = buildHostPacket(UC3H_FRAME, 0u, f1);
        assert(send(pc_peer, wf.data(), wf.size(), 0) == ssize_t(wf.size()));
        assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, pc_id, pc_gen, 0, {}), regs) ==
               uc3_make_ok(UC3_ACQ_FRAME));
        assert(regs[1] == 1u);

        // Now send UC3H_CLOSED(0) and close pc_peer so UC3H_CLOSED(0) sits unread in kernel RX
        // while Present hits EPIPE on send().
        uint8_t reason0[4] = {0, 0, 0, 0};
        auto wc = buildHostPacket(UC3H_CLOSED, 0u, std::vector<uint8_t>(reason0, reason0 + 4));
        assert(send(pc_peer, wc.data(), wc.size(), 0) == ssize_t(wc.size()));
        close(pc_peer);
        std::vector<uint8_t> preq(4);
        uc3_put_be32(preq.data(), 1u);
        assert(callBridge(b, buildReq(UC3_OP_PRESENT, 0, pc_id, pc_gen, 0, preq), regs) ==
               uc3_make_err(UC3_ERR_DISCONNECTED));
        assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, pc_id, pc_gen, 0, {}), regs) ==
               uc3_make_ok(UC3_ACQ_CLOSED));
        assert(regs[1] == UC3_CLOSE_APP_EXIT_OK);
        assert(callBridge(b, buildReq(UC3_OP_CLOSE, 0, pc_id, pc_gen, 0, {}), regs) ==
               uc3_make_ok(0));
    }

    // 13) Wave G P0: Six continuously readable 2048x2048x32 full packets (16 MiB + 28 B each)
    // polled round-robin all complete without starvation, closure, or exceeding 68 MiB ceiling.
    {
        auto make_nonblock = [](int fd) {
            int flags = fcntl(fd, F_GETFL, 0);
            assert(flags >= 0 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0);
        };
        auto pump_send = [](int fd, const std::vector<uint8_t> &buf, uint64_t &off, size_t max_chunk) {
            const size_t limit = std::min(max_chunk, buf.size() - size_t(off));
            size_t pushed = 0;
            while (pushed < limit) {
                ssize_t w = send(fd, buf.data() + off + pushed, limit - pushed, 0);
                if (w > 0) {
                    pushed += size_t(w);
                } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    break;
                } else {
                    assert(w > 0);
                }
            }
            off += pushed;
        };
        struct BigSlot { uint32_t id, gen; int peer; uint64_t off; bool done; std::vector<uint8_t> pkt; };
        BigSlot big[6]{};
        for (int i = 0; i < 6; ++i) {
            const uint32_t va = 0x05800000u + uint32_t(i) * 0x01000000u;
            mem.mapRange(va, kSatFbLen, 0x11u);
            assert(callBridge(b,
                              buildReq(UC3_OP_OPEN, 0, 0, 0, 0,
                                       buildOpenPayload(va, kSatFbLen, 2048u, 2048u, 2048u * 4u, 32, "six-active")),
                              regs) == uc3_make_ok(0));
            big[i].id = regs[1];
            big[i].gen = regs[2];
            big[i].peer = accept(uc3_listener, nullptr, nullptr);
            assert(big[i].peer >= 0 && recvHostPacket(big[i].peer).type == UC3H_OPEN);
            int pbuf = 4 * 1024 * 1024;
            setsockopt(big[i].peer, SOL_SOCKET, SO_SNDBUF, &pbuf, sizeof pbuf);
            make_nonblock(big[i].peer);
            big[i].pkt.resize(UC3_HOST_HDR_LEN + kSatPlen, 0x3Au);
            uc3_put_be16(big[i].pkt.data() + 0, UC3H_FRAME);
            uc3_put_be16(big[i].pkt.data() + 2, 0u);
            uc3_put_be32(big[i].pkt.data() + 4, kSatPlen);
            uc3_put_be32(big[i].pkt.data() + UC3_HOST_HDR_LEN + 0, uint32_t(100 + i));
            uc3_put_be16(big[i].pkt.data() + UC3_HOST_HDR_LEN + 4, 2048u);
            uc3_put_be16(big[i].pkt.data() + UC3_HOST_HDR_LEN + 6, 2048u);
            uc3_put_be16(big[i].pkt.data() + UC3_HOST_HDR_LEN + 8, UC3H_FRAME_FULL);
            uc3_put_be16(big[i].pkt.data() + UC3_HOST_HDR_LEN + 10, 1u);
            uc3_put_be16(big[i].pkt.data() + UC3_HOST_HDR_LEN + 12, 0u);
            uc3_put_be16(big[i].pkt.data() + UC3_HOST_HDR_LEN + 14, 0u);
            uc3_put_be16(big[i].pkt.data() + UC3_HOST_HDR_LEN + 16, 2048u);
            uc3_put_be16(big[i].pkt.data() + UC3_HOST_HDR_LEN + 18, 2048u);
        }
        int done_cnt = 0;
        for (int round = 0; round < 64 && done_cnt < 6; ++round) {
            for (int i = 0; i < 6; ++i) {
                if (big[i].done) continue;
                pump_send(big[i].peer, big[i].pkt, big[i].off, 4u * 1024u * 1024u);
                const uint32_t r = callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, big[i].id, big[i].gen, 0, {}), regs);
                assert(b.total_rx_buffered() <= 68u * 1024u * 1024u);
                assert(b.peak_rx_buffered() <= 68u * 1024u * 1024u);
                if (r == uc3_make_ok(UC3_ACQ_FRAME | UC3_ACQ_FULL)) {
                    assert(regs[1] == uint32_t(100 + i));
                    big[i].done = true;
                    ++done_cnt;
                } else {
                    assert(r == uc3_make_ok(0));
                }
            }
        }
        assert(done_cnt == 6);
        assert(b.total_rx_buffered() == 0u);
        assert(b.peak_rx_buffered() <= 68u * 1024u * 1024u);
        for (int i = 0; i < 6; ++i) {
            assert(callBridge(b, buildReq(UC3_OP_CLOSE, 0, big[i].id, big[i].gen, 0, {}), regs) ==
                   uc3_make_ok(0));
            close(big[i].peer);
        }
    }

    // 14) Wave G P0: Four 16 MiB partial packets + nine 512 KiB late arrivals stay <= 68 MiB
    // strictly inside rxAppend() (measured via peak_rx_buffered()) while finisher completes.
    {
        auto make_nb = [](int fd) {
            int flags = fcntl(fd, F_GETFL, 0);
            assert(flags >= 0 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0);
        };
        auto pump_send = [](int fd, const std::vector<uint8_t> &buf, uint64_t &off, size_t max_chunk) {
            const size_t limit = std::min(max_chunk, buf.size() - size_t(off));
            size_t pushed = 0;
            while (pushed < limit) {
                ssize_t w = send(fd, buf.data() + off + pushed, limit - pushed, 0);
                if (w > 0) pushed += size_t(w);
                else if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                else assert(w > 0);
            }
            off += pushed;
        };
        struct S { uint32_t id, gen; int peer; uint64_t off; };
        S four[4]{};
        std::vector<uint8_t> pkt16(UC3_HOST_HDR_LEN + kSatPlen - 28u, 0x42u);
        uc3_put_be16(pkt16.data() + 0, UC3H_FRAME);
        uc3_put_be16(pkt16.data() + 2, 0u);
        uc3_put_be32(pkt16.data() + 4, kSatPlen);
        uc3_put_be32(pkt16.data() + UC3_HOST_HDR_LEN + 0, 200u);
        uc3_put_be16(pkt16.data() + UC3_HOST_HDR_LEN + 4, 2048u);
        uc3_put_be16(pkt16.data() + UC3_HOST_HDR_LEN + 6, 2048u);
        uc3_put_be16(pkt16.data() + UC3_HOST_HDR_LEN + 8, UC3H_FRAME_FULL);
        uc3_put_be16(pkt16.data() + UC3_HOST_HDR_LEN + 10, 1u);
        uc3_put_be16(pkt16.data() + UC3_HOST_HDR_LEN + 12, 0u);
        uc3_put_be16(pkt16.data() + UC3_HOST_HDR_LEN + 14, 0u);
        uc3_put_be16(pkt16.data() + UC3_HOST_HDR_LEN + 16, 2048u);
        uc3_put_be16(pkt16.data() + UC3_HOST_HDR_LEN + 18, 2048u);
        for (int i = 0; i < 4; ++i) {
            const uint32_t va = 0x05800000u + uint32_t(i) * 0x01000000u;
            mem.mapRange(va, kSatFbLen, 0x11u);
            assert(callBridge(b,
                              buildReq(UC3_OP_OPEN, 0, 0, 0, 0,
                                       buildOpenPayload(va, kSatFbLen, 2048u, 2048u, 2048u * 4u, 32, "four-part")),
                              regs) == uc3_make_ok(0));
            four[i] = {regs[1], regs[2], accept(uc3_listener, nullptr, nullptr), 0u};
            assert(four[i].peer >= 0 && recvHostPacket(four[i].peer).type == UC3H_OPEN);
            int pbuf = 4 * 1024 * 1024;
            setsockopt(four[i].peer, SOL_SOCKET, SO_SNDBUF, &pbuf, sizeof pbuf);
            make_nb(four[i].peer);
        }
        for (int round = 0; round < 5; ++round) {
            for (int i = 0; i < 4; ++i) {
                pump_send(four[i].peer, pkt16, four[i].off, 4u * 1024u * 1024u);
                assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, four[i].id, four[i].gen, 0, {}), regs) ==
                       uc3_make_ok(0));
            }
        }
        assert(b.total_rx_buffered() >= 60u * 1024u * 1024u);

        // Open 9 small 512x384 sessions and feed 512 KiB of incomplete 768 KiB packets each.
        // peak_rx_buffered() tracked inside rxAppend() must remain strictly <= 68 MiB!
        constexpr uint32_t kSmLen = 512u * 384u * 4u;
        S late[9]{};
        std::vector<uint8_t> part512(512u * 1024u, 0x5Au);
        uc3_put_be16(part512.data() + 0, UC3H_FRAME);
        uc3_put_be16(part512.data() + 2, 0u);
        uc3_put_be32(part512.data() + 4, 12u + 8u + kSmLen);
        uc3_put_be32(part512.data() + UC3_HOST_HDR_LEN + 0, 1u);
        uc3_put_be16(part512.data() + UC3_HOST_HDR_LEN + 4, 512u);
        uc3_put_be16(part512.data() + UC3_HOST_HDR_LEN + 6, 384u);
        uc3_put_be16(part512.data() + UC3_HOST_HDR_LEN + 8, UC3H_FRAME_FULL);
        uc3_put_be16(part512.data() + UC3_HOST_HDR_LEN + 10, 1u);
        uc3_put_be16(part512.data() + UC3_HOST_HDR_LEN + 12, 0u);
        uc3_put_be16(part512.data() + UC3_HOST_HDR_LEN + 14, 0u);
        uc3_put_be16(part512.data() + UC3_HOST_HDR_LEN + 16, 512u);
        uc3_put_be16(part512.data() + UC3_HOST_HDR_LEN + 18, 384u);
        for (int i = 0; i < 9; ++i) {
            const uint32_t va = 0x09800000u + uint32_t(i) * 0x00100000u;
            mem.mapRange(va, kSmLen, 0x22u);
            assert(callBridge(b,
                              buildReq(UC3_OP_OPEN, 0, 0, 0, 0,
                                       buildOpenPayload(va, kSmLen, 512u, 384u, 512u * 4u, 32, "late-small")),
                              regs) == uc3_make_ok(0));
            late[i] = {regs[1], regs[2], accept(uc3_listener, nullptr, nullptr), 0u};
            assert(late[i].peer >= 0 && recvHostPacket(late[i].peer).type == UC3H_OPEN);
            int pbuf = 1024 * 1024;
            setsockopt(late[i].peer, SOL_SOCKET, SO_SNDBUF, &pbuf, sizeof pbuf);
            make_nb(late[i].peer);
            pump_send(late[i].peer, part512, late[i].off, part512.size());
            assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, late[i].id, late[i].gen, 0, {}), regs) ==
                   uc3_make_ok(0));
            assert(b.total_rx_buffered() <= 68u * 1024u * 1024u);
            assert(b.peak_rx_buffered() <= 68u * 1024u * 1024u);
        }
        // Complete four[0] (draining any remaining bytes + final 28B) cleanly under cap!
        std::vector<uint8_t> pkt16_full(UC3_HOST_HDR_LEN + kSatPlen, 0x42u);
        memcpy(pkt16_full.data(), pkt16.data(), pkt16.size());
        bool four0_done = false;
        for (int r = 0; r < 10 && !four0_done; ++r) {
            pump_send(four[0].peer, pkt16_full, four[0].off, 4u * 1024u * 1024u);
            const uint32_t rv = callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, four[0].id, four[0].gen, 0, {}), regs);
            assert(b.peak_rx_buffered() <= 68u * 1024u * 1024u);
            if (rv == uc3_make_ok(UC3_ACQ_FRAME | UC3_ACQ_FULL)) four0_done = true;
            else assert(rv == uc3_make_ok(0));
        }
        assert(four0_done);
        for (int i = 0; i < 9; ++i) {
            assert(callBridge(b, buildReq(UC3_OP_CLOSE, 0, late[i].id, late[i].gen, 0, {}), regs) ==
                   uc3_make_ok(0));
            close(late[i].peer);
        }
        for (int i = 0; i < 4; ++i) {
            assert(callBridge(b, buildReq(UC3_OP_CLOSE, 0, four[i].id, four[i].gen, 0, {}), regs) ==
                   uc3_make_ok(0));
            close(four[i].peer);
        }
    }

    // 15) Wave G P0: EAGAIN finisher yields to ready sibling under 64 MiB pressure.
    {
        auto make_nb = [](int fd) {
            int flags = fcntl(fd, F_GETFL, 0);
            assert(flags >= 0 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0);
        };
        auto pump_send2 = [](int fd, const std::vector<uint8_t> &buf, uint64_t &off, size_t max_chunk) {
            const size_t limit = std::min(max_chunk, buf.size() - size_t(off));
            size_t pushed = 0;
            while (pushed < limit) {
                ssize_t w = send(fd, buf.data() + off + pushed, limit - pushed, 0);
                if (w > 0) pushed += size_t(w);
                else if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                else assert(w > 0);
            }
            off += pushed;
        };
        struct ESlot { uint32_t id, gen; int peer; uint64_t off; bool done; std::vector<uint8_t> pkt; };
        ESlot es[5]{};
        for (int i = 0; i < 5; ++i) {
            const uint32_t va = 0x05800000u + uint32_t(i) * 0x01000000u;
            mem.mapRange(va, kSatFbLen, 0x11u);
            assert(callBridge(b,
                              buildReq(UC3_OP_OPEN, 0, 0, 0, 0,
                                       buildOpenPayload(va, kSatFbLen, 2048u, 2048u, 2048u * 4u, 32, "eagain-yield")),
                              regs) == uc3_make_ok(0));
            es[i].id = regs[1];
            es[i].gen = regs[2];
            es[i].peer = accept(uc3_listener, nullptr, nullptr);
            assert(es[i].peer >= 0 && recvHostPacket(es[i].peer).type == UC3H_OPEN);
            int pbuf = 4 * 1024 * 1024;
            setsockopt(es[i].peer, SOL_SOCKET, SO_SNDBUF, &pbuf, sizeof pbuf);
            make_nb(es[i].peer);
            es[i].pkt.resize(UC3_HOST_HDR_LEN + kSatPlen, 0x52u);
            uc3_put_be16(es[i].pkt.data() + 0, UC3H_FRAME);
            uc3_put_be16(es[i].pkt.data() + 2, 0u);
            uc3_put_be32(es[i].pkt.data() + 4, kSatPlen);
            uc3_put_be32(es[i].pkt.data() + UC3_HOST_HDR_LEN + 0, 300u);
            uc3_put_be16(es[i].pkt.data() + UC3_HOST_HDR_LEN + 4, 2048u);
            uc3_put_be16(es[i].pkt.data() + UC3_HOST_HDR_LEN + 6, 2048u);
            uc3_put_be16(es[i].pkt.data() + UC3_HOST_HDR_LEN + 8, UC3H_FRAME_FULL);
            uc3_put_be16(es[i].pkt.data() + UC3_HOST_HDR_LEN + 10, 1u);
            uc3_put_be16(es[i].pkt.data() + UC3_HOST_HDR_LEN + 12, 0u);
            uc3_put_be16(es[i].pkt.data() + UC3_HOST_HDR_LEN + 14, 0u);
            uc3_put_be16(es[i].pkt.data() + UC3_HOST_HDR_LEN + 16, 2048u);
            uc3_put_be16(es[i].pkt.data() + UC3_HOST_HDR_LEN + 18, 2048u);
        }
        // Slot 0 becomes finisher with 12 MiB buffered (needs 4 MiB + 28 B); slots 1..4 reach 48 MiB.
        for (int r = 0; r < 3; ++r) {
            for (int i = 0; i < 5; ++i) {
                pump_send2(es[i].peer, es[i].pkt, es[i].off, 4u * 1024u * 1024u);
                assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, es[i].id, es[i].gen, 0, {}), regs) ==
                       uc3_make_ok(0));
            }
        }
        // Slot 0 stops sending (EAGAIN); polling slot 0 yields finisher role so slots 1..4 finish!
        assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, es[0].id, es[0].gen, 0, {}), regs) ==
               uc3_make_ok(0));
        int es_done = 0;
        for (int r = 0; r < 16 && es_done < 4; ++r) {
            for (int i = 1; i < 5; ++i) {
                if (es[i].done) continue;
                pump_send2(es[i].peer, es[i].pkt, es[i].off, 4u * 1024u * 1024u + 64u);
                const uint32_t rv = callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, es[i].id, es[i].gen, 0, {}), regs);
                if (rv == uc3_make_ok(UC3_ACQ_FRAME | UC3_ACQ_FULL)) {
                    es[i].done = true;
                    ++es_done;
                } else {
                    assert(rv == uc3_make_ok(0));
                }
            }
        }
        assert(es_done == 4);
        assert(b.peak_rx_buffered() <= 68u * 1024u * 1024u);
        for (int i = 0; i < 5; ++i) {
            assert(callBridge(b, buildReq(UC3_OP_CLOSE, 0, es[i].id, es[i].gen, 0, {}), regs) ==
                   uc3_make_ok(0));
            close(es[i].peer);
        }
    }

    // 16) Wave H P0: Split host headers (1..7 B) and split trailing control packets
    // (8..13 B of a 14 B UC3H_RESIZED before a 16 MiB+28 B UC3H_FRAME) must not steal
    // the 68 MiB completion reserve or stall any of the 5 active slots.
    {
        auto make_nb = [](int fd) {
            int flags = fcntl(fd, F_GETFL, 0);
            assert(flags >= 0 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0);
        };
        auto pump_send_n = [](int fd, const std::vector<uint8_t> &buf, uint64_t &off, size_t max_chunk) {
            const size_t limit = std::min(max_chunk, buf.size() - size_t(off));
            size_t pushed = 0;
            while (pushed < limit) {
                ssize_t w = send(fd, buf.data() + off + pushed, limit - pushed, 0);
                if (w > 0) pushed += size_t(w);
                else if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                else assert(w > 0);
            }
            off += pushed;
        };
        auto make_big_frame = [&](uint32_t rev) {
            std::vector<uint8_t> pkt(UC3_HOST_HDR_LEN + kSatPlen, 0x61u);
            uc3_put_be16(pkt.data() + 0, UC3H_FRAME);
            uc3_put_be16(pkt.data() + 2, 0u);
            uc3_put_be32(pkt.data() + 4, kSatPlen);
            uc3_put_be32(pkt.data() + UC3_HOST_HDR_LEN + 0, rev);
            uc3_put_be16(pkt.data() + UC3_HOST_HDR_LEN + 4, 2048u);
            uc3_put_be16(pkt.data() + UC3_HOST_HDR_LEN + 6, 2048u);
            uc3_put_be16(pkt.data() + UC3_HOST_HDR_LEN + 8, UC3H_FRAME_FULL);
            uc3_put_be16(pkt.data() + UC3_HOST_HDR_LEN + 10, 1u);
            uc3_put_be16(pkt.data() + UC3_HOST_HDR_LEN + 12, 0u);
            uc3_put_be16(pkt.data() + UC3_HOST_HDR_LEN + 14, 0u);
            uc3_put_be16(pkt.data() + UC3_HOST_HDR_LEN + 16, 2048u);
            uc3_put_be16(pkt.data() + UC3_HOST_HDR_LEN + 18, 2048u);
            return pkt;
        };

        std::vector<uint8_t> resized_pay(6);
        uc3_put_be16(resized_pay.data() + 0, 2048u);
        uc3_put_be16(resized_pay.data() + 2, 2048u);
        uc3_put_be16(resized_pay.data() + 4, 0u);
        auto resized_pkt = buildHostPacket(UC3H_RESIZED, 0u, resized_pay);
        assert(resized_pkt.size() == 14u);

        for (int split = 1; split <= 13; ++split) {
            const bool with_ctrl = split >= 8;
            struct SplitSlot {
                uint32_t id, gen;
                int peer;
                uint64_t off;
                bool frame_done, ctrl_done;
                std::vector<uint8_t> pkt;
            };
            SplitSlot ss[5]{};
            for (int i = 0; i < 5; ++i) {
                const uint32_t va = 0x05800000u + uint32_t(i) * 0x01000000u;
                mem.mapRange(va, kSatFbLen, 0x11u);
                assert(callBridge(b,
                                  buildReq(UC3_OP_OPEN, 0, 0, 0, 0,
                                           buildOpenPayload(va, kSatFbLen, 2048u, 2048u, 2048u * 4u, 32, "split-hdr")),
                                  regs) == uc3_make_ok(0));
                ss[i].id = regs[1];
                ss[i].gen = regs[2];
                ss[i].peer = accept(uc3_listener, nullptr, nullptr);
                assert(ss[i].peer >= 0 && recvHostPacket(ss[i].peer).type == UC3H_OPEN);
                int pbuf = 4 * 1024 * 1024;
                setsockopt(ss[i].peer, SOL_SOCKET, SO_SNDBUF, &pbuf, sizeof pbuf);
                make_nb(ss[i].peer);
                auto f = make_big_frame(uint32_t(400 + split * 10 + i));
                if (i == 4 && with_ctrl) {
                    ss[i].pkt = resized_pkt;
                    ss[i].pkt.insert(ss[i].pkt.end(), f.begin(), f.end());
                } else {
                    ss[i].pkt = std::move(f);
                    ss[i].ctrl_done = true;
                }
            }

            // Fill slots 0..3 to 16 MiB each (missing 28 B), then EAGAIN-yield slot 0.
            for (int round = 0; round < 4; ++round) {
                for (int i = 0; i < 4; ++i) {
                    pump_send_n(ss[i].peer, ss[i].pkt, ss[i].off, 4u * 1024u * 1024u);
                    assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, ss[i].id, ss[i].gen, 0, {}), regs) ==
                           uc3_make_ok(0));
                }
            }
            assert(b.total_rx_buffered() == 64u * 1024u * 1024u);
            assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, ss[0].id, ss[0].gen, 0, {}), regs) ==
                   uc3_make_ok(0));

            // Feed slot 4 exactly `split` bytes -> poll -> feed next 4 MiB -> poll.
            pump_send_n(ss[4].peer, ss[4].pkt, ss[4].off, size_t(split));
            assert(ss[4].off == size_t(split));
            uint32_t r4 = callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, ss[4].id, ss[4].gen, 0, {}), regs);
            assert(r4 == uc3_make_ok(0));
            assert(b.total_rx_buffered() <= 68u * 1024u * 1024u);

            pump_send_n(ss[4].peer, ss[4].pkt, ss[4].off, 4u * 1024u * 1024u);
            r4 = callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, ss[4].id, ss[4].gen, 0, {}), regs);
            if ((r4 & uc3_make_ok(0)) == uc3_make_ok(0) && (r4 & UC3_ACQ_RESIZED) != 0) {
                assert(with_ctrl && !ss[4].ctrl_done);
                ss[4].ctrl_done = true;
            } else {
                assert(r4 == uc3_make_ok(0));
            }
            assert(b.total_rx_buffered() <= 68u * 1024u * 1024u);

            // Supply tails to slots 0..3 and continue feeding slot 4; all 5 frames must complete!
            int done_frames = 0;
            for (int r = 0; r < 64 && done_frames < 5; ++r) {
                for (int i = 0; i < 5; ++i) {
                    if (ss[i].frame_done) continue;
                    pump_send_n(ss[i].peer, ss[i].pkt, ss[i].off, 4u * 1024u * 1024u + 64u);
                    const uint32_t rv = callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, ss[i].id, ss[i].gen, 0, {}), regs);
                    assert(b.total_rx_buffered() <= 68u * 1024u * 1024u);
                    if (i == 4 && rv == uc3_make_ok(UC3_ACQ_RESIZED)) {
                        assert(with_ctrl && !ss[4].ctrl_done);
                        ss[4].ctrl_done = true;
                    } else if (rv == uc3_make_ok(UC3_ACQ_FRAME | UC3_ACQ_FULL)) {
                        assert(ss[i].ctrl_done);
                        assert(regs[1] == uint32_t(400 + split * 10 + i));
                        ss[i].frame_done = true;
                        ++done_frames;
                    } else {
                        assert(rv == uc3_make_ok(0));
                    }
                }
            }
            assert(done_frames == 5);
            assert(ss[4].ctrl_done);
            assert(b.total_rx_buffered() == 0u);
            for (int i = 0; i < 5; ++i) {
                assert(callBridge(b, buildReq(UC3_OP_CLOSE, 0, ss[i].id, ss[i].gen, 0, {}), regs) ==
                       uc3_make_ok(0));
                close(ss[i].peer);
            }
        }
    }

    // 14. Milestone 2: UC3_OP_LIST & UC3_OP_INSTALL_REQ non-blocking control channel,
    // per-transaction socket close, concurrency rejection, and overflow refusal.
    {
        std::vector<uint8_t> lp(8);
        uc3_put_be32(lp.data() + 0, 0x00001000u); // LowMem < 0x2000 must be refused!
        uc3_put_be32(lp.data() + 4, 256u);
        assert(callBridge(b, buildReq(UC3_OP_LIST, 0, 0, 0, 0, lp), regs) ==
               uc3_make_err(UC3_ERR_FORBIDDEN_RANGE));

        const uint32_t ctrl_va = 0x05800000u;
        const uint32_t ctrl_va2 = 0x05801000u;
        const uint32_t ctrl_cap = 256u;
        mem.mapRange(ctrl_va, ctrl_cap, 0x00u);
        mem.mapRange(ctrl_va2, ctrl_cap, 0x00u);
        uc3_put_be32(lp.data() + 0, ctrl_va);
        uc3_put_be32(lp.data() + 4, ctrl_cap);
        assert(callBridge(b, buildReq(UC3_OP_LIST, 0, 0, 0, 0, lp), regs) ==
               uc3_make_err(UC3_ERR_NOT_READY));
        int ctrl_peer = accept(uc3_listener, nullptr, nullptr);
        assert(ctrl_peer >= 0);
        auto lreq = recvHostPacket(ctrl_peer);
        assert(lreq.type == UC3H_LIST && lreq.payload.empty());

        // Concurrent List targeting a different buffer or cap must fail with UC3_ERR_BUSY
        // without disturbing the in-flight List transaction.
        std::vector<uint8_t> lp_other(8);
        uc3_put_be32(lp_other.data() + 0, ctrl_va2);
        uc3_put_be32(lp_other.data() + 4, ctrl_cap);
        assert(callBridge(b, buildReq(UC3_OP_LIST, 0, 0, 0, 0, lp_other), regs) ==
               uc3_make_err(UC3_ERR_BUSY));
        uc3_put_be32(lp_other.data() + 0, ctrl_va);
        uc3_put_be32(lp_other.data() + 4, 128u);
        assert(callBridge(b, buildReq(UC3_OP_LIST, 0, 0, 0, 0, lp_other), regs) ==
               uc3_make_err(UC3_ERR_BUSY));

        // Deliver List reply in two partial reads to exercise repeated partial polls.
        std::vector<uint8_t> lreply_body = {0, 1, 'g', 'e', 'a', 'n', 'y'};
        auto lreply = buildHostPacket(UC3H_LIST_REPLY, 1u, lreply_body);
        assert(send(ctrl_peer, lreply.data(), 5u, 0) == 5);
        assert(callBridge(b, buildReq(UC3_OP_LIST, 0, 0, 0, 0, lp), regs) ==
               uc3_make_err(UC3_ERR_NOT_READY));
        assert(send(ctrl_peer, lreply.data() + 5u, lreply.size() - 5u, 0) ==
               ssize_t(lreply.size() - 5u));
        assert(callBridge(b, buildReq(UC3_OP_LIST, 0, 0, 0, 0, lp), regs) == uc3_make_ok(1u));
        assert(regs[1] == lreply_body.size() && regs[2] == lreply_body.size());
        assert(mem.readGuest(ctrl_va, lreply_body.size()) == lreply_body);

        // After completed reply delivery, engine MUST close ctrl_fd_ so idle SoftwareCenter
        // never pins a connection open in uc-supervisor.
        uint8_t eof_byte = 0;
        assert(recv(ctrl_peer, &eof_byte, 1, 0) == 0);
        close(ctrl_peer);

        // Subsequent UC3_OP_INSTALL_REQ cleanly reconnects; concurrent InstallRequest with
        // different flatpak_id or op_kind (same reply kind!) is rejected with UC3_ERR_BUSY.
        const uint8_t fp_id[] = "org.gnome.Calculator";
        const uint8_t fp_other[] = "org.mozilla.firefox";
        auto makeInstallReq = [&](uint32_t va, uint32_t cap, uint8_t kind,
                                  const uint8_t *id, size_t id_len) {
            std::vector<uint8_t> p(10u + id_len);
            uc3_put_be32(p.data() + 0, va);
            uc3_put_be32(p.data() + 4, cap);
            p[8] = kind;
            p[9] = uint8_t(id_len);
            memcpy(p.data() + 10, id, id_len);
            return p;
        };
        auto ip_small = makeInstallReq(ctrl_va, 4u, 1u, fp_id, sizeof(fp_id) - 1u);
        assert(callBridge(b, buildReq(UC3_OP_INSTALL_REQ, 0, 0, 0, 0, ip_small), regs) ==
               uc3_make_err(UC3_ERR_NOT_READY));
        int ctrl_peer2 = accept(uc3_listener, nullptr, nullptr);
        assert(ctrl_peer2 >= 0);
        auto ireq = recvHostPacket(ctrl_peer2);
        assert(ireq.type == UC3H_INSTALL_REQ && ireq.payload.size() == 2u + sizeof(fp_id) - 1u);

        // Concurrent InstallRequest (different flatpak_id / different op_kind) -> UC3_ERR_BUSY.
        auto ip_diff_id = makeInstallReq(ctrl_va, 4u, 1u, fp_other, sizeof(fp_other) - 1u);
        assert(callBridge(b, buildReq(UC3_OP_INSTALL_REQ, 0, 0, 0, 0, ip_diff_id), regs) ==
               uc3_make_err(UC3_ERR_BUSY));
        auto ip_diff_kind = makeInstallReq(ctrl_va, 4u, 0u, fp_id, sizeof(fp_id) - 1u);
        assert(callBridge(b, buildReq(UC3_OP_INSTALL_REQ, 0, 0, 0, 0, ip_diff_kind), regs) ==
               uc3_make_err(UC3_ERR_BUSY));
        assert(callBridge(b, buildReq(UC3_OP_LIST, 0, 0, 0, 0, lp), regs) ==
               uc3_make_err(UC3_ERR_BUSY));

        // Oversized reply (buf_cap < rlen): must NOT write truncated bytes or return OK;
        // returns UC3_ERR_OVERFLOW with D2=rlen and closes ctrl_fd_ cleanly.
        std::vector<uint8_t> sentinel(8u, 0xCCu);
        mem.writeGuest(ctrl_va, sentinel.data(), uint32_t(sentinel.size()));
        std::vector<uint8_t> ireply_body = {1u, 'O', 'K', '!', 'X', 'Y', 'Z'};
        auto ireply = buildHostPacket(UC3H_INSTALL_REPLY, 0u, ireply_body);
        assert(send(ctrl_peer2, ireply.data(), ireply.size(), 0) == ssize_t(ireply.size()));
        assert(callBridge(b, buildReq(UC3_OP_INSTALL_REQ, 0, 0, 0, 0, ip_small), regs) ==
               uc3_make_err(UC3_ERR_OVERFLOW));
        assert(regs[1] == 0u && regs[2] == ireply_body.size());
        assert(mem.readGuest(ctrl_va, sentinel.size()) == sentinel);
        assert(recv(ctrl_peer2, &eof_byte, 1, 0) == 0);
        close(ctrl_peer2);

        // Retry with full capacity reconnects cleanly, delivers complete reply, and closes ctrl_fd_.
        auto ip_full = makeInstallReq(ctrl_va, ctrl_cap, 1u, fp_id, sizeof(fp_id) - 1u);
        assert(callBridge(b, buildReq(UC3_OP_INSTALL_REQ, 0, 0, 0, 0, ip_full), regs) ==
               uc3_make_err(UC3_ERR_NOT_READY));
        int ctrl_peer3 = accept(uc3_listener, nullptr, nullptr);
        assert(ctrl_peer3 >= 0);
        auto ireq3 = recvHostPacket(ctrl_peer3);
        assert(ireq3.type == UC3H_INSTALL_REQ && ireq3.payload.size() == 2u + sizeof(fp_id) - 1u);
        assert(send(ctrl_peer3, ireply.data(), ireply.size(), 0) == ssize_t(ireply.size()));
        assert(callBridge(b, buildReq(UC3_OP_INSTALL_REQ, 0, 0, 0, 0, ip_full), regs) ==
               uc3_make_ok(0u));
        assert(regs[1] == ireply_body.size() && regs[2] == ireply_body.size());
        assert(mem.readGuest(ctrl_va, ireply_body.size()) == ireply_body);
        assert(recv(ctrl_peer3, &eof_byte, 1, 0) == 0);
        close(ctrl_peer3);
    }

    // 15. Track 3: UC3_OP_OPEN_URL and UC3_OP_INBOX_PUT (GURL & Finder odoc inbox handoff).
    {
        const uint32_t gva = 0x05900000u;
        const uint32_t gw = 256u, gh = 128u, grb = gw * 4u, glen = grb * gh;
        mem.mapRange(gva, glen, 0x10u);
        auto op = buildOpenPayload(gva, glen, gw, gh, grb, 32, "firefox");

        assert(callBridge(b, buildReq(UC3_OP_OPEN, 0, 0, 0, 0, op), regs) == uc3_make_ok(0));
        uint32_t sid = regs[1], gen = regs[2];
        int peer = accept(uc3_listener, nullptr, nullptr);
        assert(peer >= 0);
        auto om = recvHostPacket(peer);
        assert(om.type == UC3H_OPEN);

        const uint32_t io_va = 0x05A00000u;
        mem.mapRange(io_va, 4096u, 0x00u);

        // Reject file:// and javascript: URLs and LowMem spans.
        const char *bad_url = "javascript:alert(1)";
        mem.writeGuest(io_va, bad_url, strlen(bad_url));
        std::vector<uint8_t> ureq(8);
        uc3_put_be32(ureq.data() + 0, io_va);
        uc3_put_be32(ureq.data() + 4, uint32_t(strlen(bad_url)));
        assert(callBridge(b, buildReq(UC3_OP_OPEN_URL, 0, sid, gen, 0, ureq), regs) ==
               uc3_make_err(UC3_ERR_INVALID_ARG));
        uc3_put_be32(ureq.data() + 0, 0x00001000u);
        uc3_put_be32(ureq.data() + 4, 20u);
        assert(callBridge(b, buildReq(UC3_OP_OPEN_URL, 0, sid, gen, 0, ureq), regs) ==
               uc3_make_err(UC3_ERR_FORBIDDEN_RANGE));

        const char *good_url = "https://example.org/docs?a=1";
        mem.writeGuest(io_va, good_url, strlen(good_url));
        uc3_put_be32(ureq.data() + 0, io_va);
        uc3_put_be32(ureq.data() + 4, uint32_t(strlen(good_url)));
        assert(callBridge(b, buildReq(UC3_OP_OPEN_URL, 0, sid, gen, 0, ureq), regs) ==
               uc3_make_ok(0));
        auto gpkt = recvHostPacket(peer);
        assert(gpkt.type == UC3H_OPEN_URL &&
               std::string(gpkt.payload.begin(), gpkt.payload.end()) == good_url);

        // Reject traversal filename; accept valid inbox chunk.
        std::vector<uint8_t> breq(17u + 7u);
        uc3_put_be32(breq.data() + 0, io_va);
        uc3_put_be32(breq.data() + 4, 4u);
        uc3_put_be32(breq.data() + 8, 4u);
        uc3_put_be32(breq.data() + 12, 0u);
        breq[16] = 7u;
        memcpy(breq.data() + 17, "../evil", 7);
        assert(callBridge(b, buildReq(UC3_OP_INBOX_PUT, 1, sid, gen, 0, breq), regs) ==
               uc3_make_err(UC3_ERR_INVALID_ARG));

        memcpy(breq.data() + 17, "foo.txt", 7);
        mem.writeGuest(io_va, "ABCD", 4);
        assert(callBridge(b, buildReq(UC3_OP_INBOX_PUT, 1, sid, gen, 0, breq), regs) ==
               uc3_make_ok(0));
        auto bpkt = recvHostPacket(peer);
        assert(bpkt.type == UC3H_INBOX_PUT);
        assert(bpkt.payload[0] == 1u);
        assert(bpkt.payload[9] == 7u);
        assert(std::string(bpkt.payload.begin() + 17, bpkt.payload.end()) == "ABCD");

        assert(callBridge(b, buildReq(UC3_OP_CLOSE, 0, sid, gen, 0, {}), regs) == uc3_make_ok(0));
        close(peer);
        b.reset();
    }

    // 16. Phase 1: UC3H_FRAME_SHM shared-memory frames, resize swap, fail-closed checks, and cached page validation.
    {
        const uint32_t gva = 0x05B00000u;
        const uint32_t gw = 256u, gh = 128u, grb = gw * 4u, glen = grb * gh;
        mem.mapRange(gva, glen, 0x33u);
        auto op = buildOpenPayload(gva, glen, gw, gh, grb, 32, "firefox");
        assert(callBridge(b, buildReq(UC3_OP_OPEN, 0, 0, 0, 0, op), regs) == uc3_make_ok(0));
        uint32_t sid = regs[1], gen = regs[2];
        int peer = accept(uc3_listener, nullptr, nullptr);
        assert(peer >= 0 && recvHostPacket(peer).type == UC3H_OPEN);

        auto sendShmFrame = [&](uint32_t rev, uint16_t flags, const std::string &name,
                                uint16_t x, uint16_t y, uint16_t w, uint16_t h) {
            std::vector<uint8_t> pl(13u + name.size() + 8u);
            uc3_put_be32(pl.data() + 0, rev);
            uc3_put_be16(pl.data() + 4, gw);
            uc3_put_be16(pl.data() + 6, gh);
            uc3_put_be16(pl.data() + 8, flags | UC3H_FRAME_SHM);
            uc3_put_be16(pl.data() + 10, 1u);
            pl[12] = uint8_t(name.size());
            memcpy(pl.data() + 13, name.data(), name.size());
            const size_t roff = 13u + name.size();
            uc3_put_be16(pl.data() + roff + 0, x);
            uc3_put_be16(pl.data() + roff + 2, y);
            uc3_put_be16(pl.data() + roff + 4, w);
            uc3_put_be16(pl.data() + roff + 6, h);
            auto pkt = buildHostPacket(UC3H_FRAME, 0u, pl);
            assert(send(peer, pkt.data(), pkt.size(), 0) == ssize_t(pkt.size()));
        };

        std::string shm1_name = "ucfb-test-1.shm";
        std::string shm1_path = std::string(dir) + "/" + shm1_name;
        std::vector<uint8_t> backing1(glen, 0x77u);
        backing1[0] = 0xFF; backing1[1] = 0x11; backing1[2] = 0x22; backing1[3] = 0x33;
        int sfd1 = open(shm1_path.c_str(), O_RDWR | O_CREAT | O_TRUNC, 0600);
        assert(sfd1 >= 0);
        assert(write(sfd1, backing1.data(), backing1.size()) == ssize_t(backing1.size()));
        close(sfd1);

        sendShmFrame(1u, UC3H_FRAME_FULL, shm1_name, 0u, 0u, gw, gh);
        assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, sid, gen, 0, {}), regs) ==
               uc3_make_ok(UC3_ACQ_FRAME | UC3_ACQ_FULL));
        assert(regs[1] == 1u);
        auto got1 = mem.readGuest(gva, 4u);
        assert((got1 == std::vector<uint8_t>{0xFFu, 0x11u, 0x22u, 0x33u}));

        // Dirty rect in-place update reusing the same mmap without reopening.
        std::vector<uint8_t> dirty_px = {0xFFu, 0xAAu, 0xBBu, 0xCCu};
        sfd1 = open(shm1_path.c_str(), O_RDWR);
        assert(sfd1 >= 0);
        assert(lseek(sfd1, off_t(10u * grb + 4u * 4u), SEEK_SET) >= 0);
        assert(write(sfd1, dirty_px.data(), dirty_px.size()) == ssize_t(dirty_px.size()));
        close(sfd1);
        sendShmFrame(2u, 0u, shm1_name, 4u, 10u, 1u, 1u);
        assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, sid, gen, 0, {}), regs) ==
               uc3_make_ok(UC3_ACQ_FRAME));
        auto got2 = mem.readGuest(gva + 10u * grb + 4u * 4u, 4u);
        assert((got2 == dirty_px));

        // Swap to generation 2 SHM file.
        std::string shm2_name = "ucfb-test-2.shm";
        std::string shm2_path = std::string(dir) + "/" + shm2_name;
        std::vector<uint8_t> backing2(glen, 0x88u);
        int sfd2 = open(shm2_path.c_str(), O_RDWR | O_CREAT | O_TRUNC, 0600);
        assert(sfd2 >= 0);
        assert(write(sfd2, backing2.data(), backing2.size()) == ssize_t(backing2.size()));
        close(sfd2);
        sendShmFrame(3u, UC3H_FRAME_FULL, shm2_name, 0u, 0u, gw, gh);
        assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, sid, gen, 0, {}), regs) ==
               uc3_make_ok(UC3_ACQ_FRAME | UC3_ACQ_FULL));
        auto got3 = mem.readGuest(gva, 4u);
        assert((got3 == std::vector<uint8_t>{0x88u, 0x88u, 0x88u, 0x88u}));

        // Reject symlink, traversal, wrong prefix, and truncated SHM file.
        std::string bad_sym_name = "ucfb-test-sym.shm";
        std::string bad_sym_path = std::string(dir) + "/" + bad_sym_name;
        assert(symlink(shm2_path.c_str(), bad_sym_path.c_str()) == 0);
        sendShmFrame(4u, UC3H_FRAME_FULL, bad_sym_name, 0u, 0u, gw, gh);
        assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, sid, gen, 0, {}), regs) ==
               uc3_make_err(UC3_ERR_INVALID_BUFFER));
        sendShmFrame(5u, UC3H_FRAME_FULL, "../evil.shm", 0u, 0u, gw, gh);
        assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, sid, gen, 0, {}), regs) ==
               uc3_make_err(UC3_ERR_INVALID_BUFFER));

        std::string short_name = "ucfb-test-short.shm";
        std::string short_path = std::string(dir) + "/" + short_name;
        int sfd_short = open(short_path.c_str(), O_RDWR | O_CREAT | O_TRUNC, 0600);
        assert(sfd_short >= 0);
        assert(write(sfd_short, "short", 5) == 5);
        close(sfd_short);
        sendShmFrame(6u, UC3H_FRAME_FULL, short_name, 0u, 0u, gw, gh);
        assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, sid, gen, 0, {}), regs) ==
               uc3_make_err(UC3_ERR_INVALID_BUFFER));

        assert(callBridge(b, buildReq(UC3_OP_CLOSE, 0, sid, gen, 0, {}), regs) == uc3_make_ok(0));
        close(peer);
        unlink(shm1_path.c_str());
        unlink(shm2_path.c_str());
        unlink(bad_sym_path.c_str());
        unlink(short_path.c_str());
        b.reset();
    }

    // 17. Sparse gutter & tight-stride Pass 1/Pass 2 multi-page rect tests.
    {
        // 1. Sparse gutter: 2048x4 buffer (row_bytes=8192). Dirty rect w=4px (16 bytes), h=2.
        // Gutter is 8192 - 16 = 8176 >= 4096 bytes. Unmapping a page solely inside the gutter
        // between row 0's end and row 1's start must NOT fail the dirty rect write; unmapping a
        // page inside the rect itself MUST fail.
        constexpr uint32_t kWideBase = 0x11100000u;
        constexpr uint16_t kWw = 2048u, kWh = 64u;
        constexpr uint16_t kWrb = kWw * 4u; // 8192 bytes/row (2 pages/row)
        constexpr uint32_t kWlen = uint32_t(kWrb) * kWh;
        mem.mapRange(kWideBase, kWlen, 0x22u);
        auto op2 = buildOpenPayload(kWideBase, kWlen, kWw, kWh, kWrb, 32, "firefox");
        assert(callBridge(b, buildReq(UC3_OP_OPEN, 0, 0, 0, 0, op2), regs) == uc3_make_ok(0));
        const uint32_t sid = regs[1], gen = regs[2];
        int peer = accept(uc3_listener, nullptr, nullptr);
        assert(peer >= 0 && recvHostPacket(peer).type == UC3H_OPEN);

        // Unmap middle gutter page 0x11101000 between row 0 (0x11100000) and row 1 (0x11102000).
        mem.unmapPage(kWideBase + 0x1000u);
        std::vector<uint8_t> sp_pkt(12 + 8 + 4 * 4 * 2, 0x6Du);
        uc3_put_be32(sp_pkt.data() + 0, 1u);
        uc3_put_be16(sp_pkt.data() + 4, kWw);
        uc3_put_be16(sp_pkt.data() + 6, kWh);
        uc3_put_be16(sp_pkt.data() + 8, 0u);
        uc3_put_be16(sp_pkt.data() + 10, 1u);
        uc3_put_be16(sp_pkt.data() + 12, 0u);
        uc3_put_be16(sp_pkt.data() + 14, 0u);
        uc3_put_be16(sp_pkt.data() + 16, 4u);
        uc3_put_be16(sp_pkt.data() + 18, 2u);
        auto wf_sp = buildHostPacket(UC3H_FRAME, 0u, sp_pkt);
        assert(send(peer, wf_sp.data(), wf_sp.size(), 0) == ssize_t(wf_sp.size()));
        assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, sid, gen, 0, {}), regs) ==
               uc3_make_ok(UC3_ACQ_FRAME));
        assert(mem.readGuest(kWideBase, 16u) == std::vector<uint8_t>(16u, 0x6Du));
        assert(mem.readGuest(kWideBase + kWrb, 16u) == std::vector<uint8_t>(16u, 0x6Du));

        // Now unmap page 0x11102000 touched by row 1 -> must reject!
        mem.unmapPage(kWideBase + kWrb);
        uc3_put_be32(sp_pkt.data() + 0, 2u);
        auto wf_sp_bad = buildHostPacket(UC3H_FRAME, 0u, sp_pkt);
        assert(send(peer, wf_sp_bad.data(), wf_sp_bad.size(), 0) == ssize_t(wf_sp_bad.size()));
        assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, sid, gen, 0, {}), regs) ==
               uc3_make_err(UC3_ERR_INVALID_BUFFER));

        assert(callBridge(b, buildReq(UC3_OP_CLOSE, 0, sid, gen, 0, {}), regs) == uc3_make_ok(0));
        close(peer);

        // 2. Tight-stride full-width multi-page rect exercises Pass 1 page range & Pass 2 memcpy.
        // Keep payload <= 6 KiB so a single blocking send(peer) stays below macOS 8 KiB AF_UNIX SO_SNDBUF.
        constexpr uint32_t kTightBase = 0x11200000u;
        constexpr uint16_t kTw = 512u, kTh = 64u;
        constexpr uint16_t kTrb = kTw * 4u; // 2048 bytes/row
        constexpr uint32_t kTlen = uint32_t(kTrb) * kTh;
        mem.mapRange(kTightBase, kTlen, 0x23u);
        auto op3 = buildOpenPayload(kTightBase, kTlen, kTw, kTh, kTrb, 32, "firefox");
        assert(callBridge(b, buildReq(UC3_OP_OPEN, 0, 0, 0, 0, op3), regs) == uc3_make_ok(0));
        const uint32_t tsid = regs[1], tgen = regs[2];
        int tpeer = accept(uc3_listener, nullptr, nullptr);
        assert(tpeer >= 0 && recvHostPacket(tpeer).type == UC3H_OPEN);

        constexpr uint32_t kFwRows = 3u;
        constexpr uint32_t kFwBytes = uint32_t(kTrb) * kFwRows; // 6144 bytes -> spans 2 discontiguous pages
        std::vector<uint8_t> fw_pkt(12 + 8 + kFwBytes);
        uc3_put_be32(fw_pkt.data() + 0, 1u);
        uc3_put_be16(fw_pkt.data() + 4, kTw);
        uc3_put_be16(fw_pkt.data() + 6, kTh);
        uc3_put_be16(fw_pkt.data() + 8, UC3H_FRAME_FULL);
        uc3_put_be16(fw_pkt.data() + 10, 1u);
        uc3_put_be16(fw_pkt.data() + 12, 0u);
        uc3_put_be16(fw_pkt.data() + 14, 0u);
        uc3_put_be16(fw_pkt.data() + 16, kTw);
        uc3_put_be16(fw_pkt.data() + 18, kFwRows);
        for (size_t idx = 0; idx < kFwBytes; ++idx) {
            fw_pkt[20 + idx] = uint8_t((idx * 29u + 7u) & 0xFFu);
        }
        auto wf_fw = buildHostPacket(UC3H_FRAME, 0u, fw_pkt);
        assert(send(tpeer, wf_fw.data(), wf_fw.size(), 0) == ssize_t(wf_fw.size()));
        assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, tsid, tgen, 0, {}), regs) ==
               uc3_make_ok(UC3_ACQ_FRAME | UC3_ACQ_FULL));
        auto got_fw = mem.readGuest(kTightBase, kFwBytes);
        assert(memcmp(got_fw.data(), fw_pkt.data() + 20, kFwBytes) == 0);

        assert(callBridge(b, buildReq(UC3_OP_CLOSE, 0, tsid, tgen, 0, {}), regs) == uc3_make_ok(0));
        close(tpeer);
        b.reset();
    }

    // 18. Cached peer page-set fast path & live fallback on backing transition.
    {
        constexpr uint32_t kPeerA = 0x07000000u;
        constexpr uint32_t kPeerB = 0x07400000u;
        constexpr uint16_t kPw = 512u, kPh = 384u;
        constexpr uint16_t kPrb = kPw * 4u;
        constexpr uint32_t kPlen = uint32_t(kPrb) * kPh; // 192 pages each
        mem.mapRange(kPeerA, kPlen, 0x31u);
        mem.mapRange(kPeerB, kPlen, 0x32u);

        assert(callBridge(b,
                          buildReq(UC3_OP_OPEN, 0, 0, 0, 0,
                                   buildOpenPayload(kPeerA, kPlen, kPw, kPh, kPrb, 32, "peer-a")),
                          regs) == uc3_make_ok(0));
        const uint32_t sid_a = regs[1], gen_a = regs[2];
        int peer_a = accept(uc3_listener, nullptr, nullptr);
        assert(peer_a >= 0 && recvHostPacket(peer_a).type == UC3H_OPEN);

        assert(callBridge(b,
                          buildReq(UC3_OP_OPEN, 0, 0, 0, 0,
                                   buildOpenPayload(kPeerB, kPlen, kPw, kPh, kPrb, 32, "peer-b")),
                          regs) == uc3_make_ok(0));
        const uint32_t sid_b = regs[1], gen_b = regs[2];
        int peer_b = accept(uc3_listener, nullptr, nullptr);
        assert(peer_b >= 0 && recvHostPacket(peer_b).type == UC3H_OPEN);

        // Steady-state 1x1 frame on peer A must NOT re-walk peer B's 192 pages!
        std::vector<uint8_t> tiny_f(12 + 8 + 4, 0x5Au);
        uc3_put_be32(tiny_f.data() + 0, 1u);
        uc3_put_be16(tiny_f.data() + 4, kPw);
        uc3_put_be16(tiny_f.data() + 6, kPh);
        uc3_put_be16(tiny_f.data() + 8, 0u);
        uc3_put_be16(tiny_f.data() + 10, 1u);
        uc3_put_be16(tiny_f.data() + 12, 0u);
        uc3_put_be16(tiny_f.data() + 14, 0u);
        uc3_put_be16(tiny_f.data() + 16, 1u);
        uc3_put_be16(tiny_f.data() + 18, 1u);
        auto w_tiny = buildHostPacket(UC3H_FRAME, 0u, tiny_f);
        assert(send(peer_a, w_tiny.data(), w_tiny.size(), 0) == ssize_t(w_tiny.size()));
        mem.resolution_calls = 0;
        assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, sid_a, gen_a, 0, {}), regs) ==
               uc3_make_ok(UC3_ACQ_FRAME));
        assert(mem.resolution_calls == 1);

        // Backing transition: alias peer A's page 0 onto peer B's newly remapped page
        // WITHOUT any intervening Open/Resize/Clipboard; live fallback MUST catch it!
        constexpr uint32_t kMovedPa = 0x07800000u;
        mem.mapDirectPhys(kMovedPa, MockGuestMemory::kPageSize, 0x88u);
        std::vector<uint8_t> moved_fill(MockGuestMemory::kPageSize, 0x88u);
        mem.writeGuest(kMovedPa, moved_fill.data(), uint32_t(moved_fill.size()));
        mem.mapAlias(kPeerB, kMovedPa);
        mem.mapAlias(kPeerA, kMovedPa);
        uc3_put_be32(tiny_f.data() + 0, 2u);
        auto w_tiny2 = buildHostPacket(UC3H_FRAME, 0u, tiny_f);
        assert(send(peer_a, w_tiny2.data(), w_tiny2.size(), 0) == ssize_t(w_tiny2.size()));
        assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, sid_a, gen_a, 0, {}), regs) ==
               uc3_make_err(UC3_ERR_INVALID_BUFFER));
        mem.assertFill(kMovedPa, 0x88u);
        mem.va_to_pa.erase(kPeerA);
        mem.va_to_pa.erase(kPeerB);

        assert(callBridge(b, buildReq(UC3_OP_CLOSE, 0, sid_a, gen_a, 0, {}), regs) == uc3_make_ok(0));
        assert(callBridge(b, buildReq(UC3_OP_CLOSE, 0, sid_b, gen_b, 0, {}), regs) == uc3_make_ok(0));
        close(peer_a);
        close(peer_b);
        b.reset();
    }

    close(uc3_listener);
    unlink(uc3_path);

    assert(rmdir(dir) == 0);
    return 0;
}
