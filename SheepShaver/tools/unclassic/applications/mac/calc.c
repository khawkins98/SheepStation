#include "bridge.h"
#include "calc_protocol.h"
#include <stdio.h>

#ifdef UNCLASSIC_WEB
#include "web_keys.h"
#ifdef UNCLASSIC_MANAGED
#include "profile.h"
#include "shortcut.h"
static Str31 appTitle;
// The isolated editor reuses the W transport. Only the managed
// template determines document behavior from the validated slot.
#define DOCUMENT_CLIENT (SLOT != 'W' && SLOT != 'C')
enum { editorFile = 133, editorEdit = 134 };
// Finder identity and the versioned profile must agree before the first
// transaction. Neither authenticates Classic code to the host.
static int readProfile(void)
{
    ProcessSerialNumber me = {0, kCurrentProcess};
    ProcessInfoRec info = {0};
    info.processInfoLength = sizeof info;
    if (GetProcessInformation(&me, &info) != noErr) return 0;
    Handle profile = Get1Resource('UPrf', 128);
    if (!profile) return 0;
    Size length = GetHandleSize(profile);
    const AppProfile *app = matchProfile(info.processSignature, *profile, length);
    if (!app) return 0;
    managedSlot = app->record[1];
    static const char suffix[] = " - UnClassic";
    size_t n = strlen(app->name);
    if (n + sizeof suffix > sizeof appTitle) return 0;
    appTitle[0] = n + sizeof suffix - 1;
    memcpy(appTitle + 1, app->name, n);
    memcpy(appTitle + 1 + n, suffix, sizeof suffix - 1);
    return 1;
}
#define WINDOW_TITLE appTitle
#define ABOUT_TITLE (SLOT=='W' ? (ConstStringPtr)"\pUnClassic Web" : \
    SLOT=='C' ? (ConstStringPtr)"\pUnClassic Calculator" : appTitle)
#define ABOUT_TEXT (SLOT=='W' ? "\pFirefox on ARM64 Linux. Offline pages only." : \
    SLOT=='C' ? "\pUse Return for equals or Escape to clear." : \
    SLOT=='P' ? "\p2048 on ARM64 Linux. Use arrow keys to play, Command-N for New Game, Command-Z to Undo." : \
    "\pShared offline Linux session. File and Edit send standard shortcuts. Linux home is temporary. Shared disk changes may persist.")
#define STATUS_PREFIX (SLOT=='W' ? "Offline  /  QuickTime RGB" : "Wayland  /  ARM64")
#define READY_TEXT (SLOT=='W' ? "Click a link or type in a field" : \
    SLOT=='C' ? "Click buttons or type an expression" : \
    SLOT=='P' ? "Arrow keys move tiles  /  Command-N for New Game" : \
    "Home clears on quit. Use File > Open Volume Sharing...")
#elif defined(UNCLASSIC_EDITOR)
#ifdef UNCLASSIC_LIBRARY
#include "library.h"
#else
#define WINDOW_TITLE "\pMousepad - UnClassic"
#define ABOUT_TITLE "\pUnClassic Mousepad"
#define ABOUT_TEXT "\pMousepad on ARM64 Linux. Offline experiment. Files exist only in this temporary Linux session."
#define STATUS_PREFIX "Linux  /  Mousepad"
#define READY_TEXT "Temporary files only"
#endif
#else
#define WINDOW_TITLE "\pFirefox - UnClassic"
#define ABOUT_TITLE "\pUnClassic Web"
#define ABOUT_TEXT "\pFirefox on ARM64 Linux. Offline pages only. Use Navigate to reload a page or refresh the displayed image."
#define STATUS_PREFIX "Offline  /  QuickTime RGB"
#define READY_TEXT "Click a link or type in a field"
#endif
#else
#define WINDOW_TITLE "\pCalculator - UnClassic"
#define ABOUT_TITLE "\pUnClassic Calculator"
#define ABOUT_TEXT "\pA Linux calculator in a Macintosh window. Use Return for equals or Escape to clear."
#define STATUS_PREFIX "Wayland  /  ARM64"
#define READY_TEXT "Click buttons or type an expression"
#endif

