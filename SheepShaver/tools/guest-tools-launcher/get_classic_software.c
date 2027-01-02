#include "guest_tools_common.h"
#include "restart_request.h"
#include "classic_software_copy.h"

#include <Processes.h>
#include <stdio.h>
#include <stdlib.h>

/* Multiverse.h omits these exports from NavigationLib and AppearanceLib. */
extern pascal OSErr NavGetDefaultDialogOptions(NavDialogOptions *options);
extern pascal SInt32 RegisterAppearanceClient(void);
extern pascal SInt32 CreateRootControl(WindowPtr window, ControlHandle *root);
extern pascal SInt32 SetThemeWindowBackground(WindowPtr window, UInt16 brush, Boolean redraw);
extern pascal OSErr SetControlData(ControlHandle inControl, SInt16 inPart,
                                   ResType inTagName, Size inSize, const void *inData);
extern pascal OSErr ActivateControl(ControlHandle inControl);
extern pascal OSErr DeactivateControl(ControlHandle inControl);
extern pascal SInt32 UseThemeFont(UInt16 font, ScriptCode script);

enum {
    kMaxIndexBytes = 64 * 1024,
    kMaxRows = 256,
    kPageRows = 3,
    kRowHeight = 82,
    kRowTop = 55,
    kMargin = 16,
    kNavAllowMultipleFilesFlag = 1 << 7,
    kRootDirectoryID = 2,
    kThemeBrushDialogBackgroundActive = 1,
    kThemeBrushDialogBackgroundInactive = 2,
    kThemeSystemFont = 0,
    kThemeSmallSystemFont = 1,
    kControlEntireControl = 0,
    kControlPushButtonDefaultTag = 'dflt',
    kInstallButtonWidth = 84,
    kHostPickerButtonWidth = 140,
    kSecondaryHostButtonWidth = 124,
    kQuitButtonWidth = 76,
    kButtonGap = 8,
    kPollIntervalTicks = 30,
    osMask = 1 << osEvt
};

/* Mixed Mode ProcInfo for the 68k stub below: kRegisterBased, 4-byte result in D0,
 * 4-byte Pascal string pointer in A0. Retro68's Multiverse.h exposes the register
 * and size codes but omits the MixedMode.h shift macros. */
enum {
    kHostActionResultInfo = (kFourByteCode << 4) | (kRegisterD0 << 6),
    kHostActionA0Info = (kFourByteCode | (kRegisterA0 << 2)) << 11,
    kHostActionProcInfo = kRegisterBased | kHostActionResultInfo | kHostActionA0Info
};
_Static_assert(TARGET_CPU_PPC && sizeof(void *) == 4 && sizeof(UInt32) == 4,
               "Mixed Mode 68k stub requires PPC32 CFM");
_Static_assert(kHostActionProcInfo == 0x00009832,
               "kRegisterBased | 4B D0 result | 4B A0 param");

/* Reuses SheepShaver's existing OP_DEBUG_STR (M68K_EMUL_OPCODE_BASE 0xfe43 +
 * OP_DEBUG_STR 36 == 0xfe67) so no new selector is added to the sealed ROM
 * compatibility plan. Pre-seeding d0 = 0 guarantees a safe false return on
 * emulators that do not recognize the allowlisted host-action string. */
static UInt16 kHostActionStub[] = {
    0x2f08, /* move.l a0,-(sp)  -> [sp+4] after next push = pstr_addr */
    0x42a7, /* clr.l  -(sp)     -> [sp+0] = dummy return address slot */
    0x7000, /* moveq  #0,d0     -> default 0 on older emulators */
    0xfe67, /* M68K_EMUL_OP_DEBUG_STR */
    0x508f, /* addq.l #8,sp */
    0x4e75  /* rts */
};

static Boolean trigger_host_classic_software(void)
{
    static Boolean cache_synced = false;
    static ConstStr255Param const msg = "\p[SHEEPSTATION-ACTION]devices.classicsoftware";
    if (!gt_host_present()) {
        return false;
    }
    if (!cache_synced) {
        MakeDataExecutable(kHostActionStub, sizeof kHostActionStub);
        cache_synced = true;
    }
    return CallUniversalProc((UniversalProcPtr)(void *)kHostActionStub,
                             kHostActionProcInfo, msg) == 1;
}

typedef struct {
    Destination destination;
    Str31 basename;
    const char *title;
    const char *credit;
    const char *description;
    Boolean checked;
    char outcome[144];
} Software;

