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
#include <vector>

namespace {

struct MockGuestMemory {
    static constexpr uint32_t kPageSize = 0x1000u;
    static constexpr uint32_t kRomBase = 0x50000000u;
    static constexpr uint32_t kRomSize = 0x00500000u;
    static constexpr uint32_t kSheepMemBase = 0x51000000u;
    static constexpr uint32_t kSheepMemSize = 0x00100000u;
    static constexpr uint32_t kKernelDataAddr = 0x1fdfe000u;
    static constexpr uint32_t kKernelDataBase = 0x68ffe000u;
    static constexpr uint32_t kKernelData2Base = 0x5fffe000u;
    static constexpr uint32_t kKernelAreaSize = 0x2000u;

    std::map<uint32_t, std::vector<uint8_t>> pages;
    std::vector<uint32_t> mmio_pages;
    std::vector<uint8_t> lowmem_canary;
    std::vector<uint8_t> rom_canary;
    std::vector<uint8_t> sheep_canary;
    std::vector<uint8_t> kda_canary;
    std::vector<uint8_t> mmio_canary;

    MockGuestMemory()
        : lowmem_canary(kPageSize, 0xA5u),
          rom_canary(kPageSize, 0xB5u),
          sheep_canary(kPageSize, 0xC5u),
          kda_canary(kPageSize, 0xD5u),
          mmio_canary(kPageSize, 0xE5u) {}

    void mapRange(uint32_t base, uint32_t len, uint8_t fill = 0x5Au) {
        uint32_t p = base & ~(kPageSize - 1u);
        uint64_t end = uint64_t(base) + len;
        while (p < end) {
            if (pages.find(p) == pages.end())
                pages[p] = std::vector<uint8_t>(kPageSize, fill);
            if (uint64_t(p) + kPageSize > 0xffffffffULL) break;
            p += kPageSize;
        }
    }

    void unmapPage(uint32_t page_addr) {
        pages.erase(page_addr & ~(kPageSize - 1u));
    }

    void writeGuest(uint32_t addr, const void *src, uint32_t len) {
        const auto *p = static_cast<const uint8_t *>(src);
        uint32_t cur = addr, rem = len;
        while (rem > 0) {
            const uint32_t page = cur & ~(kPageSize - 1u);
            const uint32_t off = cur & (kPageSize - 1u);
            const uint32_t chunk = std::min(rem, kPageSize - off);
            auto it = pages.find(page);
            assert(it != pages.end());
            memcpy(it->second.data() + off, p, chunk);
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
            auto it = pages.find(page);
            assert(it != pages.end());
            memcpy(out.data() + dst_off, it->second.data() + off, chunk);
            cur += chunk;
            dst_off += chunk;
            rem -= chunk;
        }
        return out;
    }

