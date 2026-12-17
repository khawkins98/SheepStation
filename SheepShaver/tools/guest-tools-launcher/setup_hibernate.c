/*
 * "Setup Hibernate": SheepStation Guest Tools installer for "SheepStation Hibernate".
 *
 * 1. Verifies the running SheepShaver emulator supports the NewWorld F-line
 *    Hibernate door (0xFE7F, D0='NSHB', D1=0 -> 'NSOK').
 * 2. Copies the sibling "SheepStation Hibernate" System Extension ('INIT'/'NSGT')
 *    into System Folder:Extensions (data fork + resource fork + Finder info).
 * 3. Prompts the user to restart Mac OS 9 so Special -> Hibernate appears in Finder.
 */
#include "guest_tools_common.h"
#include "restart_request.h"

#include <stdio.h>

enum {
    kShOnSystemDisk = -32768,
    kShDontCreateFolder = false,
    kShCreateFolder = true,
    kHibernateMagic = 0x4E534842UL,   /* 'NSHB' */
    kHibernateReplyOk = 0x4E534F4BUL, /* 'NSOK' */
    kProcInfoProbe = kPascalStackBased | (kFourByteCode << kCallingConventionWidth)
};

/*
 * 68k routine (pascal LONGINT probe(void)):
 *   move.l #'NSHB', d0  (0x203C, 0x4E53, 0x4842)
 *   moveq  #0, d1       (0x7200)
 *   dc.w   0xFE7F       (0xFE7F)
 *   move.l d0, 4(sp)    (0x2F40, 0x0004)
 *   rts                 (0x4E75)
 */
static const UInt16 kHibernateProbe68k[] = {
    0x203C, 0x4E53, 0x4842,
    0x7200,
    0xFE7F,
    0x2F40, 0x0004,
    0x4E75
};

static Boolean emulator_supports_hibernate(void)
{
    UniversalProcPtr upp;
    LONGINT reply = 0;

    if (!gt_host_present()) {
        return false;
    }
    upp = NewRoutineDescriptor((ProcPtr)kHibernateProbe68k,
                               (ProcInfoType)kProcInfoProbe,
                               kM68kISA);
    if (upp == NULL) {
        return false;
    }
    reply = CallUniversalProc(upp, (ProcInfoType)kProcInfoProbe);
    DisposeRoutineDescriptor(upp);
    return (UInt32)reply == kHibernateReplyOk;
}

static OSErr copy_fork_bytes(short src_ref, short dst_ref)
{
    OSErr err;
    long eof = 0;
    long rem;
    char buf[4096];

    err = GetEOF(src_ref, &eof);
    if (err != noErr) return err;
    err = SetEOF(dst_ref, 0);
    if (err != noErr) return err;

    rem = eof;
    while (rem > 0) {
        long chunk = rem > (long)sizeof(buf) ? (long)sizeof(buf) : rem;
        OSErr rerr = FSRead(src_ref, &chunk, buf);
        if (rerr != noErr && rerr != eofErr) {
            return rerr;
        }
        if (chunk > 0) {
            err = FSWrite(dst_ref, &chunk, buf);
            if (err != noErr) return err;
            rem -= chunk;
        }
        if (rerr == eofErr || chunk == 0) {
            if (rem > 0) return eofErr;
            break;
        }
    }
    return noErr;
}

static OSErr copy_extension_forks(FSSpec *src, FSSpec *dst)
{
    OSErr err;
    short src_df = 0;
    short dst_df = 0;
    short src_rf = 0;
    short dst_rf = 0;
    FInfo fndr_info;

    err = FSpDelete(dst);
    if (err != noErr && err != fnfErr) {
        return err;
    }
    err = FSpCreate(dst, 'NSGT', 'INIT', smSystemScript);
    if (err != noErr) {
        return err;
    }

    err = FSpOpenDF(src, fsRdPerm, &src_df);
    if (err == noErr) {
        err = FSpOpenDF(dst, fsWrPerm, &dst_df);
        if (err == noErr) {
            err = copy_fork_bytes(src_df, dst_df);
            FSClose(dst_df);
        }
        FSClose(src_df);
    }
    if (err != noErr) {
        (void)FSpDelete(dst);
        return err;
    }

    err = FSpOpenRF(src, fsRdPerm, &src_rf);
    if (err == noErr) {
        err = FSpOpenRF(dst, fsWrPerm, &dst_rf);
        if (err == noErr) {
            err = copy_fork_bytes(src_rf, dst_rf);
            FSClose(dst_rf);
        }
        FSClose(src_rf);
    }
    if (err != noErr) {
        (void)FSpDelete(dst);
        return err;
    }

    memset(&fndr_info, 0, sizeof fndr_info);
    if (FSpGetFInfo(dst, &fndr_info) == noErr) {
        fndr_info.fdType = 'INIT';
        fndr_info.fdCreator = 'NSGT';
        (void)FSpSetFInfo(dst, &fndr_info);
    }
    return noErr;
}

