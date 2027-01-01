/*
 * "Setup Printer": SheepStation Guest Tools helper for the SheepStation PDF
 * printer (Issue #13).
 *
 * 1. Installs the "SheepStation PDF" PPD file into
 *    System Folder:Extensions:Printer Descriptions:SheepStation PDF
 *    (copying the sibling PPD from the Guest Tools folder if present, else
 *    writing the built-in PPD).
 * 2. Uses Mac OS 9's built-in Desktop Printer Manager ('dpsa') via Apple Events
 *    to create the "SheepStation PDF" LPR desktop printer (LaserWriter 8,
 *    10.0.2.2, queue "sheepstation"), attach the SheepStation PDF PPD, and set
 *    it as the default printer.
 * 3. Offers "Print Test Page", which prints a 1-page Letter document through
 *    the standard Classic Mac OS Printing Manager (LaserWriter 8 -> LPR ->
 *    SheepStation host PDF converter) as an end-to-end positive control.
 */
#include "guest_tools_common.h"

#include <stdio.h>
#include <stdlib.h>

extern pascal OSErr CreateObjSpecifier(DescType desiredClass, AEDesc *theContainer,
                                       DescType keyForm, AEDesc *keyData,
                                       Boolean disposeInputs, AEDesc *objSpecifier);

enum {
    kSpOnSystemDisk = -32768,
    kSpDontCreateFolder = false,
    kSpCreateFolder = true,
    kSpLaunchDontSwitch = 0x0200,
    kSpCoreSuite = 'core',
    kSpCreateElement = 'crel',
    kSpSetData = 'setd',
    kSpKeyObjectClass = 'kocl',
    kSpKeyPropData = 'prdt',
    kSpKeyAEData = 'data',
    kSpFormPropertyID = 'prop',
    kSpFormName = 'name',
    kSpCProperty = 'prop',
    kSpTypeEnumerated = 'enum',
    kSpTypeLongInteger = 'long',
    kSpKeyErrorNumber = 'errn',
    kSpDpmWaitTicks = 300,
    kSpDpmSettleTicks = 30,
    kSpAETimeoutTicks = 600
};

static const char kFallbackPPD[] =
    "*PPD-Adobe: \"4.3\"\r"
    "*FormatVersion: \"4.3\"\r"
    "*FileVersion: \"1.0\"\r"
    "*LanguageVersion: English\r"
    "*LanguageEncoding: ISOLatin1\r"
    "*PCFileName: \"SHPSTPDF.PPD\"\r"
    "*Manufacturer: \"SheepStation\"\r"
    "*Product: \"(SheepStation PDF)\"\r"
    "*ModelName: \"SheepStation PDF\"\r"
    "*ShortNickName: \"SheepStation PDF\"\r"
    "*NickName: \"SheepStation PDF\"\r"
    "*PSVersion: \"(3010.000) 0\"\r"
    "*LanguageLevel: \"3\"\r"
    "*ColorDevice: True\r"
    "*DefaultColorSpace: RGB\r"
    "*FileSystem: False\r"
    "*Throughput: \"60\"\r"
    "*TTRasterizer: Type42\r"
    "*FreeVM: \"16777216\"\r"
    "*DefaultResolution: 600dpi\r"
    "*OpenUI *PageSize: PickOne\r"
    "*OrderDependency: 10 AnySetup *PageSize\r"
    "*DefaultPageSize: Letter\r"
    "*PageSize Letter/US Letter: \"<</PageSize[612 792]/ImagingBBox null>>setpagedevice\"\r"
    "*PageSize Legal/US Legal: \"<</PageSize[612 1008]/ImagingBBox null>>setpagedevice\"\r"
    "*PageSize A4/A4: \"<</PageSize[595 842]/ImagingBBox null>>setpagedevice\"\r"
    "*PageSize Tabloid/Tabloid: \"<</PageSize[792 1224]/ImagingBBox null>>setpagedevice\"\r"
    "*CloseUI: *PageSize\r"
    "*OpenUI *PageRegion: PickOne\r"
    "*OrderDependency: 10 AnySetup *PageRegion\r"
    "*DefaultPageRegion: Letter\r"
    "*PageRegion Letter/US Letter: \"<</PageSize[612 792]/ImagingBBox null>>setpagedevice\"\r"
    "*PageRegion Legal/US Legal: \"<</PageSize[612 1008]/ImagingBBox null>>setpagedevice\"\r"
    "*PageRegion A4/A4: \"<</PageSize[595 842]/ImagingBBox null>>setpagedevice\"\r"
    "*PageRegion Tabloid/Tabloid: \"<</PageSize[792 1224]/ImagingBBox null>>setpagedevice\"\r"
    "*CloseUI: *PageRegion\r"
    "*DefaultImageableArea: Letter\r"
    "*ImageableArea Letter/US Letter: \"18 18 594 774\"\r"
    "*ImageableArea Legal/US Legal: \"18 18 594 990\"\r"
    "*ImageableArea A4/A4: \"18 18 577 824\"\r"
    "*ImageableArea Tabloid/Tabloid: \"18 18 774 1206\"\r"
    "*DefaultPaperDimension: Letter\r"
    "*PaperDimension Letter/US Letter: \"612 792\"\r"
    "*PaperDimension Legal/US Legal: \"612 1008\"\r"
    "*PaperDimension A4/A4: \"595 842\"\r"
    "*PaperDimension Tabloid/Tabloid: \"792 1224\"\r"
    "*DefaultFont: Courier\r"
    "*Font Courier: Standard \"(001.004)\" Standard ROM\r"
    "*Font Helvetica: Standard \"(001.006)\" Standard ROM\r"
    "*Font Times-Roman: Standard \"(001.007)\" Standard ROM\r"
    "*End\r";

