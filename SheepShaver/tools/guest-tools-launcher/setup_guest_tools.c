/*
 * "Setup Guest Tools": manifest-driven setup wizard for SheepStation Guest Tools (#3769).
 *
 * Reads ":Guest Tools Index" (SHEEPSTATION-WIZARD/1) beside this application rather than
 * hardcoding any component list. Checks ":Secure Web Certificate:SheepStation CA.crt" when
 * an item declares applies_when "sheepssl-on" (default-unchecking and noting "Certificate not ready"
 * if empty/missing, never hiding any item). Shows native selection and review pages,
 * then runs each selected item in order ("run" waits cooperatively; "interactive"
 * yields and prompts Next / Skip / Stop Wizard) and concludes with per-tool results.
 */
#include "guest_tools_common.h"
#include <stdio.h>

typedef SInt32 OSStatus;
typedef UInt16 ThemeBrush;
typedef UInt16 ThemeFontID;
typedef SInt16 ControlPartCode;

enum {
    kThemeBrushDialogBackgroundActive = 1,
    kThemeBrushDialogBackgroundInactive = 2,
    kThemeSystemFont = 0,
    kThemeSmallSystemFont = 1,
    kControlEntireControl = 0,
    kControlPushButtonDefaultTag = 'dflt',
    kSmSystemScript = -1,
    kTeJustLeft = 0
};

extern pascal OSStatus RegisterAppearanceClient(void);
extern pascal OSStatus CreateRootControl(WindowPtr inWindow, ControlHandle *outControl);
extern pascal OSStatus SetThemeWindowBackground(WindowPtr inWindow, ThemeBrush inBrush,
                                                Boolean inUpdate);
extern pascal OSErr SetControlData(ControlHandle inControl, ControlPartCode inPart,
                                   ResType inTagName, Size inSize, const void *inData);
extern pascal OSErr ActivateControl(ControlHandle inControl);
extern pascal OSErr DeactivateControl(ControlHandle inControl);
extern pascal OSStatus UseThemeFont(ThemeFontID inFontID, ScriptCode inScript);

enum {
    kMaxWizardItems = 16,
    kModeRun = 0,
    kModeInteractive = 1
};

typedef enum {
    kOutcomeNotSelected = 0,
    kOutcomePending,
    kOutcomeRan,
    kInstalled, kRemoved, kCanceled, kChildError,
    kOutcomeSkipped,
    kOutcomeFailed
} ItemOutcome;

typedef enum {
    kWaitFinished = 0,
    kWaitSkipped,
    kWaitStopWizard
} WaitResult;

typedef struct {
    long order;
    Boolean default_checked;
    Boolean checked;
    Boolean ca_not_ready;
    int mode;
    char id[64];
    char name[64];
    char folder[32];
    char entry[32];
    char applies_when[32];
    char summary[144];
    ControlHandle ctrl;
    ItemOutcome outcome;
} WizardItem;

typedef struct {
    long disc_version;
    int count;
    WizardItem items[kMaxWizardItems];
} WizardManifest;

static void copy_cstr(char *dst, size_t cap, const char *src)
{
    size_t len;
    if (cap == 0) return;
    if (src == NULL) {
        dst[0] = '\0';
        return;
    }
    len = strlen(src);
    if (len >= cap) len = cap - 1;
    memcpy(dst, src, len);
    dst[len] = '\0';
}

static Boolean parse_positive_int(const char *s, long min_val, long *out)
{
    long val = 0;
    if (s == NULL || *s == '\0') return false;
    while (*s != '\0') {
        if (*s < '0' || *s > '9') return false;
        if (val > 10000000L) return false;
        val = val * 10L + (long)(*s - '0');
        s++;
    }
    if (val < min_val) return false;
    *out = val;
    return true;
}

static Boolean parse_item_line(char *line, WizardItem *item)
{
    char *fields[10];
    int nf = 0;
    char *p = line;
    long order = 0;
    Boolean def_checked = false;
    int mode = kModeRun;

    fields[nf++] = p;
    while (*p != '\0') {
        if (*p == '|') {
            if (nf >= 10) return false;
            *p = '\0';
            fields[nf++] = p + 1;
        }
        p++;
    }
    if (nf != 10) return false;
    if (strcmp(fields[0], "ITEM") != 0) return false;
    if (!parse_positive_int(fields[1], 1, &order)) return false;

    if (strcmp(fields[2], "0") == 0) def_checked = false;
    else if (strcmp(fields[2], "1") == 0) def_checked = true;
    else return false;

    if (strcmp(fields[3], "run") == 0) mode = kModeRun;
    else if (strcmp(fields[3], "interactive") == 0) mode = kModeInteractive;
    else return false;

    if (fields[4][0] == '\0' || strlen(fields[4]) >= sizeof item->id) return false;
    if (fields[5][0] == '\0' || strlen(fields[5]) >= sizeof item->name) return false;
    if (fields[6][0] == '\0' || strlen(fields[6]) > 31 || strchr(fields[6], ':') != NULL) return false;
    if (fields[7][0] == '\0' || strlen(fields[7]) > 31 || strchr(fields[7], ':') != NULL) return false;
    if (fields[8][0] == '\0' || strlen(fields[8]) >= sizeof item->applies_when) return false;

    memset(item, 0, sizeof *item);
    item->order = order;
    item->default_checked = def_checked;
    item->mode = mode;
    copy_cstr(item->id, sizeof item->id, fields[4]);
    copy_cstr(item->name, sizeof item->name, fields[5]);
    copy_cstr(item->folder, sizeof item->folder, fields[6]);
    copy_cstr(item->entry, sizeof item->entry, fields[7]);
    copy_cstr(item->applies_when, sizeof item->applies_when, fields[8]);
    copy_cstr(item->summary, sizeof item->summary, fields[9]);
    return true;
}

