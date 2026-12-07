/*
 * "Shared Folder Helper": SheepStation Guest Tools helper for the ExtFS "Unix" volume (#3769).
 *
 * Scans mounted volumes for SheepShaver's ExtFS "Unix" volume (non-zero ioVFSID, not the boot
 * volume). If absent, tells the user how to configure Shared Folders in SheepStation. If mounted,
 * offers to open it in the Finder or create a standard Finder alias ('fadr'/'MACS', kIsAlias,
 * 'alis' ID 0) on the Desktop or in Apple Menu Items, never overwriting an existing item without
 * explicit confirmation.
 */
#include "guest_tools_common.h"

enum {
    kOnSystemDisk = -32768,
    kDontCreateFolder = 0,
    fsRtDirID = 2,
    kIsAlias = 0x8000
};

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

static Boolean find_unix_volume(short *out_vref)
{
    short sys_vref = 0;
    long sys_dir = 0;
    short index;

    if (FindFolder(kOnSystemDisk, kSystemFolderType, kDontCreateFolder, &sys_vref, &sys_dir) != noErr) {
        sys_vref = 0;
    }
    for (index = 1;; index++) {
        HParamBlockRec vp;
        Str255 vname;
        memset(&vp, 0, sizeof vp);
        vp.volumeParam.ioNamePtr = vname;
        vp.volumeParam.ioVolIndex = index;
        if (PBHGetVInfoSync(&vp) != noErr) break;
        if (vp.volumeParam.ioVFSID != 0 &&
            (sys_vref == 0 || vp.volumeParam.ioVRefNum != sys_vref) &&
            pstr_eq_ci(vname, "Unix")) {
            *out_vref = vp.volumeParam.ioVRefNum;
            return true;
        }
    }
    return false;
}

static Boolean create_unix_alias(short unix_vref, OSType folder_type, ConstStringPtr success_note)
{
    short dest_vref = 0;
    long dest_dir = 0;
    FSSpec alias_spec;
    FSSpec target_spec;
    AliasHandle alias = NULL;
    short res_ref = -1;
    FInfo fndr_info;
    OSErr err;

    if (FindFolder(kOnSystemDisk, folder_type, kDontCreateFolder, &dest_vref, &dest_dir) != noErr) {
        gt_alert(kAlertStopAlert, "\pCould not locate the destination folder.", NULL);
        return false;
    }

    err = FSMakeFSSpec(dest_vref, dest_dir, "\pUnix", &alias_spec);
    if (err == noErr) {
        if (!gt_confirm("\pAn item named \"Unix\" already exists there.",
                        "\pReplace it with a new alias to the shared folder?",
                        "\pReplace", "\pCancel")) {
            return false;
        }
        if (FSpDelete(&alias_spec) != noErr) {
            gt_alert(kAlertStopAlert,
                     "\pCould not replace the existing \"Unix\" item.",
                     "\pRemove or rename the existing item first, then try again.");
            return false;
        }
    } else if (err != fnfErr) {
        gt_alert(kAlertStopAlert, "\pCould not check the destination folder.", NULL);
        return false;
    }

    err = FSMakeFSSpec(unix_vref, fsRtDirID, "\p", &target_spec);
    if (err == noErr) err = NewAlias(NULL, &target_spec, &alias);
    if (err != noErr || alias == NULL) {
        if (alias) DisposeHandle((Handle)alias);
        gt_alert(kAlertStopAlert, "\pCould not build an alias to the \"Unix\" volume.", NULL);
        return false;
    }

    FSpCreateResFile(&alias_spec, 'MACS', 'fadr', smSystemScript);
    err = ResError();
    if (err == noErr) {
        res_ref = FSpOpenResFile(&alias_spec, fsWrPerm);
        err = ResError();
        if (res_ref == -1 && err == noErr) err = fnfErr;
    }
    if (err == noErr) {
        AddResource((Handle)alias, 'alis', 0, "\pUnix");
        err = ResError();
        if (err == noErr) {
            /* Resource Manager now owns the handle. */
            alias = NULL;
            UpdateResFile(res_ref);
            err = ResError();
        }
    }
    if (res_ref != -1) CloseResFile(res_ref);
    if (alias != NULL) DisposeHandle((Handle)alias);

    if (err == noErr) {
        err = FSpGetFInfo(&alias_spec, &fndr_info);
        if (err == noErr) {
            fndr_info.fdFlags |= kIsAlias;
            err = FSpSetFInfo(&alias_spec, &fndr_info);
        }
    }

    if (err != noErr) {
        FSpDelete(&alias_spec);
        gt_alert(kAlertStopAlert, "\pCould not create the \"Unix\" alias file.", NULL);
        return false;
    }

    gt_alert(kAlertNoteAlert, "\pCreated \"Unix\" alias.", success_note);
    return true;
}

