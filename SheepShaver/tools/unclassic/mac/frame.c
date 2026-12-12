#include "frame.h"
#include <string.h>

static int nibble(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

int decode(Frame *frame, int id, const char *line, size_t length)
{
    Frame next;
    size_t i = 5;
    uint32_t rev = 0;
    if (length < 8203 || length > 8212 || memcmp(line, "UC ", 3) ||
        line[3] != '0' + id || line[4] != ' ') return 0;

    while (line[i] >= '0' && line[i] <= '9') {
        unsigned digit = line[i++] - '0';
        if (i > 15 || rev > (UINT32_MAX - digit) / 10) return 0;
        rev = rev * 10 + digit;
    }
    if (!rev || rev < frame->revision || length != i + 5 + sizeof next.pixels * 2 ||
        line[i] != ' ' || line[i+2] != ' ' || line[i+4] != ' ') return 0;
    next.revision = rev;
    next.undo = line[i+1] - '0';
    next.inverted = line[i+3] - '0';
    if ((unsigned)next.undo > 1 || (unsigned)next.inverted > 1) return 0;
    i += 5;
    for (size_t j = 0; j < sizeof next.pixels; ++j) {
        int hi = nibble(line[i++]);
        int lo = nibble(line[i++]);
        if (hi < 0 || lo < 0) return 0;
        next.pixels[j] = hi * 16 + lo;
    }
    /* Resetting an untouched scene returns the same revision. A stale
     * number must never authorize different pixels or menu state. */
    if (rev == frame->revision)
        return frame->undo == next.undo && frame->inverted == next.inverted &&
            !memcmp(frame->pixels, next.pixels, sizeof next.pixels);
    *frame = next;
    return 1;
}
