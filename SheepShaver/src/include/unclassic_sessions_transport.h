// Session slot state, SHM mapping, RX/TX framing, global RX budget/finisher
// admission, and bounded stale-drop credit queue for UnClassic FE67 v3.
// Included by unclassic_sessions.h.
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <algorithm>
#include <chrono>
#include <vector>

#ifdef __APPLE__
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include <string>
#endif

#include "unclassic_abi_v3.h"
#include "unclassic_sessions_mem.h"

#ifdef __APPLE__

struct Uc3SessionSlot {
    static constexpr size_t kMaxPendingStaleDrops = 8u;

    struct CachedPage {
        uint32_t valid_seq = 0;
        uint8_t *host_start = nullptr;
        uint32_t va_start = 0;
        uint32_t pa_page = 0;
    };

    bool active = false;
    int fd = -1;
    uint32_t id = 0;
    uint32_t generation = 0;
    uint32_t buf_addr = 0;
    uint32_t buf_len = 0;
    uint32_t max_buf_len = 0;
    uint16_t width = 0;
    uint16_t height = 0;
    uint16_t row_bytes = 0;
    uint8_t pixel_depth = 0;
    uint16_t resize_seq = 0;
    bool refresh_pending = false;
    bool eof = false;
    bool closed_delivered = false;
    uint32_t close_reason = UC3_CLOSE_TRANSPORT_EOF;
    uint32_t pending_stale_drop_revs[kMaxPendingStaleDrops] = {};
    uint8_t pending_stale_drop_head = 0;
    uint8_t pending_stale_drop_count = 0;
    uint32_t clip_grant = 0;
    uint16_t clip_req_id = 0;
    uint16_t clip_req_seq = 0;
    unsigned stalled_partial_polls = 0;
    uint64_t last_acquire_epoch = 0;
    std::vector<uint8_t> tx_buf;
    size_t tx_off = 0;
    std::vector<uint8_t> rx_buf;
    size_t rx_off = 0;
    std::vector<uint8_t> clip_data;
    uint64_t traps = 0;
    uint64_t op_acquire = 0;
    uint64_t op_present = 0;
    uint64_t op_input = 0;
    uint64_t op_other = 0;
    uint64_t frames = 0;
    uint64_t rx_bytes = 0;
    uint64_t frame_bytes = 0;
    std::string runtime_dir;
    uint8_t *shm_ptr = nullptr;
    size_t shm_len = 0;
    std::string shm_name;
    std::vector<CachedPage> page_cache;
    uint32_t page_cache_seq = 0;
    mutable Uc3SlotPageSet phys_pages;

    bool pushPendingStaleDrop(uint32_t rev) {
        if (pending_stale_drop_count >= kMaxPendingStaleDrops) return false;
        const size_t tail =
            (size_t(pending_stale_drop_head) + pending_stale_drop_count) % kMaxPendingStaleDrops;
        pending_stale_drop_revs[tail] = rev;
        ++pending_stale_drop_count;
        return true;
    }

    uint32_t peekPendingStaleDrop() const {
        return pending_stale_drop_revs[pending_stale_drop_head];
    }

    void popPendingStaleDrop() {
        if (pending_stale_drop_count == 0u) return;
        pending_stale_drop_head =
            uint8_t((pending_stale_drop_head + 1u) % kMaxPendingStaleDrops);
        --pending_stale_drop_count;
    }

    void clearPendingStaleDrops() {
        pending_stale_drop_head = 0u;
        pending_stale_drop_count = 0u;
    }
};

