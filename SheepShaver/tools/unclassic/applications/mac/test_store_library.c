#ifdef NDEBUG
#error "The catalogue fixture requires active assertions"
#endif
#include <assert.h>
#include <stdio.h>
#include "store_library.h"
#include "profile.h"

static Library lib;

static void testDocuments(FILE *slots)
{
    static const uint8_t fixture[] = {
        'U','C','L','1',0,0,0,6,
        7,1,0,1,1,4, 'a','b','i','w','o','r','d','1',
        7,1,0,2,1,1, 'f','i','r','e','f','o','x','1',
        10,1,0,6,1,2, 'g','a','l','c','u','l','a','t','o','r','1',
        8,1,0,1,1,5, 'g','n','u','m','e','r','i','c','1',
        8,1,0,6,1,3, 'm','o','u','s','e','p','a','d','1',
        9,1,0,3,1,6, 'r','i','s','t','r','e','t','t','o','1'
    };
    static const uint8_t expanded[] = {
        'U','C','L','1',0,0,0,8,
        7,1,0,1,1,4, 'a','b','i','w','o','r','d','1',
        7,1,0,2,1,1, 'f','i','r','e','f','o','x','1',
        10,1,0,6,1,2, 'g','a','l','c','u','l','a','t','o','r','1',
        10,1,0,7,1,8, 'g','n','o','m','e','-','2','0','4','8','1',
        8,1,0,1,1,5, 'g','n','u','m','e','r','i','c','1',
        18,1,0,1,1,7, 'l','i','b','r','e','o','f','f','i','c','e','-','w','r','i','t','e','r','1',
        8,1,0,6,1,3, 'm','o','u','s','e','p','a','d','1',
        9,1,0,3,1,6, 'r','i','s','t','r','e','t','t','o','1'
    };
    assert(!enableDocuments(&lib, "MAGR", 4)); // Only abiword in the previous fixture.
    assert(parseLibrary(&lib, fixture, sizeof fixture));
    assert(!enableDocuments(&lib, "MAG", 3));
    assert(!enableDocuments(&lib, "MAGR", 5));
    assert(!enableDocuments(&lib, "MAGRLP", 6));
    assert(!enableDocuments(&lib, "MAGG", 4));
    assert(!enableDocuments(&lib, "AMGR", 4));
    assert(!enableDocuments(&lib, NULL, 4));
    assert(!lib.documents);
    filterLibrary(&lib, -1, NULL, 0);
    assert(lib.results == 6);
    assert(enableDocuments(&lib, "MAGR", 4) && lib.documents == 1);
    assert(lib.count == 6 && lib.prepared == 4);
    assert(shortcutRow(0) == -1 && shortcutRow(10) == -1);
    assert(!runningShortcut(7, 3, lib.documents) && !runningShortcut(8, 3, lib.documents));
    assert(shortcutRow(1) == 0 && shortcutRow(2) == 1 && shortcutRow(terminalAction) == 2);
    for (int id = 3; id <= 6; id++) assert(shortcutRow(id) == id);

    // Check expanded MAGRLP contract and all 8 entries in slots.txt.
    assert(parseLibrary(&lib, expanded, sizeof expanded));
    assert(!enableDocuments(&lib, "MAGR", 4));
    assert(!enableDocuments(&lib, "MAGRL", 5));
    assert(enableDocuments(&lib, "MAGRLP", 6) && lib.documents == 2);
    assert(lib.count == 8 && lib.prepared == 6);
    for (int id = 3; id <= 8; id++) assert(shortcutRow(id) == id);
    char names[appCount][32] = { [2] = "Terminal" };
    for (unsigned i = 0; i < 8; i++) {
        char record[7] = {0}, package[32];
        unsigned action;
        int row = i < 2 ? i : i + 1;
        assert(fscanf(slots, "%6s%u%31s%31s", record, &action, names[row], package) == 4);
        assert(action == i + 1 && shortcutRow(action) == row);
        assert(!strcmp(actionNames[action], package));
        uint32_t creator = 0;
        for (int j = 2; j < 6; j++) creator = (creator << 8) | (unsigned char)record[j];
        const AppProfile *profile = matchProfile(creator, record, strlen(record));
        assert(profile && !strcmp(profile->name, names[row]));
    }
    for (int category = -1; category <= 0; category++) {
        filterLibrary(&lib, category, NULL, 0);
        assert(lib.results == appCount);
        for (int i = 0; i < appCount; i++) {
            filterLibrary(&lib, category, (const uint8_t *)names[i], strlen(names[i]));
            assert(lib.results == 1);
            const uint8_t *row = lib.rows[lib.matches[lib.selection]];
            assert(shortcutRow(row[5]) == i);
        }
        filterLibrary(&lib, category, (const uint8_t *)"galculator", 10);
        assert(lib.results == 1 && shortcutRow(lib.rows[lib.matches[0]][5]) == 1);
        filterLibrary(&lib, category, (const uint8_t *)"Writer", 6);
        assert(lib.results == 1 && shortcutRow(lib.rows[lib.matches[0]][5]) == 7);
    }
    filterLibrary(&lib, preparedOnly, NULL, 0);
    assert(lib.results == 6);
    for (int i = 0; i < lib.results; i++) {
        int row = shortcutRow(lib.rows[lib.matches[i]][5]);
        assert(row >= 3 && row <= 8);
    }
    assert(parseLibrary(&lib, fixture, sizeof fixture) && !lib.documents);
    filterLibrary(&lib, -1, (const uint8_t *)"terminal", 8);
    assert(!lib.results);
}

