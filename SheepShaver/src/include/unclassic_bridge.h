// Experimental Mac-only serial transport. Accessed on the emulation thread.
// The workspace may provision a fresh shell after explicit Quit. The guest is
// trusted with this disposable Linux console, never with a host command line.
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

#include "unclassic_sessions.h"

class UnclassicBridge {
    UnclassicSessions sessions;
#ifdef __APPLE__
    int fd = -1;
    bool retired = false;
    // Only the documents workspace binds U instead of the legacy T socket.
    bool managedTerminal = false, terminalEOF = false;
    // Sharing can outlive Terminal. Closing either must leave the other
    // service alone, and no new client may inherit an unfinished transfer.
    int volumeFD = -1;
    bool volumeUsed = false;

    void closeVolume() {
        if (volumeFD >= 0) close(volumeFD);
        volumeFD = -1;
    }

    // One byte stream per channel. The host provisions either Notes (N)
    // or a disposable, unprivileged terminal (T), never both. A different
    // request prefix must not inherit the open descriptor.
    char channel = 0;

    static const char *pairDir() {
        const char *p = getenv("NS_UNCLASSIC_DIR");
        if (!p || !*p) p = getenv("NS_UNCLASSIC_PAIR");
        return (p && *p) ? p : nullptr;
    }

    void retireStream() {
        if (fd >= 0) {
            close(fd);
            fd = -1;
            retired = true;
        }
    }

    static int openStream(char requested) {
        const char *path = getenv("NS_UNCLASSIC_SOCKET");
        sockaddr_un addr{};
        const bool paired = requested != '1';
        if (paired) path = pairDir();
        if (!path || path[0] != '/' || strlen(path) + (paired ? 2 : 0) >= sizeof addr.sun_path)
            return -1;
        addr.sun_family = AF_UNIX;
        addr.sun_len = sizeof addr;
        strcpy(addr.sun_path, path);
        if (paired) {
            if (requested != 'T' && requested != 'U' && requested != 'S' && requested != 'N' && requested != 'D')
                return -1;
            const size_t n = strlen(path);
            addr.sun_path[n] = '/';
            addr.sun_path[n+1] = requested;
        }
        int fd = socket(AF_UNIX, SOCK_STREAM, 0);
        int one = 1;
        if (fd < 0 || fcntl(fd, F_SETFD, FD_CLOEXEC) < 0 ||
            fcntl(fd, F_SETFL, O_NONBLOCK) < 0 ||
            setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one) ||
            connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof addr)) {
            // An absent sibling endpoint must not consume the one-shot
            // stream before the provisioned client has even attached.
            if (fd >= 0) close(fd);
            return -1;
        }
        return fd;
    }

    // One connection per Software Center request. Keep this independent
    // of Terminal, and discard a stale reply if the Classic app restarts.
    int storeFD = -1;
    unsigned storePending = 0;

    void closeStore() {
        if (storeFD >= 0) close(storeFD);
        storeFD = -1;
        storePending = 0;
    }

    void storeRequest(const char *msg, size_t len, uint32_t *d) {
        if (!pairDir() || getenv("NS_UNCLASSIC_SOCKET")) return;
        // A native menu may open while the regular reply is fragmented.
        // Its one-way notifications must never replace that transaction.
        if (len == 14 && msg[12] == 'W' && (msg[13] == '<' || msg[13] == '>')) {
            int marker = openStream('S');
            if (marker < 0) return;
            if (send(marker, msg+13, 1, 0) == 1) d[0] = 0x55430001u;
            close(marker);
            return;
        }
        if (len == 14 && msg[12] == 'W' &&
            (msg[13] == '?' || (msg[13] >= '0' && msg[13] <= '3') ||
             // Single-byte trial selectors have meaning only in a host-
             // provisioned catalogue. Never transport package or path text.
             (msg[13] >= 'A' && msg[13] <= 'G'))) {
            closeStore();
            storeFD = openStream('S');
            if (storeFD < 0) return;
            if (send(storeFD, msg+13, 1, 0) != 1) { closeStore(); return; }
            storePending = 2;
            d[0] = 0x55430001u;
        } else if (len == 13 && msg[12] == 'R' && storeFD >= 0) {
            uint8_t bytes[2];
            ssize_t count = recv(storeFD, bytes, storePending, 0);
            if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) count = 0;
            else if (count <= 0) { closeStore(); return; }
            for (int i = 0; i < count; ++i)
                d[1] |= uint32_t(bytes[i]) << (24 - 8*i);
            storePending -= count;
            if (!storePending) closeStore();
            d[0] = 0x55430000u | uint32_t(count);
        }
    }

    bool attach(char requested) {
        if (fd >= 0) return requested == channel;
        if (retired || (managedTerminal && requested != 'T')) return false;
        if (requested == 'T') {
            fd = openStream('U');
            if (fd >= 0) managedTerminal = true;
        }
        // Never fall back to another terminal after using the managed one.
        if (fd < 0 && !managedTerminal) fd = openStream(requested);
        if (fd < 0) return false;
        channel = requested;
        return true;
    }
