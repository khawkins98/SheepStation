#define UNCLASSIC_STORE 1
#include "../../mac/bridge.h"
#define UNCLASSIC_HAVE_STUB 1
#include "bridge.h"
#include "store_library.h"
#include "store_clone.h"
#include "shortcut.h"
#include <stdio.h>

static Uc3Session v3Ctrl;
static uint8_t v3Buf[131072];
static UcCatalogItem v3Items[32];
static size_t v3Count, v3Page;
static int v3Mode, v3ListPending, v3InstallPending, v3InstallOp;
static char v3InstallTarget[128], v3InstallTitle[64], v3Status[96];
static ControlHandle v3Open[5], v3Action[5], v3Prev, v3Next, v3Refresh;

static WindowPtr window;
static ControlHandle launch[appCount], change[2], undo;
static const OSType creators[] = {
    'UcWb', 'UcCa', 'UcSh', 'UcMp', 'UcAw', 'UcGn', 'UcRi', 'UcWr', 'Uc20'
};
static const unsigned char *const names[] = {
    (ConstStringPtr)"\pFirefox", (ConstStringPtr)"\pCalculator", (ConstStringPtr)"\pTerminal",
    (ConstStringPtr)"\pMousepad", (ConstStringPtr)"\pAbiWord",
    (ConstStringPtr)"\pGnumeric", (ConstStringPtr)"\pRistretto",
    (ConstStringPtr)"\pWriter", (ConstStringPtr)"\p2048"
};
static char versions[2][32];
static int installed = -1, desired, offline, busy, quit;
static char request, reply[2];
static int used, sent;
static UInt32 started;

static void readVersions(void)
{
    Handle h = Get1Resource('UVer', 128);
    if (!h) return;
    Size size = GetHandleSize(h);
    if (size < 2 || size > 64 || !*h) return;
    const unsigned char *p = (const unsigned char *)*h;
    int a = p[0];
    if (a > 31 || size < a + 2) return;
    int b = p[a + 1];
    if (b > 31 || size != a + b + 2) return;
    for (int i = 1; i < size; i++)
        if (i != a + 1 && (p[i] < 32 || p[i] > 126)) return;
    memcpy(versions[0], p + 1, a);
    memcpy(versions[1], p + 2 + a, b);
}

static Library *library;
static int documents(void) { return library ? library->documents : 0; }
static int shortcuts(void) { return !documents() ? 3 : documents() == 2 ? appCount : 7; }
static void openApp(int row);

static int available(int row)
{
    return runningShortcut(row, installed, documents());
}

static int view, categoryItem = 1, trial = -1;
static int focus;
static AppClick lastClick = { .row = -1 };
static AppClick lastChange = { .row = -1 };
enum { gestureModifiers = cmdKey | shiftKey | ControlKey | optionKey |
                          rightShiftKey | rightControlKey | rightOptionKey };
static int compact(void) { return documents() && view == installedView; }
static short compactTop(void) { return shortcuts() > 7 ? 86 : 90; }
static short compactPitch(void) { return shortcuts() > 7 ? 24 : 31; }
static short compactButtonOffset(void) { return shortcuts() > 7 ? 1 : 5; }
static ControlHandle ready;
static ControlHandle tabs[4], previous, next, clear, filter, action, cancelTrial;
static TEHandle search;
static const Rect searchRect = {73, 78, 90, 288};
static MenuHandle categories;
// Reserve space on both sides of the centered title so the disclosure
// arrow never touches the final letter of Document Apps.
enum { filterLeft = 368, filterRight = 512 };
static const char *const groups[] = {
    "Package", "Office", "Internet", "Graphics", "Multimedia",
    "Development", "Utilities", "Games"
};

static void readLibrary(void)
{
    Handle h = Get1Resource('ULib', 128);
    if (!h || !*h) return;
    // Keep the bytes fixed while the row index points into this resource.
    HLock(h);
    Library *index = (Library *)NewPtrClear(sizeof(Library));
    if (index && parseLibrary(index, (const uint8_t *)*h, GetHandleSize(h))) {
        Handle disk = Get1Resource('UDsk', 128);
        // An invalid shared-image marker must never fall back to
        // scheduling trials against a host with no trial endpoint.
        if (!disk || enableDocuments(index, *disk, GetHandleSize(disk))) {
            library = index;
            if (documents()) view = installedView;
            return;
        }
    }
    if (index) DisposePtr((Ptr)index);
    HUnlock(h);
    ReleaseResource(h);
}

static int browsing(void) { return view == browseView || view == packagesView; }

static int rowPosition(int i)
{
    if (view == featuredView) return i < 3 ? i : -1;
    if (view != installedView || !available(i)) return -1;
    int pos = 0;
    for (int j = 0; j < i; j++) if (available(j)) pos++;
    return pos;
}

static void visible(ControlHandle button, int show)
{
    if (show) ShowControl(button);
    else HideControl(button);
}

static int selectionAction(void)
{
    if (!library || library->selection < 0) return 0;
    return library->rows[library->matches[library->selection]][5];
}

static void enable(MenuHandle menu, int item, int enabled)
{
    if (enabled) EnableItem(menu, item);
    else DisableItem(menu, item);
}

static ConstStringPtr changeTitle(int row)
{
    int pending = pendingChange(row, installed, desired, offline);
    return (ConstStringPtr)(pending ? "\pUndo" : available(row) ? "\pRemove" : "\pInstall");
}

