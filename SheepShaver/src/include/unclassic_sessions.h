// Fixed offline pilot. All callers share the Classic trust domain. These
// identifiers prevent accidental replay, they do not authenticate a process.
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#ifdef __APPLE__
#include <errno.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#endif

class UnclassicSessions {
#ifdef __APPLE__
    struct Slot {
        // Retiring a generation must discard all unread socket data.
        // 4080 is divisible by both transfer widths, including short tails.
        unsigned char pending[4080]{};
        size_t next = 0, end = 0;
        bool buffered = false;
        int fd = -1;
        uint32_t generation = 0;
        bool started = false, ready = false;
        // First RGB frame has a BE32 revision and count of 8-byte runs.
        // Before granting input require every byte to have crossed FE67.
        char header[8]{};
        size_t received = 0, expected = 0;
    };
    // Graphical endpoints only. Never accept arbitrary filenames or
    // collide with the stream and store protocols in the same directory.
    static constexpr size_t slotCount = 8;
    Slot slots[slotCount];
    uint32_t serial = 0, owner = 0, grant = 0;
    bool sealed = false;
    static constexpr uint32_t ok = 0x55430000u;

    // Never wrap a session or focus epoch back to a previously issued ID.
    uint32_t issue() { return serial == UINT32_MAX ? 0 : ++serial; }

    void retire(Slot &s) {
        if (owner == s.generation) owner = grant = 0;
        if (s.fd >= 0) close(s.fd);
        s = Slot{};
    }

    bool openSlot(Slot &s, char name) {
        const char *base = getenv("NS_UNCLASSIC_PAIR");
        sockaddr_un addr{};
        if (sealed || !base || base[0] != '/' || getenv("NS_UNCLASSIC_SOCKET") ||
            strlen(base) + 3 > sizeof addr.sun_path) return false;
        // Only the supervisor names the private directory and the
        // endpoints are fixed. No guest-supplied path reaches connect().
        addr.sun_family = AF_UNIX;
        addr.sun_len = sizeof addr;
        size_t n = strlen(base);
        memcpy(addr.sun_path, base, n);
        addr.sun_path[n] = '/';
        addr.sun_path[n+1] = name;
        int fd = socket(AF_UNIX, SOCK_STREAM, 0), one = 1;
        if (fd < 0) return false;
        if (fcntl(fd, F_SETFD, FD_CLOEXEC) < 0 || fcntl(fd, F_SETFL, O_NONBLOCK) < 0 ||
            setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one) ||
            connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof addr)) {
            close(fd);
            return false;
        }
        // Explicit new launches replace an orphaned connection. The old
        // generation loses all access before the fresh session is returned.
        uint32_t next = issue();
        if (!next) { close(fd); return false; }
        retire(s);
        s.fd = fd;
        s.generation = next;
        return true;
    }

    static uint32_t word(const char *p) {
        auto b = reinterpret_cast<const unsigned char *>(p);
        return (uint32_t(b[0]) << 24) | (uint32_t(b[1]) << 16) | (uint32_t(b[2]) << 8) | b[3];
    }
