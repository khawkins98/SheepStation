/*
 * "SheepStation Dock": Optional Classic Mac OS 9 floating dock launcher bar
 * for SheepStation Guest Tools (WC-3b).
 *
 * Clean-room notice:
 *   100% original Apple Macintosh Toolbox C implementation written from scratch
 *   against SheepStation's guest_tools_common.h and Retro68 Multiverse.h.
 *   Zero code, resources, or structure from dadanobel/ptolemy-dock (Tier 3
 *   Forbidden) is imported, copied, or referenced.
 *
 * Safety invariants:
 *   - Never modifies System Folder:Startup Items or Apple Menu Items on launch.
 *   - Startup Items / Apple Menu installation is strictly opt-in via the
 *     explicit "Install..." dialog and its unchecked-by-default checkbox.
 *   - Self-contained fork copies flush the target volume (FlushVol) after
 *     atomic temp-file rename.
 */
#include "guest_tools_common.h"

#include <stdio.h>
#include <string.h>

/* AppearanceLib exports omitted by Retro68's Multiverse.h. */
extern pascal SInt32 RegisterAppearanceClient(void);
extern pascal SInt32 CreateRootControl(WindowPtr window, ControlHandle *root);
extern pascal SInt32 SetThemeWindowBackground(WindowPtr window, UInt16 brush, Boolean redraw);
extern pascal OSErr SetControlData(ControlHandle inControl, SInt16 inPart,
                                   ResType inTagName, Size inSize, const void *inData);
extern pascal OSErr ActivateControl(ControlHandle inControl);
extern pascal OSErr DeactivateControl(ControlHandle inControl);
extern pascal SInt32 UseThemeFont(UInt16 font, ScriptCode script);
extern pascal SInt32 DrawThemePrimaryGroup(const Rect *inRect, UInt32 inState);

enum {
    kOnSystemDisk = -32768,
    kDontCreateFolder = false,
    kCreateFolder = true,
    fsRtDirID = 2,
    kHierMenu = -1,
    kApplicationsFolderType = 'apps',
    kDirectoryAttr = 0x10,
    kIsAlias = 0x8000,
    kHasBeenInited = 0x0100,

    kThemeBrushDialogBackgroundActive = 1,
    kThemeBrushDialogBackgroundInactive = 2,
    kThemeSmallSystemFont = 1,
    kThemeSystemFont = 0,
    kControlEntireControl = 0,
    kControlPushButtonDefaultTag = 'dflt',
    kSmSystemScript = -1,
    kTeJustLeft = 0,

    kDockWidth = 564,
    kDockHeight = 44,
    kMaxMenuEntries = 24,
    kPopupMenuBaseID = 200,

    kFileMenuID = 129,
    kFileInstallItem = 1,
    kFileRefreshItem = 2,
    kFileQuitItem = 4,

    kDockMenuID = 130,
    kDockFinderItem = 1,
    kDockControlPanelsItem = 2,
    kDockAppleMenuItem = 3,
    kDockSettingsItem = 4,
    kDockAppsItem = 5
};

typedef struct {
    FSSpec spec;
    Boolean is_appl;
} DockEntry;

typedef struct {
    WindowPtr window;
    ControlHandle root;
    ControlHandle btn_finder;
    ControlHandle btn_cpanels;
    ControlHandle btn_apple;
    ControlHandle btn_settings;
    ControlHandle btn_apps;
    ControlHandle btn_install;
    Boolean active;
    Boolean done;
    Boolean installed_startup;
    Boolean installed_apple;
    char status_note[96];
} DockUI;

static ConstStr255Param const kDockAppName = "\pSheepStation Dock";
static ConstStr255Param const kSettingsAppName = "\pSheepStation Settings";

