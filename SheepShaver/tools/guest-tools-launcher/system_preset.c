/*
 * "System Preset": reversible Mac OS 9 extension/control panel preset tool for
 * SheepStation Guest Tools.
 *
 * Follows Mac OS 9's Extensions Manager convention by moving selected items atomically
 * between "Extensions" / "Control Panels" and their "(Disabled)" sibling folders via
 * PBCatMoveSync (preserving forks and Finder info; never deleting or overwriting files).
 *
 * Records every moved item in System Folder:Preferences:SheepStation Preset Snapshot
 * (SHEEPSTATION-PRESET-SNAPSHOT/1), merging newly moved items across repeated applies so
 * Restore Snapshot always returns the Mac to its pre-preset state.
 *
 * Preset items and rationale are credited to Mac OS 9 Lives contributors DieHard and macTron
 * (http://forums.macos9lives.com/index.php?topic=570.0).
 */
#include "guest_tools_common.h"
#include "restart_request.h"

#include <stdio.h>
#include <stdlib.h>

/* Multiverse.h omits these AppearanceLib exports. */
extern pascal SInt32 RegisterAppearanceClient(void);
extern pascal SInt32 CreateRootControl(WindowPtr window, ControlHandle *root);
extern pascal SInt32 SetThemeWindowBackground(WindowPtr window, UInt16 brush, Boolean redraw);
extern pascal OSErr SetControlData(ControlHandle inControl, SInt16 inPart,
                                   ResType inTagName, Size inSize, const void *inData);
extern pascal OSErr ActivateControl(ControlHandle inControl);
extern pascal OSErr DeactivateControl(ControlHandle inControl);
extern pascal SInt32 UseThemeFont(UInt16 font, ScriptCode script);

enum {
    kPresetOnSystemDisk = -32768,
    kPresetDontCreateFolder = false,
    kPresetCreateFolder = true,
    kPresetSystemFolderType = 'macs',
    kPresetExtensionFolderType = 'extn',
    kPresetControlPanelFolderType = 'ctrl',
    kPresetExtensionDisabledFolderType = 'extD',
    kPresetControlPanelDisabledFolderType = 'ctrD',
    kPresetPreferencesFolderType = 'pref',
    kDirectoryAttribute = 0x10,
    kThemeBrushDialogBackgroundActive = 1,
    kThemeBrushDialogBackgroundInactive = 2,
    kThemeSystemFont = 0,
    kThemeSmallSystemFont = 1,
    kControlEntireControl = 0,
    kControlPushButtonDefaultTag = 'dflt',
    kMaxSnapshotEntries = 128,
    kMaxSnapshotBytes = 16 * 1024,
    kMaxItemNameLen = 31,
    kGroupCount = 3,
    kMaxPresetItems = 16
};

/* Classic File Manager FSSpec/PBH APIs enforce a 31-byte filename limit (bdNamErr beyond 31).
 * Using 28 bytes with type 'TEXT' / creator 'ttxt' matches Classic Preferences naming and opens
 * natively in SimpleText while staying within the HFS/FSSpec limit. */
#define SNAPSHOT_FILENAME_CSTR "SheepStation Preset Snapshot"
_Static_assert(sizeof(SNAPSHOT_FILENAME_CSTR) - 1 <= kMaxItemNameLen,
               "Snapshot filename must fit Classic Mac OS 31-byte FSSpec limit");

typedef enum {
    kKindExtension = 0,
    kKindControlPanel = 1
} ItemKind;

typedef struct {
    short vref;
    long dir_id;
    Boolean valid;
} FolderLoc;

typedef struct {
    FolderLoc ext_active;
    FolderLoc ext_disabled;
    FolderLoc cdev_active;
    FolderLoc cdev_disabled;
    FolderLoc prefs;
} SystemFolders;

typedef struct {
    ItemKind kind;
    const char *name;
} PresetItem;

typedef struct {
    const char *title;
    const char *description;
    const PresetItem *items;
    int item_count;
    int active_count;
    int disabled_count;
    Boolean enabled;
    Boolean checked;
    char status_text[96];
} PresetGroup;

typedef struct {
    ItemKind kind;
    char name[kMaxItemNameLen + 1];
} SnapshotEntry;

typedef struct {
    SnapshotEntry entries[kMaxSnapshotEntries];
    int count;
    Boolean file_exists;
    Boolean unreadable;
} SnapshotList;

typedef struct {
    char *buf;
    size_t cap;
    size_t len;
    Boolean truncated;
} StrBuilder;

typedef struct {
    WindowPtr window;
    ControlHandle root;
    ControlHandle group_cb[kGroupCount];
    ControlHandle restore_btn;
    ControlHandle quit_btn;
    ControlHandle apply_btn;
    short width;
    short footer;
    Boolean is_active;
    Boolean can_apply;
    PresetGroup groups[kGroupCount];
    SnapshotList snapshot;
    SystemFolders folders;
} PresetUI;

