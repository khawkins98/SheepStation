#include "screen.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static void feedStr(Screen *s, const char *str) {
    for (const unsigned char *p = (const unsigned char *)str; *p; ++p) {
        feed(s, *p);
    }
}

int main(void) {
    Screen s;
    clearScreen(&s);
    assert(s.x == 0 && s.y == 0 && s.wrap == 0 && s.foreground == 0);
    for (int r = 0; r < rows; ++r) {
        for (int c = 0; c < cols; ++c) {
            assert(s.text[r][c] == ' ');
            assert(s.ink[r][c] == 0);
        }
    }

    /* Basic printable characters, wrap at column 80, scroll past row 24. */
    for (int i = 0; i < cols; ++i) feed(&s, 'A');
    assert(s.x == cols - 1 && s.y == 0 && s.wrap == 1);
    feed(&s, 'B');
    assert(s.x == 1 && s.y == 1 && s.wrap == 0);
    assert(s.text[0][cols - 1] == 'A');
    assert(s.text[1][0] == 'B');

    clearScreen(&s);
    for (int r = 0; r < rows + 2; ++r) {
        feed(&s, (unsigned char)('0' + (r % 10)));
        if (r < rows + 1) feedStr(&s, "\r\n");
    }
    assert(s.y == rows - 1);
    assert(s.text[0][0] == '2');
    assert(s.text[rows - 1][0] == (char)('0' + ((rows + 1) % 10)));

    /* Carriage return, backspace, tab, and control filtering. */
    clearScreen(&s);
    feedStr(&s, "abcd\rxy\b\tz");
    assert(s.text[0][0] == 'x' && s.text[0][1] == 'y' && s.text[0][2] == 'c');
    assert(s.x == 9 && s.text[0][8] == 'z');
    feed(&s, 0x7f);
    assert(s.x == 9);

    /* CSI cursor motion (A/B/C/D/G/H/f) and clamping. */
    clearScreen(&s);
    feedStr(&s, "\x1b[5;10H");
    assert(s.y == 4 && s.x == 9);
    feedStr(&s, "\x1b[2A\x1b[3B\x1b[4C\x1b[2D");
    assert(s.y == 5 && s.x == 11);
    feedStr(&s, "\x1b[999;999f");
    assert(s.y == rows - 1 && s.x == cols - 1);
    feedStr(&s, "\x1b[3G");
    assert(s.x == 2);

    /* SGR foreground colors and erase operations clear ink too. */
    clearScreen(&s);
    feedStr(&s, "\x1b[32mHI\x1b[0m!");
    assert(s.ink[0][0] == 2 && s.ink[0][1] == 2 && s.ink[0][2] == 0);
    assert(s.text[0][0] == 'H' && s.text[0][1] == 'I' && s.text[0][2] == '!');
    feedStr(&s, "\x1b[1;2H\x1b[0K");
    assert(s.text[0][0] == 'H' && s.ink[0][0] == 2);
    assert(s.text[0][1] == ' ' && s.ink[0][1] == 0);
    assert(s.text[0][2] == ' ' && s.ink[0][2] == 0);

    feedStr(&s, "\x1b[1;5H\x1b[34mX\x1b[1;3H\x1b[1K");
    assert(s.text[0][0] == ' ' && s.ink[0][0] == 0);
    assert(s.text[0][4] == 'X' && s.ink[0][4] == 4);
    feedStr(&s, "\x1b[2K");
    assert(s.text[0][4] == ' ' && s.ink[0][4] == 0);

    feedStr(&s, "\x1b[2;1HROW2\x1b[3;1HROW3\x1b[2;2H\x1b[0J");
    assert(s.text[1][0] == 'R' && s.text[1][1] == ' ' && s.text[2][0] == ' ');
    feedStr(&s, "\x1b[31mZ\x1b[2J");
    assert(s.text[2][0] == ' ' && s.ink[2][0] == 0);

    /* ESC 7/8 cursor save/restore, OSC/DCS discard, malformed CSI discard. */
    clearScreen(&s);
    feedStr(&s, "\x1b[4;7H\x1b" "7\x1b[1;1H\x1b" "8");
    assert(s.y == 3 && s.x == 6);
    feedStr(&s, "\x1b]0;Window Title\x07OK");
    assert(s.text[3][6] == 'O' && s.text[3][7] == 'K');
    feedStr(&s, "\x1bPignored;dcs\x1b\\!");
    assert(s.text[3][8] == '!');
    feedStr(&s, "\x1b[12;34?5Z!");
    assert(s.text[3][9] == '!');

    puts("test_screen OK");
    return 0;
}