#if defined(UNCLASSIC_MANAGED) || defined(UNCLASSIC_EDITOR)
#include "editor_keys.h"
#endif
#ifdef UNCLASSIC_EDITOR
#define DOCUMENT_CLIENT 1
enum { editorFile = 129, editorEdit = 130 };
#define END_MESSAGE "Session ended  /  Command-Q to close"
#elif defined(UNCLASSIC_MANAGED)
#define END_MESSAGE (DOCUMENT_CLIENT ? "Session ended  /  Command-Q to close" : "Disconnected")
#else
#define END_MESSAGE "Disconnected"
#endif

static Calculator calc;
static WindowPtr window;
static int quit, attached;
enum { W=512,H=384 };
static Rect bounds={0,0,H,W};
#include "wrapper.h"
#include "receive.h"
static Receiver receiver;
static UInt32 drawn;
static int busy;
#ifdef UNCLASSIC_INPUT_POLL
#include "input_poll.h"
static InputPoll inputPoll;
#endif
static const char *failure;
// QuickDraw and hit testing share the same 1:1 surface. The Window
// Manager draws the Platinum frame outside the content port.
enum { footerHeight = 20 };
static Rect image = {0, 0, calcHeight, calcWidth};

static void refresh(void)
{
    SetPort(window);
    InvalRect(&window->portRect);
}

static void refreshFrame(void)
{
    // At 1:1, frame coordinates are local window coordinates. Never
    // restrict CopyBits itself: updateEvt may also expose older pixels.
    _Static_assert((int)FrameWidth == calcWidth && (int)FrameHeight == calcHeight, "1:1 image required");
    SetPort(window);
    Rect footer = {image.bottom, 0, window->portRect.bottom, image.right};
    FrameDamage d = receiver.damage;
    Rect changed = {d.top, d.left, d.bottom, d.right};
    // Even an empty frame needs a draw credit. If both rectangles are
    // obscured, preserve the old full-window update for visible slivers.
    if (!RectInRgn(&footer, window->visRgn) &&
        (!d.right || !RectInRgn(&changed, window->visRgn))) {
        refresh();
        return;
    }
    if (d.right) InvalRect(&changed);
    InvalRect(&footer);
}

static void draw(void)
{
    char status[128];

    SetPort(window);
    BeginUpdate(window);
    Rect footer = {image.bottom, 0, window->portRect.bottom, image.right};
    EraseRect(&footer);
    if (calc.revision)
        CopyBits((BitMap *)*wrapMap, &window->portBits, &bounds, &image, srcCopy, NULL);
    TextFont(3);
    TextSize(9);
    MoveTo(6, image.bottom + 14);
    const char *state = failure ? failure :
        (!calc.revision ? "Waiting for Linux..." :
         calc.count ? "Updating..." : READY_TEXT);
    sprintf(status, "%s    %lu    /    %s", STATUS_PREFIX, (unsigned long)calc.revision, state);
    DrawText(status, 0, strlen(status));
    EndUpdate(window);
    // Return credit once per completed QuickDraw update. This is not a
    // display timestamp. Occluded windows can withhold credit indefinitely.
    if (attached && calc.revision != drawn) {
        char ack[commandSize];
        sprintf(ack, "UW ACK %lu 0\n", (unsigned long)calc.revision);
        if (addCommand(&calc, ack)) drawn=calc.revision;
        else quit=1;
    }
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
#ifdef UNCLASSIC_MANAGED
    if (DOCUMENT_CLIENT) {
        MenuHandle file = GetMenuHandle(editorFile);
        for (int i = 1; i <= 13; i++) if (i != 9) DisableItem(file, i);
        DisableItem(GetMenuHandle(editorEdit), 0);
    } else if (SLOT == 'C') DisableItem(GetMenuHandle(132), 0);
    else
#endif
    DisableItem(GetMenuHandle(130), 0);
#ifdef UNCLASSIC_FIREFOX
    if (SLOT == 'W') DisableItem(GetMenuHandle(131), 0);
#endif
    refresh();
}

static int front(void) {
    ProcessSerialNumber here,active;
    Boolean same=false;
    return FrontWindow()==window && !GetCurrentProcess(&here) &&
        !GetFrontProcess(&active) && !SameProcess(&here,&active,&same) && same;
}