static void libraryControls(void)
{
    int list = browsing();
    // Until the first response, keep the default at Firefox. A user
    // who explicitly selects Terminal in the meantime keeps that choice.
    if (!list && (!compact() || installed >= 0 || offline) && rowPosition(focus) < 0)
        focus = view == featuredView || available(0) ? 0 : available(1) ? 1 : 2;
    int id = list ? selectionAction() : 0;
    int opens = documents() && available(shortcutRow(id));
    int actionable = list ? (opens || id == 1 || id == 2 ||
        (!documents() && id > 2 && !busy && !offline && trial == 0)) :
        (focus < 2 && !busy && !offline && installed >= 0);
    MenuHandle file = GetMenuHandle(129), channels = GetMenuHandle(132);
    // Keep navigation and mutation on separate keys. A second press
    // of Manage must never remove the app it just selected.
    enable(file, 3, list ? (opens || id == 1 || id == 2) : available(focus));
    SetMenuItemText(file, 3, (ConstStringPtr)(list && !opens ? "\pManage" : "\pOpen"));
    enable(file, 4, actionable && (!list || (!documents() && id > 2)));
    enable(file, 5, documents() || (trial > 0 && !busy && !offline));
    SetMenuItemText(file, 4, !list && focus < 2 ? changeTitle(focus) :
        (ConstStringPtr)(documents() ? "\pManage" : list ? "\pTry Next Boot" : "\pInstall"));
    for (int i = 0; i < 4; i++) CheckItem(channels, 1 + i, view == i);
    enable(channels, 6, library->prepared > 0);
    if (documents() && !list)
        SetControlTitle(ready, (ConstStringPtr)(compact() ? "\pVolume Sharing..." : "\pDocument Apps"));
    visible(ready, !list && (compact() || library->prepared));
    for (int i = 0; i < shortcuts(); i++) {
        int position = rowPosition(i);
        if (position >= 0) {
            short y = compact() ? compactTop() + position * compactPitch() + compactButtonOffset() :
                121 + 70 * position;
            MoveControl(launch[i], 436, y);
            if (i < 2) MoveControl(change[i], 336, y);
        }
        visible(launch[i], position >= 0);
        if (i < 2) visible(change[i], position >= 0);
    }
    visible(undo, !list);
    visible(clear, list);
    visible(previous, list);
    visible(next, list);
    visible(filter, view == browseView);
    visible(action, id != 0);
    HiliteControl(clear, (*search)->teLength ? 0 : 255);
    if (list) {
        HiliteControl(previous, library->selection < pageRows ? 255 : 0);
        HiliteControl(next, (library->selection / pageRows + 1) * pageRows >= library->results ? 255 : 0);
        SetControlTitle(action, (ConstStringPtr)(opens ? "\pOpen" : id > 2 ? "\pTry Next Boot" : "\pManage"));
        HiliteControl(action, actionable ? 0 : 255);
        EnableItem(GetMenuHandle(130), 4);
    } else DisableItem(GetMenuHandle(130), 4);
    visible(cancelTrial, trial > 0);
    HiliteControl(cancelTrial, busy || offline ? 255 : 0);
}

static int canUndo(void)
{
    return !busy && !offline && installed >= 0 && installed != desired;
}

static void refresh(void)
{
    SetPort(window);
    for (int i = 0; i < 2; i++) {
        SetControlTitle(change[i], changeTitle(i));
        HiliteControl(change[i], (busy || offline || installed < 0) ? 255 : 0);
        HiliteControl(launch[i], available(i) ? 0 : 255);
    }
    HiliteControl(undo, canUndo() ? 0 : 255);
    // While TextEdit owns the search field, Command-Z must never
    // discard unrelated install or removal choices.
    if (!browsing() && canUndo()) EnableItem(GetMenuHandle(130), 1);
    else DisableItem(GetMenuHandle(130), 1);
    if (library) libraryControls();
    InvalRect(&window->portRect);
}

static void begin(char value)
{
    if (busy || offline) return;
    if (documents() && value >= 'A' && value <= 'G') return;
    started = TickCount();
    request = value;
    busy = 1;
    sent = used = 0;
    refresh();
}

static void syncV3Controls(void)
{
    if (library || !v3Mode) return;
    int busyNow = v3ListPending || v3InstallPending;
    for (size_t i = 0; i < 5u; ++i) {
        size_t idx = v3Page + i;
        if (idx >= v3Count) {
            HideControl(v3Open[i]);
            HideControl(v3Action[i]);
            continue;
        }
        if (v3Items[idx].installed) {
            ShowControl(v3Open[i]);
            HiliteControl(v3Open[i], busyNow ? 255 : 0);
        } else {
            HideControl(v3Open[i]);
        }
        if (v3Items[idx].flatpak_id[0] != '\0') {
            SetControlTitle(v3Action[i], v3Items[idx].installed ? (ConstStringPtr)"\pRemove"
                                                                  : (ConstStringPtr)"\pInstall");
            ShowControl(v3Action[i]);
            HiliteControl(v3Action[i], busyNow ? 255 : 0);
        } else {
            HideControl(v3Action[i]);
        }
    }
    HiliteControl(v3Prev, (!busyNow && v3Page > 0u) ? 0 : 255);
    HiliteControl(v3Next, (!busyNow && v3Page + 5u < v3Count) ? 0 : 255);
    HiliteControl(v3Refresh, !busyNow ? 0 : 255);
}

static void openV3Item(const UcCatalogItem *item)
{
    if (!item) return;
    size_t tlen = strlen(item->title);
    if (!uc_valid_hfs_title(item->title, tlen) || !uc_valid_creator(item->creator)) return;
    Str255 title_pstr;
    title_pstr[0] = (unsigned char)tlen;
    memcpy(title_pstr + 1, item->title, tlen);
    OSType creator = ((OSType)item->creator[0] << 24) |
                     ((OSType)item->creator[1] << 16) |
                     ((OSType)item->creator[2] << 8) |
                     ((OSType)item->creator[3]);
    FSSpec tmpl, existing;
    int added = 0;
    if (uc_find_template_spec(&tmpl)) {
        if (FSMakeFSSpec(tmpl.vRefNum, tmpl.parID, title_pstr, &existing) == fnfErr) {
            added = uc_clone_app_stub(&tmpl, item, tmpl.vRefNum, tmpl.parID);
        }
    }
    if (added) {
        snprintf(v3Status, sizeof v3Status, "Added shortcut & opening %.48s...", item->title);
    } else {
        snprintf(v3Status, sizeof v3Status, "Opening %.60s...", item->title);
    }
    InvalRect(&window->portRect);
    openShortcut(title_pstr, creator);
}