static Boolean parse_wizard_index(char *buf, size_t len, WizardManifest *out)
{
    size_t pos = 0;
    Boolean saw_header = false;
    Boolean saw_version = false;

    memset(out, 0, sizeof *out);
    if (len == 0 || memchr(buf, '\0', len) != NULL) return false;

    while (pos < len) {
        size_t start;
        size_t end;
        char *line;

        while (pos < len && (buf[pos] == '\r' || buf[pos] == '\n')) pos++;
        if (pos >= len) break;
        start = pos;
        while (pos < len && buf[pos] != '\r' && buf[pos] != '\n') pos++;
        end = pos;
        buf[end] = '\0';
        line = buf + start;
        if (pos < len) pos++;

        if (!saw_header) {
            if (strcmp(line, "SHEEPSTATION-WIZARD/1") != 0) return false;
            saw_header = true;
            continue;
        }
        if (!saw_version) {
            if (strncmp(line, "DISC_VERSION=", 13) != 0 ||
                !parse_positive_int(line + 13, 1, &out->disc_version)) {
                return false;
            }
            saw_version = true;
            continue;
        }
        if (out->count >= kMaxWizardItems) {
            /* Never offer to run a silently truncated setup plan. */
            return false;
        }
        if (!parse_item_line(line, &out->items[out->count])) {
            return false;
        }
        out->count++;
    }

    return saw_header && saw_version && out->count > 0;
}

static OSErr get_self_parent(short *out_vref, long *out_par_id, Boolean *first_start)
{
    ProcessSerialNumber me = {0, kCurrentProcess};
    ProcessInfoRec info;
    FSSpec self;
    OSErr err;

    memset(&info, 0, sizeof info);
    info.processInfoLength = sizeof info;
    info.processAppSpec = &self;
    err = GetProcessInformation(&me, &info);
    if (err != noErr) return err;
    *out_vref = self.vRefNum;
    *out_par_id = self.parID;
    /* The hidden QuickTime entry is a copy of the manual launcher. This
     * only narrows the initial selection, never grants install permission. */
    *first_start = self.name[0] == 11 && !memcmp(self.name + 1, "Start Setup", 11);
    return noErr;
}

static Boolean sheepssl_ca_ready(short root_vref, long root_dir)
{
    FSSpec spec;
    short ref = 0;
    long eof = 0;
    OSErr err;

    err = FSMakeFSSpec(root_vref, root_dir,
                       "\p:Secure Web Certificate:SheepStation CA.crt", &spec);
    if (err != noErr) return false;
    err = FSpOpenDF(&spec, fsRdPerm, &ref);
    if (err != noErr) return false;
    err = GetEOF(ref, &eof);
    FSClose(ref);
    return (err == noErr && eof > 0);
}

static void apply_applicability_hints(WizardManifest *m, short root_vref, long root_dir, Boolean first_start)
{
    Boolean checked_ca = false;
    Boolean ca_ready = false;
    int i;

    for (i = 0; i < m->count; i++) {
        WizardItem *item = &m->items[i];
        item->ca_not_ready = false;
        if (strcmp(item->applies_when, "sheepssl-on") == 0) {
            if (!checked_ca) {
                ca_ready = sheepssl_ca_ready(root_vref, root_dir);
                checked_ca = true;
            }
            if (!ca_ready) {
                item->checked = false;
                item->ca_not_ready = true;
                continue;
            }
        }
        item->checked = item->default_checked;
        /* Diagnostics are useful on demand, but require a configured network
         * or shared folder which may not exist immediately after setup. */
        if (first_start && (!strcmp(item->id, "network-check") ||
                            !strcmp(item->id, "shared-folder-helper")))
            item->checked = false;
    }
}

/* One layout for the entire manifest, including the 16-entry limit on a
 * 640 x 480 Mac. Review and results use the same order as the launch loop. */
enum { kChoose, kReview, kResults, kWidth = 564, kListTop = 67 };
extern pascal SInt32 DrawThemePrimaryGroup(const Rect *, UInt32);
extern pascal SInt32 DrawThemeFocusRect(const Rect *, Boolean);

typedef struct {
    WindowPtr window;
    ControlHandle primary, secondary, back, defaults, clear;
    WizardManifest *manifest;
    short page, cursor, stride, rowHeight, bottom, firstRow, listBottom, choiceBottom;
    Boolean initial[kMaxWizardItems];
    Boolean active, stopped, restart;
} SetupView;

