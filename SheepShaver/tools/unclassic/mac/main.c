#include "bridge.h"
#include "frame.h"
#include <stdio.h>

typedef struct {
    WindowPtr window;
    Frame frame;
} Scene;
static Scene scenes[2], *pending;
static int quit, scale;
static Rect canvas, content;
static const char *failure;
static char request[64], line[8212];
static size_t sent, used;
static unsigned stalledPolls;

static Scene *lookup(WindowPtr w)
{
    for (int i = 0; i < 2; ++i)
        if (w == scenes[i].window) return scenes + i;
    return NULL;
}

static void refresh(Scene *s)
{
    SetPort(s->window);
    InvalRect(&content);
}

static void draw(Scene *s)
{
    char caption[96];
    Frame *f = &s->frame;
    BitMap source = {(Ptr)f->pixels, 32, {0, 0, 128, 256}};
    Rect edge = canvas;
    SetPort(s->window);
    BeginUpdate(s->window);
    EraseRect(&content);
    InsetRect(&edge, -1, -1);
    FrameRect(&edge);
    if (f->revision)
        CopyBits(&source, &s->window->portBits, &source.bounds, &canvas, srcCopy, NULL);
    TextFont(3);
    TextSize(9);
    MoveTo(9, canvas.bottom + 16);
    const char *status = failure ? failure :
        (!f->revision ? "Waiting for Linux..." :
         pending == s ? "Rendering..." : "Click to stamp");
    sprintf(caption, "Linux ARM64    /    %lu    /    %s", (unsigned long)f->revision, status);
    DrawText(caption, 0, strlen(caption));
    EndUpdate(s->window);
}

static void submit(Scene *s, const char *verb, int x, int y)
{
    if (!s || pending || failure) return;
    sprintf(request, "UC %d %s %d %d\n", s == scenes ? 1 : 2, verb, x, y);
    sent = used = 0;
    pending = s;
    stalledPolls = 0;
    refresh(s);
}

static void stop(const char *reason)
{
    failure = reason;
    pending = NULL;
    refresh(scenes);
    refresh(scenes + 1);
}

/* Only one reply may be in flight. Changing focus never changes the
 * destination of an outstanding frame. Retain the last good image on EOF. */
static void pump(void)
{
    if (failure) return;
    for (int calls = 0; calls < 96; ++calls) {
        UInt32 regs[4];
        int writing = pending && request[sent];
        int n = transfer(regs, writing ? request + sent : NULL,
                         writing ? strlen(request + sent) : 0);
        if (n < 0) { stop("Disconnected"); return; }
        /* Menu tracking and window dragging suspend the event loop.
         * Count unsuccessful attempts, never time spent away from it. */
        if (!n) {
            if (pending && ++stalledPolls >= 1800) stop("Timed out");
            return;
        }
        stalledPolls = 0;
        if (writing) {
            sent += n;
            continue;
        }
        const char *bytes = (const char *)(regs + 1);
        for (int i = 0; i < n; ++i) {
            if (bytes[i] == '\n') {
                if (!pending || i != n-1 ||
                    !decode(&pending->frame, pending == scenes ? 1 : 2, line, used)) {
                    stop("Invalid reply");
                    return;
                }
                refresh(pending);
                pending = NULL;
                if (!scenes[1].frame.revision) submit(scenes + 1, "GET", 0, 0);
                return;
            }
            if (used == sizeof line) { stop("Reply too long"); return; }
            line[used++] = bytes[i];
        }
    }
}

static void enable(int menu, int item, int active)
{
    if (active) EnableItem(GetMenuHandle(menu), item);
    else DisableItem(GetMenuHandle(menu), item);
}

static void menus(void)
{
    Scene *s = lookup(FrontWindow());
    int idle = s && !failure && !pending;
    enable(129, 1, s != NULL && !pending);
    enable(129, 3, !pending);
    enable(130, 1, idle && s->frame.undo);
    enable(131, 0, idle);
    CheckItem(GetMenuHandle(131), 2, s && s->frame.inverted);
    for (int i = 0; i < 2; ++i)
        CheckItem(GetMenuHandle(132), i + 1, s == &scenes[i]);
}

static void choose(long cmd)
{
    Scene *s = lookup(FrontWindow());
    short item = cmd & 65535;
    Str255 name;
    switch (cmd >> 16) {
    case 128:
        if (item == 1)
            gt_alert(kAlertNoteAlert, (ConstStringPtr)"\pUnclassic",
                (ConstStringPtr)"\pThe images are drawn by a companion Linux program. Click a scene to stamp it, or use the Scene menu.");
        else {
            GetMenuItemText(GetMenuHandle(128), item, name);
            OpenDeskAcc(name);
        }
        break;
    case 129:
        /* Finish consuming the reply so a subsequent launch cannot
         * inherit the tail of a frame, even after the last window hides. */
        if (pending) break;
        if (item == 1 && s) HideWindow(s->window);
        if (item == 3) quit = 1;
        break;
    case 130:
        if (s && s->frame.undo) submit(s, "UNDO", 0, 0);
        break;
    case 131:
        if (item == 1) submit(s, "STEP", 0, 0);
        if (item == 2) submit(s, "INVERT", 0, 0);
        if (item == 4) submit(s, "RESET", 0, 0);
        break;
    case 132:
        if (item == 1 || item == 2) {
            ShowWindow(scenes[item-1].window);
            SelectWindow(scenes[item-1].window);
        }
        break;
    }
    HiliteMenu(0);
}

static void mouse(EventRecord *e)
{
    WindowPtr w;
    Point p = e->where;
    switch (FindWindow(p, &w)) {
    case inMenuBar:
        menus();
        choose(MenuSelect(p));
        break;
    case inSysWindow: SystemClick(e, w); break;
    case inDrag: DragWindow(w, p, &qd.screenBits.bounds); break;
    case inGoAway:
        if (!pending && TrackGoAway(w, p)) HideWindow(w);
        break;
    case inContent:
        if (FrontWindow() != w) SelectWindow(w);
        else {
            SetPort(w);
            GlobalToLocal(&p);
            if (PtInRect(p, &canvas))
                submit(lookup(w), "STAMP", (p.h-canvas.left)/scale, (p.v-canvas.top)/scale);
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
    int width = qd.screenBits.bounds.right, height = qd.screenBits.bounds.bottom;
    scale = width >= 800 && height >= 580 ? 2 : 1;
    SetRect(&canvas, 9, 9, 9 + 256*scale, 9 + 128*scale);
    SetRect(&content, 0, 0, canvas.right + 9, canvas.bottom + 22);
    for (int i = 1; i >= 0; --i) {
        Rect r = content;
        OffsetRect(&r, i ? width-r.right-36 : 36, i ? height-r.bottom-24 : 56);
        scenes[i].window = NewWindow(NULL, &r,
            (ConstStringPtr)(i ? "\pOrbit - Unclassic" : "\pSunrise - Unclassic"),
            true, noGrowDocProc, (WindowPtr)-1, true, 0);
        if (!scenes[i].window) return 1;
    }
    submit(scenes, "GET", 0, 0);
    while (!quit) {
        EventRecord e;
        if (WaitNextEvent(everyEvent, &e, pending ? 1 : 12, NULL)) {
            Scene *s;
            switch (e.what) {
            case mouseDown: mouse(&e); break;
            case keyDown:
                if (e.modifiers & 0x100) {
                    menus();
                    choose(MenuKey(e.message & charCodeMask));
                }
                break;
            case updateEvt:
                s = lookup((WindowPtr)e.message);
                if (s) draw(s);
                break;
            }
        }
        pump();
    }
    return 0;
}
