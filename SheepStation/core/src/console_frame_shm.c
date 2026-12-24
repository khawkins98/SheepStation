#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#include <fcntl.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include "console_frame.h"

static bool console_snapshot_size_matches(off_t object_size, uint64_t payload_size)
{
    if (object_size < 0 || (uint64_t)object_size < payload_size)
        return false;
    const uint64_t padding = (uint64_t)object_size - payload_size;
    if (padding == 0)
        return true;

    // Darwin can report the backing page extent for shm_open objects. Use
    // the difference to check its exact round-up without an overflowing sum.
    const long page_size = sysconf(_SC_PAGESIZE);
    if (page_size <= 0)
        return false;
    const uint64_t remainder = payload_size % (uint64_t)page_size;
    return remainder != 0 && padding == (uint64_t)page_size - remainder;
}

static bool console_snapshot_mode_valid(mode_t mode)
{
#if defined(__APPLE__)
    // Darwin shm_open objects report zero file-type bits. Keep frame->size
    // as the logical extent used for the map and texture upload.
    return (mode & S_IFMT) == 0;
#else
    // Linux shm_open objects live on /dev/shm tmpfs as regular files.
    return S_ISREG(mode);
#endif
}

int ss_console_receive(int socket, uint32_t expected_peer, ConsoleFrameHeader *frame)
{
#if defined(__APPLE__)
    uid_t uid;
    gid_t gid;
    pid_t pid;
    socklen_t pid_size = sizeof(pid);
    if (getpeereid(socket, &uid, &gid) != 0 || uid != geteuid() ||
        getsockopt(socket, SOL_LOCAL, LOCAL_PEERPID, &pid, &pid_size) != 0 ||
        pid_size != sizeof(pid) || pid <= 0 || (uint32_t)pid != expected_peer)
        return -1;
#elif defined(__linux__) && defined(SO_PEERCRED)
    struct ucred cred;
    socklen_t cred_size = sizeof(cred);
    if (getsockopt(socket, SOL_SOCKET, SO_PEERCRED, &cred, &cred_size) != 0 ||
        cred_size != sizeof(cred) || cred.uid != geteuid() ||
        cred.pid <= 0 || (uint32_t)cred.pid != expected_peer)
        return -1;
#else
    (void)socket;
    (void)expected_peer;
    (void)frame;
    return -1;
#endif

    union {
        struct cmsghdr align;
        unsigned char bytes[CMSG_SPACE(8 * sizeof(int))];
    } control = {0};
    struct iovec iov = {frame, sizeof(*frame)};
    struct msghdr message = {
        .msg_iov = &iov, .msg_iovlen = 1,
        .msg_control = control.bytes, .msg_controllen = sizeof(control.bytes),
    };
    // The engine sends before replying to the negotiation. A stalled or
    // partial peer cannot delay Console or consume bytes from control RPC.
    ssize_t received = recvmsg(socket, &message, MSG_DONTWAIT);
    if (received < 0)
        return -1;

    int fd = -1;
    size_t count = 0;
    for (struct cmsghdr *c = CMSG_FIRSTHDR(&message); c; c = CMSG_NXTHDR(&message, c)) {
        if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS ||
            c->cmsg_len < CMSG_LEN(0))
            continue;
        size_t length = (c->cmsg_len - CMSG_LEN(0)) / sizeof(int);
        for (size_t i = 0; i < length; ++i) {
            int current;
            memcpy(&current, CMSG_DATA(c) + i * sizeof(current), sizeof(current));
            if (count++ == 0)
                fd = current;
            else
                close(current);
        }
    }

    struct stat status;
    int flags = fd < 0 ? -1 : fcntl(fd, F_GETFL);
    bool valid = count == 1 && received == sizeof(*frame) &&
        !(message.msg_flags & (MSG_TRUNC | MSG_CTRUNC)) &&
        frame->version == CONSOLE_FRAME_VERSION && frame->session &&
        frame->generation && frame->sequence &&
        frame->width > 0 && frame->width <= CONSOLE_FRAME_MAX_DIMENSION &&
        frame->height > 0 && frame->height <= CONSOLE_FRAME_MAX_DIMENSION &&
        frame->width * frame->height <= CONSOLE_FRAME_MAX_PIXELS &&
        frame->stride == frame->width * 4 &&
        frame->size == frame->stride * frame->height &&
        flags >= 0 && (flags & O_ACCMODE) == O_RDONLY &&
        fstat(fd, &status) == 0 && status.st_uid == geteuid() &&
        console_snapshot_mode_valid(status.st_mode) &&
        console_snapshot_size_matches(status.st_size, frame->size) &&
        fcntl(fd, F_SETFD, FD_CLOEXEC) == 0;
    if (valid)
        return fd;
    if (fd >= 0)
        close(fd);
    return -1;
}
