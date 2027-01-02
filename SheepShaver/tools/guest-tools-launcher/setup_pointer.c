/*
 * "Setup Pointer": SheepStation Guest Tools installer for "SheepStation Pointer".
 *
 * Clean-room Phase 2 Guest Tools CursorDeviceMoveTo installer.
 * Behavioral/contract inspiration (Tier 2, zero code copied): Ptolemy v1.0-gold
 * (dadanobel/ptolemy, commit 0f2112f4686204bd01d5a381d0adaee706b013ab,
 * GPL-2.0-or-later):
 *   - guest/tools-classic/agent.c (agent_pointer, agent_init, L777-816):
 *     CursorDeviceMoveTo direct pointer integration requiring SheepStation's
 *     OP_DEBUG_STR (0xfe67) "[SHEEPSTATION-POINTER]" bridge.
 *
 * 1. Verifies the running SheepShaver emulator exposes "[SHEEPSTATION-POINTER]"
 *    on 0xFE67 (D3 == 'PTR1').
 * 2. Stages and swaps "SheepStation Pointer" ('INIT'/'NSGT') atomically into
 *    System Folder:Extensions via extension_copy.h (Temporary Items + exchange).
 * 3. Reports explicit child outcome ('xIns'/'xRem'/'xCan'/'xErr') via
 *    restart_request.h and prompts for Restart when interactive.
 */
#include "guest_tools_common.h"
#include "restart_request.h"
#include "extension_copy.h"

#include <stdio.h>
#include <stdint.h>

enum {
    kShOnSystemDisk = -32768,
    kShDontCreateFolder = false,
    kShCreateFolder = true,
    kPointerAckMagic = 0x50545231UL, /* 'PTR1' */
    kPollProcInfo =
        kCStackBased |
        (kFourByteCode << 4) |
        (kFourByteCode << 6) |
        (kFourByteCode << 8)
};

_Static_assert(TARGET_CPU_PPC && sizeof(void *) == 4 && sizeof(UInt32) == 4,
               "Mixed Mode 68k stub requires PPC32 CFM");
_Static_assert(kPollProcInfo == 0x000003f1,
               "kCStackBased | 4B D0 result | 4B pstr | 4B out_regs");

static UInt16 kPointerProbe68k[] = {
    0x2f02,         /* move.l d2,-(sp) */
    0x2f03,         /* move.l d3,-(sp) */
    0x2f2f, 0x000c, /* move.l 12(sp),-(sp)  -> pstr */
    0x42a7,         /* clr.l  -(sp)         -> dummy return slot */
    0x7000,         /* moveq  #0,d0 */
    0x7200,         /* moveq  #0,d1 */
    0x7400,         /* moveq  #0,d2 */
    0x7600,         /* moveq  #0,d3 */
    0xfe67,         /* M68K_EMUL_OP_DEBUG_STR */
    0x508f,         /* addq.l #8,sp */
    0x226f, 0x0010, /* movea.l 16(sp),a1    -> out_regs */
    0x22c0,         /* move.l d0,(a1)+ */
    0x22c1,         /* move.l d1,(a1)+ */
    0x22c2,         /* move.l d2,(a1)+ */
    0x22c3,         /* move.l d3,(a1)+ */
    0x261f,         /* move.l (sp)+,d3 */
    0x241f,         /* move.l (sp)+,d2 */
    0x4e75          /* rts */
};

static Boolean emulator_supports_pointer(void)
{
    static const char kMsg[] = "[SHEEPSTATION-POINTER]";
    Str63 pstr;
    UInt32 out_regs[4];
    UniversalProcPtr upp;
    size_t i;

    if (!gt_host_present()) {
        return false;
    }
    pstr[0] = (unsigned char)(sizeof(kMsg) - 1u);
    for (i = 0; i < sizeof(kMsg) - 1u; i++) {
        pstr[1u + i] = (unsigned char)kMsg[i];
    }
    pstr[sizeof(kMsg)] = '\0';

    out_regs[0] = out_regs[1] = out_regs[2] = out_regs[3] = 0UL;
    upp = NewRoutineDescriptor((ProcPtr)kPointerProbe68k,
                               (ProcInfoType)kPollProcInfo,
                               kM68kISA);
    if (upp == NULL) {
        return false;
    }
    (void)CallUniversalProc(upp, (ProcInfoType)kPollProcInfo, pstr, out_regs);
    DisposeRoutineDescriptor(upp);
    return out_regs[3] == kPointerAckMagic;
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
                 "\pCannot install \"SheepStation Pointer\" while started from a locked disc. "
                 "Start up from your Mac OS 9.2.2 hard disk first.");
        return 1;
    }

    if (!emulator_supports_pointer()) {
        gt_alert(kAlertStopAlert,
                 "\pPointer extension is not supported here.",
                 "\pThis Mac configuration does not expose the SheepStation Pointer bridge.");
        return 1;
    }

    memset(&info, 0, sizeof info);
    info.processInfoLength = sizeof info;
    info.processAppSpec = &app_spec;
    if (GetProcessInformation(&self_psn, &info) != noErr ||
        FSMakeFSSpec(app_spec.vRefNum, app_spec.parID,
                     (ConstStr255Param)"\pSheepStation Pointer", &src_ext) != noErr) {
        gt_alert(kAlertStopAlert,
                 "\pCould not find \"SheepStation Pointer\" beside this installer.",
                 "\pKeep \"SheepStation Pointer\" in the Pointer folder alongside Setup Pointer.");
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

    err = FSMakeFSSpec(ext_vref, ext_dir, (ConstStr255Param)"\pSheepStation Pointer", &dst_ext);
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
                (ConstStr255Param)"\p\"SheepStation Pointer\" is already installed.",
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
                gt_alert(kAlertStopAlert, "\pCould not remove \"SheepStation Pointer\".", expl_p);
                return 1;
            }
            (void)FlushVol(NULL, dst_ext.vRefNum);
            if (gt_extension_changed('xRem')) return 0;
            gt_alert(kAlertNoteAlert,
                     "\p\"SheepStation Pointer\" removed.",
                     "\pRestart this Mac to return to standard USB pointer convergence.");
            return 0;
        }
    }

    err = copy_extension_forks(&src_ext, &dst_ext, existing_id);
    if (err != noErr) {
        char expl[180];
        Str255 expl_p;
        snprintf(expl, sizeof expl, "Copying \"SheepStation Pointer\" failed (error %d).", (int)err);
        gt_cstr_to_pstr(expl, expl_p);
        gt_alert(kAlertStopAlert, "\pCould not install \"SheepStation Pointer\".", expl_p);
        return 1;
    }
    (void)FlushVol(NULL, dst_ext.vRefNum);

    if (gt_extension_changed('xIns')) return 0;
    gt_alert(kAlertNoteAlert,
             "\p\"SheepStation Pointer\" installed.",
             "\pRestart this Mac once so CursorDeviceMoveTo direct pointer tracking starts automatically.");
    return 0;
}

int main(void)
{
    int result = run_extension();
    if (result) gt_notify_launcher('xErr');
    return result;
}
