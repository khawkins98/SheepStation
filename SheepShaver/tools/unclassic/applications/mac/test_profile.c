#ifdef NDEBUG
#error "Profile tests require assertions"
#endif
#include "profile.h"
#include "editor_keys.h"
#include <assert.h>
#include "input_poll.h"

static void testInputPoll(void)
{
    InputPoll poll = {0};
    assert(!pollForInput(&poll, 0));
    startInputPoll(&poll, "UW ACK 1 0\n", 0);
    startInputPoll(&poll, "UW GET 0 0\n", 0);
    assert(!pollForInput(&poll, 0));

    startInputPoll(&poll, "UW KEY z 0\n", UINT32_MAX);
    assert(pollForInput(&poll, UINT32_MAX));
    assert(pollForInput(&poll, 1));
    startInputPoll(&poll, "UW KEY z 0\n", 1);
    assert(!pollForInput(&poll, 2));
    assert(!pollForInput(&poll, 3));

    // Even a frozen tick counter cannot keep an idle client polling.
    startInputPoll(&poll, "UW CLICK 42 13\n", 9);
    for (unsigned i = 0; i < inputPollPasses; ++i) {
        startInputPoll(&poll, "UW KEY z 0\n", 9);
        assert(pollForInput(&poll, 9));
    }
    startInputPoll(&poll, "UW KEY z 0\n", 9);
    assert(!pollForInput(&poll, 9));
    assert(!pollForInput(&poll, 9));
}

int main(void)
{
    testInputPoll();
    const uint32_t signatures[] = {
        0x55635762, 0x55634361, 0x55634d70, 0x55634177,
        0x5563476e, 0x55635269, 0x55635772, 0x55633230
    };
    const char *records[] = {
        "1WUcWb", "1CUcCa", "1MUcMp", "1AUcAw",
        "1GUcGn", "1RUcRi", "1LUcWr", "1PUc20"
    };
    for (unsigned i = 0; i < 8; i++) {
        const AppProfile *p = matchProfile(signatures[i], records[i], 6);
        assert(p && p->record[1] == "WCMAGRLP"[i]);
        assert(strlen(p->name) + strlen(" - UnClassic") <= 31);
        for (unsigned j = 0; j < 8; j++) {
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
