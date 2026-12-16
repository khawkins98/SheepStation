#include "bridge.h"
#include "store_clone.h"
#include "shortcut.h"
#include <AppleEvents.h>
#include <stdio.h>

static Uc3Session v3Ctrl;
static uint8_t v3Buf[131072];
static UcCatalogItem v3Items[UC_CLONE_MAX_ITEMS];
static size_t v3Count, v3Page;
static int v3ListPending, v3InstallPending, v3InstallOp, v3PreserveStatus, quit;
static char v3InstallTarget[256], v3InstallTitle[64], v3Status[96];
static ControlHandle v3Open[5], v3Action[5], v3Prev, v3Next, v3Refresh;
static WindowPtr window;

static void syncV3Controls(void)
{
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
    v3PreserveStatus = 0;
    if (added) {
        snprintf(v3Status, sizeof v3Status, "Added shortcut & opening %.48s...", item->title);
    } else {
        snprintf(v3Status, sizeof v3Status, "Opening %.60s...", item->title);
    }
    InvalRect(&window->portRect);
    openShortcut(title_pstr, creator);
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
            if (v3Page >= v3Count) v3Page = 0;
            else v3Page = (v3Page / 5u) * 5u;
            size_t inst = 0;
            for (size_t i = 0; i < v3Count; ++i) {
                if (v3Items[i].installed) inst++;
            }
            if (v3PreserveStatus) {
                v3PreserveStatus = 0;
            } else {
                snprintf(v3Status, sizeof v3Status, "%u installed, %u catalog items",
                         (unsigned)inst, (unsigned)v3Count);
            }
            syncV3Controls();
            InvalRect(&window->portRect);
        } else if (!uc3_last_err_is(&v3Ctrl, UC3_ERR_NOT_READY)) {
            v3ListPending = 0;
            v3PreserveStatus = 0;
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
            v3PreserveStatus = 1;
            v3ListPending = 1;
            syncV3Controls();
            InvalRect(&window->portRect);
        } else if (!uc3_last_err_is(&v3Ctrl, UC3_ERR_NOT_READY)) {
            v3InstallPending = 0;
            v3PreserveStatus = 0;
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

static void draw(void)
{
    SetPort(window);
    BeginUpdate(window);
    EraseRect(&window->portRect);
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
}

static void choose(long cmd)
{
    int item = cmd & 65535;
    Str255 name;
    switch (cmd >> 16) {
    case 128:
        if (item == 1) gt_alert(kAlertNoteAlert, (ConstStringPtr)"\pSoftware Center",
            (ConstStringPtr)"\pUnClassic installs and opens Linux apps. Remove uninstalls the app from Linux and deletes its shortcut.");
        else {
            GetMenuItemText(GetMenuHandle(128), item, name);
            OpenDeskAcc(name);
        }
        break;
    case 129:
        if (item == 1 || item == 3) quit = 1;
        break;
    }
    HiliteMenu(0);
}

static void mouse(EventRecord *event)
{
    Point p = event->where;
    WindowPtr hit;
    ControlHandle control;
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
        if (!FindControl(p, hit, &control)) break;
        if (!TrackControl(control, p, NULL)) break;
        if (control == v3Prev && v3Page >= 5u) {
            v3Page -= 5u;
            syncV3Controls();
            InvalRect(&window->portRect);
        } else if (control == v3Next && v3Page + 5u < v3Count) {
            v3Page += 5u;
            syncV3Controls();
            InvalRect(&window->portRect);
        } else if (control == v3Refresh && !v3ListPending && !v3InstallPending) {
            v3PreserveStatus = 0;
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
                    size_t flen = strlen(v3Items[idx].flatpak_id);
                    if (flen >= sizeof v3InstallTarget ||
                        UC3_HDR_LEN + 10u + flen > UC3_MAX_PSTR_LEN) {
                        v3PreserveStatus = 0;
                        snprintf(v3Status, sizeof v3Status,
                                 "Failed: app ID too long (%u bytes)", (unsigned)flen);
                        syncV3Controls();
                        InvalRect(&window->portRect);
                        break;
                    }
                    v3PreserveStatus = 0;
                    v3InstallOp = v3Items[idx].installed ? 0 : 1;
                    memcpy(v3InstallTarget, v3Items[idx].flatpak_id, flen + 1u);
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
}

static ControlHandle button(short x, short y, short width, ConstStringPtr title)
{
    Rect bounds = {y, x, y + 21, x + width};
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
    Rect r = {82, 56, 394, 584};
    window = NewCWindow(NULL, &r, (ConstStringPtr)"\pSoftware Center", true,
                        noGrowDocProc, (WindowPtr)-1, true, 0);
    if (!window) return 1;
    SetPort(window);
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
    while (!quit) {
        EventRecord e;
        if (WaitNextEvent(everyEvent, &e, (v3ListPending || v3InstallPending) ? 1 : 8, NULL)) {
            if (e.what == mouseDown) mouse(&e);
            else if (e.what == keyDown && (e.modifiers & cmdKey))
                choose(MenuKey(e.message & charCodeMask));
            else if (e.what == kHighLevelEvent)
                AEProcessAppleEvent(&e);
            if (e.what == updateEvt && (WindowPtr)e.message == window) draw();
        }
        if (!quit) pollV3Store();
    }
    return 0;
}
