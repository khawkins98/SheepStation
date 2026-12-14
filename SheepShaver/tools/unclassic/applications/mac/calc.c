#include "bridge.h"
#include <stdio.h>

#ifdef UNCLASSIC_MANAGED
#include <AppleEvents.h>
#include "profile.h"
#include "shortcut.h"

extern pascal Boolean IsWindowCollapsed(WindowPtr window);

static ParsedProfile profile;
static Str255 appTitle, aboutTitle, aboutText;
static char statusPrefix[32], readyText[80], endMessage[48];
static Uc3Session session;
static WindowPtr window;
static int quit, paused, mouseDownInImage;
static int claimedCmdVkey = -1;
static uint8_t mouseButtons;
static uint16_t lastModifiers;
static Point lastMousePt = {-1, -1};
static uint32_t revision, drawn;
static int forceRefresh;
static const char *failure;
static uint8_t clipIoBuf[UC3_CLIP_MAX_BYTES];
static uint8_t clipMacBuf[UC3_CLIP_MAX_BYTES];

enum { initialW = 512, initialH = 384, footerHeight = 20 };
static Rect bounds = {0, 0, initialH, initialW};
static Rect image = {0, 0, initialH, initialW};
#include "wrapper.h"
static Uc3Surface surface;

#define DOCUMENT_CLIENT ((profile.caps & UC_PROF_CAP_DOCUMENT) != 0)
enum { editorFile = 133, editorEdit = 134 };

static void setPstr(Str255 dst, const char *src)
{
    size_t n = strlen(src);
    if (n > 255u) n = 255u;
    dst[0] = (unsigned char)n;
    memcpy(dst + 1, src, n);
}

static int readProfile(void)
{
    ProcessSerialNumber me = {0, kCurrentProcess};
    ProcessInfoRec info = {0};
    info.processInfoLength = sizeof info;
    if (GetProcessInformation(&me, &info) != noErr) return 0;

    Handle h = Get1Resource('UPrf', 128);
    if (!h) return 0;
    HLock(h);
    Size length = GetHandleSize(h);
    int ok = (length > 0) && parseAppProfile(info.processSignature, *h, (size_t)length, &profile);
    HUnlock(h);
    ReleaseResource(h);
    if (!ok) return 0;

    char tmp[128];
    sprintf(tmp, "%s - UnClassic", profile.title);
    setPstr(appTitle, tmp);

    if (profile.legacy_slot == 'W') {
        setPstr(aboutTitle, "UnClassic Web");
        setPstr(aboutText, "Firefox on ARM64 Linux. Offline pages only.");
        strcpy(statusPrefix, "Offline  /  QuickTime RGB");
        strcpy(readyText, "Click a link or type in a field");
    } else if (profile.legacy_slot == 'C') {
        setPstr(aboutTitle, "UnClassic Calculator");
        setPstr(aboutText, "Use Return for equals or Escape to clear.");
        strcpy(statusPrefix, "Wayland  /  ARM64");
        strcpy(readyText, "Click buttons or type an expression");
    } else if (profile.legacy_slot == 'P') {
        sprintf(tmp, "UnClassic %s", profile.title);
        setPstr(aboutTitle, tmp);
        setPstr(aboutText, "2048 on ARM64 Linux. Use arrow keys to play, Command-N for New Game, Command-Z to Undo.");
        strcpy(statusPrefix, "Wayland  /  ARM64");
        strcpy(readyText, "Arrow keys move tiles  /  Command-N for New Game");
    } else {
        sprintf(tmp, "UnClassic %s", profile.title);
        setPstr(aboutTitle, tmp);
        if (profile.caps & UC_PROF_CAP_VOLUME_SHARE) {
            setPstr(aboutText, "Shared offline Linux session. File and Edit send standard shortcuts. Linux home is temporary. Shared disk changes may persist.");
            strcpy(readyText, "Home clears on quit. Use File > Open Volume Sharing...");
        } else {
            setPstr(aboutText, "Isolated Linux application session. File and Edit send standard shortcuts.");
            strcpy(readyText, "Drag bottom-right corner to resize");
        }
        strcpy(statusPrefix, "Wayland  /  ARM64");
    }
    strcpy(endMessage, (profile.caps & UC_PROF_CAP_DOCUMENT)
                           ? "Session ended  /  Command-Q to close"
                           : "Disconnected");
    return 1;
}

static void refresh(void)
{
    SetPort(window);
    InvalRect(&window->portRect);
}

static void refreshFrame(const Rect *changed)
{
    SetPort(window);
    Rect footer = {image.bottom, 0, window->portRect.bottom, image.right};
    if (!RectInRgn(&footer, window->visRgn) &&
        (EmptyRect(changed) || !RectInRgn(changed, window->visRgn))) {
        refresh();
        return;
    }
    if (!EmptyRect(changed)) InvalRect(changed);
    InvalRect(&footer);
}