// One outstanding request. Keep the last confirmed state visible until
// the host acknowledges the new mask. Never infer success from a write.
static void pollV3Store(void)
{
    uint32_t written = 0, total = 0;
    uint16_t flags = 0;
    if (v3ListPending) {
        if (uc3_list(&v3Ctrl, (uint32_t)(uintptr_t)v3Buf, (uint32_t)sizeof v3Buf,
                     &written, &total, &flags)) {
            v3ListPending = 0;
            v3Mode = 1;
            v3Count = 0;
            (void)uc_parse_list_reply(v3Buf, written, v3Items, 32u, &v3Count);
            if (v3Page >= v3Count) v3Page = 0;
            else v3Page = (v3Page / 5u) * 5u;
            size_t inst = 0;
            for (size_t i = 0; i < v3Count; ++i) {
                if (v3Items[i].installed) inst++;
            }
            snprintf(v3Status, sizeof v3Status, "%u installed, %u catalog items",
                     (unsigned)inst, (unsigned)v3Count);
            busy = 0;
            offline = 0;
            syncV3Controls();
            InvalRect(&window->portRect);
        } else if (!uc3_last_err_is(&v3Ctrl, UC3_ERR_NOT_READY)) {
            v3ListPending = 0;
            snprintf(v3Status, sizeof v3Status, "Linux supervisor unavailable.");
            syncV3Controls();
            InvalRect(&window->portRect);
        }
    }
    if (v3InstallPending) {
        if (uc3_install_req(&v3Ctrl, (uint32_t)(uintptr_t)v3Buf, (uint32_t)sizeof v3Buf,
                            v3InstallOp, v3InstallTarget, &written, &total, &flags)) {
            v3InstallPending = 0;
            UcCatalogItem cloned;
            char err_msg[80];
            err_msg[0] = '\0';
            int parsed = uc_parse_install_reply(v3Buf, written, &cloned, err_msg, sizeof err_msg);
            if (flags == 0u && parsed) {
                FSSpec tmpl;
                if (v3InstallOp == 1) {
                    if (uc_find_template_spec(&tmpl)) {
                        (void)uc_clone_app_stub(&tmpl, &cloned, tmpl.vRefNum, tmpl.parID);
                    }
                    snprintf(v3Status, sizeof v3Status, "Installed %.44s (shortcut added)",
                             cloned.title);
                } else {
                    size_t rlen = strlen(v3InstallTitle);
                    if (uc_valid_hfs_title(v3InstallTitle, rlen) && uc_find_template_spec(&tmpl)) {
                        Str255 rm_pstr;
                        FSSpec rm_spec;
                        rm_pstr[0] = (unsigned char)rlen;
                        memcpy(rm_pstr + 1, v3InstallTitle, rlen);
                        if (FSMakeFSSpec(tmpl.vRefNum, tmpl.parID, rm_pstr, &rm_spec) == noErr) {
                            (void)FSpDelete(&rm_spec);
                        }
                    }
                    snprintf(v3Status, sizeof v3Status, "Removed %.48s from Linux",
                             v3InstallTitle);
                }
            } else {
                snprintf(v3Status, sizeof v3Status, "Failed: %.72s",
                         err_msg[0] ? err_msg : "install denied or error");
            }
            v3ListPending = 1;
            syncV3Controls();
            InvalRect(&window->portRect);
        } else if (!uc3_last_err_is(&v3Ctrl, UC3_ERR_NOT_READY)) {
            v3InstallPending = 0;
            snprintf(v3Status, sizeof v3Status, "Install request failed.");
            syncV3Controls();
            InvalRect(&window->portRect);
        }
    }
}

static void pollStore(void)
{
    pollV3Store();
    UInt32 regs[4];
    if (!busy) return;
    if (!sent) {
        int n = transfer(regs, &request, 1);
        if (!n) {
            if ((UInt32)(TickCount() - started) > 300) goto failed;
            return;
        }
        if (n != 1) goto failed;
        sent = 1;
        started = TickCount();
    }
    int count = transfer(regs, NULL, 0);
    // A native menu or another app can hold the cooperative event loop
    // longer than the deadline. Drain buffered replies before timing out.
    if (!count) {
        if ((UInt32)(TickCount() - started) > 300) goto failed;
        return;
    }
    if (count < 0 || count > 2 - used) goto failed;
    memcpy(reply + used, regs + 1, count);
    used += count;
    started = TickCount();
    if (used < 2) return;
    if (library && request >= 'A' && request <= 'G') {
        int response = trialReply(request, reply);
        if (response < 0) goto failed;
        trial = response;
        busy = 0;
        refresh();
        return;
    }
    if (reply[0] < '0' || reply[0] > '3' || reply[1] < '0' || reply[1] > '3' ||
        (installed >= 0 && installed != reply[0] - '0') ||
        (request != '?' && request != reply[1])) goto failed;
    installed = reply[0] - '0';
    desired = reply[1] - '0';
    busy = 0;
    // The reply may move shortcut rows. Keep lastChange intact: the
    // same button can now say Undo before a second mouseDown arrives.
    lastClick.row = -1;
    if (library && !documents() && request == '?') begin('G');
    else refresh();
    return;
failed:
    busy = 0;
    // A lost cancellation acknowledgement leaves the queue unknown.
    // Hide both the stale badge and the Cancel Trial control.
    trial = -1;
    offline = 1;
    refresh();
}