static void caption(short x, short y, short w, short h, const char *text, Boolean large)
{
    Rect r = {y, x, y+h, x+w};
    UseThemeFont(large ? kThemeSystemFont : kThemeSmallSystemFont, kSmSystemScript);
    TETextBox((Ptr)text, (long)strlen(text), &r, kTeJustLeft);
}

static int selected_count(const SetupView *v)
{
    int n = 0;
    for (int i = 0; i < v->manifest->count; i++)
        if (v->manifest->items[i].checked) n++;
    return n;
}

static const char *outcome_name(const WizardItem *item)
{
    switch (item->outcome) {
        case kOutcomeRan: return "Unconfirmed";
        case kInstalled: return "Installed";
        case kRemoved: return "Removed";
        case kCanceled: return "Canceled";
        case kChildError: return "Failed";
        case kOutcomeFailed: return "Could not open";
        default: return "Skipped";
    }
}

extern pascal OSStatus DrawThemeListBoxFrame(const Rect *, UInt32);

/* The resource compiler and the lookup table share one mapping. The
 * three wizard-only icons below are defined in setup_guest_tools.r. */
static void tool_icon(const WizardItem *item, short x, short y)
{
    static const struct { const char *name; short resource; } ids[] = {
#include "wizard_icons.inc"
        {"sheepstation-printer", 209}, {"hibernate", 210}, {"webcam", 211}
    };
    Rect r = {y, x, y+16, x+16};
    for (unsigned i = 0; i < sizeof ids / sizeof ids[0]; i++) {
        if (!strcmp(item->id, ids[i].name) && PlotIconID(&r, 0, 0, ids[i].resource) == noErr)
            return;
    }
    PlotIconID(&r, 0, 0, 128);
}

/* Static labels, not sort buttons. The order is the actual launch order. */
static void heading(short left, short right, short top, const char *title)
{
    RGBColor shadow = {0x8888, 0x8888, 0x8888};
    ForeColor(whiteColor);
    MoveTo(left, top+16); LineTo(left, top); LineTo(right-1, top);
    RGBForeColor(&shadow);
    MoveTo(right-1, top); LineTo(right-1, top+16); LineTo(left, top+16);
    ForeColor(blackColor);
    UseThemeFont(kThemeSmallSystemFont, kSmSystemScript);
    MoveTo(left+7, top+12);
    DrawText((Ptr)title, 0, (short)strlen(title));
}

static void draw_setup(const SetupView *v)
{
    const WizardManifest *m = v->manifest;
    const WizardItem *focus = &m->items[v->cursor];
    int selected = selected_count(v);
    char text[144];
    Rect icon = {11, 17, 43, 49};
    if (v->page == kChoose) OffsetRect(&icon, 0, -8);
    Boolean choosing = v->page == kChoose;
    Rect list = {choosing ? v->firstRow-20 : 56, 16,
                 choosing ? v->listBottom : v->bottom, kWidth-16};
    UInt32 state = v->active ? 1 : 0;
    ForeColor(blackColor);
    if (!choosing || v->firstRow >= 56) {
        PlotIconID(&icon, 0, 0, 128);
        caption(60, 10, 360, 18, v->page == kChoose ? "Choose Guest Tools" :
                v->page == kReview ? "Review your choices" :
                v->stopped ? "Setup stopped" : "Setup results", true);
        if (!choosing) caption(60, 29, 484, 16,
                v->page == kReview ? "Tools will open in this order. Each may ask you to confirm changes." :
                "Unconfirmed means the tool did not report a result.", false);
        snprintf(text, sizeof text, "Guest Tools %ld", m->disc_version);
        caption(453, 12, 96, 16, text, false);
    }
    if (!choosing) DrawThemePrimaryGroup(&list, state);

    if (v->page == kChoose) {
        short y = v->firstRow + v->cursor * v->rowHeight;
        Rect ring = {y+1, 48, y+15, kWidth-24};
        Rect pane = {v->listBottom+8, 16, v->bottom, kWidth-16};
        DrawThemePrimaryGroup(&pane, state);
        DrawThemeListBoxFrame(&list, state);
        heading(16, 63, list.top, "Run");
        heading(63, 374, list.top, "Guest Tool");
        heading(374, kWidth-16, list.top, "During Setup");
        RGBColor saved;
        GetBackColor(&saved);
        BackColor(whiteColor);
        Rect body = {list.top+17, list.left, list.bottom, list.right};
        EraseRect(&body);
        for (int i = 0; i < m->count; i++) {
            const WizardItem *item = &m->items[i];
            short top = v->firstRow + i * v->rowHeight;
            tool_icon(item, 65, top+1);
            caption(87, top, 285, 17, item->name, true);
            caption(383, top+2, 154, 15, item->ca_not_ready ? "Certificate not ready" :
                    item->mode == kModeInteractive ? "Follow the prompts" :
                    (!strcmp(item->id, "hibernate") || !strcmp(item->id, "webcam")) ?
                    "May require restart" : "", false);
        }
        /* TextEdit erases its text boxes, including adjacent focus edges. */
        DrawThemeFocusRect(&ring, v->active);
        RGBBackColor(&saved);
        caption(28, pane.top+5, 510, 17, focus->name, true);
        caption(28, pane.top+24, 510, 28, focus->summary, false);
        snprintf(text, sizeof text, "Open later from the %s folder on the disc.", focus->folder);
        caption(28, pane.bottom-18, 510, 16, focus->ca_not_ready ?
                "Certificate not ready. Check SheepSSL on the host." :
                focus->mode == kModeInteractive ?
                "Return to Setup to continue or skip this tool." : text, false);
    } else {
        int row = 0;
        for (int i = 0; i < m->count; i++) {
            const WizardItem *item = &m->items[i];
            if (!item->checked) continue;
            short y = kListTop + row * v->stride;
            snprintf(text, sizeof text, "%d.", ++row);
            caption(30, y+2, 26, 16, text, false);
            tool_icon(item, 55, y+1);
            caption(78, y, 279, 18, item->name, true);
            caption(366, y+2, 170, 16, v->page == kResults ? outcome_name(item) :
                    item->ca_not_ready ? "Certificate not ready" :
                    item->mode == kModeInteractive ? "Follow the prompts" : "Wait for tool to close", false);
        }
    }
    if (v->page == kResults)
        caption(18, v->bottom+16, 317, 32, v->restart ?
                "Restart once to apply changes." : "You can open tools again from the disc.", false);
    else {
        snprintf(text, sizeof text, "%d of %d selected", selected, m->count);
        caption(18, v->bottom+18, 126, 18, text, false);
    }
}

