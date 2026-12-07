#ifndef WP4_PROGRAM_STIMULUS_PROTOCOL_H
#define WP4_PROGRAM_STIMULUS_PROTOCOL_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define WP4_INPUT_LIMIT 96
enum WP4Mode { WP4_BENIGN, WP4_ILLEGAL, WP4_PRIVILEGED };
struct WP4Input {
    char nonce[17];
    uint32_t high, low;
    enum WP4Mode mode;
};

static const char *wp4_mode_name(enum WP4Mode mode)
{
    switch (mode) {
    case WP4_BENIGN: return "benign";
    case WP4_ILLEGAL: return "illegal";
    case WP4_PRIVILEGED: return "privileged";
    }
    return "invalid";
}

/* This grammar is deliberately exact: a stale/concatenated receipt or a text
 * conversion must not silently select a cause. Freshness itself belongs to the
 * caller's nonce/medium custody; lexical validity cannot prove freshness. */
static int wp4_parse_input(const char *text, size_t length, struct WP4Input *out)
{
    static const char prefix[] = "WP4INPUTv1 nonce=";
    static const char separator[] = " mode=";
    struct WP4Input parsed;
    size_t i, offset = sizeof prefix - 1;
    uint32_t high = 0, low = 0;
    if (!text || !out || length > WP4_INPUT_LIMIT ||
        length < offset + 16 + sizeof separator || memchr(text, 0, length) ||
        memcmp(text, prefix, offset)) return 0;
    for (i = 0; i < 16; ++i) {
        unsigned char c = (unsigned char)text[offset + i];
        uint32_t digit;
        if (c >= '0' && c <= '9') digit = c - '0';
        else if (c >= 'a' && c <= 'f') digit = c - 'a' + 10;
        else return 0;
        if (i < 8) high = (high << 4) | digit;
        else low = (low << 4) | digit;
    }
    if (!(high | low)) return 0;
    memcpy(parsed.nonce, text + offset, 16);
    parsed.nonce[16] = 0;
    offset += 16;
    if (memcmp(text + offset, separator, sizeof separator - 1)) return 0;
    offset += sizeof separator - 1;
    for (i = WP4_BENIGN; i <= WP4_PRIVILEGED; ++i) {
        const char *name = wp4_mode_name((enum WP4Mode)i);
        size_t n = strlen(name);
        if (length == offset + n + 1 && !memcmp(text + offset, name, n) &&
            text[length - 1] == '\r') {
            parsed.high = high;
            parsed.low = low;
            parsed.mode = (enum WP4Mode)i;
            *out = parsed;
            return 1;
        }
    }
    return 0;
}
#endif