static void text(short x, short y, const char *s)
{
    MoveTo(x, y);
    DrawText((Ptr)s, 0, strlen(s));
}

// Handle search entirely inside Classic. Even partial names never leave
// this application. The selected row supplies only a fixed action number.
static void findRows(void)
{
    filterLibrary(library, view == browseView ? categoryItems[categoryItem] : -1,
        (const uint8_t *)*(*search)->hText, (*search)->teLength);
    refresh();
}

static void setView(int which)
{
    if (!library) return;
    SetPort(window);
    if (browsing()) TEDeactivate(search);
    view = which;
    if (browsing()) {
        TEActivate(search);
        TESetSelect(0, (*search)->teLength, search);
        findRows();
    } else refresh();
}

static void selectCategory(int item)
{
    categoryItem = item;
    Str255 title;
    GetMenuItemText(categories, item, title);
    SetControlTitle(filter, title);
}

static void showReady(void)
{
    if (!library || !library->prepared) return;
    SetPort(window);
    TESetText((Ptr)"", 0, search);
    selectCategory(2);
    setView(browseView);
}

static void moveRows(int delta)
{
    moveSelection(library, delta);
    refresh();
}

static void searchKey(int key)
{
    if (!library || FrontWindow() != window) return;
    if (!browsing()) {
        if (key == 30 || key == 31) {
            int step = key == 30 ? -1 : 1;
            for (int i = focus + step; i >= 0 && i < shortcuts(); i += step) {
                if (rowPosition(i) < 0) continue;
                focus = i;
                refresh();
                break;
            }
            return;
        }
        // Typing on the cards starts a fresh search across desktop apps.
        if (key < 33 || key > 126) return;
        selectCategory(1);
        setView(browseView);
    }
    SetPort(window);
    if (key == 30 || key == 31) moveRows(key == 30 ? -1 : 1);
    else if (key == 11 || key == 12) moveRows(key == 11 ? -pageRows : pageRows);
    else if (key == 27) {
        TESetText((Ptr)"", 0, search);
        findRows();
    } else if (key == 28 || key == 29) TEKey(key, search);
    else if (key == 8 || key == 127 || (key >= 32 && key <= 126 &&
             ((*search)->teLength < 32 || (*search)->selStart != (*search)->selEnd))) {
        TEKey(key, search);
        findRows();
    }
}

static void selectGroup(void)
{
    Point p = {71, filterLeft + 2};
    LocalToGlobal(&p);
    UInt32 regs[4];
    int tracked = transfer(regs, "<", 1) == 1;
    CheckItem(categories, categoryItem, true);
    long cmd = PopUpMenuSelect(categories, p.v, p.h, categoryItem);
    CheckItem(categories, categoryItem, false);
    if (tracked) transfer(regs, ">", 1);
    unsigned item = cmd & 65535;
    if ((cmd >> 16) != 131 || !item || item >= sizeof categoryItems / sizeof *categoryItems) return;
    selectCategory(item);
    findRows();
}

static void libraryClick(ControlHandle button)
{
    for (int i = 0; i < 4; i++)
        if (button == tabs[i]) { setView(i); return; }
    if (button == ready) {
        if (compact()) openVolumeSharing();
        else showReady();
        return;
    }
    if (button == cancelTrial && trial > 0) begin('F');
    if (!browsing()) return;
    if (button == clear) searchKey(27);
    if (button == previous) moveRows(-pageRows);
    if (button == next) moveRows(pageRows);
    if (button == action) {
        int id = selectionAction();
        int row = shortcutRow(id);
        if (documents() && available(row)) openApp(row);
        else if (id == 1 || id == 2) { focus = row; setView(featuredView); }
        else if (!documents() && id >= 3 && id <= 7 && trial == 0) begin('A' + id - 3);
    }
}

static int libraryHit(Point p, int extend, int *row)
{
    if (!library) return 0;
    if (p.v < 29) {
        for (int i = 0; i < 4; i++) {
            int x = 16 + 127 * i;
            if (p.h >= x && p.h < x + 114) setView(i);
        }
        return 1;
    }
    if (!browsing()) {
        int top = compact() ? compactTop() : 98;
        int pitch = compact() ? compactPitch() : 70;
        int bottom = compact() ? top + shortcuts() * pitch : 308;
        if (p.h >= 16 && p.h < 330 && p.v >= top && p.v < bottom) {
            for (int i = 0; i < shortcuts(); i++)
                if (rowPosition(i) == (p.v - top) / pitch) *row = focus = i;
            refresh();
            return 1;
        }
        return 0;
    }
    if (PtInRect(p, &searchRect)) {
        TEClick(p, extend != 0, search);
        return 1;
    }
    if (p.h <= 16 || p.h >= 510 || p.v < 121 || p.v >= 121 + pageRows * 18) return 0;
    int selected = resultAt(library, (p.v - 121) / 18);
    if (selected >= 0) {
        library->selection = selected;
        *row = shortcutRow(selectionAction());
        refresh();
    }
    return 1;
}

static int textPart(short x, short y, const uint8_t *s, int n, int width)
{
    int used = 0;
    short pixels = 0;
    for (; used < n; used++) {
        pixels += CharWidth(s[used]);
        if (pixels > width) break;
    }
    MoveTo(x, y);
    DrawText((Ptr)s, 0, used);
    return used;
}

static void shade(short x, short y, short right, short bottom, RGBColor color)
{
    Rect bounds = {y, x, bottom, right};
    RGBForeColor(&color);
    PaintRect(&bounds);
    ForeColor(blackColor);
}

#include "store_channels.h"