static const PresetItem kMultipleUsersItems[] = {
    { kKindExtension,    "Multiple Users Extension" },
    { kKindControlPanel, "Multiple Users" }
};

static const PresetItem kUsbPrinterSharingItems[] = {
    { kKindExtension,    "USB Printer Sharing Extension" },
    { kKindControlPanel, "USB Printer Sharing" }
};

static const PresetItem kItunesDriversItems[] = {
    { kKindExtension, "Nomad USB Shim" },
    { kKindExtension, "NOMAD II" },
    { kKindExtension, "NOMAD II MG" },
    { kKindExtension, "NOMAD IIc" },
    { kKindExtension, "Rio 600" },
    { kKindExtension, "Rio 800" },
    { kKindExtension, "Rio One" },
    { kKindExtension, "RioVolt" },
    { kKindExtension, "psa[play]" },
    { kKindExtension, "SoundSpace" }
};

static Boolean quit_requested = false;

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

static unsigned char ascii_lower(unsigned char ch)
{
    if (ch >= 'A' && ch <= 'Z') return (unsigned char)(ch - 'A' + 'a');
    return ch;
}

static Boolean ascii_ieq(const char *a, const char *b)
{
    while (*a != '\0' && *b != '\0') {
        if (ascii_lower((unsigned char)*a) != ascii_lower((unsigned char)*b)) return false;
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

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

static OSErr catalog_lookup(short vref, long dir_id, StringPtr name, CInfoPBRec *info)
{
    memset(info, 0, sizeof *info);
    info->hFileInfo.ioVRefNum = vref;
    info->hFileInfo.ioNamePtr = name;
    info->hFileInfo.ioDirID = dir_id;
    info->hFileInfo.ioFDirIndex = 0;
    return PBGetCatInfoSync(info);
}

static OSErr resolve_subfolder_in_system(ConstStr255Param folder_name,
                                         Boolean create_if_missing,
                                         FolderLoc *out)
{
    short sys_vref = 0;
    long sys_dir = 0;
    FSSpec spec;
    CInfoPBRec info;
    OSErr err;

    memset(out, 0, sizeof *out);
    err = FindFolder(kPresetOnSystemDisk, kPresetSystemFolderType, kPresetDontCreateFolder,
                     &sys_vref, &sys_dir);
    if (err != noErr) return err;

    err = FSMakeFSSpec(sys_vref, sys_dir, folder_name, &spec);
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
    if ((info.hFileInfo.ioFlAttrib & kDirectoryAttribute) == 0) return dirNFErr;

    out->vref = spec.vRefNum;
    out->dir_id = info.dirInfo.ioDrDirID;
    out->valid = true;
    return noErr;
}

static OSErr resolve_active_folder(ItemKind kind, FolderLoc *out)
{
    OSType ftype = (kind == kKindExtension) ? kPresetExtensionFolderType
                                            : kPresetControlPanelFolderType;
    short vref = 0;
    long dir_id = 0;
    OSErr err;

    memset(out, 0, sizeof *out);
    err = FindFolder(kPresetOnSystemDisk, ftype, kPresetDontCreateFolder, &vref, &dir_id);
    if (err != noErr) return err;
    out->vref = vref;
    out->dir_id = dir_id;
    out->valid = true;
    return noErr;
}

static OSErr resolve_disabled_folder(ItemKind kind, Boolean create_if_missing, FolderLoc *out)
{
    OSType ftype = (kind == kKindExtension) ? kPresetExtensionDisabledFolderType
                                            : kPresetControlPanelDisabledFolderType;
    ConstStr255Param fallback_name = (kind == kKindExtension)
        ? (ConstStr255Param)"\pExtensions (Disabled)"
        : (ConstStr255Param)"\pControl Panels (Disabled)";
    short vref = 0;
    long dir_id = 0;
    OSErr err;

    memset(out, 0, sizeof *out);
    err = FindFolder(kPresetOnSystemDisk, ftype, create_if_missing, &vref, &dir_id);
    if (err == noErr) {
        out->vref = vref;
        out->dir_id = dir_id;
        out->valid = true;
        return noErr;
    }
    /* Some 9.x setups can return an error for 'extD'/'ctrD' before Extensions Manager has
     * initialized them; fall back to the standard folder names directly inside System Folder. */
    return resolve_subfolder_in_system(fallback_name, create_if_missing, out);
}

static OSErr resolve_prefs_folder(Boolean create_if_missing, FolderLoc *out)
{
    short vref = 0;
    long dir_id = 0;
    OSErr err;

    memset(out, 0, sizeof *out);
    err = FindFolder(kPresetOnSystemDisk, kPresetPreferencesFolderType, create_if_missing,
                     &vref, &dir_id);
    if (err == noErr) {
        out->vref = vref;
        out->dir_id = dir_id;
        out->valid = true;
        return noErr;
    }
    return resolve_subfolder_in_system((ConstStr255Param)"\pPreferences", create_if_missing, out);
}

static const FolderLoc *active_folder_for(const SystemFolders *f, ItemKind kind)
{
    return (kind == kKindExtension) ? &f->ext_active : &f->cdev_active;
}

static const FolderLoc *disabled_folder_for(const SystemFolders *f, ItemKind kind)
{
    return (kind == kKindExtension) ? &f->ext_disabled : &f->cdev_disabled;
}

static Boolean item_exists_in_folder(const FolderLoc *folder, const char *name)
{
    Str255 pname;
    CInfoPBRec info;

    if (folder == NULL || !folder->valid || name == NULL || name[0] == '\0') return false;
    gt_cstr_to_pstr(name, pname);
    return catalog_lookup(folder->vref, folder->dir_id, pname, &info) == noErr;
}

static OSErr move_item_atomic(const FolderLoc *src, const FolderLoc *dst,
                              const char *name, Boolean *out_collision)
{
    Str255 pname;
    CInfoPBRec info;
    CMovePBRec move;
    OSErr err;

    if (out_collision != NULL) *out_collision = false;
    if (src == NULL || dst == NULL || !src->valid || !dst->valid) return dirNFErr;
    if (src->vref != dst->vref) return paramErr;

    gt_cstr_to_pstr(name, pname);

    /* Never overwrite an item that already exists at the destination. */
    err = catalog_lookup(dst->vref, dst->dir_id, pname, &info);
    if (err == noErr) {
        if (out_collision != NULL) *out_collision = true;
        return dupFNErr;
    }
    if (err != fnfErr) return err;

    memset(&move, 0, sizeof move);
    move.ioVRefNum = src->vref;
    move.ioDirID = src->dir_id;
    move.ioNamePtr = pname;
    move.ioNewDirID = dst->dir_id;
    err = PBCatMoveSync(&move);
    if (err == dupFNErr && out_collision != NULL) {
        *out_collision = true;
    }
    return err;
}

static Boolean snapshot_contains(const SnapshotList *list, ItemKind kind, const char *name)
{
    for (int i = 0; i < list->count; ++i) {
        if (list->entries[i].kind == kind && ascii_ieq(list->entries[i].name, name)) {
            return true;
        }
    }
    return false;
}

static Boolean snapshot_add_unique(SnapshotList *list, ItemKind kind, const char *name)
{
    if (name == NULL || name[0] == '\0' || strlen(name) > kMaxItemNameLen) return false;
    if (snapshot_contains(list, kind, name)) return true;
    if (list->count >= kMaxSnapshotEntries) return false;
    list->entries[list->count].kind = kind;
    copy_cstr(list->entries[list->count].name, sizeof list->entries[list->count].name, name);
    list->count++;
    return true;
}

static OSErr make_snapshot_spec(const FolderLoc *prefs, FSSpec *out_spec)
{
    Str255 pname;
    if (prefs == NULL || !prefs->valid) return dirNFErr;
    gt_cstr_to_pstr(SNAPSHOT_FILENAME_CSTR, pname);
    return FSMakeFSSpec(prefs->vref, prefs->dir_id, pname, out_spec);
}

static Boolean valid_snapshot_filename(const char *s)
{
    size_t len = strlen(s);
    if (len == 0 || len > kMaxItemNameLen) return false;
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20 || c == 0x7F || c == ':' || c == '|') return false;
    }
    return true;
}