static void drawGrowClipped(void)
{
    Rect growClip = {
        window->portRect.bottom - 15,
        window->portRect.right - 15,
        window->portRect.bottom,
        window->portRect.right
    };
    RgnHandle saved = NewRgn();
    if (!saved) return;
    GetClip(saved);
    ClipRect(&growClip);
    DrawGrowIcon(window);
    SetClip(saved);
    DisposeRgn(saved);
}

static void draw(void)
{
    char status[160];

    SetPort(window);
    BeginUpdate(window);
    Rect footer = {image.bottom, 0, window->portRect.bottom, image.right};
    EraseRect(&footer);
    if (revision && surface.pixMap)
        CopyBits((BitMap *)*surface.pixMap, &window->portBits, &bounds, &image, srcCopy, NULL);

    /* Clip status text short of the 15x15 grow box so narrow windows never overlap it. */
    Rect textClip = {image.bottom, 0, window->portRect.bottom, image.right - 17};
    RgnHandle saved = NewRgn();
    if (saved) {
        GetClip(saved);
        ClipRect(&textClip);
    }
    TextFont(3);
    TextSize(9);
    MoveTo(6, image.bottom + 14);
    const char *state = failure ? failure :
        (!revision ? "Waiting for Linux..." :
         paused ? "Paused" : readyText);
    sprintf(status, "%s    %lu    /    %s", statusPrefix, (unsigned long)revision, state);
    DrawText(status, 0, (short)strlen(status));
    if (saved) {
        SetClip(saved);
        DisposeRgn(saved);
    }
    drawGrowClipped();
    EndUpdate(window);

    if (session.attached && revision && revision != drawn) {
        if (uc3_present(&session, revision)) drawn = revision;
        else {
            failure = endMessage;
            session.attached = 0u;
            quit = 1;
        }
    }
}

static void retire(void)
{
    if (session.attached) {
        if (session.grant) {
            uc3_input_release_all(&session, UC3_RELEASE_DETACH);
            uc3_focus(&session, 0);
        }
        uc3_close(&session);
    }
    mouseDownInImage = 0;
    mouseButtons = 0u;
    lastModifiers = 0u;
}

static void stop(const char *reason)
{
    retire();
    failure = reason;
    if (profile.legacy_slot == 'C') {
        DisableItem(GetMenuHandle(132), 0);
    } else if (profile.caps & UC_PROF_CAP_BROWSER) {
        DisableItem(GetMenuHandle(130), 0);
        DisableItem(GetMenuHandle(131), 0);
    } else {
        MenuHandle file = GetMenuHandle(editorFile);
        for (int i = 1; i <= 13; i++) {
            if (i != 9 && i != 11) DisableItem(file, i);
        }
        DisableItem(GetMenuHandle(editorEdit), 0);
    }
    refresh();
}

static int front(void)
{
    ProcessSerialNumber here, active;
    Boolean same = false;
    return FrontWindow() == window && !GetCurrentProcess(&here) &&
           !GetFrontProcess(&active) && !SameProcess(&here, &active, &same) && same;
}

static void revoke(uint16_t reason)
{
    mouseDownInImage = 0;
    mouseButtons = 0u;
    lastModifiers = 0u;
    claimedCmdVkey = -1;
    lastMousePt.h = -1;
    lastMousePt.v = -1;
    if (!session.attached || !session.grant) return;
    uc3_input_release_all(&session, reason);
    if (!uc3_focus(&session, 0)) stop(endMessage);
}

static int ensureFocus(void)
{
    if (!session.attached || !front()) return 0;
    if (session.grant) return 1;
    return uc3_focus(&session, 1);
}

static void syncModifiers(uint16_t mods)
{
    if (!session.attached || !session.grant) return;
    if (mods != lastModifiers) {
        lastModifiers = mods;
        uc3_input_modifiers(&session, mods);
    }
}

static void sendShortcutKey(uint8_t mac_vkey, uint16_t modifiers, uint8_t ch)
{
    if (!ensureFocus()) return;
    if (!uc3_input_key(&session, UC3_INPUT_KEY_DOWN, mac_vkey, 0u, modifiers, ch)) return;
    uc3_input_key(&session, UC3_INPUT_KEY_UP, mac_vkey, 0u, 0u, ch);
    lastModifiers = 0u;
}

static void handleCopyOrCut(int is_cut)
{
    if (!ensureFocus()) return;
    uc3_clipboard_arm_copy(&session);
    sendShortcutKey(is_cut ? 0x07u : 0x08u, UC3_MOD_CMD, is_cut ? 'x' : 'c');
}