class Uc3SlotTransport {
public:
    static constexpr size_t kMaxTxQueue = 2u * 1024u * 1024u;
    static constexpr size_t kControlReserve = 2048u;
    static constexpr size_t kMaxRxBuffer = UC3_HOST_MAX_FRAME + UC3_HOST_HDR_LEN + 65536u;
    static constexpr size_t kMaxTotalRxBytes = 64u * 1024u * 1024u;
    static constexpr size_t kRxCompletionReserve = 4u * 1024u * 1024u;
    static constexpr size_t kMaxTotalRxWithReserve = kMaxTotalRxBytes + kRxCompletionReserve;
    static constexpr size_t kHardTotalRxCeiling = kMaxTotalRxWithReserve;
    static constexpr size_t kSlotPrivateRx = 512u * 1024u;
    static constexpr size_t kMaxAcquireReadPerCall = 4u * 1024u * 1024u;
    static constexpr unsigned kMaxControlPktsPerAcquire = 64u;
    static constexpr unsigned kMaxStalledPartialPolls = 16u;
    static constexpr unsigned kMaxStalledGlobalPolls = 64u;

    size_t total_rx_buffered_ = 0;
    size_t peak_rx_buffered_ = 0;
    uint32_t rx_finisher_id_ = 0;
    uint64_t rx_poll_epoch_ = 0;

    void resetAccounting() {
        total_rx_buffered_ = 0;
        peak_rx_buffered_ = 0;
        rx_finisher_id_ = 0;
        rx_poll_epoch_ = 0;
    }

    void rxAppend(Uc3SessionSlot &s, const uint8_t *data, size_t n) {
        s.rx_buf.insert(s.rx_buf.end(), data, data + n);
        total_rx_buffered_ += n;
        if (total_rx_buffered_ > peak_rx_buffered_) peak_rx_buffered_ = total_rx_buffered_;
    }

    void rxConsume(Uc3SessionSlot &s, size_t n) {
        s.rx_off += n;
        if (total_rx_buffered_ >= n) total_rx_buffered_ -= n;
        else total_rx_buffered_ = 0;
        // Clear any finisher reservation on packet completion so subsequent
        // packets in rx_buf must qualify separately with their own headers.
        if (rx_finisher_id_ == s.id) {
            rx_finisher_id_ = 0;
        }
    }

    static void rxCompact(Uc3SessionSlot &s) {
        if (s.rx_off == s.rx_buf.size()) {
            const size_t cap = s.rx_buf.capacity();
            s.rx_buf.clear();
            if (cap > 4u * 1024u * 1024u) {
                std::vector<uint8_t>().swap(s.rx_buf);
            }
            s.rx_off = 0;
        } else if (s.rx_off >= 65536) {
            s.rx_buf.erase(s.rx_buf.begin(), s.rx_buf.begin() + ptrdiff_t(s.rx_off));
            s.rx_off = 0;
        }
    }

    void rxClear(Uc3SessionSlot &s) {
        const size_t rem = s.rx_buf.size() - s.rx_off;
        if (total_rx_buffered_ >= rem) total_rx_buffered_ -= rem;
        else total_rx_buffered_ = 0;
        const size_t cap = s.rx_buf.capacity();
        s.rx_buf.clear();
        if (cap > 4u * 1024u * 1024u) {
            std::vector<uint8_t>().swap(s.rx_buf);
        }
        s.rx_off = 0;
    }

    static size_t slotMaxRx(const Uc3SessionSlot &s) {
        const size_t base = std::max<size_t>(
            kSlotPrivateRx, size_t(s.max_buf_len) + 65536u + UC3_HOST_HDR_LEN);
        return std::min<size_t>(kMaxRxBuffer, base);
    }

    static size_t maxHostPayload(const Uc3SessionSlot &s, uint16_t ptype, bool *known) {
        *known = true;
        switch (ptype) {
        case UC3H_FRAME:
            return std::min<size_t>(UC3_HOST_MAX_FRAME, size_t(s.max_buf_len) + 65536u);
        case UC3H_RESIZED:
            return 6u;
        case UC3H_CLOSED:
            return 4u;
        case UC3H_CLIP_DATA:
            return UC3_CLIP_MAX_BYTES;
        default:
            *known = false;
            return 0;
        }
    }