static void load_snapshot(const FolderLoc *prefs, SnapshotList *out)
{
    FSSpec spec;
    OSErr err;
    char *buf = NULL;
    size_t len = 0;
    size_t pos = 0;
    Boolean saw_header = false;

    memset(out, 0, sizeof *out);
    if (prefs == NULL || !prefs->valid) return;

    err = make_snapshot_spec(prefs, &spec);
    if (err == fnfErr) return;
    if (err != noErr) {
        out->file_exists = true;
        out->unreadable = true;
        return;
    }

    out->file_exists = true;
    buf = malloc(kMaxSnapshotBytes + 2);
    if (buf == NULL) {
        out->unreadable = true;
        return;
    }

    if (gt_read_file_text(&spec, buf, kMaxSnapshotBytes + 2, &len) != noErr ||
        len > kMaxSnapshotBytes || memchr(buf, '\0', len) != NULL) {
        free(buf);
        out->unreadable = true;
        return;
    }

    while (pos < len) {
        size_t start;
        char *line;

        while (pos < len && (buf[pos] == '\r' || buf[pos] == '\n')) pos++;
        if (pos >= len) break;
        start = pos;
        while (pos < len && buf[pos] != '\r' && buf[pos] != '\n') pos++;
        buf[pos] = '\0';
        if (pos < len) pos++;
        line = buf + start;

        if (!saw_header) {
            if (strcmp(line, "SHEEPSTATION-PRESET-SNAPSHOT/1") != 0) {
                free(buf);
                out->unreadable = true;
                out->count = 0;
                return;
            }
            saw_header = true;
            continue;
        }

        if (strncmp(line, "ext|", 4) == 0 && valid_snapshot_filename(line + 4)) {
            snapshot_add_unique(out, kKindExtension, line + 4);
        } else if (strncmp(line, "cdev|", 5) == 0 && valid_snapshot_filename(line + 5)) {
            snapshot_add_unique(out, kKindControlPanel, line + 5);
        } else {
            free(buf);
            out->unreadable = true;
            out->count = 0;
            return;
        }
    }

    free(buf);
    if (!saw_header) {
        out->unreadable = true;
        out->count = 0;
    }
}

