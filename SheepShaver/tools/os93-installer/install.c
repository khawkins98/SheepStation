/* Standalone companion for the universal Mac OS 9.2.2 install CD. */
#include "guest_tools_common.h"
#include <stdio.h>

/* PowerPC Universal Interfaces declarations missing from Retro68 Multiverse.
 * HFS+ Unicode calls preserve the full Read Me name beyond HFS's 31 bytes. */
typedef struct { UInt8 hidden[80]; } FSRef;
extern pascal OSErr FSpMakeFSRef(const FSSpec *, FSRef *);
extern pascal OSErr FSMakeFSRefUnicode(const FSRef *, UInt32, const UInt16 *, UInt32, FSRef *);
extern pascal OSErr FSRenameUnicode(const FSRef *, UInt32, const UInt16 *, UInt32, FSRef *);
extern pascal OSErr FSDeleteObject(const FSRef *);
extern pascal OSErr FSGetCatalogInfo(const FSRef *, UInt32, void *, void *, FSSpec *, FSRef *);
extern pascal Boolean IsDriveSelectable(UInt16);
extern pascal OSErr SetSelectedStartupDevice(UInt16);
extern pascal OSErr GetSelectedStartupDevice(UInt16 *);

typedef struct {
    ConstStr255Param source, folder;
    const char *name;
    OSType type, creator;
} Payload;

static const Payload files[] = {
    {"\pStartupScreen", "\pSystem Folder", "StartupScreen", 'PICT', 'ttxt'},
    {"\pRead Me (OS 9.3 Beta 1)", "\pApplications (Mac OS 9)",
     "SheepStation OS 9.3 Beta 1 Read Me", 'TEXT', 'ttxt'},
    {"\pAbout SheepStation OS 9.3", "\p:System Folder:Apple Menu Items",
     "About SheepStation OS 9.3", 'TEXT', 'ttxt'},
    {"\p:Desktop Pictures:SheepStation 9.3", "\p:System Folder:Appearance:Desktop Pictures",
     "SheepStation 9.3", 'JPEG', 'apcp'},
    {"\p:Desktop Pictures:SheepStation 9.3 Classic", "\p:System Folder:Appearance:Desktop Pictures",
     "SheepStation 9.3 Classic", 'JPEG', 'apcp'},
    {"\p:Applications:SheepBatchImage", "\pApplications (Mac OS 9)", "SheepBatchImage", 'APPL', 'SbI1'}
};
enum { kFiles = sizeof files / sizeof files[0], kRoot = 2 };

typedef struct {
    short volume;
    UInt16 drive;
    Str255 name;
    long system;
} Target;

static Boolean valid_system(const Target *t)
{
    FSSpec system, file;
    if (FSMakeFSSpec(t->volume, kRoot, "\p:System Folder:System", &system) ||
        system.parID != t->system ||
        FSMakeFSSpec(t->volume, t->system, "\pFinder", &file) ||
        FSMakeFSSpec(t->volume, t->system, "\pMac OS ROM", &file)) return false;

    /* Only the target's resource file can establish its version. The CD has
     * its own System file and a GetResource search could find that instead. */
    short old = CurResFile();
    short ref = FSpOpenResFile(&system, fsRdPerm);
    if (ref == -1) return false;
    Handle vers = Get1Resource('vers', 1);
    Boolean ok = vers && GetHandleSize(vers) >= 2 && (*vers)[0] == 9 && (*vers)[1] == 0x22;
    CloseResFile(ref);
    UseResFile(old);
    return ok;
}

