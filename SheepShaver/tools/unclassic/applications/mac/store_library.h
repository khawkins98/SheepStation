#ifndef UNCLASSIC_STORE_LIBRARY_H
#define UNCLASSIC_STORE_LIBRARY_H

#include <stdint.h>
#include <string.h>

// The Classic app indexes the locked ULib resource directly. No package
// name, description, shell text or path crosses the selection channel.
enum { libraryLimit = 60000, libraryBytes = 6 * 1024 * 1024, pageRows = 8 };
enum { featuredView, browseView, installedView, packagesView };
// Keep the ready filter next to All in MENU 131. Its value is outside
// the range of category IDs encoded in the repository catalogue.
enum { preparedOnly = 8 };
static const int categoryItems[] = { -1, 0, preparedOnly, 1, 2, 3, 4, 5, 6, 7 };
typedef struct {
    // Reserve one local result for Terminal. It is a Finder shortcut,
    // never an Alpine package and never a wire action.
    const uint8_t *rows[libraryLimit + 1];
    uint16_t matches[libraryLimit + 1];
    int count, results, selection, prepared, documents;
} Library;

static const char *const actionNames[] = {
    "", "firefox", "galculator", "mousepad", "abiword", "gnumeric",
    "ristretto", "libreoffice-writer", "gnome-2048"
};

// Only describe changes confirmed by the host. A disconnect can leave
// the future state unknown even though this session's apps still open.
static int pendingChange(int row, int installed, int desired, int offline)
{
    return !offline && installed >= 0 && ((installed ^ desired) & (1 << row));
}

static const char *appState(int row, int installed, int desired, int offline, int desktop)
{
    if (installed < 0) return offline ? "Unavailable" : "Checking...";
    int present = installed & (1 << row);
    if (!pendingChange(row, installed, desired, offline))
        return present ? "Installed" : "Available";
    if (desktop) return present ? "Remove next start" : "Install next start";
    return present ? "Remove next session" : "Install next session";
}

// Only the two host-approved shortcuts can change. Keep the summary
// independent of the visible tab: a pending install has no Installed row.
static const char *nextStart(int installed, int desired)
{
    if (installed < 0 || installed > 3 || desired < 0 || desired > 3) return NULL;
    switch (installed ^ desired) {
    case 1: return desired & 1 ? "Next start adds Firefox." : "Next start removes Firefox.";
    case 2: return desired & 2 ? "Next start adds Calculator." : "Next start removes Calculator.";
    case 3:
        if (!desired) return "Next start removes Firefox and Calculator.";
        if (desired == 3) return "Next start adds Firefox and Calculator.";
        return desired == 1 ? "Next start adds Firefox and removes Calculator." :
                              "Next start adds Calculator and removes Firefox.";
    }
    return NULL;
}

static int parseLibrary(Library *lib, const uint8_t *data, size_t size)
{
    lib->documents = 0;
    lib->count = lib->results = lib->prepared = 0;
    lib->selection = -1;
    if (size < 8 || size > libraryBytes || memcmp(data, "UCL1", 4) ||
        data[4] || data[5]) return 0;
    int count = data[6] * 256 + data[7];
    if (count < 1 || count > libraryLimit) return 0;
    size_t off = 8;
    for (int i = 0; i < count; i++) {
        if (size - off < 6) return 0;
        const uint8_t *row = data + off;
        unsigned n = row[0], v = row[1], d = row[2], action = row[5];
        if (!n || n > 127 || !v || v > 63 || d > 160 || row[3] > 7 ||
            row[4] > 1 || action > 8 || 6 + n + v + d > size - off) return 0;
        for (unsigned j = 0; j < n + v + d; j++)
            if (row[6+j] < 32 || row[6+j] > 126) return 0;
        if (action && (strlen(actionNames[action]) != n ||
                       memcmp(actionNames[action], row + 6, n))) return 0;
        if (i) {
            const uint8_t *last = lib->rows[i-1];
            int order = memcmp(last + 6, row + 6, n < last[0] ? n : last[0]);
            if (order > 0 || (!order && n <= last[0])) return 0;
        }
        lib->rows[i] = row;
        if (action > 2) lib->prepared++;
        off += 6 + n + v + d;
    }
    if (off != size) return 0;
    lib->count = count;
    return 1;
}

enum { terminalAction = 9, appCount = 9 };