static OSErr save_snapshot(const FolderLoc *prefs, const SnapshotList *list)
{
    FSSpec spec;
    OSErr err;
    short ref = 0;
    char *buf;
    StrBuilder sb;
    long count;
    OSErr close_err;

    if (prefs == NULL || !prefs->valid) return dirNFErr;
    err = make_snapshot_spec(prefs, &spec);
    if (err != noErr && err != fnfErr) return err;

    if (list->count == 0) {
        if (err == noErr) {
            err = FSpDelete(&spec);
            FlushVol(NULL, spec.vRefNum);
            return err;
        }
        return noErr;
    }

    buf = malloc(kMaxSnapshotBytes);
    if (buf == NULL) return memFullErr;
    sb_init(&sb, buf, kMaxSnapshotBytes);
    sb_append_cstr(&sb, "SHEEPSTATION-PRESET-SNAPSHOT/1\r");
    for (int i = 0; i < list->count; ++i) {
        sb_append_cstr(&sb, (list->entries[i].kind == kKindExtension) ? "ext|" : "cdev|");
        sb_append_cstr(&sb, list->entries[i].name);
        sb_append_cstr(&sb, "\r");
    }
    if (sb.truncated) {
        free(buf);
        return paramErr;
    }

    if (err == fnfErr) {
        err = FSpCreate(&spec, 'ttxt', 'TEXT', smSystemScript);
        if (err != noErr && err != dupFNErr) {
            free(buf);
            return err;
        }
    }

    err = FSpOpenDF(&spec, fsWrPerm, &ref);
    if (err != noErr) {
        free(buf);
        return err;
    }

    err = SetFPos(ref, fsFromStart, 0);
    count = (long)sb.len;
    if (err == noErr) err = FSWrite(ref, &count, buf);
    if (err == noErr && count != (long)sb.len) err = ioErr;
    if (err == noErr) err = SetEOF(ref, (long)sb.len);
    close_err = FSClose(ref);
    free(buf);
    if (err == noErr) err = close_err;
    if (err == noErr) FlushVol(NULL, spec.vRefNum);
    return err;
}

static void init_groups(PresetUI *ui)
{
    memset(ui->groups, 0, sizeof ui->groups);

    ui->groups[0].title = "Disable Multiple Users";
    ui->groups[0].description =
        "Skips multi-user login for a single-user Mac. Reversible in Extensions Manager.";
    ui->groups[0].items = kMultipleUsersItems;
    ui->groups[0].item_count = (int)(sizeof kMultipleUsersItems / sizeof kMultipleUsersItems[0]);

    ui->groups[1].title = "Disable USB Printer Sharing";
    ui->groups[1].description =
        "Turns off background USB printer sharing when not sharing a printer.";
    ui->groups[1].items = kUsbPrinterSharingItems;
    ui->groups[1].item_count =
        (int)(sizeof kUsbPrinterSharingItems / sizeof kUsbPrinterSharingItems[0]);

    ui->groups[2].title = "Disable unused iTunes portable device drivers";
    ui->groups[2].description =
        "Turns off optional Nomad, Rio, and SoundSpace iTunes device extensions.";
    ui->groups[2].items = kItunesDriversItems;
    ui->groups[2].item_count = (int)(sizeof kItunesDriversItems / sizeof kItunesDriversItems[0]);
}

static void scan_system_state(PresetUI *ui, Boolean reset_defaults)
{
    resolve_active_folder(kKindExtension, &ui->folders.ext_active);
    resolve_active_folder(kKindControlPanel, &ui->folders.cdev_active);
    resolve_disabled_folder(kKindExtension, kPresetDontCreateFolder, &ui->folders.ext_disabled);
    resolve_disabled_folder(kKindControlPanel, kPresetDontCreateFolder, &ui->folders.cdev_disabled);
    resolve_prefs_folder(kPresetDontCreateFolder, &ui->folders.prefs);

    for (int g = 0; g < kGroupCount; ++g) {
        PresetGroup *grp = &ui->groups[g];
        Boolean was_enabled = grp->enabled;
        int active = 0;
        int disabled = 0;

        for (int i = 0; i < grp->item_count; ++i) {
            const PresetItem *it = &grp->items[i];
            if (item_exists_in_folder(active_folder_for(&ui->folders, it->kind), it->name)) {
                active++;
            }
            if (item_exists_in_folder(disabled_folder_for(&ui->folders, it->kind), it->name)) {
                disabled++;
            }
        }

        grp->active_count = active;
        grp->disabled_count = disabled;
        grp->enabled = (active > 0);

        if (!grp->enabled) {
            grp->checked = false;
        } else if (reset_defaults || !was_enabled) {
            grp->checked = true;
        }

        if (active == 0 && disabled == 0) {
            snprintf(grp->status_text, sizeof grp->status_text, "Status: Not installed");
        } else if (active > 0 && disabled == 0) {
            snprintf(grp->status_text, sizeof grp->status_text,
                     "Status: Active (%d %s)", active, active == 1 ? "item" : "items");
        } else if (active == 0 && disabled > 0) {
            snprintf(grp->status_text, sizeof grp->status_text,
                     "Status: Already disabled (%d %s)",
                     disabled, disabled == 1 ? "item" : "items");
        } else {
            snprintf(grp->status_text, sizeof grp->status_text,
                     "Status: Partially active (%d active, %d disabled)", active, disabled);
        }
    }

    load_snapshot(&ui->folders.prefs, &ui->snapshot);
}

