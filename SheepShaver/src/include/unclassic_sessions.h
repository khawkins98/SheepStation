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
#include <algorithm>
#include <chrono>
#include <vector>

#ifdef __APPLE__
#include <errno.h>
#include <sys/socket.h>
#include <unistd.h>
#include <atomic>
#include <string>
#endif

#include "unclassic_abi_v3.h"
#include "unclassic_sessions_mem.h"
#include "unclassic_sessions_transport.h"

class UnclassicSessions {
    Uc3GuestMemOps mem_ops_store_{};

#ifdef __APPLE__
    using Slot = Uc3SessionSlot;
    static constexpr size_t kPageSize = Uc3GuestMem::kPageSize;
    static constexpr uint32_t kMaxControlReplyBytes = 4u * 1024u * 1024u;

    Uc3GuestMem mem_{};
    Uc3SlotTransport transport_{};
    Slot slots[UC3_MAX_SESSIONS];
    // Preserve DISCONNECTED then CLOSE without pinning guest pages if
    // a wrapper disappears. Keep just the last terminal generation per slot.
    uint32_t closed_generation[UC3_MAX_SESSIONS]{};
    mutable Uc3PeerPageFilter scratch_peer_pages_;
    uint32_t serial = 0;
    uint32_t owner_session = 0;
    uint32_t owner_gen = 0;
    uint32_t owner_grant = 0;

    int ctrl_fd_ = -1;
    bool ctrl_pending_ = false;
    uint16_t ctrl_expected_reply_ = 0;
    uint32_t ctrl_pending_buf_addr_ = 0;
    uint32_t ctrl_pending_buf_cap_ = 0;
    std::vector<uint8_t> ctrl_pending_payload_;
    std::vector<uint8_t> ctrl_tx_;
    size_t ctrl_tx_off_ = 0;
    std::vector<uint8_t> ctrl_rx_;
    size_t ctrl_rx_off_ = 0;