static Boolean find_target(short source, Target *t)
{
    short boot;
    long sys;
    if (FindFolder(-32768, kSystemFolderType, false, &boot, &sys) || source == boot) return false;
    Boolean cd = false, companion = false;
    for (short i = 1; i < 128; ++i) {
        Str255 name;
        HParamBlockRec pb = {0};
        pb.volumeParam.ioVolIndex = i;
        pb.volumeParam.ioNamePtr = name;
        OSErr err = PBHGetVInfoSync(&pb);
        if (err == nsvErr) return cd && companion && t->volume && valid_system(t);
        if (err) return false;
        if (gt_is_ejected(&pb)) continue;
        short vol = pb.volumeParam.ioVRefNum;
        Boolean locked = (pb.volumeParam.ioVAtrb & 0x8080) != 0;
        if (vol == boot) {
            cd = locked && EqualString(name, "\pMac OS 9.2.2", true, true);
        } else if (vol == source) {
            companion = locked && EqualString(name, "\pSheepStation 9.3", true, true);
        } else if (!locked) {
            /* The proof has exactly one writable ATA target. Never guess
             * between destinations or write to the running System Folder. */
            if (t->volume || pb.volumeParam.ioVDrvInfo != 8) return false;
            t->volume = vol;
            t->drive = pb.volumeParam.ioVDrvInfo;
            t->system = pb.volumeParam.ioVFndrInfo[0];
            memcpy(t->name, name, name[0] + 1);
        }
    }
    return false;
}

extern Boolean stock_desktop(short volume, long system);
extern OSErr install_desktop(short volume, long system);

static Boolean choose_install(const Target *t, int *count, Boolean *wallpaper)
{
    ParamText(t->name, NULL, NULL, NULL);
    DialogPtr dialog = GetNewDialog(128, NULL, (WindowPtr)-1);
    if (!dialog) return false;
    short kind, hit;
    Handle item;
    Rect rect;
    GetDialogItem(dialog, 3, &kind, &item, &rect);
    ControlHandle box = (ControlHandle)item;
    SetControlValue(box, 1);
    GetDialogItem(dialog, 6, &kind, &item, &rect);
    ControlHandle picture = (ControlHandle)item;
    Boolean eligible = stock_desktop(t->volume, t->system);
    SetControlValue(picture, eligible);
    if (!eligible) HiliteControl(picture, 255);
    SetDialogDefaultItem(dialog, 1);
    SetDialogCancelItem(dialog, 2);
    do {
        ModalDialog(NULL, &hit);
        if (hit == 3) SetControlValue(box, !GetControlValue(box));
        if (hit == 6 && eligible) SetControlValue(picture, !GetControlValue(picture));
    } while (hit != 1 && hit != 2);
    *count = GetControlValue(box) ? kFiles : kFiles - 1;
    *wallpaper = eligible && GetControlValue(picture);
    DisposeDialog(dialog);
    return hit == 1;
}

typedef struct {
    FSSpec from, temp;
    FSRef own;
    UInt16 name[64];
    UInt32 length;
    Boolean adopted, staged;
} Copy;

/* Compare lengths as well as bytes, including empty resource forks. Never adopt
 * a prefix match or infer ownership from a SheepStation filename. */
static OSErr equal_fork(FSSpec *a, FSSpec *b, Boolean resource)
{
    short in, out;
    long left, other;
    char x[4096], y[4096];
    OSErr err = resource ? FSpOpenRF(a, fsRdPerm, &in) : FSpOpenDF(a, fsRdPerm, &in);
    if (err) return err;
    err = resource ? FSpOpenRF(b, fsRdPerm, &out) : FSpOpenDF(b, fsRdPerm, &out);
    if (err) { FSClose(in); return err; }
    err = GetEOF(in, &left);
    if (!err) err = GetEOF(out, &other);
    if (!err && left != other) err = dupFNErr;
    while (!err && left) {
        long n = left < (long)sizeof x ? left : (long)sizeof x, actual = n;
        err = FSRead(in, &actual, x);
        if (!err && actual != n) err = ioErr;
        actual = n;
        if (!err) err = FSRead(out, &actual, y);
        if (!err && (actual != n || memcmp(x, y, n))) err = dupFNErr;
        left -= n;
    }
    OSErr close = FSClose(out);
    if (!err) err = close;
    close = FSClose(in);
    return err ? err : close;
}

