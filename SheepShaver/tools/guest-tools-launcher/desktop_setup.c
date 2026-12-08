/*
 * "Desktop Setup": native Mac OS 9 PowerPC Guest Tool for personalizing the
 * Mac OS 9 Desktop with Classic Mac links, a tidy Desktop, and SheepStation
 * Desktop Pictures.
 *
 * - Section 1: Creates Desktop Folder:Classic Mac Links with 6 native Mac OS 9
 *   Internet Location ('ilht'/'drag') files matching Mac OS 9.2.2's Favorites format.
 * - Section 2: Reversibly moves the 4 stock fresh-install Desktop aliases
 *   (matching both exact name and kIsAlias) to <Startup Disk>:Unused Desktop Items,
 *   with a "Restore Tidied" button to put them back.
 * - Section 3: Copies the 4 bundled SheepStation JPEG wallpapers into
 *   System Folder:Appearance:Desktop Pictures and sets the chosen wallpaper on
 *   monitor 1 (scaled) via Apple Events to the Appearance Control Panel ('apcp').
 */
#include "guest_tools_common.h"

#include <stdio.h>
#include <stdlib.h>

/* Multiverse.h omits these AppearanceLib and ObjectSupportLib exports. */
extern pascal SInt32 RegisterAppearanceClient(void);
extern pascal SInt32 CreateRootControl(WindowPtr window, ControlHandle *root);
extern pascal SInt32 SetThemeWindowBackground(WindowPtr window, UInt16 brush, Boolean redraw);
extern pascal OSErr SetControlData(ControlHandle inControl, SInt16 inPart,
                                   ResType inTagName, Size inSize, const void *inData);
extern pascal OSErr ActivateControl(ControlHandle inControl);
extern pascal OSErr DeactivateControl(ControlHandle inControl);
extern pascal SInt32 UseThemeFont(UInt16 font, ScriptCode script);

extern pascal OSErr CreateObjSpecifier(DescType desiredClass, AEDesc *theContainer,
                                       DescType keyForm, AEDesc *keyData,
                                       Boolean disposeInputs, AEDesc *objSpecifier);

enum {
    kOnSystemDisk = -32768,
    kDontCreateFolder = false,
    kCreateFolder = true,
    fsRtDirID = 2,
    kDirectoryAttribute = 0x10,
    kHasBeenInited = 0x0100,
    kIsAlias = 0x8000,
    launchDontSwitch = 0x0200,
    kAECoreSuite = 'core',
    kAESetData = 'setd',
    keyAEData = 'data',
    keyErrorNumber = 'errn',
    formAbsolutePosition = 'indx',
    formPropertyID = 'prop',
    cProperty = 'prop',
    typeLongInteger = 'long',
    typeEnumerated = 'enum',
    connectionInvalid = -609,
    kThemeBrushDialogBackgroundActive = 1,
    kThemeBrushDialogBackgroundInactive = 2,
    kThemeSystemFont = 0,
    kThemeSmallSystemFont = 1,
    kControlEntireControl = 0,
    kControlPushButtonDefaultTag = 'dflt',
    osMask = 1 << osEvt,
    kMaxHfsNameLen = 31,
    kWallpaperCount = 4,
    kStockAliasCount = 4,
    kClassicLinkCount = 6,
    kAppearanceWaitTicks = 300,
    kAppearanceSettleTicks = 30,
    kAppearanceAETimeout = 300
};

typedef struct {
    short vref;
    long dir_id;
    Boolean valid;
} FolderLoc;

typedef struct {
    const char *title;
    const char *url;
} ClassicLink;

typedef struct {
    const char *label;
    const char *filename;
} WallpaperChoice;

typedef struct {
    char *buf;
    size_t cap;
    size_t len;
    Boolean truncated;
} StrBuilder;

typedef struct {
    int created;
    int already_present;
    int errors;
    Boolean folder_failed;
} LinksOutcome;

typedef struct {
    int moved;
    int skipped;
    int errors;
    Boolean folder_failed;
} TidyOutcome;

typedef struct {
    int copied;
    int already_installed;
    int missing_source;
    int copy_errors;
    Boolean folder_failed;
    Boolean active_set;
    Boolean ae_attempted;
    OSErr ae_err;
} WallpaperOutcome;

typedef struct {
    WindowPtr window;
    ControlHandle root;
    ControlHandle links_cb;
    ControlHandle tidy_cb;
    ControlHandle wallpaper_cb;
    ControlHandle wallpaper_radio[kWallpaperCount];
    ControlHandle restore_btn;
    ControlHandle quit_btn;
    ControlHandle apply_btn;
    short width;
    short footer;
    Boolean is_active;
    Boolean links_checked;
    Boolean tidy_checked;
    Boolean wallpaper_checked;
    Boolean can_apply;
    int selected_wallpaper;
    int desktop_aliases_found;
    int unused_aliases_found;
    int bundled_wallpapers_found;
    FolderLoc desktop;
    FolderLoc unused_items;
    FolderLoc system_folder;
    char tidy_subtitle[128];
    char wallpaper_subtitle[128];
    char status_line[144];
} SetupUI;

static const ClassicLink kClassicLinks[kClassicLinkCount] = {
    { "Macintosh Garden",        "http://macintoshgarden.org/" },
    { "Mac OS 9 Lives",          "http://macos9lives.com/" },
    { "FrogFind",                "http://frogfind.com/" },
    { "68k.news",                "http://68k.news/" },
    { "SheepStation",            "https://khawkins98.github.io/SheepStation/" },
    { "SheepStation Secure Web", "http://10.0.2.2:4430/" }
};

static const char *const kStockAliases[kStockAliasCount] = {
    "Register with Apple",
    "Browse the Internet",
    "Mail",
    "QuickTime Player"
};

static const WallpaperChoice kWallpapers[kWallpaperCount] = {
    { "SheepStation Daylight",  "SheepStation Daylight.jpg" },
    { "SheepStation Arrival",   "SheepStation Arrival.jpg" },
    { "SheepStation Pale Moon", "SheepStation Pale Moon.jpg" },
    { "SheepStation Silicon",   "SheepStation Silicon.jpg" }
};

static char g_copy_buf[32 * 1024];
static Boolean quit_requested = false;

/* Forward declarations for cooperative repainting during file copy / AE waits. */
static void handle_update(SetupUI *ui);
static void handle_activate(SetupUI *ui, Boolean active);

static void sb_init(StrBuilder *sb, char *buf, size_t cap)
{
    sb->buf = buf;
    sb->cap = cap;
    sb->len = 0;
    sb->truncated = false;
    if (cap > 0) buf[0] = '\0';
}

