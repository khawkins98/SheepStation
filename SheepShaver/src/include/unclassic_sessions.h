// Dynamic graphical UnClassic FE67 v3 session manager.
// Accessed on the emulation thread. All callers share the Classic trust domain;
// session IDs, monotonic generations and focus grants prevent accidental replay
// and stale writes, while page-wise guest memory validation enforces VM-ON safety.
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>

#ifdef __APPLE__
#include <errno.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#endif

#include "unclassic_abi_v3.h"

struct Uc3GuestMemOps {
    uint8_t *(*access_ex)(uint32_t addr, uint32_t len, int access,
                          int *out_reason, uint32_t *out_pa, int *out_arch) = nullptr;
    bool (*is_mmio)(uint32_t addr) = nullptr;
    uint32_t (*rom_base)() = nullptr;
    uint32_t rom_size = 0;
    uint32_t (*sheepmem_base)() = nullptr;
    uint32_t (*sheepmem_size)() = nullptr;
    uint32_t (*kernel_data_addr)() = nullptr;
    uint32_t kernel_data_base = 0;
    uint32_t kernel_data2_base = 0;
    uint32_t kernel_area_size = 0;
    int access_read = 1;
    int access_write = 2;
};

class UnclassicSessions {
    Uc3GuestMemOps mem_ops{};

#ifdef __APPLE__
    static constexpr size_t kMaxTxQueue = 2u * 1024u * 1024u;
    static constexpr size_t kMaxRxBuffer = UC3_HOST_MAX_FRAME + UC3_HOST_HDR_LEN;
    static constexpr size_t kPageSize = 0x1000u;

    struct Slot {
        bool active = false;
        int fd = -1;
        uint32_t id = 0;
        uint32_t generation = 0;
        uint32_t buf_addr = 0;
        uint32_t buf_len = 0;
        uint16_t width = 0;
        uint16_t height = 0;
        uint16_t row_bytes = 0;
        uint8_t pixel_depth = 0;
        bool eof = false;
        bool closed_delivered = false;
        uint32_t close_reason = 0;
        std::vector<uint8_t> tx_buf;
        size_t tx_off = 0;
        std::vector<uint8_t> rx_buf;
        size_t rx_off = 0;
        std::vector<uint8_t> clip_data;
        uint64_t traps = 0;
        uint64_t frames = 0;
        uint64_t rx_bytes = 0;
        uint64_t frame_bytes = 0;
    };

    Slot slots[UC3_MAX_SESSIONS];
    uint32_t serial = 0;
    uint32_t owner_session = 0;
    uint32_t owner_gen = 0;
    uint32_t owner_grant = 0;
    uint64_t total_traps_ = 0;
    uint64_t total_frames_ = 0;
    uint64_t total_rx_bytes_ = 0;
    uint64_t total_frame_bytes_ = 0;

    // Never wrap a session generation or focus grant back to a previously issued ID.
    uint32_t issue() { return serial == UINT32_MAX ? 0 : ++serial; }

    void retire(Slot &s) {
        if (s.active && s.traps > 0) {
            fprintf(stderr,
                    "[UC3-STATS] session=%u frames=%llu traps=%llu rx_bytes=%llu frame_bytes=%llu\n",
                    s.id,
                    (unsigned long long)s.frames,
                    (unsigned long long)s.traps,
                    (unsigned long long)s.rx_bytes,
                    (unsigned long long)s.frame_bytes);
        }
        if (s.active && owner_session == s.id && owner_gen == s.generation) {
            owner_session = 0;
            owner_gen = 0;
            owner_grant = 0;
        }
        if (s.fd >= 0) {
            close(s.fd);
            s.fd = -1;
        }
        s = Slot{};
    }

    static int openUc3Socket(bool *has_valid_dir) {
        *has_valid_dir = false;
        if (getenv("NS_UNCLASSIC_SOCKET")) return -1;
        auto valid_dir = [](const char *d) -> bool {
            sockaddr_un addr{};
            return d && d[0] == '/' &&
                   strlen(d) + 1 + strlen(UC3_SOCKET_NAME) < sizeof addr.sun_path;
        };
        const char *dir = getenv("NS_UNCLASSIC_DIR");
        const char *pair = getenv("NS_UNCLASSIC_PAIR");
        if (valid_dir(dir)) {
            *has_valid_dir = true;
            const int fd = connectUc3(dir);
            if (fd >= 0) return fd;
        }
        if (valid_dir(pair) && (!dir || strcmp(dir, pair) != 0)) {
            *has_valid_dir = true;
            const int fd = connectUc3(pair);
            if (fd >= 0) return fd;
        }
        return -1;
    }

