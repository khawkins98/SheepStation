#include "frame.h"
#include <string.h>

static int nibble(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

/* Parse only the span preceding the fixed-size pixel tail. No menu
 * metacharacters, command equivalents or action names come from a label. */
static int parseMenu(Frame *f, const char *menu, size_t n)
{
    static const char *verbs[maxEntries] = {"STEP", "INVERT", "RESET"};
    unsigned seen = 0;
    while (n) {
        size_t k;
        for (k = 0; k < maxEntries; ++k) {
            size_t len = strlen(verbs[k]);
            if (n > len && menu[len] == ':' && !memcmp(menu, verbs[k], len)) {
                if (seen & (1u << k)) return 0;
                seen |= 1u << k;
                menu += len + 1;
                n -= len + 1;
                break;
            }
        }
        if (k == maxEntries || !n || *menu < 'A' || *menu > 'Z') return 0;
        SceneEntry *entry = f->entries + f->count++;
        strcpy(entry->verb, verbs[k]);
        size_t j = 0;
        while (n && *menu != '|') {
            char c = *menu++;
            if (j == maxLabel || !((c >= 'A' && c <= 'Z') ||
                (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == ' ')) return 0;
            entry->label[j++] = c;
            --n;
        }
        if (!n) return 1;
        ++menu;
        --n;
    }
    return 0;
}

int decode(Frame *frame, int id, const char *line, size_t length)
{
    Frame next = {0};
    size_t i = 5;
    uint32_t rev = 0;
    if (length < 8210 || length > maxReply || memcmp(line, "UC ", 3) ||
        line[3] != '0' + id || line[4] != ' ') return 0;

    while (line[i] >= '0' && line[i] <= '9') {
        unsigned digit = line[i++] - '0';
        if (i > 15 || rev > (UINT32_MAX - digit) / 10) return 0;
        rev = rev * 10 + digit;
    }
    if (!rev || rev < frame->revision || length <= i + 6 + sizeof next.pixels * 2 ||
        line[i] != ' ' || line[i+2] != ' ' || line[i+4] != ' ') return 0;
    next.revision = rev;
    next.undo = line[i+1] - '0';
    next.inverted = line[i+3] - '0';
    if ((unsigned)next.undo > 1 || (unsigned)next.inverted > 1) return 0;
    i += 5;
    size_t tail = length - sizeof next.pixels * 2;
    if (line[tail-1] != ' ' || !parseMenu(&next, line+i, tail-i-1)) return 0;
    i = tail;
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
            frame->count == next.count &&
            !memcmp(frame->entries, next.entries, sizeof next.entries) &&
            !memcmp(frame->pixels, next.pixels, sizeof next.pixels);
    *frame = next;
    return 1;
}