static void refresh_setup(SetupView *v)
{
    Boolean choose = v->page == kChoose;
    Boolean results = v->page == kResults;
    SetPort(v->window);
    short bottom = v->choiceBottom;
    if (!choose) {
        int rows = selected_count(v);
        bottom = kListTop + (rows < 2 ? 2 : rows) * v->stride + 10;
    }
    if (bottom != v->bottom) {
        // Keep short runs compact. Move the controls together so Back can
        // restore the full list without losing any of the user's choices.
        v->bottom = bottom;
        SizeWindow(v->window, kWidth, bottom+49, true);
        if (!results) MoveControl(v->back, 240, bottom+13);
        MoveControl(v->secondary, 344, bottom+13);
        MoveControl(v->primary, 448, bottom+13);
    }
    for (int i = 0; i < v->manifest->count; i++) {
        WizardItem *item = &v->manifest->items[i];
        if (choose) {
            SetControlValue(item->ctrl, item->checked);
            ShowControl(item->ctrl);
        } else if (item->ctrl) HideControl(item->ctrl);
    }
    if (choose) {
        ShowControl(v->defaults);
        ShowControl(v->clear);
    } else if (!results) {
        HideControl(v->defaults);
        HideControl(v->clear);
    }
    ShowControl(v->primary);
    if (v->page == kReview) ShowControl(v->back); else if (!results) HideControl(v->back);
    if (!results || v->restart) ShowControl(v->secondary); else HideControl(v->secondary);
    HiliteControl(v->primary, choose && !selected_count(v) ? 255 : 0);
    SetControlTitle(v->primary, (ConstStringPtr)(choose ? "\pReview..." :
        !results ? "\pRun Tools" : v->restart ? "\pLater" : "\pDone"));
    InvalRect(&v->window->portRect);
}

static ControlHandle setup_button(WindowPtr win, short x, short y, short width, ConstStringPtr title)
{
    Rect r = {y, x, y+22, x+width};
    return NewControl(win, &r, title, false, 0, 0, 1, pushButProc, 0);
}

static Boolean awaiting, quit_requested;

static pascal OSErr quit_setup(const AppleEvent *event, AppleEvent *reply, long refcon)
{
    (void)event; (void)reply; (void)refcon;
    /* Finder may quit the wizard during shutdown. Never approve a pending
     * selection or initiate a second restart, or abandon an active child. */
    if (awaiting) return userCanceledErr;
    quit_requested = true;
    return noErr;
}

/* True means run the reviewed selection, or an explicit mouse click on
 * Restart on the results page. Return always means Later on that page. */
