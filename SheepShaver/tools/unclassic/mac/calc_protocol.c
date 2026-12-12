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

static int decodeReply(Calculator *c)
{
    if (c->used < 5 + pixelBytes * 2 || memcmp(c->line, "UW ", 3)) return 0;
    size_t delimiter = c->used - pixelBytes * 2 - 1;
    if (c->line[delimiter] != ' ' || c->line[3] == '0') return 0;
    uint32_t revision = 0;
    for (size_t i = 3; i < delimiter; ++i) {
        unsigned digit = c->line[i] - '0';
        if (digit > 9 || revision > (UINT32_MAX - digit) / 10) return 0;
        revision = 10 * revision + digit;
    }
    if (revision <= c->revision) return 0;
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
