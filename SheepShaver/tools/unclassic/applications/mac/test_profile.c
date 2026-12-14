#ifdef NDEBUG
#error "Profile tests require assertions"
#endif
#include "profile.h"
#include "editor_keys.h"
#include <assert.h>

int main(void)
{
    const uint32_t signatures[] = {
        0x55635762, 0x55634361, 0x55634d70, 0x55634177, 0x5563476e, 0x55635269
    };
    const char *records[] = {"1WUcWb", "1CUcCa", "1MUcMp", "1AUcAw", "1GUcGn", "1RUcRi"};
    for (unsigned i = 0; i < 6; i++) {
        const AppProfile *p = matchProfile(signatures[i], records[i], 6);
        assert(p && p->record[1] == "WCMAGR"[i]);
        assert(strlen(p->name) + strlen(" - UnClassic") <= 31);
        for (unsigned j = 0; j < 6; j++) {
            if (i == j) continue;
            assert(!matchProfile(signatures[j], records[i], 6));
            char mixed[6];
            memcpy(mixed, records[i], 6);
            mixed[1] = records[j][1];
            assert(!matchProfile(signatures[i], mixed, 6));
        }
    }
    assert(!matchProfile(signatures[0], "2WUcWb", 6));
    assert(!matchProfile(signatures[0], "1WUcWb", 7));
    assert(!matchProfile(signatures[0], "1W", 2));
    assert(!matchProfile(signatures[0], NULL, 6));
    assert(!matchProfile(0, "1WUcWb", 6));
    char literal[2];
    for (int c = '!'; c <= '~'; ++c) {
        const char *s = editorKey(c, 0, 1, literal);
        assert(s);
        if (c == '.') assert(!strcmp(s, "period"));
        else if (c == '-') assert(!strcmp(s, "minus"));
        else assert(s[0] == c && !s[1]);
        for (unsigned bit = 1; bit <= 0x8000; bit *= 2)
            if (bit & 0xd900) assert(!editorKey(c, bit, 1, literal));
    }
    assert(!editorKey('+', 0, 0, literal));
    assert(!strcmp(editorKey('Z', 0x200, 0, literal), "Z"));
    assert(!strcmp(editorKey(3, 0, 1, literal), "enter"));
    assert(!editorKey(3, 0x1000, 1, literal));
    return 0;
}