static Boolean run_setup(WizardManifest *m, Boolean results, Boolean stopped, Boolean restart)
{
    const Rect scr = qd.screenBits.bounds;
    SetupView view = {0}, *v = &view;
    v->manifest = m;
    v->page = results ? kResults : kChoose;
    v->active = true;
    v->restart = restart;
    v->stopped = stopped;
    v->stride = m->count <= 12 ? 22 : 288 / m->count;
    /* At 13-16 rows reclaim the decorative header before sacrificing the
     * description or pushing any buttons below the 480-pixel desktop. */
    v->rowHeight = m->count == 16 ? 17 : 18;
    v->firstRow = m->count <= 12 ? 59 : 26;
    v->listBottom = v->firstRow + m->count * v->rowHeight + 5;
    v->choiceBottom = v->bottom = v->listBottom + 80;
    short height = v->bottom + 49;
    short x = scr.left + (scr.right-scr.left-kWidth)/2;
    short y = scr.top + 42 + (scr.bottom-scr.top-height-64)/2;
    if (y < scr.top + 44) y = scr.top + 44;
    Rect bounds = {y,x,y+height,x+kWidth};
    /* On 9.2.2 a frontmost movableDBoxProc suppressed the Power-key
     * confirmation before Finder could send Quit. Keep the wizard modeless
     * even on the results screen with Restart available. */
    WindowPtr win = NewCWindow(NULL, &bounds, "\pSetup Guest Tools", false,
                                noGrowDocProc, (WindowPtr)-1L, false, 0);
    if (!win) goto failed;
    v->window = win;
    SetPort(win);
    SetThemeWindowBackground(win, kThemeBrushDialogBackgroundActive, false);
    ControlHandle root_ctrl = NULL;
    if (CreateRootControl(win, &root_ctrl) != noErr) goto failed;
    if (!results) {
        for (int i = 0; i < m->count; i++) {
            WizardItem *item = &m->items[i];
            short top = v->firstRow + v->rowHeight * i;
            Rect r = {top,26,top+v->rowHeight,46};
            v->initial[i] = item->checked;
            item->ctrl = NewControl(win, &r, "\p", false, item->checked, 0, 1, checkBoxProc, i);
            if (!item->ctrl) goto failed;
        }
    }
    short buttons = v->bottom + 13;
    if (!results) {
        v->defaults = setup_button(win, 133, buttons, 100, "\pDefaults");
        v->clear = setup_button(win, 243, buttons, 86, "\pClear All");
        v->back = setup_button(win, 240, buttons, 88, "\pBack");
        if (!v->back || !v->defaults || !v->clear) goto failed;
    }
    v->secondary = setup_button(win, 344, buttons, 92, results ? "\pRestart" : "\pCancel");
    v->primary = setup_button(win, 448, buttons, 100, "\pReview...");
    if (!v->primary || !v->secondary) goto failed;
    Boolean is_default = true;
    SetControlData(v->primary, kControlEntireControl, kControlPushButtonDefaultTag,
                   sizeof is_default, &is_default);
    refresh_setup(v);
    ShowWindow(win);
    SelectWindow(win);
    Boolean accepted = false, done = false;
    while (!done) {
        EventRecord ev;
        ControlHandle pressed = NULL;
        if (!WaitNextEvent(everyEvent, &ev, 30, NULL)) continue;
        switch (ev.what) {
            case kHighLevelEvent:
                AEProcessAppleEvent(&ev);
                if (quit_requested) done = true;
                break;
            case mouseDown: {
                WindowPtr hit_win = NULL;
                short part = FindWindow(ev.where, &hit_win);
                if (part == inMenuBar) {
                    long choice = MenuSelect(ev.where);
                    short menu_id = (short)(((unsigned long)choice >> 16) & 0xFFFFUL);
                    short menu_item = (short)((unsigned long)choice & 0xFFFFUL);
                    if (menu_id == 128 && menu_item > 0) {
                        MenuHandle apple_menu = GetMenuHandle(128);
                        if (apple_menu != NULL) {
                            Str255 item_name;
                            GetMenuItemText(apple_menu, menu_item, item_name);
                            OpenDeskAcc(item_name);
                            SetPort(win);
                        }
                    }
                    HiliteMenu(0);
                } else if (part == inDrag && hit_win == win) {
                    Rect drag_bounds = qd.screenBits.bounds;
                    InsetRect(&drag_bounds, 4, 4);
                    DragWindow(win, ev.where, &drag_bounds);
                } else if (part == inContent && hit_win == win) {
                    Point local_pt = ev.where;
                    ControlHandle ctrl = NULL;
                    short cpart;
                    SetPort(win);
                    GlobalToLocal(&local_pt);
                    cpart = FindControl(local_pt, win, &ctrl);
                    if (ctrl && cpart && TrackControl(ctrl, local_pt, NULL))
                        pressed = ctrl;
                    else if (!ctrl && v->page == kChoose && local_pt.h >= 48 &&
                             local_pt.h < kWidth-24 && local_pt.v >= v->firstRow &&
                             local_pt.v < v->listBottom-5) {
                        /* Reading a row must never opt into installing it. */
                        v->cursor = (local_pt.v - v->firstRow) / v->rowHeight;
                        InvalRect(&win->portRect);
                    }
                }
                break;
            }
            case keyDown:
            case autoKey: {
                unsigned char ch = ev.message & charCodeMask;
                if (ch == 0x1B || (ch == '.' && (ev.modifiers & cmdKey))) {
                    if (ev.what == keyDown) done = true;
                } else if (ch == 13 || ch == 3) {
                    if (ev.what == keyDown && selected_count(v)) pressed = v->primary;
                } else if (v->page == kChoose && !(ev.modifiers & cmdKey)) {
                    if (ch == ' ' && ev.what == keyDown) pressed = m->items[v->cursor].ctrl;
                    if (ch == 30 || ch == 31) {
                        v->cursor = (v->cursor + (ch == 30 ? m->count-1 : 1)) % m->count;
                        InvalRect(&win->portRect);
                    }
                } else if (v->page == kReview && ch == 28) pressed = v->back;
                break;
            }
            case updateEvt:
                if ((WindowPtr)ev.message == win) {
                    BeginUpdate(win);
                    SetPort(win);
                    EraseRect(&win->portRect);
                    draw_setup(v);
                    UpdateControls(win, win->visRgn);
                    EndUpdate(win);
                }
                break;
            case activateEvt:
                if ((WindowPtr)ev.message == win) {
                    v->active = (ev.modifiers & activeFlag) != 0;
                    SetPort(win);
                    SetThemeWindowBackground(win, v->active ? kThemeBrushDialogBackgroundActive :
                                             kThemeBrushDialogBackgroundInactive, true);
                    if (root_ctrl) {
                        if (v->active) ActivateControl(root_ctrl);
                        else DeactivateControl(root_ctrl);
                    }
                    if (v->active) refresh_setup(v);
                }
                break;
        }
        if (!pressed) continue;
        if (pressed == v->primary) {
            if (v->page == kChoose && selected_count(v)) v->page = kReview;
            else if (v->page != kChoose) {
                accepted = v->page == kReview;
                done = true;
            }
        } else if (pressed == v->secondary) {
            accepted = results && restart;
            done = true;
        } else if (pressed == v->back) v->page = kChoose;
        else if (pressed == v->defaults || pressed == v->clear) {
            for (int i = 0; i < m->count; i++) m->items[i].checked = pressed == v->defaults && v->initial[i];
        } else if (v->page == kChoose) {
            for (int i = 0; i < m->count; i++) {
                if (pressed == m->items[i].ctrl) {
                    v->cursor = i;
                    m->items[i].checked = !m->items[i].checked;
                    break;
                }
            }
        }
        if (!done) refresh_setup(v);
    }
    for (int i = 0; i < m->count; i++) m->items[i].ctrl = NULL;
    DisposeWindow(win);
    return accepted;
failed:
    if (win) DisposeWindow(win);
    if (results) {
        gt_alert(kAlertCautionAlert, "\pNot enough memory to show setup results.",
                 restart ? "\pSave your work, then choose Restart from the Finder's Special menu."
                         : "\pCheck the tools you ran before repeating setup.");
        return false;
    }
    gt_alert(kAlertStopAlert, "\pNot enough memory to display Guest Tools.",
             "\pClose other applications and try again.");
    return false;
}