static OSErr prepare(short source, short target, int index, Copy *copy)
{
    const Payload *f = &files[index];
    FSSpec dir;
    FInfo info;
    OSErr err = FSMakeFSSpec(source, kRoot, f->source, &copy->from);
    if (!err) err = FSpGetFInfo(&copy->from, &info);
    if (err) return err;
    if (info.fdType != f->type || info.fdCreator != f->creator || (info.fdFlags & 0x8000))
        return paramErr;
    err = FSMakeFSSpec(target, kRoot, f->folder, &dir);
    FSRef parent, existing;
    if (!err) err = FSpMakeFSRef(&dir, &parent);
    if (err) return err;
    copy->length = strlen(f->name);
    if (copy->length > sizeof copy->name / sizeof copy->name[0]) return paramErr;
    for (UInt32 j = 0; j < copy->length; ++j) copy->name[j] = f->name[j];
    err = FSMakeFSRefUnicode(&parent, copy->length, copy->name, 0, &existing);
    if (!err) {
        FSSpec final;
        err = FSGetCatalogInfo(&existing, 0, NULL, NULL, &final, NULL);
        if (!err) err = FSpGetFInfo(&final, &info);
        if (!err && (info.fdType != f->type || info.fdCreator != f->creator ||
                     (info.fdFlags & 0x8000))) err = dupFNErr;
        if (!err) err = equal_fork(&copy->from, &final, false);
        if (!err) err = equal_fork(&copy->from, &final, true);
        if (!err) copy->adopted = true;
        return err;
    }
    if (err != fnfErr) return err;
    CInfoPBRec pb = {0};
    pb.dirInfo.ioVRefNum = target;
    pb.dirInfo.ioDrDirID = dir.parID;
    pb.dirInfo.ioNamePtr = dir.name;
    err = PBGetCatInfoSync(&pb);
    if (err) return err;
    if (!(pb.dirInfo.ioFlAttrib & 0x10)) return dirNFErr;
    copy->temp.vRefNum = target;
    copy->temp.parID = pb.dirInfo.ioDrDirID;
    return noErr;
}

/* Called only after every read-only preflight succeeds. Existing staging names
 * are never reused; only a newly created object's FSRef authorizes cleanup. */
static OSErr create_stage(Copy *copy, int index, OSType creator, OSType type)
{
    OSErr err = dupFNErr;
    for (unsigned n = 0; n < 10000; ++n) {
        char name[32];
        snprintf(name, sizeof name, "SS93 stage %d %u", index, n);
        copy->temp.name[0] = strlen(name);
        memcpy(copy->temp.name + 1, name, strlen(name));
        err = FSpCreate(&copy->temp, creator, type, smSystemScript);
        if (!err) break;
        if (err != dupFNErr) return err;
    }
    if (err) return err;
    err = FSpMakeFSRef(&copy->temp, &copy->own);
    if (err) { FSpDelete(&copy->temp); return err; }
    copy->staged = true;
    FInfo info;
    err = FSpGetFInfo(&copy->temp, &info);
    if (!err) { info.fdFlags |= 0x4000; err = FSpSetFInfo(&copy->temp, &info); }
    return err;
}

static OSErr publish(Copy *copy)
{
    FInfo info;
    OSErr err = FSpGetFInfo(&copy->temp, &info);
    if (!err) { info.fdFlags &= ~0x4000; err = FSpSetFInfo(&copy->temp, &info); }
    FSRef final;
    if (!err) err = FSRenameUnicode(&copy->own, copy->length, copy->name, 0, &final);
    if (!err) { copy->own = final; copy->staged = false; }
    return err;
}

static const char *marker_text(Boolean app) { return app ? "SS93-v1 app=1" : "SS93-v1 app=0"; }

/* The marker records the selected app, not wallpaper or startup success. It is
 * never updated in place, and unknown contents or another selection conflict. */
static OSErr check_marker(FSSpec *file, Boolean app)
{
    FInfo info;
    OSErr err = FSpGetFInfo(file, &info);
    if (!err && (info.fdType != 'TEXT' || info.fdCreator != 'SS93' ||
                 (info.fdFlags & 0x8000))) err = dupFNErr;
    for (int resource = 0; resource < 2 && !err; ++resource) {
        short ref;
        err = resource ? FSpOpenRF(file, fsRdPerm, &ref) : FSpOpenDF(file, fsRdPerm, &ref);
        if (err) break;
        long length;
        err = GetEOF(ref, &length);
        long expected = resource ? 0 : strlen(marker_text(app));
        if (!err && length != expected) err = dupFNErr;
        if (!err && !resource) {
            char data[32];
            long actual = expected;
            err = FSRead(ref, &actual, data);
            if (!err && (actual != expected || memcmp(data, marker_text(app), expected))) err = dupFNErr;
        }
        OSErr close = FSClose(ref);
        if (!err) err = close;
    }
    return err;
}

