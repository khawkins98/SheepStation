/* cc -std=c11 -Wall -Werror test_calc.c calc_protocol.c -o /tmp/test_calc */
#include "calc_protocol.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <string.h>

static Calculator calc;
static char reply[replyLimit + 2];

static size_t frame(const char *prefix)
{
    size_t n = strlen(prefix);
    memcpy(reply, prefix, n);
    memset(reply + n, 'a', pixelBytes * 2);
    reply[n + pixelBytes * 2] = '\n';
    return n + pixelBytes * 2 + 1;
}

static int readFrame(const char *prefix)
{
    size_t n = frame(prefix);
    calc.used = 0;
    calc.sent = strlen(calc.commands[calc.head]);
    return receiveReply(&calc, reply, n);
}

int main(void)
{
    assert(!strcmp(calcKey('2'), "2") && !strcmp(calcKey(3), "enter"));
    assert(!strcmp(calcKey(127), "backspace") && !calcKey('q'));
    size_t n = frame("UW 1 ");
    assert(receiveReply(&calc, reply, n) == -1);
    assert(addCommand(&calc, "UW GET 0 0\n"));
    assert(receiveReply(&calc, reply, n) == -1);
    calc.sent = strlen(calc.commands[calc.head]);
    for (int i = 1; i < maxCommands; ++i) assert(addCommand(&calc, "UW KEY 1 0\n"));
    assert(!addCommand(&calc, "UW KEY 2 0\n"));
    size_t pos = 0;
    while (n - pos > 12) {
        assert(receiveReply(&calc, reply + pos, 12) == 0);
        pos += 12;
    }
    assert(receiveReply(&calc, reply + pos, n - pos) == 1);
    assert(calc.revision == 1 && calc.pixels[pixelBytes-1] == 0xaa);
    assert(addCommand(&calc, "UW KEY 3 0\n"));
    assert(!strcmp(calc.commands[0], "UW KEY 3 0\n"));
    assert(readFrame("UW 1 ") == -1);
    assert(readFrame("UW 0 ") == -1);
    assert(readFrame("UW 01 ") == -1);
    assert(readFrame("UW 4294967296 ") == -1);
    assert(readFrame("UW 42949672950 ") == -1);
    assert(readFrame("UC 2 ") == -1);
    assert(readFrame("UW -1 ") == -1);
    calc.used = 0;
    n = frame("UW 2 ");
    assert(receiveReply(&calc, reply, n+1) == -1);
    calc.used = 0;
    reply[5] = 'f';
    reply[n-2] = 'G';
    assert(receiveReply(&calc, reply, n) == -1);
    assert(calc.revision == 1 && calc.pixels[0] == 0xaa);
    assert(readFrame("UW 4294967295 ") == 1);
    assert(calc.revision == UINT32_MAX);
}