static void revoke(void) {
#ifdef UNCLASSIC_INPUT_POLL
    inputPoll.remaining = 0;
#endif
    if (!attached || !grant) return;
    if (!terminalSession('D')) {stop(END_MESSAGE);return;}
    // Only draw credits and the startup request may cross a focus switch.
    size_t kept=0;
    for (size_t i=0;i<calc.count;i++) {
        char *line=calc.commands[(calc.head+i)%maxCommands];
        if (!strncmp(line,"UW ACK ",7)||!strncmp(line,"UW GET ",7)) {
            memmove(calc.commands[(calc.head+kept)%maxCommands],line,strlen(line)+1);
            kept++;
        }
    }
    calc.count=kept;
}

static void enqueue(const char *request) {
    if (!attached || !drawn || !front()) return;
    // A real user event is the only way to reacquire the foreground grant.
    if (!grant && !terminalSession('A'))return;
    if (calc.count>=maxCommands-1 || !addCommand(&calc,request))SysBeep(1);
}

#ifdef UNCLASSIC_GROUP_FIREFOX
#include "group_read.h"
static int grouped, getSent;

// Private Mixed Mode routine for managed Firefox only. Save D2..D7,
// push the Pascal string from 28(sp) and a dummy return slot. Each
// FE67 result goes to the guest buffer at 40(sp), stride 28. D7 tags
// the part. Stop unless D0 says exactly 24 bytes. No host pointer ABI.
static UInt16 groupStub[] = {
    0x48e7, 0x3f00, 0x2f2f, 0x001c, 0x42a7, 0x7e00, 0x7000, 0xfe67,
    0x226f, 0x0028, 0x48d1, 0x007f, 0x0c80, 0x5543, 0x0018, 0x6640,
    0x7e01, 0x7000, 0xfe67, 0x226f, 0x0028, 0x48e9, 0x007f, 0x001c,
    0x0c80, 0x5543, 0x0018, 0x6628, 0x7e02, 0x7000, 0xfe67, 0x226f,
    0x0028, 0x48e9, 0x007f, 0x0038, 0x0c80, 0x5543, 0x0018, 0x6610,
    0x7e03, 0x7000, 0xfe67, 0x226f, 0x0028, 0x48e9, 0x007f, 0x0054,
    0x508f, 0x4cdf, 0x00fc, 0x4e75,
};

static int readGroup(unsigned char out[groupBytes])
{
    if (!gt_host_present()) return -1;
    Str255 msg;
    msg[0] = 22;
    memcpy(msg+1, "[UNCLASSIC2]WB", 14);
    memcpy(msg+15, &generation, 4);
    memcpy(msg+19, &grant, 4);
    // A Mixed Mode failure can leave the destination untouched.
    struct { UInt32 before; ReadPart parts[groupParts]; UInt32 after; } result =
        {0x11223344, {{0}}, 0xdeadbeef};
    CallUniversalProc((UniversalProcPtr)(void *)groupStub,0x3f1,msg,result.parts);
    if (result.before!=0x11223344 || result.after!=0xdeadbeef) return -1;
    return unpackGroup(out,result.parts);
}
#else
enum { grouped = 0 };
#endif

