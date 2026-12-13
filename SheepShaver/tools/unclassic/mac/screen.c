#include "screen.h"
#include <string.h>

/* Small ASCII serial console for the Linux PTY. Escape sequences are allowed to
 * cross arbitrary bridge reads. Never feed their contents back as input. */
enum { ttyNormal, escape, csi, discardCSI, discardString, stringEscape };

void clearScreen(Screen *s)
{
    memset(s, 0, sizeof *s);
    memset(s->text, ' ', sizeof s->text);
}

static int clamp(int value, int limit)
{
    if (value < 0) return 0;
    return value < limit ? value : limit - 1;
}

static void down(Screen *s)
{
    if (++s->y == rows) {
        memmove(s->text, s->text + 1, (rows - 1) * cols);
        memmove(s->ink, s->ink + 1, (rows - 1) * cols);
        memset(s->ink[rows - 1], 0, cols);
        memset(s->text[--s->y], ' ', cols);
    }
    s->wrap = 0;
}

static void blank(Screen *s, int row, int start, int count)
{
    /* Stale colour runs on erased rows would still trigger a QuickDraw
     * colour change and draw call per run on every repaint. */
    memset(s->text[row] + start, ' ', count);
    memset(s->ink[row] + start, 0, count);
}

static void command(Screen *s, unsigned char c)
{
    int a = s->args[0], n = a ? a : 1;
    switch (c) {
    case 'm':
        /* Readline prompts need only foreground colours. Unsupported
         * attributes never grant control of native menus or keyboard. */
        for (int i = 0; i <= s->arg; ++i) {
            int attr = s->args[i];
            if (attr == 0 || attr == 39) s->foreground = 0;
            if (attr >= 30 && attr <= 37) s->foreground = attr - 30;
        }
        return;
    case 'A': s->y = clamp(s->y - n, rows); break;
    case 'B': s->y = clamp(s->y + n, rows); break;
    case 'C': s->x = clamp(s->x + n, cols); break;
    case 'D': s->x = clamp(s->x - n, cols); break;
    case 'G': s->x = clamp(n - 1, cols); break;
    case 'f':
    case 'H':
        s->x = clamp(s->args[1] - 1, cols);
        s->y = clamp(n - 1, rows);
        break;
    case 'J':
        if (a == 2) {
            for (int i = 0; i < rows; ++i) blank(s, i, 0, cols);
        }
        if (!a) {
            blank(s, s->y, s->x, cols - s->x);
            for (int i = s->y + 1; i < rows; ++i) blank(s, i, 0, cols);
        }
        break;
    case 'K':
        if (a == 0) blank(s, s->y, s->x, cols - s->x);
        if (a == 1) blank(s, s->y, 0, s->x + 1);
        if (a == 2) blank(s, s->y, 0, cols);
        break;
    default: return;
    }
    s->wrap = 0;
}

void feed(Screen *s, unsigned char c)
{
    if (s->state == discardString || s->state == stringEscape) {
        if (c == 7 || (s->state == stringEscape && c == '\\')) s->state = ttyNormal;
        else s->state = c == 27 ? stringEscape : discardString;
        return;
    }
    if (c == 27) { s->state = escape; return; }
    if (s->state == escape) {
        s->state = ttyNormal;
        switch (c) {
        case '[':
            s->arg = s->args[0] = s->args[1] = 0;
            s->state = csi;
            break;
        case ']': case 'P': case '^': case '_': s->state = discardString; break;
        case '7': s->savedX = s->x; s->savedY = s->y; break;
        case '8': s->x = s->savedX; s->y = s->savedY; s->wrap = 0; break;
        }
        return;
    }
    if (s->state == csi || s->state == discardCSI) {
        if (c >= 64 && c <= 126) {
            if (s->state == csi) command(s, c);
            s->state = ttyNormal;
        } else if (c == ';' && !s->arg) s->arg = 1;
        else if (c >= '0' && c <= '9' && s->args[s->arg] < 1000)
            s->args[s->arg] = 10 * s->args[s->arg] + c - '0';
        else s->state = discardCSI;
        return;
    }
    switch (c) {
    case '\r': s->x = s->wrap = 0; break;
    case '\n': down(s); break;
    case '\b': s->x = clamp(s->x - 1, cols); s->wrap = 0; break;
    case '\t': s->x = clamp((s->x + 8) & ~7, cols); s->wrap = 0; break;
    default:
        if (c < 32 || c > 126) break;
        if (s->wrap) { down(s); s->x = 0; }
        s->ink[s->y][s->x] = s->foreground;
        s->text[s->y][s->x] = c;
        if (s->x == cols - 1) s->wrap = 1;
        else ++s->x;
    }
}
