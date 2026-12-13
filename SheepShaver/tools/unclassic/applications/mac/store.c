#define UNCLASSIC_STORE 1
#include "../../mac/bridge.h"

static WindowPtr window;
static ControlHandle launch[3], change[2], undo;
static const OSType creators[] = {'UcWb', 'UcCa', 'UcSh'};
static const unsigned char *const names[] = {
    (ConstStringPtr)"\pFirefox", (ConstStringPtr)"\pCalculator", (ConstStringPtr)"\pTerminal"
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

static int available(int row)
{
    return row == 2 || (installed >= 0 && (installed & (1 << row)));
}

static int canUndo(void)
{
    return !busy && !offline && installed >= 0 && installed != desired;
}

static void refresh(void)
{
    SetPort(window);
    for (int i = 0; i < 2; i++) {
        int pending = installed >= 0 && ((installed ^ desired) & (1 << i));
        SetControlTitle(change[i], (ConstStringPtr)(pending ? "\pUndo" :
            available(i) ? "\pRemove" : "\pInstall"));
        HiliteControl(change[i], (busy || offline || installed < 0) ? 255 : 0);
        HiliteControl(launch[i], available(i) ? 0 : 255);
    }
    HiliteControl(undo, canUndo() ? 0 : 255);
    if (canUndo()) EnableItem(GetMenuHandle(130), 1);
    else DisableItem(GetMenuHandle(130), 1);
    InvalRect(&window->portRect);
}

static void begin(char value)
{
    if (busy || offline) return;
    started = TickCount();
    request = value;
    busy = 1;
    sent = used = 0;
    refresh();
}

// One outstanding request. Keep the last confirmed state visible until
// the host acknowledges the new mask. Never infer success from a write.
static void pollStore(void)
{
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
    if (reply[0] < '0' || reply[0] > '3' || reply[1] < '0' || reply[1] > '3' ||
        (installed >= 0 && installed != reply[0] - '0') ||
        (request != '?' && request != reply[1])) goto failed;
    installed = reply[0] - '0';
    desired = reply[1] - '0';
    busy = 0;
    refresh();
    return;
failed:
    busy = 0;
    offline = 1;
    refresh();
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
    TextFont(0);
    TextSize(12);
    text(18, 24, "Linux Applications");
    TextFont(3);
    TextSize(10);
    text(382, 24, "Alpine Linux  /  ARM64");
    for (int i = 0; i < 3; i++) {
        short y = 42 + i * 70;
        Rect icon = {y + 17, 20, y + 49, 52};
        RGBColor gray = {0xb800, 0xb800, 0xb800};
        RGBForeColor(&gray);
        MoveTo(16, y);
        LineTo(510, y);
        ForeColor(blackColor);
        PlotIconID(&icon, atNone, ttNone, 201 + i);
        TextFont(0);
        TextSize(12);
        MoveTo(68, y + 28);
        DrawString(names[i]);
        TextFont(3);
        TextSize(10);
        if (i == 2) {
            text(68, y + 47, "Single-use shell. Keep secrets out.");
        } else {
            int pending = installed >= 0 && ((installed ^ desired) & (1 << i));
            const char *state = installed < 0 ? (offline ? "Unavailable" : "Checking...") :
                pending ? (available(i) ? "Remove next session" : "Install next session") :
                available(i) ? "Installed" : "Available";
            text(68, y + 47, state);
            if (versions[i][0] && TextWidth(versions[i], 0, strlen(versions[i])) < 120)
                text(188, y + 47, versions[i]);
        }
    }
    MoveTo(16, 252);
    LineTo(510, 252);
    text(18, 276, offline ? "Library offline. Changes could not be verified." :
        busy ? "Checking with the library..." : canUndo() ?
        "Changes saved for the next Software Center session." :
        "Install or remove apps for the next session.");
    text(18, 294, "Open runs an installed app now.");
    DrawControls(window);
    EndUpdate(window);
}

static void openApp(int row)
{
    ProcessSerialNumber psn;
    OSErr err;
    if (gt_running_process(creators[row], &psn)) {
        err = SetFrontProcess(&psn);
    } else {
        FSSpec app;
        FInfo info;
        err = gt_document_beside_me(names[row], &app);
        if (!err) err = FSpGetFInfo(&app, &info);
        if (!err && (info.fdType != 'APPL' || info.fdCreator != creators[row]))
            err = fnfErr;
        if (!err) {
            LaunchParamBlockRec lp;
            memset(&lp, 0, sizeof lp);
            lp.launchBlockID = extendedBlock;
            lp.launchEPBLength = extendedBlockLen;
            lp.launchControlFlags = launchContinue | launchNoFileFlags;
            lp.launchAppSpec = &app;
            err = LaunchApplication(&lp);
        }
    }
    if (err) gt_alert(kAlertNoteAlert, (ConstStringPtr)"\pCould not open this application.",
        (ConstStringPtr)"\pKeep the installed applications together in Linux Applications.");
}

static void choose(long cmd)
{
    int item = cmd & 65535;
    Str255 name;
    switch (cmd >> 16) {
    case 128:
        if (item == 1) gt_alert(kAlertNoteAlert, (ConstStringPtr)"\pSoftware Center",
            (ConstStringPtr)"\pUnclassic runs approved apps in an offline ARM64 Linux guest. Changes take effect next session.");
        else {
            GetMenuItemText(GetMenuHandle(128), item, name);
            OpenDeskAcc(name);
        }
        break;
    case 129: quit = 1; break;
    case 130: if (canUndo()) begin('0' + installed); break;
    }
    HiliteMenu(0);
}

static void mouse(EventRecord *event)
{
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
        if (!FindControl(p, hit, &control) || !TrackControl(control, p, NULL)) break;
        for (int i = 0; i < 3; i++)
            if (control == launch[i] && available(i)) openApp(i);
        if (control == undo && canUndo()) begin('0' + installed);
        for (int i = 0; i < 2; i++)
            if (control == change[i] && installed >= 0)
                begin('0' + (desired ^ (1 << i)));
        break;
    }
}

static ControlHandle button(short x, short y, short width, ConstStringPtr title)
{
    Rect bounds = {y, x, y + 21, x + width};
    return NewControl(window, &bounds, title, true, 0, 0, 1, pushButProc, 0);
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
    Rect r = {82, 56, 394, 584};
    window = NewCWindow(NULL, &r, (ConstStringPtr)"\pSoftware Center", true,
                        noGrowDocProc, (WindowPtr)-1, true, 0);
    if (!window) return 1;
    SetPort(window);
    readVersions();
    for (int i = 0; i < 3; i++) {
        launch[i] = button(436, 65 + 70 * i, 74, (ConstStringPtr)"\pOpen");
        if (!launch[i]) return 2;
        if (i < 2) {
            change[i] = button(336, 65 + 70 * i, 88, (ConstStringPtr)"\pInstall");
            if (!change[i]) return 2;
        }
    }
    undo = button(382, 268, 128, (ConstStringPtr)"\pUndo Changes");
    if (!undo) return 2;
    begin('?');
    while (!quit) {
        EventRecord e;
        if (WaitNextEvent(everyEvent, &e, busy ? 1 : 8, NULL)) {
            if (e.what == mouseDown) mouse(&e);
            if (e.what == keyDown && (e.modifiers & cmdKey))
                choose(MenuKey(e.message & charCodeMask));
            if (e.what == updateEvt && (WindowPtr)e.message == window) draw();
        }
        if (!quit) pollStore();
    }
    return 0;
}