static OSErr prepare_marker(Target *target, Boolean app, Copy *copy)
{
    FSSpec final;
    OSErr err = FSMakeFSSpec(target->volume, target->system,
                            "\p:Preferences:SheepStation 9.3 Install", &final);
    if (!err) {
        err = check_marker(&final, app);
        if (!err) copy->adopted = true;
        return err;
    }
    if (err != fnfErr) return err;
    copy->temp = final;
    copy->length = final.name[0];
    for (UInt32 i = 0; i < copy->length; ++i) copy->name[i] = final.name[i + 1];
    return noErr;
}

static OSErr write_marker(Copy *copy, Boolean app)
{
    OSErr err = create_stage(copy, kFiles, 'SS93', 'TEXT');
    short ref;
    if (!err) {
        err = FSpOpenDF(&copy->temp, fsRdWrPerm, &ref);
        if (!err) {
            long length = strlen(marker_text(app)), actual = length;
            err = FSWrite(ref, &actual, marker_text(app));
            if (!err && actual != length) err = ioErr;
            OSErr close = FSClose(ref);
            if (!err) err = close;
        }
    }
    if (!err) err = check_marker(&copy->temp, app);
    if (!err) err = FlushVol(NULL, copy->temp.vRefNum);
    if (!err) err = publish(copy);
    if (!err) err = FlushVol(NULL, copy->temp.vRefNum);
    return err;
}

static OSErr copy_fork(Copy *copy, Boolean resource)
{
    static char buffer[16384], check[16384];
    short in, out;
    long size;
    OSErr err = resource ? FSpOpenRF(&copy->from, fsRdPerm, &in)
                         : FSpOpenDF(&copy->from, fsRdPerm, &in);
    if (err) return err;
    err = GetEOF(in, &size);
    if (!err && size) {
        err = resource ? FSpOpenRF(&copy->temp, fsRdWrPerm, &out)
                       : FSpOpenDF(&copy->temp, fsRdWrPerm, &out);
        if (!err) {
            for (int pass = 0; pass <= 1 && !err; ++pass) {
                if (pass) {
                    err = SetFPos(in, fsFromStart, 0);
                    if (!err) err = SetFPos(out, fsFromStart, 0);
                }
                for (long left = size; left > 0 && !err;) {
                    long n = left < (long)sizeof buffer ? left : (long)sizeof buffer;
                    long actual = n;
                    err = FSRead(in, &actual, buffer);
                    if (!err && actual != n) err = eofErr;
                    if (!err) err = pass ? FSRead(out, &actual, check) : FSWrite(out, &actual, buffer);
                    if (!err && (actual != n || (pass && memcmp(buffer, check, n)))) err = ioErr;
                    left -= n;
                }
            }
            OSErr close = FSClose(out);
            if (!err) err = close;
        }
    }
    OSErr close = FSClose(in);
    return err ? err : close;
}

static void request_finder_restart(void)
{
    OSType finder = 'MACS';
    AEAddressDesc target = {typeNull, NULL};
    AppleEvent event = {typeNull, NULL}, reply = {typeNull, NULL};
    OSErr err = AECreateDesc(typeApplSignature, &finder, sizeof finder, &target);
    if (!err) err = AECreateAppleEvent('FNDR', 'rest', &target, kAutoGenerateReturnID,
                                      kAnyTransactionID, &event);
    if (!err) err = AESend(&event, &reply, kAENoReply, kAENormalPriority, kAEDefaultTimeout, NULL, NULL);
    AEDisposeDesc(&reply);
    AEDisposeDesc(&event);
    AEDisposeDesc(&target);
    if (err) gt_alert(kAlertCautionAlert, "\pCould not ask Finder to restart.",
                      "\pChoose Restart from the Finder's Special menu when ready.");
}