static void sb_append_cstr(StrBuilder *sb, const char *s)
{
    size_t n;
    if (s == NULL || sb->cap == 0) return;
    n = strlen(s);
    if (sb->len + n >= sb->cap) {
        size_t avail = (sb->cap - 1 > sb->len) ? (sb->cap - 1 - sb->len) : 0;
        if (avail > 0) {
            memcpy(sb->buf + sb->len, s, avail);
            sb->len += avail;
            sb->buf[sb->len] = '\0';
        }
        sb->truncated = true;
        return;
    }
    memcpy(sb->buf + sb->len, s, n);
    sb->len += n;
    sb->buf[sb->len] = '\0';
}

static void sb_append_int(StrBuilder *sb, int value)
{
    char tmp[32];
    snprintf(tmp, sizeof tmp, "%d", value);
    sb_append_cstr(sb, tmp);
}

static void yield_window_once(SetupUI *ui)
{
    EventRecord ev;
    if (!WaitNextEvent((short)(updateMask | osMask | activMask), &ev, 0, NULL)) return;
    if (ui != NULL && ui->window != NULL) {
        if (ev.what == updateEvt && (WindowPtr)ev.message == ui->window) {
            handle_update(ui);
        } else if (ev.what == activateEvt && (WindowPtr)ev.message == ui->window) {
            handle_activate(ui, (ev.modifiers & activeFlag) != 0);
        }
    }
}

static void yield_window_ticks(SetupUI *ui, unsigned long ticks)
{
    unsigned long deadline = TickCount() + ticks;
    while ((long)(TickCount() - deadline) < 0) {
        EventRecord ev;
        if (!WaitNextEvent((short)(updateMask | osMask | activMask), &ev, 6, NULL)) continue;
        if (ui != NULL && ui->window != NULL) {
            if (ev.what == updateEvt && (WindowPtr)ev.message == ui->window) {
                handle_update(ui);
            } else if (ev.what == activateEvt && (WindowPtr)ev.message == ui->window) {
                handle_activate(ui, (ev.modifiers & activeFlag) != 0);
            }
        }
    }
}

static OSErr catalog_lookup(short vref, long dir_id, StringPtr name, CInfoPBRec *info)
{
    memset(info, 0, sizeof *info);
    info->hFileInfo.ioVRefNum = vref;
    info->hFileInfo.ioNamePtr = name;
    info->hFileInfo.ioDirID = dir_id;
    info->hFileInfo.ioFDirIndex = 0;
    return PBGetCatInfoSync(info);
}

static Boolean is_directory_info(const CInfoPBRec *info)
{
    return (info->hFileInfo.ioFlAttrib & kDirectoryAttribute) != 0;
}

static Boolean is_alias_file_info(const CInfoPBRec *info)
{
    return !is_directory_info(info) && (info->hFileInfo.ioFlFndrInfo.fdFlags & kIsAlias) != 0;
}

static OSErr resolve_subfolder(short vref, long parent_dir, ConstStr255Param name,
                               Boolean create_if_missing, FolderLoc *out)
{
    FSSpec spec;
    CInfoPBRec info;
    OSErr err;

    memset(out, 0, sizeof *out);
    err = FSMakeFSSpec(vref, parent_dir, name, &spec);
    if (err == fnfErr) {
        long new_dir = 0;
        if (!create_if_missing) return fnfErr;
        err = FSpDirCreate(&spec, smSystemScript, &new_dir);
        if (err == noErr) {
            out->vref = spec.vRefNum;
            out->dir_id = new_dir;
            out->valid = true;
            return noErr;
        }
        if (err != dupFNErr) return err;
    } else if (err != noErr) {
        return err;
    }

    err = catalog_lookup(spec.vRefNum, spec.parID, spec.name, &info);
    if (err != noErr) return err;
    if (!is_directory_info(&info)) return dirNFErr;

    out->vref = spec.vRefNum;
    out->dir_id = info.dirInfo.ioDrDirID;
    out->valid = true;
    return noErr;
}

static OSErr resolve_desktop_folder(Boolean create_if_missing, FolderLoc *out)
{
    short vref = 0;
    long dir_id = 0;
    OSErr err;

    memset(out, 0, sizeof *out);
    err = FindFolder(kOnSystemDisk, kDesktopFolderType, create_if_missing, &vref, &dir_id);
    if (err != noErr) return err;
    out->vref = vref;
    out->dir_id = dir_id;
    out->valid = true;
    return noErr;
}

static OSErr resolve_system_folder(FolderLoc *out)
{
    short vref = 0;
    long dir_id = 0;
    OSErr err;

    memset(out, 0, sizeof *out);
    err = FindFolder(kOnSystemDisk, kSystemFolderType, kDontCreateFolder, &vref, &dir_id);
    if (err != noErr) return err;
    out->vref = vref;
    out->dir_id = dir_id;
    out->valid = true;
    return noErr;
}

static Boolean is_stock_alias_in_folder(const FolderLoc *folder, const char *name)
{
    Str255 pname;
    CInfoPBRec info;

    if (folder == NULL || !folder->valid || name == NULL || name[0] == '\0') return false;
    gt_cstr_to_pstr(name, pname);
    if (catalog_lookup(folder->vref, folder->dir_id, pname, &info) != noErr) return false;
    return is_alias_file_info(&info);
}

static int count_stock_aliases_in_folder(const FolderLoc *folder)
{
    int count = 0;
    if (folder == NULL || !folder->valid) return 0;
    for (int i = 0; i < kStockAliasCount; ++i) {
        if (is_stock_alias_in_folder(folder, kStockAliases[i])) count++;
    }
    return count;
}

static int count_bundled_wallpapers(void)
{
    int count = 0;
    for (int i = 0; i < kWallpaperCount; ++i) {
        Str255 pname;
        FSSpec spec;
        gt_cstr_to_pstr(kWallpapers[i].filename, pname);
        if (gt_document_beside_me(pname, &spec) == noErr) count++;
    }
    return count;
}

/* -------------------------------------------------------------------------
 * Section 1: Classic Mac Links (native Mac OS 9 Internet Location files)
 * ------------------------------------------------------------------------- */

static OSErr add_raw_resource(ResType type, short res_id, const char *bytes, size_t len)
{
    Handle h = NULL;
    OSErr err;

    err = PtrToHand(bytes, &h, (long)len);
    if (err != noErr) return err;
    AddResource(h, type, res_id, (ConstStr255Param)"\p");
    err = ResError();
    if (err != noErr) {
        DisposeHandle(h);
        return err;
    }
    WriteResource(h);
    return ResError();
}

