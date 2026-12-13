#ifndef UNCLASSIC_VOLUME_PROTOCOL_H
#define UNCLASSIC_VOLUME_PROTOCOL_H

#include <stdint.h>
#include <stddef.h>

enum { vHeader = 12, vReply = 8, vPath = 512, vChunk = 4096 };
enum { vOK, vMissing, vDenied, vIO, vExists, vEnd, vOffline, vNotDir, vIsDir };
enum { vFile = 1, vFolder = 2 };

// A failed write can follow successful chunks. Even a denied append
// or a failed final flush means we cannot promise a complete save.
// A name collision is a normal exclusive-create result, not a transfer.
static int saveFailed(uint8_t op, int error)
{
    if (error == vOK) return 0;
    switch (op) {
    case 'C': case 'N': return error != vExists;
    case 'W': case 'Z': case 'A': case 'F': return 1;
    default: return 0;
    }
}

// Legacy L treats every index above INT16_MAX as end-of-directory.
// Probe only at the root and never send B unless the peer opts in.
enum { vProbe = 0x55434231, vBatch = 16, vSkip = 0, vDone = 255 };
#define VOLUME_BATCH_TOKEN "UC-B1"

typedef struct {
    uint8_t op;
    uint16_t path;
    uint32_t offset, length;
} Request;

static uint32_t word32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

// Reject malformed frames by ending the channel. Never try to find
// another header inside a filename or data fork.
static size_t requestSize(const uint8_t *p, Request *r)
{
    r->op = p[0];
    r->path = p[2] << 8 | p[3];
    r->offset = word32(p + 4);
    r->length = word32(p + 8);
    if (p[1] || r->path > vPath || r->length > vChunk) return 0;
    switch (r->op) {
    case 'N':
        if (!r->path || r->offset || r->length) return 0;
        break;
    case 'A':
        if (r->path || !r->length || r->offset > (1u << 20) - r->length) return 0;
        break;
    case 'F':
        if (r->path || r->offset || r->length) return 0;
        break;
    case 'S': case 'C': case 'Z':
        if (r->offset || r->length) return 0;
        break;
    case 'L':
        if (r->length || r->offset == 0) return 0;
        break;
    case 'B':
        if (!r->offset || r->offset > INT16_MAX || !r->length || r->length > vBatch ||
            r->offset + r->length - 1 > INT16_MAX) return 0;
        break;
    case 'R': case 'W':
        break;
    default: return 0;
    }
    return vHeader + r->path + ((r->op == 'W' || r->op == 'A') ? r->length : 0);
}

// A leading dot may name a Classic device driver. Colons can escape
// a directory ID or supply a volume prefix. No path reaches the File
// Manager as a string, only one validated name at a time.
static int volumeName(const uint8_t *p, size_t n)
{
    if (!n || n > 31 || p[0] == '.') return 0;
    for (size_t i = 0; i < n; i++)
        if (p[i] < 32 || p[i] > 126 || p[i] == ':' || p[i] == '/' || p[i] == '\\')
            return 0;
    return 1;
}

static int volumePath(const uint8_t *p, size_t n)
{
    if (n > vPath) return 0;
    if (!n) return 1; // chosen root
    size_t start = 0;
    for (size_t i = 0; i <= n; i++) {
        if (i != n && p[i] != '/') continue;
        if (!volumeName(p + start, i - start)) return 0;
        start = i + 1;
    }
    return 1;
}

static int writeFits(uint32_t size, uint32_t offset, uint32_t length)
{
    // Do not create holes. Unwritten bytes can disclose old disk contents.
    return offset <= size && size <= INT32_MAX && length <= INT32_MAX - offset;
}
#endif