typedef struct {
    char *text;
    Software *rows;
    int count;
    short volume;
    long directory;
} Payload;

typedef struct {
    WindowPtr window;
    ControlHandle root;
    ControlHandle choose, choose_host, install, quit, previous, next;
    ControlHandle checkbox[kPageRows];
    short width;
    short footer;
    int per_page;
    int first;
    Boolean is_active;
    Boolean can_install;
    Boolean host_picker_mode;
    Boolean has_sibling_payload;
    Boolean waiting_for_host;
    short ignore_volume;
    Boolean finished;
    Boolean needs_restart;
    const char *installing_title;
    Payload payload;
} Installer;

static const char *const destination_labels[] = {
    "Application", "Extension", "Control panel", "Appearance theme"
};
static ConstStr255Param const payload_name = "\pClassic Software Payload";
static Boolean quit_requested;

static char *next_line(char **cursor)
{
    char *line = *cursor;
    char *end = strpbrk(line, "\r\n");
    if (end == NULL) {
        *cursor = line + strlen(line);
    } else {
        char newline = *end;
        *end++ = '\0';
        if (newline == '\r' && *end == '\n') ++end;
        *cursor = end;
    }
    return line;
}

static Boolean parse_row(char *line, Software *row)
{
    char *fields[6];
    for (unsigned i = 0; i < sizeof fields / sizeof fields[0]; ++i) {
        fields[i] = line;
        char *separator = strchr(line, '|');
        if (i == 5) {
            if (separator != NULL) return false;
        } else {
            if (separator == NULL) return false;
            *separator = '\0';
            line = separator + 1;
        }
    }

    if (strcmp(fields[0], "0") != 0 && strcmp(fields[0], "1") != 0) return false;
    if (strcmp(fields[1], "app") == 0) row->destination = kApplication;
    else if (strcmp(fields[1], "extension") == 0) row->destination = kExtension;
    else if (strcmp(fields[1], "control-panel") == 0) row->destination = kControlPanel;
    else if (strcmp(fields[1], "theme") == 0) row->destination = kTheme;
    else return false;

    size_t basename_length = strlen(fields[2]);
    if (basename_length == 0 || basename_length > 31 || strpbrk(fields[2], ":/\\") != NULL ||
        strcmp(fields[2], ".") == 0 || strcmp(fields[2], "..") == 0 ||
        fields[3][0] == '\0' || fields[4][0] == '\0' ||
        fields[5][0] == '\0') return false;

    row->basename[0] = (unsigned char)basename_length;
    memcpy(row->basename + 1, fields[2], basename_length);
    row->title = fields[3];
    row->credit = fields[4];
    row->description = fields[5];
    /* Every package on a prepared volume was explicitly selected by the user on the host
     * (system add-ons are opt-in there), so honor the prepared index's selection flag. */
    row->checked = (fields[0][0] == '1');
    return true;
}

static void release_payload(Payload *payload)
{
    free(payload->rows);
    free(payload->text);
    memset(payload, 0, sizeof *payload);
}

static const char *load_payload(short volume, long directory, Payload *current)
{
    Payload candidate = {0};
    FSSpec index;
    size_t size;
    candidate.volume = volume;
    candidate.directory = directory;
    if (FSMakeFSSpec(volume, directory, "\pClassic Software Index", &index) != noErr) {
        return "Choose the folder containing Classic Software Index.";
    }

    /* One extra byte beyond the limit lets the bounded reader detect truncation. */
    candidate.text = malloc(kMaxIndexBytes + 2);
    candidate.rows = calloc(kMaxRows, sizeof *candidate.rows);
    const char *problem = "There is not enough memory to read this payload.";
    if (candidate.text == NULL || candidate.rows == NULL) goto invalid;

    problem = "The Classic Software Index could not be read.";
    if (gt_read_file_text(&index, candidate.text, kMaxIndexBytes + 2, &size) != noErr) goto invalid;
    problem = "The index exceeds 64 KB or 256 items.";
    if (size > kMaxIndexBytes) goto invalid;
    problem = "The index is malformed or uses an unsupported format.";
    for (size_t i = 0; i < size; ++i) {
        unsigned char byte = (unsigned char)candidate.text[i];
        if ((byte < ' ' && byte != '\r' && byte != '\n') || byte == 0x7f) goto invalid;
    }
    char *cursor = candidate.text;
    if (strcmp(next_line(&cursor), "SHEEPSTATION-CLASSIC-SOFTWARE/1") != 0) goto invalid;
    while (*cursor != '\0') {
        if (candidate.count == kMaxRows) {
            problem = "The index exceeds 64 KB or 256 items.";
            goto invalid;
        }
        if (!parse_row(next_line(&cursor), &candidate.rows[candidate.count])) goto invalid;
        ++candidate.count;
    }

    release_payload(current);
    *current = candidate;
    return NULL;

invalid:
    release_payload(&candidate);
    return problem;
}