static OSErr write_inetloc_file(const FolderLoc *links_folder, const ClassicLink *link,
                                Boolean *out_already_present)
{
    Str255 pname;
    FSSpec spec;
    FInfo finfo;
    short prev_res;
    short rf = -1;
    OSErr err;

    if (out_already_present != NULL) *out_already_present = false;
    if (links_folder == NULL || !links_folder->valid || link == NULL) return paramErr;
    if (strlen(link->title) == 0 || strlen(link->title) > kMaxHfsNameLen) return bdNamErr;

    gt_cstr_to_pstr(link->title, pname);
    err = FSMakeFSSpec(links_folder->vref, links_folder->dir_id, pname, &spec);
    if (err == noErr) {
        if (out_already_present != NULL) *out_already_present = true;
        return noErr;
    }
    if (err != fnfErr) return err;

    prev_res = CurResFile();
    FSpCreateResFile(&spec, 'drag', 'ilht', smSystemScript);
    err = ResError();
    if (err == noErr) {
        rf = FSpOpenResFile(&spec, fsWrPerm);
        err = ResError();
        if (rf == -1 && err == noErr) err = fnfErr;
    }
    if (err == noErr) {
        size_t url_len = strlen(link->url);
        size_t title_len = strlen(link->title);
        UseResFile(rf);
        err = add_raw_resource('url ', 256, link->url, url_len);
        if (err == noErr) err = add_raw_resource('urln', 256, link->title, title_len);
        if (err == noErr) err = add_raw_resource('TEXT', 256, link->url, url_len);
        if (err == noErr) {
            UpdateResFile(rf);
            err = ResError();
        }
    }
    if (rf != -1) CloseResFile(rf);
    UseResFile(prev_res);

    if (err == noErr) {
        err = FSpGetFInfo(&spec, &finfo);
        if (err == noErr) {
            finfo.fdType = 'ilht';
            finfo.fdCreator = 'drag';
            finfo.fdFlags &= (UInt16)~kHasBeenInited;
            err = FSpSetFInfo(&spec, &finfo);
        }
    }

    if (err != noErr) {
        FSpDelete(&spec);
    }
    return err;
}

static void apply_classic_mac_links(LinksOutcome *out)
{
    FolderLoc desktop;
    FolderLoc links_folder;

    memset(out, 0, sizeof *out);
    if (resolve_desktop_folder(kCreateFolder, &desktop) != noErr) {
        out->folder_failed = true;
        return;
    }
    if (resolve_subfolder(desktop.vref, desktop.dir_id, (ConstStr255Param)"\pClassic Mac Links",
                          kCreateFolder, &links_folder) != noErr) {
        out->folder_failed = true;
        return;
    }

    for (int i = 0; i < kClassicLinkCount; ++i) {
        Boolean present = false;
        OSErr err = write_inetloc_file(&links_folder, &kClassicLinks[i], &present);
        if (err != noErr) {
            out->errors++;
        } else if (present) {
            out->already_present++;
        } else {
            out->created++;
        }
    }

    if (out->created > 0) {
        FlushVol(NULL, links_folder.vref);
    }
}

/* -------------------------------------------------------------------------
 * Section 2: Tidy default Mac OS 9 Desktop aliases + Restore Tidied
 * ------------------------------------------------------------------------- */

static OSErr move_file_by_name(const FolderLoc *src, const FolderLoc *dst, const char *name)
{
    Str255 pname;
    CMovePBRec move;

    if (src == NULL || dst == NULL || !src->valid || !dst->valid) return dirNFErr;
    if (src->vref != dst->vref) return paramErr;
    gt_cstr_to_pstr(name, pname);

    memset(&move, 0, sizeof move);
    move.ioVRefNum = src->vref;
    move.ioDirID = src->dir_id;
    move.ioNamePtr = pname;
    move.ioNewDirID = dst->dir_id;
    return PBCatMoveSync(&move);
}

static void apply_tidy_desktop(TidyOutcome *out)
{
    FolderLoc desktop;
    FolderLoc unused;

    memset(out, 0, sizeof *out);
    if (resolve_desktop_folder(kDontCreateFolder, &desktop) != noErr) {
        out->folder_failed = true;
        return;
    }
    if (count_stock_aliases_in_folder(&desktop) == 0) {
        return;
    }
    if (resolve_subfolder(desktop.vref, fsRtDirID, (ConstStr255Param)"\pUnused Desktop Items",
                          kCreateFolder, &unused) != noErr) {
        out->folder_failed = true;
        return;
    }

    for (int i = 0; i < kStockAliasCount; ++i) {
        const char *name = kStockAliases[i];
        Str255 pname;
        CInfoPBRec dst_info;
        OSErr err;

        if (!is_stock_alias_in_folder(&desktop, name)) continue;
        gt_cstr_to_pstr(name, pname);

        err = catalog_lookup(unused.vref, unused.dir_id, pname, &dst_info);
        if (err == noErr) {
            if (is_alias_file_info(&dst_info)) {
                /* Replace a previously tidied duplicate of the same stock alias cleanly. */
                FSSpec old_spec;
                if (FSMakeFSSpec(unused.vref, unused.dir_id, pname, &old_spec) == noErr) {
                    FSpDelete(&old_spec);
                }
            } else {
                /* Never touch a non-alias file or folder the user placed there. */
                out->skipped++;
                continue;
            }
        } else if (err != fnfErr) {
            out->errors++;
            continue;
        }

        err = move_file_by_name(&desktop, &unused, name);
        if (err == noErr) {
            out->moved++;
        } else if (err == dupFNErr) {
            out->skipped++;
        } else {
            out->errors++;
        }
    }

    if (out->moved > 0) {
        FlushVol(NULL, desktop.vref);
    }
}

/* -------------------------------------------------------------------------
 * Section 3: Install SheepStation Desktop Pictures + Appearance Apple Events
 * ------------------------------------------------------------------------- */

static OSErr close_fork_keep_err(short ref, OSErr previous)
{
    OSErr close_err = FSClose(ref);
    return (previous == noErr) ? close_err : previous;
}

static OSErr copy_jpeg_file(SetupUI *ui, const FSSpec *src, const FSSpec *dst)
{
    short in_ref = 0;
    short out_ref = 0;
    long remaining = 0;
    FInfo finfo;
    OSErr err;

    err = FSpCreate((FSSpec *)dst, 'ogle', 'JPEG', smSystemScript);
    if (err != noErr) return err;

    err = FSpOpenDF((FSSpec *)src, fsRdPerm, &in_ref);
    if (err != noErr) {
        FSpDelete((FSSpec *)dst);
        return err;
    }
    err = GetEOF(in_ref, &remaining);
    if (err == noErr) {
        err = FSpOpenDF((FSSpec *)dst, fsWrPerm, &out_ref);
    }
    if (err != noErr) {
        FSClose(in_ref);
        FSpDelete((FSSpec *)dst);
        return err;
    }

    while (err == noErr && remaining > 0) {
        long chunk = remaining < (long)sizeof g_copy_buf ? remaining : (long)sizeof g_copy_buf;
        long actual = chunk;
        err = FSRead(in_ref, &actual, g_copy_buf);
        if (err == noErr && actual != chunk) err = eofErr;
        if (err == noErr) {
            err = FSWrite(out_ref, &actual, g_copy_buf);
            if (err == noErr && actual != chunk) err = ioErr;
        }
        remaining -= chunk;
        yield_window_once(ui);
    }

    err = close_fork_keep_err(out_ref, err);
    err = close_fork_keep_err(in_ref, err);

    if (err == noErr) {
        err = FSpGetFInfo((FSSpec *)dst, &finfo);
        if (err == noErr) {
            finfo.fdType = 'JPEG';
            finfo.fdCreator = 'ogle';
            finfo.fdFlags &= (UInt16)~kHasBeenInited;
            err = FSpSetFInfo((FSSpec *)dst, &finfo);
        }
    }

    if (err != noErr) {
        FSpDelete((FSSpec *)dst);
    }
    return err;
}