    static int connectUc3(const char *dir) {
        sockaddr_un addr{};
        const size_t n = strlen(dir);
        const size_t sname_len = strlen(UC3_SOCKET_NAME);
        if (n + 1 + sname_len >= sizeof addr.sun_path) return -1;
        addr.sun_family = AF_UNIX;
        addr.sun_len = sizeof addr;
        memcpy(addr.sun_path, dir, n);
        addr.sun_path[n] = '/';
        memcpy(addr.sun_path + n + 1, UC3_SOCKET_NAME, sname_len + 1);

        int fd = socket(AF_UNIX, SOCK_STREAM, 0);
        if (fd < 0) return -1;
        int one = 1;
        if (fcntl(fd, F_SETFD, FD_CLOEXEC) < 0 ||
            fcntl(fd, F_SETFL, O_NONBLOCK) < 0 ||
            setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one) != 0) {
            close(fd);
            return -1;
        }
        int buf_sz = 4 * 1024 * 1024;
        (void)setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &buf_sz, sizeof buf_sz);
        (void)setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &buf_sz, sizeof buf_sz);
        if (connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof addr) != 0 &&
            errno != EINPROGRESS) {
            close(fd);
            return -1;
        }
        return fd;
    }

    static bool spansOverlap(uint32_t a_base, uint32_t a_len, uint32_t b_base, uint32_t b_len) {
        if (a_len == 0 || b_len == 0) return false;
        const uint64_t a0 = a_base;
        const uint64_t a1 = a0 + a_len;
        const uint64_t b0 = b_base;
        const uint64_t b1 = b0 + b_len;
        return a0 < b1 && b0 < a1;
    }

    uint16_t checkForbiddenRange(uint32_t addr, uint32_t len) const {
        if (len == 0 || uint64_t(addr) + uint64_t(len) > 0x100000000ULL)
            return UC3_ERR_INVALID_BUFFER;
        if (addr < UC3_LOWMEM_GUARD)
            return UC3_ERR_FORBIDDEN_RANGE;
        if (mem_ops.rom_size > 0 && mem_ops.rom_base) {
            const uint32_t rb = mem_ops.rom_base();
            if (rb != 0 && spansOverlap(addr, len, rb, mem_ops.rom_size))
                return UC3_ERR_FORBIDDEN_RANGE;
        }
        if (mem_ops.sheepmem_base && mem_ops.sheepmem_size) {
            const uint32_t sb = mem_ops.sheepmem_base();
            const uint32_t ss = mem_ops.sheepmem_size();
            if (ss > 0 && spansOverlap(addr, len, sb, ss))
                return UC3_ERR_FORBIDDEN_RANGE;
        }
        if (mem_ops.kernel_area_size > 0) {
            if (mem_ops.kernel_data_addr) {
                const uint32_t kda = mem_ops.kernel_data_addr();
                if (kda != 0 && spansOverlap(addr, len, kda, mem_ops.kernel_area_size))
                    return UC3_ERR_FORBIDDEN_RANGE;
            }
            if (mem_ops.kernel_data_base != 0 &&
                spansOverlap(addr, len, mem_ops.kernel_data_base, mem_ops.kernel_area_size))
                return UC3_ERR_FORBIDDEN_RANGE;
            if (mem_ops.kernel_data2_base != 0 &&
                spansOverlap(addr, len, mem_ops.kernel_data2_base, mem_ops.kernel_area_size))
                return UC3_ERR_FORBIDDEN_RANGE;
        }
        return UC3_ERR_NONE;
    }

    uint16_t validateGuestRange(uint32_t addr, uint32_t len, bool write) const {
        const uint16_t range_err = checkForbiddenRange(addr, len);
        if (range_err != UC3_ERR_NONE) return range_err;
        if (!mem_ops.access_ex) return UC3_ERR_INVALID_BUFFER;

        const int access = write ? mem_ops.access_write : mem_ops.access_read;
        uint32_t cur = addr;
        uint32_t rem = len;
        while (rem > 0) {
            const uint32_t page_rem = uint32_t(kPageSize) - (cur & uint32_t(kPageSize - 1));
            const uint32_t chunk = rem < page_rem ? rem : page_rem;
            if (mem_ops.is_mmio &&
                (mem_ops.is_mmio(cur) || mem_ops.is_mmio(cur + chunk - 1u))) {
                return UC3_ERR_FORBIDDEN_RANGE;
            }
            int reason = 0;
            if (!mem_ops.access_ex(cur, chunk, access, &reason, nullptr, nullptr)) {
                return UC3_ERR_INVALID_BUFFER;
            }
            cur += chunk;
            rem -= chunk;
        }
        return UC3_ERR_NONE;
    }

    bool writeGuestBytes(uint32_t addr, const uint8_t *src, uint32_t len) const {
        if (!mem_ops.access_ex) return false;
        uint32_t cur = addr;
        uint32_t rem = len;
        while (rem > 0) {
            const uint32_t page_rem = uint32_t(kPageSize) - (cur & uint32_t(kPageSize - 1));
            const uint32_t chunk = rem < page_rem ? rem : page_rem;
            if (mem_ops.is_mmio &&
                (mem_ops.is_mmio(cur) || mem_ops.is_mmio(cur + chunk - 1u))) {
                return false;
            }
            uint8_t *dst = mem_ops.access_ex(cur, chunk, mem_ops.access_write, nullptr, nullptr, nullptr);
            if (!dst) return false;
            memcpy(dst, src, chunk);
            cur += chunk;
            src += chunk;
            rem -= chunk;
        }
        return true;
    }

    bool readGuestBytes(uint32_t addr, uint8_t *dst, uint32_t len) const {
        if (!mem_ops.access_ex) return false;
        uint32_t cur = addr;
        uint32_t rem = len;
        while (rem > 0) {
            const uint32_t page_rem = uint32_t(kPageSize) - (cur & uint32_t(kPageSize - 1));
            const uint32_t chunk = rem < page_rem ? rem : page_rem;
            if (mem_ops.is_mmio &&
                (mem_ops.is_mmio(cur) || mem_ops.is_mmio(cur + chunk - 1u))) {
                return false;
            }
            const uint8_t *src = mem_ops.access_ex(cur, chunk, mem_ops.access_read, nullptr, nullptr, nullptr);
            if (!src) return false;
            memcpy(dst, src, chunk);
            cur += chunk;
            dst += chunk;
            rem -= chunk;
        }
        return true;
    }

    uint16_t validatePixelGeometryAndBuffer(uint32_t buf_addr, uint32_t buf_len,
                                            uint16_t width, uint16_t height,
                                            uint16_t row_bytes, uint8_t pixel_depth) const {
        if (pixel_depth != 32 && pixel_depth != 16)
            return UC3_ERR_INVALID_ARG;
        if (width < UC3_MIN_WIDTH || width > UC3_MAX_WIDTH ||
            height < UC3_MIN_HEIGHT || height > UC3_MAX_HEIGHT)
            return UC3_ERR_INVALID_ARG;
        const uint32_t bpp = pixel_depth / 8u;
        const uint32_t min_rb = uint32_t(width) * bpp;
        if (row_bytes > UC3_MAX_ROWBYTES || (row_bytes & 3u) != 0 || row_bytes < min_rb)
            return UC3_ERR_INVALID_BUFFER;
        const uint64_t needed = uint64_t(row_bytes) * uint64_t(height);
        if (buf_len == 0 || buf_len > UC3_MAX_BUFFER_BYTES || uint64_t(buf_len) < needed)
            return UC3_ERR_INVALID_BUFFER;
        return validateGuestRange(buf_addr, buf_len, true);
    }

    bool flushTx(Slot &s) {
        while (s.tx_off < s.tx_buf.size()) {
            if (s.fd < 0) return false;
            const size_t rem = s.tx_buf.size() - s.tx_off;
            const ssize_t n = send(s.fd, s.tx_buf.data() + s.tx_off, rem, 0);
            if (n > 0) {
                s.tx_off += size_t(n);
            } else if (n < 0 && errno == EINTR) {
                continue;
            } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                break;
            } else {
                close(s.fd);
                s.fd = -1;
                s.eof = true;
                return false;
            }
        }
        if (s.tx_off == s.tx_buf.size()) {
            s.tx_buf.clear();
            s.tx_off = 0;
        } else if (s.tx_off >= 4096) {
            s.tx_buf.erase(s.tx_buf.begin(), s.tx_buf.begin() + ptrdiff_t(s.tx_off));
            s.tx_off = 0;
        }
        return true;
    }

    uint16_t sendPacket(Slot &s, uint16_t type, uint16_t flags,
                        const uint8_t *payload, uint32_t plen) {
        if (s.fd < 0) return UC3_ERR_DISCONNECTED;
        if (!flushTx(s)) return UC3_ERR_DISCONNECTED;
        const size_t pending = s.tx_buf.size() - s.tx_off;
        if (pending + UC3_HOST_HDR_LEN + size_t(plen) > kMaxTxQueue)
            return UC3_ERR_BUSY;
        uint8_t hdr[UC3_HOST_HDR_LEN];
        uc3_put_be16(hdr + 0, type);
        uc3_put_be16(hdr + 2, flags);
        uc3_put_be32(hdr + 4, plen);
        s.tx_buf.insert(s.tx_buf.end(), hdr, hdr + UC3_HOST_HDR_LEN);
        if (plen > 0 && payload)
            s.tx_buf.insert(s.tx_buf.end(), payload, payload + plen);
        if (!flushTx(s)) return UC3_ERR_DISCONNECTED;
        return UC3_ERR_NONE;
    }

    static bool validAppId(const uint8_t *app_id, size_t len) {
        if (len < 1 || len > UC3_MAX_APP_ID_LEN) return false;
        for (size_t i = 0; i < len; ++i) {
            const uint8_t c = app_id[i];
            if (c == 0 || c == '/' || c == '\\' || c < 0x20 || c == 0x7f)
                return false;
        }
        return true;
    }

    bool handleOpen(const uint8_t *payload, size_t plen,
                  uint32_t session_id, uint32_t generation, uint32_t *d) {
        if (session_id != 0 || generation != 0 || plen < 16) {
            d[0] = uc3_make_err(UC3_ERR_INVALID_ARG);
            return true;
        }
        const uint32_t buf_addr = uc3_get_be32(payload + 0);
        const uint32_t buf_len = uc3_get_be32(payload + 4);
        const uint16_t width = uc3_get_be16(payload + 8);
        const uint16_t height = uc3_get_be16(payload + 10);
        const uint16_t row_bytes = uc3_get_be16(payload + 12);
        const uint8_t pixel_depth = payload[14];
        const uint8_t app_id_len = payload[15];
        if (plen != 16u + size_t(app_id_len) || !validAppId(payload + 16, app_id_len)) {
            d[0] = uc3_make_err(UC3_ERR_INVALID_ARG);
            return true;
        }
        const uint16_t buf_err = validatePixelGeometryAndBuffer(
            buf_addr, buf_len, width, height, row_bytes, pixel_depth);
        if (buf_err != UC3_ERR_NONE) {
            d[0] = uc3_make_err(buf_err);
            return true;
        }
        bool has_dir = false;
        if (getenv("NS_UNCLASSIC_SOCKET")) {
            d[0] = 0;
            return true;
        }
        int free_idx = -1;
        for (size_t i = 0; i < UC3_MAX_SESSIONS; ++i) {
            if (!slots[i].active) {
                free_idx = int(i);
                break;
            }
        }
        if (free_idx < 0) {
            // Check transport presence before claiming UC3_ERR_BUSY? Wait: if 32 slots
            // are already active, transport was already present.
            d[0] = uc3_make_err(UC3_ERR_BUSY);
            return true;
        }
        const int fd = openUc3Socket(&has_dir);
        if (fd < 0) {
            (void)has_dir;
            d[0] = 0;
            return true;
        }
        const uint32_t gen = issue();
        if (!gen) {
            close(fd);
            d[0] = uc3_make_err(UC3_ERR_OVERFLOW);
            return true;
        }
        Slot &s = slots[free_idx];
        s = Slot{};
        s.active = true;
        s.fd = fd;
        s.id = uint32_t(free_idx + 1);
        s.generation = gen;
        s.buf_addr = buf_addr;
        s.buf_len = buf_len;
        s.width = width;
        s.height = height;
        s.row_bytes = row_bytes;
        s.pixel_depth = pixel_depth;
        s.traps = 1;
        ++total_traps_;

        uint8_t msg[14 + UC3_MAX_APP_ID_LEN];
        uc3_put_be32(msg + 0, s.id);
        uc3_put_be32(msg + 4, s.generation);
        uc3_put_be16(msg + 8, s.width);
        uc3_put_be16(msg + 10, s.height);
        msg[12] = s.pixel_depth;
        msg[13] = app_id_len;
        memcpy(msg + 14, payload + 16, app_id_len);
        const uint16_t send_err = sendPacket(s, UC3H_OPEN, 0, msg, 14u + app_id_len);
        if (send_err != UC3_ERR_NONE) {
            retire(s);
            d[0] = uc3_make_err(send_err);
            return true;
        }
        d[0] = uc3_make_ok(0);
        d[1] = s.id;
        d[2] = s.generation;
        d[3] = UC3_ABI_VERSION;
        return true;
    }

    uint16_t applyFramePacket(Slot &s, const uint8_t *pp, uint32_t plen_pkt,
                              uint16_t *out_flags, uint32_t *out_rev,
                              uint32_t *out_d2, uint32_t *out_d3,
                              bool *consumed_frame) {
        *consumed_frame = false;
        if (plen_pkt < 12) return UC3_ERR_INVALID_ARG;
        const uint32_t rev = uc3_get_be32(pp + 0);
        const uint16_t fb_w = uc3_get_be16(pp + 4);
        const uint16_t fb_h = uc3_get_be16(pp + 6);
        const uint16_t frame_flags = uc3_get_be16(pp + 8);
        const uint16_t rect_count = uc3_get_be16(pp + 10);

        if (fb_w != s.width || fb_h != s.height) {
            // Stale frame for previous geometry: drop safely without writing.
            return UC3_ERR_NONE;
        }
        const uint8_t frame_depth = (frame_flags & UC3H_FRAME_DEPTH16) ? 16u : 32u;
        if (frame_depth != s.pixel_depth) return UC3_ERR_INVALID_ARG;
        const uint32_t bpp = s.pixel_depth / 8u;

        // Pass 1: parse all dirty rectangles and validate every guest page touched.
        size_t off = 12;
        for (uint16_t i = 0; i < rect_count; ++i) {
            if (off + 8 > plen_pkt) return UC3_ERR_INVALID_ARG;
            const uint16_t x = uc3_get_be16(pp + off + 0);
            const uint16_t y = uc3_get_be16(pp + off + 2);
            const uint16_t w = uc3_get_be16(pp + off + 4);
            const uint16_t h = uc3_get_be16(pp + off + 6);
            off += 8;
            if (w == 0 || h == 0 || uint32_t(x) + w > s.width || uint32_t(y) + h > s.height)
                return UC3_ERR_INVALID_ARG;
            const uint64_t line_bytes64 = uint64_t(w) * bpp;
            const uint64_t rect_bytes64 = line_bytes64 * h;
            if (line_bytes64 > s.row_bytes || off + rect_bytes64 > plen_pkt)
                return UC3_ERR_INVALID_ARG;
            const uint32_t line_bytes = uint32_t(line_bytes64);
            for (uint16_t row = 0; row < h; ++row) {
                const uint64_t row_off = uint64_t(y + row) * s.row_bytes + uint64_t(x) * bpp;
                if (row_off + line_bytes > s.buf_len ||
                    uint64_t(s.buf_addr) + row_off + line_bytes > 0x100000000ULL)
                    return UC3_ERR_INVALID_BUFFER;
                const uint32_t dst_addr = s.buf_addr + uint32_t(row_off);
                const uint16_t err = validateGuestRange(dst_addr, line_bytes, true);
                if (err != UC3_ERR_NONE) return err;
            }
            off += size_t(rect_bytes64);
        }
        if (off != plen_pkt) return UC3_ERR_INVALID_ARG;

        // Pass 2: all pages validated -> write dirty rect scanlines & compute union rect.
        uint16_t min_x = 0, min_y = 0, max_x = 0, max_y = 0;
        if (rect_count > 0) {
            min_x = s.width;
            min_y = s.height;
        }
        off = 12;
        for (uint16_t i = 0; i < rect_count; ++i) {
            const uint16_t x = uc3_get_be16(pp + off + 0);
            const uint16_t y = uc3_get_be16(pp + off + 2);
            const uint16_t w = uc3_get_be16(pp + off + 4);
            const uint16_t h = uc3_get_be16(pp + off + 6);
            off += 8;
            const uint32_t line_bytes = uint32_t(w) * bpp;
            for (uint16_t row = 0; row < h; ++row) {
                const uint32_t dst_addr =
                    s.buf_addr + uint32_t(y + row) * s.row_bytes + uint32_t(x) * bpp;
                if (!writeGuestBytes(dst_addr, pp + off, line_bytes))
                    return UC3_ERR_INVALID_BUFFER;
                off += line_bytes;
                s.frame_bytes += line_bytes;
                total_frame_bytes_ += line_bytes;
            }
            if (x < min_x) min_x = x;
            if (y < min_y) min_y = y;
            if (x + w > max_x) max_x = uint16_t(x + w);
            if (y + h > max_y) max_y = uint16_t(y + h);
        }

        uint16_t acq = UC3_ACQ_FRAME;
        if (frame_flags & UC3H_FRAME_FULL) acq |= UC3_ACQ_FULL;
        *out_flags = acq;
        *out_rev = rev;
        if (rect_count > 0) {
            *out_d2 = (uint32_t(min_y) << 16) | uint32_t(min_x);
            *out_d3 = (uint32_t(max_y) << 16) | uint32_t(max_x);
        } else {
            *out_d2 = 0;
            *out_d3 = 0;
        }
        *consumed_frame = true;
        ++s.frames;
        ++total_frames_;
        return UC3_ERR_NONE;
    }

    void handleAcquire(Slot &s, size_t plen, uint32_t *d) {
        if (plen != 0) {
            d[0] = uc3_make_err(UC3_ERR_INVALID_ARG);
            return;
        }
        if (s.fd >= 0) {
            (void)flushTx(s);
            uint8_t tmp[65536];
            while (s.fd >= 0 && (s.rx_buf.size() - s.rx_off) < kMaxRxBuffer) {
                const size_t avail = kMaxRxBuffer - (s.rx_buf.size() - s.rx_off);
                const size_t want = avail < sizeof tmp ? avail : sizeof tmp;
                const ssize_t n = recv(s.fd, tmp, want, 0);
                if (n > 0) {
                    s.rx_buf.insert(s.rx_buf.end(), tmp, tmp + n);
                    s.rx_bytes += uint64_t(n);
                    total_rx_bytes_ += uint64_t(n);
                } else if (n == 0) {
                    close(s.fd);
                    s.fd = -1;
                    s.eof = true;
                    break;
                } else if (errno == EINTR) {
                    continue;
                } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    break;
                } else {
                    close(s.fd);
                    s.fd = -1;
                    s.eof = true;
                    break;
                }
            }
        } else if (s.rx_buf.size() == s.rx_off) {
            if (s.eof && !s.closed_delivered) {
                s.closed_delivered = true;
                d[0] = uc3_make_ok(UC3_ACQ_CLOSED);
                d[1] = s.close_reason;
                return;
            }
            d[0] = uc3_make_err(UC3_ERR_DISCONNECTED);
            return;
        }

        uint16_t acq_flags = 0;
        bool have_d1 = false;
        uint32_t out_d1 = 0, out_d2 = 0, out_d3 = 0;
        uint16_t fatal_err = UC3_ERR_NONE;

        while (s.rx_buf.size() - s.rx_off >= UC3_HOST_HDR_LEN) {
            const uint8_t *hdr = s.rx_buf.data() + s.rx_off;
            const uint16_t ptype = uc3_get_be16(hdr + 0);
            (void)uc3_get_be16(hdr + 2);
            const uint32_t plen_pkt = uc3_get_be32(hdr + 4);
            if (plen_pkt > UC3_HOST_MAX_FRAME) {
                if (s.fd >= 0) { close(s.fd); s.fd = -1; }
                s.eof = true;
                s.rx_buf.clear();
                s.rx_off = 0;
                fatal_err = UC3_ERR_OVERFLOW;
                break;
            }
            if (s.rx_buf.size() - s.rx_off < UC3_HOST_HDR_LEN + size_t(plen_pkt))
                break;

            if (have_d1 && (ptype == UC3H_FRAME || ptype == UC3H_RESIZED || ptype == UC3H_CLOSED))
                break;

            const uint8_t *pp = hdr + UC3_HOST_HDR_LEN;
            s.rx_off += UC3_HOST_HDR_LEN + size_t(plen_pkt);

            if (ptype == UC3H_CLIP_DATA) {
                if (plen_pkt <= UC3_CLIP_MAX_BYTES) {
                    s.clip_data.assign(pp, pp + plen_pkt);
                    acq_flags |= UC3_ACQ_CLIP_READY;
                }
            } else if (ptype == UC3H_FRAME) {
                uint16_t f_flags = 0;
                uint32_t f_rev = 0, f_d2 = 0, f_d3 = 0;
                bool consumed = false;
                const uint16_t err = applyFramePacket(
                    s, pp, plen_pkt, &f_flags, &f_rev, &f_d2, &f_d3, &consumed);
                if (err != UC3_ERR_NONE) {
                    fatal_err = err;
                    break;
                }
                if (consumed) {
                    acq_flags |= f_flags;
                    out_d1 = f_rev;
                    out_d2 = f_d2;
                    out_d3 = f_d3;
                    have_d1 = true;
                    break;
                }
            } else if (ptype == UC3H_RESIZED) {
                if (plen_pkt < 6) {
                    fatal_err = UC3_ERR_INVALID_ARG;
                    break;
                }
                const uint16_t rw = uc3_get_be16(pp + 0);
                const uint16_t rh = uc3_get_be16(pp + 2);
                acq_flags |= UC3_ACQ_RESIZED;
                out_d1 = (uint32_t(rw) << 16) | uint32_t(rh);
                have_d1 = true;
                break;
            } else if (ptype == UC3H_CLOSED) {
                s.close_reason = (plen_pkt >= 4) ? uc3_get_be32(pp) : 0u;
                s.eof = true;
                if (s.fd >= 0) { close(s.fd); s.fd = -1; }
                s.closed_delivered = true;
                acq_flags |= UC3_ACQ_CLOSED;
                out_d1 = s.close_reason;
                have_d1 = true;
                break;
            }
        }

        if (!have_d1 && fatal_err == UC3_ERR_NONE && s.eof && s.rx_off < s.rx_buf.size()) {
            // Peer closed or errored mid-packet; discard the truncated tail so
            // UC3_ACQ_CLOSED is still delivered instead of wedging Acquire at 0.
            s.rx_buf.clear();
            s.rx_off = 0;
        }
        if (s.rx_off == s.rx_buf.size()) {
            s.rx_buf.clear();
            s.rx_off = 0;
        } else if (s.rx_off >= 65536) {
            s.rx_buf.erase(s.rx_buf.begin(), s.rx_buf.begin() + ptrdiff_t(s.rx_off));
            s.rx_off = 0;
        }

        if (fatal_err != UC3_ERR_NONE) {
            d[0] = uc3_make_err(fatal_err);
            return;
        }
        if (!have_d1 && s.eof && !s.closed_delivered && s.rx_buf.size() == s.rx_off) {
            s.closed_delivered = true;
            acq_flags |= UC3_ACQ_CLOSED;
            out_d1 = s.close_reason;
        }
        d[0] = uc3_make_ok(acq_flags);
        d[1] = out_d1;
        d[2] = out_d2;
        d[3] = out_d3;
    }

    void handleClipboard(Slot &s, uint16_t flags, const uint8_t *payload, size_t plen, uint32_t *d) {
        if (plen != 8 && flags != UC3_CLIP_ARM_COPY) {
            d[0] = uc3_make_err(UC3_ERR_INVALID_ARG);
            return;
        }
        if (flags == UC3_CLIP_PUT) {
            const uint32_t buf_addr = uc3_get_be32(payload + 0);
            const uint32_t byte_len = uc3_get_be32(payload + 4);
            if (byte_len > UC3_CLIP_MAX_BYTES) {
                d[0] = uc3_make_err(UC3_ERR_OVERFLOW);
                return;
            }
            if (byte_len == 0) {
                const uint16_t serr = sendPacket(s, UC3H_CLIP_PUT, 0, nullptr, 0);
                d[0] = serr == UC3_ERR_NONE ? uc3_make_ok(0) : uc3_make_err(serr);
                return;
            }
            const uint16_t verr = validateGuestRange(buf_addr, byte_len, false);
            if (verr != UC3_ERR_NONE) {
                d[0] = uc3_make_err(verr);
                return;
            }
            std::vector<uint8_t> tmp(byte_len);
            if (!readGuestBytes(buf_addr, tmp.data(), byte_len)) {
                d[0] = uc3_make_err(UC3_ERR_INVALID_BUFFER);
                return;
            }
            const uint16_t serr = sendPacket(s, UC3H_CLIP_PUT, 0, tmp.data(), byte_len);
            d[0] = serr == UC3_ERR_NONE ? uc3_make_ok(0) : uc3_make_err(serr);
        } else if (flags == UC3_CLIP_GET) {
            const uint32_t buf_addr = uc3_get_be32(payload + 0);
            const uint32_t cap_len = uc3_get_be32(payload + 4);
            const uint32_t total = uint32_t(s.clip_data.size());
            if (cap_len == 0) {
                d[0] = uc3_make_ok(0);
                d[1] = 0;
                d[2] = total;
                return;
            }
            const uint32_t written = total < cap_len ? total : cap_len;
            const uint32_t check_len = (written > 0) ? written : 1u;
            const uint16_t verr = validateGuestRange(buf_addr, check_len, true);
            if (verr != UC3_ERR_NONE) {
                d[0] = uc3_make_err(verr);
                return;
            }
            if (written == 0) {
                s.clip_data.clear();
                d[0] = uc3_make_ok(0);
                d[1] = 0;
                d[2] = total;
                return;
            }
            if (!writeGuestBytes(buf_addr, s.clip_data.data(), written)) {
                d[0] = uc3_make_err(UC3_ERR_INVALID_BUFFER);
                return;
            }
            s.clip_data.clear();
            d[0] = uc3_make_ok(0);
            d[1] = written;
            d[2] = total;
        } else if (flags == UC3_CLIP_ARM_COPY) {
            if (plen != 0) {
                d[0] = uc3_make_err(UC3_ERR_INVALID_ARG);
                return;
            }
            const uint16_t serr = sendPacket(s, UC3H_CLIP_ARM_COPY, 0, nullptr, 0);
            d[0] = serr == UC3_ERR_NONE ? uc3_make_ok(0) : uc3_make_err(serr);
        } else {
            d[0] = uc3_make_err(UC3_ERR_INVALID_ARG);
        }
    }
