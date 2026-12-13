#ifdef NDEBUG
#error "The catalogue fixture requires active assertions"
#endif
#include <assert.h>
#include <stdio.h>
#include "store_library.h"

static Library lib;

int main(void)
{
    static const uint8_t fixture[] = {
        'U','C','L','1',0,0,0,3,
        7,1,1,1,1,4, 'a','b','i','w','o','r','d','1','X',
        3,1,0,0,0,0, 'd','e','v','2',
        4,1,0,5,1,0, 'w','o','r','d','3'
    };
    for (size_t i = 0; i < sizeof fixture; i++) assert(!parseLibrary(&lib, fixture, i));
    for (size_t i = 0; i < 14; i++) {
        uint8_t bad[sizeof fixture];
        memcpy(bad, fixture, sizeof bad);
        bad[i] = 255;
        assert(!parseLibrary(&lib, bad, sizeof bad));
    }
    uint8_t bad[sizeof fixture];
    memcpy(bad, fixture, sizeof bad);
    bad[13] = 3;
    assert(!parseLibrary(&lib, bad, sizeof bad));
    bad[13] = 0;
    bad[14] = 'z';
    assert(!parseLibrary(&lib, bad, sizeof bad));
    bad[14] = '\r';
    assert(!parseLibrary(&lib, bad, sizeof bad));
    assert(!lib.count);
    assert(parseLibrary(&lib, fixture, sizeof fixture));
    assert(lib.prepared == 1);
    assert(!strcmp(appState(0, -1, 0, 0), "Checking..."));
    assert(!strcmp(appState(0, -1, 0, 1), "Unavailable"));
    assert(!strcmp(appState(0, 1, 2, 0), "Remove next session"));
    assert(!strcmp(appState(1, 1, 2, 0), "Install next session"));
    assert(!strcmp(appState(0, 1, 2, 1), "Installed"));
    assert(!strcmp(appState(1, 1, 2, 1), "Available"));
    filterLibrary(&lib, -1, NULL, 0);
    assert(lib.results == 3 && !lib.selection);
    assert(categoryItems[1] == 0 && categoryItems[2] == preparedOnly);
    for (int i = 1; i <= 7; i++) assert(categoryItems[i+2] == i);
    filterLibrary(&lib, preparedOnly, NULL, 0);
    assert(lib.results == 1 && lib.matches[0] == 0);
    filterLibrary(&lib, preparedOnly, (const uint8_t*)"dev", 3);
    assert(!lib.results);
    filterLibrary(&lib, 0, NULL, 0);
    assert(lib.results == 2 && lib.matches[1] == 2);
    filterLibrary(&lib, 1, (const uint8_t*)"Abi", 3);
    assert(lib.results == 1 && lib.matches[0] == 0);
    filterLibrary(&lib, 0, (const uint8_t*)"WORD", 4);
    assert(lib.results == 2 && lib.selection == 1);
    moveSelection(&lib, -pageRows);
    assert(lib.selection == 0);
    moveSelection(&lib, pageRows);
    assert(lib.selection == 1);
    filterLibrary(&lib, 2, NULL, 0);
    moveSelection(&lib, 1);
    assert(!lib.results && lib.selection == -1);
    assert(trialReply('A', "AA") == 3 && trialReply('G', "EE") == 7);
    assert(trialReply('F', "FF") == 0 && trialReply('G', "FF") == 0);
    assert(trialReply('A', "BB") < 0 && trialReply('G', "AB") < 0);
    assert(trialReply('?', "AA") < 0 && trialReply('A', "11") < 0);

    // Check bounds and paging at the maximum catalogue size.
    static uint8_t data[8 + 12 * libraryLimit + 1] = {'U','C','L','1',0,0,0xea,0x60};
    for (int i = 0; i < libraryLimit; i++) {
        uint8_t *p = data + 8 + 12 * i;
        p[0] = 5; p[1] = 1;
        snprintf((char *)p + 6, 6, "%05d", i);
        p[11] = 'v';
    }
    assert(!parseLibrary(&lib, data, sizeof data));
    assert(parseLibrary(&lib, data, sizeof data - 1));
    filterLibrary(&lib, -1, NULL, 0);
    assert(!lib.prepared);
    assert(lib.results == libraryLimit && lib.matches[libraryLimit-1] == libraryLimit - 1);
    filterLibrary(&lib, -1, (const uint8_t*)"59999", 5);
    assert(lib.results == 1 && lib.matches[0] == libraryLimit - 1);
    return 0;
}
