#include "screen.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <string.h>

static void sendString(Screen *s, const char *p)
{
    while (*p) feed(s, *p++);
}

int main(void)
{
    Screen s;
    clearScreen(&s);
    sendString(&s, "\033[3");
    sendString(&s, "4mlinux ~\033[0m $ ls /us\b\busr/\033[K");
    assert(!memcmp(s.text[0], "linux ~ $ ls /usr/", 18));
    assert(s.ink[0][0] == 4 && s.ink[0][6] == 4 && s.ink[0][7] == 0);
    sendString(&s, "\033[24;80H\033[1;32mab\033[39mc");
    assert(s.ink[22][79] == 2 && s.ink[23][0] == 2 && !s.ink[23][1]);
    sendString(&s, "\033[?2004h\033[38;5;1mX");
    assert(s.text[23][2] == 'X' && !s.ink[23][2]);
    sendString(&s, "\033[2K");
    assert(!s.ink[23][0] && s.ink[22][79] == 2);
    sendString(&s, "\033[2J");
    assert(!s.ink[22][79]);
    clearScreen(&s);
    sendString(&s, "\0337progress\0338\033[0K~ # \033[6n");
    assert(s.x == 4 && !memcmp(s.text[0], "~ #     ", 8));
    sendString(&s, "\033]52;c;abcdef\033\\x\bY\r\nHello\033[2D!");
    assert(s.text[0][4] == 'Y' && !memcmp(s.text[1], "Hel!o", 5));
    sendString(&s, "\033[999;999Hab");
    assert(s.text[22][79] == 'a' && s.text[23][0] == 'b');
    sendString(&s, "\033[9999999999999999C\033[1;2;3Hz");
    assert(s.text[23][1] == 'z');
}