    static uint64_t monoMs() {
        return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now().time_since_epoch())
                            .count());
    }

    // Never wrap a session generation or focus grant back to a previously issued ID.
    uint32_t issue() { return serial == UINT32_MAX ? 0 : ++serial; }

    static bool traceStatsEnabled() {
        const char *v = getenv("NS_UC3_TRACE_STATS");
        return v && v[0] != '\0' && strcmp(v, "0") != 0;
    }

    bool hasValidGrant(const Slot &s, uint32_t grant) const {
        return grant != 0 && owner_session == s.id && owner_gen == s.generation && grant == owner_grant;
    }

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
        if (s.active && transport_.rx_finisher_id_ == s.id) {
            transport_.rx_finisher_id_ = 0u;
        }
        if (s.active && owner_session == s.id && owner_gen == s.generation) {
            owner_session = 0;
            owner_gen = 0;
            owner_grant = 0;
        }
        transport_.rxClear(s);
        Uc3SlotTransport::clearClip(s);
        Uc3SlotTransport::unmapSlotShm(s);
        if (s.fd >= 0) {
            close(s.fd);
            s.fd = -1;
        }
        s = Slot{};
    }

    static int openUc3Socket(std::string *out_dir = nullptr) {
        if (getenv("NS_UNCLASSIC_SOCKET")) return -1;
        auto valid_dir = [](const char *d) -> bool {
            sockaddr_un addr{};
            return d && d[0] == '/' &&
                   strlen(d) + 1 + strlen(UC3_SOCKET_NAME) < sizeof addr.sun_path;
        };
        const char *dir = getenv("NS_UNCLASSIC_DIR");
        const char *pair = getenv("NS_UNCLASSIC_PAIR");
        if (valid_dir(dir)) {
            const int fd = Uc3SlotTransport::connectUc3(dir);
            if (fd >= 0) {
                if (out_dir) *out_dir = dir;
                return fd;
            }
        }
        if (valid_dir(pair) && (!dir || strcmp(dir, pair) != 0)) {
            const int fd = Uc3SlotTransport::connectUc3(pair);
            if (fd >= 0) {
                if (out_dir) *out_dir = pair;
                return fd;
            }
        }
        return -1;
    }

    static bool validAppId(const uint8_t *app_id, size_t len) {
        return uc3_valid_app_id(app_id, len) != 0;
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
        if (Uc3GuestMem::bufferOverlapsOtherSession(slots, 0, buf_addr, buf_len)) {
            d[0] = uc3_make_err(UC3_ERR_INVALID_BUFFER);
            return true;
        }
        Uc3PeerPageFilter peer_pages;
        mem_.collectLivePeerPages(slots, 0u, peer_pages, /*force_live=*/true);
        Uc3SlotPageSet slot_pages;
        const uint16_t buf_err = mem_.validatePixelGeometryAndBuffer(
            buf_addr, buf_len, width, height, row_bytes, pixel_depth, &peer_pages, &slot_pages);
        if (buf_err != UC3_ERR_NONE) {
            d[0] = uc3_make_err(buf_err);
            return true;
        }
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
            d[0] = uc3_make_err(UC3_ERR_BUSY);
            return true;
        }
        std::string conn_dir;
        const int fd = openUc3Socket(&conn_dir);
        if (fd < 0) {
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
        s.runtime_dir = std::move(conn_dir);
        s.id = uint32_t(free_idx + 1);
        s.generation = gen;
        s.buf_addr = buf_addr;
        s.buf_len = buf_len;
        s.max_buf_len = buf_len;
        s.width = width;
        s.height = height;
        s.row_bytes = row_bytes;
        s.pixel_depth = pixel_depth;
        s.phys_pages = std::move(slot_pages);
        s.traps = 1;

        uint8_t msg[14 + UC3_MAX_APP_ID_LEN];
        uc3_put_be32(msg + 0, s.id);
        uc3_put_be32(msg + 4, s.generation);
        uc3_put_be16(msg + 8, s.width);
        uc3_put_be16(msg + 10, s.height);
        msg[12] = s.pixel_depth;
        msg[13] = app_id_len;
        memcpy(msg + 14, payload + 16, app_id_len);
        const uint16_t send_err = transport_.sendPacket(s, UC3H_OPEN, 0, msg, 14u + app_id_len);
        if (send_err != UC3_ERR_NONE) {
            retire(s);
            d[0] = uc3_make_err(send_err);
            return true;
        }
        d[0] = uc3_make_ok(0);
        d[1] = s.id;
        d[2] = s.generation;
        d[3] = UC3_ABI_VERSION;
        if (traceStatsEnabled()) mem_.logVmSpan(s.id, s.buf_addr, s.buf_len, "Open");
        return true;
    }

    uint16_t applyFramePacket(Slot &s, uint16_t hdr_flags, const uint8_t *pp, uint32_t plen_pkt,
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
        const uint8_t frame_depth = (frame_flags & UC3H_FRAME_DEPTH16) ? 16u : 32u;

        if (hdr_flags != s.resize_seq || fb_w != s.width || fb_h != s.height ||
            frame_depth != s.pixel_depth) {
            // Stale frame for previous resize generation/geometry/depth: drop safely
            // and release host relay frame credit in FIFO order without overwriting
            // earlier deferred drop revisions on repeated UC3_ERR_BUSY.
            if (s.fd >= 0) {
                if (transport_.flushPendingStaleDrops(s) && s.fd >= 0) {
                    uint8_t ack[4];
                    uc3_put_be32(ack, rev);
                    const uint16_t serr =
                        transport_.sendPacket(s, UC3H_PRESENT, UC3H_PRESENT_DROPPED,
                                              ack, sizeof ack, true);
                    if (serr == UC3_ERR_BUSY) {
                        (void)s.pushPendingStaleDrop(rev);
                    }
                } else if (s.fd >= 0) {
                    (void)s.pushPendingStaleDrop(rev);
                }
            }
            return UC3_ERR_NONE;
        }
        s.max_buf_len = s.buf_len;
        s.refresh_pending = false;
        const uint32_t bpp = s.pixel_depth / 8u;
        const bool is_shm = (frame_flags & UC3H_FRAME_SHM) != 0;
        size_t off = 12;
        if (is_shm) {
            if (off + 1 > plen_pkt) return UC3_ERR_INVALID_ARG;
            const size_t nlen = size_t(pp[off]);
            off += 1;
            if (off + nlen > plen_pkt) return UC3_ERR_INVALID_ARG;
            const size_t min_shm_bytes = size_t(fb_w) * size_t(fb_h) * size_t(bpp);
            if (!Uc3SlotTransport::ensureSlotShm(
                    s, reinterpret_cast<const char *>(pp + off), nlen, min_shm_bytes)) {
                return UC3_ERR_INVALID_BUFFER;
            }
            std::atomic_thread_fence(std::memory_order_acquire);
            off += nlen;
        }
        const size_t rect_table_off = off;

        // Reuse cached identity-mapped peer page sets on the frame hot path; any
        // translated/non-identity peer or observed VA/backing transition upgrades
        // cleanly to a live peer page walk before Pass 2 writes guest memory.
        mem_.collectLivePeerPages(slots, s.id, scratch_peer_pages_, /*force_live=*/false);

        const uint32_t base_va_page = s.buf_addr & ~uint32_t(kPageSize - 1);
        const uint64_t buf_end_va = uint64_t(s.buf_addr) + uint64_t(s.buf_len);
        const size_t num_buf_pages =
            s.buf_len == 0
                ? 0u
                : size_t(((buf_end_va - 1ull) >> 12) - (base_va_page >> 12) + 1ull);
        if (++s.page_cache_seq == 0u) {
            s.page_cache.clear();
            s.page_cache_seq = 1u;
        }
        if (s.page_cache.size() < num_buf_pages) {
            s.page_cache.resize(num_buf_pages);
        }
        const uint32_t cache_seq = s.page_cache_seq;

        auto validateAndCachePage = [&](size_t idx) -> uint16_t {
            if (!mem_.ops().access_ex) return UC3_ERR_INVALID_BUFFER;
            if (idx >= num_buf_pages) return UC3_ERR_INVALID_BUFFER;
            Slot::CachedPage &ce = s.page_cache[idx];
            if (ce.valid_seq == cache_seq) return UC3_ERR_NONE;
            const uint32_t va_page = base_va_page + uint32_t(idx) * uint32_t(kPageSize);
            const uint32_t page_start = (va_page < s.buf_addr) ? s.buf_addr : va_page;
            const uint64_t page_end = std::min<uint64_t>(uint64_t(va_page) + kPageSize, buf_end_va);
            const uint32_t page_span = uint32_t(page_end - page_start);
            const uint16_t range_err = mem_.checkForbiddenRange(page_start, page_span);
            if (range_err != UC3_ERR_NONE) return range_err;
            uint16_t err = UC3_ERR_NONE;
            uint32_t backing_pa = 0;
            bool non_identity = false;
            uint8_t *ptr = mem_.resolveGuestChunk(page_start, page_span, true, &err,
                                                  &backing_pa, &non_identity);
            if (!ptr) return err;
            const uint32_t pframe = backing_pa >> 12;
            if (non_identity || !s.phys_pages.contains(pframe)) {
                if (non_identity) s.phys_pages.has_non_identity = true;
                if (!s.phys_pages.contains(pframe)) s.phys_pages.valid = false;
                if (!scratch_peer_pages_.forced_live) {
                    mem_.collectLivePeerPages(slots, s.id, scratch_peer_pages_, /*force_live=*/true);
                    for (const auto &prev : s.page_cache) {
                        if (prev.valid_seq == cache_seq &&
                            scratch_peer_pages_.contains(prev.pa_page >> 12)) {
                            return UC3_ERR_INVALID_BUFFER;
                        }
                    }
                }
            }
            if (scratch_peer_pages_.contains(pframe)) return UC3_ERR_INVALID_BUFFER;
            ce.valid_seq = cache_seq;
            ce.host_start = ptr;
            ce.va_start = page_start;
            ce.pa_page = backing_pa & ~uint32_t(kPageSize - 1);
            return UC3_ERR_NONE;
        };

        auto validateAndCacheChunk = [&](uint32_t cur, uint32_t chunk) -> uint16_t {
            const size_t idx = size_t((cur - base_va_page) >> 12);
            const uint16_t err = validateAndCachePage(idx);
            if (err != UC3_ERR_NONE) return err;
            const Slot::CachedPage &ce = s.page_cache[idx];
            if (cur < ce.va_start || uint64_t(cur) + chunk > uint64_t(ce.va_start) + kPageSize ||
                uint64_t(cur) + chunk > buf_end_va) {
                return UC3_ERR_INVALID_BUFFER;
            }
            return UC3_ERR_NONE;
        };

        // Pass 1: parse all dirty rectangles and validate each unique guest page once.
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
            if (line_bytes64 > s.row_bytes || (!is_shm && off + rect_bytes64 > plen_pkt))
                return UC3_ERR_INVALID_ARG;
            const uint32_t line_bytes = uint32_t(line_bytes64);
            const uint64_t first_row_off = uint64_t(y) * s.row_bytes + uint64_t(x) * bpp;
            const uint64_t last_row_off = uint64_t(y + h - 1) * s.row_bytes + uint64_t(x) * bpp;
            if (last_row_off + line_bytes > s.buf_len ||
                uint64_t(s.buf_addr) + last_row_off + line_bytes > 0x100000000ULL) {
                return UC3_ERR_INVALID_BUFFER;
            }
            if (h == 1 || (uint64_t(s.row_bytes) - line_bytes) < kPageSize) {
                // Stride gap < 4 KiB: no page can sit untouched between scanlines.
                const uint32_t first_va = s.buf_addr + uint32_t(first_row_off);
                const uint32_t last_va = s.buf_addr + uint32_t(last_row_off) + line_bytes - 1u;
                const size_t first_idx = size_t((first_va - base_va_page) >> 12);
                const size_t last_idx = size_t((last_va - base_va_page) >> 12);
                for (size_t idx = first_idx; idx <= last_idx; ++idx) {
                    const uint16_t err = validateAndCachePage(idx);
                    if (err != UC3_ERR_NONE) return err;
                }
            } else {
                for (uint16_t row = 0; row < h; ++row) {
                    const uint64_t row_off = uint64_t(y + row) * s.row_bytes + uint64_t(x) * bpp;
                    uint32_t cur = s.buf_addr + uint32_t(row_off);
                    uint32_t rem = line_bytes;
                    while (rem > 0) {
                        const uint32_t page_rem = uint32_t(kPageSize) - (cur & uint32_t(kPageSize - 1));
                        const uint32_t chunk = rem < page_rem ? rem : page_rem;
                        const uint16_t err = validateAndCacheChunk(cur, chunk);
                        if (err != UC3_ERR_NONE) return err;
                        cur += chunk;
                        rem -= chunk;
                    }
                }
            }
            if (!is_shm) {
                off += size_t(rect_bytes64);
            }
        }
        if (off != plen_pkt) return UC3_ERR_INVALID_ARG;

        // Pass 2: all pages validated -> write dirty rect scanlines & compute union rect.
        const uint32_t rs = mem_.ops().ram_size ? mem_.ops().ram_size() : 0u;
        const bool track_write =
            traceStatsEnabled() && rect_count > 0 &&
            ((rs > 0u && uint64_t(s.buf_addr) + uint64_t(s.buf_len) > uint64_t(rs)) ||
             s.frames == 0u);
        Uc3VmSpanStats write_stats;
        uint64_t written_bytes = 0;
        uint16_t min_x = 0, min_y = 0, max_x = 0, max_y = 0;
        if (rect_count > 0) {
            min_x = s.width;
            min_y = s.height;
        }
        const size_t shm_stride = size_t(fb_w) * size_t(bpp);
        off = rect_table_off;
        for (uint16_t i = 0; i < rect_count; ++i) {
            const uint16_t x = uc3_get_be16(pp + off + 0);
            const uint16_t y = uc3_get_be16(pp + off + 2);
            const uint16_t w = uc3_get_be16(pp + off + 4);
            const uint16_t h = uc3_get_be16(pp + off + 6);
            off += 8;
            const uint32_t line_bytes = uint32_t(w) * bpp;
            if (line_bytes == s.row_bytes && (!is_shm || line_bytes == shm_stride)) {
                const uint32_t total_bytes = uint32_t(uint64_t(line_bytes) * h);
                uint32_t cur = s.buf_addr + uint32_t(uint64_t(y) * s.row_bytes + uint64_t(x) * bpp);
                const uint8_t *src_cur =
                    is_shm ? (s.shm_ptr + (size_t(y) * shm_stride) + size_t(x) * bpp)
                           : (pp + off);
                uint32_t rem = total_bytes;
                while (rem > 0) {
                    const uint32_t page_rem = uint32_t(kPageSize) - (cur & uint32_t(kPageSize - 1));
                    const uint32_t chunk = rem < page_rem ? rem : page_rem;
                    const Slot::CachedPage &ce = s.page_cache[size_t((cur - base_va_page) >> 12)];
                    uint8_t *dst_ptr = ce.host_start + (cur - ce.va_start);
                    if (track_write) {
                        write_stats.record(cur, ce.pa_page | (cur & uint32_t(kPageSize - 1)), chunk, rs);
                    }
                    memcpy(dst_ptr, src_cur, chunk);
                    cur += chunk;
                    src_cur += chunk;
                    rem -= chunk;
                }
                if (!is_shm) {
                    off += total_bytes;
                }
                written_bytes += total_bytes;
                s.frame_bytes += total_bytes;
            } else {
                for (uint16_t row = 0; row < h; ++row) {
                    const uint32_t dst_addr =
                        s.buf_addr + uint32_t(y + row) * s.row_bytes + uint32_t(x) * bpp;
                    const uint8_t *src_line =
                        is_shm ? (s.shm_ptr + (size_t(y + row) * shm_stride) + size_t(x) * bpp)
                               : (pp + off);
                    uint32_t cur = dst_addr;
                    uint32_t rem = line_bytes;
                    const uint8_t *src_cur = src_line;
                    while (rem > 0) {
                        const uint32_t page_rem = uint32_t(kPageSize) - (cur & uint32_t(kPageSize - 1));
                        const uint32_t chunk = rem < page_rem ? rem : page_rem;
                        const Slot::CachedPage &ce = s.page_cache[size_t((cur - base_va_page) >> 12)];
                        uint8_t *dst_ptr = ce.host_start + (cur - ce.va_start);
                        if (track_write) {
                            write_stats.record(cur, ce.pa_page | (cur & uint32_t(kPageSize - 1)), chunk, rs);
                        }
                        memcpy(dst_ptr, src_cur, chunk);
                        cur += chunk;
                        src_cur += chunk;
                        rem -= chunk;
                    }
                    if (!is_shm) {
                        off += line_bytes;
                    }
                    written_bytes += line_bytes;
                    s.frame_bytes += line_bytes;
                }
            }
            if (x < min_x) min_x = x;
            if (y < min_y) min_y = y;
            if (x + w > max_x) max_x = uint16_t(x + w);
            if (y + h > max_y) max_y = uint16_t(y + h);
        }
        if (track_write && written_bytes > 0) {
            write_stats.finalize();
            const unsigned above_ram = write_stats.above_ram_bytes > 0u ? 1u : 0u;
            fprintf(stderr,
                    "[UC3-VM-WRITE] session=%u rev=%u va=0x%08x len=%u ram_size=0x%08x above_ram=%u above_ram_bytes=%llu bytes=%llu pages=%zu runs=%zu min_pa=0x%08x max_pa=0x%08x\n",
                    s.id, rev, s.buf_addr, s.buf_len, rs, above_ram,
                    (unsigned long long)write_stats.above_ram_bytes,
                    (unsigned long long)written_bytes,
                    write_stats.pages, write_stats.runs,
                    write_stats.min_pa, write_stats.max_pa);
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
        return UC3_ERR_NONE;
    }

    void handleAcquire(Slot &s, uint16_t flags, size_t plen, uint32_t *d) {
        if (plen != 0 || (flags & ~1u) != 0) {
            d[0] = uc3_make_err(UC3_ERR_INVALID_ARG);
            return;
        }
        (void)transport_.flushPendingStaleDrops(s);
        if ((flags & 1u) != 0 && s.fd >= 0 && !s.refresh_pending) {
            const uint16_t serr = transport_.sendPacket(s, UC3H_REFRESH, 0, nullptr, 0);
            if (serr == UC3_ERR_NONE) s.refresh_pending = true;
        }
        uint16_t early_fatal = UC3_ERR_NONE;
        ++transport_.rx_poll_epoch_;
        s.last_acquire_epoch = transport_.rx_poll_epoch_;
        if (transport_.total_rx_buffered_ >= Uc3SlotTransport::kMaxTotalRxBytes / 2u) {
            for (auto &other : slots) {
                if (!other.active || other.id == s.id || other.fd < 0) continue;
                const size_t obuf = other.rx_buf.size() - other.rx_off;
                if (obuf > Uc3SlotTransport::kSlotPrivateRx &&
                    Uc3SlotTransport::slotPacketRemaining(other) > 0u &&
                    (transport_.rx_poll_epoch_ - other.last_acquire_epoch) >=
                        Uc3SlotTransport::kMaxStalledGlobalPolls) {
                    if (transport_.rx_finisher_id_ == other.id) transport_.rx_finisher_id_ = 0u;
                    close(other.fd);
                    other.fd = -1;
                    other.eof = true;
                    transport_.rxClear(other);
                }
            }
        }
        transport_.refreshFinisherState(slots);
        transport_.maybePromoteFinisher(s);
        if (s.fd >= 0) {
            (void)transport_.flushTx(s);
            uint8_t tmp[65536];
            size_t read_this_call = 0;
            const size_t slot_cap = Uc3SlotTransport::slotMaxRx(s);
            bool hit_global_cap = false;
            bool hit_eagain = false;
            while (s.fd >= 0 && read_this_call < Uc3SlotTransport::kMaxAcquireReadPerCall &&
                   (s.rx_buf.size() - s.rx_off) < slot_cap) {
                if (s.rx_buf.size() - s.rx_off >= UC3_HOST_HDR_LEN) {
                    const uint8_t *hdr = s.rx_buf.data() + s.rx_off;
                    const uint16_t ptype = uc3_get_be16(hdr + 0);
                    const uint32_t plen_pkt = uc3_get_be32(hdr + 4);
                    bool known = false;
                    const size_t max_p = Uc3SlotTransport::maxHostPayload(s, ptype, &known);
                    if (!known || plen_pkt > max_p ||
                        UC3_HOST_HDR_LEN + size_t(plen_pkt) > slot_cap) {
                        if (transport_.rx_finisher_id_ == s.id) transport_.rx_finisher_id_ = 0u;
                        close(s.fd);
                        s.fd = -1;
                        s.eof = true;
                        transport_.rxClear(s);
                        early_fatal = UC3_ERR_OVERFLOW;
                        break;
                    }
                    if (s.rx_buf.size() - s.rx_off >= UC3_HOST_HDR_LEN + size_t(plen_pkt)) {
                        // Stop at the completed packet boundary so it is consumed before admitting more bytes.
                        break;
                    }
                }
                const size_t slot_avail = slot_cap - (s.rx_buf.size() - s.rx_off);
                const size_t global_avail = transport_.globalRxAvailForSlot(slots, s);
                const size_t call_avail = Uc3SlotTransport::kMaxAcquireReadPerCall - read_this_call;
                const size_t want = std::min({slot_avail, global_avail, call_avail, sizeof tmp});
                if (want == 0) {
                    if (global_avail == 0) hit_global_cap = true;
                    break;
                }
                const ssize_t n = recv(s.fd, tmp, want, 0);
                if (n > 0) {
                    transport_.rxAppend(s, tmp, size_t(n));
                    read_this_call += size_t(n);
                    s.rx_bytes += uint64_t(n);
                    s.stalled_partial_polls = 0;
                    transport_.maybePromoteFinisher(s);
                } else if (n == 0) {
                    if (transport_.rx_finisher_id_ == s.id) transport_.rx_finisher_id_ = 0u;
                    close(s.fd);
                    s.fd = -1;
                    s.eof = true;
                    break;
                } else if (errno == EINTR) {
                    continue;
                } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    hit_eagain = true;
                    break;
                } else {
                    if (transport_.rx_finisher_id_ == s.id) transport_.rx_finisher_id_ = 0u;
                    close(s.fd);
                    s.fd = -1;
                    s.eof = true;
                    break;
                }
            }
            if (transport_.rx_finisher_id_ == s.id && hit_eagain &&
                read_this_call == 0 && !hit_global_cap) {
                // Finisher socket drained into EAGAIN mid-packet; yield finisher role to ready siblings.
                transport_.rx_finisher_id_ = 0u;
            }
            if (early_fatal == UC3_ERR_NONE && s.fd >= 0 && read_this_call == 0 &&
                (s.rx_buf.size() - s.rx_off) > 0 && !hit_global_cap) {
                bool partial = (s.rx_buf.size() - s.rx_off) < UC3_HOST_HDR_LEN;
                if (!partial) {
                    const uint32_t plen_pkt = uc3_get_be32(s.rx_buf.data() + s.rx_off + 4);
                    partial = (s.rx_buf.size() - s.rx_off) < (UC3_HOST_HDR_LEN + size_t(plen_pkt));
                }
                if (partial) {
                    if (++s.stalled_partial_polls >= Uc3SlotTransport::kMaxStalledPartialPolls &&
                        transport_.total_rx_buffered_ >= Uc3SlotTransport::kMaxTotalRxBytes / 2u) {
                        if (transport_.rx_finisher_id_ == s.id) transport_.rx_finisher_id_ = 0u;
                        close(s.fd);
                        s.fd = -1;
                        s.eof = true;
                        transport_.rxClear(s);
                        early_fatal = UC3_ERR_OVERFLOW;
                    }
                } else {
                    s.stalled_partial_polls = 0;
                }
            }
        }
        if (early_fatal != UC3_ERR_NONE) {
            d[0] = uc3_make_err(early_fatal);
            return;
        }
        if (s.fd < 0 && s.rx_buf.size() == s.rx_off) {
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

        unsigned pkts = 0;
        while (pkts < Uc3SlotTransport::kMaxControlPktsPerAcquire &&
               s.rx_buf.size() - s.rx_off >= UC3_HOST_HDR_LEN) {
            const uint8_t *hdr = s.rx_buf.data() + s.rx_off;
            const uint16_t ptype = uc3_get_be16(hdr + 0);
            const uint16_t hflags = uc3_get_be16(hdr + 2);
            const uint32_t plen_pkt = uc3_get_be32(hdr + 4);
            bool known = false;
            const size_t max_p = Uc3SlotTransport::maxHostPayload(s, ptype, &known);
            if (!known || plen_pkt > max_p) {
                if (s.fd >= 0) { close(s.fd); s.fd = -1; }
                s.eof = true;
                transport_.rxClear(s);
                fatal_err = UC3_ERR_OVERFLOW;
                break;
            }
            if (s.rx_buf.size() - s.rx_off < UC3_HOST_HDR_LEN + size_t(plen_pkt))
                break;

            if (have_d1 && (ptype == UC3H_FRAME || ptype == UC3H_RESIZED || ptype == UC3H_CLOSED))
                break;

            const uint8_t *pp = hdr + UC3_HOST_HDR_LEN;
            transport_.rxConsume(s, UC3_HOST_HDR_LEN + size_t(plen_pkt));
            ++pkts;

            if (ptype == UC3H_CLIP_DATA) {
                if (s.clip_grant != 0 && s.clip_req_id != 0 &&
                    hflags == s.clip_req_id &&
                    owner_session == s.id && owner_gen == s.generation &&
                    s.clip_grant == owner_grant && plen_pkt <= UC3_CLIP_MAX_BYTES) {
                    s.clip_data.assign(pp, pp + plen_pkt);
                    acq_flags |= UC3_ACQ_CLIP_READY;
                }
            } else if (ptype == UC3H_FRAME) {
                uint16_t f_flags = 0;
                uint32_t f_rev = 0, f_d2 = 0, f_d3 = 0;
                bool consumed = false;
                const uint16_t err = applyFramePacket(
                    s, hflags, pp, plen_pkt, &f_flags, &f_rev, &f_d2, &f_d3, &consumed);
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
                s.close_reason = (plen_pkt == 4u) ? uc3_get_be32(pp) : UC3_CLOSE_ERROR;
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
            transport_.rxClear(s);
        }
        Uc3SlotTransport::rxCompact(s);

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
                const uint16_t serr = transport_.sendPacket(s, UC3H_CLIP_PUT, 0, nullptr, 0);
                d[0] = serr == UC3_ERR_NONE ? uc3_make_ok(0) : uc3_make_err(serr);
                return;
            }
            if (Uc3GuestMem::bufferOverlapsOtherSession(slots, s.id, buf_addr, byte_len)) {
                d[0] = uc3_make_err(UC3_ERR_INVALID_BUFFER);
                return;
            }
            Uc3PeerPageFilter peer_pages;
            mem_.collectLivePeerPages(slots, s.id, peer_pages, /*force_live=*/true);
            const uint16_t verr = mem_.validateGuestRange(buf_addr, byte_len, false, &peer_pages);
            if (verr != UC3_ERR_NONE) {
                d[0] = uc3_make_err(verr);
                return;
            }
            std::vector<uint8_t> tmp(byte_len);
            if (!mem_.readGuestBytes(buf_addr, tmp.data(), byte_len, &peer_pages)) {
                d[0] = uc3_make_err(UC3_ERR_INVALID_BUFFER);
                return;
            }
            const uint16_t serr = transport_.sendPacket(s, UC3H_CLIP_PUT, 0, tmp.data(), byte_len);
            d[0] = serr == UC3_ERR_NONE ? uc3_make_ok(0) : uc3_make_err(serr);
        } else if (flags == UC3_CLIP_GET) {
            const uint32_t buf_addr = uc3_get_be32(payload + 0);
            const uint32_t cap_len = uc3_get_be32(payload + 4);
            if (s.clip_grant != owner_grant || s.clip_req_id == 0) {
                Uc3SlotTransport::clearClip(s);
            }
            const uint32_t total = uint32_t(s.clip_data.size());
            if (cap_len == 0) {
                d[0] = uc3_make_ok(0);
                d[1] = 0;
                d[2] = total;
                return;
            }
            const uint32_t written = total < cap_len ? total : cap_len;
            const uint32_t check_len = (written > 0) ? written : 1u;
            if (Uc3GuestMem::bufferOverlapsOtherSession(slots, s.id, buf_addr, check_len)) {
                d[0] = uc3_make_err(UC3_ERR_INVALID_BUFFER);
                return;
            }
            Uc3PeerPageFilter peer_pages;
            mem_.collectLivePeerPages(slots, s.id, peer_pages, /*force_live=*/true);
            const uint16_t verr = mem_.validateGuestRange(buf_addr, check_len, true, &peer_pages);
            if (verr != UC3_ERR_NONE) {
                d[0] = uc3_make_err(verr);
                return;
            }
            if (written == 0) {
                Uc3SlotTransport::clearClip(s);
                d[0] = uc3_make_ok(0);
                d[1] = 0;
                d[2] = total;
                return;
            }
            if (!mem_.writeGuestBytes(buf_addr, s.clip_data.data(), written, &peer_pages)) {
                d[0] = uc3_make_err(UC3_ERR_INVALID_BUFFER);
                return;
            }
            if (written == total) {
                Uc3SlotTransport::clearClip(s);
            } else {
                s.clip_data.erase(s.clip_data.begin(), s.clip_data.begin() + ptrdiff_t(written));
            }
            d[0] = uc3_make_ok(0);
            d[1] = written;
            d[2] = total;
        } else if (flags == UC3_CLIP_ARM_COPY) {
            if (plen != 0) {
                d[0] = uc3_make_err(UC3_ERR_INVALID_ARG);
                return;
            }
            Uc3SlotTransport::clearClip(s);
            uint16_t req_id = ++s.clip_req_seq;
            if (req_id == 0) req_id = ++s.clip_req_seq;
            const uint16_t serr =
                transport_.sendPacket(s, UC3H_CLIP_ARM_COPY, req_id, nullptr, 0, true);
            if (serr == UC3_ERR_NONE) {
                s.clip_grant = owner_grant;
                s.clip_req_id = req_id;
                d[0] = uc3_make_ok(0);
                d[1] = req_id;
            } else {
                d[0] = uc3_make_err(serr);
            }
        } else {
            d[0] = uc3_make_err(UC3_ERR_INVALID_ARG);
        }
    }

    static bool validHttpUrl(const uint8_t *url, size_t len) {
        if (!url || len < 8u || len > UC3_MAX_URL_LEN) return false;
        const bool is_http = len > 7u &&
            (url[0] == 'h' || url[0] == 'H') && (url[1] == 't' || url[1] == 'T') &&
            (url[2] == 't' || url[2] == 'T') && (url[3] == 'p' || url[3] == 'P') &&
            url[4] == ':' && url[5] == '/' && url[6] == '/';
        const bool is_https = len > 8u &&
            (url[0] == 'h' || url[0] == 'H') && (url[1] == 't' || url[1] == 'T') &&
            (url[2] == 't' || url[2] == 'T') && (url[3] == 'p' || url[3] == 'P') &&
            (url[4] == 's' || url[4] == 'S') && url[5] == ':' && url[6] == '/' && url[7] == '/';
        if (!is_http && !is_https) return false;
        for (size_t i = 0; i < len; ++i) {
            if (url[i] < 0x21u || url[i] > 0x7Eu) return false;
        }
        return true;
    }

    static bool validInboxFilename(const uint8_t *name, size_t len) {
        if (!name || len == 0u || len > UC3_MAX_INBOX_NAME) return false;
        if (name[0] == '.') return false;
        for (size_t i = 0; i < len; ++i) {
            const uint8_t c = name[i];
            if (c < 0x20u || c > 0x7Eu || c == '/' || c == '\\' || c == ':') return false;
        }
        return true;
    }

    void handleOpenUrl(Slot &s, uint16_t flags, const uint8_t *payload, size_t plen, uint32_t *d) {
        if (flags != 0u || plen != 8u) {
            d[0] = uc3_make_err(UC3_ERR_INVALID_ARG);
            return;
        }
        const uint32_t url_addr = uc3_get_be32(payload + 0u);
        const uint32_t url_len = uc3_get_be32(payload + 4u);
        if (url_len < 8u || url_len > UC3_MAX_URL_LEN) {
            d[0] = uc3_make_err(UC3_ERR_INVALID_ARG);
            return;
        }
        if (Uc3GuestMem::bufferOverlapsOtherSession(slots, s.id, url_addr, url_len)) {
            d[0] = uc3_make_err(UC3_ERR_INVALID_BUFFER);
            return;
        }
        Uc3PeerPageFilter peer_pages;
        mem_.collectLivePeerPages(slots, s.id, peer_pages, /*force_live=*/true);
        const uint16_t verr = mem_.validateGuestRange(url_addr, url_len, false, &peer_pages);
        if (verr != UC3_ERR_NONE) {
            d[0] = uc3_make_err(verr);
            return;
        }
        std::vector<uint8_t> url(url_len);
        if (!mem_.readGuestBytes(url_addr, url.data(), url_len, &peer_pages)) {
            d[0] = uc3_make_err(UC3_ERR_INVALID_BUFFER);
            return;
        }
        if (!validHttpUrl(url.data(), url.size())) {
            d[0] = uc3_make_err(UC3_ERR_INVALID_ARG);
            return;
        }
        const uint16_t serr = transport_.sendPacket(s, UC3H_OPEN_URL, 0, url.data(), url_len, true);
        d[0] = (serr == UC3_ERR_NONE) ? uc3_make_ok(0) : uc3_make_err(serr);
    }

    void handleInboxPut(Slot &s, uint16_t flags, const uint8_t *payload, size_t plen, uint32_t *d) {
        if ((flags & ~1u) != 0u || plen < 18u) {
            d[0] = uc3_make_err(UC3_ERR_INVALID_ARG);
            return;
        }
        const uint32_t buf_addr = uc3_get_be32(payload + 0u);
        const uint32_t chunk_len = uc3_get_be32(payload + 4u);
        const uint32_t total_len = uc3_get_be32(payload + 8u);
        const uint32_t offset = uc3_get_be32(payload + 12u);
        const uint8_t nlen = payload[16u];
        if (plen != 17u + size_t(nlen) || !validInboxFilename(payload + 17u, nlen)) {
            d[0] = uc3_make_err(UC3_ERR_INVALID_ARG);
            return;
        }
        if (total_len > UC3_MAX_INBOX_FILE || chunk_len > UC3_MAX_INBOX_CHUNK ||
            uint64_t(offset) + uint64_t(chunk_len) > uint64_t(total_len)) {
            d[0] = uc3_make_err(UC3_ERR_OVERFLOW);
            return;
        }
        std::vector<uint8_t> pkt(10u + size_t(nlen) + size_t(chunk_len));
        pkt[0] = uint8_t(flags & 1u);
        uc3_put_be32(pkt.data() + 1u, offset);
        uc3_put_be32(pkt.data() + 5u, total_len);
        pkt[9u] = nlen;
        memcpy(pkt.data() + 10u, payload + 17u, nlen);
        if (chunk_len > 0u) {
            if (Uc3GuestMem::bufferOverlapsOtherSession(slots, s.id, buf_addr, chunk_len)) {
                d[0] = uc3_make_err(UC3_ERR_INVALID_BUFFER);
                return;
            }
            Uc3PeerPageFilter peer_pages;
            mem_.collectLivePeerPages(slots, s.id, peer_pages, /*force_live=*/true);
            const uint16_t verr = mem_.validateGuestRange(buf_addr, chunk_len, false, &peer_pages);
            if (verr != UC3_ERR_NONE) {
                d[0] = uc3_make_err(verr);
                return;
            }
            if (!mem_.readGuestBytes(buf_addr, pkt.data() + 10u + size_t(nlen),
                                     chunk_len, &peer_pages)) {
                d[0] = uc3_make_err(UC3_ERR_INVALID_BUFFER);
                return;
            }
        }
        const uint16_t serr =
            transport_.sendPacket(s, UC3H_INBOX_PUT, flags, pkt.data(), uint32_t(pkt.size()), true);
        d[0] = (serr == UC3_ERR_NONE) ? uc3_make_ok(0) : uc3_make_err(serr);
    }

    void compactCtrlRx() {
        if (ctrl_rx_off_ == 0u) return;
        if (ctrl_rx_off_ >= ctrl_rx_.size()) {
            ctrl_rx_.clear();
            ctrl_rx_off_ = 0u;
        } else {
            ctrl_rx_.erase(ctrl_rx_.begin(), ctrl_rx_.begin() + ptrdiff_t(ctrl_rx_off_));
            ctrl_rx_off_ = 0u;
        }
    }