static void testOpening(void)
{
    for (int mask = -1; mask <= 3; mask++) {
        assert(!runningShortcut(-1, mask, 2));
        assert(!runningShortcut(appCount, mask, 2));
        for (int row = 0; row < appCount; row++) {
            int active = row >= 2 || (mask >= 0 && (mask & (1 << row)));
            assert(!!runningShortcut(row, mask, 2) == active);
            assert(!!runningShortcut(row, mask, 1) == (row < 7 && active));
            assert(!!runningShortcut(row, mask, 0) == (row < 3 && active));
        }
    }
    AppClick a = {installedView, 2, 26, 98, UINT32_MAX - 2};
    AppClick b = {installedView, 2, 30, 94, 1};
    assert(clickPair(a, b, 4));
    assert(!clickPair(a, b, 3));
    b.x++;
    assert(!clickPair(a, b, 4));
    b = a;
    b.view = browseView;
    assert(!clickPair(a, b, 4));
    b = a;
    b.row = 0;
    assert(!clickPair(a, b, 4));
    a.row = b.row = -1;
    assert(!clickPair(a, b, 4));
    lib.selection = -1;
    assert(resultAt(&lib, 0) < 0);
    lib.results = pageRows + 2;
    lib.selection = pageRows;
    assert(resultAt(&lib, 1) == pageRows + 1);
    assert(resultAt(&lib, 2) < 0);
    assert(resultAt(&lib, -1) < 0);
    assert(resultAt(&lib, pageRows) < 0);
    memset(&lib, 0, sizeof lib);
}

static void testChangeClicks(void)
{
    AppClick none = { .row = -1 };
    AppClick first = {featuredView, 0, 360, 132, 100};
    AppClick second = {featuredView, 0, 361, 131, 112};
    assert(acceptChangeClick(none, first, 20, 0, 0));
    // Fast acknowledgement (now Undo) and slow acknowledgement (busy).
    assert(!acceptChangeClick(first, second, 20, 0, 0));
    assert(!acceptChangeClick(first, second, 20, 1, 0));
    assert(acceptChangeClick(none, second, 20, 0, 0)); // intervening gesture
    second.row = 1;
    assert(acceptChangeClick(first, second, 20, 0, 0));
    second.row = 0;
    second.when = 121;
    assert(acceptChangeClick(first, second, 20, 0, 0)); // deliberate Undo
    assert(!acceptChangeClick(first, second, 20, 1, 0));
    assert(!acceptChangeClick(first, second, 20, 0, 1));
}

int main(int argc, char **argv)
{
    testOpening();
    testChangeClicks();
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
    assert(!strcmp(appState(0, -1, 0, 0, 0), "Checking..."));
    assert(!strcmp(appState(0, -1, 0, 1, 0), "Unavailable"));
    assert(!strcmp(appState(0, 1, 2, 0, 0), "Remove next session"));
    assert(!strcmp(appState(1, 1, 2, 0, 0), "Install next session"));
    assert(!strcmp(appState(0, 1, 2, 1, 0), "Installed"));
    assert(!strcmp(appState(1, 1, 2, 1, 0), "Available"));
    assert(!strcmp(appState(0, 1, 2, 0, 1), "Remove next start"));
    assert(!strcmp(appState(1, 1, 2, 0, 1), "Install next start"));
    assert(!strcmp(appState(0, 1, 2, 1, 1), "Installed"));
    assert(!strcmp(appState(1, 1, 2, 1, 1), "Available"));
    assert(!nextStart(-1, 2) && !nextStart(1, 4));
    for (int current = 0; current < 4; ++current) {
        for (int saved = 0; saved < 4; ++saved) {
            const char *summary = nextStart(current, saved);
            assert((summary != NULL) == (current != saved));
            if (!summary) continue;
            assert((strstr(summary, "Firefox") != NULL) == pendingChange(0, current, saved, 0));
            assert((strstr(summary, "Calculator") != NULL) == pendingChange(1, current, saved, 0));
            assert((strstr(summary, "adds") != NULL) == !!(saved & ~current));
            assert((strstr(summary, "removes") != NULL) == !!(current & ~saved));
        }
    }
    assert(!strcmp(nextStart(1, 2), "Next start adds Calculator and removes Firefox."));
    assert(!strcmp(nextStart(2, 1), "Next start adds Firefox and removes Calculator."));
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

    assert(argc == 2);
    FILE *slots = fopen(argv[1], "r");
    assert(slots);
    testDocuments(slots);
    fclose(slots);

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
