// Experimental Mac-only serial transport. Accessed on the emulation thread.
// One host-provisioned connection per engine lifetime. The entire guest is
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

    // Console and Notes are mutually exclusive. Notes has no access to
    // console controls and cannot reset the independently credited pair.
    bool is_notes = false;
    bool pair_sealed = false;

    void retireStream() {
        if (fd >= 0) {
            close(fd);
            fd = -1;
            retired = true;
        }
    }

    bool attach(bool notes) {
        if (fd >= 0) return notes == is_notes;
        if (retired) return false;
        const char *path = getenv("NS_UNCLASSIC_SOCKET");
        sockaddr_un addr{};
        if (notes) path = getenv("NS_UNCLASSIC_PAIR");
        if (!path || path[0] != '/' || strlen(path) + (notes ? 2 : 0) >= sizeof addr.sun_path)
            return false;
        addr.sun_family = AF_UNIX;
        addr.sun_len = sizeof addr;
        strcpy(addr.sun_path, path);
        if (notes) strcat(addr.sun_path, "/N");
        is_notes = notes;
        fd = socket(AF_UNIX, SOCK_STREAM, 0);
        int one = 1;
        if (fd < 0 || fcntl(fd, F_SETFD, FD_CLOEXEC) < 0 ||
            fcntl(fd, F_SETFL, O_NONBLOCK) < 0 ||
            setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one) ||
            connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof addr)) {
            retireStream();
            return false;
        }
        return true;
    }
#endif
public:
    void reset() {
        // The first reset precedes the supervisor handshake. After any
        // successful pair connection a reset ends the whole pilot, even
        // for an endpoint the previous Mac boot never opened.
#ifdef __APPLE__
        if (sessions.used() || (is_notes && (fd >= 0 || retired))) pair_sealed = true;
#endif
        sessions.reset();
#ifdef __APPLE__
        // OP_RESET also runs at cold boot, before the first connection.
        retireStream();
#endif
    }

    bool dispatch(const char *msg, size_t len, uint32_t *d) {
        if (len >= 12 && !memcmp(msg, "[UNCLASSIC2]", 12)) {
#ifdef __APPLE__
            if (pair_sealed) { memset(d, 0, 4 * sizeof *d); return true; }
#endif
            sessions.dispatch(msg, len, d);
            return true;
        }
        constexpr char prefix[] = "[UNCLASSIC1]";
        constexpr size_t n = sizeof prefix - 1;
        const bool notes = len >= n && !memcmp(msg, "[UNCLASSICN]", n);
        if (!notes && (len < n || memcmp(msg, prefix, n))) return false;
        // Never send malformed requests or terminal data to WarningAlert.
        memset(d, 0, 4 * sizeof *d);
#ifdef __APPLE__
        if (notes) {
            if (pair_sealed || !getenv("NS_UNCLASSIC_PAIR") || getenv("NS_UNCLASSIC_SOCKET")) return true;
        } else if (getenv("NS_UNCLASSIC_PAIR")) return true;
        // A terminal must never inherit an invisible partial command
        // after Quit, a crash or a second launch.
        if (!notes && len == n + 1 && msg[n] == 'T') {
            if (fd < 0 && attach(notes)) d[0] = 0x55430000u;
            return true;
        }
        if (!notes && len == n + 1 && msg[n] == 'X') {
            retireStream();
            return true;
        }
        const bool read_op = len == n + 1 && msg[n] == 'R';
        const bool write_op = len > n + 1 && len <= n + 129 && msg[n] == 'W';
        if ((!read_op && !write_op) || !attach(notes)) return true;
        uint8_t bytes[12];
        ssize_t count = read_op ? recv(fd, bytes, sizeof bytes, 0)
                                : send(fd, msg + n + 1, len - n - 1, 0);
        if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR))
            count = 0;
        else if (count <= 0) {
            retireStream();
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