static Boolean volume_still_mounted(short vref)
{
    if (vref == 0) return false;
    HParamBlockRec pb = {0};
    pb.volumeParam.ioVRefNum = vref;
    return PBHGetVInfoSync(&pb) == noErr && !gt_is_ejected(&pb);
}

static Boolean find_mounted_payload(short ignore_volume, short *out_volume, long *out_directory)
{
    short best_vol = 0;
    long best_dir = 0;

    for (short i = 1; i < INT16_MAX; ++i) {
        HParamBlockRec pb = {0};
        Str255 name;
        pb.volumeParam.ioNamePtr = name;
        pb.volumeParam.ioVolIndex = i;
        if (PBHGetVInfoSync(&pb) != noErr) break;
        if (gt_is_ejected(&pb)) continue;

        short vref = pb.volumeParam.ioVRefNum;
        if (ignore_volume != 0 && vref == ignore_volume) continue;
        long dir = 0;
        FSSpec folder_spec, index_spec;
        if (FSMakeFSSpec(vref, kRootDirectoryID, payload_name, &folder_spec) == noErr &&
            classic_folder_id(&folder_spec, &dir) == noErr &&
            FSMakeFSSpec(vref, dir, "\pClassic Software Index", &index_spec) == noErr) {
            /* Prefer the most recently mounted self-contained Classic Software volume. */
            best_vol = vref;
            best_dir = dir;
        } else if (name[0] == payload_name[0] &&
                   memcmp(name + 1, payload_name + 1, name[0]) == 0 &&
                   FSMakeFSSpec(vref, kRootDirectoryID, "\pClassic Software Index", &index_spec) == noErr) {
            best_vol = vref;
            best_dir = kRootDirectoryID;
        }
    }
    if (best_vol == 0) return false;
    *out_volume = best_vol;
    *out_directory = best_dir;
    return true;
}

static void bring_to_front(WindowPtr window)
{
    ProcessSerialNumber psn;
    if (GetCurrentProcess(&psn) == noErr) {
        SetFrontProcess(&psn);
    }
    SelectWindow(window);
    ShowWindow(window);
}

static void show_problem(const char *problem)
{
    Str255 explanation;
    gt_cstr_to_pstr(problem, explanation);
    gt_alert(kAlertStopAlert, "\pCould not open the Classic Software payload.", explanation);
}

static OSErr select_payload(FSSpec *folder)
{
    NavDialogOptions options;
    NavReplyRecord reply = {0};
    OSErr err = NavGetDefaultDialogOptions(&options);
    if (err != noErr) return err;
    options.dialogOptionFlags &= ~kNavAllowMultipleFilesFlag;
    gt_cstr_to_pstr("Choose Classic Software Payload", options.windowTitle);
    gt_cstr_to_pstr("Select the folder containing Classic Software Index.", options.message);
    err = NavChooseFolder(NULL, &reply, &options, NULL, NULL, NULL);
    if (err != noErr) return err;
    if (reply.validRecord) {
        AEKeyword keyword;
        DescType type;
        long length;
        err = AEGetNthPtr(&reply.selection, 1, typeFSS, &keyword, &type,
                          folder, sizeof *folder, &length);
        if (err == noErr && length != sizeof *folder) err = paramErr;
    } else {
        err = userCanceledErr;
    }
    NavDisposeReply(&reply);
    return err;
}

static void text_line(const char *text, short left, short top, short right, short height)
{
    Rect bounds;
    SetRect(&bounds, left, top, right, top + height);
    TETextBox((Ptr)text, (long)strlen(text), &bounds, teJustLeft);
}