static void paintLibrary(void)
{
    RGBColor line = {0x9999, 0x9999, 0x9999};
    RGBColor accent = {0x2222, 0x4444, 0x8888};
    channels(view);
    shade(16, 369, 512, 370, line);
    TextFont(3);
    TextSize(10);
    char info[112];
    const char *changes = documents() ? nextStart(installed, desired) : NULL;
    if (offline) text(18, 392, "Library offline. Reopen Software Center to check your choices.");
    else if (busy) text(18, 392, "Checking with the library...");
    else if (changes) {
        // Use the full footer on every tab. Only legacy trials need
        // space for Cancel Trial, and those keep their own instructions.
        static char guide[] = "In Finder choose Special > Shut Down, then reopen the workspace.";
        TextSize(12);
        text(18, 385, changes);
        if (TextWidth(guide, 0, strlen(guide)) > 490) TextSize(10);
        text(18, 400, guide);
    } else if (documents()) {
        int id = selectionAction();
        if (browsing()) {
            text(18, 392, available(shortcutRow(id)) ?
                "Double-click this app or press Return to open it." :
                id ? "Choose Manage to install this app for the next workspace start." :
                "Listings are for reference. See Installed for apps you can open now.");
        } else text(18, 392, "Type to search. Double-click an installed app or press Return to open it.");
    } else if (trial > 0) {
        sprintf(info, "Isolated trial queued for %s", actionNames[trial]);
        text(18, 385, info);
        text(18, 400, "Shut down in Finder, then restart the launcher.");
    } else if (browsing()) {
        int id = selectionAction();
        text(18, 392, id > 2 ? "Try Next Boot runs one isolated trial. It does not install the app." :
            id ? "Choose Manage to install, remove or open this app in Featured." :
            "Listings are for reference. Only prepared apps can run.");
    } else {
        sprintf(info, "Type to browse apps, or use Find Package to search all %d packages.", library->count);
        text(18, 392, info);
    }
    if (!browsing()) return;

    TextSize(12);
    text(18, 85, "Search");
    Rect frame = {69, 73, 92, 294};
    FrameRect(&frame);
    TEUpdate(&searchRect, search);
    Rect table = {101, 16, 266, 512};
    shade(17, 102, 511, 121, (RGBColor){0xdddd, 0xdddd, 0xdddd});
    FrameRect(&table);
    TextSize(10);
    TextFace(1);
    text(23, 115, documents() && view == browseView ? "Application" : "Package");
    text(242, 115, "Category");
    text(360, 115, "Status");
    TextFace(0);
    int first = library->selection / pageRows * pageRows;
    for (int i = first; i < first + pageRows && i < library->results; i++) {
        int top = 121 + 18 * (i - first);
        const uint8_t *row = library->rows[library->matches[i]];
        int id = row[5];
        if (library->selection == i) {
            shade(17, top, 511, top + 18, accent);
            RGBBackColor(&accent);
            ForeColor(whiteColor);
        }
        TextSize(12);
        if (documents() && view == browseView && shortcutRow(id) >= 0) {
            MoveTo(23, top + 14);
            DrawString(names[shortcutRow(id)]);
        } else textPart(23, top + 14, row + 6, row[0], 208);
        TextSize(10);
        text(242, top + 13, groups[row[3]]);
        text(360, top + 13, id == 0 ? (row[3] ? "Untested" : "Listing only") :
            id <= 2 ? appState(id-1, installed, desired, offline, documents()) :
            documents() ? "Installed" : id == trial ? "Trial queued" : "Ready to try");
        ForeColor(blackColor);
        BackColor(whiteColor);
    }
    if (!library->results) {
        text(30, 148, "No matching packages.");
        text(30, 169, view == browseView ? "Try Packages to search the full index." : "Try a shorter name.");
        return;
    }
    int last = first + pageRows;
    if (last > library->results) last = library->results;
    sprintf(info, "%d - %d of %d", first + 1, last, library->results);
    text(18, 290, info);
    const uint8_t *row = library->rows[library->matches[library->selection]];
    TextFace(1);
    textPart(18, 314, row + 6, row[0], 200);
    TextFace(0);
    textPart(224, 314, row + 6 + row[0], row[1], 96);
    if (row[5] == terminalAction) {
        text(18, 338, documents() ? "Quit clears your home and stops jobs. Keep secrets out." :
                      "Single-use Linux shell. Keep secrets out.");
        return;
    }
    text(326, 314, row[4] ? "Community" : "Main");
    const uint8_t *desc = row + 6 + row[0] + row[1];
    int n = textPart(18, 338, desc, row[2], 490);
    if (n < row[2]) textPart(18, 354, desc + n, row[2] - n, 490);
}

// Fit up to nine shortcuts and the normal Featured controls on a
// 640x480 desktop without paging or shrinking the native buttons.
static void drawInstalled(int i, int position)
{
    static const char *const detail[] = {
        "", "", "Quit clears home and jobs", "Text editor",
        "Word processor", "Spreadsheet", "Image viewer",
        "Office document", "Sliding tile game"
    };
    short pitch = compactPitch();
    short y = compactTop() + pitch * position;
    short iconTop = y + (pitch < 28 ? 4 : 7);
    Rect icon = {iconTop, 24, iconTop + 16, 40};
    shade(16, y, 510, y + 1, (RGBColor){0xcccc, 0xcccc, 0xcccc});
    if (focus == i) {
        shade(16, y + 1, 328, y + pitch, (RGBColor){0xeeee, 0xf333, 0xffff});
        shade(16, y + 1, 19, y + pitch, (RGBColor){0x2222, 0x4444, 0x8888});
    }
    PlotIconID(&icon, atNone, ttNone, 201 + i);
    TextFont(0);
    TextSize(12);
    short baseline = y + (pitch < 28 ? 16 : 20);
    MoveTo(50, baseline);
    DrawString(names[i]);
    TextFont(3);
    TextSize(i < 2 && pendingChange(i, installed, desired, offline) ? 12 : 10);
    text(162, baseline, i < 2 ? appState(i, installed, desired, offline, 1) : detail[i]);
}