// The catalogue alone does not grant immediate launch. Require the exact
// shared image contract and all approved packages for the workspace mode,
// never a partial set or a display name supplied by the catalogue.
static int enableDocuments(Library *lib, const void *record, size_t length)
{
    int mode = 0;
    if (record && length == 4 && !memcmp(record, "MAGR", 4)) mode = 1;
    else if (record && length == 6 && !memcmp(record, "MAGRLP", 6)) mode = 2;
    else return 0;
    unsigned actions = 0;
    for (int i = 0; i < lib->count; i++) {
        unsigned id = lib->rows[i][5];
        if (id) actions |= 1u << id;
    }
    unsigned expected = mode == 2 ? 0x1feu : 0x7eu;
    if (actions != expected) return 0;
    static const uint8_t shell[] = {
        8, 8, 0, 6, 0, terminalAction,
        'T','e','r','m','i','n','a','l','B','u','i','l','t',' ','i','n'
    };
    lib->rows[lib->count] = shell;
    lib->documents = mode;
    return 1;
}

// Finder order starts with the three original shortcuts. In shared mode
// the document action IDs already match their Finder row indices.
static int shortcutRow(int id)
{
    if (id == 1 || id == 2) return id - 1;
    if (id == terminalAction) return 2;
    return id >= 3 && id <= 8 ? id : -1;
}

// Opening uses the running set only. A queued install cannot launch,
// and a queued removal keeps its shortcut until the next session.
static int runningShortcut(int row, int installed, int documents)
{
    int limit = documents == 2 ? appCount : documents == 1 ? 7 : 3;
    if (row < 0 || row >= limit) return 0;
    return row >= 2 || (installed >= 0 && (installed & (1 << row)));
}

typedef struct {
    int view, row, x, y;
    uint32_t when;
} AppClick;

// Both clicks must be on the same live shortcut. A preselected row,
// a click in the blank tail of a results page or a stale coordinate
// after a view change cannot stand in for the first click.
static int clickPair(AppClick first, AppClick next, uint32_t interval)
{
    int dx = first.x - next.x, dy = first.y - next.y;
    return first.row >= 0 && first.row == next.row && first.view == next.view &&
        next.when - first.when <= interval && dx >= -4 && dx <= 4 && dy >= -4 && dy <= 4;
}

// A double-click on a reversible button is one action regardless of
// whether the host acknowledged the first click before the second.
static int acceptChangeClick(AppClick first, AppClick next, uint32_t interval,
                             int busy, int offline)
{
    return !busy && !offline && !clickPair(first, next, interval);
}

static int resultAt(const Library *lib, int line)
{
    if (lib->selection < 0 || line < 0 || line >= pageRows) return -1;
    int pos = lib->selection / pageRows * pageRows + line;
    return pos < lib->results ? pos : -1;
}

static uint8_t lowerASCII(uint8_t c)
{
    return c >= 'A' && c <= 'Z' ? c + 32 : c;
}

static int containsName(const uint8_t *name, int n, const uint8_t *query, int length)
{
    if (!length) return 1;
    for (int i = 0; i <= n - length; i++) {
        int j = 0;
        while (j < length && lowerASCII(name[i+j]) == lowerASCII(query[j])) j++;
        if (j == length) return 1;
    }
    return 0;
}

static void filterLibrary(Library *lib, int category, const uint8_t *query, int length)
{
    // Negative category includes every package. Zero is all desktop
    // candidates. Keep the successful result set valid during paging.
    lib->results = 0;
    int exact = -1;
    for (int i = 0; i < lib->count + !!lib->documents; i++) {
        const uint8_t *row = lib->rows[i];
        if (category == preparedOnly) {
            if (row[5] < 3 || row[5] == terminalAction) continue;
        } else if (category >= 0 && (!row[3] || (category && row[3] != category))) continue;
        // Calculator and Writer are the packages whose Finder names differ
        // by more than letter case. Retain package spellings for searches.
        static const uint8_t calculator[] = "Calculator";
        static const uint8_t writer[] = "Writer";
        if (!containsName(row + 6, row[0], query, length) &&
            !(lib->documents && row[5] == 2 &&
              containsName(calculator, sizeof calculator - 1, query, length)) &&
            !(lib->documents == 2 && row[5] == 7 &&
              containsName(writer, sizeof writer - 1, query, length))) continue;
        if (length == row[0]) exact = lib->results;
        lib->matches[lib->results++] = i;
    }
    lib->selection = lib->results ? (exact >= 0 ? exact : 0) : -1;
}

static void moveSelection(Library *lib, int delta)
{
    if (!lib->results) return;
    lib->selection += delta;
    if (lib->selection < 0) lib->selection = 0;
    if (lib->selection >= lib->results) lib->selection = lib->results - 1;
}

// Do not translate a numeric selection acknowledgement into an app
// launch or treat the opposite transaction as a successful install.
static int trialReply(char op, const char reply[2])
{
    if (op < 'A' || op > 'G' || reply[0] != reply[1] ||
        reply[0] < 'A' || reply[0] > 'F' || (op != 'G' && reply[0] != op)) return -1;
    return reply[0] == 'F' ? 0 : reply[0] - 'A' + 3;
}
#endif