static OSErr build_monitor1_property_spec(DescType prop_id, AEDesc *prop_spec_out)
{
    AEDesc null_desc = {typeNull, NULL};
    AEDesc idx_desc = {typeNull, NULL};
    AEDesc mon_spec = {typeNull, NULL};
    AEDesc prop_desc = {typeNull, NULL};
    SInt32 monitor_index = 1;
    OSErr err;

    prop_spec_out->descriptorType = typeNull;
    prop_spec_out->dataHandle = NULL;

    err = AECreateDesc(typeLongInteger, &monitor_index, sizeof monitor_index, &idx_desc);
    if (err == noErr) {
        err = CreateObjSpecifier('cmon', &null_desc, formAbsolutePosition, &idx_desc,
                                 false, &mon_spec);
    }
    if (err == noErr) {
        err = AECreateDesc(typeType, &prop_id, sizeof prop_id, &prop_desc);
    }
    if (err == noErr) {
        err = CreateObjSpecifier(cProperty, &mon_spec, formPropertyID, &prop_desc,
                                 false, prop_spec_out);
    }

    AEDisposeDesc(&prop_desc);
    AEDisposeDesc(&mon_spec);
    AEDisposeDesc(&idx_desc);
    return err;
}

static OSErr extract_reply_error(const AppleEvent *reply)
{
    DescType actual_type = typeNull;
    SInt32 ae_err = noErr;
    Size actual_size = 0;
    OSErr err;

    if (reply == NULL || reply->dataHandle == NULL) return noErr;
    err = AEGetParamPtr((AppleEvent *)reply, keyErrorNumber, typeLongInteger,
                        &actual_type, (Ptr)&ae_err, sizeof ae_err, &actual_size);
    if (err == noErr && ae_err != noErr) {
        return (OSErr)ae_err;
    }
    return noErr;
}

static OSErr send_appearance_set_property(const ProcessSerialNumber *ap_psn,
                                          DescType prop_id,
                                          const AEDesc *value_desc)
{
    AEAddressDesc target = {typeNull, NULL};
    AEDesc direct_obj = {typeNull, NULL};
    AppleEvent event = {typeNull, NULL};
    AppleEvent reply = {typeNull, NULL};
    OSErr err;

    err = AECreateDesc(typeProcessSerialNumber, ap_psn, sizeof *ap_psn, &target);
    if (err == noErr) {
        err = AECreateAppleEvent(kAECoreSuite, kAESetData, &target,
                                 kAutoGenerateReturnID, kAnyTransactionID, &event);
    }
    if (err == noErr) err = build_monitor1_property_spec(prop_id, &direct_obj);
    if (err == noErr) err = AEPutParamDesc(&event, keyDirectObject, &direct_obj);
    if (err == noErr) err = AEPutParamDesc(&event, keyAEData, (AEDesc *)value_desc);
    if (err == noErr) {
        err = AESend(&event, &reply, kAEWaitReply | kAECanSwitchLayer,
                     kAENormalPriority, kAppearanceAETimeout, NULL, NULL);
        if (err == noErr) err = extract_reply_error(&reply);
    }

    AEDisposeDesc(&reply);
    AEDisposeDesc(&event);
    AEDisposeDesc(&direct_obj);
    AEDisposeDesc(&target);
    return err;
}

static void send_appearance_quit(const ProcessSerialNumber *ap_psn)
{
    AEAddressDesc target = {typeNull, NULL};
    AppleEvent event = {typeNull, NULL};
    AppleEvent reply = {typeNull, NULL};

    if (AECreateDesc(typeProcessSerialNumber, ap_psn, sizeof *ap_psn, &target) == noErr) {
        if (AECreateAppleEvent(kCoreEventClass, kAEQuitApplication, &target,
                               kAutoGenerateReturnID, kAnyTransactionID, &event) == noErr) {
            AESend(&event, &reply, kAENoReply, kAENormalPriority, kAEDefaultTimeout, NULL, NULL);
        }
    }
    AEDisposeDesc(&reply);
    AEDisposeDesc(&event);
    AEDisposeDesc(&target);
}

static OSErr set_desktop_picture_via_appearance(SetupUI *ui, const FSSpec *selected_jpg)
{
    ProcessSerialNumber ap_psn;
    Boolean running;
    Boolean launched_by_us = false;
    AliasHandle alias = NULL;
    AEDesc alias_desc = {typeNull, NULL};
    AEDesc pos_desc = {typeNull, NULL};
    DescType scale_enum = 'scal';
    OSErr err = noErr;

    running = gt_running_process('apcp', &ap_psn);
    if (!running) {
        short cp_vref = 0;
        long cp_dir = 0;
        FSSpec ap_spec;
        LaunchParamBlockRec lp;

        err = FindFolder(kOnSystemDisk, kControlPanelFolderType, kDontCreateFolder,
                         &cp_vref, &cp_dir);
        if (err == noErr) {
            err = FSMakeFSSpec(cp_vref, cp_dir, (ConstStr255Param)"\pAppearance", &ap_spec);
        }
        if (err != noErr) return err;

        memset(&lp, 0, sizeof lp);
        lp.launchBlockID = extendedBlock;
        lp.launchEPBLength = extendedBlockLen;
        lp.launchControlFlags = launchContinue | launchDontSwitch | launchNoFileFlags;
        lp.launchAppSpec = &ap_spec;
        err = LaunchApplication(&lp);
        if (err != noErr) return err;

        launched_by_us = true;
        {
            unsigned long deadline = TickCount() + kAppearanceWaitTicks;
            while ((long)(TickCount() - deadline) < 0) {
                if (gt_running_process('apcp', &ap_psn)) {
                    running = true;
                    break;
                }
                yield_window_ticks(ui, 6);
            }
        }
        if (!running) return procNotFound;

        /* Give newly launched Appearance a brief moment to register its Apple Event handlers. */
        yield_window_ticks(ui, kAppearanceSettleTicks);
    }

    err = NewAliasMinimal((FSSpec *)selected_jpg, &alias);
    if (err == noErr && alias != NULL) {
        HLock((Handle)alias);
        err = AECreateDesc(typeAlias, *alias, GetHandleSize((Handle)alias), &alias_desc);
        HUnlock((Handle)alias);
    }
    if (alias != NULL) DisposeHandle((Handle)alias);

    if (err == noErr) {
        err = AECreateDesc(typeEnumerated, &scale_enum, sizeof scale_enum, &pos_desc);
    }

    if (err == noErr) {
        int attempts = launched_by_us ? 3 : 1;
        for (int a = 0; a < attempts; ++a) {
            err = send_appearance_set_property(&ap_psn, 'dpic', &alias_desc);
            if (err == noErr || (err != procNotFound && err != connectionInvalid)) break;
            yield_window_ticks(ui, kAppearanceSettleTicks);
            gt_running_process('apcp', &ap_psn);
        }
    }
    if (err == noErr) {
        err = send_appearance_set_property(&ap_psn, 'dpos', &pos_desc);
    }

    AEDisposeDesc(&pos_desc);
    AEDisposeDesc(&alias_desc);

    if (launched_by_us) {
        send_appearance_quit(&ap_psn);
    }
    return err;
}