#endif

public:
    ~UnclassicSessions() {
        reset();
    }

    void set_mem_ops(const Uc3GuestMemOps &ops) {
        mem_ops_store_ = ops;
#ifdef __APPLE__
        mem_.set_ops(ops);
        for (auto &s : slots) {
            s.phys_pages.clear();
        }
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

#ifdef __APPLE__
    // Collect physical 4 KiB page frames belonging to all active UnClassic slots
    // (self_id = 0) without mutating any slot cache, so sibling host bridges can
    // refuse physical aliases safely.
    void collectActivePeerPages(Uc3PeerPageFilter &out) const {
        mem_.collectLivePeerPagesConst(slots, 0u, out);
    }
#endif

    size_t total_rx_buffered() const {
#ifdef __APPLE__
        return transport_.total_rx_buffered_;
#else
        return 0;
#endif
    }

    size_t peak_rx_buffered() const {
#ifdef __APPLE__
        return transport_.peak_rx_buffered_;
#else
        return 0;
#endif
    }

#ifdef __APPLE__
    void resetControl() {
        if (ctrl_fd_ >= 0) {
            close(ctrl_fd_);
            ctrl_fd_ = -1;
        }
        ctrl_pending_ = false;
        ctrl_expected_reply_ = 0;
        ctrl_pending_buf_addr_ = 0;
        ctrl_pending_buf_cap_ = 0;
        ctrl_pending_payload_.clear();
        ctrl_tx_.clear();
        ctrl_tx_off_ = 0;
        const size_t rx_cap = ctrl_rx_.capacity();
        ctrl_rx_.clear();
        if (rx_cap > 256u * 1024u) {
            std::vector<uint8_t>().swap(ctrl_rx_);
        }
        ctrl_rx_off_ = 0;
    }

    void handleControlOp(uint8_t op, const uint8_t *payload, size_t plen,
                         uint32_t session_id, uint32_t generation, uint32_t *d) {
        if (session_id != 0 || generation != 0) {
            d[0] = uc3_make_err(UC3_ERR_INVALID_ARG);
            return;
        }
        uint32_t buf_addr = 0;
        uint32_t buf_cap = 0;
        uint16_t htype = 0;
        uint16_t want_reply = 0;
        std::vector<uint8_t> hpayload;
        if (op == UC3_OP_LIST) {
            if (plen != 8u) {
                d[0] = uc3_make_err(UC3_ERR_INVALID_ARG);
                return;
            }
            buf_addr = uc3_get_be32(payload + 0u);
            buf_cap = uc3_get_be32(payload + 4u);
            htype = UC3H_LIST;
            want_reply = UC3H_LIST_REPLY;
        } else {
            if (plen < 11u) {
                d[0] = uc3_make_err(UC3_ERR_INVALID_ARG);
                return;
            }
            buf_addr = uc3_get_be32(payload + 0u);
            buf_cap = uc3_get_be32(payload + 4u);
            const uint8_t op_kind = payload[8u];
            const uint8_t flen = payload[9u];
            if ((op_kind != 0u && op_kind != 1u) || flen == 0u || plen != 10u + size_t(flen)) {
                d[0] = uc3_make_err(UC3_ERR_INVALID_ARG);
                return;
            }
            htype = UC3H_INSTALL_REQ;
            want_reply = UC3H_INSTALL_REPLY;
            hpayload.assign(payload + 8u, payload + plen);
        }
        if (buf_cap == 0u || buf_cap > kMaxControlReplyBytes) {
            d[0] = uc3_make_err(UC3_ERR_INVALID_BUFFER);
            return;
        }
        if (Uc3GuestMem::bufferOverlapsOtherSession(slots, 0u, buf_addr, buf_cap)) {
            d[0] = uc3_make_err(UC3_ERR_INVALID_BUFFER);
            return;
        }
        Uc3PeerPageFilter peer_pages;
        mem_.collectLivePeerPages(slots, 0u, peer_pages, /*force_live=*/true);
        const uint16_t range_err = mem_.validateGuestRange(buf_addr, buf_cap, true, &peer_pages);
        if (range_err != UC3_ERR_NONE) {
            d[0] = uc3_make_err(range_err);
            return;
        }
        // Reject any concurrent control op whenever one is already in flight
        // unless the caller is polling the exact same pending transaction.
        if (ctrl_pending_) {
            const bool same_poll = (ctrl_expected_reply_ == want_reply &&
                                    ctrl_pending_payload_ == hpayload &&
                                    ctrl_pending_buf_addr_ == buf_addr &&
                                    ctrl_pending_buf_cap_ == buf_cap);
            if (!same_poll) {
                d[0] = uc3_make_err(UC3_ERR_BUSY);
                return;
            }
        }
        if (ctrl_fd_ < 0) {
            ctrl_fd_ = openUc3Socket();
            if (ctrl_fd_ < 0) {
                d[0] = 0;
                return;
            }
        }
        if (!ctrl_pending_) {
            uint8_t hdr[UC3_HOST_HDR_LEN];
            uc3_put_be16(hdr + 0u, htype);
            uc3_put_be16(hdr + 2u, 0u);
            uc3_put_be32(hdr + 4u, uint32_t(hpayload.size()));
            ctrl_tx_.clear();
            ctrl_tx_off_ = 0;
            ctrl_tx_.insert(ctrl_tx_.end(), hdr, hdr + sizeof hdr);
            if (!hpayload.empty()) {
                ctrl_tx_.insert(ctrl_tx_.end(), hpayload.begin(), hpayload.end());
            }
            ctrl_rx_.clear();
            ctrl_rx_off_ = 0;
            ctrl_pending_ = true;
            ctrl_expected_reply_ = want_reply;
            ctrl_pending_buf_addr_ = buf_addr;
            ctrl_pending_buf_cap_ = buf_cap;
            ctrl_pending_payload_ = hpayload;
        }
        while (ctrl_tx_off_ < ctrl_tx_.size()) {
            const ssize_t n = write(ctrl_fd_, ctrl_tx_.data() + ctrl_tx_off_,
                                    ctrl_tx_.size() - ctrl_tx_off_);
            if (n > 0) {
                ctrl_tx_off_ += size_t(n);
            } else if (n < 0 && errno == EINTR) {
                continue;
            } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                break;
            } else {
                resetControl();
                d[0] = uc3_make_err(UC3_ERR_DISCONNECTED);
                return;
            }
        }
        compactCtrlRx();
        uint8_t tmp[32768];
        const size_t kMaxCtrlBuf = UC3_HOST_HDR_LEN + size_t(kMaxControlReplyBytes);
        for (;;) {
            const size_t avail = ctrl_rx_.size() - ctrl_rx_off_;
            if (avail >= kMaxCtrlBuf) break;
            const size_t want = std::min<size_t>(sizeof tmp, kMaxCtrlBuf - avail);
            const ssize_t n = read(ctrl_fd_, tmp, want);
            if (n > 0) {
                ctrl_rx_.insert(ctrl_rx_.end(), tmp, tmp + n);
            } else if (n == 0) {
                resetControl();
                d[0] = uc3_make_err(UC3_ERR_DISCONNECTED);
                return;
            } else if (errno == EINTR) {
                continue;
            } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                break;
            } else {
                resetControl();
                d[0] = uc3_make_err(UC3_ERR_DISCONNECTED);
                return;
            }
        }
        const size_t avail = ctrl_rx_.size() - ctrl_rx_off_;
        if (avail < UC3_HOST_HDR_LEN) {
            d[0] = uc3_make_err(UC3_ERR_NOT_READY);
            return;
        }
        const uint8_t *hdr = ctrl_rx_.data() + ctrl_rx_off_;
        const uint16_t ptype = uc3_get_be16(hdr + 0u);
        const uint16_t pflags = uc3_get_be16(hdr + 2u);
        const uint32_t rlen = uc3_get_be32(hdr + 4u);
        if (ptype != ctrl_expected_reply_ || rlen > kMaxControlReplyBytes) {
            resetControl();
            d[0] = uc3_make_err(UC3_ERR_DISCONNECTED);
            return;
        }
        if (avail < UC3_HOST_HDR_LEN + size_t(rlen)) {
            d[0] = uc3_make_err(UC3_ERR_NOT_READY);
            return;
        }
        if (buf_cap < rlen) {
            // Refuse undersized guest buffers instead of truncating binary replies
            // or discarding unread tail bytes; report exact required length in D2
            // and close the per-transaction socket cleanly.
            resetControl();
            d[0] = uc3_make_err(UC3_ERR_OVERFLOW);
            d[1] = 0;
            d[2] = rlen;
            return;
        }
        const bool wok =
            (rlen == 0u) ||
            mem_.writeGuestBytes(buf_addr, hdr + UC3_HOST_HDR_LEN, rlen, &peer_pages);
        ctrl_rx_off_ += UC3_HOST_HDR_LEN + size_t(rlen);
        compactCtrlRx();
        // Close ctrl_fd_ after every completed control transaction so an idle
        // SoftwareCenter window never pins a connection open in uc-supervisor.
        resetControl();
        if (!wok) {
            d[0] = uc3_make_err(UC3_ERR_INVALID_BUFFER);
            return;
        }
        d[0] = uc3_make_ok(pflags);
        d[1] = rlen;
        d[2] = rlen;
    }