static void bring_self_to_front(void)
{
    ProcessSerialNumber me = {0, kCurrentProcess};
    SetFrontProcess(&me);
}

static WaitResult prompt_stop_waiting(const char *item_name, Boolean timed_out)
{
    char msg_c[128];
    char expl_c[200];
    Str255 msg_p;
    Str255 expl_p;
    AlertStdAlertParamRec p;
    SInt16 item = 0;

    bring_self_to_front();
    snprintf(msg_c, sizeof msg_c,
             timed_out ? "\"%s\" is still open." : "Stop waiting for \"%s\"?",
             item_name);
    snprintf(expl_c, sizeof expl_c,
             "You can keep waiting for it to finish, skip waiting and move on, or stop the wizard. "
             "The running tool will not be closed.");
    gt_cstr_to_pstr(msg_c, msg_p);
    gt_cstr_to_pstr(expl_c, expl_p);

    memset(&p, 0, sizeof p);
    p.movable = true;
    p.defaultText = (ConstStringPtr) "\pKeep Waiting";
    p.otherText = (ConstStringPtr) "\pSkip Waiting";
    p.cancelText = (ConstStringPtr) "\pStop Wizard";
    p.defaultButton = kAlertStdAlertOKButton;
    p.cancelButton = kAlertStdAlertCancelButton;
    p.position = kWindowDefaultPosition;
    if (StandardAlert(kAlertNoteAlert, msg_p, expl_p, &p, &item) != noErr) {
        return kWaitSkipped;
    }
    if (item == kAlertStdAlertOKButton) return kWaitFinished; /* caller keeps waiting */
    if (item == kAlertStdAlertOtherButton) return kWaitSkipped;
    return kWaitStopWizard;
}

/* Completion alone says nothing about cancellation or a failed copy. Only a
 * confirmed change from the child being awaited earns a single final offer. */
static Boolean restart_pending;
static ProcessSerialNumber awaited;
static ItemOutcome reported;
static pascal OSErr note_restart(const AppleEvent *event, AppleEvent *reply, long refcon)
{
    ProcessSerialNumber sender;
    DescType type;
    Size size;
    long ack = 1;
    if (!awaiting || AEGetAttributePtr((AppleEvent *)event, keyAddressAttr, typeProcessSerialNumber, &type,
                          &sender, sizeof sender, &size) != noErr ||
        size != sizeof sender || sender.highLongOfPSN != awaited.highLongOfPSN ||
        sender.lowLongOfPSN != awaited.lowLongOfPSN)
        return errAEEventNotHandled;
    if (refcon) {
        if (reported != kOutcomeRan) return errAEEventNotHandled;
        reported = (ItemOutcome)refcon;
    }
    if (!refcon || refcon == kInstalled || refcon == kRemoved)
        restart_pending = true;
    return AEPutParamPtr(reply, keyDirectObject, 'long', &ack, sizeof ack);
}

