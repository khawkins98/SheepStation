#include "bridge.h"
#include "screen.h"

static Screen grid;
static WindowPtr terminal;
static int cell, height, ascent, quit, offline;
static char queue[128];
static size_t queued;

static void paintGrid(void)
{
    SetPort(terminal);
    BeginUpdate(terminal);
    EraseRect(&terminal->portRect);
    for (int i = 0; i < rows; ++i) {
        MoveTo(8, 8 + i * height + ascent);
        DrawText(grid.text[i], 0, cols);
    }
    if (!offline) {
        Rect cursor;
        int x = 8 + cell * grid.x, y = 8 + height * grid.y;
        SetRect(&cursor, x, y, x + cell, y + height);
        InvertRect(&cursor);
    }
    EndUpdate(terminal);
}

static void refresh(void)
{
    SetPort(terminal);
    InvalRect(&terminal->portRect);
}

static void disconnect(void)
{
    offline = 1;
    queued = 0;
    SetWTitle(terminal, (ConstStringPtr)"\pUnclassic TTY - Disconnected");
    refresh();
}

static int pump(void)
{
    if (offline) return 0;
    UInt32 regs[4];
    if (queued) {
        int n = transfer(regs, queue, queued);
        if (n < 0) { disconnect(); return 0; }
        queued -= n;
        memmove(queue, queue + n, queued);
    }
    int dirty = 0;
    for (int i = 0; i < 96; ++i) {
        int n = transfer(regs, NULL, 0);
        if (n < 0) { disconnect(); return 0; }
        if (!n) break;
        unsigned char *p = (unsigned char *)(regs + 1);
        for (int j = 0; j < n; ++j) feed(&grid, p[j]);
        dirty = 1;
    }
    if (dirty) refresh();
    return dirty || queued;
}

/* Enqueue complete sequences so a full queue cannot split an arrow key. */
static void key(unsigned char c)
{
    if (offline || FrontWindow() != terminal) return;
    if (c >= 28 && c <= 31) {
        if (queued + 3 > sizeof queue) { SysBeep(1); return; }
        queue[queued++] = 27;
        queue[queued++] = '[';
        queue[queued++] = "DCAB"[c - 28];
    } else if (c < 128) {
        if (queued == sizeof queue) { SysBeep(1); return; }
        queue[queued++] = c == 8 ? 127 : c;
    }
}

static void choose(long cmd)
{
    short item = cmd & 65535;
    Str255 name;
    switch (cmd >> 16) {
    case 128:
        if (item == 1)
            gt_alert(kAlertNoteAlert, (ConstStringPtr)"\pUnclassic TTY",
                (ConstStringPtr)"\pAn 80 by 24 ASCII console for a disposable ARM64 Linux guest. Do not enter secrets.");
        else {
            GetMenuItemText(GetMenuHandle(128), item, name);
            OpenDeskAcc(name);
        }
        break;
    case 129: quit = 1; break;
    case 130:
        if (item == 1) { clearScreen(&grid); refresh(); }
        if (item == 2) key(3);
        break;
    }
    HiliteMenu(0);
}

static void mouse(EventRecord *e)
{
    WindowPtr w;
    switch (FindWindow(e->where, &w)) {
    case inMenuBar: choose(MenuSelect(e->where)); break;
    case inSysWindow: SystemClick(e, w); break;
    case inDrag: DragWindow(w, e->where, &qd.screenBits.bounds); break;
    case inGoAway: if (TrackGoAway(w, e->where)) quit = 1; break;
    case inContent: SelectWindow(w); break;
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
    Rect r = {60, 36, 160, 136};
    terminal = NewWindow(NULL, &r, (ConstStringPtr)"\pUnclassic TTY - Linux ARM64",
                         false, noGrowDocProc, (WindowPtr)-1, true, 0);
    if (!terminal) return 1;
    SetPort(terminal);
    TextFont(4); /* Monaco */
    TextSize(9);
    FontInfo f;
    GetFontInfo(&f);
    cell = CharWidth('M');
    height = f.ascent + f.descent + f.leading;
    ascent = f.ascent;
    SizeWindow(terminal, cols * cell + 16, rows * height + 16, false);
    clearScreen(&grid);
    ShowWindow(terminal);

    int attached = terminalSession('T');
    if (!attached) disconnect();
    int active = 1;
    while (!quit) {
        EventRecord e;
        if (WaitNextEvent(everyEvent, &e, active ? 1 : 4, NULL)) {
            switch (e.what) {
            case mouseDown: mouse(&e); break;
            case keyDown:
            case autoKey:
                if (e.modifiers & 0x100) {
                    if (e.what == keyDown) choose(MenuKey(e.message & charCodeMask));
                } else key(e.message & charCodeMask);
                break;
            case updateEvt:
                if ((WindowPtr)e.message == terminal) paintGrid();
                break;
            }
        }
        if (!quit) active = pump();
    }
    if (attached) terminalSession('X');
    return 0;
}
