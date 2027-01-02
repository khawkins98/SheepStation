/*
 * "Setup Agent": SheepStation Guest Tools installer/uninstaller for "SheepStation Agent".
 *
 * 1. Verifies the host exposes the SheepStation signature ('SHST'/'Baah') and
 *    checks whether "SheepStation Agent" is beside this installer.
 * 2. Atomically copies "SheepStation Agent" ('APPL'/'NSGA') into
 *    System Folder:Startup Items (temp file + FSpRename + FlushVol), or removes
 *    it (quitting any running 'NSGA' instance first).
 * 3. Launches "SheepStation Agent" immediately when installed (or reports
 *    'xIns'/'xRem'/'xCan'/'xErr' to Setup Guest Tools when run from the wizard).
 */
#include "guest_tools_common.h"
#include "restart_request.h"

#include <stdio.h>
#include <string.h>

enum {
    kShOnSystemDisk = -32768,
    kShDontCreateFolder = false,
    kShCreateFolder = true,
    kGaAgentCreator = 'NSGA',
    kGaLaunchDontSwitch = 0x0200,
    kGaQuitTimeoutTicks = 120L
};

static ConstStr255Param const kAgentAppName = "\pSheepStation Agent";
static ConstStr255Param const kAgentTmpName = "\pSheepStation Agent.tmp";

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

static OSErr install_agent_atomic(const FSSpec *src_in, FSSpec *out_dst)
{
    FSSpec src = *src_in;
    FSSpec tmp_spec, dst_spec;
    CInfoPBRec src_info, dst_info;
    short vref = 0;
    long dir_id = 0;
    OSErr err;

    err = FindFolder(kShOnSystemDisk, kStartupFolderType, kShCreateFolder, &vref, &dir_id);
    if (err != noErr) return err;

    err = FSMakeFSSpec(vref, dir_id, kAgentTmpName, &tmp_spec);
    if (err == noErr) (void)FSpDelete(&tmp_spec);
    else if (err != fnfErr) return err;

    memset(&src_info, 0, sizeof src_info);
    src_info.hFileInfo.ioVRefNum = src.vRefNum;
    src_info.hFileInfo.ioDirID = src.parID;
    src_info.hFileInfo.ioNamePtr = src.name;
    err = PBGetCatInfoSync(&src_info);
    if (err != noErr) return err;

    err = FSpCreate(&tmp_spec,
                    src_info.hFileInfo.ioFlFndrInfo.fdCreator,
                    src_info.hFileInfo.ioFlFndrInfo.fdType,
                    smSystemScript);
    if (err != noErr) return err;

    if (src_info.hFileInfo.ioFlLgLen != 0) {
        err = copy_fork(&src, &tmp_spec, false);
        if (err != noErr) {
            (void)FSpDelete(&tmp_spec);
            return err;
        }
    }
    if (src_info.hFileInfo.ioFlRLgLen != 0) {
        err = copy_fork(&src, &tmp_spec, true);
        if (err != noErr) {
            (void)FSpDelete(&tmp_spec);
            return err;
        }
    }

    memset(&dst_info, 0, sizeof dst_info);
    dst_info.hFileInfo.ioVRefNum = tmp_spec.vRefNum;
    dst_info.hFileInfo.ioDirID = tmp_spec.parID;
    dst_info.hFileInfo.ioNamePtr = tmp_spec.name;
    if (PBGetCatInfoSync(&dst_info) == noErr) {
        dst_info.hFileInfo.ioDirID = tmp_spec.parID;
        dst_info.hFileInfo.ioFlFndrInfo.fdType = src_info.hFileInfo.ioFlFndrInfo.fdType;
        dst_info.hFileInfo.ioFlFndrInfo.fdCreator = src_info.hFileInfo.ioFlFndrInfo.fdCreator;
        dst_info.hFileInfo.ioFlFndrInfo.fdFlags =
            (SInt16)((src_info.hFileInfo.ioFlFndrInfo.fdFlags & ~0x0100) | 0x0000);
        (void)PBSetCatInfoSync(&dst_info);
    }

    err = FSMakeFSSpec(vref, dir_id, kAgentAppName, &dst_spec);
    if (err == noErr) {
        err = FSpDelete(&dst_spec);
        if (err != noErr) {
            (void)FSpDelete(&tmp_spec);
            return err;
        }
    } else if (err != fnfErr) {
        (void)FSpDelete(&tmp_spec);
        return err;
    }

    err = FSpRename(&tmp_spec, kAgentAppName);
    if (err != noErr) {
        (void)FSpDelete(&tmp_spec);
        return err;
    }
    err = FlushVol(NULL, vref);
    if (out_dst != NULL) {
        (void)FSMakeFSSpec(vref, dir_id, kAgentAppName, out_dst);
    }
    return err;
}

static void quit_running_agent_if_present(void)
{
    ProcessSerialNumber psn;
    if (!gt_running_process(kGaAgentCreator, &psn)) return;
    AEAddressDesc target = {typeNull, NULL};
    AppleEvent ev = {typeNull, NULL}, rep = {typeNull, NULL};
    if (AECreateDesc(typeProcessSerialNumber, &psn, sizeof psn, &target) == noErr &&
        AECreateAppleEvent(kCoreEventClass, kAEQuitApplication, &target,
                           kAutoGenerateReturnID, kAnyTransactionID, &ev) == noErr) {
        (void)AESend(&ev, &rep, kAEWaitReply, kAENormalPriority,
                     kGaQuitTimeoutTicks, NULL, NULL);
    }
    AEDisposeDesc(&rep);
    AEDisposeDesc(&ev);
    AEDisposeDesc(&target);
    gt_yield_ticks(15);
}