static int run_extension(void)
{
    ProcessSerialNumber self_psn = {0, kCurrentProcess};
    ProcessInfoRec info;
    FSSpec app_spec;
    FSSpec src_ext;
    FSSpec dst_ext;
    short ext_vref = 0;
    long ext_dir = 0;
    Boolean existed = false;
    FInfo existing_info;
    OSErr err;

    gt_init_toolbox();

    if (!emulator_supports_hibernate()) {
        gt_alert(kAlertStopAlert,
                 "\pHibernate extension is not supported here.",
                 "\pThis Mac configuration does not expose the SheepStation Hibernate service.");
        return 1;
    }

    memset(&info, 0, sizeof info);
    info.processInfoLength = sizeof info;
    info.processAppSpec = &app_spec;
    if (GetProcessInformation(&self_psn, &info) != noErr ||
        FSMakeFSSpec(app_spec.vRefNum, app_spec.parID,
                     (ConstStr255Param)"\pSheepStation Hibernate", &src_ext) != noErr) {
        gt_alert(kAlertStopAlert,
                 "\pCould not find \"SheepStation Hibernate\" beside this installer.",
                 "\pKeep \"SheepStation Hibernate\" in the Hibernate folder alongside Setup Hibernate.");
        return 1;
    }

    err = FindFolder(kShOnSystemDisk, kExtensionFolderType, kShCreateFolder, &ext_vref, &ext_dir);
    if (err != noErr) {
        char expl[180];
        Str255 expl_p;
        snprintf(expl, sizeof expl, "FindFolder returned error %d while locating Extensions.", (int)err);
        gt_cstr_to_pstr(expl, expl_p);
        gt_alert(kAlertStopAlert, "\pCould not locate System Folder:Extensions.", expl_p);
        return 1;
    }

    err = FSMakeFSSpec(ext_vref, ext_dir, (ConstStr255Param)"\pSheepStation Hibernate", &dst_ext);
    existed = (err == noErr && FSpGetFInfo(&dst_ext, &existing_info) == noErr);

    if (existed) {
        AlertStdAlertParamRec p;
        SInt16 hit = 0;
        memset(&p, 0, sizeof p);
        p.movable = true;
        p.defaultText = (ConstStringPtr)"\pUpdate";
        p.cancelText = (ConstStringPtr)"\pCancel";
        p.otherText = (ConstStringPtr)"\pRemove";
        p.defaultButton = kAlertStdAlertOKButton;
        p.cancelButton = kAlertStdAlertCancelButton;
        p.position = kWindowDefaultPosition;
        if (StandardAlert(
                kAlertNoteAlert,
                (ConstStr255Param)"\p\"SheepStation Hibernate\" is already installed.",
                (ConstStr255Param)"\pYou can update the extension in System Folder:Extensions or remove it.",
                &p, &hit) != noErr) {
            return 1;
        }
        if (hit == kAlertStdAlertCancelButton) {
            gt_notify_launcher('xCan');
            return 0;
        }
        if (hit == kAlertStdAlertOtherButton) {
            err = FSpDelete(&dst_ext);
            if (err != noErr) {
                char expl[180];
                Str255 expl_p;
                snprintf(expl, sizeof expl, "Could not remove extension (error %d).", (int)err);
                gt_cstr_to_pstr(expl, expl_p);
                gt_alert(kAlertStopAlert, "\pCould not remove \"SheepStation Hibernate\".", expl_p);
                return 1;
            }
            if (gt_extension_changed('xRem')) return 0;
            gt_alert(kAlertNoteAlert,
                     "\p\"SheepStation Hibernate\" removed.",
                     "\pRestart this Mac so Finder loads without the extension.");
            return 0;
        }
    }

    err = copy_extension_forks(&src_ext, &dst_ext);
    if (err != noErr) {
        char expl[180];
        Str255 expl_p;
        snprintf(expl, sizeof expl, "Copying \"SheepStation Hibernate\" failed (error %d).", (int)err);
        gt_cstr_to_pstr(expl, expl_p);
        gt_alert(kAlertStopAlert, "\pCould not install \"SheepStation Hibernate\".", expl_p);
        return 1;
    }

    if (gt_extension_changed('xIns')) return 0;
    gt_alert(kAlertNoteAlert,
             "\p\"SheepStation Hibernate\" installed.",
             "\pRestart this Mac once to add \"Hibernate\" to Finder's Special menu.");
    return 0;
}

int main(void)
{
    int result = run_extension();
    if (result) gt_notify_launcher('xErr');
    return result;
}
