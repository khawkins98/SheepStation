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
#ifdef UNCLASSIC_SHELL
        /* Group adjacent cells so ordinary lines still cost one DrawText.
         * Dark variants keep all eight ANSI inks visible on white paper. */
        static RGBColor palette[] = {
            {0,0,0}, {46000,4000,4000}, {0,29000,8000}, {34000,21000,0},
            {5000,13000,42000}, {34000,6000,32000}, {0,26000,28000}, {25000,25000,25000}
        };
        for (int first = 0, end; first < cols; first = end) {
            unsigned char ink = grid.ink[i][first];
            for (end = first + 1; end < cols && grid.ink[i][end] == ink; ++end) {}
            RGBForeColor(&palette[ink]);
            MoveTo(8 + cell * first, 8 + i * height + ascent);
            DrawText(grid.text[i], first, end - first);
        }
#else
        MoveTo(8, 8 + i * height + ascent);
        DrawText(grid.text[i], 0, cols);
#endif
    }
#ifdef UNCLASSIC_SHELL
    ForeColor(blackColor);
#endif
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
#ifdef UNCLASSIC_SHELL
    SetWTitle(terminal, (ConstStringPtr)"\pTerminal - Session ended (Command-Q to close)");
#else
    SetWTitle(terminal, (ConstStringPtr)"\pUnclassic TTY - Disconnected");
#endif
    refresh();
}

#ifdef UNCLASSIC_SHELL
extern pascal OSErr GetFrontProcess(ProcessSerialNumber *);
static int foreground(void)
{
    ProcessSerialNumber here, current;
    Boolean same = false;
    return FrontWindow() == terminal && !GetCurrentProcess(&here) &&
        !GetFrontProcess(&current) && !SameProcess(&here, &current, &same) && same;
}

// ASCII input cannot encode these native menu tracking markers. The
// supervisor consumes both so neither can ever reach the Linux shell.
static int tracking(unsigned char state)
{
    UInt32 regs[4];
    return !offline && transfer(regs, (const char *)&state, 1) == 1;
}
#endif

static int pump(void)
{
    if (offline) return 0;
    UInt32 regs[4];
#ifdef UNCLASSIC_SHELL
    if (queued && !foreground()) queued = 0;
#endif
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
#ifdef UNCLASSIC_SHELL
    if (!foreground()) return;
#endif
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
#ifdef UNCLASSIC_SHELL
        /* Send the same single byte as the physical key. Only the
         * foreground PTY program knows whether this is a shell prompt. */
        if (item == 3) key(9);
        if (item == 4) key(18);
        if (item == 5) key(12);
#endif
        break;
    }
    HiliteMenu(0);
}

static void mouse(EventRecord *e)
{
    WindowPtr w;
    switch (FindWindow(e->where, &w)) {
    case inMenuBar: {
#ifdef UNCLASSIC_SHELL
        int held = tracking(0xfe);
#endif
        choose(MenuSelect(e->where));
#ifdef UNCLASSIC_SHELL
        if (held && !tracking(0xff)) disconnect();
#endif
        break;
    }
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
#ifdef UNCLASSIC_SHELL
    /* The standalone console shares tty.r but has no Readline setup. */
    AppendMenu(GetMenuHandle(130), (ConstStringPtr)"\pComplete Word/T;Search History/R;Redraw Line/L");
#endif
    DrawMenuBar();
    Rect r = {60, 36, 160, 136};
#ifdef UNCLASSIC_SHELL
    ConstStringPtr title = (ConstStringPtr)"\pTerminal - Alpine Linux (offline)";
#else
    ConstStringPtr title = (ConstStringPtr)"\pUnclassic TTY - Linux ARM64";
#endif
#ifdef UNCLASSIC_SHELL
    terminal = NewCWindow(NULL, &r, title,
#else
    terminal = NewWindow(NULL, &r, title,
#endif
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
    if (!attached) {
#ifdef UNCLASSIC_SHELL
        /* The bridge deliberately gives no reason for refusing a session.
         * Do not report the launch limit for a missing or busy service. */
        const char *help =
            "Terminal could not start a Linux shell.\r\n\r\n"
            "Press Command-Q to close this window. If Terminal stays unavailable,\r\n"
            "save your work, stop sharing and shut down from Finder.\r\n"
            "Open the workspace again to start a new session.";
        while (*help) feed(&grid, *help++);
#endif
        disconnect();
    }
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