static void handlePaste(void)
{
    if (!ensureFocus()) return;
    Handle scrap = NewHandle(0);
    if (scrap) {
        long offset = 0;
        long len = GetScrap(scrap, 'TEXT', &offset);
        if (len > 0) {
            HLock(scrap);
            size_t utf8Len = uc3_macroman_to_utf8((const uint8_t *)*scrap, (size_t)len,
                                                  clipIoBuf, sizeof clipIoBuf);
            HUnlock(scrap);
            uc3_clipboard_put(&session, (uint32_t)(uintptr_t)clipIoBuf, (uint32_t)utf8Len);
        }
        DisposeHandle(scrap);
    }
    sendShortcutKey(0x09u, UC3_MOD_CMD, 'v');
}

static void handleClipReady(void)
{
    uint32_t written = 0u, total = 0u;
    if (!uc3_clipboard_get(&session, (uint32_t)(uintptr_t)clipIoBuf,
                           (uint32_t)sizeof clipIoBuf, &written, &total)) {
        return;
    }
    if (written == 0u) return;
    size_t macLen = uc3_utf8_to_macroman(clipIoBuf, written, clipMacBuf, sizeof clipMacBuf);
    ZeroScrap();
    PutScrap((long)macLen, 'TEXT', (Ptr)clipMacBuf);
}

static int applyResize(uint16_t imgW, uint16_t imgH, int notify_host)
{
    uint8_t depth = detectScreenDepth();
    uint16_t maxW = uc3_max_width_for_depth(depth);
    if (imgW < UC3_MIN_WIDTH) imgW = UC3_MIN_WIDTH;
    if (imgW > maxW) imgW = maxW;
    if (imgH < UC3_MIN_HEIGHT) imgH = UC3_MIN_HEIGHT;
    if (imgH > UC3_MAX_HEIGHT) imgH = UC3_MAX_HEIGHT;

    if (imgW == surface.width && imgH == surface.height && depth == surface.depth) {
        SizeWindow(window, (short)imgW, (short)(imgH + footerHeight), true);
        return 1;
    }

    Uc3Surface nextSurface;
    if (createWrappedSurface(imgW, imgH, depth, &nextSurface) != 0) {
        SysBeep(1);
        return 0;
    }

    if (notify_host && session.attached) {
        if (!uc3_resize(&session, (uint32_t)(uintptr_t)nextSurface.pixels, nextSurface.bufLen,
                        imgW, imgH, nextSurface.rowBytes, depth)) {
            disposeWrappedSurface(&nextSurface);
            if (session.last_error == uc3_make_err(UC3_ERR_DISCONNECTED) ||
                session.last_error == 0u) {
                stop(endMessage);
            } else {
                SysBeep(1);
            }
            return 0;
        }
    }

    /* Dispose old GWorld + backing buffer only AFTER Resize switches the host. */
    disposeWrappedSurface(&surface);
    surface = nextSurface;
    bounds = (Rect){0, 0, (short)imgH, (short)imgW};
    image = (Rect){0, 0, (short)imgH, (short)imgW};
    SizeWindow(window, (short)imgW, (short)(imgH + footerHeight), true);
    refresh();
    return 1;
}

static void pump(void)
{
    if (!session.attached) return;
    if (session.grant && !front()) revoke(UC3_RELEASE_FOCUS_LOSS);
    if (!session.attached) return;

    int shouldPause = IsWindowCollapsed(window) || EmptyRgn(window->visRgn);
    if (shouldPause != paused) {
        if (shouldPause && session.grant) revoke(UC3_RELEASE_FOCUS_LOSS);
        if (!uc3_pause(&session, shouldPause)) {
            stop(endMessage);
            return;
        }
        paused = shouldPause;
        if (!paused) {
            forceRefresh = 1;
            refresh();
        }
    }
    if (paused) return;

    Uc3AcquireResult acq;
    if (!uc3_acquire(&session, forceRefresh, &acq)) {
        stop(endMessage);
        return;
    }
    forceRefresh = 0;

    if (acq.flags & UC3_ACQ_CLOSED) {
        if (!revision) stop(endMessage);
        else quit = 1;
        return;
    }
    if (acq.flags & UC3_ACQ_RESIZED) {
        applyResize(acq.resize_w, acq.resize_h, 1);
        forceRefresh = 1;
        return;
    }
    if (acq.flags & UC3_ACQ_CLIP_READY) {
        handleClipReady();
    }
    if (acq.flags & UC3_ACQ_FRAME) {
        revision = acq.revision;
        Rect changed;
        if (acq.flags & UC3_ACQ_FULL) {
            changed = image;
        } else {
            changed = (Rect){(short)acq.top, (short)acq.left,
                             (short)acq.bottom, (short)acq.right};
            if (!SectRect(&changed, &image, &changed)) changed = image;
        }
        refreshFrame(&changed);
    }
}