static OSErr extract_reply_error(const AppleEvent *reply)
{
    DescType actual_type = typeNull;
    SInt32 ae_err = noErr;
    Size actual_size = 0;
    if (reply == NULL || reply->dataHandle == NULL) return noErr;
    if (AEGetParamPtr((AppleEvent *)reply, kSpKeyErrorNumber, kSpTypeLongInteger,
                      &actual_type, (Ptr)&ae_err, sizeof ae_err, &actual_size) == noErr &&
        ae_err != noErr) {
        return (OSErr)ae_err;
    }
    return noErr;
}

static OSErr copy_file_data(FSSpec *src, FSSpec *dst)
{
    short src_ref = 0;
    short dst_ref = 0;
    OSErr err;
    long eof = 0;
    char buf[4096];

    err = FSpOpenDF(src, fsRdPerm, &src_ref);
    if (err != noErr) return err;
    err = GetEOF(src_ref, &eof);
    if (err == noErr) err = FSpOpenDF(dst, fsWrPerm, &dst_ref);
    if (err == noErr) {
        long rem = eof;
        err = SetEOF(dst_ref, 0);
        while (rem > 0 && err == noErr) {
            long chunk = rem > (long)sizeof(buf) ? (long)sizeof(buf) : rem;
            OSErr rerr = FSRead(src_ref, &chunk, buf);
            if (rerr != noErr && rerr != eofErr) {
                err = rerr;
                break;
            }
            if (chunk > 0) {
                err = FSWrite(dst_ref, &chunk, buf);
                if (err != noErr) break;
                rem -= chunk;
            }
            if (rerr == eofErr || chunk == 0) {
                if (rem > 0) err = eofErr;
                break;
            }
        }
        FSClose(dst_ref);
    }
    FSClose(src_ref);
    return err;
}