#endif

public:
    void set_mem_ops(const Uc3GuestMemOps &ops) {
        mem_ops = ops;
    }

    uint64_t total_traps() const {
#ifdef __APPLE__
        return total_traps_;
#else
        return 0;
#endif
    }

    uint64_t total_frames() const {
#ifdef __APPLE__
        return total_frames_;
#else
        return 0;
#endif
    }

    uint64_t total_rx_bytes() const {
#ifdef __APPLE__
        return total_rx_bytes_;
#else
        return 0;
#endif
    }

    uint64_t total_frame_bytes() const {
#ifdef __APPLE__
        return total_frame_bytes_;
#else
        return 0;
#endif
    }

    uint32_t active_sessions() const {
#ifdef __APPLE__
        uint32_t n = 0;
        for (const auto &s : slots) if (s.active) ++n;
        return n;
#else
        return 0;
#endif
    }

    void reset() {
#ifdef __APPLE__
        for (auto &s : slots) retire(s);
        owner_session = 0;
        owner_gen = 0;
        owner_grant = 0;
#endif
    }

    // [UNCLASSIC3] + version(u8) + op(u8) + flags(be16) + session_id(be32) +
    // generation(be32) + grant(be32) + payload.
    template<size_t N>
    void dispatch(const char *m, size_t len, uint32_t (&d)[N]) {
        static_assert(N >= 4, "FE67 reply needs D0..D3");
        memset(d, 0, 4 * sizeof *d);
#ifdef __APPLE__
        if (len < UC3_HDR_LEN || len > UC3_MAX_PSTR_LEN) return;
        if (memcmp(m, UC3_MAGIC, UC3_MAGIC_LEN) != 0) return;
        const auto *ub = reinterpret_cast<const uint8_t *>(m);
        if (ub[12] != UC3_ABI_VERSION) return;

        const uint8_t op = ub[13];
        const uint16_t flags = uc3_get_be16(ub + 14);
        const uint32_t session_id = uc3_get_be32(ub + 16);
        const uint32_t generation = uc3_get_be32(ub + 20);
        const uint32_t grant = uc3_get_be32(ub + 24);
        const uint8_t *payload = ub + UC3_HDR_LEN;
        const size_t plen = len - UC3_HDR_LEN;

        if (op == UC3_OP_LIST || op == UC3_OP_INSTALL_REQ) {
            d[0] = uc3_make_err(UC3_ERR_UNSUPPORTED);
            return;
        }
        if (op == UC3_OP_OPEN) {
            handleOpen(payload, plen, session_id, generation, d);
            return;
        }

        if (session_id < 1 || session_id > UC3_MAX_SESSIONS) {
            d[0] = uc3_make_err(UC3_ERR_NO_SESSION);
            return;
        }
        Slot &s = slots[session_id - 1];
        if (!s.active) {
            d[0] = uc3_make_err(UC3_ERR_NO_SESSION);
            return;
        }
        if (s.generation != generation) {
            d[0] = uc3_make_err(UC3_ERR_BAD_GENERATION);
            return;
        }
        ++s.traps;
        ++total_traps_;

        if (op == UC3_OP_CLOSE) {
            if (plen != 0) {
                d[0] = uc3_make_err(UC3_ERR_INVALID_ARG);
                return;
            }
            if (s.fd >= 0) (void)sendPacket(s, UC3H_CLOSE, 0, nullptr, 0);
            retire(s);
            d[0] = uc3_make_ok(0);
            return;
        }

        if (op == UC3_OP_ACQUIRE) {
            handleAcquire(s, plen, d);
            return;
        }

        if (s.fd < 0) {
            d[0] = uc3_make_err(UC3_ERR_DISCONNECTED);
            return;
        }

        if (op == UC3_OP_PRESENT) {
            if (plen != 4) {
                d[0] = uc3_make_err(UC3_ERR_INVALID_ARG);
                return;
            }
            const uint16_t serr = sendPacket(s, UC3H_PRESENT, 0, payload, 4);
            if (serr != UC3_ERR_NONE) {
                d[0] = uc3_make_err(serr);
                return;
            }
            d[0] = uc3_make_ok(0);
            d[1] = uc3_get_be32(payload);
        } else if (op == UC3_OP_FOCUS) {
            if (plen != 0 || (flags != 0 && flags != 1)) {
                d[0] = uc3_make_err(UC3_ERR_INVALID_ARG);
                return;
            }
            if (flags == 1) {
                const uint32_t g = issue();
                if (!g) {
                    d[0] = uc3_make_err(UC3_ERR_OVERFLOW);
                    return;
                }
                const uint8_t focused = 1;
                const uint16_t serr = sendPacket(s, UC3H_FOCUS, 0, &focused, 1);
                if (serr != UC3_ERR_NONE) {
                    d[0] = uc3_make_err(serr);
                    return;
                }
                owner_session = s.id;
                owner_gen = s.generation;
                owner_grant = g;
                d[0] = uc3_make_ok(0);
                d[1] = g;
            } else {
                if (owner_session == s.id && owner_gen == s.generation) {
                    if (grant != 0 && grant != owner_grant) {
                        d[0] = uc3_make_err(UC3_ERR_BAD_GRANT);
                        return;
                    }
                    owner_session = 0;
                    owner_gen = 0;
                    owner_grant = 0;
                }
                const uint8_t focused = 0;
                const uint16_t serr = sendPacket(s, UC3H_FOCUS, 0, &focused, 1);
                if (serr != UC3_ERR_NONE) {
                    d[0] = uc3_make_err(serr);
                    return;
                }
                d[0] = uc3_make_ok(0);
                d[1] = 0;
            }
        } else if (op == UC3_OP_INPUT) {
            size_t expected_len = 0;
            bool requires_grant = true;
            switch (flags) {
            case UC3_INPUT_KEY_DOWN:
            case UC3_INPUT_KEY_UP:
            case UC3_INPUT_POINTER_MOVE:
            case UC3_INPUT_POINTER_BUTTON:
                expected_len = 6;
                break;
            case UC3_INPUT_MODIFIERS:
                expected_len = 2;
                break;
            case UC3_INPUT_POINTER_WHEEL:
                expected_len = 8;
                break;
            case UC3_INPUT_RELEASE_ALL:
            case UC3_INPUT_MENU:
                expected_len = 2;
                requires_grant = false;
                break;
            default:
                d[0] = uc3_make_err(UC3_ERR_INVALID_ARG);
                return;
            }
            if (plen != expected_len) {
                d[0] = uc3_make_err(UC3_ERR_INVALID_ARG);
                return;
            }
            const bool grant_matches =
                grant != 0 && owner_session == s.id && owner_gen == s.generation && grant == owner_grant;
            if ((requires_grant && !grant_matches) || (!requires_grant && grant != 0 && !grant_matches)) {
                d[0] = uc3_make_err(UC3_ERR_BAD_GRANT);
                return;
            }
            uint16_t serr = UC3_ERR_NONE;
            if (flags == UC3_INPUT_MENU) {
                const uint8_t active = payload[0] ? 1u : 0u;
                serr = sendPacket(s, UC3H_MENU, 0, &active, 1);
            } else {
                uint8_t msg[2 + 8];
                msg[0] = uint8_t(flags);
                msg[1] = 0;
                memcpy(msg + 2, payload, plen);
                serr = sendPacket(s, UC3H_INPUT, 0, msg, uint32_t(2 + plen));
            }
            d[0] = serr == UC3_ERR_NONE ? uc3_make_ok(0) : uc3_make_err(serr);
        } else if (op == UC3_OP_RESIZE) {
            if (plen != 16) {
                d[0] = uc3_make_err(UC3_ERR_INVALID_ARG);
                return;
            }
            const uint32_t buf_addr = uc3_get_be32(payload + 0);
            const uint32_t buf_len = uc3_get_be32(payload + 4);
            const uint16_t width = uc3_get_be16(payload + 8);
            const uint16_t height = uc3_get_be16(payload + 10);
            const uint16_t row_bytes = uc3_get_be16(payload + 12);
            const uint8_t pixel_depth = payload[14];
            const uint16_t buf_err = validatePixelGeometryAndBuffer(
                buf_addr, buf_len, width, height, row_bytes, pixel_depth);
            if (buf_err != UC3_ERR_NONE) {
                d[0] = uc3_make_err(buf_err);
                return;
            }
            const uint32_t new_gen = issue();
            if (!new_gen) {
                d[0] = uc3_make_err(UC3_ERR_OVERFLOW);
                return;
            }
            uint8_t msg[6];
            uc3_put_be16(msg + 0, width);
            uc3_put_be16(msg + 2, height);
            msg[4] = pixel_depth;
            msg[5] = 0;
            const uint16_t serr = sendPacket(s, UC3H_RESIZE, 0, msg, sizeof msg);
            if (serr != UC3_ERR_NONE) {
                d[0] = uc3_make_err(serr);
                return;
            }
            if (owner_session == s.id && owner_gen == s.generation)
                owner_gen = new_gen;
            s.generation = new_gen;
            s.buf_addr = buf_addr;
            s.buf_len = buf_len;
            s.width = width;
            s.height = height;
            s.row_bytes = row_bytes;
            s.pixel_depth = pixel_depth;
            d[0] = uc3_make_ok(0);
            d[1] = s.generation;
        } else if (op == UC3_OP_CLIPBOARD) {
            handleClipboard(s, flags, payload, plen, d);
        } else if (op == UC3_OP_PAUSE) {
            if (plen != 0 || (flags != 0 && flags != 1)) {
                d[0] = uc3_make_err(UC3_ERR_INVALID_ARG);
                return;
            }
            const uint8_t paused = uint8_t(flags);
            const uint16_t serr = sendPacket(s, UC3H_PAUSE, 0, &paused, 1);
            if (serr != UC3_ERR_NONE) {
                d[0] = uc3_make_err(serr);
                return;
            }
            d[0] = uc3_make_ok(0);
            d[1] = paused;
        } else {
            d[0] = uc3_make_err(UC3_ERR_UNSUPPORTED);
        }
#else
        (void)m;
        (void)len;
        (void)mem_ops;
#endif
    }
};
