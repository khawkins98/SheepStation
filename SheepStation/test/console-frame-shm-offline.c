/* macOS and Linux. Link with src-tauri/src/console_frame_shm.c. */
#include <assert.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#include "console_frame.h"

int ss_console_receive(int socket, uint32_t expected_peer, ConsoleFrameHeader *frame);

static int snapshot(off_t size, bool readonly)
{
    static unsigned seq = 0;
    char name[31];
    snprintf(name, sizeof(name), "/ss%08x%08x", (unsigned)getpid(), ++seq);
    int writer = shm_open(name, O_CREAT | O_EXCL | O_RDWR, 0600);
    assert(writer >= 0);
    int reader = readonly ? shm_open(name, O_RDONLY, 0) : writer;
    assert(shm_unlink(name) == 0 && reader >= 0);
    assert(ftruncate(writer, size) == 0);
    if (readonly)
        assert(close(writer) == 0);
    return reader;
}

static void check(const char *label, int snapshot_fd, ConsoleFrameHeader frame,
                  uint32_t peer, bool expected)
{
    int sockets[2];
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) == 0);
    union {
        struct cmsghdr align;
        unsigned char bytes[CMSG_SPACE(sizeof(snapshot_fd))];
    } control = {0};
    struct iovec payload = {&frame, sizeof(frame)};
    struct msghdr message = {
        .msg_iov = &payload, .msg_iovlen = 1,
        .msg_control = control.bytes, .msg_controllen = sizeof(control.bytes),
    };
    struct cmsghdr *rights = CMSG_FIRSTHDR(&message);
    rights->cmsg_level = SOL_SOCKET;
    rights->cmsg_type = SCM_RIGHTS;
    rights->cmsg_len = CMSG_LEN(sizeof(snapshot_fd));
    memcpy(CMSG_DATA(rights), &snapshot_fd, sizeof(snapshot_fd));
    assert(sendmsg(sockets[0], &message, 0) == sizeof(frame));

    struct stat status;
    assert(fstat(snapshot_fd, &status) == 0);
    ConsoleFrameHeader received = {0};
    int result = ss_console_receive(sockets[1], peer, &received);
    fprintf(stderr, "%s: logical=%llu object=%lld %s\n", label,
            (unsigned long long)frame.size, (long long)status.st_size,
            result < 0 ? "rejected" : "accepted");
    assert((result >= 0) == expected);
    if (expected) {
        assert(memcmp(&frame, &received, sizeof(frame)) == 0);
        assert(fcntl(result, F_GETFD) & FD_CLOEXEC);
        assert(close(result) == 0);
    }
    assert(close(snapshot_fd) == 0);
    assert(close(sockets[0]) == 0);
    assert(close(sockets[1]) == 0);
}

int main(void)
{
    const long page = sysconf(_SC_PAGESIZE);
    assert(page > 0);
    fprintf(stderr, "page size: %ld\n", page);
    const uint32_t peer = (uint32_t)getpid();
    ConsoleFrameHeader aligned = {CONSOLE_FRAME_VERSION, 1, 2, 1, 640, 480, 2560, 1228800};
    ConsoleFrameHeader unaligned = {CONSOLE_FRAME_VERSION, 1, 3, 2, 800, 600, 3200, 1920000};
    assert(aligned.size % (uint64_t)page == 0 && unaligned.size % (uint64_t)page != 0);
    const off_t rounded = ((off_t)unaligned.size + page - 1) / page * page;

    check("640x480 aligned", snapshot(aligned.size, true), aligned, peer, true);
    check("800x600 rounded", snapshot(unaligned.size, true), unaligned, peer, true);
    check("undersized", snapshot(rounded - page, true), unaligned, peer, false);
    check("oversized", snapshot(rounded + 1, true), unaligned, peer, false);
    check("extra page on aligned frame", snapshot(aligned.size + page, true), aligned, peer, false);
    check("writable descriptor", snapshot(unaligned.size, false), unaligned, peer, false);
    check("wrong peer", snapshot(unaligned.size, true), unaligned, peer + 1, false);

#ifdef __APPLE__
    char path[] = "/tmp/ss-frame-test.XXXXXX";
    int file = mkstemp(path);
    assert(file >= 0 && ftruncate(file, rounded) == 0);
    int reader = open(path, O_RDONLY);
    assert(reader >= 0 && unlink(path) == 0 && close(file) == 0);
    check("regular file at rounded extent", reader, unaligned, peer, false);
#endif

    unaligned.size++;
    check("malformed logical payload", snapshot(rounded, true), unaligned, peer, false);
}