/* Locate our own folder and install "SheepStation PDF" into Printer Descriptions. */
static OSErr install_ppd(FSSpec *ppd_spec_out)
{
    short ext_vref = 0;
    long ext_dir = 0;
    long pd_dir = 0;
    CInfoPBRec pb;
    Str255 pd_name;
    OSErr err;

    err = FindFolder(kSpOnSystemDisk, kExtensionFolderType, kSpCreateFolder, &ext_vref, &ext_dir);
    if (err != noErr) return err;

    gt_cstr_to_pstr("Printer Descriptions", pd_name);
    memset(&pb, 0, sizeof pb);
    pb.dirInfo.ioNamePtr = pd_name;
    pb.dirInfo.ioVRefNum = ext_vref;
    pb.dirInfo.ioDrDirID = ext_dir;
    err = PBGetCatInfoSync(&pb);
    if (err == fnfErr) {
        FSSpec pd_spec;
        FSMakeFSSpec(ext_vref, ext_dir, pd_name, &pd_spec);
        err = FSpDirCreate(&pd_spec, smSystemScript, &pd_dir);
    } else if (err == noErr) {
        if ((pb.hFileInfo.ioFlAttrib & 0x10) == 0) {
            err = dirNFErr;
        } else {
            pd_dir = pb.dirInfo.ioDrDirID;
        }
    }
    if (err != noErr) return err;

    err = FSMakeFSSpec(ext_vref, pd_dir, (ConstStr255Param)"\pSheepStation PDF", ppd_spec_out);
    if (err == fnfErr) {
        err = FSpCreate(ppd_spec_out, '????', 'TEXT', smSystemScript);
    }
    if (err != noErr) return err;

    /* Prefer the sibling PPD shipped on the Guest Tools disc; fall back to built-in copy. */
    {
        ProcessSerialNumber self_psn = {0, kCurrentProcess};
        ProcessInfoRec info;
        FSSpec app_spec;
        FSSpec sibling_ppd;
        memset(&info, 0, sizeof info);
        info.processInfoLength = sizeof info;
        info.processAppSpec = &app_spec;
        if (GetProcessInformation(&self_psn, &info) == noErr &&
            FSMakeFSSpec(app_spec.vRefNum, app_spec.parID,
                         (ConstStr255Param)"\pSheepStation PDF", &sibling_ppd) == noErr) {
            if (copy_file_data(&sibling_ppd, ppd_spec_out) == noErr) {
                return noErr;
            }
        }
    }

    {
        short refnum = 0;
        long count = (long)(sizeof(kFallbackPPD) - 1);
        err = FSpOpenDF(ppd_spec_out, fsWrPerm, &refnum);
        if (err != noErr) return err;
        SetEOF(refnum, 0);
        err = FSWrite(refnum, &count, kFallbackPPD);
        FSClose(refnum);
    }
    return err;
}

static Boolean desktop_printer_exists(void)
{
    short desk_vref = 0;
    long desk_dir = 0;
    FSSpec dtp_spec;
    FInfo finfo;
    if (FindFolder(kSpOnSystemDisk, kDesktopFolderType, kSpDontCreateFolder, &desk_vref, &desk_dir) != noErr) {
        return false;
    }
    if (FSMakeFSSpec(desk_vref, desk_dir, (ConstStr255Param)"\pSheepStation PDF", &dtp_spec) != noErr) {
        return false;
    }
    if (FSpGetFInfo(&dtp_spec, &finfo) != noErr) {
        return false;
    }
    return finfo.fdType == 'dtp ';
}

