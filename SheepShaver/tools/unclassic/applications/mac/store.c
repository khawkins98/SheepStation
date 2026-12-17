#include "bridge.h"
#include "store_clone.h"
#include "shortcut.h"
#include <AppleEvents.h>
#include <stdio.h>

#include "platinum.h"

enum {
    UC_VISIBLE_ROWS = 6,
    UC_ROW_H = 26,
    UC_LIST_L = 16,
    UC_LIST_T = 66,
    UC_LIST_R = 495,
    UC_LIST_B = UC_LIST_T + UC_VISIBLE_ROWS * UC_ROW_H,
    UC_DET_L = 16,
    UC_DET_T = 230,
    UC_DET_R = 512,
    UC_DET_B = 322
};

static Uc3Session v3Ctrl;
static uint8_t v3Buf[131072];
static UcCatalogItem v3Items[UC_CLONE_MAX_ITEMS];
static size_t v3Count, v3Sel, v3Scroll;
static int v3ListPending, v3InstallPending, v3InstallOp, v3PreserveStatus, quit;
/* Selection can change during host approval. The list is frozen until reply. */
static const UcCatalogItem *v3RequestItem;
static char v3Status[96], v3Error[256];
static ControlHandle v3ScrollBar, v3RefreshBtn, v3SyncBtn, v3OpenBtn, v3ActionBtn;
static WindowPtr window;
static unsigned long v3LastClickTick;
static size_t v3LastClickIdx = UC_CLONE_MAX_ITEMS;

static const UcCatalogItem *selectedItem(void)
{
    return (v3Count > 0u && v3Sel < v3Count) ? &v3Items[v3Sel] : NULL;
}

static void syncV3Controls(void)
{
    if (v3Count == 0u) {
        v3Sel = 0u;
        v3Scroll = 0u;
    } else {
        if (v3Sel >= v3Count) v3Sel = v3Count - 1u;
        uc_clamp_scroll(v3Count, UC_VISIBLE_ROWS, &v3Scroll);
    }
    int busyNow = v3ListPending || v3InstallPending;
    const UcCatalogItem *sel = selectedItem();

    if (v3ScrollBar) {
        short maxScroll = v3Count > UC_VISIBLE_ROWS
            ? (short)(v3Count - UC_VISIBLE_ROWS) : 0;
        SetControlMaximum(v3ScrollBar, maxScroll);
        SetControlValue(v3ScrollBar, (short)v3Scroll);
        HiliteControl(v3ScrollBar, maxScroll > 0 ? 0 : 255);
    }
    HiliteControl(v3RefreshBtn, !busyNow ? 0 : 255);
    HiliteControl(v3SyncBtn, (!busyNow && v3Count > 0u) ? 0 : 255);
    HiliteControl(v3OpenBtn, (!busyNow && sel && sel->installed) ? 0 : 255);

    if (!sel || sel->flatpak_id[0] == '\0') {
        SetControlTitle(v3ActionBtn, (ConstStringPtr)"\pInstall");
        HiliteControl(v3ActionBtn, 255);
    } else {
        SetControlTitle(v3ActionBtn, sel->installed ? (ConstStringPtr)"\pRemove"
                                                   : (ConstStringPtr)"\pInstall");
        HiliteControl(v3ActionBtn, !busyNow ? 0 : 255);
    }
}

static void catalogStatus(void)
{
    unsigned installed = 0;
    for (size_t i = 0; i < v3Count; ++i) installed += !!v3Items[i].installed;
    if (!v3Count) {
        snprintf(v3Status, sizeof v3Status, "Click Refresh to check again.");
        return;
    }
    snprintf(v3Status, sizeof v3Status, "%u of %u applications installed", installed, (unsigned)v3Count);
}