static void request_finder_restart(void)
{
    OSType finder = 'MACS';
    AEAddressDesc target = {typeNull, NULL};
    AppleEvent event = {typeNull, NULL}, reply = {typeNull, NULL};
    OSErr err;
    err = AECreateDesc(typeApplSignature, &finder, sizeof finder, &target);
    if (!err) err = AECreateAppleEvent('FNDR', 'rest', &target, kAutoGenerateReturnID,
                                      kAnyTransactionID, &event);
    if (!err) err = AESend(&event, &reply, kAENoReply, kAENormalPriority, kAEDefaultTimeout, NULL, NULL);
    AEDisposeDesc(&reply);
    AEDisposeDesc(&event);
    AEDisposeDesc(&target);
    if (err) gt_alert(kAlertCautionAlert, "\pCould not ask Finder to restart.",
                      "\pChoose Restart from the Finder's Special menu when ready.");
}

static WaitResult wait_for_child(ProcessSerialNumber child_psn, const char *item_name)
{
    reported = kOutcomeRan;
    awaited = child_psn;
    awaiting = true;
    unsigned long next_prompt = TickCount() + 60UL * 60UL; /* 60 seconds */

    for (;;) {
        EventRecord ev;
        ProcessInfoRec pinfo;
        Boolean should_prompt = false;
        Boolean timed_out = false;

        memset(&pinfo, 0, sizeof pinfo);
        pinfo.processInfoLength = sizeof pinfo;
        if (GetProcessInformation(&child_psn, &pinfo) != noErr) {
            return kWaitFinished;
        }
        if (WaitNextEvent(everyEvent, &ev, 10, NULL)) {
            if (ev.what == kHighLevelEvent) AEProcessAppleEvent(&ev);
            if (ev.what == keyDown || ev.what == autoKey) {
                unsigned char ch = (unsigned char)(ev.message & charCodeMask);
                if (ch == 0x1B || (ch == '.' && (ev.modifiers & cmdKey) != 0)) {
                    should_prompt = true;
                }
            }
        }
        if (!should_prompt && (long)(TickCount() - next_prompt) >= 0) {
            should_prompt = true;
            timed_out = true;
        }
        if (should_prompt) {
            WaitResult wr = prompt_stop_waiting(item_name, timed_out);
            if (wr != kWaitFinished) return wr;
            /* prompt_stop_waiting brought Setup Guest Tools forward; return focus to the child. */
            SetFrontProcess(&child_psn);
            next_prompt = TickCount() + 60UL * 60UL;
        }
    }
}

static OSErr launch_component_entry(short root_vref, long root_dir, const WizardItem *item,
                                    ProcessSerialNumber *out_psn, Boolean *out_is_appl)
{
    char path[128];
    Str255 ppath;
    FSSpec spec;
    FInfo finfo;
    OSErr err;

    *out_is_appl = false;
    memset(out_psn, 0, sizeof *out_psn);

    snprintf(path, sizeof path, ":%s:%s", item->folder, item->entry);
    gt_cstr_to_pstr(path, ppath);
    err = FSMakeFSSpec(root_vref, root_dir, ppath, &spec);
    if (err != noErr) return err;

    err = FSpGetFInfo(&spec, &finfo);
    if (err != noErr) return err;

    if (finfo.fdType == 'APPL') {
        LaunchParamBlockRec lp;
        memset(&lp, 0, sizeof lp);
        lp.launchBlockID = extendedBlock;
        lp.launchEPBLength = extendedBlockLen;
        lp.launchControlFlags = launchContinue | launchNoFileFlags;
        lp.launchAppSpec = &spec;
        err = LaunchApplication(&lp);
        if (err == noErr) {
            *out_psn = lp.launchProcessSN;
            *out_is_appl = true;
        }
        return err;
    }

    return gt_open_in_finder(&spec);
}

static SInt16 prompt_interactive_step(const char *item_name)
{
    char msg_c[128];
    char expl_c[220];
    Str255 msg_p;
    Str255 expl_p;
    AlertStdAlertParamRec p;
    SInt16 item = 0;

    snprintf(msg_c, sizeof msg_c, "Finish \"%s\" when ready.", item_name);
    snprintf(expl_c, sizeof expl_c,
             "Complete any steps in \"%s\" (or the window it opened), then click Next to "
             "continue, Skip / Ignore to mark it skipped, or Stop Wizard to end setup.",
             item_name);
    gt_cstr_to_pstr(msg_c, msg_p);
    gt_cstr_to_pstr(expl_c, expl_p);

    memset(&p, 0, sizeof p);
    p.movable = true;
    p.defaultText = (ConstStringPtr) "\pNext";
    p.otherText = (ConstStringPtr) "\pSkip / Ignore";
    p.cancelText = (ConstStringPtr) "\pStop Wizard";
    p.defaultButton = kAlertStdAlertOKButton;
    p.cancelButton = kAlertStdAlertCancelButton;
    p.position = kWindowDefaultPosition;
    if (StandardAlert(kAlertNoteAlert, msg_p, expl_p, &p, &item) != noErr) {
        return kAlertStdAlertCancelButton;
    }
    return item;
}