static void draw_installer(const Installer *ui)
{
    short right = ui->width - kMargin;
    ForeColor(blackColor);
    UseThemeFont(kThemeSystemFont, smSystemScript);
    text_line(ui->installing_title != NULL ? "Installing selected software..."
              : ui->finished ? "Installation results"
              : ui->payload.text == NULL
                  ? (ui->waiting_for_host ? "Waiting for Classic Software..."
                                          : "Get Classic Software")
                  : "Choose the software to install.",
              kMargin, 11, right, 19);
    UseThemeFont(kThemeSmallSystemFont, smSystemScript);
    if (ui->payload.text == NULL) {
        text_line(ui->waiting_for_host
                      ? "Pick the software you want in SheepStation's Software Library on your "
                        "host Mac. This window loads it automatically when ready. (If "
                        "SheepStation asks you to eject Guest Tools, quit this window first.)"
                      : "Click Choose Software... to pick classic apps, Appearance themes, and "
                        "add-ons on your host Mac. When ready, SheepStation mounts them here "
                        "automatically. Or use Choose Folder... to open an existing payload.",
                  kMargin, kRowTop, right, ui->footer - kRowTop - 12);
        return;
    }
    if (ui->payload.count == 0) {
        text_line("This payload contains no software entries.", kMargin, kRowTop, right, 30);
        return;
    }
    if (ui->installing_title != NULL) {
        char progress[128];
        snprintf(progress, sizeof progress, "Installing %s...", ui->installing_title);
        text_line(progress, kMargin, 32, right, 18);
    } else if (ui->finished) {
        text_line(ui->needs_restart ? "Restart Mac OS 9 when ready to load the system add-ons."
                                   : "The selected software has been processed.",
                  kMargin, 32, right, 18);
    } else {
        text_line("Extensions and control panels may require a restart. Themes apply in Appearance.",
                  kMargin, 32, right, 18);
    }

    for (int i = 0; i < ui->per_page && ui->first + i < ui->payload.count; ++i) {
        const Software *row = &ui->payload.rows[ui->first + i];
        short top = kRowTop + i * kRowHeight;
        short detail_left = kMargin + 19;
        if (ui->finished) {
            UseThemeFont(kThemeSystemFont, smSystemScript);
            text_line(row->title, kMargin, top, right, 19);
            UseThemeFont(kThemeSmallSystemFont, smSystemScript);
            text_line(row->outcome, kMargin, top + 39, right, 41);
            detail_left = kMargin;
        } else {
            text_line(row->description, detail_left, top + 42, right, 36);
        }
        char credit[256];
        snprintf(credit, sizeof credit, "%s | Source: %s",
                 destination_labels[row->destination], row->credit);
        text_line(credit, detail_left, top + 20, right, 20);
    }

    int last = ui->first + ui->per_page;
    if (last > ui->payload.count) last = ui->payload.count;
    char page[64];
    snprintf(page, sizeof page, "Items %d-%d of %d", ui->first + 1, last, ui->payload.count);
    text_line(page, kMargin + 139, ui->footer - 23, right, 18);
}

static ControlHandle make_control(Installer *ui, short x, short y, short w, short h,
                                  ConstStr255Param title, short kind)
{
    Rect bounds;
    SetRect(&bounds, x, y, x + w, y + h);
    return NewControl(ui->window, &bounds, title, false, 0, 0, 1, kind, 0);
}

static void set_default_button(ControlHandle button, Boolean is_default)
{
    if (button != NULL) {
        SetControlData(button, kControlEntireControl, kControlPushButtonDefaultTag,
                       sizeof is_default, &is_default);
    }
}

static void flash_button(ControlHandle button)
{
    long ticks = 0;
    if (button == NULL) return;
    HiliteControl(button, inButton);
    Delay(6, &ticks);
    HiliteControl(button, 0);
}

static void handle_update(Installer *ui)
{
    BeginUpdate(ui->window);
    SetPort(ui->window);
    EraseRect(&ui->window->portRect);
    draw_installer(ui);
    UpdateControls(ui->window, ui->window->visRgn);
    EndUpdate(ui->window);
}

static void sync_button_hilite(Installer *ui)
{
    if (ui->payload.count > ui->per_page) {
        if (ui->previous != NULL) {
            HiliteControl(ui->previous, ui->first > 0 ? 0 : 255);
        }
        if (ui->next != NULL) {
            HiliteControl(ui->next, ui->first + ui->per_page < ui->payload.count ? 0 : 255);
        }
    }
    if (!ui->finished && ui->install != NULL) {
        HiliteControl(ui->install, (ui->payload.text == NULL || ui->can_install) ? 0 : 255);
    }
}