static void pump(void) {
    if (!attached) return;
    static UInt32 ping;
    UInt32 regs[4];
    if (grant && !front()) revoke();
    if (!attached) return;
    if ((UInt32)(TickCount()-ping)>120) {
        int n=transfer(regs,"UW PING 0\n",10);
        if(n<0){stop(END_MESSAGE);return;}
        if(n)ping=TickCount();
    }
    for (unsigned i=0;calc.count && i<8;i++) {
        const char *out=calc.commands[calc.head];
        int n=transfer(regs,out,strlen(out));
        if(n<0){stop(END_MESSAGE);return;}
        if(!n)break;
#ifdef UNCLASSIC_INPUT_POLL
        // Firefox is the only worker timed with the shorter Sway interval.
        if (SLOT == 'W' && grant) startInputPoll(&inputPoll, out, TickCount());
#endif
#ifdef UNCLASSIC_GROUP_FIREFOX
        if (grouped && !strcmp(out,"UW GET 0 0\n")) getSent = 1;
#endif
        calc.head=(calc.head+1)%maxCommands;
        calc.count--;
    }
    busy=0;
    UInt32 start=TickCount();
    // Bound a burst even if guest ticks stop. Yield to Toolbox events
    // between bursts without sleeping a full tick while data is ready.
    // Keep the 1536-byte tick check and 24576-byte maximum even when
    // a single Mixed Mode call returns eight legacy payloads.
#ifdef UNCLASSIC_GROUP_FIREFOX
    if (grouped && !getSent) return;
    unsigned char group[groupBytes];
#endif
    for (unsigned i=0;i<2048;i+=grouped?8:1) {
        if (i && !(i%128) && TickCount()!=start) {busy=1;return;}
        const unsigned char *data = (const unsigned char *)(regs+1);
        int n;
#ifdef UNCLASSIC_GROUP_FIREFOX
        if (grouped) {
            n = readGroup(group);
            data = group;
        } else
#endif
            n = transfer(regs,NULL,0);
        if(n<0){stop(END_MESSAGE);return;}
        if (!n) return;
        int editor=0;
#ifdef UNCLASSIC_MANAGED
        editor=DOCUMENT_CLIENT;
#endif
        int result=feed(&receiver,&callerPixels[0][0],data,n,editor);
        if(result==editorClosed){quit=1;return;}
        if(result<0){stop("Invalid frame");return;}
        if(result) {
#ifdef UNCLASSIC_INPUT_POLL
            // Any complete frame ends the burst. It need not be a reply
            // to this input. Only draw() grants another frame credit.
            inputPoll.remaining = 0;
#endif
            calc.revision=receiver.seq;
            refreshFrame();
            return;
        }
    }
    busy=1;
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
#ifdef DOCUMENT_CLIENT
    case editorFile:
        if (!DOCUMENT_CLIENT) break;
        if (item == 1) enqueue("UW KEY new 0\n");
        if (item == 2) enqueue("UW KEY window 0\n");
        if (item == 3) enqueue("UW KEY open 0\n");
        if (item == 5) enqueue("UW KEY save 0\n");
        if (item == 6) enqueue("UW KEY saveas 0\n");
        if (item == 8) enqueue("UW KEY close 0\n");
        if (item == 9) {
            if (attached) enqueue("UW KEY quit 0\n");
            else quit=1;
        }
#ifdef UNCLASSIC_MANAGED
        if (item == 13) openVolumeSharing();
        if (item == 11 && gt_confirm((ConstStringPtr)"\pDisconnect this Linux application?",
            (ConstStringPtr)"\pUnsaved changes may be lost. Use Quit to let the application offer to save.",
            (ConstStringPtr)"\pDisconnect", (ConstStringPtr)"\pCancel")) quit=1;
#else
        if (item == 11 && gt_confirm((ConstStringPtr)"\pDiscard this temporary Linux session?",
            (ConstStringPtr)"\pLinux home files will be lost. Shared disk changes may persist.",
            (ConstStringPtr)"\pDiscard", (ConstStringPtr)"\pCancel")) quit=1;
#endif
        break;
    case editorEdit:
        if (!DOCUMENT_CLIENT) break;
        if (item == 1) enqueue("UW KEY undo 0\n");
        if (item == 3) enqueue("UW KEY cut 0\n");
        if (item == 4) enqueue("UW KEY copy 0\n");
        if (item == 5) enqueue("UW KEY paste 0\n");
        if (item == 6) enqueue("UW KEY all 0\n");
        if (item == 8) enqueue("UW KEY find 0\n");
        if (item == 10) enqueue("UW GET 0 0\n");
        break;
#endif
#ifndef UNCLASSIC_EDITOR
    case 129: quit=1;break;
#ifdef UNCLASSIC_FIREFOX
    case 131:
        if (SLOT != 'W') break;
        if (item == 1) enqueue("UW KEY undo 0\n");
        if (item == 3) enqueue("UW KEY cut 0\n");
        if (item == 4) enqueue("UW KEY copy 0\n");
        if (item == 5) enqueue("UW KEY paste 0\n");
        if (item == 6) enqueue("UW KEY all 0\n");
        if (item == 8) enqueue("UW KEY find 0\n");
        if (item == 9) enqueue("UW KEY next 0\n");
        break;
#endif
#ifdef UNCLASSIC_MANAGED
    case 132:
        if (SLOT != 'C') break;
        if (item == 1) enqueue("UW KEY clear 0\n");
        if (item == 2) enqueue("UW GET 0 0\n");
        break;
#endif
    case 130:
#ifdef UNCLASSIC_WEB
        if (SLOT != 'W') break;
        if (item == 1) enqueue("UW KEY back 0\n");
        if (item == 2) enqueue("UW KEY forward 0\n");
        if (item == 3) enqueue("UW KEY home 0\n");
        if (item == 4) enqueue("UW KEY reload 0\n");
        if (item == 6) enqueue("UW GET 0 0\n");
        if (item == 7) enqueue("UW KEY location 0\n");
#else
        if (item == 1) enqueue("UW KEY clear 0\n");
        if (item == 2) enqueue("UW GET 0 0\n");
#endif
        break;
#endif
    }
    HiliteMenu(0);
}