static void openV3Item(const UcCatalogItem *item)
{
    if (!item || !item->installed) return;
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
    if (uc_find_template_spec(&tmpl) &&
        FSMakeFSSpec(tmpl.vRefNum, tmpl.parID, title_pstr, &existing) == fnfErr) {
        (void)uc_clone_app_stub(&tmpl, item, tmpl.vRefNum, tmpl.parID);
    }
    v3Error[0] = '\0';
    v3PreserveStatus = 0;
    catalogStatus();
    InvalRect(&window->portRect);
    openShortcut(title_pstr, creator);
}

static int confirmRemoveItem(const UcCatalogItem *item)
{
    char title_c[80];
    Str255 title_p;
    AlertStdAlertParamRec p;
    SInt16 hit = 0;

    snprintf(title_c, sizeof title_c, "Remove %.48s from Linux?", item->title);
    gt_cstr_to_pstr(title_c, title_p);
    memset(&p, 0, sizeof p);
    p.defaultText = (ConstStringPtr)"\pCancel";
    p.otherText = (ConstStringPtr)"\pRemove";
    p.defaultButton = kAlertStdAlertOKButton;
    if (StandardAlert(kAlertCautionAlert, title_p,
                      (ConstStringPtr)"\pThis uninstalls the Flatpak from Debian 13 and deletes its shortcut from the UnClassic disk.",
                      &p, &hit) != noErr) {
        return 0;
    }
    return hit == kAlertStdAlertOtherButton;
}

static void startInstallOrRemove(const UcCatalogItem *item)
{
    if (!item || v3ListPending || v3InstallPending || item->flatpak_id[0] == '\0') return;
    size_t flen = strlen(item->flatpak_id);
    if (flen >= sizeof item->flatpak_id || UC3_HDR_LEN + 10u + flen > UC3_MAX_PSTR_LEN) {
        v3PreserveStatus = 0;
        snprintf(v3Error, sizeof v3Error, "App ID too long (%u bytes).", (unsigned)flen);
        snprintf(v3Status, sizeof v3Status, "Cannot send request.");
        syncV3Controls();
        InvalRect(&window->portRect);
        return;
    }
    if (item->installed && !confirmRemoveItem(item)) return;

    v3Error[0] = '\0';
    v3PreserveStatus = 0;
    v3InstallOp = item->installed ? 0 : 1;
    v3RequestItem = item;
    v3InstallPending = 1;
    if (v3InstallOp) {
        snprintf(v3Status, sizeof v3Status, "Downloading & installing %.40s...", item->title);
    } else {
        snprintf(v3Status, sizeof v3Status, "Removing %.48s from Linux...", item->title);
    }
    syncV3Controls();
    InvalRect(&window->portRect);
}

static void startRefreshCatalog(void)
{
    if (v3ListPending || v3InstallPending) return;
    v3Error[0] = '\0';
    v3PreserveStatus = 0;
    v3ListPending = 1;
    snprintf(v3Status, sizeof v3Status, "Refreshing catalog...");
    syncV3Controls();
    InvalRect(&window->portRect);
}

static void syncShortcutsCmd(void)
{
    if (v3ListPending || v3InstallPending || v3Count == 0u) return;
    FSSpec tmpl;
    v3Error[0] = '\0';
    if (!uc_find_template_spec(&tmpl)) {
        snprintf(v3Error, sizeof v3Error,
                 "UnclassicApp.bin template missing beside Software Center.");
        snprintf(v3Status, sizeof v3Status, "Could not update shortcuts.");
        InvalRect(&window->portRect);
        return;
    }
    int updated = 0, skipped = 0;
    uc_refresh_all_shortcuts(&tmpl, v3Items, v3Count, &updated, &skipped);
    if (skipped > 0) {
        snprintf(v3Status, sizeof v3Status,
                 "Shortcuts updated: %d. Skipped %d in use.", updated, skipped);
    } else {
        snprintf(v3Status, sizeof v3Status,
                 "Shortcuts updated: %d", updated);
    }
    InvalRect(&window->portRect);
}