static void handle_activate(Installer *ui, Boolean active)
{
    if (active == ui->is_active) return;
    ui->is_active = active;
    SetPort(ui->window);
    SetThemeWindowBackground(ui->window,
                             active ? kThemeBrushDialogBackgroundActive
                                    : kThemeBrushDialogBackgroundInactive,
                             true);
    if (ui->root != NULL) {
        if (active) {
            ActivateControl(ui->root);
            /* Re-apply per-control disabled hiliting after root activation restores children. */
            sync_button_hilite(ui);
        } else {
            DeactivateControl(ui->root);
        }
    }
}

/* Yield cooperatively during multi-file copies so Mac OS 9 stays responsive
 * and repaints this window if uncovered or switched in/out. */
static void copy_yield(void *ctx)
{
    Installer *ui = (Installer *)ctx;
    EventRecord ev;
    if (!WaitNextEvent((short)(updateMask | osMask | activMask), &ev, 0, NULL)) return;
    if (ev.what == updateEvt && (WindowPtr)ev.message == ui->window) {
        handle_update(ui);
    } else if (ev.what == activateEvt && (WindowPtr)ev.message == ui->window) {
        handle_activate(ui, (ev.modifiers & activeFlag) != 0);
    }
}

static void redraw_now(Installer *ui)
{
    SetPort(ui->window);
    InvalRect(&ui->window->portRect);
    for (int i = 0; i < 4; ++i) {
        EventRecord ev;
        if (!WaitNextEvent((short)(updateMask | osMask | activMask), &ev, 0, NULL)) break;
        if (ev.what == updateEvt && (WindowPtr)ev.message == ui->window) {
            handle_update(ui);
        } else if (ev.what == activateEvt && (WindowPtr)ev.message == ui->window) {
            handle_activate(ui, (ev.modifiers & activeFlag) != 0);
        }
    }
}

static void layout_action_buttons(Installer *ui, Boolean host_picker)
{
    short install_w = host_picker ? kHostPickerButtonWidth : kInstallButtonWidth;
    short install_x = ui->width - kMargin - install_w;
    short quit_x = install_x - kButtonGap - kQuitButtonWidth;
    SetControlTitle(ui->install, host_picker ? "\pChoose Software..." : "\pInstall");
    SizeControl(ui->install, install_w, 22);
    MoveControl(ui->install, install_x, ui->footer);
    MoveControl(ui->quit, quit_x, ui->footer);
    ui->host_picker_mode = host_picker;
}

static Boolean request_host_software_picker(Installer *ui)
{
    if (trigger_host_classic_software()) return true;
    gt_alert(kAlertNoteAlert,
             "\pGet Classic Software",
             "\pOpen Devices -> Optical Drive -> Software Library... in SheepStation, "
             "or click Choose Folder... to select a prepared payload folder.");
    SetPort(ui->window);
    return false;
}

static void refresh(Installer *ui)
{
    Boolean any_checked = false;
    Boolean host_picker = (ui->payload.text == NULL);
    for (int i = 0; i < ui->payload.count; ++i) {
        if (ui->payload.rows[i].checked) any_checked = true;
    }
    ui->can_install = any_checked;
    for (int i = 0; i < ui->per_page; ++i) {
        ControlHandle cb = ui->checkbox[i];
        if (!ui->finished && ui->first + i < ui->payload.count) {
            const Software *row = &ui->payload.rows[ui->first + i];
            Str255 title;
            gt_cstr_to_pstr(row->title, title);
            SetControlTitle(cb, title);
            SetControlValue(cb, row->checked);
            ShowControl(cb);
        } else {
            HideControl(cb);
        }
    }
    if (ui->payload.count > ui->per_page) {
        ShowControl(ui->previous);
        ShowControl(ui->next);
        HiliteControl(ui->previous, ui->first > 0 ? 0 : 255);
        HiliteControl(ui->next, ui->first + ui->per_page < ui->payload.count ? 0 : 255);
    } else {
        HideControl(ui->previous);
        HideControl(ui->next);
    }
    if (ui->finished) {
        HideControl(ui->install);
        HideControl(ui->choose);
        HideControl(ui->choose_host);
        set_default_button(ui->install, false);
        SetControlTitle(ui->quit, "\pDone");
        MoveControl(ui->quit, ui->width - 100, ui->footer);
        set_default_button(ui->quit, true);
    } else {
        if (host_picker != ui->host_picker_mode) {
            layout_action_buttons(ui, host_picker);
        }
        if (!host_picker && !ui->has_sibling_payload) {
            ShowControl(ui->choose_host);
        } else {
            HideControl(ui->choose_host);
        }
        HiliteControl(ui->install, (host_picker || any_checked) ? 0 : 255);
        set_default_button(ui->install, true);
    }
    SetPort(ui->window);
    InvalRect(&ui->window->portRect);
}