int main(void)
{
    short unix_vref = 0;
    AlertStdAlertParamRec p;
    SInt16 item = 0;

    gt_init_toolbox();

    if (!find_unix_volume(&unix_vref)) {
        gt_alert(kAlertNoteAlert,
                 "\pThe shared folder (\"Unix\") is not mounted.",
                 "\pIn SheepStation, stop this Mac, open Mac Settings -> Shared Folders, choose a "
                 "folder on your Mac, and start again.");
        return 0;
    }

    memset(&p, 0, sizeof p);
    p.movable = false;
    p.defaultText = (ConstStringPtr) "\pOpen Unix";
    p.cancelText = (ConstStringPtr) "\pCancel";
    p.otherText = (ConstStringPtr) "\pMake Alias...";
    p.defaultButton = kAlertStdAlertOKButton;
    p.cancelButton = kAlertStdAlertCancelButton;
    p.position = kWindowDefaultPosition;
    if (StandardAlert(kAlertNoteAlert,
                      (ConstStringPtr) "\pShared folder \"Unix\" is mounted.",
                      (ConstStringPtr) "\pOpen the shared folder in the Finder, or create a Finder "
                                       "alias on your Desktop or in the Apple Menu.",
                      &p, &item) != noErr) {
        return 0;
    }

    if (item == kAlertStdAlertOKButton) {
        FSSpec target;
        if (FSMakeFSSpec(unix_vref, fsRtDirID, "\p", &target) != noErr ||
            gt_open_in_finder(&target) != noErr) {
            gt_alert(kAlertStopAlert, "\pCould not open the \"Unix\" shared folder.", NULL);
        }
    } else if (item == kAlertStdAlertOtherButton) {
        AlertStdAlertParamRec dest_p;
        SInt16 dest_item = 0;
        memset(&dest_p, 0, sizeof dest_p);
        dest_p.movable = false;
        dest_p.defaultText = (ConstStringPtr) "\pDesktop";
        dest_p.cancelText = (ConstStringPtr) "\pCancel";
        dest_p.otherText = (ConstStringPtr) "\pApple Menu";
        dest_p.defaultButton = kAlertStdAlertOKButton;
        dest_p.cancelButton = kAlertStdAlertCancelButton;
        dest_p.position = kWindowDefaultPosition;
        if (StandardAlert(kAlertNoteAlert,
                          (ConstStringPtr) "\pWhere should the \"Unix\" alias be placed?",
                          (ConstStringPtr) "\pChoose Desktop for quick access, or Apple Menu to "
                                           "open it from the Apple menu.",
                          &dest_p, &dest_item) != noErr) {
            return 0;
        }
        if (dest_item == kAlertStdAlertOKButton) {
            create_unix_alias(unix_vref, kDesktopFolderType,
                              "\pThe \"Unix\" alias is now on your Desktop.");
        } else if (dest_item == kAlertStdAlertOtherButton) {
            create_unix_alias(unix_vref, kAppleMenuFolderType,
                              "\pThe \"Unix\" alias is now in Apple Menu Items.");
        }
    }
    return 0;
}