static void append_item_list_summary(StrBuilder *sb, const SnapshotEntry *items, int count,
                                     ItemKind kind, const char *label, Boolean *need_cr)
{
    Boolean first = true;
    for (int i = 0; i < count; ++i) {
        if (items[i].kind != kind) continue;
        if (first) {
            if (*need_cr) sb_append_cstr(sb, "\r");
            sb_append_cstr(sb, label);
            *need_cr = true;
            first = false;
        } else {
            sb_append_cstr(sb, ", ");
        }
        if (sb->len + strlen(items[i].name) + 6 >= sb->cap) {
            sb_append_cstr(sb, "...");
            return;
        }
        sb_append_cstr(sb, items[i].name);
    }
}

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

static void run_apply_preset(PresetUI *ui)
{
    SnapshotEntry pending[kMaxPresetItems];
    int pending_count = 0;
    char msg[256];
    char expl[256];
    StrBuilder sb;
    Boolean need_cr = false;
    SnapshotList merged;
    int moved_count = 0;
    int collision_count = 0;
    int error_count = 0;
    Boolean need_ext = false;
    Boolean need_cdev = false;
    OSErr snap_err = noErr;

    /* Re-read snapshot before moving anything so a corrupt snapshot is never overwritten. */
    resolve_prefs_folder(kPresetCreateFolder, &ui->folders.prefs);
    load_snapshot(&ui->folders.prefs, &merged);
    if (merged.unreadable) {
        note_alert(kAlertStopAlert,
                   "Could not read the existing preset snapshot in Preferences.",
                   "Move or inspect \"SheepStation Preset Snapshot\" in System Folder:Preferences "
                   "before applying again so prior rollback data is not lost.");
        return;
    }

    for (int g = 0; g < kGroupCount; ++g) {
        const PresetGroup *grp = &ui->groups[g];
        if (!grp->enabled || !grp->checked) continue;
        for (int i = 0; i < grp->item_count; ++i) {
            const PresetItem *it = &grp->items[i];
            if (item_exists_in_folder(active_folder_for(&ui->folders, it->kind), it->name) &&
                pending_count < kMaxPresetItems) {
                pending[pending_count].kind = it->kind;
                copy_cstr(pending[pending_count].name, sizeof pending[pending_count].name, it->name);
                pending_count++;
                if (it->kind == kKindExtension) need_ext = true;
                else need_cdev = true;
            }
        }
    }

    if (pending_count == 0) {
        scan_system_state(ui, false);
        note_alert(kAlertNoteAlert,
                   "No active items to disable.",
                   "The selected preset items are already disabled or not installed.");
        return;
    }

    snprintf(msg, sizeof msg,
             "Move %d active %s to (Disabled) folders?",
             pending_count, pending_count == 1 ? "item" : "items");
    sb_init(&sb, expl, sizeof expl);
    append_item_list_summary(&sb, pending, pending_count, kKindExtension, "Extensions: ", &need_cr);
    append_item_list_summary(&sb, pending, pending_count, kKindControlPanel,
                             "Control Panels: ", &need_cr);

    if (!confirm_alert(kAlertCautionAlert, msg, expl,
                       (ConstStringPtr)"\pApply", (ConstStringPtr)"\pCancel")) {
        return;
    }

    if (need_ext &&
        resolve_disabled_folder(kKindExtension, kPresetCreateFolder, &ui->folders.ext_disabled) != noErr) {
        note_alert(kAlertStopAlert,
                   "Could not open or create \"Extensions (Disabled)\".",
                   "Check that the startup disk is writable and try again. No files were moved.");
        return;
    }
    if (need_cdev &&
        resolve_disabled_folder(kKindControlPanel, kPresetCreateFolder,
                                &ui->folders.cdev_disabled) != noErr) {
        note_alert(kAlertStopAlert,
                   "Could not open or create \"Control Panels (Disabled)\".",
                   "Check that the startup disk is writable and try again. No files were moved.");
        return;
    }

    for (int i = 0; i < pending_count; ++i) {
        Boolean collision = false;
        const FolderLoc *src = active_folder_for(&ui->folders, pending[i].kind);
        const FolderLoc *dst = disabled_folder_for(&ui->folders, pending[i].kind);
        OSErr err = move_item_atomic(src, dst, pending[i].name, &collision);
        if (err == noErr) {
            moved_count++;
            /* Append only newly moved items (deduplicated) to preserve earlier applies. */
            snapshot_add_unique(&merged, pending[i].kind, pending[i].name);
        } else if (collision) {
            collision_count++;
        } else {
            error_count++;
        }
    }

    if (moved_count > 0) {
        if (ui->folders.ext_active.valid) FlushVol(NULL, ui->folders.ext_active.vref);
        snap_err = save_snapshot(&ui->folders.prefs, &merged);
    }

    scan_system_state(ui, false);

    if (moved_count > 0) {
        snprintf(msg, sizeof msg,
                 "System Preset applied (%d %s disabled).",
                 moved_count, moved_count == 1 ? "item" : "items");
    } else {
        snprintf(msg, sizeof msg, "No items were moved.");
    }

    sb_init(&sb, expl, sizeof expl);
    if (collision_count > 0) {
        sb_append_cstr(&sb, "Skipped ");
        sb_append_int(&sb, collision_count);
        sb_append_cstr(&sb, collision_count == 1
                                ? " item already present in (Disabled). "
                                : " items already present in (Disabled). ");
    }
    if (error_count > 0) {
        sb_append_int(&sb, error_count);
        sb_append_cstr(&sb, error_count == 1 ? " item could not be moved. "
                                             : " items could not be moved. ");
    }
    if (snap_err != noErr) {
        sb_append_cstr(&sb, "Could not save rollback snapshot; use Extensions Manager to restore. ");
    } else if (moved_count > 0) {
        sb_append_cstr(&sb, "Saved rollback snapshot in Preferences. ");
    }
    if (moved_count > 0) {
        if (!gt_defer_restart()) sb_append_cstr(&sb, "Restart Mac OS 9 for changes to take effect.");
    }

    note_alert((collision_count > 0 || error_count > 0 || snap_err != noErr)
                   ? kAlertCautionAlert : kAlertNoteAlert,
               msg, expl);
}