static void install_selection(Installer *ui)
{
    if (!gt_boot_volume_is_writable()) {
        gt_alert(kAlertStopAlert,
                 "\pStartup disk is read-only.",
                 "\pCannot install Classic Software while started from a locked disc. "
                 "Start up from your Mac OS 9.2.2 hard disk first.");
        return;
    }
    CursHandle watch = GetCursor(watchCursor);
    if (watch != NULL) SetCursor(*watch);
    for (int i = 0; i < ui->payload.count; ++i) {
        Software *row = &ui->payload.rows[i];
        if (!row->checked) {
            strcpy(row->outcome, "Skipped.");
            continue;
        }
        ui->installing_title = row->title;
        redraw_now(ui);
        FSSpec source = {ui->payload.volume, ui->payload.directory, {0}};
        memcpy(source.name, row->basename, sizeof row->basename);
        if (classic_install(&source, row->destination, row->outcome, sizeof row->outcome,
                            copy_yield, ui) &&
            (row->destination == kExtension || row->destination == kControlPanel)) {
            if (!ui->needs_restart) ui->needs_restart = !gt_defer_restart();
        }
    }
    ui->installing_title = NULL;
    InitCursor();
    ui->finished = true;
    ui->first = 0;
}

static void choose_folder(Installer *ui)
{
    FSSpec folder;
    OSErr err = select_payload(&folder);
    if (err == userCanceledErr) return;
    if (err != noErr) {
        show_problem("Mac OS could not select the payload folder.");
        return;
    }
    long directory;
    const char *problem = classic_folder_id(&folder, &directory) == noErr
        ? load_payload(folder.vRefNum, directory, &ui->payload)
        : "Choose the folder or disc containing Classic Software Index.";
    if (problem != NULL) show_problem(problem);
    else {
        ui->waiting_for_host = false;
        ui->ignore_volume = 0;
        ui->first = 0;
    }
    SetPort(ui->window);
}

static void open_apple_menu(Point where)
{
    long choice = MenuSelect(where);
    short item = (short)(choice & 0xFFFF);
    if ((choice >> 16) == 128 && item > 0) {
        Str255 name;
        GetMenuItemText(GetMenuHandle(128), item, name);
        OpenDeskAcc(name);
    }
    HiliteMenu(0);
}

static pascal OSErr handle_quit(const AppleEvent *event, AppleEvent *reply, long refcon)
{
    (void)event;
    (void)reply;
    (void)refcon;
    quit_requested = true;
    return noErr;
}