static void apply_wallpapers(SetupUI *ui, WallpaperOutcome *out)
{
    FolderLoc sys;
    FolderLoc appearance_dir;
    FolderLoc dp_dir;
    FSSpec selected_spec;
    Str255 selected_pname;
    Boolean selected_available = false;

    memset(out, 0, sizeof *out);
    if (resolve_system_folder(&sys) != noErr) {
        out->folder_failed = true;
        return;
    }
    if (resolve_subfolder(sys.vref, sys.dir_id, (ConstStr255Param)"\pAppearance",
                          kCreateFolder, &appearance_dir) != noErr) {
        out->folder_failed = true;
        return;
    }
    if (resolve_subfolder(appearance_dir.vref, appearance_dir.dir_id,
                          (ConstStr255Param)"\pDesktop Pictures",
                          kCreateFolder, &dp_dir) != noErr) {
        out->folder_failed = true;
        return;
    }

    for (int i = 0; i < kWallpaperCount; ++i) {
        Str255 pname;
        FSSpec src_spec;
        FSSpec dst_spec;
        OSErr err;

        gt_cstr_to_pstr(kWallpapers[i].filename, pname);
        err = FSMakeFSSpec(dp_dir.vref, dp_dir.dir_id, pname, &dst_spec);
        if (err == noErr) {
            out->already_installed++;
            continue;
        }
        if (err != fnfErr) {
            out->copy_errors++;
            continue;
        }

        if (gt_document_beside_me(pname, &src_spec) != noErr) {
            out->missing_source++;
            continue;
        }

        if (copy_jpeg_file(ui, &src_spec, &dst_spec) == noErr) {
            out->copied++;
        } else {
            out->copy_errors++;
        }
    }

    if (out->copied > 0) {
        FlushVol(NULL, dp_dir.vref);
    }

    gt_cstr_to_pstr(kWallpapers[ui->selected_wallpaper].filename, selected_pname);
    if (FSMakeFSSpec(dp_dir.vref, dp_dir.dir_id, selected_pname, &selected_spec) == noErr) {
        selected_available = true;
    }

    if (selected_available) {
        out->ae_attempted = true;
        out->ae_err = set_desktop_picture_via_appearance(ui, &selected_spec);
        out->active_set = (out->ae_err == noErr);
    }
}

/* -------------------------------------------------------------------------
 * State scanning, alerts, Apply & Restore actions
 * ------------------------------------------------------------------------- */

static Boolean confirm_alert(AlertType type, const char *message, const char *explanation,
                             ConstStringPtr ok_label, ConstStringPtr cancel_label)
{
    Str255 msg_p;
    Str255 expl_p;
    AlertStdAlertParamRec p;
    SInt16 item = 0;

    gt_cstr_to_pstr(message, msg_p);
    gt_cstr_to_pstr(explanation, expl_p);

    memset(&p, 0, sizeof p);
    p.movable = true;
    p.defaultText = ok_label;
    p.cancelText = cancel_label;
    p.defaultButton = kAlertStdAlertOKButton;
    p.cancelButton = kAlertStdAlertCancelButton;
    p.position = kWindowDefaultPosition;

    if (StandardAlert(type, msg_p, expl_p, &p, &item) != noErr) {
        return false;
    }
    return item == kAlertStdAlertOKButton;
}

static void note_alert(AlertType type, const char *message, const char *explanation)
{
    Str255 msg_p;
    Str255 expl_p;
    gt_cstr_to_pstr(message, msg_p);
    gt_cstr_to_pstr(explanation, expl_p);
    gt_alert(type, msg_p, expl_p);
}

static void scan_desktop_state(SetupUI *ui, Boolean reset_defaults)
{
    resolve_desktop_folder(kDontCreateFolder, &ui->desktop);
    resolve_system_folder(&ui->system_folder);

    memset(&ui->unused_items, 0, sizeof ui->unused_items);
    if (ui->desktop.valid) {
        resolve_subfolder(ui->desktop.vref, fsRtDirID, (ConstStr255Param)"\pUnused Desktop Items",
                          kDontCreateFolder, &ui->unused_items);
    }

    ui->desktop_aliases_found = count_stock_aliases_in_folder(&ui->desktop);
    ui->unused_aliases_found = count_stock_aliases_in_folder(&ui->unused_items);
    ui->bundled_wallpapers_found = count_bundled_wallpapers();

    if (reset_defaults) {
        ui->links_checked = true;
        ui->tidy_checked = (ui->desktop_aliases_found > 0);
        ui->wallpaper_checked = true;
        ui->selected_wallpaper = 0;
    } else if (ui->desktop_aliases_found == 0) {
        ui->tidy_checked = false;
    }

    if (ui->desktop_aliases_found > 0) {
        snprintf(ui->tidy_subtitle, sizeof ui->tidy_subtitle,
                 "Found %d stock %s; moves reversibly to Unused Desktop Items.",
                 ui->desktop_aliases_found,
                 ui->desktop_aliases_found == 1 ? "alias" : "aliases");
    } else {
        snprintf(ui->tidy_subtitle, sizeof ui->tidy_subtitle,
                 "Desktop is already tidy (0 stock aliases found).");
    }

    if (ui->bundled_wallpapers_found > 0) {
        snprintf(ui->wallpaper_subtitle, sizeof ui->wallpaper_subtitle,
                 "Copies SheepStation pictures to Desktop Pictures and applies the choice below:");
    } else {
        snprintf(ui->wallpaper_subtitle, sizeof ui->wallpaper_subtitle,
                 "Applies the chosen SheepStation picture from Desktop Pictures:");
    }

    if (ui->unused_aliases_found > 0) {
        snprintf(ui->status_line, sizeof ui->status_line,
                 "Unused Desktop Items holds %d tidied stock %s (click Restore Tidied to move back).",
                 ui->unused_aliases_found,
                 ui->unused_aliases_found == 1 ? "alias" : "aliases");
    } else {
        snprintf(ui->status_line, sizeof ui->status_line,
                 "Tip: Re-run Desktop Setup anytime to switch wallpapers or restore tidied aliases.");
    }
}