static void pollV3Store(void)
{
    uint32_t written = 0, total = 0;
    uint16_t flags = 0;
    if (v3ListPending) {
        if (uc3_list(&v3Ctrl, (uint32_t)(uintptr_t)v3Buf, (uint32_t)sizeof v3Buf,
                     &written, &total, &flags)) {
            v3ListPending = 0;
            v3Count = 0;
            (void)uc_parse_list_reply(v3Buf, written, v3Items, UC_CLONE_MAX_ITEMS, &v3Count);
            uc_clamp_selection_and_scroll(v3Count, UC_VISIBLE_ROWS, &v3Sel, &v3Scroll);
            if (!v3PreserveStatus) catalogStatus();
            v3PreserveStatus = 0;
            syncV3Controls();
            InvalRect(&window->portRect);
        } else if (uc3_last_err_is(&v3Ctrl, UC3_ERR_OVERFLOW)) {
            v3ListPending = 0;
            v3PreserveStatus = 0;
            snprintf(v3Error, sizeof v3Error,
                     "Catalog response exceeded buffer limit. Update Software Center or refresh.");
            snprintf(v3Status, sizeof v3Status, "Catalog too large for buffer.");
            syncV3Controls();
            InvalRect(&window->portRect);
        } else if (!uc3_last_err_is(&v3Ctrl, UC3_ERR_NOT_READY)) {
            v3ListPending = 0;
            v3PreserveStatus = 0;
            snprintf(v3Error, sizeof v3Error,
                     "In SheepStation, enable UnClassic in Mac Settings. If Linux is starting, wait a moment and click Refresh.");
            snprintf(v3Status, sizeof v3Status, "Press Escape to dismiss this message.");
            syncV3Controls();
            InvalRect(&window->portRect);
        }
    }
    if (v3InstallPending) {
        if (uc3_install_req(&v3Ctrl, (uint32_t)(uintptr_t)v3Buf, (uint32_t)sizeof v3Buf,
                            v3InstallOp, v3RequestItem->flatpak_id, &written, &total, &flags)) {
            v3InstallPending = 0;
            UcCatalogItem cloned;
            char err_msg[256];
            err_msg[0] = '\0';
            int parsed = uc_parse_install_reply(v3Buf, written, &cloned, err_msg, sizeof err_msg);
            if (flags == 0u && parsed) {
                FSSpec tmpl;
                if (v3InstallOp == 1) {
                    int added = uc_find_template_spec(&tmpl) &&
                                uc_clone_app_stub(&tmpl, &cloned, tmpl.vRefNum, tmpl.parID);
                    snprintf(v3Status, sizeof v3Status, added
                             ? "Installed %.31s (shortcut added)"
                             : "Installed %.31s. Could not add shortcut.", cloned.title);
                } else {
                    size_t rlen = strlen(v3RequestItem->title);
                    if (uc_valid_hfs_title(v3RequestItem->title, rlen) && uc_find_template_spec(&tmpl)) {
                        Str255 rm_pstr;
                        FSSpec rm_spec;
                        rm_pstr[0] = (unsigned char)rlen;
                        memcpy(rm_pstr + 1, v3RequestItem->title, rlen);
                        if (FSMakeFSSpec(tmpl.vRefNum, tmpl.parID, rm_pstr, &rm_spec) == noErr) {
                            (void)uc_delete_matching_shortcut(&rm_spec, v3RequestItem);
                        }
                    }
                    snprintf(v3Status, sizeof v3Status, "Removed %.48s from Linux",
                             v3RequestItem->title);
                }
            } else {
                snprintf(v3Error, sizeof v3Error, "%s",
                         err_msg[0] ? err_msg : "Install denied or Flatpak operation failed.");
                snprintf(v3Status, sizeof v3Status, "Operation failed.");
            }
            v3PreserveStatus = 1;
            v3ListPending = 1;
            syncV3Controls();
            InvalRect(&window->portRect);
        } else if (!uc3_last_err_is(&v3Ctrl, UC3_ERR_NOT_READY)) {
            v3InstallPending = 0;
            v3PreserveStatus = 0;
            snprintf(v3Error, sizeof v3Error, "Could not reach UnClassic. Check Mac Settings and try again.");
            snprintf(v3Status, sizeof v3Status, "Install request failed.");
            syncV3Controls();
            InvalRect(&window->portRect);
        }
    }
}