static OSErr setup_desktop_printer(const FSSpec *ppd_spec)
{
    ProcessSerialNumber dpm_psn;
    Boolean launched = false;
    OSErr err = noErr;
    AEAddressDesc target = {typeNull, NULL};
    AEDesc ppd_desc = {typeNull, NULL};
    AEDesc null_desc = {typeNull, NULL};
    AEDesc name_desc = {typeNull, NULL};
    AEDesc dtp_spec = {typeNull, NULL};
    const char *pname = "SheepStation PDF";
    const char *driver = "LaserWriter 8";
    const char *ip_id = "10.0.2.2";
    const char *queue = "sheepstation";

    if (!gt_running_process('dpsa', &dpm_psn)) {
        short sys_vref = 0;
        long sys_dir = 0;
        FSSpec dpm_spec;
        CInfoPBRec pb;
        Str255 sa_name;

        err = FindFolder(kSpOnSystemDisk, kSystemFolderType, kSpDontCreateFolder, &sys_vref, &sys_dir);
        if (err == noErr) {
            gt_cstr_to_pstr("Scripting Additions", sa_name);
            memset(&pb, 0, sizeof pb);
            pb.dirInfo.ioNamePtr = sa_name;
            pb.dirInfo.ioVRefNum = sys_vref;
            pb.dirInfo.ioDrDirID = sys_dir;
            err = PBGetCatInfoSync(&pb);
        }
        if (err == noErr) {
            err = FSMakeFSSpec(sys_vref, pb.dirInfo.ioDrDirID,
                               (ConstStr255Param)"\pDesktop Printer Manager", &dpm_spec);
        }
        if (err == noErr) {
            LaunchParamBlockRec lp;
            memset(&lp, 0, sizeof lp);
            lp.launchBlockID = extendedBlock;
            lp.launchEPBLength = extendedBlockLen;
            lp.launchControlFlags = launchContinue | kSpLaunchDontSwitch | launchNoFileFlags;
            lp.launchAppSpec = &dpm_spec;
            err = LaunchApplication(&lp);
            if (err == noErr) {
                unsigned long deadline = TickCount() + kSpDpmWaitTicks;
                launched = true;
                while ((long)(TickCount() - deadline) < 0) {
                    if (gt_running_process('dpsa', &dpm_psn)) break;
                    gt_yield_ticks(6);
                }
                if (!gt_running_process('dpsa', &dpm_psn)) {
                    err = procNotFound;
                } else {
                    gt_yield_ticks(kSpDpmSettleTicks);
                }
            }
        }
    }
    if (err != noErr) return err;

    err = AECreateDesc(typeProcessSerialNumber, &dpm_psn, sizeof dpm_psn, &target);

    if (err == noErr && ppd_spec != NULL) {
        AliasHandle alias = NULL;
        err = NewAliasMinimal((FSSpec *)ppd_spec, &alias);
        if (err == noErr && alias != NULL) {
            HLock((Handle)alias);
            err = AECreateDesc(typeAlias, *alias, GetHandleSize((Handle)alias), &ppd_desc);
            HUnlock((Handle)alias);
            DisposeHandle((Handle)alias);
        } else if (err == noErr) {
            err = memFullErr;
        }
    }

    /* Create desktop printer if not already present on the Desktop. */
    if (err == noErr && !desktop_printer_exists()) {
        AppleEvent event = {typeNull, NULL};
        AppleEvent reply = {typeNull, NULL};
        AEDesc cls_desc = {typeNull, NULL};
        AERecord props = {typeNull, NULL};
        AERecord addr_rec = {typeNull, NULL};
        DescType dtp_cls = 'dtp ';
        DescType cip_cls = 'cip ';
        DescType epip_enum = 'epip';

        err = AECreateAppleEvent(kSpCoreSuite, kSpCreateElement, &target,
                                 kAutoGenerateReturnID, kAnyTransactionID, &event);
        if (err == noErr) err = AECreateDesc(typeType, &dtp_cls, sizeof dtp_cls, &cls_desc);
        if (err == noErr) err = AEPutParamDesc(&event, kSpKeyObjectClass, &cls_desc);

        /* Phase 0 verified encoding: AERecord with pcls='cip ', pprt='epip', ID, queu. */
        if (err == noErr) err = AECreateList(NULL, 0, true, &addr_rec);
        if (err == noErr) err = AEPutParamPtr(&addr_rec, 'pcls', typeType, &cip_cls, sizeof cip_cls);
        if (err == noErr) err = AEPutParamPtr(&addr_rec, 'pprt', kSpTypeEnumerated, &epip_enum, sizeof epip_enum);
        if (err == noErr) err = AEPutParamPtr(&addr_rec, 'ID  ', typeChar, ip_id, (Size)strlen(ip_id));
        if (err == noErr) err = AEPutParamPtr(&addr_rec, 'queu', typeChar, queue, (Size)strlen(queue));

        if (err == noErr) err = AECreateList(NULL, 0, true, &props);
        if (err == noErr) err = AEPutParamPtr(&props, 'pnam', typeChar, pname, (Size)strlen(pname));
        if (err == noErr) err = AEPutParamPtr(&props, 'drvr', typeChar, driver, (Size)strlen(driver));
        if (err == noErr) err = AEPutParamDesc(&props, 'addr', &addr_rec);
        if (err == noErr) err = AEPutParamDesc(&event, kSpKeyPropData, &props);

        if (err == noErr) {
            err = AESend(&event, &reply, kAEWaitReply | kAECanSwitchLayer,
                         kAENormalPriority, kSpAETimeoutTicks, NULL, NULL);
            if (err == noErr) err = extract_reply_error(&reply);
            /* Phase 0 verified: Desktop Printer Manager returns warning 128 when LPR
             * cannot auto-query PPD during make; we bind the exact PPD next. */
            if (err == 128) err = noErr;
        }

        AEDisposeDesc(&addr_rec);
        AEDisposeDesc(&props);
        AEDisposeDesc(&cls_desc);
        AEDisposeDesc(&reply);
        AEDisposeDesc(&event);
    }

    if (err == noErr) {
        err = AECreateDesc(typeChar, pname, (Size)strlen(pname), &name_desc);
        if (err == noErr) {
            err = CreateObjSpecifier('dtp ', &null_desc, kSpFormName,
                                     &name_desc, false, &dtp_spec);
        }
    }

    /* Attach the installed SheepStation PDF PPD file. */
    if (err == noErr && ppd_desc.descriptorType == typeAlias) {
        AppleEvent ppd_ev = {typeNull, NULL};
        AppleEvent ppd_rep = {typeNull, NULL};
        AEDesc ppd_prop_id = {typeNull, NULL};
        AEDesc ppd_prop_spec = {typeNull, NULL};
        DescType ppd_prop = 'ppd ';

        err = AECreateAppleEvent(kSpCoreSuite, kSpSetData, &target,
                                 kAutoGenerateReturnID, kAnyTransactionID, &ppd_ev);
        if (err == noErr) err = AECreateDesc(typeType, &ppd_prop, sizeof ppd_prop, &ppd_prop_id);
        if (err == noErr) {
            err = CreateObjSpecifier(kSpCProperty, &dtp_spec, kSpFormPropertyID,
                                     &ppd_prop_id, false, &ppd_prop_spec);
        }
        if (err == noErr) err = AEPutParamDesc(&ppd_ev, keyDirectObject, &ppd_prop_spec);
        if (err == noErr) err = AEPutParamDesc(&ppd_ev, kSpKeyAEData, &ppd_desc);
        if (err == noErr) {
            err = AESend(&ppd_ev, &ppd_rep, kAEWaitReply | kAECanSwitchLayer,
                         kAENormalPriority, kSpAETimeoutTicks, NULL, NULL);
            if (err == noErr) err = extract_reply_error(&ppd_rep);
        }
        AEDisposeDesc(&ppd_prop_spec);
        AEDisposeDesc(&ppd_prop_id);
        AEDisposeDesc(&ppd_rep);
        AEDisposeDesc(&ppd_ev);
    }

    /* Make "SheepStation PDF" the default printer. */
    if (err == noErr) {
        AppleEvent set_ev = {typeNull, NULL};
        AppleEvent set_rep = {typeNull, NULL};
        AEDesc prop_desc = {typeNull, NULL};
        AEDesc ddtp_spec = {typeNull, NULL};
        DescType ddtp = 'ddtp';

        err = AECreateAppleEvent(kSpCoreSuite, kSpSetData, &target,
                                 kAutoGenerateReturnID, kAnyTransactionID, &set_ev);
        if (err == noErr) err = AECreateDesc(typeType, &ddtp, sizeof ddtp, &prop_desc);
        if (err == noErr) {
            err = CreateObjSpecifier(kSpCProperty, &null_desc, kSpFormPropertyID,
                                     &prop_desc, false, &ddtp_spec);
        }
        if (err == noErr) err = AEPutParamDesc(&set_ev, keyDirectObject, &ddtp_spec);
        if (err == noErr) err = AEPutParamDesc(&set_ev, kSpKeyAEData, &dtp_spec);
        if (err == noErr) {
            err = AESend(&set_ev, &set_rep, kAEWaitReply | kAECanSwitchLayer,
                         kAENormalPriority, kSpAETimeoutTicks, NULL, NULL);
            if (err == noErr) err = extract_reply_error(&set_rep);
        }
        AEDisposeDesc(&ddtp_spec);
        AEDisposeDesc(&prop_desc);
        AEDisposeDesc(&set_rep);
        AEDisposeDesc(&set_ev);
    }

    if (launched) {
        AppleEvent qev = {typeNull, NULL};
        AppleEvent qrep = {typeNull, NULL};
        if (AECreateAppleEvent(kCoreEventClass, kAEQuitApplication, &target,
                               kAutoGenerateReturnID, kAnyTransactionID, &qev) == noErr) {
            AESend(&qev, &qrep, kAENoReply, kAENormalPriority, kAEDefaultTimeout, NULL, NULL);
        }
        AEDisposeDesc(&qrep);
        AEDisposeDesc(&qev);
    }

    AEDisposeDesc(&dtp_spec);
    AEDisposeDesc(&name_desc);
    AEDisposeDesc(&ppd_desc);
    AEDisposeDesc(&target);
    return err;
}