static void choose(long cmd)
{
    short item = (short)(cmd & 65535);
    Str255 name;
    switch (cmd >> 16) {
    case 128:
        if (item == 1)
            gt_alert(kAlertNoteAlert, (ConstStringPtr)aboutTitle, (ConstStringPtr)aboutText);
        else {
            GetMenuItemText(GetMenuHandle(128), item, name);
            OpenDeskAcc(name);
        }
        break;
    case 129:
        if (item == 1) quit = 1;
        break;
    case 130:
        if (item == 1) sendShortcutKey(0x7Bu, UC3_MOD_OPTION, 28);
        else if (item == 2) sendShortcutKey(0x7Cu, UC3_MOD_OPTION, 29);
        else if (item == 3) sendShortcutKey(0x73u, UC3_MOD_OPTION, 1);
        else if (item == 4) sendShortcutKey(0x0Fu, UC3_MOD_CMD, 'r');
        else if (item == 6) forceRefresh = 1;
        else if (item == 7) sendShortcutKey(0x25u, UC3_MOD_CMD, 'l');
        break;
    case 131:
        if (item == 1) sendShortcutKey(0x06u, UC3_MOD_CMD, 'z');
        else if (item == 3) handleCopyOrCut(1);
        else if (item == 4) handleCopyOrCut(0);
        else if (item == 5) handlePaste();
        else if (item == 6) sendShortcutKey(0x00u, UC3_MOD_CMD, 'a');
        else if (item == 8) sendShortcutKey(0x03u, UC3_MOD_CMD, 'f');
        else if (item == 9) sendShortcutKey(0x05u, UC3_MOD_CMD, 'g');
        break;
    case 132:
        if (item == 1) sendShortcutKey(0x35u, 0u, 27);
        else if (item == 2) forceRefresh = 1;
        break;
    case editorFile:
        if (item == 1) sendShortcutKey(0x2Du, UC3_MOD_CMD, 'n');
        else if (item == 2) sendShortcutKey(0x2Du, UC3_MOD_CMD | UC3_MOD_SHIFT, 'n');
        else if (item == 3) sendShortcutKey(0x1Fu, UC3_MOD_CMD, 'o');
        else if (item == 5) sendShortcutKey(0x01u, UC3_MOD_CMD, 's');
        else if (item == 6) sendShortcutKey(0x01u, UC3_MOD_CMD | UC3_MOD_SHIFT, 's');
        else if (item == 8) sendShortcutKey(0x0Du, UC3_MOD_CMD, 'w');
        else if (item == 9) {
            if (session.attached && DOCUMENT_CLIENT) sendShortcutKey(0x0Cu, UC3_MOD_CMD, 'q');
            else quit = 1;
        } else if (item == 11 && gt_confirm(
            (ConstStringPtr)"\pDisconnect this Linux application?",
            (ConstStringPtr)"\pUnsaved changes may be lost. Use Quit to let the application offer to save.",
            (ConstStringPtr)"\pDisconnect", (ConstStringPtr)"\pCancel")) {
            quit = 1;
        } else if (item == 13 && (profile.caps & UC_PROF_CAP_VOLUME_SHARE)) {
            openVolumeSharing();
        }
        break;
    case editorEdit:
        if (item == 1) sendShortcutKey(0x06u, UC3_MOD_CMD, 'z');
        else if (item == 3) handleCopyOrCut(1);
        else if (item == 4) handleCopyOrCut(0);
        else if (item == 5) handlePaste();
        else if (item == 6) sendShortcutKey(0x00u, UC3_MOD_CMD, 'a');
        else if (item == 8) sendShortcutKey(0x03u, UC3_MOD_CMD, 'f');
        else if (item == 10) forceRefresh = 1;
        break;
    }
    HiliteMenu(0);
}

static void clampPointToImage(Point *p)
{
    if (p->h < image.left) p->h = image.left;
    if (p->h >= image.right) p->h = image.right - 1;
    if (p->v < image.top) p->v = image.top;
    if (p->v >= image.bottom) p->v = image.bottom - 1;
}

