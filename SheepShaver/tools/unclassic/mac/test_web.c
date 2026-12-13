#include "web_keys.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <string.h>

int main(void)
{
    static const char *const names[] = {
        "space","backspace","enter","escape","tab","period","minus",
        "up","down","left","right","pageup","pagedown","home"
    };
    for (unsigned i = 0; i < 256; ++i) {
        assert(!webKey(i, 0x1000) && !webKey(i, 0x100) && !webKey(i, 0x800));
        const char *s = webKey(i, 0);
        if (!s) continue;
        if (!s[1]) {
            assert((s[0] >= 'a' && s[0] <= 'z') || (s[0] >= '0' && s[0] <= '9'));
        } else {
            int ok = 0;
            for (size_t j = 0; j < sizeof names / sizeof *names; ++j)
                if (!strcmp(s, names[j])) ok = 1;
            assert(ok);
        }
    }
    assert(!webKey('/', 0) && !webKey('\n', 0));
    assert(!strcmp(webKey('X', 0x200), "x"));
    assert(!strcmp(webKey('3', 0), "3"));
    assert(!strcmp(webKey(11, 0), "pageup") && !strcmp(webKey(12, 0), "pagedown"));
    assert(!strcmp(webKey(28, 0), "left") && !strcmp(webKey(31, 0), "down"));
    assert(!strcmp(webKey(3, 0), "enter"));
}