static Boolean pstr_eq_ci(ConstStr255Param pstr, const char *cstr)
{
    size_t len = strlen(cstr);
    size_t i;
    if (pstr == NULL || pstr[0] != len) return false;
    for (i = 0; i < len; i++) {
        unsigned char a = pstr[i + 1];
        unsigned char b = (unsigned char)cstr[i];
        if (a >= 'A' && a <= 'Z') a = (unsigned char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = (unsigned char)(b - 'A' + 'a');
        if (a != b) return false;
    }
    return true;
}

static Boolean same_fsspec(const FSSpec *a, const FSSpec *b)
{
    return a->vRefNum == b->vRefNum &&
           a->parID == b->parID &&
           a->name[0] == b->name[0] &&
           memcmp(a->name + 1, b->name + 1, a->name[0]) == 0;
}

static Boolean get_self_spec(FSSpec *out)
{
    ProcessSerialNumber psn = {0, kCurrentProcess};
    ProcessInfoRec info;
    memset(&info, 0, sizeof info);
    info.processInfoLength = sizeof info;
    info.processAppSpec = out;
    return GetProcessInformation(&psn, &info) == noErr;
}

static Boolean check_installed_in(OSType folder_type, FSSpec *out_spec, Boolean *is_self)
{
    short vref = 0;
    long dir_id = 0;
    FSSpec spec;
    FSSpec self_spec;

    if (is_self) *is_self = false;
    if (FindFolder(kOnSystemDisk, folder_type, kDontCreateFolder, &vref, &dir_id) != noErr)
        return false;
    if (FSMakeFSSpec(vref, dir_id, kDockAppName, &spec) != noErr)
        return false;
    if (out_spec) *out_spec = spec;
    if (is_self && get_self_spec(&self_spec))
        *is_self = same_fsspec(&self_spec, &spec);
    return true;
}

static void refresh_install_flags(DockUI *ui)
{
    ui->installed_startup = check_installed_in(kStartupFolderType, NULL, NULL);
    ui->installed_apple = check_installed_in(kAppleMenuFolderType, NULL, NULL);
}

static OSErr copy_fork(FSSpec *src, FSSpec *dst, Boolean resource)
{
    short in_ref = 0;
    short out_ref = 0;
    long rem = 0;
    static char buf[16384];
    OSErr err;

    err = resource ? FSpOpenRF(src, fsRdPerm, &in_ref) : FSpOpenDF(src, fsRdPerm, &in_ref);
    if (err != noErr) return err;
    err = GetEOF(in_ref, &rem);
    if (err != noErr || rem == 0) {
        FSClose(in_ref);
        return err;
    }
    err = resource ? FSpOpenRF(dst, fsWrPerm, &out_ref) : FSpOpenDF(dst, fsWrPerm, &out_ref);
    if (err != noErr) {
        FSClose(in_ref);
        return err;
    }
    while (err == noErr && rem > 0) {
        long chunk = rem < (long)sizeof(buf) ? rem : (long)sizeof(buf);
        long actual = chunk;
        err = FSRead(in_ref, &actual, buf);
        if (err == noErr && actual != chunk) err = eofErr;
        if (err == noErr) {
            err = FSWrite(out_ref, &actual, buf);
            if (err == noErr && actual != chunk) err = ioErr;
        }
        rem -= chunk;
    }
    {
        OSErr close_out = FSClose(out_ref);
        OSErr close_in = FSClose(in_ref);
        if (err != noErr) return err;
        if (close_out != noErr) return close_out;
        return close_in;
    }
}

static OSErr copy_self_to_folder(OSType folder_type)
{
    FSSpec self_spec, dst_spec, tmp_spec;
    CInfoPBRec src_info, dst_info;
    short vref = 0;
    long dir_id = 0;
    OSErr err;

    if (!get_self_spec(&self_spec)) return fnfErr;
    err = FindFolder(kOnSystemDisk, folder_type, kCreateFolder, &vref, &dir_id);
    if (err != noErr) return err;

    err = FSMakeFSSpec(vref, dir_id, "\pSheepStation Dock.tmp", &tmp_spec);
    if (err == noErr) (void)FSpDelete(&tmp_spec);
    else if (err != fnfErr) return err;

    memset(&src_info, 0, sizeof src_info);
    src_info.hFileInfo.ioVRefNum = self_spec.vRefNum;
    src_info.hFileInfo.ioDirID = self_spec.parID;
    src_info.hFileInfo.ioNamePtr = self_spec.name;
    err = PBGetCatInfoSync(&src_info);
    if (err != noErr) return err;

    err = FSpCreate(&tmp_spec, src_info.hFileInfo.ioFlFndrInfo.fdCreator,
                    src_info.hFileInfo.ioFlFndrInfo.fdType, smSystemScript);
    if (err != noErr) return err;

    if (src_info.hFileInfo.ioFlLgLen != 0)
        err = copy_fork(&self_spec, &tmp_spec, false);
    if (err == noErr && src_info.hFileInfo.ioFlRLgLen != 0)
        err = copy_fork(&self_spec, &tmp_spec, true);
    if (err != noErr) {
        (void)FSpDelete(&tmp_spec);
        return err;
    }

    memset(&dst_info, 0, sizeof dst_info);
    dst_info.hFileInfo.ioVRefNum = tmp_spec.vRefNum;
    dst_info.hFileInfo.ioDirID = tmp_spec.parID;
    dst_info.hFileInfo.ioNamePtr = tmp_spec.name;
    if (PBGetCatInfoSync(&dst_info) == noErr) {
        dst_info.hFileInfo.ioFlFndrInfo = src_info.hFileInfo.ioFlFndrInfo;
        dst_info.hFileInfo.ioFlFndrInfo.fdFlags &= (short)~kHasBeenInited;
        dst_info.hFileInfo.ioFlFndrInfo.fdLocation.h = 0;
        dst_info.hFileInfo.ioFlFndrInfo.fdLocation.v = 0;
        dst_info.hFileInfo.ioDirID = tmp_spec.parID;
        (void)PBSetCatInfoSync(&dst_info);
    }

    err = FSMakeFSSpec(vref, dir_id, kDockAppName, &dst_spec);
    if (err == noErr) {
        if (same_fsspec(&self_spec, &dst_spec)) {
            (void)FSpDelete(&tmp_spec);
            return noErr;
        }
        err = FSpDelete(&dst_spec);
        if (err != noErr) {
            (void)FSpDelete(&tmp_spec);
            return err;
        }
    } else if (err != fnfErr) {
        (void)FSpDelete(&tmp_spec);
        return err;
    }

    err = FSpRename(&tmp_spec, kDockAppName);
    if (err != noErr) {
        (void)FSpDelete(&tmp_spec);
        return err;
    }
    return FlushVol(NULL, vref);
}

static OSErr launch_or_open_spec(const FSSpec *spec, Boolean is_appl)
{
    if (is_appl) {
        LaunchParamBlockRec lp;
        FSSpec target = *spec;
        memset(&lp, 0, sizeof lp);
        lp.launchBlockID = extendedBlock;
        lp.launchEPBLength = extendedBlockLen;
        lp.launchControlFlags = launchContinue | launchNoFileFlags;
        lp.launchAppSpec = &target;
        return LaunchApplication(&lp);
    }
    return gt_open_in_finder(spec);
}

static void launch_finder(void)
{
    ProcessSerialNumber psn;
    short sys_vref = 0;
    long sys_dir = 0;
    FSSpec root_spec;

    if (gt_running_process('MACS', &psn)) {
        SetFrontProcess(&psn);
        return;
    }
    if (FindFolder(kOnSystemDisk, kSystemFolderType, kDontCreateFolder, &sys_vref, &sys_dir) == noErr &&
        FSMakeFSSpec(sys_vref, fsRtDirID, "\p", &root_spec) == noErr) {
        (void)gt_open_in_finder(&root_spec);
    }
}

static void launch_settings_app(void)
{
    static const OSType kFolders[] = { kControlPanelFolderType, kAppleMenuFolderType };
    FSSpec self_spec, spec;
    ProcessSerialNumber psn;
    unsigned i;

    for (i = 0; i < sizeof(kFolders) / sizeof(kFolders[0]); i++) {
        short vref = 0;
        long dir_id = 0;
        if (FindFolder(kOnSystemDisk, kFolders[i], kDontCreateFolder, &vref, &dir_id) == noErr &&
            FSMakeFSSpec(vref, dir_id, kSettingsAppName, &spec) == noErr &&
            gt_is_app_with_creator(&spec, 'NSGT')) {
            (void)launch_or_open_spec(&spec, true);
            return;
        }
    }

    if (get_self_spec(&self_spec)) {
        if (FSMakeFSSpec(self_spec.vRefNum, self_spec.parID, kSettingsAppName, &spec) == noErr &&
            gt_is_app_with_creator(&spec, 'NSGT')) {
            (void)launch_or_open_spec(&spec, true);
            return;
        }
        /* From Guest Tools disc (:SheepStation Dock: -> :SheepStation Settings:SheepStation Settings). */
        if (FSMakeFSSpec(self_spec.vRefNum, self_spec.parID,
                         "\p::SheepStation Settings:SheepStation Settings", &spec) == noErr &&
            gt_is_app_with_creator(&spec, 'NSGT')) {
            (void)launch_or_open_spec(&spec, true);
            return;
        }
    }

    /* Check running processes for SheepStation Settings if already open. */
    psn.highLongOfPSN = 0;
    psn.lowLongOfPSN = kNoProcess;
    while (GetNextProcess(&psn) == noErr) {
        ProcessInfoRec info;
        Str255 pname;
        memset(&info, 0, sizeof info);
        info.processInfoLength = sizeof info;
        info.processName = pname;
        if (GetProcessInformation(&psn, &info) == noErr &&
            info.processSignature == 'NSGT' &&
            pstr_eq_ci(pname, "SheepStation Settings")) {
            SetFrontProcess(&psn);
            return;
        }
    }

    gt_alert(kAlertNoteAlert,
             "\p\"SheepStation Settings\" was not found.",
             "\pOpen \"SheepStation Settings\" from the SheepStation Guest Tools disc, or install it in Control Panels.");
}

static void append_literal_menu_item(MenuHandle menu, ConstStr255Param title)
{
    short count;
    AppendMenu(menu, "\px");
    count = CountMItems(menu);
    if (count > 0) SetMenuItemText(menu, count, title);
}

static int scan_folder_items(OSType folder_type, Boolean apps_only,
                             DockEntry *entries, int max_entries,
                             FSSpec *out_folder_spec)
{
    short vref = 0;
    long dir_id = 0;
    short idx;
    int count = 0;
    FSSpec self_spec;
    Boolean have_self = get_self_spec(&self_spec);

    if (out_folder_spec) memset(out_folder_spec, 0, sizeof *out_folder_spec);
    if (FindFolder(kOnSystemDisk, folder_type, kDontCreateFolder, &vref, &dir_id) != noErr)
        return 0;
    if (out_folder_spec) (void)FSMakeFSSpec(vref, dir_id, "\p", out_folder_spec);

    for (idx = 1; count < max_entries; idx++) {
        CInfoPBRec cpb;
        Str255 name;
        FSSpec item_spec;
        Boolean is_folder;
        Boolean is_appl;

        memset(&cpb, 0, sizeof cpb);
        name[0] = 0;
        cpb.hFileInfo.ioVRefNum = vref;
        cpb.hFileInfo.ioDirID = dir_id;
        cpb.hFileInfo.ioNamePtr = name;
        cpb.hFileInfo.ioFDirIndex = idx;
        if (PBGetCatInfoSync(&cpb) != noErr) break;
        if (name[0] == 0 || name[1] == '.') continue;

        is_folder = (cpb.hFileInfo.ioFlAttrib & kDirectoryAttr) != 0;
        if (apps_only && is_folder) continue;
        if (FSMakeFSSpec(vref, dir_id, name, &item_spec) != noErr) continue;
        if (have_self && same_fsspec(&self_spec, &item_spec)) continue;

        is_appl = (!is_folder && cpb.hFileInfo.ioFlFndrInfo.fdType == 'APPL');
        if (!is_folder && (cpb.hFileInfo.ioFlFndrInfo.fdFlags & kIsAlias) != 0) {
            FSSpec resolved = item_spec;
            Boolean target_is_folder = false;
            Boolean was_aliased = false;
            if (ResolveAliasFile(&resolved, true, &target_is_folder, &was_aliased) == noErr) {
                FInfo rinfo;
                if (!target_is_folder && FSpGetFInfo(&resolved, &rinfo) == noErr &&
                    rinfo.fdType == 'APPL') {
                    is_appl = true;
                }
                if (apps_only && !is_appl) continue;
                /* Launch resolved target directly and use resolved filename for the menu entry. */
                entries[count].spec = resolved;
                entries[count].is_appl = is_appl;
                count++;
                continue;
            }
            if (apps_only) continue;
        }
        if (apps_only && !is_appl) continue;

        entries[count].spec = item_spec;
        entries[count].is_appl = is_appl;
        count++;
    }
    return count;
}

static void show_folder_popup(WindowPtr win, ControlHandle anchor,
                              OSType folder_type, ConstStr255Param open_label,
                              ConstStr255Param empty_label, Boolean apps_only,
                              OSType fallback_folder_type)
{
    DockEntry entries[kMaxMenuEntries];
    FSSpec folder_spec = {0};
    int count = 0;
    MenuHandle menu;
    Point pt = {0, 0};
    long choice;
    short chosen;

    count = scan_folder_items(folder_type, apps_only, entries, kMaxMenuEntries, &folder_spec);
    if (apps_only && count < kMaxMenuEntries && fallback_folder_type != 0) {
        int extra = scan_folder_items(fallback_folder_type, true,
                                      entries + count, kMaxMenuEntries - count, NULL);
        count += extra;
    }

    menu = NewMenu(kPopupMenuBaseID, "\p");
    if (menu == NULL) return;
    append_literal_menu_item(menu, open_label);
    if (count > 0) {
        int i;
        AppendMenu(menu, "\p(-");
        for (i = 0; i < count; i++) {
            append_literal_menu_item(menu, entries[i].spec.name);
        }
    } else {
        AppendMenu(menu, "\p(-");
        append_literal_menu_item(menu, empty_label);
        DisableItem(menu, 3);
    }

    if (anchor != NULL) {
        Rect r = (*anchor)->contrlRect;
        pt.h = r.left;
        pt.v = r.bottom + 2;
    } else {
        pt.h = 16;
        pt.v = 36;
    }
    SetPort(win);
    LocalToGlobal(&pt);
    InsertMenu(menu, kHierMenu);
    choice = PopUpMenuSelect(menu, pt.v, pt.h, 1);
    DeleteMenu(kPopupMenuBaseID);
    DisposeMenu(menu);

    chosen = (short)(choice & 0xFFFFL);
    if (chosen == 1 && folder_spec.vRefNum != 0) {
        (void)gt_open_in_finder(&folder_spec);
    } else if (chosen >= 3 && (chosen - 3) < count) {
        int idx = chosen - 3;
        (void)launch_or_open_spec(&entries[idx].spec, entries[idx].is_appl);
    }
}

static void draw_install_dialog(WindowPtr dlg, Boolean active, Boolean has_startup, Boolean has_apple)
{
    Rect grp = {14, 14, 114, 376};
    Rect div = {124, 14, 126, 376};
    const char *state_str;

    SetPort(dlg);
    ForeColor(blackColor);
    DrawThemePrimaryGroup(&grp, active ? 1u : 0u);
    UseThemeFont(kThemeSystemFont, kSmSystemScript);
    {
        Rect hdr = {24, 26, 42, 364};
        static const char kTitle[] = "Install SheepStation Dock on this Mac";
        TETextBox((Ptr)kTitle, (long)sizeof(kTitle) - 1, &hdr, kTeJustLeft);
    }
    UseThemeFont(kThemeSmallSystemFont, kSmSystemScript);
    state_str = (has_startup && has_apple)
        ? "Installed in Startup Items and Apple Menu Items."
        : has_startup ? "Installed in Startup Items (opt-in active)."
        : has_apple ? "Installed in Apple Menu Items."
        : "Not yet installed on your startup disk (optional).";
    {
        Rect st_r = {92, 28, 108, 364};
        TETextBox((Ptr)state_str, (long)strlen(state_str), &st_r, kTeJustLeft);
    }
    (void)div;
}

static void open_install_dialog(DockUI *ui)
{
    const Rect scr = qd.screenBits.bounds;
    short w = 390;
    short h = 166;
    short x = scr.left + (scr.right - scr.left - w) / 2;
    short y = scr.top + 44 + (scr.bottom - scr.top - h - 44) / 2;
    Rect bounds = {y, x, y + h, x + w};
    WindowPtr dlg;
    ControlHandle root = NULL;
    ControlHandle cb_startup = NULL;
    ControlHandle cb_apple = NULL;
    ControlHandle btn_install = NULL;
    ControlHandle btn_remove = NULL;
    ControlHandle btn_cancel = NULL;
    Boolean done = false;
    Boolean dlg_active = true;
    Boolean is_default = true;

    refresh_install_flags(ui);
    dlg = NewCWindow(NULL, &bounds, "\pInstall SheepStation Dock", false,
                     movableDBoxProc, (WindowPtr)-1L, false, 0);
    if (!dlg) {
        gt_alert(kAlertStopAlert, "\pNot enough memory to open Install dialog.", NULL);
        return;
    }
    SetPort(dlg);
    SetThemeWindowBackground(dlg, kThemeBrushDialogBackgroundActive, false);
    if (CreateRootControl(dlg, &root) != noErr) {
        DisposeWindow(dlg);
        return;
    }

    {
        Rect r_cb1 = {46, 26, 66, 364};
        Rect r_cb2 = {68, 26, 88, 364};
        Rect r_rem = {130, 14, 152, 98};
        Rect r_can = {130, 198, 152, 282};
        Rect r_ins = {130, 292, 152, 376};
        /* Opt-in strictly unchecked by default unless already installed there. */
        cb_startup = NewControl(dlg, &r_cb1, "\pLaunch automatically at startup (Startup Items)",
                                true, ui->installed_startup ? 1 : 0, 0, 1, checkBoxProc, 0);
        cb_apple = NewControl(dlg, &r_cb2, "\pAdd to Apple Menu Items",
                              true, ui->installed_apple ? 1 : 0, 0, 1, checkBoxProc, 0);
        btn_remove = NewControl(dlg, &r_rem, "\pRemove", true, 0, 0, 1, pushButProc, 0);
        btn_cancel = NewControl(dlg, &r_can, "\pCancel", true, 0, 0, 1, pushButProc, 0);
        btn_install = NewControl(dlg, &r_ins, "\pApply", true, 0, 0, 1, pushButProc, 0);
    }
    if (!cb_startup || !cb_apple || !btn_remove || !btn_cancel || !btn_install) {
        DisposeWindow(dlg);
        return;
    }
    if (!ui->installed_startup && !ui->installed_apple) {
        HiliteControl(btn_remove, 255);
    }
    SetControlData(btn_install, kControlEntireControl, kControlPushButtonDefaultTag,
                   sizeof is_default, &is_default);
    ShowWindow(dlg);
    SelectWindow(dlg);

    while (!done) {
        EventRecord ev;
        ControlHandle hit = NULL;
        if (!WaitNextEvent(everyEvent, &ev, 30, NULL)) continue;
        switch (ev.what) {
            case mouseDown: {
                WindowPtr hit_win = NULL;
                short part = FindWindow(ev.where, &hit_win);
                if (part == inDrag && hit_win == dlg) {
                    Rect drag_b = qd.screenBits.bounds;
                    InsetRect(&drag_b, 4, 4);
                    DragWindow(dlg, ev.where, &drag_b);
                } else if (part == inContent && hit_win == dlg) {
                    Point pt = ev.where;
                    ControlHandle ctrl = NULL;
                    short cpart;
                    SetPort(dlg);
                    GlobalToLocal(&pt);
                    cpart = FindControl(pt, dlg, &ctrl);
                    if (ctrl && cpart && TrackControl(ctrl, pt, NULL)) hit = ctrl;
                }
                break;
            }
            case keyDown: {
                unsigned char ch = (unsigned char)(ev.message & charCodeMask);
                if (ch == 0x1B || (ch == '.' && (ev.modifiers & cmdKey) != 0)) {
                    hit = btn_cancel;
                } else if (ch == 13 || ch == 3) {
                    hit = btn_install;
                }
                break;
            }
            case updateEvt:
                if ((WindowPtr)ev.message == dlg) {
                    BeginUpdate(dlg);
                    SetPort(dlg);
                    EraseRect(&dlg->portRect);
                    draw_install_dialog(dlg, dlg_active, ui->installed_startup, ui->installed_apple);
                    UpdateControls(dlg, dlg->visRgn);
                    EndUpdate(dlg);
                } else if ((WindowPtr)ev.message == ui->window) {
                    BeginUpdate(ui->window);
                    SetPort(ui->window);
                    EraseRect(&ui->window->portRect);
                    UpdateControls(ui->window, ui->window->visRgn);
                    EndUpdate(ui->window);
                }
                break;
            case activateEvt:
                if ((WindowPtr)ev.message == dlg) {
                    dlg_active = (ev.modifiers & activeFlag) != 0;
                    SetPort(dlg);
                    SetThemeWindowBackground(dlg,
                        dlg_active ? kThemeBrushDialogBackgroundActive : kThemeBrushDialogBackgroundInactive,
                        true);
                    if (root) {
                        if (dlg_active) ActivateControl(root);
                        else DeactivateControl(root);
                    }
                    InvalRect(&dlg->portRect);
                }
                break;
        }
        if (hit == cb_startup || hit == cb_apple) {
            SetControlValue(hit, GetControlValue(hit) ? 0 : 1);
        } else if (hit == btn_cancel) {
            done = true;
        } else if (hit == btn_remove) {
            FSSpec st_spec, am_spec;
            Boolean st_self = false, am_self = false;
            Boolean has_st = check_installed_in(kStartupFolderType, &st_spec, &st_self);
            Boolean has_am = check_installed_in(kAppleMenuFolderType, &am_spec, &am_self);
            if ((has_st && st_self) || (has_am && am_self)) {
                gt_alert(kAlertNoteAlert,
                         "\pRunning from the installed copy.",
                         "\pQuit SheepStation Dock first, then drag it from Startup Items or Apple Menu Items to the Trash.");
            } else {
                OSErr err = noErr;
                if (has_st) err = FSpDelete(&st_spec);
                if (err == noErr && has_am) err = FSpDelete(&am_spec);
                if (err == noErr) {
                    gt_alert(kAlertNoteAlert,
                             "\pRemoved SheepStation Dock from your startup disk.",
                             "\pYou can open or reinstall it anytime from Guest Tools.");
                } else {
                    gt_alert(kAlertStopAlert,
                             "\pCould not remove SheepStation Dock.",
                             "\pCheck that no copy is currently locked or in use.");
                }
            }
            refresh_install_flags(ui);
            done = true;
        } else if (hit == btn_install) {
            Boolean want_startup = GetControlValue(cb_startup) != 0;
            Boolean want_apple = GetControlValue(cb_apple) != 0;
            OSErr err = noErr;

            if (want_startup) {
                err = copy_self_to_folder(kStartupFolderType);
            } else {
                FSSpec st_spec;
                Boolean st_self = false;
                if (check_installed_in(kStartupFolderType, &st_spec, &st_self) && !st_self) {
                    (void)FSpDelete(&st_spec);
                }
            }
            if (err == noErr) {
                if (want_apple) {
                    err = copy_self_to_folder(kAppleMenuFolderType);
                } else {
                    FSSpec am_spec;
                    Boolean am_self = false;
                    if (check_installed_in(kAppleMenuFolderType, &am_spec, &am_self) && !am_self) {
                        (void)FSpDelete(&am_spec);
                    }
                }
            }
            if (err != noErr) {
                gt_alert(kAlertStopAlert,
                         "\pCould not update SheepStation Dock installation.",
                         "\pEnsure the startup disk is writable and has free space.");
            } else if (want_startup || want_apple) {
                gt_alert(kAlertNoteAlert,
                         "\pSheepStation Dock updated.",
                         want_startup
                             ? "\pSheepStation Dock will launch at startup from System Folder:Startup Items."
                             : "\pSheepStation Dock was added to Apple Menu Items.");
            }
            refresh_install_flags(ui);
            done = true;
        }
    }
    DisposeWindow(dlg);
}

static void setup_menus(void)
{
    MenuHandle file_menu = NewMenu(kFileMenuID, "\pFile");
    MenuHandle dock_menu = NewMenu(kDockMenuID, "\pDock");
    if (file_menu != NULL) {
        AppendMenu(file_menu, "\pInstall / Startup...;Refresh;(-;Quit/Q");
        InsertMenu(file_menu, 0);
    }
    if (dock_menu != NULL) {
        AppendMenu(dock_menu, "\pFinder;Control Panels;Apple Menu Items;SheepStation Settings;Desktop Apps");
        InsertMenu(dock_menu, 0);
    }
    DrawMenuBar();
}

static void handle_menu_choice(DockUI *ui, long choice)
{
    short menu_id = (short)(((unsigned long)choice >> 16) & 0xFFFFUL);
    short item = (short)((unsigned long)choice & 0xFFFFUL);

    if (menu_id == 128 && item > 0) {
        MenuHandle apple_menu = GetMenuHandle(128);
        if (apple_menu != NULL) {
            Str255 item_name;
            GetMenuItemText(apple_menu, item, item_name);
            OpenDeskAcc(item_name);
            if (ui->window) SetPort(ui->window);
        }
    } else if (menu_id == kFileMenuID) {
        if (item == kFileInstallItem) open_install_dialog(ui);
        else if (item == kFileRefreshItem && ui->window) InvalRect(&ui->window->portRect);
        else if (item == kFileQuitItem) ui->done = true;
    } else if (menu_id == kDockMenuID) {
        if (item == kDockFinderItem) launch_finder();
        else if (item == kDockControlPanelsItem)
            show_folder_popup(ui->window, ui->btn_cpanels, kControlPanelFolderType,
                              "\pOpen Control Panels Folder", "\p(No Control Panels found)",
                              false, 0);
        else if (item == kDockAppleMenuItem)
            show_folder_popup(ui->window, ui->btn_apple, kAppleMenuFolderType,
                              "\pOpen Apple Menu Items", "\p(No Apple Menu items found)",
                              false, 0);
        else if (item == kDockSettingsItem) launch_settings_app();
        else if (item == kDockAppsItem)
            show_folder_popup(ui->window, ui->btn_apps, kDesktopFolderType,
                              "\pOpen Desktop Folder", "\p(No Desktop apps found)",
                              true, kApplicationsFolderType);
    }
    HiliteMenu(0);
}

static ControlHandle dock_btn(WindowPtr win, short x, short y, short w, ConstStringPtr title)
{
    Rect r = {y, x, y + 22, x + w};
    return NewControl(win, &r, title, true, 0, 0, 1, pushButProc, 0);
}

int main(void)
{
    const Rect scr = qd.screenBits.bounds;
    DockUI ui;
    short x, y;
    Rect bounds;

    memset(&ui, 0, sizeof ui);
    ui.active = true;

    gt_init_toolbox();
    RegisterAppearanceClient();
    setup_menus();
    refresh_install_flags(&ui);

    x = scr.left + (scr.right - scr.left - kDockWidth) / 2;
    if (x < scr.left + 8) x = scr.left + 8;
    y = scr.bottom - kDockHeight - 10;
    if (y < scr.top + 44) y = scr.top + 44;
    SetRect(&bounds, x, y, x + kDockWidth, y + kDockHeight);

    ui.window = NewCWindow(NULL, &bounds, "\pSheepStation Dock", false,
                           noGrowDocProc, (WindowPtr)-1L, true, 0);
    if (!ui.window) {
        gt_alert(kAlertStopAlert, "\pNot enough memory to open SheepStation Dock.", NULL);
        return 1;
    }
    SetPort(ui.window);
    SetThemeWindowBackground(ui.window, kThemeBrushDialogBackgroundActive, false);
    if (CreateRootControl(ui.window, &ui.root) != noErr) {
        DisposeWindow(ui.window);
        return 1;
    }

    ui.btn_finder   = dock_btn(ui.window, 10,  11, 66,  "\pFinder");
    ui.btn_cpanels  = dock_btn(ui.window, 84,  11, 108, "\pControl Panels");
    ui.btn_apple    = dock_btn(ui.window, 200, 11, 90,  "\pApple Menu");
    ui.btn_settings = dock_btn(ui.window, 298, 11, 76,  "\pSettings");
    ui.btn_apps     = dock_btn(ui.window, 382, 11, 98,  "\pDesktop Apps");
    ui.btn_install  = dock_btn(ui.window, 488, 11, 66,  "\pInstall...");

    if (!ui.btn_finder || !ui.btn_cpanels || !ui.btn_apple ||
        !ui.btn_settings || !ui.btn_apps || !ui.btn_install) {
        DisposeWindow(ui.window);
        return 1;
    }

    ShowWindow(ui.window);
    SelectWindow(ui.window);

    while (!ui.done) {
        EventRecord ev;
        ControlHandle pressed = NULL;
        if (!WaitNextEvent(everyEvent, &ev, 30, NULL)) continue;
        switch (ev.what) {
            case mouseDown: {
                WindowPtr hit_win = NULL;
                short part = FindWindow(ev.where, &hit_win);
                if (part == inMenuBar) {
                    handle_menu_choice(&ui, MenuSelect(ev.where));
                } else if (part == inGoAway && hit_win == ui.window) {
                    if (TrackGoAway(ui.window, ev.where)) ui.done = true;
                } else if (part == inDrag && hit_win == ui.window) {
                    Rect drag_b = qd.screenBits.bounds;
                    InsetRect(&drag_b, 4, 4);
                    DragWindow(ui.window, ev.where, &drag_b);
                } else if (part == inContent && hit_win == ui.window) {
                    Point pt = ev.where;
                    ControlHandle ctrl = NULL;
                    short cpart;
                    SetPort(ui.window);
                    GlobalToLocal(&pt);
                    cpart = FindControl(pt, ui.window, &ctrl);
                    if (ctrl && cpart && TrackControl(ctrl, pt, NULL)) pressed = ctrl;
                }
                break;
            }
            case keyDown: {
                unsigned char ch = (unsigned char)(ev.message & charCodeMask);
                if ((ev.modifiers & cmdKey) != 0) {
                    long menu_key = MenuKey(ch);
                    if (menu_key != 0) {
                        handle_menu_choice(&ui, menu_key);
                    } else if (ch == 'q' || ch == 'Q') {
                        ui.done = true;
                    }
                }
                break;
            }
            case updateEvt:
                if ((WindowPtr)ev.message == ui.window) {
                    BeginUpdate(ui.window);
                    SetPort(ui.window);
                    EraseRect(&ui.window->portRect);
                    UpdateControls(ui.window, ui.window->visRgn);
                    EndUpdate(ui.window);
                }
                break;
            case activateEvt:
                if ((WindowPtr)ev.message == ui.window) {
                    ui.active = (ev.modifiers & activeFlag) != 0;
                    SetPort(ui.window);
                    SetThemeWindowBackground(ui.window,
                        ui.active ? kThemeBrushDialogBackgroundActive : kThemeBrushDialogBackgroundInactive,
                        true);
                    if (ui.root) {
                        if (ui.active) ActivateControl(ui.root);
                        else DeactivateControl(ui.root);
                    }
                    InvalRect(&ui.window->portRect);
                }
                break;
        }

        if (pressed == ui.btn_finder) {
            launch_finder();
        } else if (pressed == ui.btn_cpanels) {
            show_folder_popup(ui.window, ui.btn_cpanels, kControlPanelFolderType,
                              "\pOpen Control Panels Folder", "\p(No Control Panels found)",
                              false, 0);
        } else if (pressed == ui.btn_apple) {
            show_folder_popup(ui.window, ui.btn_apple, kAppleMenuFolderType,
                              "\pOpen Apple Menu Items", "\p(No Apple Menu items found)",
                              false, 0);
        } else if (pressed == ui.btn_settings) {
            launch_settings_app();
        } else if (pressed == ui.btn_apps) {
            show_folder_popup(ui.window, ui.btn_apps, kDesktopFolderType,
                              "\pOpen Desktop Folder", "\p(No Desktop apps found)",
                              true, kApplicationsFolderType);
        } else if (pressed == ui.btn_install) {
            open_install_dialog(&ui);
        }
    }

    DisposeWindow(ui.window);
    return 0;
}