    static bool slotValidatedPacket(const Uc3SessionSlot &s, size_t *out_target) {
        if (!s.active || s.fd < 0) return false;
        const size_t cur = s.rx_buf.size() - s.rx_off;
        if (cur < UC3_HOST_HDR_LEN) return false;
        const uint8_t *hdr = s.rx_buf.data() + s.rx_off;
        const uint16_t ptype = uc3_get_be16(hdr + 0);
        const uint32_t plen_pkt = uc3_get_be32(hdr + 4);
        bool known = false;
        const size_t max_p = maxHostPayload(s, ptype, &known);
        if (!known || plen_pkt > max_p ||
            UC3_HOST_HDR_LEN + size_t(plen_pkt) > slotMaxRx(s)) {
            return false;
        }
        *out_target = UC3_HOST_HDR_LEN + size_t(plen_pkt);
        return true;
    }

    static size_t slotPacketRemaining(const Uc3SessionSlot &s) {
        size_t target = 0u;
        if (!slotValidatedPacket(s, &target)) return 0u;
        const size_t cur = s.rx_buf.size() - s.rx_off;
        return target > cur ? (target - cur) : 0u;
    }

    template<typename SlotArray>
    void refreshFinisherState(const SlotArray &slots) {
        if (rx_finisher_id_ == 0u) return;
        for (const auto &other : slots) {
            if (other.id == rx_finisher_id_) {
                const size_t rem = slotPacketRemaining(other);
                if (!other.active || other.fd < 0 || rem == 0u ||
                    total_rx_buffered_ + rem > kHardTotalRxCeiling ||
                    (rx_poll_epoch_ - other.last_acquire_epoch) >= kMaxStalledPartialPolls) {
                    rx_finisher_id_ = 0u;
                }
                return;
            }
        }
        rx_finisher_id_ = 0u;
    }

    void maybePromoteFinisher(const Uc3SessionSlot &s) {
        if (rx_finisher_id_ != 0u || !s.active || s.fd < 0 || s.id == 0u) return;
        const size_t rem = slotPacketRemaining(s);
        const size_t cur = s.rx_buf.size() - s.rx_off;
        if (rem > 0u && total_rx_buffered_ + rem <= kHardTotalRxCeiling &&
            cur + rem <= slotMaxRx(s)) {
            rx_finisher_id_ = s.id;
        }
    }

    template<typename SlotArray>
    size_t globalRxAvailForSlot(const SlotArray &slots, const Uc3SessionSlot &s) const {
        const size_t cur = s.rx_buf.size() - s.rx_off;
        size_t target = 0u;
        const bool has_valid_hdr = slotValidatedPacket(s, &target);
        if (has_valid_hdr && cur >= target) {
            return 0u;
        }
        const size_t hard_left =
            total_rx_buffered_ < kHardTotalRxCeiling
                ? (kHardTotalRxCeiling - total_rx_buffered_)
                : 0u;
        const size_t rem_self = has_valid_hdr ? (target - cur) : 0u;
        if (rx_finisher_id_ != 0u && s.id == rx_finisher_id_) {
            return std::min(rem_self, hard_left);
        }
        size_t finisher_need = 0u;
        if (rx_finisher_id_ != 0u) {
            for (const auto &other : slots) {
                if (other.active && other.id == rx_finisher_id_ && other.fd >= 0) {
                    finisher_need = std::min(slotPacketRemaining(other), hard_left);
                    break;
                }
            }
        } else {
            size_t min_other_rem = 0u;
            for (const auto &other : slots) {
                if (!other.active || other.id == s.id || other.fd < 0) continue;
                const size_t r = slotPacketRemaining(other);
                if (r > 0u && r <= hard_left && (min_other_rem == 0u || r < min_other_rem)) {
                    min_other_rem = r;
                }
            }
            if (min_other_rem > 0u) {
                finisher_need = std::min(min_other_rem, kRxCompletionReserve);
            }
        }
        const size_t non_finisher_hard =
            finisher_need < hard_left ? (hard_left - finisher_need) : 0u;
        if (cur > 0u && cur < UC3_HOST_HDR_LEN) {
            // Complete the split 8-byte header first so payload length is known
            // before admitting payload bytes or evaluating completion reserve.
            return std::min(UC3_HOST_HDR_LEN - cur, non_finisher_hard);
        }
        if (rem_self > 0u && rem_self <= std::min(non_finisher_hard, kRxCompletionReserve) &&
            (cur + rem_self) <= slotMaxRx(s)) {
            return rem_self;
        }
        if (cur < kSlotPrivateRx) {
            const size_t avail = std::min(kSlotPrivateRx - cur, non_finisher_hard);
            return has_valid_hdr ? std::min(avail, rem_self) : avail;
        }
        if (rx_finisher_id_ == 0u && rem_self > 0u &&
            total_rx_buffered_ + rem_self > kHardTotalRxCeiling) {
            return 0u;
        }
        size_t reserved_for_others = 0;
        for (const auto &other : slots) {
            if (!other.active || other.id == s.id) continue;
            const size_t obuf = other.rx_buf.size() - other.rx_off;
            if (obuf < kSlotPrivateRx) {
                reserved_for_others += (kSlotPrivateRx - obuf);
            }
        }
        const size_t soft_needed = total_rx_buffered_ + finisher_need + reserved_for_others;
        const size_t soft_left =
            soft_needed < kMaxTotalRxBytes ? (kMaxTotalRxBytes - soft_needed) : 0u;
        const size_t avail = std::min(soft_left, non_finisher_hard);
        return has_valid_hdr ? std::min(avail, rem_self) : avail;
    }