static void mouse(EventRecord *e)
{
    WindowPtr w;
    Point p = e->where;
    switch (FindWindow(p, &w)) {
    case inMenuBar: {
        int tracking = session.attached && front() && ensureFocus();
        if (tracking) {
            uc3_input_release_all(&session, UC3_RELEASE_MENU);
            lastModifiers = 0u;
            mouseDownInImage = 0;
            mouseButtons = 0u;
            if (!uc3_input_menu(&session, 1)) tracking = 0;
        }
        long choice = MenuSelect(p);
        int keptFocus = front();
        if (keptFocus) choose(choice);
        else HiliteMenu(0);
        if (tracking && session.attached && session.grant && !uc3_input_menu(&session, 0))
            stop(endMessage);
        if (!keptFocus || !front()) revoke(UC3_RELEASE_FOCUS_LOSS);
        break;
    }
    case inSysWindow:
        SystemClick(e, w);
        break;
    case inDrag:
        if (session.grant) {
            lastModifiers = 0u;
            uc3_input_release_all(&session, UC3_RELEASE_FOCUS_LOSS);
        }
        DragWindow(w, p, &qd.screenBits.bounds);
        break;
    case inGrow:
        if (w == window) {
            if (session.grant) {
                lastModifiers = 0u;
                uc3_input_release_all(&session, UC3_RELEASE_FOCUS_LOSS);
            }
            uint8_t depth = detectScreenDepth();
            short maxW = (short)uc3_max_width_for_depth(depth);
            short scrW = (short)(qd.screenBits.bounds.right - qd.screenBits.bounds.left - 16);
            short scrH = (short)(qd.screenBits.bounds.bottom - qd.screenBits.bounds.top - 40);
            if (scrW < maxW) maxW = scrW;
            if (maxW < 256) maxW = 256;
            short maxH = (short)UC3_MAX_HEIGHT + footerHeight;
            if (scrH < maxH) maxH = scrH;
            if (maxH < 192) maxH = 192;
            Rect limitRect = {192, 256, maxH, maxW};
            long newSize = GrowWindow(w, p, &limitRect);
            if (newSize) {
                short newW = (short)(newSize & 0xFFFF);
                short newH = (short)((newSize >> 16) & 0xFFFF);
                if (newW < 256) newW = 256;
                if (newW > maxW) newW = maxW;
                if (newH < 192) newH = 192;
                if (newH > maxH) newH = maxH;
                applyResize((uint16_t)newW, (uint16_t)(newH - footerHeight), 1);
            }
        }
        break;
    case inGoAway:
        if (TrackGoAway(w, p)) {
            if (DOCUMENT_CLIENT && session.attached) {
                sendShortcutKey(profile.legacy_slot == 'P' ? 0x0Cu : 0x0Du, UC3_MOD_CMD,
                                profile.legacy_slot == 'P' ? 'q' : 'w');
                break;
            }
            quit = 1;
        }
        break;
    case inContent:
        if (FrontWindow() != w) {
            SelectWindow(w);
        } else if (w == window && session.attached && !paused) {
            SetPort(window);
            GlobalToLocal(&p);
            if (PtInRect(p, &image) && ensureFocus()) {
                uint16_t rawMods = (uint16_t)(e->modifiers & 0xFF00u);
                int rightClick = ((rawMods & (UC3_MOD_CONTROL | UC3_MOD_RIGHT_CONTROL)) != 0u) &&
                                 ((rawMods & UC3_MOD_CMD) == 0u);
                syncModifiers(rightClick
                                  ? (uint16_t)(rawMods & ~(UC3_MOD_CONTROL | UC3_MOD_RIGHT_CONTROL))
                                  : rawMods);
                if (p.h != lastMousePt.h || p.v != lastMousePt.v) {
                    lastMousePt = p;
                    uc3_input_pointer(&session, UC3_INPUT_POINTER_MOVE,
                                      (uint16_t)p.h, (uint16_t)p.v, mouseButtons);
                }
                mouseButtons = rightClick ? UC3_BTN_RIGHT : UC3_BTN_LEFT;
                mouseDownInImage = 1;
                if (!uc3_input_pointer(&session, UC3_INPUT_POINTER_BUTTON,
                                       (uint16_t)p.h, (uint16_t)p.v, mouseButtons)) {
                    if (session.last_error == uc3_make_err(UC3_ERR_DISCONNECTED) ||
                        session.last_error == 0u) {
                        stop(endMessage);
                    }
                }
            }
        }
        break;
    }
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
    SetEventMask(everyEvent);
    MakeDataExecutable(stub, sizeof stub);
    AEInstallEventHandler(kCoreEventClass, kAEOpenApplication,
                          NewAEEventHandlerUPP(onOpenAppAE), 0, false);
    AEInstallEventHandler(kCoreEventClass, kAEQuitApplication,
                          NewAEEventHandlerUPP(onQuitAE), 0, false);

    if (!readProfile()) return 1;

    short mbarID = (profile.legacy_slot == 'C') ? 132 :
                   (profile.caps & UC_PROF_CAP_BROWSER) ? 128 : 133;
    Handle bar = GetNewMBar(mbarID);
    if (!bar) return 1;
    SetMenuBar(bar);

    if (mbarID == 133) {
        MenuHandle file = GetMenuHandle(editorFile);
        MenuHandle edit = GetMenuHandle(editorEdit);
        if (!(profile.caps & UC_PROF_CAP_VOLUME_SHARE)) DisableItem(file, 13);
        if (profile.legacy_slot == 'R') {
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
        } else if (profile.legacy_slot == 'P') {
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
        } else if (!(profile.caps & UC_PROF_CAP_DOCUMENT)) {
            DisableItem(file, 1);
            DisableItem(file, 2);
            DisableItem(file, 3);
            DisableItem(file, 5);
            DisableItem(file, 6);
            DisableItem(file, 8);
        }
    }
    AppendResMenu(GetMenuHandle(128), 'DRVR');
    DrawMenuBar();

    if (initQuickTime() != 0) {
        closeQuickTime();
        return 2;
    }
    uint8_t depth = detectScreenDepth();
    if (createWrappedSurface(initialW, initialH, depth, &surface) != 0) {
        closeQuickTime();
        return 2;
    }

    Rect r = {0, 0, initialH + footerHeight, initialW};
    short left = (profile.caps & UC_PROF_CAP_BROWSER)
                     ? 8
                     : (short)(qd.screenBits.bounds.right - r.right - 8);
    if (profile.legacy_slot && profile.legacy_slot != 'W' && profile.legacy_slot != 'C') {
        char s = profile.legacy_slot;
        short column = s == 'M' ? 1 : s == 'A' ? 2 : s == 'G' ? 3 :
                       s == 'R' ? 4 : s == 'L' ? 5 : 6;
        left = (short)(8 + column * (left - 8) / 7);
    }
    if (left < 8) left = 8;
    OffsetRect(&r, left, (short)(7 + (qd.screenBits.bounds.bottom - r.bottom) / 2));
    window = NewCWindow(NULL, &r, (ConstStringPtr)appTitle, true, documentProc,
                        (WindowPtr)-1, true, 0);
    if (!window) {
        disposeWrappedSurface(&surface);
        closeQuickTime();
        return 1;
    }

    if (!uc3_open(&session, (uint32_t)(uintptr_t)surface.pixels, surface.bufLen,
                  surface.width, surface.height, surface.rowBytes, depth, profile.app_id)) {
        stop(endMessage);
    } else {
        forceRefresh = 1;
    }

    while (!quit) {
        EventRecord e;
        UInt32 sleepTicks = (session.attached && !paused) ? (mouseDownInImage ? 0u : 1u) : 12u;
        if (WaitNextEvent(everyEvent, &e, sleepTicks, NULL)) {
            switch (e.what) {
            case activateEvt:
                if ((WindowPtr)e.message == window) {
                    if (e.modifiers & activeFlag) {
                        if (session.attached && !paused && front()) ensureFocus();
                    } else {
                        revoke(UC3_RELEASE_FOCUS_LOSS);
                    }
                    SetPort(window);
                    Rect growRect = {
                        window->portRect.bottom - 15, window->portRect.right - 15,
                        window->portRect.bottom, window->portRect.right
                    };
                    InvalRect(&growRect);
                }
                break;
            case osEvt:
                if ((e.message >> 24) == suspendResumeMessage) {
                    if (!(e.message & resumeFlag)) revoke(UC3_RELEASE_SUSPEND);
                    else if (session.attached && !paused && front()) ensureFocus();
                }
                break;
            case mouseDown:
                mouse(&e);
                break;
            case mouseUp:
                if (mouseDownInImage) {
                    mouseDownInImage = 0;
                    mouseButtons = 0u;
                    if (session.attached && !paused && front() && session.grant) {
                        Point mp = e.where;
                        SetPort(window);
                        GlobalToLocal(&mp);
                        clampPointToImage(&mp);
                        lastMousePt = mp;
                        uc3_input_pointer(&session, UC3_INPUT_POINTER_BUTTON,
                                          (uint16_t)mp.h, (uint16_t)mp.v, 0u);
                    }
                }
                break;
            case keyDown:
            case autoKey: {
                uint8_t vkey = (uint8_t)((e.message & keyCodeMask) >> 8);
                uint8_t ch = (uint8_t)(e.message & charCodeMask);
                uint16_t mods = (uint16_t)(e.modifiers & 0xFF00u);
                if (mods & cmdKey) {
                    if (e.what == keyDown && !(mods & 0xFA00u) && front()) {
                        long choice = MenuKey(ch);
                        if (choice >> 16) {
                            claimedCmdVkey = (int)vkey;
                            choose(choice);
                            break;
                        }
                    }
                }
                if (session.attached && !paused && front() && ensureFocus()) {
                    syncModifiers(mods);
                    if (!uc3_input_key(&session, UC3_INPUT_KEY_DOWN, vkey,
                                       (e.what == autoKey) ? 1u : 0u, mods, ch)) {
                        if (session.last_error == uc3_make_err(UC3_ERR_DISCONNECTED) ||
                            session.last_error == 0u) {
                            stop(endMessage);
                        }
                    }
                }
                break;
            }
            case keyUp: {
                uint8_t vkey = (uint8_t)((e.message & keyCodeMask) >> 8);
                uint8_t ch = (uint8_t)(e.message & charCodeMask);
                uint16_t mods = (uint16_t)(e.modifiers & 0xFF00u);
                if ((int)vkey == claimedCmdVkey) {
                    claimedCmdVkey = -1;
                } else if (session.attached && !paused && front() && session.grant) {
                    syncModifiers(mods);
                    uc3_input_key(&session, UC3_INPUT_KEY_UP, vkey, 0u, mods, ch);
                }
                break;
            }
            case updateEvt:
                if ((WindowPtr)e.message == window) draw();
                break;
            case kHighLevelEvent:
                AEProcessAppleEvent(&e);
                break;
            }
        }
        if (!quit && session.attached && !paused && front() && session.grant) {
            syncModifiers((uint16_t)(e.modifiers & 0xFF00u));
            Point mp;
            SetPort(window);
            GetMouse(&mp);
            if (mouseDownInImage) {
                clampPointToImage(&mp);
                if (mp.h != lastMousePt.h || mp.v != lastMousePt.v) {
                    lastMousePt = mp;
                    uc3_input_pointer(&session, UC3_INPUT_POINTER_MOVE,
                                      (uint16_t)mp.h, (uint16_t)mp.v, mouseButtons);
                }
            } else if (PtInRect(mp, &image)) {
                if (mp.h != lastMousePt.h || mp.v != lastMousePt.v) {
                    lastMousePt = mp;
                    uc3_input_pointer(&session, UC3_INPUT_POINTER_MOVE,
                                      (uint16_t)mp.h, (uint16_t)mp.v, 0u);
                }
            }
        }
        if (!quit) pump();
    }
    retire();
    disposeWrappedSurface(&surface);
    closeQuickTime();
    return 0;
}

