/* cc -std=c11 -Wall -Werror test_frame.c frame.c -o /tmp/test_frame */
#include "frame.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <string.h>

int main(void)
{
    Frame f = {0};
    char line[8213];
    memset(line, 'a', sizeof line);
    memcpy(line, "UC 1 1 0 1 ", 11);
    for (size_t i = 0; i < 8203; ++i) assert(!decode(&f, 1, line, i));
    assert(!decode(&f, 2, line, 8203));
    assert(!decode(&f, 1, line, 8204));
    assert(decode(&f, 1, line, 8203));
    assert(f.pixels[4095] == 0xaa && f.revision == 1 && !f.undo && f.inverted);
    assert(decode(&f, 1, line, 8203));
    line[16] = 'f';
    assert(!decode(&f, 1, line, 8203));
    memcpy(line, "UC 1 4294967296 1 0 ", 20);
    assert(!decode(&f, 1, line, 8212));
    line[14] = '5';
    line[8211] = 0;
    assert(!decode(&f, 1, line, 8212));
    assert(f.revision == 1 && f.inverted);
    line[8211] = 'f';
    assert(decode(&f, 1, line, 8212));
    assert(f.revision == UINT32_MAX && f.pixels[4095] == 0xaf);
}