static void run_apply(SetupUI *ui)
{
    LinksOutcome links;
    TidyOutcome tidy;
    WallpaperOutcome wp;
    CursHandle watch;
    char msg[128];
    char expl[256];
    StrBuilder sb;
    Boolean did_links = ui->links_checked;
    Boolean did_tidy = (ui->tidy_checked && ui->desktop_aliases_found > 0);
    Boolean did_wp = ui->wallpaper_checked;
    Boolean any_warning = false;
    Boolean first_line = true;

    memset(&links, 0, sizeof links);
    memset(&tidy, 0, sizeof tidy);
    memset(&wp, 0, sizeof wp);

    watch = GetCursor(watchCursor);
    if (watch != NULL) SetCursor(*watch);

    if (did_links) {
        apply_classic_mac_links(&links);
    }
    if (did_tidy) {
        apply_tidy_desktop(&tidy);
    }
    if (did_wp) {
        apply_wallpapers(ui, &wp);
    }

    InitCursor();
    scan_desktop_state(ui, false);

    sb_init(&sb, expl, sizeof expl);

    if (did_links) {
        if (!first_line) sb_append_cstr(&sb, "\r");
        first_line = false;
        if (links.folder_failed) {
            sb_append_cstr(&sb, "Classic Mac Links: could not create folder on Desktop.");
            any_warning = true;
        } else {
            sb_append_cstr(&sb, "Classic Mac Links: ");
            sb_append_int(&sb, links.created);
            sb_append_cstr(&sb, " created");
            if (links.already_present > 0) {
                sb_append_cstr(&sb, ", ");
                sb_append_int(&sb, links.already_present);
                sb_append_cstr(&sb, " already present");
            }
            if (links.errors > 0) {
                sb_append_cstr(&sb, ", ");
                sb_append_int(&sb, links.errors);
                sb_append_cstr(&sb, " failed");
                any_warning = true;
            }
            sb_append_cstr(&sb, ".");
        }
    }

    if (did_tidy) {
        if (!first_line) sb_append_cstr(&sb, "\r");
        first_line = false;
        if (tidy.folder_failed) {
            sb_append_cstr(&sb, "Desktop tidy: could not open Unused Desktop Items.");
            any_warning = true;
        } else if (tidy.moved > 0) {
            sb_append_cstr(&sb, "Desktop tidy: moved ");
            sb_append_int(&sb, tidy.moved);
            sb_append_cstr(&sb, tidy.moved == 1 ? " alias to Unused Desktop Items."
                                                : " aliases to Unused Desktop Items.");
            if (tidy.skipped > 0 || tidy.errors > 0) any_warning = true;
        } else {
            sb_append_cstr(&sb, "Desktop tidy: no stock aliases moved.");
            if (tidy.errors > 0) any_warning = true;
        }
    }

    if (did_wp) {
        if (!first_line) sb_append_cstr(&sb, "\r");
        first_line = false;
        if (wp.folder_failed) {
            sb_append_cstr(&sb, "Desktop Picture: could not access Appearance:Desktop Pictures.");
            any_warning = true;
        } else {
            int total_present = wp.copied + wp.already_installed;
            if (wp.active_set) {
                sb_append_cstr(&sb, "Desktop Picture: set to ");
                sb_append_cstr(&sb, kWallpapers[ui->selected_wallpaper].label);
                if (wp.copied > 0) {
                    sb_append_cstr(&sb, " (");
                    sb_append_int(&sb, wp.copied);
                    sb_append_cstr(&sb, " installed).");
                } else {
                    sb_append_cstr(&sb, ".");
                }
            } else if (total_present > 0) {
                sb_append_cstr(&sb, "Desktop Pictures: ");
                sb_append_int(&sb, total_present);
                sb_append_cstr(&sb, " ready in Desktop Pictures; select in Control Panels > Appearance > Desktop.");
                any_warning = true;
            } else {
                sb_append_cstr(&sb, "Desktop Pictures: bundled JPEG files were not found beside Desktop Setup.");
                any_warning = true;
            }
        }
    }

    snprintf(msg, sizeof msg, "%s",
             any_warning ? "Desktop Setup finished with notes." : "Desktop Setup complete.");
    note_alert(any_warning ? kAlertCautionAlert : kAlertNoteAlert, msg, expl);
}

static void run_restore_tidied(SetupUI *ui)
{
    char msg[128];
    char expl[256];
    int count;
    int restored = 0;
    int skipped = 0;
    int errors = 0;

    scan_desktop_state(ui, false);
    count = ui->unused_aliases_found;
    if (count == 0) {
        note_alert(kAlertNoteAlert,
                   "No tidied Desktop aliases to restore.",
                   "Unused Desktop Items does not contain any stock Mac OS 9 Desktop aliases.");
        return;
    }

    snprintf(msg, sizeof msg, "Restore %d tidied Desktop %s?",
             count, count == 1 ? "alias" : "aliases");
    snprintf(expl, sizeof expl,
             "Moves the %d stock Mac OS 9 %s from Unused Desktop Items back onto the Desktop.",
             count, count == 1 ? "alias" : "aliases");

    if (!confirm_alert(kAlertNoteAlert, msg, expl,
                       (ConstStringPtr)"\pRestore", (ConstStringPtr)"\pCancel")) {
        return;
    }

    if (resolve_desktop_folder(kCreateFolder, &ui->desktop) != noErr) {
        note_alert(kAlertStopAlert,
                   "Could not locate the Desktop Folder.",
                   "Check that the startup disk is writable and try again.");
        return;
    }

    for (int i = 0; i < kStockAliasCount; ++i) {
        const char *name = kStockAliases[i];
        Str255 pname;
        CInfoPBRec existing;
        OSErr err;

        if (!is_stock_alias_in_folder(&ui->unused_items, name)) continue;
        gt_cstr_to_pstr(name, pname);
        err = catalog_lookup(ui->desktop.vref, ui->desktop.dir_id, pname, &existing);
        if (err == noErr) {
            /* Never overwrite an item already on the Desktop. */
            skipped++;
            continue;
        }
        if (err != fnfErr) {
            errors++;
            continue;
        }

        err = move_file_by_name(&ui->unused_items, &ui->desktop, name);
        if (err == noErr) {
            restored++;
        } else if (err == dupFNErr) {
            skipped++;
        } else {
            errors++;
        }
    }

    if (restored > 0) {
        FlushVol(NULL, ui->desktop.vref);
    }

    scan_desktop_state(ui, false);

    if (restored > 0) {
        snprintf(msg, sizeof msg, "Restored %d Desktop %s.",
                 restored, restored == 1 ? "alias" : "aliases");
    } else {
        snprintf(msg, sizeof msg, "No Desktop aliases were restored.");
    }

    if (skipped > 0 || errors > 0) {
        snprintf(expl, sizeof expl,
                 "%d moved back to Desktop, %d skipped (already on Desktop), %d failed.",
                 restored, skipped, errors);
        note_alert(kAlertCautionAlert, msg, expl);
    } else {
        snprintf(expl, sizeof expl,
                 "The stock Mac OS 9 aliases are back on your Desktop.");
        note_alert(kAlertNoteAlert, msg, expl);
    }
}

