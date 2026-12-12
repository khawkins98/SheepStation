/* cc -std=c11 -Wall -Werror test_frame.c frame.c -o /tmp/test_frame */
#include "frame.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdio.h>
#include <string.h>

static size_t reply(char *line, const char *rev, const char *menu)
{
    size_t n = snprintf(line, maxReply, "UC 1 %s 0 1 %s ", rev, menu);
    assert(n + 8192 <= maxReply);
    memset(line + n, 'a', 8192);
    return n + 8192;
}

int main(void)
{
    Frame f = {0};
    char line[maxReply + 1];
    size_t n = reply(line, "1", "RESET:Clear|STEP:Advance 2|INVERT:Invert");
    for (size_t i = 0; i < n; ++i) assert(!decode(&f, 1, line, i));
    assert(!decode(&f, 2, line, n));
    assert(!decode(&f, 1, line, n+1));
    assert(decode(&f, 1, line, n));
    assert(f.pixels[4095] == 0xaa && f.revision == 1 && !f.undo && f.inverted);
    assert(f.count == 3 && !strcmp(f.entries[0].verb, "RESET"));
    assert(!strcmp(f.entries[1].label, "Advance 2"));
    assert(decode(&f, 1, line, n));
    line[n-1] = 'f';
    assert(!decode(&f, 1, line, n));
    n = reply(line, "1", "STEP:New");
    assert(!decode(&f, 1, line, n));
    const char *bad[] = {
        "", "RESET:", "STEP:lowercase", "STEP:1", "STEP: Space", "STEP:Next|",
        "STEP:One|STEP:Two", "RESET:One||STEP:Two", "INVERT:Two/S", "STEP:A;B",
        "UNDO:Test", "EXIT:Quit", "STEP:ABCDEFGHIJKLMNOPQRSTUVWXY", "RESET:A\nB"
    };
    for (size_t i = 0; i < sizeof bad / sizeof *bad; ++i) {
        n = reply(line, "2", bad[i]);
        assert(!decode(&f, 1, line, n));
    }
    n = reply(line, "4294967296", "STEP:A");
    assert(!decode(&f, 1, line, n));
    line[14] = '5';
    line[n-1] = 0;
    assert(!decode(&f, 1, line, n));
    assert(f.revision == 1 && f.inverted && f.count == 3);
    line[n-1] = 'f';
    assert(decode(&f, 1, line, n));
    assert(f.revision == UINT32_MAX && f.pixels[4095] == 0xaf && f.count == 1);
}