static void text(short x, short y, const char *s)
{
    MoveTo(x, y);
    DrawText((Ptr)s, 0, strlen(s));
}

/* Each catalog entry carries the very same suite installed on its shortcut.
   Build handles only for visible rows and release them on every exit. */
static void catalogIcon(const UcCatalogItem *item, short x, short y, short size)
{
    Rect r = {y, x, y + size, x + size};
    Handle icons = NULL;
    OSErr err = NewIconSuite(&icons);
    for (int i = 0; i < 2 && !err; i++) {
        const int small = size == 16;
        const int offset = i ? (small ? 1344 : 320) : (small ? 256 : 0);
        const int bytes = size * size / (i ? 1 : 4);
        Handle data = NewHandle(bytes);
        if (!data) { err = memFullErr; break; }
        BlockMoveData(item->icon_suite + offset, *data, bytes);
        err = AddIconToSuite(data, icons, i ? (small ? 'ics8' : 'icl8') : (small ? 'ics#' : 'ICN#'));
        if (err) DisposeHandle(data);
    }
    if (!err) err = PlotIconSuite(&r, 0, 0, icons);
    if (icons) DisposeIconSuite(icons, true);
    if (err) PlotIconID(&r, 0, 0, 128);
}

/* Kaleidoscope can remap the system black pen to white. Use the same
   explicit navy ink as SheepKit on the fixed paper surfaces. */
static void paperInk(void)
{
    RGBColor ink = {0x1717, 0x2121, 0x3939};
    RGBForeColor(&ink);
}

static void well(Rect r)
{
    RGBColor edge = {0x8888, 0x8888, 0x8888};
    ForeColor(whiteColor);
    PaintRect(&r);
    RGBForeColor(&edge);
    MoveTo(r.left, r.bottom - 1);
    LineTo(r.left, r.top);
    LineTo(r.right - 1, r.top);
    paperInk();
}

static void drawListContents(void)
{
    Rect lr = {UC_LIST_T, UC_LIST_L, UC_LIST_B, UC_LIST_R};
    well(lr);
    if (!v3Count) {
        TextFont(3);
        TextSize(12);
        text(32, UC_LIST_T + 26, v3ListPending ? "Looking for Linux applications..."
             : v3Error[0] ? "The catalog is unavailable." : "No applications found.");
        return;
    }
    /* Sample the user's highlight at paint time, as SheepKit does. */
    const volatile RGBColor * volatile source = &LMGetHiliteRGB();
    RGBColor selection = *source;
    int light = 299L * selection.red + 587L * selection.green + 114L * selection.blue > 140L * 256000;
    for (size_t row = 0; row < UC_VISIBLE_ROWS && v3Scroll + row < v3Count; row++) {
        size_t idx = v3Scroll + row;
        const UcCatalogItem *item = &v3Items[idx];
        short top = UC_LIST_T + row * UC_ROW_H;
        Rect band = {top + 1, UC_LIST_L + 1, top + UC_ROW_H, UC_LIST_R - 1};
        if (idx == v3Sel) {
            RGBForeColor(&selection);
            PaintRect(&band);
        }
        ForeColor(blackColor);
        catalogIcon(item, 24, top + 5, 16);
        if (idx == v3Sel && !light) ForeColor(whiteColor);
        else paperInk();
        TextFont(0);
        TextSize(12);
        fitted(48, top + 17, 221, item->title);
        TextFont(3);
        TextSize(10);
        text(280, top + 17, uc_caps_label(item->caps));
        text(392, top + 17, !item->installed ? "Available" :
             item->flatpak_id[0] ? "Installed" : "Built-in");
    }
    ForeColor(blackColor);
}

