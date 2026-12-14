#ifndef UC_SHORTCUT_H
#define UC_SHORTCUT_H
#include "../../../guest-tools-launcher/guest_tools_common.h"
#include <string.h>

// Reuse a running application so its session and any volume grant stay
// intact. Otherwise look beside this application, never by global name.
// Creator and type check Finder identity, not authenticity.
static void openShortcut(ConstStringPtr name, OSType creator)
{
    ProcessSerialNumber psn;
    OSErr err;
    if (gt_running_process(creator, &psn)) {
        err = SetFrontProcess(&psn);
    } else {
        FSSpec app;
        FInfo info;
        err = gt_document_beside_me(name, &app);
        if (!err) err = FSpGetFInfo(&app, &info);
        if (!err && (info.fdType != 'APPL' || info.fdCreator != creator))
            err = fnfErr;
        if (!err) {
            LaunchParamBlockRec lp;
            memset(&lp, 0, sizeof lp);
            lp.launchBlockID = extendedBlock;
            lp.launchEPBLength = extendedBlockLen;
            lp.launchControlFlags = launchContinue | launchNoFileFlags;
            lp.launchAppSpec = &app;
            err = LaunchApplication(&lp);
        }
    }
    if (err) gt_alert(kAlertNoteAlert, (ConstStringPtr)"\pCould not open this application.",
        (ConstStringPtr)"\pKeep the installed applications together in Linux Applications.");
}

static void openVolumeSharing(void)
{
    openShortcut((ConstStringPtr)"\pVolume Sharing", 'UcVs');
}
#endif
