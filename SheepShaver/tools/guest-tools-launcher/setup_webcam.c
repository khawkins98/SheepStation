/*
 * "Setup Webcam": SheepStation Guest Tools installer for "SheepStation Webcam".
 *
 * 1. Verifies the running SheepShaver emulator supports the NewWorld F-line
 *    Webcam door (0xFE7F, D0='NSCM', D1=0 -> 'NSOK').
 * 2. Copies the sibling "SheepStation Webcam" System Extension ('INIT'/'NSGT')
 *    into System Folder:Extensions (data fork + resource fork + Finder info).
 * 3. Prompts the user to restart Mac OS 9 so QuickTime apps see "SheepStation Camera".
 */
#include "guest_tools_common.h"
#include "restart_request.h"
#include "extension_copy.h"

#include <stdio.h>

enum {
    kShOnSystemDisk = -32768,
    kShDontCreateFolder = false,
    kShCreateFolder = true,
    kWebcamMagic = 0x4E53434DUL,     /* 'NSCM' */
    kWebcamReplyOk = 0x4E534F4BUL,   /* 'NSOK' */
    kProcInfoProbe = kPascalStackBased | (kFourByteCode << kCallingConventionWidth)
};

/*
 * 68k routine (pascal LONGINT probe(void)):
 *   move.l #'NSCM', d0  (0x203C, 0x4E53, 0x434D)
 *   moveq  #0, d1       (0x7200)
 *   dc.w   0xFE7F       (0xFE7F)
 *   move.l d0, 4(sp)    (0x2F40, 0x0004)
 *   rts                 (0x4E75)
 */
static const UInt16 kWebcamProbe68k[] = {
    0x203C, 0x4E53, 0x434D,
    0x7200,
    0xFE7F,
    0x2F40, 0x0004,
    0x4E75
};

static Boolean emulator_supports_webcam(void)
{
    UniversalProcPtr upp;
    LONGINT reply = 0;

    if (!gt_host_present()) {
        return false;
    }
    upp = NewRoutineDescriptor((ProcPtr)kWebcamProbe68k,
                               (ProcInfoType)kProcInfoProbe,
                               kM68kISA);
    if (upp == NULL) {
        return false;
    }
    reply = CallUniversalProc(upp, (ProcInfoType)kProcInfoProbe);
    DisposeRoutineDescriptor(upp);
    return (UInt32)reply == kWebcamReplyOk;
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
    long existing_id = 0;
    OSErr err;

    gt_init_toolbox();

    if (!gt_boot_volume_is_writable()) {
        gt_alert(kAlertStopAlert,
                 "\pStartup disk is read-only.",
                 "\pCannot install \"SheepStation Webcam\" while started from a locked disc. "
                 "Start up from your Mac OS 9.2.2 hard disk first.");
        return 1;
    }

    if (!emulator_supports_webcam()) {
        gt_alert(kAlertStopAlert,
                 "\pWebcam extension is not supported here.",
                 "\pThis Mac configuration does not expose the SheepStation Webcam bridge.");
        return 1;
    }

    memset(&info, 0, sizeof info);
    info.processInfoLength = sizeof info;
    info.processAppSpec = &app_spec;
    if (GetProcessInformation(&self_psn, &info) != noErr ||
        FSMakeFSSpec(app_spec.vRefNum, app_spec.parID,
                     (ConstStr255Param)"\pSheepStation Webcam", &src_ext) != noErr) {
        gt_alert(kAlertStopAlert,
                 "\pCould not find \"SheepStation Webcam\" beside this installer.",
                 "\pKeep \"SheepStation Webcam\" in the Webcam folder alongside Setup Webcam.");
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

    err = FSMakeFSSpec(ext_vref, ext_dir, (ConstStr255Param)"\pSheepStation Webcam", &dst_ext);
    if (err != fnfErr) {
        if (err || extension_id(&dst_ext, &existing_id) != noErr) {
            gt_alert(kAlertStopAlert, "\pCould not verify the extension.",
                     "\pCheck the item in System Folder:Extensions. No files were changed.");
            return 1;
        }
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
                (ConstStr255Param)"\p\"SheepStation Webcam\" is already installed.",
                (ConstStr255Param)"\pYou can update the extension in System Folder:Extensions or remove it.",
                &p, &hit) != noErr) {
            return 1;
        }
        if (hit == kAlertStdAlertCancelButton) {
            gt_notify_launcher('xCan');
            return 0;
        }
        if (hit == kAlertStdAlertOtherButton) {
            err = check_extension(&dst_ext, existing_id);
            if (!err) err = FSpDelete(&dst_ext);
            if (err != noErr) {
                char expl[180];
                Str255 expl_p;
                snprintf(expl, sizeof expl, "Could not remove extension (error %d).", (int)err);
                gt_cstr_to_pstr(expl, expl_p);
                gt_alert(kAlertStopAlert, "\pCould not remove \"SheepStation Webcam\".", expl_p);
                return 1;
            }
            if (gt_extension_changed('xRem')) return 0;
            gt_alert(kAlertNoteAlert,
                     "\p\"SheepStation Webcam\" removed.",
                     "\pRestart this Mac so QuickTime loads without the extension.");
            return 0;
        }
    }

    err = copy_extension_forks(&src_ext, &dst_ext, existing_id);
    if (err != noErr) {
        char expl[180];
        Str255 expl_p;
        snprintf(expl, sizeof expl, "Copying \"SheepStation Webcam\" failed (error %d).", (int)err);
        gt_cstr_to_pstr(expl, expl_p);
        gt_alert(kAlertStopAlert, "\pCould not install \"SheepStation Webcam\".", expl_p);
        return 1;
    }

    if (gt_extension_changed('xIns')) return 0;
    gt_alert(kAlertNoteAlert,
             "\p\"SheepStation Webcam\" installed.",
             "\pRestart this Mac once and enable Camera Input in SheepStation Mac Settings to use QuickTime video capture.");
    return 0;
}

int main(void)
{
    int result = run_extension();
    if (result) gt_notify_launcher('xErr');
    return result;
}