static void draw(void)
{
    SetPort(window);
    BeginUpdate(window);
    EraseRect(&window->portRect);
    Rect logo = {10, 16, 42, 48};
    PlotIconID(&logo, 0, 0, 128);
    themeInk();
    TextFont(0);
    TextSize(12);
    text(58, 23, "UnClassic");
    TextFont(3);
    TextSize(10);
    text(58, 38, "Choose Linux applications for this Mac.");
    fitted(16, 339, 496, v3Status);
    TextFace(bold);
    text(24, 61, "Application");
    text(280, 61, "Kind");
    text(392, 61, "Status");
    TextFace(0);
    drawListContents();

    Rect dr = {UC_DET_T, UC_DET_L, UC_DET_B, UC_DET_R};
    well(dr);
    const UcCatalogItem *sel = selectedItem();
    if (sel && !v3Error[0]) {
        catalogIcon(sel, 28, UC_DET_T + 12, 32);
        paperInk();
        TextFont(0);
        TextSize(12);
        fitted(72, UC_DET_T + 22, 425, sel->title);
        TextFont(3);
        TextSize(10);
        fitted(72, UC_DET_T + 39, 425, uc_item_description(sel));
        char package[288];
        snprintf(package, sizeof package, "%s  %s", sel->flatpak_id[0] ? "Flathub" : "Debian 13",
                 sel->flatpak_id[0] ? sel->flatpak_id : sel->app_id);
        fitted(72, UC_DET_T + 56, 425, package);
        text(72, UC_DET_T + 73, sel->installed ?
             "Copy its icon to your startup disk to use it while a CD is inserted." :
             "Click Install, then confirm the download in SheepStation.");
    } else {
        TextFont(0);
        TextSize(12);
        text(28, UC_DET_T + 21, v3Error[0] ? "Software Center" : "Linux applications");
        TextFont(3);
        TextSize(10);
        const char *p = v3Error[0] ? v3Error :
            "Use Refresh to check the catalog. Installed applications appear on the UnClassic disk.";
        for (int i = 0; i < 4 && *p; ++i) {
            char line[96];
            p = uc_wrap_next_line(p, 76, line, sizeof line);
            fitted(28, UC_DET_T + 38 + i * 13, 468, line);
        }
    }
    ForeColor(blackColor);
    DrawControls(window);
    EndUpdate(window);
}

static pascal void onScrollAction(ControlHandle ctl, SInt16 part)
{
    if (v3Count <= UC_VISIBLE_ROWS) return;
    size_t max_scroll = v3Count - UC_VISIBLE_ROWS;
    size_t next = v3Scroll;
    if (part == inUpButton && next > 0u) next--;
    else if (part == inDownButton && next < max_scroll) next++;
    else if (part == inPageUp) next = next > UC_VISIBLE_ROWS ? next - UC_VISIBLE_ROWS : 0u;
    else if (part == inPageDown) {
        next += UC_VISIBLE_ROWS;
        if (next > max_scroll) next = max_scroll;
    } else {
        return;
    }
    if (next != v3Scroll) {
        v3Scroll = next;
        SetControlValue(ctl, (short)v3Scroll);
        SetPort(window);
        drawListContents();
    }
}

static void moveSelection(long delta)
{
    if (v3Count == 0u) return;
    long next = (long)v3Sel + delta;
    if (next < 0) next = 0;
    if ((size_t)next >= v3Count) next = (long)(v3Count - 1u);
    if ((size_t)next == v3Sel) return;
    v3Sel = (size_t)next;
    uc_clamp_selection_and_scroll(v3Count, UC_VISIBLE_ROWS, &v3Sel, &v3Scroll);
    syncV3Controls();
    InvalRect(&window->portRect);
}