#endif
public:
    bool used() const {
#ifdef __APPLE__
        return serial != 0;
#else
        return false;
#endif
    }

    void reset() {
#ifdef __APPLE__
        // Cold boot resets before the first handshake. A later guest reset
        // ends this pilot even if every application already quit.
        if (serial) sealed = true;
        for (auto &s : slots) retire(s);
#endif
    }

    // [UNCLASSIC2] + slot + op + generation BE32 + focus BE32 + optional line.
    template<size_t N>
    void dispatch(const char *m, size_t len, uint32_t (&d)[N]) {
        static_assert(N >= 4, "legacy reply needs D0..D3");
        memset(d, 0, 4 * sizeof *d);
#ifdef __APPLE__
        if (len < 22 || len > 53) return;
        static constexpr char endpoints[] = "WCMAGRLP";
        static_assert(sizeof endpoints - 1 == slotCount, "Each endpoint needs a private slot");
        auto name = static_cast<const char *>(memchr(endpoints, m[12], sizeof endpoints - 1));
        if (!name) return;
        Slot &s = slots[name - endpoints];
        char op = m[13];
        uint32_t generation = word(m+14), token = word(m+18);
        if (op != 'W' && len != 22) return;
        if (op == 'T') {
            if (!generation && !token && openSlot(s, m[12])) {
                d[0] = ok;
                d[1] = s.generation;
            }
            return;
        }
        if (s.fd < 0 || generation != s.generation) return;
        if (op == 'X') { retire(s); d[0] = ok; return; }
        if (op == 'A' && s.ready && !token) {
            uint32_t next = issue();
            if (next) { owner = generation; grant = next; d[0] = ok; d[1] = grant; }
            return;
        }
        if (op == 'D') {
            if (owner == generation && token == grant) owner = grant = 0;
            d[0] = ok;
            return;
        }
        // Q is a one-shot, non-consuming capability probe before GET.
        // Old hosts reject it, so callers may still select the legacy R path.
        if (op == 'Q') {
            if (N == 8 && m[12] == 'W' && !token && !s.started &&
                !s.received && !s.buffered) {
                s.buffered = true;
                d[0] = ok;
                d[1] = 0x55435731; // UCW1
            }
            return;
        }
        const bool wide = op == 'B';
        if (wide) {
            if (N != 8 || !s.buffered || !s.started) return;
            // D7 belongs to the caller. Never follow a guest output pointer.
            memset(d + 4, 0, 3 * sizeof *d);
            op = 'R';
        }
        unsigned char bytes[24];
        ssize_t count = 0;
        bool ack = false, start = false;
        if (op == 'R') {
            if (!s.buffered) {
                count = recv(s.fd, bytes, 12, 0);
            } else {
                // Both read operations drain the same queue. Only the bytes
                // returned below advance first-frame credit, never a refill.
                if (s.next == s.end) {
                    count = recv(s.fd, s.pending, sizeof s.pending, 0);
                    if (count > 0) {
                        s.next = 0;
                        s.end = size_t(count);
                    }
                }
                if (s.next < s.end) {
                    size_t limit = wide ? 24 : 12;
                    size_t left = s.end - s.next;
                    count = left < limit ? left : limit;
                    memcpy(bytes, s.pending + s.next, count);
                    s.next += count;
                }
            }
        } else if (op == 'W') {
            const char *p = m + 22;
            size_t n = len - 22;
            if (!n || p[n-1] != '\n' || memchr(p, '\n', n-1) || memchr(p, 0, n)) return;
            ack = n >= 11 && !memcmp(p, "UW ACK ", 7);
            start = n == 11 && !memcmp(p, "UW GET 0 0\n", 11);
            if (ack && !s.ready && (!s.started || !s.expected || s.received != s.expected ||
                                    n != 11 || memcmp(p, "UW ACK 1 0\n", 11))) return;
            bool control = ack || start ||
                           (n == 10 && !memcmp(p, "UW PING 0\n", 10));
            if (!control && (!token || owner != generation || grant != token)) return;
            count = send(s.fd, p, n, 0);
            // An incomplete line must never be completed by a future event.
            if (count > 0 && size_t(count) != n) { retire(s); return; }
        } else return;
        if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR))
            count = 0;
        else if (count <= 0) { retire(s); return; }
        if (start && count) s.started = true;
        if (op == 'R' && count && !s.ready) {
            for (int i = 0; i < count && s.received + i < 8; ++i)
                s.header[s.received+i] = char(bytes[i]);
            s.received += count;
            if (s.received >= 8 && !s.expected) {
                uint32_t runs = word(s.header + 4);
                if (word(s.header) != 1 || runs < (512*384 + 254)/255 || runs > 512*384) {
                    retire(s);
                    memset(d, 0, 4 * sizeof *d);
                    return;
                }
                // A run describes at most 255 pixels. The Mac validates
                // exact coverage before returning the first draw credit.
                s.expected = 8 + 8 * runs;
            }
        }
        if (op == 'R')
            for (int i = 0; i < count; ++i)
                d[1+i/4] |= uint32_t(bytes[i]) << (24 - 8*(i%4));
        if (ack && count) s.ready = true;
        d[0] = ok | uint32_t(count);
#else
        (void)m; (void)len;
#endif
    }
};