static void draw(void)
{
    SetPort(window);
    BeginUpdate(window);
    EraseRect(&window->portRect);
    if (library) paintLibrary();
    if (browsing()) {
        DrawControls(window);
        if (view == browseView) {
            for (int i = 0; i < 5; i++) {
                MoveTo(filterRight - 17 + i, 78 + i);
                LineTo(filterRight - 9 - i, 78 + i);
            }
        }
        EndUpdate(window);
        return;
    }
    if (!library && v3Mode) {
        char hdr[48];
        snprintf(hdr, sizeof hdr, "Debian 13 / ARM64 (%u)", (unsigned)v3Count);
        TextFont(0);
        TextSize(12);
        text(18, 24, "Linux Applications");
        TextFont(3);
        TextSize(10);
        text(340, 24, hdr);
        RGBColor gray = {0xb800, 0xb800, 0xb800};
        for (size_t i = 0; i < 5u && v3Page + i < v3Count; ++i) {
            size_t idx = v3Page + i;
            short y = (short)(42 + (int)i * 46);
            RGBForeColor(&gray);
            MoveTo(16, y);
            LineTo(510, y);
            ForeColor(blackColor);
            TextFont(0);
            TextSize(12);
            text(24, y + 20, v3Items[idx].title);
            TextFont(3);
            TextSize(10);
            char sub[64];
            if (v3Items[idx].installed) {
                snprintf(sub, sizeof sub, "%s",
                         v3Items[idx].flatpak_id[0] ? "Installed from Flathub"
                                                    : "Pre-installed in Linux");
            } else {
                snprintf(sub, sizeof sub, "Flathub: %.48s", v3Items[idx].flatpak_id);
            }
            text(24, y + 36, sub);
        }
        RGBForeColor(&gray);
        MoveTo(16, 274);
        LineTo(510, 274);
        ForeColor(blackColor);
        TextFont(3);
        TextSize(10);
        text(176, 296, v3Status);
        DrawControls(window);
        EndUpdate(window);
        return;
    }
    int offset = library ? 56 : 0;
    TextFont(0);
    TextSize(12);
    text(18, 24 + offset, view == installedView ? "Installed Applications" : "Linux Applications");
    TextFont(3);
    TextSize(10);
    text(382, 24 + offset, "Alpine Linux  /  ARM64");
    for (int i = 0; i < shortcuts(); i++) {
        int position = rowPosition(i);
        if (position < 0) continue;
        if (compact()) {
            drawInstalled(i, position);
            continue;
        }
        short y = 42 + offset + position * 70;
        Rect icon = {y + 17, 20, y + 49, 52};
        RGBColor gray = {0xb800, 0xb800, 0xb800};
        RGBForeColor(&gray);
        MoveTo(16, y);
        LineTo(510, y);
        ForeColor(blackColor);
        if (library && focus == i) {
            shade(16, y + 1, 328, y + 70, (RGBColor){0xeeee, 0xf333, 0xffff});
            shade(16, y + 1, 19, y + 70, (RGBColor){0x2222, 0x4444, 0x8888});
        }
        PlotIconID(&icon, atNone, ttNone, 201 + i);
        TextFont(0);
        TextSize(12);
        MoveTo(68, y + 28);
        DrawString(names[i]);
        TextFont(3);
        TextSize(10);
        if (i == 2) {
            text(68, y + 47, documents() ? "Quit clears your home and stops jobs." :
                                          "Single-use shell. Keep secrets out.");
        } else {
            // The version column starts only 120 pixels from the state.
            // Give the larger pending label the whole line until restart.
            int pending = documents() && pendingChange(i, installed, desired, offline);
            if (pending) TextSize(12);
            text(68, y + 47, appState(i, installed, desired, offline, documents()));
            if (!pending && versions[i][0] && TextWidth(versions[i], 0, strlen(versions[i])) < 120)
                text(188, y + 47, versions[i]);
        }
    }
    MoveTo(16, 252 + offset);
    LineTo(510, 252 + offset);
    TextSize(10);
    const char *statusLine;
    if (offline) statusLine = "Library offline. Check choices later.";
    else if (busy) statusLine = "Checking with the library...";
    else if (documents())
        statusLine = canUndo() ? "Changes saved for next start." : "Open launches an app now.";
    else
        statusLine = canUndo() ? "Saved for next library session." : "Changes apply next library session.";
    text(18, 276 + offset, statusLine);
    if (documents()) text(18, 294 + offset, canUndo() ?
        "Remove keeps Mac documents." : compact() ?
        "Share a disk to save files." : "Use File > Open Volume Sharing...");
    else if (library && library->prepared) {
        char status[48];
        sprintf(status, "%d ready for an isolated trial.", library->prepared);
        text(18, 294 + offset, status);
    } else text(18, 294 + offset, "Open runs an installed app now.");
    DrawControls(window);
    EndUpdate(window);
}

static void openApp(int row)
{
    if (available(row)) openShortcut(names[row], creators[row]);
}