/* -------------------------------------------------------------------------
 * Platinum Appearance Manager dialog rendering and event loop
 * ------------------------------------------------------------------------- */

static void text_line(const char *text, short left, short top, short right, short height)
{
    Rect bounds;
    SetRect(&bounds, left, top, right, (short)(top + height));
    TETextBox((Ptr)text, (long)strlen(text), &bounds, teJustLeft);
}

static void draw_dialog_contents(const SetupUI *ui)
{
    const short margin = 18;
    const short right = (short)(ui->width - margin);
    const short indent = (short)(margin + 20);

    ForeColor(blackColor);
    UseThemeFont(kThemeSystemFont, smSystemScript);
    text_line("Desktop Setup", margin, 12, right, 18);

    UseThemeFont(kThemeSmallSystemFont, smSystemScript);
    text_line("Personalize your Mac OS 9 Desktop with Classic Mac links, a tidy Desktop, "
              "and SheepStation artwork.",
              margin, 32, right, 28);

    /* Section 1 subtitle */
    text_line("Creates shortcuts for Macintosh Garden, Mac OS 9 Lives, FrogFind, 68k.news, "
              "and SheepStation.",
              indent, 86, right, 28);

    /* Section 2 live subtitle */
    text_line(ui->tidy_subtitle, indent, 142, right, 26);

    /* Section 3 subtitle */
    text_line(ui->wallpaper_subtitle, indent, 198, right, 26);

    /* Footer status / restore tip */
    text_line(ui->status_line, margin, (short)(ui->footer - 30), right, 24);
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

static void sync_controls(SetupUI *ui)
{
    Boolean tidy_enabled = (ui->desktop_aliases_found > 0);
    Boolean any_checked;

    if (!tidy_enabled) {
        ui->tidy_checked = false;
    }

    if (ui->links_cb != NULL) {
        SetControlValue(ui->links_cb, ui->links_checked ? 1 : 0);
        HiliteControl(ui->links_cb, 0);
    }
    if (ui->tidy_cb != NULL) {
        SetControlValue(ui->tidy_cb, ui->tidy_checked ? 1 : 0);
        HiliteControl(ui->tidy_cb, tidy_enabled ? 0 : 255);
    }
    if (ui->wallpaper_cb != NULL) {
        SetControlValue(ui->wallpaper_cb, ui->wallpaper_checked ? 1 : 0);
        HiliteControl(ui->wallpaper_cb, 0);
    }
    for (int i = 0; i < kWallpaperCount; ++i) {
        ControlHandle rb = ui->wallpaper_radio[i];
        if (rb == NULL) continue;
        SetControlValue(rb, (ui->selected_wallpaper == i) ? 1 : 0);
        HiliteControl(rb, ui->wallpaper_checked ? 0 : 255);
    }

    any_checked = ui->links_checked || (tidy_enabled && ui->tidy_checked) || ui->wallpaper_checked;
    ui->can_apply = any_checked;

    if (ui->apply_btn != NULL) {
        HiliteControl(ui->apply_btn, any_checked ? 0 : 255);
    }
    if (ui->restore_btn != NULL) {
        HiliteControl(ui->restore_btn, (ui->unused_aliases_found > 0) ? 0 : 255);
    }
}

static void refresh_window(SetupUI *ui)
{
    sync_controls(ui);
    SetPort(ui->window);
    InvalRect(&ui->window->portRect);
}

static void handle_update(SetupUI *ui)
{
    BeginUpdate(ui->window);
    SetPort(ui->window);
    EraseRect(&ui->window->portRect);
    draw_dialog_contents(ui);
    UpdateControls(ui->window, ui->window->visRgn);
    EndUpdate(ui->window);
}

static void handle_activate(SetupUI *ui, Boolean active)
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
            sync_controls(ui);
        } else {
            DeactivateControl(ui->root);
        }
    }
}

static void open_apple_menu(Point where)
{
    long choice = MenuSelect(where);
    short menu_id = (short)(((unsigned long)choice >> 16) & 0xFFFFUL);
    short item = (short)((unsigned long)choice & 0xFFFFUL);
    if (menu_id == 128 && item > 0) {
        MenuHandle apple_menu = GetMenuHandle(128);
        if (apple_menu != NULL) {
            Str255 name;
            GetMenuItemText(apple_menu, item, name);
            OpenDeskAcc(name);
        }
    }
    HiliteMenu(0);
}

static pascal OSErr handle_quit_ae(const AppleEvent *event, AppleEvent *reply, long refcon)
{
    (void)event;
    (void)reply;
    (void)refcon;
    quit_requested = true;
    return noErr;
}

static ControlHandle make_control(WindowPtr win, short x, short y, short w, short h,
                                  ConstStr255Param title, short kind)
{
    Rect bounds;
    SetRect(&bounds, x, y, (short)(x + w), (short)(y + h));
    return NewControl(win, &bounds, title, true, 0, 0, 1, kind, 0);
}