static Boolean run_installer(Installer *ui)
{
    const Rect screen = qd.screenBits.bounds;
    int available_rows = (screen.bottom - screen.top - 169) / kRowHeight;
    ui->per_page = available_rows < kPageRows ? available_rows : kPageRows;
    if (ui->per_page < 1) ui->per_page = 1;
    ui->width = screen.right - screen.left - 20;
    if (ui->width > 540) ui->width = 540;
    ui->footer = kRowTop + ui->per_page * kRowHeight + 27;
    short height = ui->footer + 38;
    short top = screen.top + 26 + (screen.bottom - screen.top - 26 - height) / 2;
    short left = screen.left + (screen.right - screen.left - ui->width) / 2;
    Rect bounds;
    SetRect(&bounds, left, top, left + ui->width, top + height);
    ui->window = NewCWindow(NULL, &bounds, "\pGet Classic Software", false, movableDBoxProc,
                            (WindowPtr)-1L, true, 0);
    if (ui->window == NULL) return false;

    ui->is_active = true;
    SetPort(ui->window);
    SetThemeWindowBackground(ui->window, kThemeBrushDialogBackgroundActive, false);
    if (CreateRootControl(ui->window, &ui->root) != noErr) {
        ui->root = NULL;
    }
    for (int i = 0; i < ui->per_page; ++i) {
        ui->checkbox[i] = make_control(ui, kMargin, kRowTop + i * kRowHeight,
                                       ui->width - 2 * kMargin, 19, "\p", checkBoxProc);
        if (ui->checkbox[i] == NULL) goto unavailable;
    }
    ui->previous = make_control(ui, kMargin, ui->footer - 27, 60, 21, "\pPrevious", pushButProc);
    ui->next = make_control(ui, kMargin + 66, ui->footer - 27, 60, 21, "\pNext", pushButProc);
    ui->choose = make_control(ui, kMargin, ui->footer, 112, 22, "\pChoose Folder...", pushButProc);
    ui->choose_host = make_control(ui, kMargin + 112 + kButtonGap, ui->footer,
                                   kSecondaryHostButtonWidth, 22, "\pChoose Software...", pushButProc);
    ui->quit = make_control(ui, ui->width - kMargin - kInstallButtonWidth - kButtonGap - kQuitButtonWidth,
                            ui->footer, kQuitButtonWidth, 22, "\pQuit", pushButProc);
    ui->install = make_control(ui, ui->width - kMargin - kInstallButtonWidth,
                               ui->footer, kInstallButtonWidth, 22, "\pInstall", pushButProc);
    if (ui->previous == NULL || ui->next == NULL || ui->choose == NULL ||
        ui->choose_host == NULL || ui->quit == NULL || ui->install == NULL) goto unavailable;
    ui->host_picker_mode = false;
    layout_action_buttons(ui, ui->payload.text == NULL);
    set_default_button(ui->install, true);
    ShowControl(ui->choose);
    ShowControl(ui->quit);
    ShowControl(ui->install);
    refresh(ui);
    ShowWindow(ui->window);
    SelectWindow(ui->window);

    unsigned long last_poll_ticks = TickCount();
    Boolean done = false;
    while (!done) {
        EventRecord event;
        Boolean got_event = WaitNextEvent(everyEvent, &event, kPollIntervalTicks, NULL);
        unsigned long now_ticks = TickCount();
        if (now_ticks - last_poll_ticks >= kPollIntervalTicks) {
            last_poll_ticks = now_ticks;
            if (ui->waiting_for_host && ui->payload.text == NULL) {
                short mounted_vol = 0;
                long mounted_dir = 0;
                if (find_mounted_payload(ui->ignore_volume, &mounted_vol, &mounted_dir)) {
                    const char *problem = load_payload(mounted_vol, mounted_dir, &ui->payload);
                    ui->waiting_for_host = false;
                    ui->ignore_volume = 0;
                    if (problem != NULL) {
                        show_problem(problem);
                    } else {
                        ui->finished = false;
                        ui->first = 0;
                    }
                    refresh(ui);
                    bring_to_front(ui->window);
                }
            } else if (ui->payload.text != NULL && !ui->has_sibling_payload &&
                       ui->installing_title == NULL && !volume_still_mounted(ui->payload.volume)) {
                /* Host detached our previous session volume (e.g. swapped in a newer
                 * Classic Software selection). Reload the replacement if mounted, or
                 * clear the stale vRefNum so Install cannot fail on an unmounted volume. */
                short mounted_vol = 0;
                long mounted_dir = 0;
                if (find_mounted_payload(0, &mounted_vol, &mounted_dir) &&
                    load_payload(mounted_vol, mounted_dir, &ui->payload) == NULL) {
                    ui->finished = false;
                    ui->first = 0;
                    refresh(ui);
                    bring_to_front(ui->window);
                } else {
                    release_payload(&ui->payload);
                    ui->finished = false;
                    ui->first = 0;
                    refresh(ui);
                }
            }
        }
        if (!got_event) continue;
        if (event.what == updateEvt && (WindowPtr)event.message == ui->window) {
            handle_update(ui);
        } else if (event.what == activateEvt && (WindowPtr)event.message == ui->window) {
            handle_activate(ui, (event.modifiers & activeFlag) != 0);
        } else if (event.what == kHighLevelEvent) {
            AEProcessAppleEvent(&event);
            done = quit_requested;
        } else if (event.what == keyDown) {
            unsigned char ch = (unsigned char)(event.message & charCodeMask);
            if (ch == 0x0D || ch == 0x03) {
                if (ui->finished) {
                    flash_button(ui->quit);
                    done = true;
                } else if (ui->payload.text == NULL) {
                    flash_button(ui->install);
                    if (request_host_software_picker(ui)) {
                        ui->waiting_for_host = true;
                        refresh(ui);
                    }
                } else if (ui->can_install) {
                    flash_button(ui->install);
                    install_selection(ui);
                    refresh(ui);
                }
            } else if (ch == 27 ||
                       ((event.modifiers & cmdKey) && (ch == '.' || ch == 'q' || ch == 'Q'))) {
                done = true;
            }
        } else if (event.what == mouseDown) {
            WindowPtr hit;
            short part = FindWindow(event.where, &hit);
            if (part == inMenuBar) {
                open_apple_menu(event.where);
                SetPort(ui->window);
            } else if (hit != ui->window) continue;
            else if (part == inGoAway) done = TrackGoAway(hit, event.where);
            else if (part == inDrag) {
                Rect drag_bounds = qd.screenBits.bounds;
                InsetRect(&drag_bounds, 4, 4);
                DragWindow(hit, event.where, &drag_bounds);
            } else if (part == inContent && FrontWindow() != hit) SelectWindow(hit);
            else if (part == inContent) {
                ControlHandle control;
                Point point = event.where;
                SetPort(hit);
                GlobalToLocal(&point);
                if (FindControl(point, hit, &control) == 0 ||
                    TrackControl(control, point, NULL) == 0) continue;

                if (control == ui->quit) done = true;
                else if (control == ui->choose) choose_folder(ui);
                else if (control == ui->choose_host) {
                    if (request_host_software_picker(ui)) {
                        ui->ignore_volume = ui->payload.volume;
                        release_payload(&ui->payload);
                        ui->waiting_for_host = true;
                        ui->first = 0;
                    }
                }
                else if (control == ui->install) {
                    if (ui->payload.text == NULL) {
                        if (request_host_software_picker(ui)) {
                            ui->waiting_for_host = true;
                        }
                    } else if (ui->can_install) {
                        install_selection(ui);
                    }
                }
                else if (control == ui->previous) {
                    if (ui->first > 0) {
                        ui->first -= ui->per_page;
                        if (ui->first < 0) ui->first = 0;
                    }
                } else if (control == ui->next) {
                    if (ui->first + ui->per_page < ui->payload.count) {
                        ui->first += ui->per_page;
                    }
                }
                else {
                    for (int i = 0; i < ui->per_page; ++i) {
                        if (control == ui->checkbox[i]) {
                            Software *row = &ui->payload.rows[ui->first + i];
                            row->checked = !row->checked;
                            break;
                        }
                    }
                }
                if (!done) refresh(ui);
            }
        }
    }
    DisposeWindow(ui->window);
    return true;

unavailable:
    DisposeWindow(ui->window);
    return false;
}