static void choose(long cmd)
{
    int item = cmd & 65535;
    Str255 name;
    switch (cmd >> 16) {
    case 128:
        if (item == 1) gt_alert(kAlertNoteAlert, (ConstStringPtr)"\pSoftware Center",
            (ConstStringPtr)(documents() ?
                "\pUnClassic runs approved Linux apps offline. Remove hides the shortcut next start and keeps the package and Mac documents." :
                "\pUnClassic runs approved Linux apps offline. Remove hides the shortcut next library session and keeps the package and documents."));
        else {
            GetMenuItemText(GetMenuHandle(128), item, name);
            OpenDeskAcc(name);
        }
        break;
    case 129:
        if (item == 1 || item == 7) quit = 1;
        if (!library) break;
        if (item == 3) {
            if (!browsing() && available(focus)) openApp(focus);
            else if (browsing() && (documents() || selectionAction() <= 2)) libraryClick(action);
        }
        if (item == 4) {
            if (browsing()) {
                if (!documents() && selectionAction() > 2) libraryClick(action);
            } else if (focus < 2 && installed >= 0) begin('0' + (desired ^ (1 << focus)));
        }
        // This only brings up the Classic chooser. No disk selection
        // or sharing request crosses the application boundary.
        if (item == 5 && documents())
            openVolumeSharing();
        else if (item == 5 && trial > 0) begin('F');
        break;
    case 132:
        if (item >= 1 && item <= 4) setView(item - 1);
        if (item == 6) showReady();
        break;
    case 130:
        if (item == 1 && !browsing() && canUndo()) begin('0' + installed);
        if (item == 3 && library) setView(packagesView);
        if (item == 4 && browsing()) TESetSelect(0, (*search)->teLength, search);
        break;
    }
    HiliteMenu(0);
}

static void mouse(EventRecord *event)
{
    AppClick previousClick = lastClick, previousChange = lastChange;
    lastClick.row = lastChange.row = -1;
    int row = -1;
    Point p = event->where;
    WindowPtr hit;
    ControlHandle control;
    switch (FindWindow(p, &hit)) {
    case inMenuBar: {
        // Modal menus can prevent the other Mac clients from pumping.
        // Markers are independent of any pending selection reply.
        UInt32 regs[4];
        int tracked = transfer(regs, "<", 1) == 1;
        choose(MenuSelect(p));
        if (tracked) transfer(regs, ">", 1);
        break;
    }
    case inSysWindow: SystemClick(event, hit); break;
    case inDrag: DragWindow(hit, p, &qd.screenBits.bounds); break;
    case inGoAway: if (TrackGoAway(hit, p)) quit = 1; break;
    case inContent:
        if (hit != window) break;
        if (FrontWindow() != hit) { SelectWindow(hit); break; }
        SetPort(hit);
        GlobalToLocal(&p);
        if (libraryHit(p, event->modifiers & shiftKey, &row)) {
            if (documents() && available(row) && !(event->modifiers & gestureModifiers)) {
                AppClick current = {view, row, p.h, p.v, event->when};
                if (clickPair(previousClick, current, GetDblTime())) openApp(row);
                else lastClick = current;
            }
            break;
        }
        if (!FindControl(p, hit, &control)) break;
        // PopUpMenuSelect tracks the drag and mouse-up itself. Tracking a
        // push button first would consume the click that opens this menu.
        if (view == browseView && control == filter) {
            selectGroup();
            break;
        }
        if (!TrackControl(control, p, NULL)) break;
        if (!library && v3Mode) {
            if (control == v3Prev && v3Page >= 5u) {
                v3Page -= 5u;
                syncV3Controls();
                InvalRect(&window->portRect);
            } else if (control == v3Next && v3Page + 5u < v3Count) {
                v3Page += 5u;
                syncV3Controls();
                InvalRect(&window->portRect);
            } else if (control == v3Refresh && !v3ListPending && !v3InstallPending) {
                v3ListPending = 1;
                snprintf(v3Status, sizeof v3Status, "Refreshing catalog...");
                syncV3Controls();
                InvalRect(&window->portRect);
            } else {
                for (size_t i = 0; i < 5u; ++i) {
                    size_t idx = v3Page + i;
                    if (idx >= v3Count) break;
                    if (control == v3Open[i] && v3Items[idx].installed &&
                        !v3ListPending && !v3InstallPending) {
                        openV3Item(&v3Items[idx]);
                        break;
                    }
                    if (control == v3Action[i] && !v3ListPending && !v3InstallPending &&
                        v3Items[idx].flatpak_id[0] != '\0') {
                        v3InstallOp = v3Items[idx].installed ? 0 : 1;
                        snprintf(v3InstallTarget, sizeof v3InstallTarget, "%s",
                                 v3Items[idx].flatpak_id);
                        snprintf(v3InstallTitle, sizeof v3InstallTitle, "%s", v3Items[idx].title);
                        v3InstallPending = 1;
                        if (v3InstallOp) {
                            snprintf(v3Status, sizeof v3Status,
                                     "Downloading & installing %.40s...", v3Items[idx].title);
                        } else {
                            snprintf(v3Status, sizeof v3Status,
                                     "Removing %.48s from Linux...", v3Items[idx].title);
                        }
                        syncV3Controls();
                        InvalRect(&window->portRect);
                        break;
                    }
                }
            }
            break;
        }
        if (library) libraryClick(control);
        for (int i = 0; i < shortcuts(); i++)
            if (control == launch[i] && available(i)) {
                focus = i;
                refresh();
                openApp(i);
            }
        if (control == undo && canUndo()) begin('0' + installed);
        for (int i = 0; i < 2; i++)
            if (control == change[i] && installed >= 0) {
                AppClick current = {view, i, p.h, p.v, event->when};
                if (!acceptChangeClick(previousChange, current, GetDblTime(), busy, offline)) break;
                lastChange = current;
                focus = i;
                begin('0' + (desired ^ (1 << i)));
            }
        break;
    }
}

static ControlHandle button(short x, short y, short width, ConstStringPtr title)
{
    Rect bounds = {y, x, y + 21, x + width};
    return NewControl(window, &bounds, title, true, 0, 0, 1, pushButProc, 0);
}