static void mouse(EventRecord *e)
{
    WindowPtr w;
    Point p = e->where;
    switch (FindWindow(p, &w)) {
    case inMenuBar: {
        // MenuSelect can withhold cooperative time from both applications.
        // Never block on the transport or prevent File > Quit on failure.
        UInt32 regs[4];
        int tracking=attached && drawn && front() && (grant || terminalSession('A'))
            && transfer(regs,"UW MENU 1\n",10)==10;
        long choice=MenuSelect(p);
        // A modal command can stall the other Classic event loops too.
        // An app switch ends tracking immediately. MENU 0 still needs the
        // foreground grant, so release it only after notifying the relay.
        int keptFocus=front();
        if (keptFocus) choose(choice);
        else HiliteMenu(0);
        if(tracking && attached && grant && transfer(regs,"UW MENU 0\n",10)!=10)stop(END_MESSAGE);
        if (!keptFocus || !front()) revoke();
        break;
    }
    case inSysWindow: SystemClick(e, w); break;
    case inDrag: DragWindow(w, p, &qd.screenBits.bounds); break;
    case inGoAway:
        if (TrackGoAway(w, p)) {
#ifdef DOCUMENT_CLIENT
            /* Let Linux offer to save before retiring a document, or quit 2048. */
            if (DOCUMENT_CLIENT && attached) {
                enqueue(SLOT == 'P' ? "UW KEY quit 0\n" : "UW KEY close 0\n");
                break;
            }
#endif
            quit = 1;
        }
        break;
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

static const char *keyName(unsigned char ch, unsigned modifiers, char literal[2])
{
    (void)literal;
    (void)modifiers;
#ifdef DOCUMENT_CLIENT
    if (DOCUMENT_CLIENT) {
#if defined(UNCLASSIC_LIBRARY) || defined(UNCLASSIC_MANAGED)
        return editorKey(ch, modifiers, 1, literal);
#else
        return editorKey(ch, modifiers, 0, literal);
#endif
    }
#endif
#ifdef UNCLASSIC_WEB
    if (SLOT == 'W') return webKey(ch, modifiers);
#endif
    return calcKey(ch);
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
#ifdef UNCLASSIC_LIBRARY
    if (!loadTitle()) return 1;
#endif
#ifdef UNCLASSIC_MANAGED
    if (!readProfile()) return 1;
    Handle bar = GetNewMBar(SLOT == 'W' ? 128 : SLOT == 'C' ? 132 : 133);
    if (!bar) return 1;
    SetMenuBar(bar);
    // Ristretto is a viewer. Do not promise document creation or editing.
    if (SLOT == 'R') {
        MenuHandle file = GetMenuHandle(editorFile);
        MenuHandle edit = GetMenuHandle(editorEdit);
        DisableItem(file, 1);
        DisableItem(file, 2);
        DisableItem(file, 5);
        DisableItem(file, 6);
        DisableItem(edit, 1);
        DisableItem(edit, 3);
        DisableItem(edit, 4);
        DisableItem(edit, 5);
        DisableItem(edit, 6);
        DisableItem(edit, 8);
    }
    // 2048 is a game: keep New Game, Quit, Undo, and Refresh Image active.
    if (SLOT == 'P') {
        MenuHandle file = GetMenuHandle(editorFile);
        MenuHandle edit = GetMenuHandle(editorEdit);
        SetMenuItemText(file, 1, (ConstStringPtr)"\pNew Game");
        DisableItem(file, 2);
        DisableItem(file, 3);
        DisableItem(file, 5);
        DisableItem(file, 6);
        DisableItem(file, 8);
        DisableItem(file, 13);
        DisableItem(edit, 3);
        DisableItem(edit, 4);
        DisableItem(edit, 5);
        DisableItem(edit, 6);
        DisableItem(edit, 8);
    }
#else
    SetMenuBar(GetNewMBar(128));
#endif
    AppendResMenu(GetMenuHandle(128), 'DRVR');
    DrawMenuBar();
    Rect r = {0, 0, calcHeight + footerHeight, calcWidth};
    /* Leave room for both the title bar and the open Control Strip on
     * the 640 by 480 product desktop. */
    short left = SLOT=='W' ? 8 : qd.screenBits.bounds.right-r.right-8;
#ifdef UNCLASSIC_MANAGED
    // Keep an exposed edge to click when switching between adjacent
    // documents, even on the minimum 640 by 480 desktop.
    if (DOCUMENT_CLIENT) {
        short column = SLOT == 'M' ? 1 : SLOT == 'A' ? 2 : SLOT == 'G' ? 3 :
                       SLOT == 'R' ? 4 : SLOT == 'L' ? 5 : 6;
        left = 8 + column * (left - 8) / 7;
    }
#endif
    OffsetRect(&r, left, 7 + (qd.screenBits.bounds.bottom - r.bottom) / 2);
    window = NewCWindow(NULL, &r, (ConstStringPtr)WINDOW_TITLE,
                       true, noGrowDocProc, (WindowPtr)-1, true, 0);
    if (!window) return 1;
    wrapResult=tryWrapping();
    if(wrapResult){closeWrapping();return 2;}
    attached = terminalSession('T');
#ifdef UNCLASSIC_GROUP_FIREFOX
    if (attached && SLOT=='W') {
        UInt32 reply[4];
        // An older host rejects Q before consuming any stream data.
        grouped = transact(reply,'Q',NULL,0)==0 && reply[1]==0x55435731;
        if (grouped) MakeDataExecutable(groupStub,sizeof groupStub);
    }
#endif
    if (!attached) stop(END_MESSAGE);
    else addCommand(&calc, "UW GET 0 0\n");
    while (!quit) {
        EventRecord e;
        UInt32 sleepTicks = attached ? (busy ? 0 : 1) : 12;
#ifdef UNCLASSIC_INPUT_POLL
        if (sleepTicks == 1 && grant && inputPoll.remaining &&
            pollForInput(&inputPoll, TickCount())) sleepTicks = 0;
#endif
        if (WaitNextEvent(everyEvent, &e, sleepTicks, NULL)) {
            switch (e.what) {
            case activateEvt:
                if ((WindowPtr)e.message==window && !(e.modifiers & activeFlag) && attached)
                    revoke();
                break;
            case osEvt:
                if ((e.message >> 24)==suspendResumeMessage && !(e.message & resumeFlag))revoke();
                break;
            case mouseDown: mouse(&e); break;
            case keyDown:
            case autoKey:
                if (e.modifiers & 0x100) {
#ifdef UNCLASSIC_FIREFOX
                    // MenuKey sees a character only. Never reinterpret a modified
                    // shortcut (including right Shift/Option/Control) as plain Cmd.
                    if (e.what == keyDown && !(e.modifiers & 0xfa00) && front())
#else
                    if (e.what == keyDown)
#endif
                        choose(MenuKey(e.message & charCodeMask));
                } else {
                    char literal[2];
                    const char *name = keyName(e.message & charCodeMask, e.modifiers, literal);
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
    closeWrapping();
    return 0;
}