static OSErr print_test_page(void)
{
    THPrint hPrint = NULL;
    TPPrPort pPort = NULL;
    WindowPtr status_win = NULL;
    Rect win_rect;
    OSErr err = noErr;
    short fnum = 0;

    /* LaserWriter 8 reads FrontWindow()'s title for the LPD job/document name (N/J). */
    SetRect(&win_rect, 120, 100, 460, 170);
    status_win = NewCWindow(NULL, &win_rect,
                            (ConstStr255Param)"\pSheepStation PDF Test Page",
                            true, noGrowDocProc, (WindowPtr)-1, false, 0);
    if (status_win != NULL) {
        GrafPtr saved = NULL;
        GetPort(&saved);
        SetPort(status_win);
        EraseRect(&status_win->portRect);
        MoveTo(16, 40);
        DrawString((ConstStr255Param)"\pSending test page to SheepStation PDF...");
        SetPort(saved);
    }

    PrOpen();
    err = PrError();
    if (err != noErr) {
        /* Inside Macintosh: never call PrClose() when PrOpen() returned an error. */
        if (status_win != NULL) DisposeWindow(status_win);
        return err;
    }

    hPrint = (THPrint)NewHandleClear(sizeof(TPrint));
    if (hPrint == NULL) {
        PrClose();
        if (status_win != NULL) DisposeWindow(status_win);
        return memFullErr;
    }

    PrintDefault(hPrint);
    err = PrError();
    if (err == noErr) {
        PrValidate(hPrint);
        err = PrError();
    }

    if (err == noErr) {
        pPort = PrOpenDoc(hPrint, NULL, NULL);
        err = PrError();
    }

    if (err == noErr && pPort != NULL) {
        PrOpenPage(pPort, NULL);
        err = PrError();
        if (err == noErr) {
            Rect border;
            Rect swatch;
            RGBColor black = {0, 0, 0};
            RGBColor blue = {0x1A00, 0x5600, 0xDB00};
            RGBColor green = {0x1E00, 0x9E00, 0x5400};
            RGBColor orange = {0xE000, 0x6C00, 0x1A00};

            SetRect(&border, 54, 54, 522, 680);
            RGBForeColor(&blue);
            PenSize(2, 2);
            FrameRect(&border);
            PenNormal();

            GetFNum((ConstStr255Param)"\pHelvetica", &fnum);
            TextFont(fnum);
            TextSize(22);
            TextFace(bold);
            RGBForeColor(&black);
            MoveTo(84, 110);
            DrawString((ConstStr255Param)"\pSheepStation PDF Printer Test Page");

            TextSize(12);
            TextFace(normal);
            MoveTo(84, 146);
            DrawString((ConstStr255Param)"\pPrinted from Mac OS 9.2.2 via LaserWriter 8 (LPR -> 10.0.2.2:515).");
            MoveTo(84, 170);
            DrawString((ConstStr255Param)"\pIf you can read this text as selectable PDF text, printing is working.");

            /* Color vector swatches verifying ColorDevice + QuickDraw vector output */
            RGBForeColor(&blue);
            SetRect(&swatch, 84, 200, 164, 240);
            PaintRect(&swatch);
            RGBForeColor(&green);
            SetRect(&swatch, 180, 200, 260, 240);
            PaintOval(&swatch);
            RGBForeColor(&orange);
            SetRect(&swatch, 276, 200, 356, 240);
            PaintRoundRect(&swatch, 12, 12);

            RGBForeColor(&black);
            MoveTo(84, 280);
            DrawString((ConstStr255Param)"\pPPD: SheepStation PDF (Color, PostScript Level 3, Type42 TrueType)");
            MoveTo(84, 304);
            DrawString((ConstStr255Param)"\pVerification token: SHEEPSTATION-PDF-TEST-OK");
        }
        PrClosePage(pPort);
        if (err == noErr) err = PrError();
        PrCloseDoc(pPort);
        if (err == noErr) err = PrError();
    }

    if (err == noErr && (*hPrint)->prJob.bJDocLoop == bSpoolLoop) {
        TPrStatus prStatus;
        memset(&prStatus, 0, sizeof prStatus);
        PrPicFile(hPrint, NULL, NULL, NULL, &prStatus);
        err = PrError();
    }

    DisposeHandle((Handle)hPrint);
    PrClose();
    if (status_win != NULL) DisposeWindow(status_win);
    return err;
}