static void run_restore_snapshot(PresetUI *ui)
{
    SnapshotList current;
    SnapshotList remaining;
    char msg[256];
    char expl[256];
    StrBuilder sb;
    Boolean need_cr = false;
    int restored_count = 0;
    int already_active_count = 0;
    int missing_count = 0;
    int collision_count = 0;
    int error_count = 0;
    OSErr snap_err = noErr;

    load_snapshot(&ui->folders.prefs, &current);
    if (current.unreadable || current.count == 0) {
        scan_system_state(ui, false);
        note_alert(kAlertNoteAlert,
                   "No saved preset snapshot is available to restore.",
                   "Apply a preset first, or use Apple's Extensions Manager to adjust items.");
        return;
    }

    snprintf(msg, sizeof msg,
             "Restore %d %s from the saved snapshot?",
             current.count, current.count == 1 ? "item" : "items");
    sb_init(&sb, expl, sizeof expl);
    append_item_list_summary(&sb, current.entries, current.count, kKindExtension,
                             "Extensions: ", &need_cr);
    append_item_list_summary(&sb, current.entries, current.count, kKindControlPanel,
                             "Control Panels: ", &need_cr);

    if (!confirm_alert(kAlertNoteAlert, msg, expl,
                       (ConstStringPtr)"\pRestore", (ConstStringPtr)"\pCancel")) {
        return;
    }

    resolve_active_folder(kKindExtension, &ui->folders.ext_active);
    resolve_active_folder(kKindControlPanel, &ui->folders.cdev_active);
    resolve_disabled_folder(kKindExtension, kPresetDontCreateFolder, &ui->folders.ext_disabled);
    resolve_disabled_folder(kKindControlPanel, kPresetDontCreateFolder, &ui->folders.cdev_disabled);

    memset(&remaining, 0, sizeof remaining);

    for (int i = 0; i < current.count; ++i) {
        const SnapshotEntry *e = &current.entries[i];
        const FolderLoc *src = disabled_folder_for(&ui->folders, e->kind);
        const FolderLoc *dst = active_folder_for(&ui->folders, e->kind);

        if (item_exists_in_folder(src, e->name)) {
            Boolean collision = false;
            OSErr err = move_item_atomic(src, dst, e->name, &collision);
            if (err == noErr) {
                restored_count++;
            } else if (collision) {
                collision_count++;
                snapshot_add_unique(&remaining, e->kind, e->name);
            } else {
                error_count++;
                snapshot_add_unique(&remaining, e->kind, e->name);
            }
        } else if (item_exists_in_folder(dst, e->name)) {
            already_active_count++;
        } else {
            missing_count++;
        }
    }

    if (restored_count > 0 && ui->folders.ext_active.valid) {
        FlushVol(NULL, ui->folders.ext_active.vref);
    }

    snap_err = save_snapshot(&ui->folders.prefs, &remaining);
    scan_system_state(ui, true);

    if (restored_count > 0) {
        snprintf(msg, sizeof msg,
                 "Snapshot restored (%d %s moved back to active folders).",
                 restored_count, restored_count == 1 ? "item" : "items");
    } else if (already_active_count > 0 && collision_count == 0 && error_count == 0) {
        snprintf(msg, sizeof msg, "All recorded items were already active.");
    } else {
        snprintf(msg, sizeof msg, "No disabled snapshot items were moved.");
    }

    sb_init(&sb, expl, sizeof expl);
    if (already_active_count > 0) {
        sb_append_int(&sb, already_active_count);
        sb_append_cstr(&sb, already_active_count == 1 ? " item was already active. "
                                                      : " items were already active. ");
    }
    if (missing_count > 0) {
        sb_append_int(&sb, missing_count);
        sb_append_cstr(&sb, missing_count == 1 ? " item was not found on disk. "
                                               : " items were not found on disk. ");
    }
    if (collision_count > 0) {
        sb_append_int(&sb, collision_count);
        sb_append_cstr(&sb, collision_count == 1
                                ? " item skipped because a file with the same name is active. "
                                : " items skipped because files with the same names are active. ");
    }
    if (error_count > 0) {
        sb_append_int(&sb, error_count);
        sb_append_cstr(&sb, error_count == 1 ? " item could not be restored. "
                                             : " items could not be restored. ");
    }
    if (remaining.count == 0 && snap_err == noErr) {
        sb_append_cstr(&sb, "Snapshot cleared. ");
    } else if (remaining.count > 0) {
        sb_append_cstr(&sb, "Unrestored items were kept in the snapshot. ");
    } else if (snap_err != noErr) {
        sb_append_cstr(&sb, "Could not remove snapshot file from Preferences. ");
    }
    if (restored_count > 0) {
        if (!gt_defer_restart()) sb_append_cstr(&sb, "Restart Mac OS 9 for restored items to take effect.");
    }

    note_alert((collision_count > 0 || error_count > 0 || snap_err != noErr)
                   ? kAlertCautionAlert : kAlertNoteAlert,
               msg, expl);
}