#else /* Legacy UnclassicWeb / UnclassicCalc retained until Phase 3 dead-code retirement */
#include "calc_protocol.h"

#ifdef UNCLASSIC_WEB
#include "web_keys.h"
#define WINDOW_TITLE "\pFirefox - UnClassic"
#define ABOUT_TITLE "\pUnClassic Web"
#define ABOUT_TEXT "\pFirefox on ARM64 Linux. Offline pages only. Use Navigate to reload a page or refresh the displayed image."
#define STATUS_PREFIX "Offline  /  QuickTime RGB"
#define READY_TEXT "Click a link or type in a field"
#else
#define WINDOW_TITLE "\pCalculator - UnClassic"
#define ABOUT_TITLE "\pUnClassic Calculator"
#define ABOUT_TEXT "\pA Linux calculator in a Macintosh window. Use Return for equals or Escape to clear."
#define STATUS_PREFIX "Wayland  /  ARM64"
#define READY_TEXT "Click buttons or type an expression"
#endif

#define END_MESSAGE "Disconnected"

static Calculator calc;
static WindowPtr window;
static int quit, attached;
enum { W = 512, H = 384 };
static Rect bounds = {0, 0, H, W};
#include "wrapper.h"
#include "receive.h"
static Receiver receiver;
static UInt32 drawn;
static int busy;
static const char *failure;
enum { footerHeight = 20 };
static Rect image = {0, 0, calcHeight, calcWidth};

