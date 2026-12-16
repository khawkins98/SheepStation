/*
 * "Setup Guest Tools": manifest-driven setup wizard for SheepStation Guest Tools (#3769).
 *
 * Reads ":Guest Tools Index" (SHEEPSTATION-WIZARD/1) beside this application rather than
 * hardcoding any component list. Checks ":Secure Web Certificate:SheepStation CA.crt" when
 * an item declares applies_when "sheepssl-on" (default-unchecking and noting "(CA not ready)"
 * if empty/missing, never hiding any item). Presents one native Appearance Manager checklist
 * dialog, then runs each selected item in order ("run" waits cooperatively; "interactive"
 * yields and prompts Next / Skip / Stop Wizard) and concludes with a summary alert.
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
    Rect summary_rect;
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
            /* Bounds guard: ignore extra items beyond the supported 16-item capacity. */
            continue;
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

static void draw_checklist_text(WindowPtr win, const WizardManifest *m, Boolean show_summaries)
{
    Rect title_rect;
    Rect sub_rect;
    char sub_text[128];
    const char *title = "Select the Guest Tools you want to set up:";
    int i;

    title_rect.top = 12;
    title_rect.left = 18;
    title_rect.bottom = 30;
    title_rect.right = win->portRect.right - 18;

    sub_rect.top = 31;
    sub_rect.left = 18;
    sub_rect.bottom = 48;
    sub_rect.right = win->portRect.right - 18;

    snprintf(sub_text, sizeof sub_text,
             "Guest Tools disc version %ld. Each tool can also be opened from its folder.",
             m->disc_version);

    ForeColor(blackColor);
    UseThemeFont(kThemeSystemFont, kSmSystemScript);
    TETextBox((Ptr)title, (long)strlen(title), &title_rect, kTeJustLeft);

    UseThemeFont(kThemeSmallSystemFont, kSmSystemScript);
    TETextBox((Ptr)sub_text, (long)strlen(sub_text), &sub_rect, kTeJustLeft);

    if (!show_summaries) return;

    for (i = 0; i < m->count; i++) {
        const WizardItem *item = &m->items[i];
        if (item->summary[0] != '\0') {
            TETextBox((Ptr)item->summary, (long)strlen(item->summary),
                      &item->summary_rect, kTeJustLeft);
        }
    }
}

static void build_checkbox_title(const WizardItem *item, Boolean inline_summary, Str255 out_pstr)
{
    char buf[256];
    if (inline_summary && item->summary[0] != '\0') {
        snprintf(buf, sizeof buf, "%s%s - %s",
                 item->name,
                 item->ca_not_ready ? " (CA not ready)" : "",
                 item->summary);
    } else {
        snprintf(buf, sizeof buf, "%s%s",
                 item->name,
                 item->ca_not_ready ? " (CA not ready)" : "");
    }
    gt_cstr_to_pstr(buf, out_pstr);
}

static void flash_button(ControlHandle btn)
{
    long ticks = 0;
    HiliteControl(btn, inButton);
    Delay(6, &ticks);
    HiliteControl(btn, 0);
}

