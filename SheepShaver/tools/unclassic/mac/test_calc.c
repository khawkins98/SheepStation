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

static int delta(const char *msg)
{
    calc.used = 0;
    calc.sent = strlen(calc.commands[calc.head]);
    return receiveReply(&calc, msg, strlen(msg));
}

static void testDelta(void)
{
    assert(delta("UD 1 -\n") == -1);
    assert(delta("UD 3 -\n") == -1);
    assert(delta("UD 02 -\n") == -1);
    assert(delta("UD 2 --\n") == -1);
    assert(delta("UD 2 \n") == -1);
    assert(delta("UD 2 000f\n") == -1);
    strcpy(calc.commands[calc.head], "UW GET 0 0\n");
    assert(delta("UD 2 -\n") == -1);
    strcpy(calc.commands[calc.head], "UW KEY 1 0\n");
    assert(delta("UD 2 -\n") == 1);
    assert(calc.revision == 2 && calc.pixels[0] == 0xaa);

    memcpy(reply, "UD 3 001", 8);
    memset(reply + 8, 'b', 128);
    char *last = reply + 5 + 131;
    memset(last + 3, 'c', 128);
    last[131] = '\n';
    last[132] = 0;
    const char *invalid[] = {"001", "000", "180", "17F", "g00"};
    for (size_t i = 0; i < sizeof invalid / sizeof *invalid; ++i) {
        memcpy(last, invalid[i], 3);
        assert(delta(reply) == -1);
        assert(calc.revision == 2 && calc.pixels[64] == 0xaa);
    }
    memcpy(last, "17f", 3);
    last[130] = 'Z';
    assert(delta(reply) == -1);
    assert(calc.pixels[64] == 0xaa && calc.pixels[pixelBytes-1] == 0xaa);
    last[130] = 'c';
    calc.used = 0;
    assert(receiveReply(&calc, reply, 137) == 0);
    assert(calc.pixels[64] == 0xaa);
    assert(receiveReply(&calc, reply + 137, 131) == 1);
    assert(calc.revision == 3 && calc.pixels[0] == 0xaa && calc.pixels[64] == 0xbb);
    assert(calc.pixels[128] == 0xaa && calc.pixels[pixelBytes-1] == 0xcc);

    static char large[5 + 376 * 131 + 2];
    const char *hex = "0123456789abcdef";
    memcpy(large, "UD 4 ", 5);
    for (int i = 0; i < 376; ++i) {
        char *row = large + 5 + i * 131;
        row[0] = hex[i >> 8];
        row[1] = hex[(i >> 4) & 15];
        row[2] = hex[i & 15];
        memset(row+3, 'e', 128);
    }
    large[5 + 376 * 131] = '\n';
    assert(delta(large) == -1);
    assert(calc.pixels[0] == 0xaa);
    large[5 + 375 * 131] = '\n';
    large[6 + 375 * 131] = 0;
    assert(delta(large) == 1);
    assert(calc.pixels[0] == 0xee && calc.pixels[375*64-1] == 0xee);
    assert(calc.pixels[375*64] == 0xaa && calc.revision == 4);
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
    assert(delta("UD 1 -\n") == -1);
    calc.used = 0;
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
    testDelta();
    assert(readFrame("UW 4294967295 ") == 1);
    assert(calc.revision == UINT32_MAX);
}