static void refresh(void)
{
    SetPort(window);
    InvalRect(&window->portRect);
}

static void refreshFrame(void)
{
    _Static_assert((int)FrameWidth == calcWidth && (int)FrameHeight == calcHeight, "1:1 image required");
    SetPort(window);
    Rect footer = {image.bottom, 0, window->portRect.bottom, image.right};
    FrameDamage d = receiver.damage;
    Rect changed = {d.top, d.left, d.bottom, d.right};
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
    if (attached && calc.revision != drawn) {
        char ack[commandSize];
        sprintf(ack, "UW ACK %lu 0\n", (unsigned long)calc.revision);
        if (addCommand(&calc, ack)) drawn = calc.revision;
        else quit = 1;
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
    DisableItem(GetMenuHandle(130), 0);
#ifdef UNCLASSIC_FIREFOX
    if (SLOT == 'W') DisableItem(GetMenuHandle(131), 0);
#endif
    refresh();
}

static int front(void)
{
    ProcessSerialNumber here, active;
    Boolean same = false;
    return FrontWindow() == window && !GetCurrentProcess(&here) &&
        !GetFrontProcess(&active) && !SameProcess(&here, &active, &same) && same;
}

static void revoke(void)
{
    if (!attached || !grant) return;
    if (!terminalSession('D')) { stop(END_MESSAGE); return; }
    size_t kept = 0;
    for (size_t i = 0; i < calc.count; i++) {
        char *line = calc.commands[(calc.head + i) % maxCommands];
        if (!strncmp(line, "UW ACK ", 7) || !strncmp(line, "UW GET ", 7)) {
            memmove(calc.commands[(calc.head + kept) % maxCommands], line, strlen(line) + 1);
            kept++;
        }
    }
    calc.count = kept;
}

static void enqueue(const char *request)
{
    if (!attached || !drawn || !front()) return;
    if (!grant && !terminalSession('A')) return;
    if (calc.count >= maxCommands - 1 || !addCommand(&calc, request)) SysBeep(1);
}

static void pump(void)
{
    if (!attached) return;
    static UInt32 ping;
    UInt32 regs[4];
    if (grant && !front()) revoke();
    if (!attached) return;
    if ((UInt32)(TickCount() - ping) > 120) {
        int n = transfer(regs, "UW PING 0\n", 10);
        if (n < 0) { stop(END_MESSAGE); return; }
        if (n) ping = TickCount();
    }
    for (unsigned i = 0; calc.count && i < 8; i++) {
        const char *out = calc.commands[calc.head];
        int n = transfer(regs, out, strlen(out));
        if (n < 0) { stop(END_MESSAGE); return; }
        if (!n) break;
        calc.head = (calc.head + 1) % maxCommands;
        calc.count--;
    }
    busy = 0;
    UInt32 start = TickCount();
    for (unsigned i = 0; i < 2048; i++) {
        if (i && !(i % 128) && TickCount() != start) { busy = 1; return; }
        const unsigned char *data = (const unsigned char *)(regs + 1);
        int n = transfer(regs, NULL, 0);
        if (n < 0) { stop(END_MESSAGE); return; }
        if (!n) return;
        int result = feed(&receiver, &callerPixels[0][0], data, n, 0);
        if (result == editorClosed) { quit = 1; return; }
        if (result < 0) { stop("Invalid frame"); return; }
        if (result) {
            calc.revision = receiver.seq;
            refreshFrame();
            return;
        }
    }
    busy = 1;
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
    }
    HiliteMenu(0);
}