static Boolean run_dialog(SetupUI *ui)
{
    const Rect scr = qd.screenBits.bounds;
    const short scr_w = (short)(scr.right - scr.left);
    const short scr_h = (short)(scr.bottom - scr.top);
    const short margin = 18;
    const short indent = (short)(margin + 20);
    const short col_gap = 12;
    short col_w;
    short win_h;
    short win_left;
    short win_top;
    Rect win_rect;
    Boolean done = false;

    ui->width = (short)(scr_w - 24);
    if (ui->width > 540) ui->width = 540;
    if (ui->width < 460) ui->width = 460;

    ui->footer = 338;
    win_h = (short)(ui->footer + 38);
    if (win_h > scr_h - 48) {
        win_h = (short)(scr_h - 48);
    }

    win_left = (short)(scr.left + (scr_w - ui->width) / 2);
    win_top = (short)(scr.top + 24 + (scr_h - 24 - win_h) / 2);
    if (win_top < scr.top + 40) win_top = (short)(scr.top + 40);

    SetRect(&win_rect, win_left, win_top, (short)(win_left + ui->width), (short)(win_top + win_h));
    ui->window = NewCWindow(NULL, &win_rect, (ConstStr255Param)"\pDesktop Setup", false,
                            movableDBoxProc, (WindowPtr)-1L, true, 0);
    if (ui->window == NULL) return false;

    ui->is_active = true;
    SetPort(ui->window);
    SetThemeWindowBackground(ui->window, kThemeBrushDialogBackgroundActive, false);
    if (CreateRootControl(ui->window, &ui->root) != noErr) {
        ui->root = NULL;
    }

    ui->links_cb = make_control(ui->window, margin, 66, (short)(ui->width - 2 * margin), 18,
                                (ConstStr255Param)"\pAdd \"Classic Mac Links\" folder to Desktop",
                                checkBoxProc);
    ui->tidy_cb = make_control(ui->window, margin, 122, (short)(ui->width - 2 * margin), 18,
                               (ConstStr255Param)"\pTidy default Mac OS 9 Desktop aliases",
                               checkBoxProc);
    ui->wallpaper_cb = make_control(ui->window, margin, 178, (short)(ui->width - 2 * margin), 18,
                                    (ConstStr255Param)"\pInstall and set SheepStation Desktop Picture",
                                    checkBoxProc);
    if (ui->links_cb == NULL || ui->tidy_cb == NULL || ui->wallpaper_cb == NULL) {
        goto unavailable;
    }

    col_w = (short)((ui->width - margin - indent - col_gap) / 2);
    for (int i = 0; i < kWallpaperCount; ++i) {
        Str255 label_p;
        short col = (short)(i % 2);
        short row = (short)(i / 2);
        short rx = (short)(indent + col * (col_w + col_gap));
        short ry = (short)(232 + row * 24);
        gt_cstr_to_pstr(kWallpapers[i].label, label_p);
        ui->wallpaper_radio[i] = make_control(ui->window, rx, ry, col_w, 18, label_p, radioButProc);
        if (ui->wallpaper_radio[i] == NULL) goto unavailable;
    }

    ui->restore_btn = make_control(ui->window, margin, ui->footer, 124, 22,
                                   (ConstStr255Param)"\pRestore Tidied", pushButProc);
    ui->apply_btn = make_control(ui->window, (short)(ui->width - margin - 84), ui->footer, 84, 22,
                                 (ConstStr255Param)"\pApply", pushButProc);
    ui->quit_btn = make_control(ui->window, (short)(ui->width - margin - 84 - 10 - 76),
                                ui->footer, 76, 22, (ConstStr255Param)"\pQuit", pushButProc);
    if (ui->restore_btn == NULL || ui->quit_btn == NULL || ui->apply_btn == NULL) {
        goto unavailable;
    }

    set_default_button(ui->apply_btn, true);
    sync_controls(ui);
    ShowWindow(ui->window);
    SelectWindow(ui->window);

    while (!done) {
        EventRecord ev;
        if (!WaitNextEvent(everyEvent, &ev, 30, NULL)) continue;

        if (ev.what == updateEvt && (WindowPtr)ev.message == ui->window) {
            handle_update(ui);
        } else if (ev.what == activateEvt && (WindowPtr)ev.message == ui->window) {
            handle_activate(ui, (ev.modifiers & activeFlag) != 0);
        } else if (ev.what == kHighLevelEvent) {
            AEProcessAppleEvent(&ev);
            if (quit_requested) done = true;
        } else if (ev.what == keyDown || ev.what == autoKey) {
            unsigned char ch = (unsigned char)(ev.message & charCodeMask);
            if (ch == 0x0D || ch == 0x03) {
                if (ui->can_apply) {
                    flash_button(ui->apply_btn);
                    run_apply(ui);
                    refresh_window(ui);
                }
            } else if (ch == 0x1B ||
                       ((ev.modifiers & cmdKey) != 0 && (ch == '.' || ch == 'q' || ch == 'Q'))) {
                flash_button(ui->quit_btn);
                done = true;
            }
        } else if (ev.what == mouseDown) {
            WindowPtr hit = NULL;
            short part = FindWindow(ev.where, &hit);
            if (part == inMenuBar) {
                open_apple_menu(ev.where);
                SetPort(ui->window);
            } else if (hit != ui->window) {
                continue;
            } else if (part == inGoAway) {
                done = TrackGoAway(hit, ev.where);
            } else if (part == inDrag) {
                Rect drag_bounds = qd.screenBits.bounds;
                InsetRect(&drag_bounds, 4, 4);
                DragWindow(hit, ev.where, &drag_bounds);
            } else if (part == inContent && FrontWindow() != hit) {
                SelectWindow(hit);
            } else if (part == inContent) {
                ControlHandle ctrl = NULL;
                Point pt = ev.where;
                SetPort(hit);
                GlobalToLocal(&pt);
                if (FindControl(pt, hit, &ctrl) == 0 || TrackControl(ctrl, pt, NULL) == 0) {
                    continue;
                }
                if (ctrl == ui->quit_btn) {
                    done = true;
                } else if (ctrl == ui->apply_btn) {
                    if (ui->can_apply) {
                        run_apply(ui);
                        refresh_window(ui);
                    }
                } else if (ctrl == ui->restore_btn) {
                    run_restore_tidied(ui);
                    refresh_window(ui);
                } else if (ctrl == ui->links_cb) {
                    ui->links_checked = !ui->links_checked;
                    sync_controls(ui);
                } else if (ctrl == ui->tidy_cb && ui->desktop_aliases_found > 0) {
                    ui->tidy_checked = !ui->tidy_checked;
                    sync_controls(ui);
                } else if (ctrl == ui->wallpaper_cb) {
                    ui->wallpaper_checked = !ui->wallpaper_checked;
                    sync_controls(ui);
                } else if (ui->wallpaper_checked) {
                    for (int i = 0; i < kWallpaperCount; ++i) {
                        if (ctrl == ui->wallpaper_radio[i]) {
                            ui->selected_wallpaper = i;
                            sync_controls(ui);
                            break;
                        }
                    }
                }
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
    SetupUI ui;
    AEEventHandlerUPP quit_handler;

    memset(&ui, 0, sizeof ui);
    gt_init_toolbox();
    RegisterAppearanceClient();

    /* Finder's Restart and Shut Down send a standard Quit Apple event. */
    quit_handler = NewAEEventHandlerUPP(handle_quit_ae);
    if (quit_handler != NULL) {
        AEInstallEventHandler(kCoreEventClass, kAEQuitApplication, quit_handler, 0, false);
    }

    scan_desktop_state(&ui, true);

    if (!ui.desktop.valid && !ui.system_folder.valid) {
        gt_alert(kAlertStopAlert,
                 (ConstStringPtr)"\pCould not locate the Desktop or System Folder.",
                 (ConstStringPtr)"\pRun Desktop Setup on a Mac OS 9 startup volume.");
    } else if (!run_dialog(&ui)) {
        gt_alert(kAlertStopAlert,
                 (ConstStringPtr)"\pCould not open the Desktop Setup window.",
                 NULL);
    }

    if (quit_handler != NULL) {
        AERemoveEventHandler(kCoreEventClass, kAEQuitApplication, quit_handler, false);
        DisposeAEEventHandlerUPP(quit_handler);
    }
    return 0;
}