static Boolean run_checklist_dialog(WizardManifest *m)
{
    const short win_w = 520;
    const short list_top = 56;
    const short btn_area = 48;
    const Rect scr = qd.screenBits.bounds;
    const short scr_w = (short)(scr.right - scr.left);
    const short scr_h = (short)(scr.bottom - scr.top);
    const short max_win_h = (short)(scr_h - 64);
    short row_stride = 48;
    short summary_h = 26;
    Boolean show_summaries = true;
    short win_h;
    short win_left;
    short win_top;
    Rect win_rect;
    WindowPtr win = NULL;
    ControlHandle root_ctrl = NULL;
    ControlHandle ok_btn = NULL;
    ControlHandle cancel_btn = NULL;
    Boolean is_default = true;
    Boolean is_active = true;
    Boolean accepted = false;
    Boolean done = false;
    short btn_top;
    Rect ok_rect;
    Rect cancel_rect;
    int i;

    if (list_top + m->count * row_stride + btn_area > max_win_h) {
        short avail = (short)(max_win_h - list_top - btn_area);
        short fit_stride = (short)(avail / m->count);
        if (fit_stride >= 34) {
            row_stride = fit_stride;
            summary_h = (short)(row_stride - 20);
        } else {
            row_stride = (fit_stride >= 22) ? fit_stride : 22;
            summary_h = 0;
            show_summaries = false;
        }
    }

    btn_top = (short)(list_top + m->count * row_stride + 10);
    win_h = (short)(btn_top + 36);
    win_left = (short)(scr.left + (scr_w - win_w) / 2);
    win_top = (short)(scr.top + 20 + (scr_h - 20 - win_h) / 2);
    if (win_top < scr.top + 42) win_top = (short)(scr.top + 42);

    win_rect.top = win_top;
    win_rect.left = win_left;
    win_rect.bottom = (short)(win_top + win_h);
    win_rect.right = (short)(win_left + win_w);

    win = NewCWindow(NULL, &win_rect, "\pSetup Guest Tools", false,
                     movableDBoxProc, (WindowPtr)-1L, false, 0);
    if (win == NULL) return false;

    SetPort(win);
    SetThemeWindowBackground(win, kThemeBrushDialogBackgroundActive, false);
    if (CreateRootControl(win, &root_ctrl) != noErr) {
        root_ctrl = NULL;
    }

    for (i = 0; i < m->count; i++) {
        WizardItem *item = &m->items[i];
        Rect cb_rect;
        Str255 cb_title;
        short top = (short)(list_top + i * row_stride);

        cb_rect.top = top;
        cb_rect.left = 18;
        cb_rect.bottom = (short)(top + 18);
        cb_rect.right = (short)(win_w - 18);

        item->summary_rect.top = (short)(top + 19);
        item->summary_rect.left = 38;
        item->summary_rect.bottom = (short)(top + 19 + summary_h);
        item->summary_rect.right = (short)(win_w - 18);

        build_checkbox_title(item, !show_summaries, cb_title);
        item->ctrl = NewControl(win, &cb_rect, cb_title, true,
                                item->checked ? 1 : 0, 0, 1, checkBoxProc, (long)i);
    }

    cancel_rect.top = btn_top;
    cancel_rect.left = (short)(win_w - 198);
    cancel_rect.bottom = (short)(btn_top + 22);
    cancel_rect.right = (short)(win_w - 114);
    cancel_btn = NewControl(win, &cancel_rect, "\pCancel", true, 0, 0, 1, pushButProc, 0);

    ok_rect.top = btn_top;
    ok_rect.left = (short)(win_w - 102);
    ok_rect.bottom = (short)(btn_top + 22);
    ok_rect.right = (short)(win_w - 18);
    ok_btn = NewControl(win, &ok_rect, "\pContinue", true, 0, 0, 1, pushButProc, 0);
    if (ok_btn != NULL) {
        SetControlData(ok_btn, kControlEntireControl, kControlPushButtonDefaultTag,
                       sizeof is_default, &is_default);
    }

    ShowWindow(win);
    SelectWindow(win);

    while (!done) {
        EventRecord ev;
        if (!WaitNextEvent(everyEvent, &ev, 30, NULL)) continue;

        switch (ev.what) {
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
                    if (ctrl != NULL && cpart != 0 && TrackControl(ctrl, local_pt, NULL) != 0) {
                        if (ctrl == ok_btn) {
                            accepted = true;
                            done = true;
                        } else if (ctrl == cancel_btn) {
                            accepted = false;
                            done = true;
                        } else {
                            SetControlValue(ctrl, 1 - GetControlValue(ctrl));
                        }
                    }
                }
                break;
            }
            case keyDown:
            case autoKey: {
                unsigned char ch = (unsigned char)(ev.message & charCodeMask);
                if (ch == 0x0D || ch == 0x03) {
                    if (ok_btn != NULL) flash_button(ok_btn);
                    accepted = true;
                    done = true;
                } else if (ch == 0x1B || (ch == '.' && (ev.modifiers & cmdKey) != 0)) {
                    if (cancel_btn != NULL) flash_button(cancel_btn);
                    accepted = false;
                    done = true;
                }
                break;
            }
            case updateEvt:
                if ((WindowPtr)ev.message == win) {
                    BeginUpdate(win);
                    SetPort(win);
                    EraseRect(&win->portRect);
                    draw_checklist_text(win, m, show_summaries);
                    UpdateControls(win, win->visRgn);
                    EndUpdate(win);
                }
                break;
            case activateEvt:
                if ((WindowPtr)ev.message == win) {
                    Boolean active = (ev.modifiers & activeFlag) != 0;
                    if (active != is_active) {
                        is_active = active;
                        SetPort(win);
                        SetThemeWindowBackground(win,
                            active ? kThemeBrushDialogBackgroundActive
                                   : kThemeBrushDialogBackgroundInactive,
                            true);
                        if (root_ctrl != NULL) {
                            if (active) ActivateControl(root_ctrl);
                            else DeactivateControl(root_ctrl);
                        }
                    }
                }
                break;
            default:
                break;
        }
    }

    for (i = 0; i < m->count; i++) {
        if (m->items[i].ctrl != NULL) {
            m->items[i].checked = (GetControlValue(m->items[i].ctrl) != 0);
        }
        m->items[i].ctrl = NULL;
    }

    DisposeWindow(win);
    return accepted;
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
static pascal OSErr note_restart(const AppleEvent *event, AppleEvent *reply, long refcon)
{
    ProcessSerialNumber sender;
    DescType type;
    Size size;
    long ack = 1; (void)refcon;
    if (AEGetAttributePtr((AppleEvent *)event, keyAddressAttr, typeProcessSerialNumber, &type,
                          &sender, sizeof sender, &size) != noErr ||
        size != sizeof sender || sender.highLongOfPSN != awaited.highLongOfPSN ||
        sender.lowLongOfPSN != awaited.lowLongOfPSN)
        return errAEEventNotHandled;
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
    awaited = child_psn;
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

static void append_outcome_group(char *dst, size_t cap, const char *label,
                                 const WizardManifest *m, ItemOutcome target, Boolean *has_any)
{
    int i;
    Boolean first = true;
    size_t len = strlen(dst);

    for (i = 0; i < m->count; i++) {
        if (m->items[i].outcome != target) continue;
        if (first) {
            if (*has_any && len + 1 < cap) {
                dst[len++] = '\r';
                dst[len] = '\0';
            }
            if (len + strlen(label) + 2 < cap) {
                len += (size_t)snprintf(dst + len, cap - len, "%s: ", label);
            }
            *has_any = true;
            first = false;
        } else if (len + 2 < cap) {
            len += (size_t)snprintf(dst + len, cap - len, ", ");
        }

        if (len + strlen(m->items[i].name) < cap - 4) {
            len += (size_t)snprintf(dst + len, cap - len, "%s", m->items[i].name);
        } else if (len + 3 < cap && (len < 3 || strcmp(dst + len - 3, "...") != 0)) {
            snprintf(dst + len, cap - len, "...");
            len = strlen(dst);
            break;
        }
    }
}

static void show_summary_alert(const WizardManifest *m, Boolean stopped_early)
{
    char expl_c[256];
    Str255 expl_p;
    Boolean has_any = false;

    expl_c[0] = '\0';
    /* Space in the alert is limited. Prioritize failures over a long list
     * of child launches. A child exiting does not establish installation. */
    append_outcome_group(expl_c, sizeof expl_c, "Could not open", m, kOutcomeFailed, &has_any);
    append_outcome_group(expl_c, sizeof expl_c, "Skipped", m, kOutcomeSkipped, &has_any);
    append_outcome_group(expl_c, sizeof expl_c, "Ran", m, kOutcomeRan, &has_any);
    if (!has_any) {
        snprintf(expl_c, sizeof expl_c, "No tools were selected.");
    }
    gt_cstr_to_pstr(expl_c, expl_p);

    bring_self_to_front();
    if (restart_pending) {
        /* Return selects Later. Restart is a separate, explicit action. */
        AlertStdAlertParamRec p;
        SInt16 hit = 0;
        memset(&p, 0, sizeof p);
        p.defaultText = "\pLater";
        p.otherText = "\pRestart";
        p.defaultButton = kAlertStdAlertOKButton;
        if (StandardAlert(kAlertNoteAlert,
                          stopped_early ? (ConstStringPtr)"\pSetup stopped. Restart once to apply changes."
                                        : (ConstStringPtr)"\pSetup finished. Restart once to apply changes.",
                          expl_p, &p, &hit) != noErr) {
            gt_alert(kAlertNoteAlert, "\pRestart later from the Finder's Special menu.", expl_p);
        } else if (hit == kAlertStdAlertOtherButton) {
            request_finder_restart();
        }
        return;
    }
    gt_alert(kAlertPlainAlert,
             stopped_early ? (ConstStringPtr) "\pSetup Guest Tools stopped."
                           : (ConstStringPtr) "\pSetup Guest Tools finished.",
             expl_p);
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
    AEEventHandlerUPP handler = NewAEEventHandlerUPP(note_restart);
    if (handler) AEInstallEventHandler('NSGT', 'rReq', handler, 0, false);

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

    if (!run_checklist_dialog(&manifest)) {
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
                if (wr == kWaitFinished) {
                    item->outcome = kOutcomeRan;
                    bring_self_to_front();
                } else {
                    item->outcome = kOutcomeSkipped;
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

    {
        /* Only emit disc_version from the wizard; Install Certificate and Set Time Zone
         * emit cert=1 / tz=1 themselves only after confirmed completion, so cancelling or
         * skipping inside child dialogs cannot forge cert/tz completion in vms.json. */
        Boolean ran_any = false;
        for (i = 0; i < manifest.count; i++) {
            if (manifest.items[i].outcome == kOutcomeRan) {
                ran_any = true;
                break;
            }
        }
        if (ran_any && manifest.disc_version > 0) {
            gt_emit_guest_tools_installed((unsigned long)manifest.disc_version, false, false);
        }
    }

    show_summary_alert(&manifest, stopped_early);
    return 0;
}