static void text_line(const char *text, short left, short top, short right, short height)
{
    Rect bounds;
    SetRect(&bounds, left, top, right, (short)(top + height));
    TETextBox((Ptr)text, (long)strlen(text), &bounds, teJustLeft);
}

static void draw_dialog_contents(const PresetUI *ui)
{
    const short margin = 18;
    const short right = (short)(ui->width - margin);
    const short list_top = 66;
    const short row_stride = 72;
    char snap_line[160];

    ForeColor(blackColor);
    UseThemeFont(kThemeSystemFont, smSystemScript);
    text_line("Choose reversible Mac OS 9 preset options:", margin, 12, right, 18);

    UseThemeFont(kThemeSmallSystemFont, smSystemScript);
    text_line("Moves selected items to (Disabled) folders like Extensions Manager. "
              "Nothing is deleted. Credited to Mac OS 9 Lives (DieHard & macTron).",
              margin, 32, right, 28);

    for (int g = 0; g < kGroupCount; ++g) {
        short top = (short)(list_top + g * row_stride);
        text_line(ui->groups[g].description, (short)(margin + 20), (short)(top + 20), right, 26);
        text_line(ui->groups[g].status_text, (short)(margin + 20), (short)(top + 48), right, 16);
    }

    if (ui->snapshot.unreadable) {
        snprintf(snap_line, sizeof snap_line,
                 "Saved snapshot: unreadable file in System Folder:Preferences.");
    } else if (ui->snapshot.count > 0) {
        snprintf(snap_line, sizeof snap_line,
                 "Saved snapshot: %d %s recorded in Preferences (ready to restore).",
                 ui->snapshot.count, ui->snapshot.count == 1 ? "item" : "items");
    } else {
        snprintf(snap_line, sizeof snap_line,
                 "Saved snapshot: none. Applying a preset records moved items in Preferences.");
    }
    text_line(snap_line, margin, (short)(ui->footer - 30), right, 18);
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

static void sync_controls(PresetUI *ui)
{
    Boolean any_checked = false;
    Boolean can_restore = (!ui->snapshot.unreadable && ui->snapshot.count > 0);

    for (int g = 0; g < kGroupCount; ++g) {
        ControlHandle cb = ui->group_cb[g];
        if (cb == NULL) continue;
        SetControlValue(cb, ui->groups[g].checked ? 1 : 0);
        HiliteControl(cb, ui->groups[g].enabled ? 0 : 255);
        if (ui->groups[g].enabled && ui->groups[g].checked) {
            any_checked = true;
        }
    }

    ui->can_apply = any_checked;
    if (ui->apply_btn != NULL) {
        HiliteControl(ui->apply_btn, any_checked ? 0 : 255);
    }
    if (ui->restore_btn != NULL) {
        HiliteControl(ui->restore_btn, can_restore ? 0 : 255);
    }
}

static void refresh_window(PresetUI *ui)
{
    sync_controls(ui);
    SetPort(ui->window);
    InvalRect(&ui->window->portRect);
}

static void handle_update(PresetUI *ui)
{
    BeginUpdate(ui->window);
    SetPort(ui->window);
    EraseRect(&ui->window->portRect);
    draw_dialog_contents(ui);
    UpdateControls(ui->window, ui->window->visRgn);
    EndUpdate(ui->window);
}

static void handle_activate(PresetUI *ui, Boolean active)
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

static Boolean run_dialog(PresetUI *ui)
{
    const Rect scr = qd.screenBits.bounds;
    const short scr_w = (short)(scr.right - scr.left);
    const short scr_h = (short)(scr.bottom - scr.top);
    const short margin = 18;
    const short list_top = 66;
    const short row_stride = 72;
    short win_h;
    short win_left;
    short win_top;
    Rect win_rect;
    Boolean done = false;

    ui->width = (short)(scr_w - 24);
    if (ui->width > 540) ui->width = 540;
    if (ui->width < 460) ui->width = 460;

    ui->footer = (short)(list_top + kGroupCount * row_stride + 34);
    win_h = (short)(ui->footer + 38);
    win_left = (short)(scr.left + (scr_w - ui->width) / 2);
    win_top = (short)(scr.top + 24 + (scr_h - 24 - win_h) / 2);
    if (win_top < scr.top + 40) win_top = (short)(scr.top + 40);

    SetRect(&win_rect, win_left, win_top, (short)(win_left + ui->width), (short)(win_top + win_h));
    ui->window = NewCWindow(NULL, &win_rect, (ConstStr255Param)"\pSystem Preset", false,
                            movableDBoxProc, (WindowPtr)-1L, true, 0);
    if (ui->window == NULL) return false;

    ui->is_active = true;
    SetPort(ui->window);
    SetThemeWindowBackground(ui->window, kThemeBrushDialogBackgroundActive, false);
    if (CreateRootControl(ui->window, &ui->root) != noErr) {
        ui->root = NULL;
    }

    for (int g = 0; g < kGroupCount; ++g) {
        Str255 title_p;
        short top = (short)(list_top + g * row_stride);
        gt_cstr_to_pstr(ui->groups[g].title, title_p);
        ui->group_cb[g] = make_control(ui->window, margin, top,
                                       (short)(ui->width - 2 * margin), 18,
                                       title_p, checkBoxProc);
        if (ui->group_cb[g] == NULL) goto unavailable;
    }

    ui->restore_btn = make_control(ui->window, margin, ui->footer, 136, 22,
                                   (ConstStr255Param)"\pRestore Snapshot", pushButProc);
    ui->quit_btn = make_control(ui->window, (short)(ui->width - 212), ui->footer, 76, 22,
                                (ConstStr255Param)"\pQuit", pushButProc);
    ui->apply_btn = make_control(ui->window, (short)(ui->width - 124), ui->footer, 106, 22,
                                 (ConstStr255Param)"\pApply Preset", pushButProc);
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
                    run_apply_preset(ui);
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
                    run_apply_preset(ui);
                    refresh_window(ui);
                } else if (ctrl == ui->restore_btn) {
                    run_restore_snapshot(ui);
                    refresh_window(ui);
                } else {
                    for (int g = 0; g < kGroupCount; ++g) {
                        if (ctrl == ui->group_cb[g] && ui->groups[g].enabled) {
                            ui->groups[g].checked = !ui->groups[g].checked;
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
    PresetUI ui;
    AEEventHandlerUPP quit_handler;

    memset(&ui, 0, sizeof ui);
    gt_init_toolbox();
    RegisterAppearanceClient();

    /* Finder's Restart and Shut Down send a standard Quit Apple event. */
    quit_handler = NewAEEventHandlerUPP(handle_quit_ae);
    if (quit_handler != NULL) {
        AEInstallEventHandler(kCoreEventClass, kAEQuitApplication, quit_handler, 0, false);
    }

    init_groups(&ui);
    scan_system_state(&ui, true);

    if (!ui.folders.ext_active.valid && !ui.folders.cdev_active.valid) {
        gt_alert(kAlertStopAlert,
                 (ConstStringPtr)"\pCould not locate the System Folder's Extensions or Control Panels.",
                 (ConstStringPtr)"\pRun System Preset on a Mac OS 9 startup volume.");
    } else if (!run_dialog(&ui)) {
        gt_alert(kAlertStopAlert,
                 (ConstStringPtr)"\pCould not open the System Preset window.",
                 NULL);
    }

    if (quit_handler != NULL) {
        AERemoveEventHandler(kCoreEventClass, kAEQuitApplication, quit_handler, false);
        DisposeAEEventHandlerUPP(quit_handler);
    }
    return 0;
}