int main(void)
{
    FSSpec ppd_spec;
    OSErr err;
    AlertStdAlertParamRec p;
    SInt16 hit = 0;

    gt_init_toolbox();

    if (!gt_boot_volume_is_writable()) {
        gt_alert(kAlertStopAlert,
                 "\pStartup disk is read-only.",
                 "\pCannot set up \"SheepStation PDF\" while started from a locked disc. "
                 "Start up from your Mac OS 9.2.2 hard disk first.");
        return 1;
    }

    err = install_ppd(&ppd_spec);
    if (err != noErr) {
        char expl[200];
        Str255 expl_p;
        snprintf(expl, sizeof expl,
                 "Could not install the SheepStation PDF printer description (error %d). "
                 "See Read Me for manual Desktop Printer Utility steps.", (int)err);
        gt_cstr_to_pstr(expl, expl_p);
        gt_alert(kAlertStopAlert, "\pSheepStation Printer setup could not finish.", expl_p);
        return 1;
    }

    err = setup_desktop_printer(&ppd_spec);
    if (err != noErr) {
        char expl[220];
        Str255 expl_p;
        snprintf(expl, sizeof expl,
                 "Could not configure \"SheepStation PDF\" automatically (error %d). "
                 "The PPD was installed; see Read Me for manual Desktop Printer Utility steps.",
                 (int)err);
        gt_cstr_to_pstr(expl, expl_p);
        gt_alert(kAlertCautionAlert, "\pAutomatic printer setup did not complete.", expl_p);
        return 1;
    }

    memset(&p, 0, sizeof p);
    p.movable = true;
    /* The wizard can reach this prompt during first start, before a PDF
     * destination has been configured. Return must not submit a print job. */
    p.defaultText = (ConstStringPtr)"\pDone";
    p.otherText = (ConstStringPtr)"\pPrint Test Page";
    p.defaultButton = kAlertStdAlertOKButton;
    p.cancelButton = 0;
    p.position = kWindowDefaultPosition;

    if (StandardAlert(
            kAlertNoteAlert,
            (ConstStr255Param)"\pSheepStation PDF is ready.",
            (ConstStr255Param)"\pThe \"SheepStation PDF\" desktop printer has been set as your default printer. Choose File -> Print in any app to save PDFs to your host Mac.",
            &p, &hit) == noErr &&
        hit == kAlertStdAlertOtherButton) {
        err = print_test_page();
        if (err == noErr) {
            gt_alert(kAlertNoteAlert,
                     (ConstStr255Param)"\pTest page sent to SheepStation PDF.",
                     (ConstStr255Param)"\pYour test page was sent to the print queue. Look for \"SheepStation PDF Test Page.pdf\" in your host prints folder.");
        } else {
            char expl[200];
            Str255 expl_p;
            snprintf(expl, sizeof expl,
                     "Printing Manager returned error %d. Check that Networking is set to Internet (NAT) and PDF Printer is on.",
                     (int)err);
            gt_cstr_to_pstr(expl, expl_p);
            gt_alert(kAlertStopAlert, (ConstStr255Param)"\pCould not print the test page.", expl_p);
            return 1;
        }
    }

    return 0;
}
