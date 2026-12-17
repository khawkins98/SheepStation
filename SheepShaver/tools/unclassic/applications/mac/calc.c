#include "bridge.h"
#include "platinum.h"
#include "control_retry.h"
#include <stdio.h>

#include <AppleEvents.h>
#include "profile.h"

extern pascal Boolean IsWindowCollapsed(WindowPtr window);

static ParsedProfile profile;
static Str255 appTitle, aboutTitle, aboutText;
static char readyText[80], endMessage[48];
static Uc3Session session;
static WindowPtr window;
static int quit, paused, inQuitAE, cleanClosed, mouseDownInImage;
static int claimedCmdVkey = -1;
static int clipCopyPending = 0;
static int suppressControlForRightClick = 0;
static UInt32 lastPausedDrainTick = 0;
static UInt32 lastDepthRetryTick = 0;
static UInt32 lastFooterDrawTick = 0u;
static UInt32 lastFrameTick = 0u;
static int footerDirty = 1;
static int pendingMenuEnd = 0;
static int pendingResize = 0;
static uint16_t pendingResizeW = 0u, pendingResizeH = 0u;
static uint16_t pendingReleaseReason = 0u;
static uint32_t pendingPresentRev = 0u;
static int pendingPresentDropped = 0;
static UInt32 pendingPresentStartTick = 0u;
static uint8_t mouseButtons;
static uint16_t lastModifiers;
static Point lastMousePt = {-1, -1};
static uint32_t revision, drawn;
static int forceRefresh;
static const char *failure;
static uint8_t clipIoBuf[UC3_CLIP_MAX_BYTES];
static uint8_t clipMacBuf[UC3_CLIP_MAX_BYTES];
static uint8_t inboxChunkBuf[UC3_MAX_INBOX_CHUNK];
static char pendingUrl[UC3_MAX_URL_LEN + 1u];
static size_t pendingUrlLen = 0u;
enum { kMaxPendingOdoc = 16u, kMaxInboxBusyRetries = 32u };
static FSSpec pendingOdoc[kMaxPendingOdoc];
static size_t pendingOdocCount = 0u;
static uint32_t pendingOdocOff = 0u;
static uint32_t pendingOdocRetries = 0u;
static char inboxNotice[96];
static UInt32 inboxNoticeUntilTick = 0u;

enum { initialW = 512, initialH = 384, footerHeight = 20 };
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

    if (profile.caps & UC_PROF_CAP_BROWSER) {
        sprintf(tmp, "UnClassic %s", profile.title);
        setPstr(aboutTitle, tmp);
        setPstr(aboutText, "Web browser on ARM64 Linux. Offline pages only.");
        strcpy(readyText, "Click a link or type in a field");
    } else {
        sprintf(tmp, "UnClassic %s", profile.title);
        setPstr(aboutTitle, tmp);
        setPstr(aboutText, "Isolated Linux application session. File and Edit send standard shortcuts.");
        strcpy(readyText, "Drag bottom-right corner to resize");
    }
    strcpy(endMessage, (profile.caps & UC_PROF_CAP_DOCUMENT)
                           ? "Session ended  /  Command-Q to close"
                           : "Disconnected");
    return 1;
}

static void refresh(void)
{
    footerDirty = 1;
    SetPort(window);
    InvalRect(&window->portRect);
}