#else
    void resetControl() {}
    void handleControlOp(uint8_t, const uint8_t *, size_t, uint32_t, uint32_t, uint32_t *d) {
        d[0] = uc3_make_err(UC3_ERR_UNSUPPORTED);
    }
#endif /* __APPLE__ */

    void reset() {
#ifdef __APPLE__
        for (auto &s : slots) retire(s);
        memset(closed_generation, 0, sizeof closed_generation);
        resetControl();
        owner_session = 0;
        owner_gen = 0;
        owner_grant = 0;
        transport_.resetAccounting();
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
            handleControlOp(op, payload, plen, session_id, generation, d);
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
        auto &closed = closed_generation[session_id - 1];
        if (closed && generation == closed) {
            if (op != UC3_OP_CLOSE) {
                d[0] = uc3_make_err(UC3_ERR_DISCONNECTED);
            } else if (plen != 0) {
                d[0] = uc3_make_err(UC3_ERR_INVALID_ARG);
            } else {
                closed = 0;
                d[0] = uc3_make_ok(0);
            }
            return;
        }
        if (!s.active) {
            d[0] = uc3_make_err(UC3_ERR_NO_SESSION);
            return;
        }
        if (s.generation != generation) {
            d[0] = uc3_make_err(UC3_ERR_BAD_GENERATION);
            return;
        }
        ++s.traps;

        if (op == UC3_OP_CLOSE) {
            if (plen != 0) {
                d[0] = uc3_make_err(UC3_ERR_INVALID_ARG);
                return;
            }
            if (s.fd >= 0) (void)transport_.sendPacket(s, UC3H_CLOSE, 0, nullptr, 0, true);
            retire(s);
            d[0] = uc3_make_ok(0);
            return;
        }

        if (op == UC3_OP_ACQUIRE) {
            ++s.op_acquire;
            handleAcquire(s, flags, plen, d);
            if (s.closed_delivered) {
                closed = generation;
                retire(s);
            }
            return;
        }

        if (s.fd < 0) {
            ++s.op_other;
            d[0] = uc3_make_err(UC3_ERR_DISCONNECTED);
            return;
        }

        if (op == UC3_OP_PRESENT) {
            ++s.op_present;
            if (plen != 4 || (flags & ~uint16_t(UC3_PRESENT_DROPPED)) != 0) {
                d[0] = uc3_make_err(UC3_ERR_INVALID_ARG);
                return;
            }
            const uint16_t hflags = (flags & UC3_PRESENT_DROPPED) ? UC3H_PRESENT_DROPPED : 0u;
            const bool ctrl = (hflags & UC3H_PRESENT_DROPPED) != 0;
            const uint16_t serr = transport_.sendPacket(s, UC3H_PRESENT, hflags, payload, 4, ctrl);
            if (serr != UC3_ERR_NONE) {
                d[0] = uc3_make_err(serr);
                return;
            }
            const uint32_t prev = uc3_get_be32(payload);
            if (!ctrl && traceStatsEnabled()) {
                fprintf(stderr,
                        "[UC3-STATS-SNAP] session=%u rev=%u mono_ms=%llu traps=%llu acq=%llu pres=%llu inp=%llu other=%llu frames=%llu frame_bytes=%llu\n",
                        s.id, prev, (unsigned long long)monoMs(),
                        (unsigned long long)s.traps,
                        (unsigned long long)s.op_acquire,
                        (unsigned long long)s.op_present,
                        (unsigned long long)s.op_input,
                        (unsigned long long)s.op_other,
                        (unsigned long long)s.frames,
                        (unsigned long long)s.frame_bytes);
            }
            d[0] = uc3_make_ok(0);
            d[1] = prev;
        } else if (op == UC3_OP_FOCUS) {
            ++s.op_other;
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
                if (owner_session >= 1 && owner_session <= UC3_MAX_SESSIONS) {
                    Slot &prev = slots[owner_session - 1];
                    if (prev.active && (prev.id != s.id || prev.generation != s.generation)) {
                        Uc3SlotTransport::clearClip(prev);
                        if (prev.fd >= 0) {
                            uint8_t rel[4];
                            rel[0] = uint8_t(UC3_INPUT_RELEASE_ALL);
                            rel[1] = 0;
                            uc3_put_be16(rel + 2, UC3_RELEASE_FOCUS_LOSS);
                            const uint8_t unfocus = 0;
                            const uint16_t e1 =
                                transport_.sendPacket(prev, UC3H_INPUT, 0, rel, sizeof rel, true);
                            const uint16_t e2 = (e1 == UC3_ERR_NONE)
                                ? transport_.sendPacket(prev, UC3H_FOCUS, 0, &unfocus, 1, true)
                                : e1;
                            if (e2 != UC3_ERR_NONE && prev.fd >= 0) {
                                close(prev.fd);
                                prev.fd = -1;
                                prev.eof = true;
                            }
                        }
                        owner_session = 0;
                        owner_gen = 0;
                        owner_grant = 0;
                    }
                }
                Uc3SlotTransport::clearClip(s);
                const uint8_t focused = 1;
                const uint16_t serr = transport_.sendPacket(s, UC3H_FOCUS, 0, &focused, 1, true);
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
                Uc3SlotTransport::clearClip(s);
                const uint8_t focused = 0;
                const uint16_t serr = transport_.sendPacket(s, UC3H_FOCUS, 0, &focused, 1, true);
                if (serr != UC3_ERR_NONE) {
                    d[0] = uc3_make_err(serr);
                    return;
                }
                d[0] = uc3_make_ok(0);
                d[1] = 0;
            }
        } else if (op == UC3_OP_INPUT) {
            ++s.op_input;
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
            const bool grant_matches = hasValidGrant(s, grant);
            if ((requires_grant && !grant_matches) || (!requires_grant && grant != 0 && !grant_matches)) {
                d[0] = uc3_make_err(UC3_ERR_BAD_GRANT);
                return;
            }
            uint16_t serr = UC3_ERR_NONE;
            if (flags == UC3_INPUT_MENU) {
                const uint8_t active = payload[0] ? 1u : 0u;
                if (active) Uc3SlotTransport::clearClip(s);
                serr = transport_.sendPacket(s, UC3H_MENU, 0, &active, 1, true);
            } else {
                uint8_t msg[2 + 8];
                msg[0] = uint8_t(flags);
                msg[1] = 0;
                memcpy(msg + 2, payload, plen);
                const bool ctrl_input = (flags == UC3_INPUT_RELEASE_ALL);
                serr = transport_.sendPacket(s, UC3H_INPUT, 0, msg, uint32_t(2 + plen), ctrl_input);
            }
            d[0] = serr == UC3_ERR_NONE ? uc3_make_ok(0) : uc3_make_err(serr);
        } else if (op == UC3_OP_RESIZE) {
            ++s.op_other;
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
            if (Uc3GuestMem::bufferOverlapsOtherSession(slots, s.id, buf_addr, buf_len)) {
                d[0] = uc3_make_err(UC3_ERR_INVALID_BUFFER);
                return;
            }
            Uc3PeerPageFilter peer_pages;
            mem_.collectLivePeerPages(slots, s.id, peer_pages, /*force_live=*/true);
            Uc3SlotPageSet new_pages;
            const uint16_t buf_err = mem_.validatePixelGeometryAndBuffer(
                buf_addr, buf_len, width, height, row_bytes, pixel_depth, &peer_pages, &new_pages);
            if (buf_err != UC3_ERR_NONE) {
                d[0] = uc3_make_err(buf_err);
                return;
            }
            const uint32_t new_gen = issue();
            if (!new_gen) {
                d[0] = uc3_make_err(UC3_ERR_OVERFLOW);
                return;
            }
            const uint16_t next_seq = uint16_t(s.resize_seq + 1u);
            uint8_t msg[6];
            uc3_put_be16(msg + 0, width);
            uc3_put_be16(msg + 2, height);
            msg[4] = pixel_depth;
            msg[5] = 0;
            const uint16_t serr =
                transport_.sendPacket(s, UC3H_RESIZE, next_seq, msg, sizeof msg, true);
            if (serr != UC3_ERR_NONE) {
                d[0] = uc3_make_err(serr);
                return;
            }
            if (owner_session == s.id && owner_gen == s.generation)
                owner_gen = new_gen;
            s.generation = new_gen;
            s.resize_seq = next_seq;
            s.buf_addr = buf_addr;
            s.buf_len = buf_len;
            if (buf_len > s.max_buf_len) s.max_buf_len = buf_len;
            s.width = width;
            s.height = height;
            s.row_bytes = row_bytes;
            s.pixel_depth = pixel_depth;
            s.refresh_pending = false;
            s.phys_pages = std::move(new_pages);
            if (++s.page_cache_seq == 0u) {
                s.page_cache.clear();
                s.page_cache_seq = 1u;
            }
            if (traceStatsEnabled()) mem_.logVmSpan(s.id, s.buf_addr, s.buf_len, "Resize");
            d[0] = uc3_make_ok(0);
            d[1] = s.generation;
        } else if (op == UC3_OP_CLIPBOARD) {
            ++s.op_other;
            if (!hasValidGrant(s, grant)) {
                d[0] = uc3_make_err(UC3_ERR_BAD_GRANT);
                return;
            }
            handleClipboard(s, flags, payload, plen, d);
        } else if (op == UC3_OP_OPEN_URL) {
            ++s.op_other;
            handleOpenUrl(s, flags, payload, plen, d);
        } else if (op == UC3_OP_INBOX_PUT) {
            ++s.op_other;
            handleInboxPut(s, flags, payload, plen, d);
        } else if (op == UC3_OP_PAUSE) {
            ++s.op_other;
            if (plen != 0 || (flags != 0 && flags != 1)) {
                d[0] = uc3_make_err(UC3_ERR_INVALID_ARG);
                return;
            }
            const uint8_t paused = uint8_t(flags);
            if (paused) Uc3SlotTransport::clearClip(s);
            const uint16_t serr = transport_.sendPacket(s, UC3H_PAUSE, 0, &paused, 1, true);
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
        (void)mem_ops_store_;
#endif
    }
};