static int setupLibrary(void)
{
    static const unsigned char *const titles[] = {
        (ConstStringPtr)"\pFeatured", (ConstStringPtr)"\pBrowse",
        (ConstStringPtr)"\pInstalled", (ConstStringPtr)"\pPackages"
    };
    for (int i = 0; i < 4; i++) {
        tabs[i] = button(16 + 127 * i, 29, 114, titles[i]);
        if (!tabs[i]) return 0;
    }
    previous = button(328, 272, 90, (ConstStringPtr)"\pPrevious");
    next = button(428, 272, 84, (ConstStringPtr)"\pNext");
    clear = button(302, 70, 56, (ConstStringPtr)"\pClear");
    filter = button(filterLeft, 70, filterRight - filterLeft, (ConstStringPtr)"\pAll categories");
    action = button(397, 301, 115, (ConstStringPtr)"\pTry Next Boot");
    cancelTrial = button(390, 378, 122, (ConstStringPtr)"\pCancel Trial");
    ready = button(212, 324, 152, (ConstStringPtr)"\pReady to Try");
    categories = GetMenu(131);
    if (categories) InsertMenu(categories, -1); // Hierarchical, off the menu bar.
    if (documents() && ready && categories) {
        ConstStringPtr label = (ConstStringPtr)"\pDocument Apps";
        SetMenuItemText(GetMenuHandle(130), 1, (ConstStringPtr)"\pUndo All");
        SetMenuItemText(categories, 2, label);
        SetMenuItemText(GetMenuHandle(132), 6, label);
        SetMenuItemText(GetMenuHandle(129), 5, (ConstStringPtr)"\pOpen Volume Sharing...");
    }
    TextFont(4);
    TextSize(9);
    search = TENew(&searchRect, &searchRect);
    return ready && previous && next && clear && filter && action && cancelTrial && categories && search;
}

int main(void)
{
    InitGraf(&qd.thePort);
    InitFonts();
    InitWindows();
    InitMenus();
    TEInit();
    InitDialogs(NULL);
    InitCursor();
    MakeDataExecutable(stub, sizeof stub);
    SetMenuBar(GetNewMBar(128));
    AppendResMenu(GetMenuHandle(128), 'DRVR');
    DrawMenuBar();
    readLibrary();
    if (!library) {
        v3Mode = 1;
        v3ListPending = 1;
        snprintf(v3Status, sizeof v3Status, "Loading Linux applications...");
    }
    Rect r = {82, 56, 394, 584};
    if (library) r = (Rect){48, 56, 456, 584};
    else {
        DisableItem(GetMenuHandle(132), 0);
        for (int i = 3; i <= 5; i++) DisableItem(GetMenuHandle(129), i);
        DisableItem(GetMenuHandle(130), 3);
        DisableItem(GetMenuHandle(130), 4);
    }
    window = NewCWindow(NULL, &r, (ConstStringPtr)"\pSoftware Center", true,
                        noGrowDocProc, (WindowPtr)-1, true, 0);
    if (!window) return 1;
    SetPort(window);
    if (!library) {
        for (int i = 0; i < 5; i++) {
            short y = (short)(50 + 46 * i);
            v3Open[i] = button(344, y, 68, (ConstStringPtr)"\pOpen");
            v3Action[i] = button(418, y, 90, (ConstStringPtr)"\pInstall");
            if (!v3Open[i] || !v3Action[i]) return 2;
        }
        v3Prev = button(18, 282, 76, (ConstStringPtr)"\pPrevious");
        v3Next = button(100, 282, 64, (ConstStringPtr)"\pNext");
        v3Refresh = button(434, 282, 74, (ConstStringPtr)"\pRefresh");
        if (!v3Prev || !v3Next || !v3Refresh) return 2;
        syncV3Controls();
    } else {
        readVersions();
        for (int i = 0; i < shortcuts(); i++) {
            short y = compact() ? compactTop() + i * compactPitch() + compactButtonOffset() : 65 + 70 * i;
            launch[i] = button(436, y, 74, (ConstStringPtr)"\pOpen");
            if (!launch[i]) return 2;
            if (i < 2) {
                change[i] = button(336, 65 + 70 * i, 88, (ConstStringPtr)"\pInstall");
                if (!change[i]) return 2;
            }
        }
        undo = button(382, library ? 324 : 268, 128,
                      (ConstStringPtr)(documents() ? "\pUndo All" : "\pUndo Changes"));
        if (!undo || !setupLibrary()) return 2;
        begin('?');
    }
    while (!quit) {
        EventRecord e;
        if (WaitNextEvent(everyEvent, &e, (busy || v3ListPending || v3InstallPending) ? 1 : 8, NULL)) {
            if (e.what == keyDown || e.what == autoKey || e.what == activateEvt || e.what == osEvt)
                lastClick.row = lastChange.row = -1;
            if (e.what == mouseDown) mouse(&e);
            int key = e.message & charCodeMask;
            // Do not invoke the generic row action: in other modes it
            // can queue a trial. Return only opens an existing shortcut.
            if (documents() && e.what == keyDown && !(e.modifiers & gestureModifiers) &&
                (key == 13 || key == 3) && FrontWindow() == window)
                openApp(browsing() ? shortcutRow(selectionAction()) : focus);
            else if (e.what == keyDown && (e.modifiers & cmdKey))
                choose(MenuKey(e.message & charCodeMask));
            else if ((e.what == keyDown || e.what == autoKey) && !(e.modifiers & cmdKey))
                searchKey(e.message & charCodeMask);
            if (e.what == activateEvt && (WindowPtr)e.message == window && browsing()) {
                SetPort(window);
                if (e.modifiers & activeFlag) TEActivate(search);
                else TEDeactivate(search);
            }
            if (e.what == updateEvt && (WindowPtr)e.message == window) draw();
        }
        if (browsing() && FrontWindow() == window) {
            SetPort(window);
            TEIdle(search);
        }
        if (!quit) pollStore();
    }
    return 0;
}