static void handleKey(EventRecord *event)
{
    unsigned char ch = (unsigned char)(event->message & charCodeMask);
    if (event->modifiers & cmdKey) return;
    if (ch == 0x1Eu) moveSelection(-1);
    else if (ch == 0x1Fu) moveSelection(1);
    else if (ch == 0x0Bu) moveSelection(-(long)UC_VISIBLE_ROWS);
    else if (ch == 0x0Cu) moveSelection((long)UC_VISIBLE_ROWS);
    else if (ch == 0x01u) moveSelection(-(long)v3Count);
    else if (ch == 0x04u) moveSelection((long)v3Count);
    else if (ch == 0x1Bu && v3Error[0] != '\0') {
        v3Error[0] = '\0';
        if (!v3ListPending && !v3InstallPending) catalogStatus();
        InvalRect(&window->portRect);
    } else if (ch == 0x0Du || ch == 0x03u) {
        const UcCatalogItem *sel = selectedItem();
        if (!sel || v3ListPending || v3InstallPending) return;
        if (sel->installed) openV3Item(sel);
        else startInstallOrRemove(sel);
    }
}

static void choose(long cmd)
{
    int item = cmd & 65535;
    Str255 name;
    switch (cmd >> 16) {
    case 128:
        if (item == 1) gt_alert(kAlertNoteAlert, (ConstStringPtr)"\pSoftware Center",
            (ConstStringPtr)"\pInstall and open Debian 13 ARM64 apps via UnClassic. Remove uninstalls the Flatpak and deletes its shortcut. Update Shortcuts refreshes copies on UnClassic and your startup disk.");
        else {
            GetMenuItemText(GetMenuHandle(128), item, name);
            OpenDeskAcc(name);
        }
        break;
    case 129:
        if (item == 1) startRefreshCatalog();
        else if (item == 2) syncShortcutsCmd();
        else if (item == 4 || item == 6) quit = 1;
        break;
    }
    HiliteMenu(0);
}

static void mouse(EventRecord *event)
{
    Point p = event->where;
    WindowPtr hit;
    ControlHandle control;
    short part;
    static ControlActionUPP scroll_upp = NULL;
    if (!scroll_upp) scroll_upp = NewControlActionUPP(onScrollAction);

    switch (FindWindow(p, &hit)) {
    case inMenuBar:
        choose(MenuSelect(p));
        break;
    case inSysWindow: SystemClick(event, hit); break;
    case inDrag: DragWindow(hit, p, &qd.screenBits.bounds); break;
    case inGoAway: if (TrackGoAway(hit, p)) quit = 1; break;
    case inContent:
        if (hit != window) break;
        if (FrontWindow() != hit) { SelectWindow(hit); break; }
        SetPort(hit);
        GlobalToLocal(&p);
        if (p.h >= UC_LIST_L && p.h < UC_LIST_R && p.v >= UC_LIST_T && p.v < UC_LIST_B) {
            if (v3Count == 0u) break;
            size_t row = (size_t)((p.v - UC_LIST_T) / UC_ROW_H);
            size_t idx = v3Scroll + row;
            if (idx >= v3Count) break;
            int dbl = (idx == v3LastClickIdx) &&
                      ((event->when - v3LastClickTick) <= (unsigned long)GetDblTime());
            v3LastClickTick = event->when;
            v3LastClickIdx = idx;
            v3Sel = idx;
            syncV3Controls();
            InvalRect(&window->portRect);
            if (dbl && v3Items[idx].installed && !v3ListPending && !v3InstallPending) {
                openV3Item(&v3Items[idx]);
            }
            break;
        }
        part = FindControl(p, hit, &control);
        if (!part || !control) break;
        if (control == v3ScrollBar) {
            if (part == inThumb) {
                if (TrackControl(control, p, NULL)) {
                    short val = GetControlValue(control);
                    v3Scroll = val > 0 ? (size_t)val : 0u;
                    uc_clamp_scroll(v3Count, UC_VISIBLE_ROWS, &v3Scroll);
                    InvalRect(&window->portRect);
                }
            } else {
                TrackControl(control, p, scroll_upp);
                InvalRect(&window->portRect);
            }
            break;
        }
        if (!TrackControl(control, p, NULL)) break;
        if (control == v3RefreshBtn) startRefreshCatalog();
        else if (control == v3SyncBtn) syncShortcutsCmd();
        else if (control == v3OpenBtn) openV3Item(selectedItem());
        else if (control == v3ActionBtn) startInstallOrRemove(selectedItem());
        break;
    }
}

