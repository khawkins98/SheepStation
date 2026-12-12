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
    sendString(&s, "\0337progress\0338\033[0K~ # \033[6n");
    assert(s.x == 4 && !memcmp(s.text[0], "~ #     ", 8));
    sendString(&s, "\033]52;c;abcdef\033\\x\bY\r\nHello\033[2D!");
    assert(s.text[0][4] == 'Y' && !memcmp(s.text[1], "Hel!o", 5));
    sendString(&s, "\033[999;999Hab");
    assert(s.text[22][79] == 'a' && s.text[23][0] == 'b');
    sendString(&s, "\033[9999999999999999C\033[1;2;3Hz");
    assert(s.text[23][1] == 'z');
}