int main(void)
{
    FSSpec idx_spec;
    char idx_buf[8192];
    size_t idx_len = 0;
    WizardManifest manifest;
    short root_vref = 0;
    long root_dir = 0;
    Boolean stopped_early = false;
    Boolean first_start = false;
    int i;

    gt_init_toolbox();
    RegisterAppearanceClient();
    AEEventHandlerUPP quit_handler = NewAEEventHandlerUPP(quit_setup);
    if (quit_handler)
        AEInstallEventHandler(kCoreEventClass, kAEQuitApplication, quit_handler, 0, false);
    AEEventHandlerUPP handler = NewAEEventHandlerUPP(note_restart);
    if (handler) {
        AEInstallEventHandler('NSGT', 'rReq', handler, 0, false);
        AEInstallEventHandler('NSGT', 'xIns', handler, kInstalled, false);
        AEInstallEventHandler('NSGT', 'xRem', handler, kRemoved, false);
        AEInstallEventHandler('NSGT', 'xCan', handler, kCanceled, false);
        AEInstallEventHandler('NSGT', 'xErr', handler, kChildError, false);
    }

    if (get_self_parent(&root_vref, &root_dir, &first_start) != noErr ||
        gt_document_beside_me("\pGuest Tools Index", &idx_spec) != noErr) {
        gt_alert(kAlertStopAlert,
                 "\p\"Guest Tools Index\" was not found beside this program.",
                 "\pRun Setup Guest Tools from the SheepStation Guest Tools disc.");
        return 0;
    }

    if (gt_read_file_text(&idx_spec, idx_buf, sizeof idx_buf, &idx_len) != noErr ||
        idx_len >= sizeof idx_buf - 1 ||
        !parse_wizard_index(idx_buf, idx_len, &manifest)) {
        gt_alert(kAlertStopAlert,
                 "\p\"Guest Tools Index\" is missing or unreadable.",
                 "\pEject Guest Tools and choose Insert Guest Tools again in SheepStation.");
        return 0;
    }

    apply_applicability_hints(&manifest, root_vref, root_dir, first_start);

    if (!run_setup(&manifest, false, false, false)) {
        return 0;
    }

    for (i = 0; i < manifest.count; i++) {
        manifest.items[i].outcome = manifest.items[i].checked ? kOutcomePending : kOutcomeNotSelected;
    }

    for (i = 0; i < manifest.count; i++) {
        WizardItem *item = &manifest.items[i];
        ProcessSerialNumber child_psn;
        Boolean is_appl = false;
        OSErr err;

        if (!item->checked) continue;

        err = launch_component_entry(root_vref, root_dir, item, &child_psn, &is_appl);
        if (err != noErr) {
            item->outcome = kOutcomeFailed;
            continue;
        }

        if (item->mode == kModeRun) {
            if (is_appl) {
                WaitResult wr = wait_for_child(child_psn, item->name);
                awaiting = false;
                if (wr == kWaitFinished) {
                    item->outcome = reported;
                    bring_self_to_front();
                } else {
                    item->outcome = reported == kOutcomeRan ? kOutcomeSkipped : reported;
                    if (wr != kWaitSkipped) {
                        stopped_early = true;
                        break;
                    }
                }
            } else {
                gt_yield_ticks(30);
                item->outcome = kOutcomeRan;
            }
        } else {
            SInt16 choice;
            gt_yield_ticks(45);
            choice = prompt_interactive_step(item->name);
            if (choice == kAlertStdAlertOKButton) {
                item->outcome = kOutcomeRan;
            } else if (choice == kAlertStdAlertOtherButton) {
                item->outcome = kOutcomeSkipped;
            } else {
                item->outcome = kOutcomeSkipped;
                stopped_early = true;
                break;
            }
        }
    }

    if (stopped_early) {
        for (i = 0; i < manifest.count; i++) {
            if (manifest.items[i].outcome == kOutcomePending) {
                manifest.items[i].outcome = kOutcomeSkipped;
            }
        }
    }

    /* The host displays this as an installation receipt. A child exit alone
     * proves nothing, and a removal needs a restart but no new receipt.
     * Certificate and time zone tools report their own success separately. */
    for (i = 0; i < manifest.count; i++) {
        if (manifest.items[i].outcome == kInstalled && manifest.disc_version > 0) {
            gt_emit_guest_tools_installed((unsigned long)manifest.disc_version, false, false);
            break;
        }
    }

    bring_self_to_front();
    if (run_setup(&manifest, true, stopped_early, restart_pending)) request_finder_restart();
    return 0;
}