static void mouse(EventRecord *e)
{
    WindowPtr w;
    Point p = e->where;
    switch (FindWindow(p, &w)) {
    case inMenuBar: {
        UInt32 regs[4];
        int tracking = attached && drawn && front() && (grant || terminalSession('A'))
            && transfer(regs, "UW MENU 1\n", 10) == 10;
        long choice = MenuSelect(p);
        int keptFocus = front();
        if (keptFocus) choose(choice);
        else HiliteMenu(0);
        if (tracking && attached && grant && transfer(regs, "UW MENU 0\n", 10) != 10) stop(END_MESSAGE);
        if (!keptFocus || !front()) revoke();
        break;
    }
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
                sprintf(request, "UW CLICK %d %d\n", p.h - image.left, p.v - image.top);
                enqueue(request);
            }
        }
        break;
    }
}

static const char *keyName(unsigned char ch, unsigned modifiers)
{
#ifdef UNCLASSIC_WEB
    if (SLOT == 'W') return webKey(ch, modifiers);
#else
    (void)modifiers;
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
    SetMenuBar(GetNewMBar(128));
    AppendResMenu(GetMenuHandle(128), 'DRVR');
    DrawMenuBar();
    Rect r = {0, 0, calcHeight + footerHeight, calcWidth};
    short left = SLOT == 'W' ? 8 : qd.screenBits.bounds.right - r.right - 8;
    OffsetRect(&r, left, 7 + (qd.screenBits.bounds.bottom - r.bottom) / 2);
    window = NewCWindow(NULL, &r, (ConstStringPtr)WINDOW_TITLE,
                        true, noGrowDocProc, (WindowPtr)-1, true, 0);
    if (!window) return 1;
    wrapResult = tryWrapping();
    if (wrapResult) { closeWrapping(); return 2; }
    attached = terminalSession('T');
    if (!attached) stop(END_MESSAGE);
    else addCommand(&calc, "UW GET 0 0\n");
    while (!quit) {
        EventRecord e;
        UInt32 sleepTicks = attached ? (busy ? 0 : 1) : 12;
        if (WaitNextEvent(everyEvent, &e, sleepTicks, NULL)) {
            switch (e.what) {
            case activateEvt:
                if ((WindowPtr)e.message == window && !(e.modifiers & activeFlag) && attached)
                    revoke();
                break;
            case osEvt:
                if ((e.message >> 24) == suspendResumeMessage && !(e.message & resumeFlag)) revoke();
                break;
            case mouseDown: mouse(&e); break;
            case keyDown:
            case autoKey:
                if (e.modifiers & 0x100) {
#ifdef UNCLASSIC_FIREFOX
                    if (e.what == keyDown && !(e.modifiers & 0xfa00) && front())
#else
                    if (e.what == keyDown)
#endif
                        choose(MenuKey(e.message & charCodeMask));
                } else {
                    const char *name = keyName(e.message & charCodeMask, e.modifiers);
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
            case kHighLevelEvent:
                AEProcessAppleEvent(&e);
                break;
            }
        }
        if (!quit) pump();
    }
    retire();
    closeWrapping();
    return 0;
}
#endif /* UNCLASSIC_MANAGED */
