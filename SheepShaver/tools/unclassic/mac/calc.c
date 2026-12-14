#include "bridge.h"
#include "calc_protocol.h"
#include <stdio.h>

#ifdef UNCLASSIC_WEB
#include "web_keys.h"
#define WINDOW_TITLE "\pFirefox - UnClassic"
#define ABOUT_TITLE "\pUnClassic Web"
#define ABOUT_TEXT "\pFirefox on ARM64 Linux. Offline pages only. Use Navigate to reload a page or refresh the displayed image."
#define STATUS_PREFIX "Offline  /  ARM64"
#define READY_TEXT "Click a link or type in a field"
#else
#define WINDOW_TITLE "\pCalculator - UnClassic"
#define ABOUT_TITLE "\pUnClassic Calculator"
#define ABOUT_TEXT "\pA Linux calculator in a Macintosh window. Use Return for equals or Escape to clear."
#define STATUS_PREFIX "Wayland  /  ARM64"
#define READY_TEXT "Click buttons or type an expression"
#endif

static Calculator calc;
static WindowPtr window;
static int quit, attached;
static unsigned stalls;
static const char *failure;
// Match the colour client. Only the status strip lies outside the surface.
enum { footerHeight = 20 };
static Rect image = {0, 0, calcHeight, calcWidth};

static void refresh(void)
{
    SetPort(window);
    InvalRect(&window->portRect);
}

static void draw(void)
{
    char status[96];
    BitMap source = {(Ptr)calc.pixels, calcWidth / 8, {0, 0, calcHeight, calcWidth}};
    SetPort(window);
    BeginUpdate(window);
    EraseRect(&window->portRect);
    if (calc.revision)
        CopyBits(&source, &window->portBits, &source.bounds, &image, srcCopy, NULL);
    TextFont(3);
    TextSize(9);
    MoveTo(6, image.bottom + 14);
    const char *state = failure ? failure :
        (!calc.revision ? "Waiting for Linux..." :
         calc.count ? "Updating..." : READY_TEXT);
    sprintf(status, STATUS_PREFIX "    %lu    /    %s", (unsigned long)calc.revision, state);
    DrawText(status, 0, strlen(status));
    EndUpdate(window);
}

static void retire(void)
{
    if (attached) terminalSession('X');
    attached = 0;
    calc.count = 0;
}

static void stop(const char *reason)
{
    retire();
    failure = reason;
    DisableItem(GetMenuHandle(130), 0);
    refresh();
}

static void enqueue(const char *request)
{
    if (!attached || FrontWindow() != window) return;
    if (!addCommand(&calc, request)) SysBeep(1);
    else if (calc.count == 1) refresh();
}

/* The session is exclusive to this application. Keep commands queued until
 * each corresponding full reply is consumed, including across short writes. */
static void pump(void)
{
    if (!attached) return;
    for (int i = 0; i < 384; ++i) {
        UInt32 regs[4];
        const char *out = calc.commands[calc.head] + calc.sent;
        size_t remaining = calc.count ? strlen(out) : 0;
        int n = transfer(regs, remaining ? out : NULL, remaining);
        if (n < 0) { stop("Disconnected"); return; }
        if (!n) {
            if (calc.count && ++stalls >= 1800) stop("Timed out");
            return;
        }
        stalls = 0;
        if (remaining) {
            calc.sent += n;
        } else {
            int result = receiveReply(&calc, (const char *)(regs + 1), n);
            if (result < 0) { stop("Invalid reply"); return; }
            if (result) { refresh(); return; }
        }
    }
}

static void choose(long cmd)
{
    short item = cmd & 65535;
    Str255 name;
    switch (cmd >> 16) {
    case 128:
        if (item == 1)
            gt_alert(kAlertNoteAlert, (ConstStringPtr)ABOUT_TITLE, (ConstStringPtr)ABOUT_TEXT);
        else {
            GetMenuItemText(GetMenuHandle(128), item, name);
            OpenDeskAcc(name);
        }
        break;
    case 129: quit = 1; break;
    case 130:
#ifdef UNCLASSIC_WEB
        if (item == 1) enqueue("UW KEY back 0\n");
        if (item == 2) enqueue("UW KEY forward 0\n");
        if (item == 3) enqueue("UW KEY home 0\n");
        if (item == 4) enqueue("UW KEY reload 0\n");
        if (item == 6) enqueue("UW GET 0 0\n");
#else
        if (item == 1) enqueue("UW KEY clear 0\n");
        if (item == 2) enqueue("UW GET 0 0\n");
#endif
        break;
    }
    HiliteMenu(0);
}

static void mouse(EventRecord *e)
{
    WindowPtr w;
    Point p = e->where;
    switch (FindWindow(p, &w)) {
    case inMenuBar: choose(MenuSelect(p)); break;
    case inSysWindow: SystemClick(e, w); break;
    case inDrag: DragWindow(w, p, &qd.screenBits.bounds); break;
    case inGoAway: if (TrackGoAway(w, p)) quit = 1; break;
    case inContent:
        if (FrontWindow() != w) SelectWindow(w);
        else if (w == window && calc.revision) {
            SetPort(window);
            GlobalToLocal(&p);
            if (PtInRect(p, &image)) {
                char request[commandSize];
                sprintf(request, "UW CLICK %d %d\n", p.h-image.left, p.v-image.top);
                enqueue(request);
            }
        }
        break;
    }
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
    Rect r = {0, 0, calcHeight + footerHeight, calcWidth};
    /* Leave room for both the title bar and the open Control Strip on
     * the 640 by 480 product desktop. */
    OffsetRect(&r, (qd.screenBits.bounds.right - r.right) / 2,
               7 + (qd.screenBits.bounds.bottom - r.bottom) / 2);
    window = NewWindow(NULL, &r, (ConstStringPtr)WINDOW_TITLE,
                       true, noGrowDocProc, (WindowPtr)-1, true, 0);
    if (!window) return 1;
    attached = terminalSession('T');
    if (!attached) stop("Disconnected");
    else addCommand(&calc, "UW GET 0 0\n");
    while (!quit) {
        EventRecord e;
        if (WaitNextEvent(everyEvent, &e, calc.count ? 1 : 12, NULL)) {
            switch (e.what) {
            case mouseDown: mouse(&e); break;
            case keyDown:
            case autoKey:
                if (e.modifiers & 0x100) {
                    if (e.what == keyDown) choose(MenuKey(e.message & charCodeMask));
                } else {
#ifdef UNCLASSIC_WEB
                    const char *name = webKey(e.message & charCodeMask, e.modifiers);
#else
                    const char *name = calcKey(e.message & charCodeMask);
#endif
                    if (name) {
                        char request[commandSize];
                        sprintf(request, "UW KEY %s 0\n", name);
                        enqueue(request);
                    }
                }
                break;
            case updateEvt:
                if ((WindowPtr)e.message == window) draw();
                break;
            }
        }
        if (!quit) pump();
    }
    retire();
    return 0;
}