static void refreshFrame(const Rect *changed)
{
    SetPort(window);
    lastFrameTick = TickCount();
    Rect footer = {image.bottom, 0, window->portRect.bottom, image.right};
    if (!RectInRgn(&footer, window->visRgn) &&
        (EmptyRect(changed) || !RectInRgn(changed, window->visRgn))) {
        refresh();
        return;
    }
    if (!EmptyRect(changed)) InvalRect(changed);
    if (footerDirty || (lastFrameTick - lastFooterDrawTick) >= 15u) {
        InvalRect(&footer);
    }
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

static void retire(void);
static void stop(const char *reason);

static void clearPendingPresent(void)
{
    pendingPresentRev = 0u;
    pendingPresentDropped = 0;
    pendingPresentStartTick = 0u;
}

static int sendPresentOnce(uint32_t rev, int dropped)
{
    return dropped ? uc3_present_dropped(&session, rev) : uc3_present(&session, rev);
}

static void flushPendingPresent(void)
{
    if (!pendingPresentRev || !session.attached) {
        clearPendingPresent();
        return;
    }
    int ok = sendPresentOnce(pendingPresentRev, pendingPresentDropped);
    if (ok) {
        if (pendingPresentRev > drawn) drawn = pendingPresentRev;
        clearPendingPresent();
        return;
    }
    if (session.last_error == uc3_make_err(UC3_ERR_DISCONNECTED)) {
        if (pendingPresentRev > drawn) drawn = pendingPresentRev;
        clearPendingPresent();
        return;
    }
    if (session.last_error == uc3_make_err(UC3_ERR_BUSY)) {
        if ((TickCount() - pendingPresentStartTick) >= 300u) {
            clearPendingPresent();
            stop(endMessage);
        }
        return;
    }
    clearPendingPresent();
    stop(endMessage);
}

static void submitPresent(uint32_t rev, int dropped)
{
    if (!session.attached || !rev) return;
    if (pendingPresentRev == rev && pendingPresentDropped == dropped) {
        flushPendingPresent();
        return;
    }
    int presented = 0;
    for (int retry = 0; retry < 4; ++retry) {
        presented = sendPresentOnce(rev, dropped);
        if (presented) break;
        if (session.last_error != uc3_make_err(UC3_ERR_BUSY)) break;
    }
    if (presented) {
        if (rev > drawn) drawn = rev;
        if (pendingPresentRev == rev) clearPendingPresent();
        return;
    }
    if (session.last_error == uc3_make_err(UC3_ERR_DISCONNECTED)) {
        /* Peer may close right after queuing the final frame; let pump()
         * drain UC3_ACQ_CLOSED so onQuitAE observes cleanClosed cleanly. */
        if (rev > drawn) drawn = rev;
        clearPendingPresent();
        return;
    }
    if (session.last_error == uc3_make_err(UC3_ERR_BUSY)) {
        pendingPresentRev = rev;
        pendingPresentDropped = dropped;
        pendingPresentStartTick = TickCount();
        return;
    }
    clearPendingPresent();
    stop(endMessage);
}

static void setInboxNotice(const char *msg)
{
    snprintf(inboxNotice, sizeof inboxNotice, "%s", msg ? msg : "");
    inboxNoticeUntilTick = inboxNotice[0] ? (TickCount() + 360u) : 0u;
    footerDirty = 1;
    if (window) {
        SetPort(window);
        Rect footer = {image.bottom, 0, window->portRect.bottom, image.right};
        InvalRect(&footer);
    }
}

static void popPendingOdoc(void)
{
    if (pendingOdocCount == 0u) return;
    for (size_t k = 1u; k < pendingOdocCount; ++k) {
        pendingOdoc[k - 1u] = pendingOdoc[k];
    }
    pendingOdocCount--;
    pendingOdocOff = 0u;
    pendingOdocRetries = 0u;
}

static void draw(void)
{

    SetPort(window);
    BeginUpdate(window);
    if (!revision) {
        EraseRect(&image);
        Rect mark = {image.bottom / 2 - 32, image.right / 2 - 16,
                     image.bottom / 2, image.right / 2 + 16};
        PlotIconID(&mark, 0, 0, 128);
        themeInk();
        TextFont(0);
        TextSize(12);
        const char *label = failure ? "UnClassic is unavailable" : "Starting UnClassic...";
        MoveTo((image.right - TextWidth((Ptr)label, 0, strlen(label))) / 2, mark.bottom + 21);
        DrawText((Ptr)label, 0, strlen(label));
        ForeColor(blackColor);
    } else if (surface.pixMap) {
        Rect copyRect = (*window->visRgn)->rgnBBox;
        if (SectRect(&copyRect, &image, &copyRect) && !EmptyRect(&copyRect)) {
            /* A dark theme's port background otherwise tints even srcCopy.
               Preserve the native port colors for the status bar and controls. */
            RGBColor fg, bg, black = {0, 0, 0}, white = {0xffff, 0xffff, 0xffff};
            GetForeColor(&fg);
            GetBackColor(&bg);
            RGBForeColor(&black);
            RGBBackColor(&white);
            CopyBits((BitMap *)*surface.pixMap, &window->portBits,
                     &copyRect, &copyRect, srcCopy, NULL);
            RGBBackColor(&bg);
            RGBForeColor(&fg);
        }
    }

    Rect footer = {image.bottom, 0, window->portRect.bottom, image.right};
    if (RectInRgn(&footer, window->visRgn)) {
        EraseRect(&footer);

        /* Clip status text short of the 15x15 grow box so narrow windows never overlap it. */
        Rect textClip = {image.bottom, 0, window->portRect.bottom, image.right - 17};
        RgnHandle saved = NewRgn();
        if (saved) {
            GetClip(saved);
            ClipRect(&textClip);
        }
        TextFont(3);
        TextSize(10);
        themeInk();
        MoveTo(0, image.bottom);
        LineTo(image.right - 1, image.bottom);
        if (inboxNotice[0] && inboxNoticeUntilTick != 0u &&
            (int32_t)(TickCount() - inboxNoticeUntilTick) >= 0) {
            inboxNotice[0] = '\0';
            inboxNoticeUntilTick = 0u;
        }
        const char *state = failure ? failure :
            (!revision ? "Waiting for Linux..." :
             paused ? "Paused" :
             inboxNotice[0] ? inboxNotice : readyText);
        if (image.right >= 340) {
            TextFace(bold);
            MoveTo(7, image.bottom + 14);
            DrawString((ConstStringPtr)"\pUnClassic");
            TextFace(0);
            fitted(78, image.bottom + 14, image.right - 99, state);
        } else {
            fitted(6, image.bottom + 14, image.right - 27, state);
        }
        ForeColor(blackColor);
        if (saved) {
            SetClip(saved);
            DisposeRgn(saved);
        }
        drawGrowClipped();
        lastFooterDrawTick = TickCount();
        footerDirty = 0;
    }
    EndUpdate(window);

    if (session.attached && revision && revision != drawn) {
        submitPresent(revision, 0);
    }
}

static void retire(void)
{
    if (session.attached || session.session_id != 0u) {
        if (session.attached && session.grant) {
            uc3_input_release_all(&session, UC3_RELEASE_DETACH);
            uc3_focus(&session, 0);
        }
        uc3_close(&session);
    }
    clipCopyPending = 0;
    suppressControlForRightClick = 0;
    pendingReleaseReason = 0u;
    clearPendingPresent();
    lastDepthRetryTick = 0u;
    lastFooterDrawTick = 0u;
    lastFrameTick = 0u;
    footerDirty = 1;
    pendingMenuEnd = 0;
    pendingResize = 0;
    pendingResizeW = 0u;
    pendingResizeH = 0u;
    mouseDownInImage = 0;
    mouseButtons = 0u;
    lastModifiers = 0u;
    claimedCmdVkey = -1;
    pendingOdocCount = 0u;
    pendingOdocOff = 0u;
    pendingOdocRetries = 0u;
    inboxNotice[0] = '\0';
    inboxNoticeUntilTick = 0u;
}

static void stop(const char *reason)
{
    retire();
    failure = reason;
    footerDirty = 1;
    if (profile.caps & UC_PROF_CAP_BROWSER) {
        DisableItem(GetMenuHandle(130), 0);
        DisableItem(GetMenuHandle(131), 0);
    } else {
        MenuHandle file = GetMenuHandle(editorFile);
        for (int i = 1; i <= 11; i++) {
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

static uint16_t currentModifiers(void)
{
    uint8_t km[16];
    memset(km, 0, sizeof km);
    GetKeys(km);
    uint16_t mods = 0u;
    if (km[0x37 >> 3] & (1u << (0x37 & 7u))) mods |= UC3_MOD_CMD;
    if (km[0x38 >> 3] & (1u << (0x38 & 7u))) mods |= UC3_MOD_SHIFT;
    if (km[0x39 >> 3] & (1u << (0x39 & 7u))) mods |= UC3_MOD_ALPHA_LOCK;
    if (km[0x3A >> 3] & (1u << (0x3A & 7u))) mods |= UC3_MOD_OPTION;
    if (km[0x3B >> 3] & (1u << (0x3B & 7u))) mods |= UC3_MOD_CONTROL;
    if (km[0x3C >> 3] & (1u << (0x3C & 7u))) mods |= UC3_MOD_RIGHT_SHIFT;
    if (km[0x3D >> 3] & (1u << (0x3D & 7u))) mods |= UC3_MOD_RIGHT_OPTION;
    if (km[0x3E >> 3] & (1u << (0x3E & 7u))) mods |= UC3_MOD_RIGHT_CONTROL;
    if (suppressControlForRightClick) {
        mods &= (uint16_t)~(UC3_MOD_CONTROL | UC3_MOD_RIGHT_CONTROL);
    }
    return mods;
}

static int releaseInputsWithRetry(uint16_t reason)
{
    if (!session.attached || !session.grant) {
        pendingReleaseReason = 0u;
        return 1;
    }
    for (int retry = 0; retry < 4; ++retry) {
        if (uc3_input_release_all(&session, reason)) {
            pendingReleaseReason = 0u;
            return 1;
        }
        if (session.last_error != uc3_make_err(UC3_ERR_BUSY)) {
            pendingReleaseReason = 0u;
            return 0;
        }
    }
    pendingReleaseReason = reason;
    return 0;
}

static void flushPendingRelease(void)
{
    if (!pendingReleaseReason || !session.attached || !session.grant) {
        if (!session.attached || !session.grant) pendingReleaseReason = 0u;
        return;
    }
    releaseInputsWithRetry(pendingReleaseReason);
}

static void revoke(uint16_t reason)
{
    clipCopyPending = 0;
    suppressControlForRightClick = 0;
    mouseDownInImage = 0;
    mouseButtons = 0u;
    lastModifiers = 0u;
    claimedCmdVkey = -1;
    lastMousePt.h = -1;
    lastMousePt.v = -1;
    if (!session.attached || !session.grant) {
        pendingReleaseReason = 0u;
        pendingMenuEnd = 0;
        return;
    }
    if (!releaseInputsWithRetry(reason) && session.last_error == uc3_make_err(UC3_ERR_BUSY)) {
        /* Keep s->grant intact until release_all succeeds on the next pump(). */
        return;
    }
    pendingMenuEnd = 0;
    if (!uc3_focus(&session, 0)) {
        if (!uc3_last_err_is(&session, UC3_ERR_BUSY) &&
            !uc3_last_err_is(&session, UC3_ERR_DISCONNECTED)) {
            stop(endMessage);
        }
    }
}

static int ensureFocus(void)
{
    if (!session.attached || !front()) return 0;
    if (session.grant) {
        flushPendingRelease();
        return pendingReleaseReason == 0u;
    }
    return uc3_focus(&session, 1);
}

static void syncModifiers(uint16_t mods)
{
    if (suppressControlForRightClick) {
        mods &= (uint16_t)~(UC3_MOD_CONTROL | UC3_MOD_RIGHT_CONTROL);
    }
    if (!session.attached || !session.grant) return;
    if (mods != lastModifiers) {
        if (uc3_input_modifiers(&session, mods)) {
            lastModifiers = mods;
        }
    }
}

static int sendShortcutKeyRaw(uint8_t mac_vkey, uint16_t modifiers, uint8_t ch)
{
    if (!session.attached || !session.grant) return 0;
    if (!uc3_input_key(&session, UC3_INPUT_KEY_DOWN, mac_vkey, 0u, modifiers, ch)) return 0;
    lastModifiers = modifiers;
    for (int retry = 0; retry < 4; ++retry) {
        if (uc3_input_key(&session, UC3_INPUT_KEY_UP, mac_vkey, 0u, 0u, ch)) {
            lastModifiers = 0u;
            return 1;
        }
        if (session.last_error != uc3_make_err(UC3_ERR_BUSY)) break;
    }
    if (session.last_error == uc3_make_err(UC3_ERR_BUSY)) {
        pendingReleaseReason = UC3_RELEASE_FOCUS_LOSS;
    }
    return 0;
}

static void sendShortcutKey(uint8_t mac_vkey, uint16_t modifiers, uint8_t ch)
{
    if (!ensureFocus()) return;
    (void)sendShortcutKeyRaw(mac_vkey, modifiers, ch);
}

static void handleCopyOrCut(int is_cut)
{
    if (!ensureFocus()) {
        SysBeep(1);
        return;
    }
    if (!uc3_clipboard_arm_copy(&session)) {
        clipCopyPending = 0;
        SysBeep(1);
        return;
    }
    clipCopyPending = 1;
    if (!sendShortcutKeyRaw(is_cut ? 0x07u : 0x08u, UC3_MOD_CMD, is_cut ? 'x' : 'c')) {
        clipCopyPending = 0;
        SysBeep(1);
    }
}

static void handlePaste(void)
{
    if (!ensureFocus()) return;
    int put_ok = 0;
    Handle scrap = NewHandle(0);
    if (scrap) {
        long offset = 0;
        long len = GetScrap(scrap, 'TEXT', &offset);
        if (len > 0) {
            HLock(scrap);
            size_t utf8Len = uc3_macroman_to_utf8((const uint8_t *)*scrap, (size_t)len,
                                                  clipIoBuf, sizeof clipIoBuf);
            HUnlock(scrap);
            if (utf8Len > 0u) {
                put_ok = uc3_clipboard_put(&session, (uint32_t)(uintptr_t)clipIoBuf,
                                           (uint32_t)utf8Len);
            }
        }
        DisposeHandle(scrap);
    }
    if (put_ok) {
        sendShortcutKey(0x09u, UC3_MOD_CMD, 'v');
    }
}

static void handleClipReady(void)
{
    int armed = clipCopyPending;
    clipCopyPending = 0;
    if (!front() || !session.attached || !session.grant || !armed) return;
    uint32_t written = 0u, total = 0u;
    if (!uc3_clipboard_get(&session, (uint32_t)(uintptr_t)clipIoBuf,
                           (uint32_t)sizeof clipIoBuf, &written, &total)) {
        return;
    }
    if (written == 0u) return;
    size_t macLen = uc3_utf8_to_macroman(clipIoBuf, written, clipMacBuf, sizeof clipMacBuf);
    Handle saved = NewHandle(0);
    long savedLen = -1;
    if (saved) {
        long off = 0;
        savedLen = GetScrap(saved, 'TEXT', &off);
        if (savedLen < 0) {
            DisposeHandle(saved);
            saved = NULL;
        }
    }
    if (ZeroScrap() != noErr || PutScrap((long)macLen, 'TEXT', (Ptr)clipMacBuf) != noErr) {
        if (saved && savedLen >= 0) {
            HLock(saved);
            ZeroScrap();
            PutScrap(savedLen, 'TEXT', *saved);
            HUnlock(saved);
        }
        SysBeep(1);
    }
    if (saved) DisposeHandle(saved);
}

static int applyResize(uint16_t imgW, uint16_t imgH, int notify_host)
{
    pendingResize = 0;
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
        int retryBusy = 0, shouldBeep = 0;
        if (!uc3_retry_resize(&session, (uint32_t)(uintptr_t)nextSurface.pixels,
                              nextSurface.bufLen, imgW, imgH, nextSurface.rowBytes,
                              depth, &retryBusy, &shouldBeep)) {
            disposeWrappedSurface(&nextSurface);
            if (retryBusy) {
                pendingResize = 1;
                pendingResizeW = imgW;
                pendingResizeH = imgH;
            } else if (shouldBeep) {
                SysBeep(1);
            }
            return 0;
        }
    }

    /* Dispose old GWorld + backing buffer only AFTER Resize switches the host. */
    disposeWrappedSurface(&surface);
    surface = nextSurface;
    image = (Rect){0, 0, (short)imgH, (short)imgW};
    SizeWindow(window, (short)imgW, (short)(imgH + footerHeight), true);
    refresh();
    return 1;
}

static void pump(void)
{
    if (!session.attached) return;
    flushPendingRelease();
    flushPendingPresent();
    if (!session.attached) return;
    if (revision > 0u) {
        if (pendingUrlLen > 0u) {
            if (uc3_open_url(&session, (uint32_t)(uintptr_t)pendingUrl, (uint32_t)pendingUrlLen) ||
                session.last_error != uc3_make_err(UC3_ERR_BUSY)) {
                pendingUrlLen = 0u;
            }
        }
        while (pendingOdocCount > 0u) {
            FSSpec fspec = pendingOdoc[0];
            char fname[UC3_MAX_INBOX_NAME + 1u];
            size_t fnlen = fspec.name[0];
            if (fnlen > UC3_MAX_INBOX_NAME) fnlen = UC3_MAX_INBOX_NAME;
            for (size_t i = 0u; i < fnlen; ++i) {
                unsigned char c = fspec.name[1u + i];
                if (c < 0x20u || c > 0x7Eu || c == '/' || c == '\\' || c == ':') c = '_';
                if (i == 0u && c == '.') c = '_';
                fname[i] = (char)c;
            }
            fname[fnlen] = '\0';
            int deferOdoc = 0;
            if (fnlen > 0u) {
                short ref = -1;
                long total = 0;
                if (FSpOpenDF(&fspec, fsRdPerm, &ref) == noErr) {
                    if (GetEOF(ref, &total) == noErr && total >= 0 &&
                        (uint32_t)total <= UC3_MAX_INBOX_FILE) {
                        uint32_t utot = (uint32_t)total;
                        if (pendingOdocOff > utot) pendingOdocOff = 0u;
                        OSErr posErr = (pendingOdocOff > 0u)
                                           ? SetFPos(ref, fsFromStart, (long)pendingOdocOff)
                                           : noErr;
                        if (posErr != noErr) {
                            char msg[96];
                            snprintf(msg, sizeof msg, "File drop read failed: %.56s", fname);
                            setInboxNotice(msg);
                        } else {
                            do {
                                uint32_t rem = utot - pendingOdocOff;
                                long want = rem > UC3_MAX_INBOX_CHUNK ? (long)UC3_MAX_INBOX_CHUNK
                                                                      : (long)rem;
                                long got = want;
                                OSErr rerr = (want > 0) ? FSRead(ref, &got, inboxChunkBuf) : noErr;
                                if (rerr != noErr && rerr != eofErr) {
                                    char msg[96];
                                    snprintf(msg, sizeof msg, "File drop read failed: %.56s", fname);
                                    setInboxNotice(msg);
                                    break;
                                }
                                int is_last = (pendingOdocOff + (uint32_t)got >= utot) ? 1 : 0;
                                int step = uc3_retry_inbox_put(
                                    &session, (uint32_t)(uintptr_t)inboxChunkBuf, (uint32_t)got,
                                    utot, pendingOdocOff, fname, is_last,
                                    &pendingOdocRetries, kMaxInboxBusyRetries);
                                if (step == UC3_INBOX_STEP_RETRY) {
                                    deferOdoc = 1;
                                    break;
                                }
                                if (step == UC3_INBOX_STEP_FAIL) {
                                    char msg[96];
                                    if (uc3_last_err_is(&session, UC3_ERR_BUSY)) {
                                        snprintf(msg, sizeof msg,
                                                 "File drop timed out (busy): %.48s", fname);
                                    } else {
                                        snprintf(msg, sizeof msg,
                                                 "File drop failed: %.58s", fname);
                                    }
                                    setInboxNotice(msg);
                                    break;
                                }
                                pendingOdocOff += (uint32_t)got;
                            } while (pendingOdocOff < utot);
                        }
                    } else {
                        char msg[96];
                        snprintf(msg, sizeof msg, "File too large (max 16 MB): %.48s", fname);
                        setInboxNotice(msg);
                    }
                    FSClose(ref);
                } else {
                    char msg[96];
                    snprintf(msg, sizeof msg, "Could not open dropped file: %.48s", fname);
                    setInboxNotice(msg);
                }
            }
            if (!deferOdoc) {
                popPendingOdoc();
            }
            break;
        }
    }
    if (pendingMenuEnd) {
        int stopMenu = 0;
        uc3_retry_menu_end(&session, &pendingMenuEnd, &stopMenu);
        if (stopMenu) {
            stop(endMessage);
            return;
        }
    }
    if (pendingResize) {
        if (applyResize(pendingResizeW, pendingResizeH, 1)) {
            forceRefresh = 1;
        }
    }
    if (session.grant && !inQuitAE && !front()) revoke(UC3_RELEASE_FOCUS_LOSS);
    if (!session.attached) return;

    int shouldPause = !inQuitAE && (IsWindowCollapsed(window) || EmptyRgn(window->visRgn));
    if (shouldPause != paused) {
        if (shouldPause) {
            clipCopyPending = 0;
            if (session.grant) revoke(UC3_RELEASE_FOCUS_LOSS);
        }
        int didPauseChange = 0, deferPump = 0, stopPause = 0;
        uc3_retry_pause(&session, shouldPause, &paused, &didPauseChange, &deferPump, &stopPause);
        if (stopPause) {
            stop(endMessage);
            return;
        }
        if (deferPump) return;
        if (didPauseChange) {
            lastPausedDrainTick = TickCount();
            footerDirty = 1;
            if (!paused) {
                forceRefresh = 1;
                refresh();
                if (front() && !session.grant) ensureFocus();
            }
        }
    }
    if (paused) {
        UInt32 nowTick = TickCount();
        if (nowTick - lastPausedDrainTick >= 15u) {
            lastPausedDrainTick = nowTick;
            Uc3AcquireResult pacq;
            if (!uc3_acquire(&session, 0, &pacq)) {
                stop(endMessage);
                return;
            }
            if (pacq.flags & UC3_ACQ_CLOSED) {
                if (revision && pacq.close_reason == UC3_CLOSE_APP_EXIT_OK) {
                    cleanClosed = 1;
                    quit = 1;
                } else {
                    stop(endMessage);
                }
                return;
            }
            if (pacq.flags & UC3_ACQ_CLIP_READY) {
                handleClipReady();
            }
            if (pacq.flags & UC3_ACQ_FRAME) {
                revision = pacq.revision;
                submitPresent(pacq.revision, 1);
            }
            if (pacq.flags & UC3_ACQ_RESIZED) {
                applyResize(pacq.resize_w, pacq.resize_h, 1);
            }
        }
        return;
    }

    if (detectScreenDepth() != surface.depth) {
        UInt32 nowTick = TickCount();
        if (lastDepthRetryTick == 0u || (nowTick - lastDepthRetryTick) >= 60u) {
            lastDepthRetryTick = nowTick;
            if (applyResize(surface.width, surface.height, 1)) {
                lastDepthRetryTick = 0u;
                forceRefresh = 1;
                return;
            }
        }
    } else {
        lastDepthRetryTick = 0u;
    }

    Uc3AcquireResult acq;
    if (!uc3_acquire(&session, forceRefresh, &acq)) {
        stop(endMessage);
        return;
    }
    forceRefresh = 0;

    if (acq.flags & UC3_ACQ_CLOSED) {
        if (revision && acq.close_reason == UC3_CLOSE_APP_EXIT_OK) {
            cleanClosed = 1;
            quit = 1;
        } else {
            stop(endMessage);
        }
        return;
    }
    if (acq.flags & UC3_ACQ_CLIP_READY) {
        handleClipReady();
    }
    if (acq.flags & UC3_ACQ_RESIZED) {
        if (applyResize(acq.resize_w, acq.resize_h, 1)) {
            forceRefresh = 1;
        }
        return;
    }
    if (acq.flags & UC3_ACQ_FRAME) {
        if (!revision) footerDirty = 1;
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
        clipCopyPending = 0;
        suppressControlForRightClick = 0;
        int tracking = session.attached && front() && ensureFocus();
        if (tracking) {
            releaseInputsWithRetry(UC3_RELEASE_MENU);
            lastModifiers = 0u;
            mouseDownInImage = 0;
            mouseButtons = 0u;
            if (!uc3_input_menu(&session, 1)) tracking = 0;
        }
        long choice = MenuSelect(p);
        int keptFocus = front();
        if (keptFocus) choose(choice);
        else HiliteMenu(0);
        int stopMenu = 0;
        uc3_after_menu_select(&session, tracking, &pendingMenuEnd, &stopMenu);
        if (stopMenu) {
            stop(endMessage);
        }
        if (!keptFocus || !front()) revoke(UC3_RELEASE_FOCUS_LOSS);
        break;
    }
    case inSysWindow:
        SystemClick(e, w);
        break;
    case inDrag:
        if (session.grant) {
            lastModifiers = 0u;
            releaseInputsWithRetry(UC3_RELEASE_FOCUS_LOSS);
        }
        DragWindow(w, p, &qd.screenBits.bounds);
        break;
    case inGrow:
        if (w == window) {
            if (session.grant) {
                lastModifiers = 0u;
                releaseInputsWithRetry(UC3_RELEASE_FOCUS_LOSS);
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
                sendShortcutKey(0x0Du, UC3_MOD_CMD, 'w');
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
                suppressControlForRightClick = rightClick;
                syncModifiers(rawMods);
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

static pascal OSErr onOpenDocsAE(const AppleEvent *ev, AppleEvent *reply, int32_t refcon)
{
    (void)reply;
    (void)refcon;
    if (!DOCUMENT_CLIENT) return errAEEventNotHandled;
    AEDescList list = {typeNull, NULL};
    if (AEGetParamDesc((AppleEvent *)ev, keyDirectObject, typeAEList, &list) != noErr) {
        return errAEEventNotHandled;
    }
    long count = 0;
    long skipped = 0;
    if (AECountItems(&list, &count) == noErr) {
        for (long i = 1; i <= count; ++i) {
            AEKeyword kw = 0;
            DescType actual = 0;
            Size sz = 0;
            FSSpec spec;
            if (AEGetNthPtr(&list, i, typeFSS, &kw, &actual, &spec, sizeof spec, &sz) == noErr) {
                if (pendingOdocCount < kMaxPendingOdoc) {
                    pendingOdoc[pendingOdocCount++] = spec;
                } else {
                    skipped++;
                }
            }
        }
    }
    if (skipped > 0) {
        char msg[96];
        snprintf(msg, sizeof msg, "Drop queue full (%u max; %ld extra skipped)",
                 (unsigned)kMaxPendingOdoc, skipped);
        setInboxNotice(msg);
    }
    AEDisposeDesc(&list);
    return noErr;
}

static pascal OSErr onGetUrlAE(const AppleEvent *ev, AppleEvent *reply, int32_t refcon)
{
    (void)reply;
    (void)refcon;
    if (!(profile.caps & UC_PROF_CAP_BROWSER)) return errAEEventNotHandled;
    DescType actual = 0;
    Size sz = 0;
    char tmp[UC3_MAX_URL_LEN + 1u];
    if (AEGetParamPtr((AppleEvent *)ev, keyDirectObject, typeChar, &actual, tmp, UC3_MAX_URL_LEN, &sz) != noErr) {
        return errAEEventNotHandled;
    }
    if (sz < 8 || (size_t)sz > UC3_MAX_URL_LEN) return errAEEventNotHandled;
    for (Size i = 0; i < sz; ++i) {
        unsigned char c = (unsigned char)tmp[i];
        if (c < 0x21u || c > 0x7Eu) return errAEEventNotHandled;
    }
    memcpy(pendingUrl, tmp, (size_t)sz);
    pendingUrl[sz] = '\0';
    pendingUrlLen = (size_t)sz;
    return noErr;
}

static pascal OSErr onQuitAE(const AppleEvent *ev, AppleEvent *reply, int32_t refcon)
{
    (void)ev;
    (void)reply;
    (void)refcon;
    if (!DOCUMENT_CLIENT || !session.attached) {
        quit = 1;
        return noErr;
    }
    cleanClosed = 0;
    ProcessSerialNumber me = {0, kCurrentProcess};
    SetFrontProcess(&me);
    SelectWindow(window);
    if (paused) {
        for (int retry = 0; retry < 8; ++retry) {
            if (uc3_pause(&session, 0)) {
                paused = 0;
                break;
            }
            if (session.last_error != uc3_make_err(UC3_ERR_BUSY)) break;
        }
        if (paused) return userCanceledErr;
    }
    for (int retry = 0; retry < 8 && !session.grant && session.attached; ++retry) {
        if (uc3_focus(&session, 1)) break;
        if (session.last_error != uc3_make_err(UC3_ERR_BUSY)) break;
    }
    if (!session.attached || !session.grant) return userCanceledErr;

    inQuitAE = 1;
    int sent = 0;
    for (int retry = 0; retry < 8 && session.attached; ++retry) {
        if (sendShortcutKeyRaw(0x0Cu, UC3_MOD_CMD, 'q')) {
            sent = 1;
            break;
        }
        if (session.last_error != uc3_make_err(UC3_ERR_BUSY)) break;
    }
    if (!sent) {
        inQuitAE = 0;
        return userCanceledErr;
    }

    UInt32 startTick = TickCount();
    while (!cleanClosed && session.attached && (TickCount() - startTick) < 180u) {
        EventRecord ev_upd;
        if (WaitNextEvent(updateMask | activMask | (1 << osEvt), &ev_upd, 2, NULL)) {
            if (ev_upd.what == updateEvt && (WindowPtr)ev_upd.message == window) {
                draw();
            } else if (ev_upd.what == activateEvt && (WindowPtr)ev_upd.message == window) {
                refresh();
            }
        }
        pump();
    }
    inQuitAE = 0;
    if (cleanClosed) {
        quit = 1;
        return noErr;
    }
    return userCanceledErr;
}

int main(void)
{
    MaxApplZone();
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
    AEInstallEventHandler(kCoreEventClass, kAEOpenDocuments,
                          NewAEEventHandlerUPP(onOpenDocsAE), 0, false);
    AEInstallEventHandler(kCoreEventClass, kAEQuitApplication,
                          NewAEEventHandlerUPP(onQuitAE), 0, false);
    AEInstallEventHandler('GURL', 'GURL',
                          NewAEEventHandlerUPP(onGetUrlAE), 0, false);

    if (!readProfile()) return 1;

    short mbarID = (profile.caps & UC_PROF_CAP_BROWSER) ? 128 : 133;
    Handle bar = GetNewMBar(mbarID);
    if (!bar) return 1;
    SetMenuBar(bar);

    if (mbarID == 133 && !(profile.caps & UC_PROF_CAP_DOCUMENT)) {
        MenuHandle file = GetMenuHandle(editorFile);
        DisableItem(file, 1);
        DisableItem(file, 2);
        DisableItem(file, 3);
        DisableItem(file, 5);
        DisableItem(file, 6);
        DisableItem(file, 8);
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
    if (left < 8) left = 8;
    OffsetRect(&r, left, (short)(7 + (qd.screenBits.bounds.bottom - r.bottom) / 2));
    RegisterAppearanceClient();
    window = NewCWindow(NULL, &r, (ConstStringPtr)appTitle, true, documentProc,
                        (WindowPtr)-1, true, 0);
    if (!window) {
        disposeWrappedSurface(&surface);
        closeQuickTime();
        return 1;
    }

    SetThemeWindowBackground(window, 1, true);
    if (!uc3_open(&session, (uint32_t)(uintptr_t)surface.pixels, surface.bufLen,
                  surface.width, surface.height, surface.rowBytes, depth, profile.app_id)) {
        stop(endMessage);
    } else {
        forceRefresh = 1;
    }

    while (!quit) {
        EventRecord e;
        /* WaitNextEvent returns immediately on queued updateEvt/input events;
         * only nullEvent sleeps. Cap active polling to 1 tick (60 Hz) unless
         * tracking a live mouse drag so 30 fps streaming never busy-spins JIT CPU. */
        UInt32 sleepTicks = (session.attached && !paused)
                                ? (mouseDownInImage ? 0u : 1u)
                                : 12u;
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
                    suppressControlForRightClick = 0;
                    if (session.attached && !paused && front() && session.grant) {
                        Point mp = e.where;
                        SetPort(window);
                        GlobalToLocal(&mp);
                        clampPointToImage(&mp);
                        lastMousePt = mp;
                        if (!uc3_input_pointer(&session, UC3_INPUT_POINTER_BUTTON,
                                               (uint16_t)mp.h, (uint16_t)mp.v, 0u) &&
                            session.last_error == uc3_make_err(UC3_ERR_BUSY)) {
                            pendingReleaseReason = UC3_RELEASE_FOCUS_LOSS;
                        }
                    }
                }
                break;
            case keyDown:
            case autoKey: {
                uint8_t vkey = (uint8_t)((e.message & keyCodeMask) >> 8);
                uint8_t ch = (uint8_t)(e.message & charCodeMask);
                uint16_t mods = (uint16_t)(e.modifiers & 0xFF00u);
                if (e.what == autoKey && (int)vkey == claimedCmdVkey) {
                    break;
                }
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
                    if (suppressControlForRightClick) {
                        mods &= (uint16_t)~(UC3_MOD_CONTROL | UC3_MOD_RIGHT_CONTROL);
                    }
                    if (!uc3_input_key(&session, UC3_INPUT_KEY_DOWN, vkey,
                                       (e.what == autoKey) ? 1u : 0u, mods, ch)) {
                        if (session.last_error == uc3_make_err(UC3_ERR_DISCONNECTED) ||
                            session.last_error == 0u) {
                            stop(endMessage);
                        }
                    } else {
                        lastModifiers = mods;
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
                    if (suppressControlForRightClick) {
                        mods &= (uint16_t)~(UC3_MOD_CONTROL | UC3_MOD_RIGHT_CONTROL);
                    }
                    if (uc3_input_key(&session, UC3_INPUT_KEY_UP, vkey, 0u, mods, ch)) {
                        lastModifiers = mods;
                    } else if (session.last_error == uc3_make_err(UC3_ERR_BUSY)) {
                        pendingReleaseReason = UC3_RELEASE_FOCUS_LOSS;
                    }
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
            syncModifiers(currentModifiers());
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