static int run_setup_agent(void)
{
    ProcessSerialNumber self_psn = {0, kCurrentProcess};
    ProcessInfoRec info;
    FSSpec app_spec;
    FSSpec src_agent;
    FSSpec dst_agent;
    short startup_vref = 0;
    long startup_dir = 0;
    OSErr err;

    gt_init_toolbox();

    if (!gt_boot_volume_is_writable()) {
        gt_alert(kAlertStopAlert,
                 "\pStartup disk is read-only.",
                 "\pCannot install \"SheepStation Agent\" while started from a locked disc. "
                 "Start up from your Mac OS 9.2.2 hard disk first.");
        return 1;
    }

    if (!gt_host_present()) {
        gt_alert(kAlertStopAlert,
                 "\pSheepStation Agent is not supported here.",
                 "\pRun Setup Agent inside SheepStation.");
        return 1;
    }

    memset(&info, 0, sizeof info);
    info.processInfoLength = sizeof info;
    info.processAppSpec = &app_spec;
    if (GetProcessInformation(&self_psn, &info) != noErr ||
        FSMakeFSSpec(app_spec.vRefNum, app_spec.parID, kAgentAppName, &src_agent) != noErr) {
        gt_alert(kAlertStopAlert,
                 "\pCould not find \"SheepStation Agent\" beside this installer.",
                 "\pKeep \"SheepStation Agent\" in the SheepStation Agent folder alongside Setup Agent.");
        return 1;
    }

    err = FindFolder(kShOnSystemDisk, kStartupFolderType, kShCreateFolder,
                     &startup_vref, &startup_dir);
    if (err != noErr) {
        char expl[180];
        Str255 expl_p;
        snprintf(expl, sizeof expl, "FindFolder returned error %d while locating Startup Items.", (int)err);
        gt_cstr_to_pstr(expl, expl_p);
        gt_alert(kAlertStopAlert, "\pCould not locate System Folder:Startup Items.", expl_p);
        return 1;
    }

    err = FSMakeFSSpec(startup_vref, startup_dir, kAgentAppName, &dst_agent);
    if (err != fnfErr) {
        AlertStdAlertParamRec p;
        SInt16 hit = 0;
        if (err != noErr) {
            gt_alert(kAlertStopAlert, "\pCould not inspect Startup Items.",
                     "\pCheck System Folder:Startup Items. No files were changed.");
            return 1;
        }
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
                (ConstStr255Param)"\p\"SheepStation Agent\" is already installed.",
                (ConstStr255Param)"\pYou can update the copy in System Folder:Startup Items or remove it.",
                &p, &hit) != noErr) {
            return 1;
        }
        if (hit == kAlertStdAlertCancelButton) {
            gt_notify_launcher('xCan');
            return 0;
        }
        if (hit == kAlertStdAlertOtherButton) {
            quit_running_agent_if_present();
            err = FSpDelete(&dst_agent);
            if (err != noErr) {
                char expl[180];
                Str255 expl_p;
                snprintf(expl, sizeof expl, "Could not remove agent (error %d).", (int)err);
                gt_cstr_to_pstr(expl, expl_p);
                gt_alert(kAlertStopAlert, "\pCould not remove \"SheepStation Agent\".", expl_p);
                return 1;
            }
            (void)FlushVol(NULL, dst_agent.vRefNum);
            if (gt_notify_launcher('xRem')) return 0;
            gt_alert(kAlertNoteAlert,
                     "\p\"SheepStation Agent\" removed.",
                     "\pThe background automation agent was removed from Startup Items.");
            return 0;
        }
        quit_running_agent_if_present();
    }

    err = install_agent_atomic(&src_agent, &dst_agent);
    if (err != noErr) {
        char expl[180];
        Str255 expl_p;
        snprintf(expl, sizeof expl, "Copying \"SheepStation Agent\" failed (error %d).", (int)err);
        gt_cstr_to_pstr(expl, expl_p);
        gt_alert(kAlertStopAlert, "\pCould not install \"SheepStation Agent\".", expl_p);
        return 1;
    }

    /* Launch the installed background agent immediately so automation works without
     * waiting for the next restart (when the Mac was launched with automation armed). */
    {
        LaunchParamBlockRec lp;
        memset(&lp, 0, sizeof lp);
        lp.launchBlockID = extendedBlock;
        lp.launchEPBLength = extendedBlockLen;
        lp.launchControlFlags = launchContinue | launchNoFileFlags | kGaLaunchDontSwitch;
        lp.launchAppSpec = &dst_agent;
        (void)LaunchApplication(&lp);
    }

    if (gt_notify_launcher('xIns')) return 0;
    gt_alert(kAlertNoteAlert,
             "\p\"SheepStation Agent\" installed.",
             "\pInstalled in System Folder:Startup Items and started in the background.");
    return 0;
}

int main(void)
{
    int result = run_setup_agent();
    if (result) gt_notify_launcher('xErr');
    return result;
}