    static void clearClip(Uc3SessionSlot &s) {
        s.clip_grant = 0;
        s.clip_req_id = 0;
        if (!s.clip_data.empty()) {
            std::vector<uint8_t>().swap(s.clip_data);
        }
    }

    static void unmapSlotShm(Uc3SessionSlot &s) {
        if (s.shm_ptr && s.shm_len > 0) {
            (void)munmap(s.shm_ptr, s.shm_len);
        }
        s.shm_ptr = nullptr;
        s.shm_len = 0;
        s.shm_name.clear();
    }

    static bool validShmName(const char *name, size_t len) {
        if (!name || len < 6 || len > 64) return false;
        if (memcmp(name, "ucfb-", 5) != 0) return false;
        for (size_t i = 0; i < len; ++i) {
            const unsigned char c = static_cast<unsigned char>(name[i]);
            const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                            (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
            if (!ok) return false;
            if (i > 0 && c == '.' && name[i - 1] == '.') return false;
        }
        return true;
    }

    static bool ensureSlotShm(Uc3SessionSlot &s, const char *name, size_t name_len, size_t min_bytes) {
        if (s.runtime_dir.empty() || min_bytes == 0 || min_bytes > UC3_HOST_MAX_FRAME)
            return false;
        if (!validShmName(name, name_len))
            return false;
        std::string shm_id(name, name_len);
        if (s.shm_ptr && s.shm_name == shm_id && s.shm_len >= min_bytes) {
            return true;
        }
        unmapSlotShm(s);
        std::string path = s.runtime_dir;
        path.push_back('/');
        path.append(shm_id);
        const int fd = open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
        if (fd < 0) return false;
        struct stat st{};
        if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != geteuid() ||
            st.st_size <= 0 || uint64_t(st.st_size) < uint64_t(min_bytes) ||
            uint64_t(st.st_size) > uint64_t(UC3_HOST_MAX_FRAME)) {
            close(fd);
            return false;
        }
        void *mapped = mmap(nullptr, size_t(st.st_size), PROT_READ, MAP_SHARED, fd, 0);
        close(fd);
        if (mapped == MAP_FAILED) {
            return false;
        }
        s.shm_ptr = static_cast<uint8_t *>(mapped);
        s.shm_len = size_t(st.st_size);
        s.shm_name = std::move(shm_id);
        return true;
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

        struct stat st{};
        if (lstat(addr.sun_path, &st) != 0 || !S_ISSOCK(st.st_mode) || st.st_uid != geteuid()) {
            return -1;
        }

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
        if (connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof addr) != 0) {
            if (errno != EINPROGRESS) {
                close(fd);
                return -1;
            }
            pollfd pfd{};
            pfd.fd = fd;
            pfd.events = POLLOUT;
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(50);
            int pr = 0;
            for (;;) {
                const auto now = std::chrono::steady_clock::now();
                if (now >= deadline) {
                    pr = 0;
                    break;
                }
                const auto rem = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
                const int timeout_ms = rem > 0 ? int(rem) : 1;
                pr = poll(&pfd, 1, timeout_ms);
                if (pr < 0 && errno == EINTR) continue;
                break;
            }
            int so_err = 0;
            socklen_t so_len = sizeof so_err;
            if (pr <= 0 || getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &so_len) != 0 || so_err != 0) {
                close(fd);
                return -1;
            }
        }
        return fd;
    }

    void drainRxOnSendError(Uc3SessionSlot &s) {
        if (s.fd < 0) return;
        uint8_t tmp[16384];
        size_t drained = 0;
        const size_t slot_cap = slotMaxRx(s);
        while (drained < kMaxAcquireReadPerCall &&
               (s.rx_buf.size() - s.rx_off) < slot_cap &&
               total_rx_buffered_ < kMaxTotalRxWithReserve) {
            const size_t slot_avail = slot_cap - (s.rx_buf.size() - s.rx_off);
            const size_t glob_avail = kMaxTotalRxWithReserve - total_rx_buffered_;
            const size_t call_avail = kMaxAcquireReadPerCall - drained;
            const size_t want = std::min({slot_avail, glob_avail, call_avail, sizeof tmp});
            if (want == 0) break;
            const ssize_t n = recv(s.fd, tmp, want, 0);
            if (n > 0) {
                rxAppend(s, tmp, size_t(n));
                drained += size_t(n);
                s.rx_bytes += uint64_t(n);
            } else if (n < 0 && errno == EINTR) {
                continue;
            } else {
                break;
            }
        }
    }

    bool flushTx(Uc3SessionSlot &s) {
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
                drainRxOnSendError(s);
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

    uint16_t sendPacket(Uc3SessionSlot &s, uint16_t type, uint16_t flags,
                        const uint8_t *payload, uint32_t plen,
                        bool is_control = false) {
        if (s.fd < 0) return UC3_ERR_DISCONNECTED;
        if (!flushTx(s)) return UC3_ERR_DISCONNECTED;
        const size_t pending = s.tx_buf.size() - s.tx_off;
        const size_t limit = is_control ? kMaxTxQueue : (kMaxTxQueue - kControlReserve);
        if (pending + UC3_HOST_HDR_LEN + size_t(plen) > limit)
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

    // Drain any queued UC3H_PRESENT_DROPPED credit releases in FIFO order.
    // Returns true iff the queue is now empty.
    bool flushPendingStaleDrops(Uc3SessionSlot &s) {
        if (s.pending_stale_drop_count == 0u) return true;
        if (s.fd < 0) {
            s.clearPendingStaleDrops();
            return false;
        }
        (void)flushTx(s);
        while (s.pending_stale_drop_count > 0u && s.fd >= 0) {
            uint8_t ack[4];
            uc3_put_be32(ack, s.peekPendingStaleDrop());
            const uint16_t serr =
                sendPacket(s, UC3H_PRESENT, UC3H_PRESENT_DROPPED, ack, sizeof ack, true);
            if (serr == UC3_ERR_BUSY) {
                return false;
            }
            if (serr != UC3_ERR_NONE) {
                s.clearPendingStaleDrops();
                return false;
            }
            s.popPendingStaleDrop();
        }
        return s.pending_stale_drop_count == 0u;
    }
};

#endif /* __APPLE__ */