int main(void)
{
    Installer ui = {0};
    FSSpec sibling;
    gt_init_toolbox();
    if (!gt_boot_volume_is_writable()) {
        gt_alert(kAlertStopAlert,
                 "\pStartup disk is read-only.",
                 "\pCannot install Classic Software while started from a locked disc. "
                 "Start up from your Mac OS 9.2.2 hard disk first.");
        return 0;
    }
    RegisterAppearanceClient();
    /* Finder's Restart and Shut Down send a normal Quit Apple event. */
    AEEventHandlerUPP quit_handler = NewAEEventHandlerUPP(handle_quit);
    if (quit_handler != NULL) {
        AEInstallEventHandler(kCoreEventClass, kAEQuitApplication, quit_handler, 0, false);
    }
    const char *problem = NULL;
    long directory;
    if (gt_document_beside_me(payload_name, &sibling) == noErr) {
        ui.has_sibling_payload = true;
        problem = classic_folder_id(&sibling, &directory) == noErr
            ? load_payload(sibling.vRefNum, directory, &ui.payload)
            : "Classic Software Payload beside this application must be a folder.";
    } else {
        short volume = 0;
        long mounted_dir = 0;
        if (find_mounted_payload(0, &volume, &mounted_dir)) {
            problem = load_payload(volume, mounted_dir, &ui.payload);
        }
    }
    if (problem != NULL) show_problem(problem);
    if (!run_installer(&ui)) {
        gt_alert(kAlertStopAlert, "\pCould not open Get Classic Software.", NULL);
    }
    if (quit_handler != NULL) {
        AERemoveEventHandler(kCoreEventClass, kAEQuitApplication, quit_handler, false);
        DisposeAEEventHandlerUPP(quit_handler);
    }
    release_payload(&ui.payload);
    return 0;
}
