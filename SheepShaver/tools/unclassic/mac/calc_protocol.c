#include "calc_protocol.h"
#include <string.h>

int addCommand(Calculator *c, const char *request)
{
    size_t length = strlen(request);
    if (!length || length >= commandSize || c->count == maxCommands) return 0;
    memcpy(c->commands[(c->head + c->count) % maxCommands], request, length + 1);
    ++c->count;
    return 1;
}

const char *calcKey(unsigned char key)
{
    static const char *digits[] = {"0","1","2","3","4","5","6","7","8","9"};
    if (key >= '0' && key <= '9') return digits[key-'0'];
    switch (key) {
    case '+': return "plus";
    case '-': return "minus";
    case '*': case 'x': case 'X': return "multiply";
    case '/': return "divide";
    case '=': case '\r': case 3: return "enter";
    case 27: case 'c': case 'C': return "clear";
    case 8: case 127: return "backspace";
    case '.': case ',': return "period";
    default: return NULL;
    }
}

static int nibble(char ch)
{
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    return -1;
}

enum { rowBytes = calcWidth / 8, rowChars = 3 + 2 * rowBytes,
       maxRows = 2 * pixelBytes / rowChars };

static int applyRows(Calculator *c, const char *data, size_t length)
{
    if (length == 1 && data[0] == '-') return 1;
    if (!length || length % rowChars || length > maxRows * rowChars) return 0;

    /* Validate the entire delta before touching the only backing image.
     * Save just the row offsets to keep the guest stack small. */
    uint16_t rows[maxRows];
    size_t count = length / rowChars;
    for (size_t i = 0; i < count; ++i) {
        const char *row = data + i * rowChars;
        int index = 0;
        for (size_t j = 0; j < rowChars; ++j) {
            int value = nibble(row[j]);
            if (value < 0) return 0;
            if (j < 3) index = index * 16 + value;
        }
        if (index >= calcHeight || (i && index <= rows[i-1])) return 0;
        rows[i] = index;
    }
    for (size_t i = 0; i < count; ++i) {
        const char *hex = data + i * rowChars + 3;
        unsigned char *dst = c->pixels + rows[i] * rowBytes;
        for (size_t j = 0; j < rowBytes; ++j)
            dst[j] = nibble(hex[2*j]) * 16 + nibble(hex[2*j+1]);
    }
    return 1;
}

static int decodeReply(Calculator *c)
{
    if (c->used < 6 || c->line[3] == '0') return 0;
    int delta = !memcmp(c->line, "UD ", 3);
    if (!delta && memcmp(c->line, "UW ", 3)) return 0;
    size_t delimiter = 3;
    while (delimiter < c->used && c->line[delimiter] != ' ') ++delimiter;
    if (delimiter == c->used) return 0;
    uint32_t revision = 0;
    for (size_t i = 3; i < delimiter; ++i) {
        unsigned digit = c->line[i] - '0';
        if (digit > 9 || revision > (UINT32_MAX - digit) / 10) return 0;
        revision = 10 * revision + digit;
    }
    if (revision <= c->revision) return 0;
    size_t length = c->used - delimiter - 1;
    if (delta) {
        /* Refresh must repair even a corrupted backing image. */
        if (!strcmp(c->commands[c->head], "UW GET 0 0\n") ||
            !c->revision || revision != c->revision + 1 ||
            !applyRows(c, c->line + delimiter + 1, length)) return 0;
        c->revision = revision;
        return 1;
    }
    if (length != pixelBytes * 2) return 0;
    /* Decode into the consumed prefix of the reply. The previous QuickDraw
     * backing stays valid until all pixels have passed validation. */
    const char *hex = c->line + delimiter + 1;
    unsigned char *raw = (unsigned char *)c->line;
    for (size_t i = 0; i < pixelBytes; ++i) {
        int a = nibble(*hex++), b = nibble(*hex++);
        if (a < 0 || b < 0) return 0;
        raw[i] = a * 16 + b;
    }
    memcpy(c->pixels, raw, pixelBytes);
    c->revision = revision;
    return 1;
}

int receiveReply(Calculator *c, const char *bytes, size_t count)
{
    if (!c->count || c->sent != strlen(c->commands[c->head])) return -1;
    for (size_t i = 0; i < count; ++i) {
        if (bytes[i] == '\n') {
            if (i + 1 != count || !decodeReply(c)) return -1;
            c->used = c->sent = 0;
            c->head = (c->head + 1) % maxCommands;
            --c->count;
            return 1;
        }
        if (c->used == replyLimit) return -1;
        c->line[c->used++] = bytes[i];
    }
    return 0;
}