int main(void)
{
    gt_init_toolbox();
    FSSpec disc;
    Target t = {0};
    if (!gt_host_present() || gt_document_beside_me("\pStartupScreen", &disc) ||
        !find_target(disc.vRefNum, &t)) {
        gt_alert(kAlertStopAlert, "\pNo eligible Mac OS 9.2.2 installation found.",
                "\pStart from the universal Mac OS 9.2.2 CD in SheepStation. Finish Mac OS Install on a single hard disk, then open this installer from the 9.3 disc.");
        return 0;
    }
    int count;
    Boolean wallpaper;
    if (!choose_install(&t, &count, &wallpaper)) return 0;
    Copy copies[kFiles] = {0};
    Copy marker = {0};
    Boolean wrote = false;
    Boolean app = count == kFiles;
    OSErr err = prepare_marker(&t, app, &marker);
    const char *name = "System Folder:Preferences:SheepStation 9.3 Install";
    const char *action = "check";
    for (int i = 0; i < count && !err; ++i) {
        name = files[i].name;
        err = prepare(disc.vRefNum, t.volume, i, &copies[i]);
    }

    /* Publish only after both forks of every selection have been read back.
     * An FSRef follows the exact file we created, even across a rename. */
    if (!err) action = "copy";
    for (int i = 0; i < count && !err; ++i) {
        Copy *c = &copies[i];
        name = files[i].name;
        if (c->adopted) continue;
        err = create_stage(c, i, files[i].creator, files[i].type);
        if (!err || c->staged) wrote = true;
        if (err) break;
        err = copy_fork(c, false);
        if (!err) err = copy_fork(c, true);
    }
    if (!err) err = FlushVol(NULL, t.volume);
    if (!err) action = "rename";
    for (int step = 0; step < count && !err; ++step) {
        /* About is the default-package completion marker: publish it last,
         * after the optional app, and durably order each publication. */
        int i = step == count - 1 ? 2 : (step >= 2 ? step + 1 : step);
        Copy *c = &copies[i];
        if (c->adopted) continue;
        name = files[i].name;
        err = publish(c);
        if (!err) err = FlushVol(NULL, t.volume);
    }
    if (!err) err = FlushVol(NULL, t.volume);
    if (!err && !marker.adopted) {
        action = "record completion for";
        name = "System Folder:Preferences:SheepStation 9.3 Install";
        wrote = true;
        err = write_marker(&marker, app);
    }
    if (err) {
        Boolean clean = true;
        for (int i = 0; i < count; ++i)
            if (copies[i].staged && FSDeleteObject(&copies[i].own)) clean = false;
        if (marker.staged && FSDeleteObject(&marker.own)) clean = false;
        if (wrote && FlushVol(NULL, t.volume)) clean = false;
        char text[256];
        Str255 message;
        snprintf(text, sizeof text, "Could not %s %.65s (error %d). Nothing replaced. "
                 "Back up and move conflicts aside, or choose the original app option, then retry. %s",
                 action, name, err, clean ? "Staging cleaned up." : "Check disk: staging cleanup failed.");
        gt_cstr_to_pstr(text, message);
        gt_alert(kAlertStopAlert, "\pInstallation stopped.", message);
        return 0;
    }
    if (wallpaper && (install_desktop(t.volume, t.system) || FlushVol(NULL, t.volume)))
        gt_alert(kAlertCautionAlert, "\pCould not set the desktop picture.",
                 "\pThe pictures are installed. Select one in the Appearance control panel.");
    UInt16 readback = 0;
    if (!IsDriveSelectable(t.drive) || SetSelectedStartupDevice(t.drive) ||
        GetSelectedStartupDevice(&readback) || readback != t.drive) {
        gt_alert(kAlertCautionAlert, "\pSheepStation OS 9.3 is installed.",
                 "\pChoose the hard disk in the Startup Disk control panel before restarting.");
    } else if (gt_confirm("\pSheepStation OS 9.3 is installed.",
                          "\pYour hard disk is selected for startup. Leave both discs in place until the desktop appears.",
                          "\pRestart", "\pLater")) request_finder_restart();
    return 0;
}