#endif
public:
    void set_mem_ops(const Uc3GuestMemOps &ops) {
        sessions.set_mem_ops(ops);
    }

    uint64_t session_traps() const { return sessions.total_traps(); }
    uint64_t session_frames() const { return sessions.total_frames(); }
    uint32_t active_sessions() const { return sessions.active_sessions(); }
    size_t total_rx_buffered() const { return sessions.total_rx_buffered(); }
    size_t peak_rx_buffered() const { return sessions.peak_rx_buffered(); }

    void reset() {
#ifdef __APPLE__
        closeStore();
        closeVolume();
        sessions.reset();
        retireStream();
        // Cold boot and Special -> Restart re-arm NS_UNCLASSIC_DIR / NS_UNCLASSIC_PAIR
        // services cleanly. Legacy NS_UNCLASSIC_SOCKET keeps retired=true when an open
        // stream was retired across reset().
        if (!getenv("NS_UNCLASSIC_SOCKET")) {
            retired = false;
        }
        managedTerminal = false;
        terminalEOF = false;
        volumeUsed = false;
        channel = 0;
#else
        sessions.reset();
#endif
    }

    template<size_t N>
    bool dispatch(const char *msg, size_t len, uint32_t (&d)[N]) {
        static_assert(N >= 4, "legacy reply needs D0..D3");
        if (len >= UC3_MAGIC_LEN && !memcmp(msg, UC3_MAGIC, UC3_MAGIC_LEN)) {
            sessions.dispatch(msg, len, d);
            return true;
        }
        if (len >= 12 && !memcmp(msg, "[UNCLASSIC2]", 12)) {
            memset(d, 0, 4 * sizeof *d);
            return true;
        }
        if (len >= 12 && !memcmp(msg, "[UNCLASSICS]", 12)) {
            memset(d, 0, 4 * sizeof *d);
#ifdef __APPLE__
            storeRequest(msg, len, d);
#endif
            return true;
        }
        constexpr char prefix[] = "[UNCLASSIC1]";
        constexpr size_t n = sizeof prefix - 1;
        const bool notes = len >= n && !memcmp(msg, "[UNCLASSICN]", n);
        const bool shell = len >= n && !memcmp(msg, "[UNCLASSICT]", n);
        const bool volume = len >= n && !memcmp(msg, "[UNCLASSICD]", n);
        if (!volume && !notes && !shell && (len < n || memcmp(msg, prefix, n))) return false;
        // Never send malformed requests or terminal data to WarningAlert.
        memset(d, 0, 4 * sizeof *d);
#ifdef __APPLE__
        const char requested = notes ? 'N' : shell ? 'T' : '1';
        if (notes || shell || volume) {
            if (!pairDir() || getenv("NS_UNCLASSIC_SOCKET")) return true;
        } else if (pairDir()) return true;
        if (volume) {
            if (len == n + 1 && msg[n] == 'T' && !volumeUsed) {
                volumeFD = openStream('D');
                if (volumeFD >= 0) {
                    volumeUsed = true;
                    d[0] = 0x55430000u;
                }
                return true;
            }
            if (volumeFD < 0) return true;
            if (len == n + 1 && msg[n] == 'X') {
                closeVolume();
                d[0] = 0x55430000u;
                return true;
            }
        }
        // A terminal must never inherit an invisible partial command
        // after Quit, a crash or a second launch.
        if (!volume && !notes && len == n + 1 && msg[n] == 'T') {
            if (fd < 0 && attach(requested)) d[0] = 0x55430000u;
            return true;
        }
        if (!volume && !notes && len == n + 1 && msg[n] == 'X') {
            if (shell && managedTerminal) {
                // Only X can send this control byte. An ordinary EOF (crash,
                // reset or transport error) must never unlock another launch.
                if (fd >= 0) {
                    const uint8_t detach = 0xfd;
                    bool sent = send(fd, &detach, 1, 0) == 1;
                    retireStream();
                    if (sent) {
                        retired = false;
                        terminalEOF = false;
                        d[0] = 0x55430000u;
                    }
                }
                return true;
            }
            if (channel == requested) retireStream();
            return true;
        }
        // Unlike the legacy scene stream, T requires explicit attachment.
        // Never reopen a lost shell or auto-start it on arbitrary bytes.
        if (shell && (fd < 0 || terminalEOF)) return true;
        const bool read_op = len == n + 1 && msg[n] == 'R';
        const bool write_op = len > n + 1 && len <= n + (volume ? 32 : 129) && msg[n] == 'W';
        if ((!read_op && !write_op) || (!volume && !attach(requested))) return true;
        if (shell && managedTerminal && write_op && memchr(msg+n+1, 0xfd, len-n-1))
            return true;
        uint8_t bytes[12];
        int stream = volume ? volumeFD : fd;
        ssize_t count = read_op ? recv(stream, bytes, sizeof bytes, 0)
                                : send(stream, msg + n + 1, len - n - 1, 0);
        if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR))
            count = 0;
        else if (count <= 0) {
            if (volume) closeVolume();
            // The Linux shell may exit before Command-Q. Retain the
            // write half solely for the explicit X, never for keys.
            else if (shell && managedTerminal && read_op && count == 0) terminalEOF = true;
            else retireStream();
            return true;
        }
        if (read_op)
            for (int i = 0; i < count; ++i)
                d[1 + i/4] |= uint32_t(bytes[i]) << (24 - 8*(i%4));
        d[0] = 0x55430000u | uint32_t(count);
#endif
        return true;
    }
};