    void assertCanariesIntact() const {
        for (uint8_t b : lowmem_canary) assert(b == 0xA5u);
        for (uint8_t b : rom_canary) assert(b == 0xB5u);
        for (uint8_t b : sheep_canary) assert(b == 0xC5u);
        for (uint8_t b : kda_canary) assert(b == 0xD5u);
        for (uint8_t b : mmio_canary) assert(b == 0xE5u);
    }
};

static MockGuestMemory *g_mem = nullptr;

static uint8_t *mockAccessEx(uint32_t addr, uint32_t len, int /*access*/,
                             int *out_reason, uint32_t *out_pa, int *out_arch) {
    if (out_reason) *out_reason = 0;
    if (out_pa) *out_pa = 0;
    if (out_arch) *out_arch = -1;
    if (!g_mem || len == 0 || uint64_t(addr) + len > 0x100000000ULL) return nullptr;
    const uint32_t page = addr & ~(MockGuestMemory::kPageSize - 1u);
    const uint32_t off = addr & (MockGuestMemory::kPageSize - 1u);
    if (off + len > MockGuestMemory::kPageSize) return nullptr;
    auto it = g_mem->pages.find(page);
    if (it == g_mem->pages.end()) return nullptr;
    if (out_pa) *out_pa = addr;
    return it->second.data() + off;
}

static bool mockIsMmio(uint32_t addr) {
    if (!g_mem) return false;
    const uint32_t page = addr & ~(MockGuestMemory::kPageSize - 1u);
    return std::find(g_mem->mmio_pages.begin(), g_mem->mmio_pages.end(), page) !=
           g_mem->mmio_pages.end();
}

static uint32_t mockRomBase() { return MockGuestMemory::kRomBase; }
static uint32_t mockSheepMemBase() { return MockGuestMemory::kSheepMemBase; }
static uint32_t mockSheepMemSize() { return MockGuestMemory::kSheepMemSize; }
static uint32_t mockKernelDataAddr() { return MockGuestMemory::kKernelDataAddr; }

static Uc3GuestMemOps mockMemOps() {
    Uc3GuestMemOps ops{};
    ops.access_ex = mockAccessEx;
    ops.is_mmio = mockIsMmio;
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
    alarm(15);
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

    // Malformed / legacy strings handled safely.
    assert(b.dispatch("[UNCLASSIC3]", 12, regs) && regs[0] == 0);
    assert(b.dispatch("[UNCLASSIC2]WT00000000", 22, regs) && regs[0] == 0);
    assert(!b.dispatch("[NOT-UNCLASSIC]", 15, regs));

    // List and InstallRequest return UC3_ERR_UNSUPPORTED.
    assert(callBridge(b, buildReq(UC3_OP_LIST, 0, 0, 0, 0, {}), regs) ==
           uc3_make_err(UC3_ERR_UNSUPPORTED));
    assert(callBridge(b, buildReq(UC3_OP_INSTALL_REQ, 0, 0, 0, 0, {}), regs) ==
           uc3_make_err(UC3_ERR_UNSUPPORTED));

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
    assert(callBridge(b, buildReq(UC3_OP_CLIPBOARD, UC3_CLIP_PUT, s1_id, s1_gen, 0, clip_put_p), regs) ==
           uc3_make_ok(0));
    HostPkt cput = recvHostPacket(peer1);
    assert(cput.type == UC3H_CLIP_PUT && cput.payload.size() == sizeof clip_msg - 1 &&
           memcmp(cput.payload.data(), clip_msg, sizeof clip_msg - 1) == 0);

    assert(callBridge(b, buildReq(UC3_OP_CLIPBOARD, UC3_CLIP_ARM_COPY, s1_id, s1_gen, 0, {}), regs) ==
           uc3_make_ok(0));
    assert(recvHostPacket(peer1).type == UC3H_CLIP_ARM_COPY);

    const char host_clip[] = "from-linux-clipboard-across-page";
    auto clip_data_pkt = buildHostPacket(
        UC3H_CLIP_DATA, 0,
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
           uc3_make_ok(0));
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

    // 16-bit depth frame delivery.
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
    auto wf16 = buildHostPacket(UC3H_FRAME, 0, frame16);
    assert(send(peer1, wf16.data(), wf16.size(), 0) == ssize_t(wf16.size()));
    assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, s1_id, s1_gen2, 0, {}), regs) ==
           uc3_make_ok(UC3_ACQ_FRAME));
    assert(regs[1] == 77u);
    auto got16 = mem.readGuest(kFb16Addr + 5u * kRb2 + 4u * 2u, 8);
    for (uint8_t byte : got16) assert(byte == 0x3C);

    // Forbidden range enforcement (LowMem, ROM, SheepMem, KernelDataAddr, KERNEL_DATA_BASE,
    // KERNEL_DATA2_BASE, MMIO) -> MUST return UC3_ERR_FORBIDDEN_RANGE and write ZERO bytes!
    mem.pages[0x00000000u] = mem.lowmem_canary;
    mem.pages[MockGuestMemory::kRomBase] = mem.rom_canary;
    mem.pages[MockGuestMemory::kSheepMemBase] = mem.sheep_canary;
    mem.pages[MockGuestMemory::kKernelDataAddr] = mem.kda_canary;
    mem.pages[MockGuestMemory::kKernelDataBase] = mem.kda_canary;
    mem.pages[MockGuestMemory::kKernelData2Base] = mem.kda_canary;
    constexpr uint32_t kMmioAddr = 0x20000000u;
    mem.pages[kMmioAddr] = mem.mmio_canary;
    mem.mmio_pages.push_back(kMmioAddr);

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
        assert(callBridge(b, buildReq(UC3_OP_CLIPBOARD, UC3_CLIP_PUT, s1_id, s1_gen2, 0, bad_clip), regs) ==
               uc3_make_err(UC3_ERR_FORBIDDEN_RANGE));
        assert(callBridge(b, buildReq(UC3_OP_CLIPBOARD, UC3_CLIP_GET, s1_id, s1_gen2, 0, bad_clip), regs) ==
               uc3_make_err(UC3_ERR_FORBIDDEN_RANGE));
    }
    // Unmapped guest buffer -> UC3_ERR_INVALID_BUFFER.
    assert(callBridge(b,
                      buildReq(UC3_OP_OPEN, 0, 0, 0, 0,
                               buildOpenPayload(0x30000000u, 64 * 64 * 4, 64, 64, 64 * 4, 32, "unmapped")),
                      regs) == uc3_make_err(UC3_ERR_INVALID_BUFFER));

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
    auto wf_bad = buildHostPacket(UC3H_FRAME, 0, atomic_frame);
    assert(send(peer1, wf_bad.data(), wf_bad.size(), 0) == ssize_t(wf_bad.size()));
    assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, s1_id, s1_gen2, 0, {}), regs) ==
           uc3_make_err(UC3_ERR_INVALID_BUFFER));
    // Page 0 of kFb16Addr MUST still be 0x11 (zero bytes written from rect 0!).
    assert(mem.readGuest(kFb16Addr, 4) == std::vector<uint8_t>({0x11, 0x11, 0x11, 0x11}));
    mem.assertCanariesIntact();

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
    };
    std::vector<LiveSession> live(UC3_MAX_SESSIONS);
    for (uint32_t i = 0; i < UC3_MAX_SESSIONS; ++i) {
        char app[32];
        snprintf(app, sizeof app, "app-%u", i + 1);
        assert(callBridge(b,
                          buildReq(UC3_OP_OPEN, 0, 0, 0, 0,
                                   buildOpenPayload(kFbAddr, kFbLen, kW, kH, kRb, 32, app)),
                          regs) == uc3_make_ok(0));
        live[i].id = regs[1];
        live[i].gen = regs[2];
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

    // Focus isolation between 9th and 12th concurrent sessions.
    assert(callBridge(b, buildReq(UC3_OP_FOCUS, 1, live[8].id, live[8].gen, 0, {}), regs) ==
           uc3_make_ok(0));
    const uint32_t g9 = regs[1];
    assert(recvHostPacket(live[8].peer).type == UC3H_FOCUS);
    assert(callBridge(b, buildReq(UC3_OP_FOCUS, 1, live[11].id, live[11].gen, 0, {}), regs) ==
           uc3_make_ok(0));
    const uint32_t g12 = regs[1];
    assert(recvHostPacket(live[11].peer).type == UC3H_FOCUS);
    assert(callBridge(b, buildReq(UC3_OP_INPUT, UC3_INPUT_KEY_DOWN, live[8].id, live[8].gen, g9, key_p), regs) ==
           uc3_make_err(UC3_ERR_BAD_GRANT));
    assert(callBridge(b, buildReq(UC3_OP_INPUT, UC3_INPUT_KEY_DOWN, live[11].id, live[11].gen, g12, key_p), regs) ==
           uc3_make_ok(0));
    assert(recvHostPacket(live[11].peer).type == UC3H_INPUT);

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

    // Also attach Terminal, Volume, Store, Notes, then simulate Special -> Restart (reset()).
    setenv("NS_UNCLASSIC_PAIR", dir, 1);
    int term_listener = makeListener(dir, "U");
    int vol_listener = makeListener(dir, "D");
    int store_listener = makeListener(dir, "S");
    assert(b.dispatch("[UNCLASSICT]T", 13, regs) && regs[0] == 0x55430000u);
    int term_peer = accept(term_listener, nullptr, nullptr);
    assert(term_peer >= 0);
    assert(b.dispatch("[UNCLASSICD]T", 13, regs) && regs[0] == 0x55430000u);
    int vol_peer = accept(vol_listener, nullptr, nullptr);
    assert(vol_peer >= 0);
    assert(b.dispatch("[UNCLASSICS]W?", 14, regs) && regs[0] == 0x55430001u);
    int store_peer = accept(store_listener, nullptr, nullptr);
    assert(store_peer >= 0);
    char store_req_byte = 0;
    assert(recv(store_peer, &store_req_byte, 1, 0) == 1 && store_req_byte == '?');

    // Warm restart: reset() retires all active sessions & streams and re-arms!
    b.reset();
    assert(b.active_sessions() == 0);
    char eof_buf[1];
    for (auto &ls : live) {
        if (ls.peer >= 0) {
            assert(recv(ls.peer, eof_buf, 1, 0) == 0);
            close(ls.peer);
        }
    }
    assert(recv(term_peer, eof_buf, 1, 0) == 0); close(term_peer);
    assert(recv(vol_peer, eof_buf, 1, 0) == 0); close(vol_peer);
    assert(recv(store_peer, eof_buf, 1, 0) == 0); close(store_peer);

    // Stale generation from before warm restart is refused.
    assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, live[11].id, live[11].gen, 0, {}), regs) ==
           uc3_make_err(UC3_ERR_NO_SESSION));

    // After warm restart, fresh v3 Open + Terminal + Volume + Store all re-attach!
    assert(callBridge(b,
                      buildReq(UC3_OP_OPEN, 0, 0, 0, 0,
                               buildOpenPayload(kFbAddr, kFbLen, kW, kH, kRb, 32, "post-restart")),
                      regs) == uc3_make_ok(0));
    const uint32_t post_id = regs[1], post_gen = regs[2];
    assert(post_gen != live[11].gen);
    int post_peer = accept(uc3_listener, nullptr, nullptr);
    assert(post_peer >= 0);
    assert(recvHostPacket(post_peer).type == UC3H_OPEN);

    assert(b.dispatch("[UNCLASSICT]T", 13, regs) && regs[0] == 0x55430000u);
    int term_peer2 = accept(term_listener, nullptr, nullptr);
    assert(term_peer2 >= 0);
    assert(b.dispatch("[UNCLASSICD]T", 13, regs) && regs[0] == 0x55430000u);
    int vol_peer2 = accept(vol_listener, nullptr, nullptr);
    assert(vol_peer2 >= 0);
    assert(b.dispatch("[UNCLASSICS]W?", 14, regs) && regs[0] == 0x55430001u);
    int store_peer2 = accept(store_listener, nullptr, nullptr);
    assert(store_peer2 >= 0);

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
    std::vector<uint8_t> small_clip = {'h', 'e', 'l', 'l', 'o'};
    std::vector<uint8_t> clip_pkt = buildHostPacket(UC3H_CLIP_DATA, 0, small_clip);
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
    assert(callBridge(b, buildReq(UC3_OP_CLIPBOARD, UC3_CLIP_GET, eof_id, eof_gen, 0, clip_get_req), regs) ==
           uc3_make_ok(0));
    assert(regs[1] == 5u && regs[2] == 5u);
    assert(memcmp(mem.pages[kIsolatedPage].data() + 0xF00u, "hello", 5) == 0);

    // 2) Send 5-byte truncated header (no body) and close peer immediately:
    // Acquire must deliver UC3_ACQ_CLOSED instead of wedging UC3_OK(0).
    const uint8_t trunc_hdr[5] = {0x00, 0x01, 0x00, 0x00, 0x00};
    assert(send(eof_peer, trunc_hdr, sizeof trunc_hdr, 0) == 5);
    close(eof_peer);

    assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, eof_id, eof_gen, 0, {}), regs) ==
           uc3_make_ok(UC3_ACQ_CLOSED));
    assert(callBridge(b, buildReq(UC3_OP_ACQUIRE, 0, eof_id, eof_gen, 0, {}), regs) ==
           uc3_make_err(UC3_ERR_DISCONNECTED));

    assert(callBridge(b, buildReq(UC3_OP_CLOSE, 0, eof_id, eof_gen, 0, {}), regs) ==
           uc3_make_ok(0));

    close(term_peer2);
    close(vol_peer2);
    close(store_peer2);
    close(term_listener);
    close(vol_listener);
    close(store_listener);
    close(uc3_listener);

    for (const char *name : {UC3_SOCKET_NAME, "U", "D", "S"}) {
        char sock[256];
        snprintf(sock, sizeof sock, "%s/%s", dir, name);
        unlink(sock);
    }
    assert(rmdir(dir) == 0);
    return 0;
}