static ControlHandle button(short x, short y, short width, ConstStringPtr title)
{
    Rect bounds = {y, x, (short)(y + 21), (short)(x + width)};
    return NewControl(window, &bounds, title, true, 0, 0, 1, pushButProc, 0);
}

static pascal OSErr onOpenAppAE(const AppleEvent *ev, AppleEvent *reply, int32_t refcon)
{
    (void)ev;
    (void)reply;
    (void)refcon;
    return noErr;
}

static pascal OSErr onQuitAE(const AppleEvent *ev, AppleEvent *reply, int32_t refcon)
{
    (void)ev;
    (void)reply;
    (void)refcon;
    quit = 1;
    return noErr;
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
    RegisterAppearanceClient();
    MakeDataExecutable(stub, sizeof stub);
    AEInstallEventHandler(kCoreEventClass, kAEOpenApplication,
                          NewAEEventHandlerUPP(onOpenAppAE), 0, false);
    AEInstallEventHandler(kCoreEventClass, kAEQuitApplication,
                          NewAEEventHandlerUPP(onQuitAE), 0, false);
    SetMenuBar(GetNewMBar(128));
    AppendResMenu(GetMenuHandle(128), 'DRVR');
    DrawMenuBar();
    v3ListPending = 1;
    snprintf(v3Status, sizeof v3Status, "Loading Linux applications...");
    Rect r = {52, 56, 438, 584};
    window = NewCWindow(NULL, &r, (ConstStringPtr)"\pSoftware Center", true,
                        noGrowDocProc, (WindowPtr)-1, true, 0);
    if (!window) return 1;
    SetPort(window);

    SetThemeWindowBackground(window, 1, true);
    Rect sb_r = {UC_LIST_T, UC_LIST_R, UC_LIST_B, 511};
    v3ScrollBar = NewControl(window, &sb_r, (ConstStringPtr)"\p", true,
                             0, 0, 0, scrollBarProc, 0);
    v3RefreshBtn = button(16, 351, 74, (ConstStringPtr)"\pRefresh");
    v3SyncBtn = button(98, 351, 138, (ConstStringPtr)"\pUpdate Shortcuts");
    v3OpenBtn = button(340, 351, 74, (ConstStringPtr)"\pOpen");
    v3ActionBtn = button(422, 351, 90, (ConstStringPtr)"\pInstall");
    if (!v3ScrollBar || !v3RefreshBtn || !v3SyncBtn || !v3OpenBtn || !v3ActionBtn) return 2;

    syncV3Controls();
    while (!quit) {
        EventRecord e;
        if (WaitNextEvent(everyEvent, &e, (v3ListPending || v3InstallPending) ? 1 : 8, NULL)) {
            if (e.what == mouseDown) mouse(&e);
            else if (e.what == keyDown || e.what == autoKey) {
                if (e.modifiers & cmdKey) choose(MenuKey(e.message & charCodeMask));
                else handleKey(&e);
            } else if (e.what == kHighLevelEvent) {
                AEProcessAppleEvent(&e);
            }
            if (e.what == updateEvt && (WindowPtr)e.message == window) draw();
        }
        if (!quit) pollV3Store();
    }
    return 0;
}
