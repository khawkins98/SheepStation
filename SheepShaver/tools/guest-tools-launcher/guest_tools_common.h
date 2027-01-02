/*
 * Shared Retro68 helpers for SheepStation Guest Tools PowerPC applications.
 *
 * Retro68's Multiverse.h omits a few Universal Interfaces 3.4 declarations (AlertStdAlertParamRec,
 * StandardAlert, CSParam); those layouts and constants are asserted here to match mac68k ABI.
 * Shared with SheepStation-Apps: see gt_host_guard.h before editing.
 */
#ifndef GUEST_TOOLS_COMMON_H
#define GUEST_TOOLS_COMMON_H

#include <Multiverse.h>
#include "gt_host_guard.h"

enum { fsSBFlAttrib = 0x00000004, fsSBFlFndrInfo = 0x00000008 };
enum { launchNoFileFlags = 0x0800 };

/* PBCatSearch's parameter block (Files.h, mac68k alignment): the common 24-byte header, then
 * the search fields; Multiverse.h declares PBCatSearchSync(ParmBlkPtr) but not the record. */
#pragma pack(push, 2)
typedef struct CatPositionRec {
    long initialize;
    short priv[6];
} CatPositionRec;

typedef struct CSParam {
    QElemPtr qLink;
    short qType;
    short ioTrap;
    Ptr ioCmdAddr;
    void *ioCompletion;
    OSErr ioResult;
    StringPtr ioNamePtr;
    short ioVRefNum;
    FSSpec *ioMatchPtr;
    long ioReqMatchCount;
    long ioActMatchCount;
    long ioSearchBits;
    CInfoPBRec *ioSearchInfo1;
    CInfoPBRec *ioSearchInfo2;
    long ioSearchTime;
    CatPositionRec ioCatPosition;
    Ptr ioOptBuffer;
    long ioOptBufSize;
} CSParam;
#pragma pack(pop)

_Static_assert(sizeof(CatPositionRec) == 16, "Files.h layout");
_Static_assert(__builtin_offsetof(CSParam, ioMatchPtr) == 24, "Files.h layout");
_Static_assert(sizeof(CSParam) == 76, "Files.h layout");

enum { typeAppParameters = 'appa' };
typedef SInt16 AlertType;
enum {
    kAlertStopAlert = 0,
    kAlertNoteAlert = 1,
    kAlertCautionAlert = 2,
    kAlertPlainAlert = 3
};
enum {
    kAlertStdAlertOKButton = 1,
    kAlertStdAlertCancelButton = 2,
    kAlertStdAlertOtherButton = 3
};
enum { kWindowDefaultPosition = 0x0000 };

#pragma pack(push, 2)
typedef struct AlertStdAlertParamRec {
    Boolean movable;
    Boolean helpButton;
    ModalFilterUPP filterProc;
    ConstStringPtr defaultText;
    ConstStringPtr cancelText;
    ConstStringPtr otherText;
    SInt16 defaultButton;
    SInt16 cancelButton;
    UInt16 position;
} AlertStdAlertParamRec;
#pragma pack(pop)

_Static_assert(sizeof(AlertStdAlertParamRec) == 24, "mac68k layout");

extern pascal OSErr StandardAlert(AlertType inAlertType, ConstStringPtr inError,
                                  ConstStringPtr inExplanation,
                                  const AlertStdAlertParamRec *inAlertParam, SInt16 *outItemHit);

static inline void gt_init_toolbox(void)
{
    MenuHandle apple_menu;

    InitGraf(&qd.thePort);
    InitFonts();
    InitWindows();
    InitMenus();
    TEInit();
    InitDialogs(NULL);
    InitCursor();

    /* Install a minimal Apple menu so Mac OS 9 keeps the Apple menu, Application Switcher,
     * and menu bar clock clean and interactive while the tool runs. */
    apple_menu = NewMenu(128, (ConstStr255Param)"\001\024");
    if (apple_menu != NULL) {
        AppendResMenu(apple_menu, 'DRVR');
        InsertMenu(apple_menu, 0);
    }
    DrawMenuBar();
}

static inline void gt_yield_ticks(unsigned long ticks)
{
    unsigned long deadline = TickCount() + ticks;
    while ((long)(TickCount() - deadline) < 0) {
        EventRecord ev;
        WaitNextEvent(everyEvent, &ev, 10, NULL);
    }
}

static inline void gt_pstr_to_cstr(ConstStr255Param pstr, char *cstr, size_t cap)
{
    size_t len;
    if (cstr == NULL || cap == 0) return;
    if (pstr == NULL) {
        cstr[0] = '\0';
        return;
    }
    len = pstr[0];
    if (len >= cap) len = cap - 1;
    memcpy(cstr, pstr + 1, len);
    cstr[len] = '\0';
}

static inline void gt_alert(AlertType type, ConstStringPtr message, ConstStringPtr explanation)
{
    SInt16 item = 0;
    StandardAlert(type, message, explanation, NULL, &item);
}

static inline Boolean gt_confirm(ConstStringPtr message, ConstStringPtr explanation,
                                 ConstStringPtr ok_label, ConstStringPtr cancel_label)
{
    AlertStdAlertParamRec p;
    SInt16 item = 0;
    memset(&p, 0, sizeof p);
    p.movable = false;
    p.defaultText = ok_label ? ok_label : (ConstStringPtr) "\pOK";
    p.cancelText = cancel_label ? cancel_label : (ConstStringPtr) "\pCancel";
    p.defaultButton = kAlertStdAlertOKButton;
    p.cancelButton = kAlertStdAlertCancelButton;
    p.position = kWindowDefaultPosition;
    if (StandardAlert(kAlertNoteAlert, message, explanation, &p, &item) != noErr) {
        return false;
    }
    return item == kAlertStdAlertOKButton;
}

/* Locate a file or folder in the same parent folder as the running application. */
static inline OSErr gt_document_beside_me(ConstStr255Param name, FSSpec *doc)
{
    ProcessSerialNumber me = {0, kCurrentProcess};
    ProcessInfoRec info;
    FSSpec self;
    memset(&info, 0, sizeof info);
    info.processInfoLength = sizeof info;
    info.processAppSpec = &self;
    if (GetProcessInformation(&me, &info) != noErr) return fnfErr;
    return FSMakeFSSpec(self.vRefNum, self.parID, name, doc);
}

static inline OSErr gt_read_file_text(const FSSpec *spec, char *buf, size_t cap, size_t *out_len)
{
    short refNum = 0;
    long eof = 0;
    long count = 0;
    OSErr err;
    if (out_len) *out_len = 0;
    if (spec == NULL || buf == NULL || cap == 0) return paramErr;
    buf[0] = '\0';
    err = FSpOpenDF((FSSpec *)spec, fsRdPerm, &refNum);
    if (err != noErr) return err;
    err = GetEOF(refNum, &eof);
    if (err == noErr) {
        if (eof < 0) eof = 0;
        count = (eof > (long)(cap - 1)) ? (long)(cap - 1) : eof;
        if (count > 0) {
            err = FSRead(refNum, &count, buf);
            if (err == eofErr) err = noErr;
        }
        if (err == noErr) {
            buf[count] = '\0';
            if (out_len) *out_len = (size_t)count;
        }
    }
    FSClose(refNum);
    return err;
}

static inline OSErr gt_build_open_docs_event(const AEAddressDesc *target, const FSSpec *doc,
                                             AppleEvent *event_out)
{
    AEDescList docs = {typeNull, NULL};
    AliasHandle alias = NULL;
    OSErr err;

    if (target == NULL || doc == NULL || event_out == NULL) return paramErr;
    err = AECreateAppleEvent(kCoreEventClass, kAEOpenDocuments, (AEAddressDesc *)target,
                             kAutoGenerateReturnID, kAnyTransactionID, event_out);
    if (err == noErr) err = NewAlias(NULL, (FSSpec *)doc, &alias);
    if (err == noErr) err = AECreateList(NULL, 0, false, &docs);
    if (err == noErr) {
        HLock((Handle)alias);
        err = AEPutPtr(&docs, 1, typeAlias, *alias, GetHandleSize((Handle)alias));
        HUnlock((Handle)alias);
    }
    if (err == noErr) err = AEPutParamDesc(event_out, keyDirectObject, &docs);
    AEDisposeDesc(&docs);
    if (alias != NULL) DisposeHandle((Handle)alias);
    if (err != noErr) AEDisposeDesc(event_out);
    return err;
}

static inline OSErr gt_open_in_finder(const FSSpec *spec)
{
    OSType finder = 'MACS';
    AEAddressDesc target = {typeNull, NULL};
    AppleEvent event = {typeNull, NULL}, reply = {typeNull, NULL};
    OSErr err;

    if (spec == NULL) return paramErr;
    err = AECreateDesc(typeApplSignature, &finder, sizeof finder, &target);
    if (err == noErr) err = gt_build_open_docs_event(&target, spec, &event);
    if (err == noErr) {
        err = AESend(&event, &reply, kAENoReply, kAENormalPriority, kAEDefaultTimeout, NULL, NULL);
    }
    AEDisposeDesc(&event);
    AEDisposeDesc(&reply);
    AEDisposeDesc(&target);
    return err;
}

static inline Boolean gt_is_app_with_creator(const FSSpec *spec, OSType creator)
{
    FInfo info;
    if (spec == NULL || FSpGetFInfo((FSSpec *)spec, &info) != noErr) return false;
    return info.fdType == 'APPL' && info.fdCreator == creator;
}

/* Desktop Database lookup on one volume. Fast, but empty on a fresh Mac OS 9 install until
 * the Finder has shown the application's folder in a window. */
static inline Boolean gt_find_in_desktop_db(short vRefNum, OSType creator, FSSpec *out)
{
    DTPBRec dt;
    Str255 name;
    short index;
    memset(&dt, 0, sizeof dt);
    dt.ioVRefNum = vRefNum;
    if (PBDTGetPath(&dt) != noErr) return false;
    /* Index 0 is the newest entry; walk a few in case the newest points at a deleted copy. */
    for (index = 0; index < 8; index++) {
        short ref = dt.ioDTRefNum;
        memset(&dt, 0, sizeof dt);
        dt.ioDTRefNum = ref;
        dt.ioNamePtr = name;
        dt.ioIndex = index;
        dt.ioFileCreator = creator;
        if (PBDTGetAPPLSync(&dt) != noErr) return false;
        if (FSMakeFSSpec(vRefNum, dt.ioAPPLParID, name, out) == noErr &&
            gt_is_app_with_creator(out, creator))
            return true;
    }
    return false;
}

/* Catalog search on one volume for a file (not a folder) of type APPL with this creator. */
static inline Boolean gt_find_by_catalog_search(short vRefNum, OSType creator, FSSpec *out)
{
    CSParam pb;
    CInfoPBRec spec1, spec2;
    FSSpec match;
    memset(&pb, 0, sizeof pb);
    memset(&spec1, 0, sizeof spec1);
    memset(&spec2, 0, sizeof spec2);
    spec1.hFileInfo.ioFlFndrInfo.fdType = 'APPL';
    spec1.hFileInfo.ioFlFndrInfo.fdCreator = creator;
    spec2.hFileInfo.ioFlFndrInfo.fdType = (OSType)0xFFFFFFFF;
    spec2.hFileInfo.ioFlFndrInfo.fdCreator = (OSType)0xFFFFFFFF;
    /* ioFlAttrib bit 4 set means a folder; match it clear. */
    spec1.hFileInfo.ioFlAttrib = 0;
    spec2.hFileInfo.ioFlAttrib = 0x10;
    pb.ioVRefNum = vRefNum;
    pb.ioMatchPtr = &match;
    pb.ioReqMatchCount = 1;
    pb.ioSearchBits = fsSBFlFndrInfo | fsSBFlAttrib;
    pb.ioSearchInfo1 = &spec1;
    pb.ioSearchInfo2 = &spec2;
    pb.ioSearchTime = 0;
    pb.ioCatPosition.initialize = 0;
    pb.ioOptBuffer = NULL;
    pb.ioOptBufSize = 0;
    {
        OSErr err = PBCatSearchSync((ParmBlkPtr)&pb);
        if ((err == noErr || err == eofErr) && pb.ioActMatchCount > 0 &&
            gt_is_app_with_creator(&match, creator)) {
            *out = match;
            return true;
        }
    }
    return false;
}

/* Ejected, but still on the desktop. Any further call on such a disk makes Mac OS ask for it, and
 * that alert stops the whole Mac. The File Manager clears the drive number and keeps it in
 * ioVDRefNum, where a driver number (below zero) was before. Network/server volumes (such as
 * 'ip' / AppleShare) may have no drive either, so for foreign file systems (ioVFSID != 0) both
 * ioVDrvInfo == 0 and ioVDRefNum > 0 must hold. Local File Manager disks (ioVFSID == 0) always
 * have a drive when mounted. */
static inline Boolean gt_is_ejected(const HParamBlockRec *pb)
{
    return pb->volumeParam.ioVDrvInfo == 0 &&
           (pb->volumeParam.ioVDRefNum > 0 || pb->volumeParam.ioVFSID == 0);
}

/* Locate an APPL with `creator` across mounted volumes (Desktop DB first, then catalog search),
 * skipping ejected volumes so Mac OS does not prompt to reinsert them (#392). */
static inline Boolean gt_find_app(OSType creator, FSSpec *out)
{
    short pass, index;
    if (out == NULL) return false;
    for (pass = 0; pass < 2; pass++) {
        for (index = 1;; index++) {
            HParamBlockRec vp;
            Str255 vname;
            memset(&vp, 0, sizeof vp);
            vp.volumeParam.ioNamePtr = vname;
            vp.volumeParam.ioVolIndex = index;
            if (PBHGetVInfoSync(&vp) != noErr) break;
            if (gt_is_ejected(&vp)) continue;
            if (pass == 0 ? gt_find_in_desktop_db(vp.volumeParam.ioVRefNum, creator, out)
                          : gt_find_by_catalog_search(vp.volumeParam.ioVRefNum, creator, out))
                return true;
        }
    }
    return false;
}

static inline Boolean gt_running_process(OSType creator, ProcessSerialNumber *psn)
{
    ProcessInfoRec info;
    if (psn == NULL) return false;
    psn->highLongOfPSN = 0;
    psn->lowLongOfPSN = kNoProcess;
    while (GetNextProcess(psn) == noErr) {
        memset(&info, 0, sizeof info);
        info.processInfoLength = sizeof info;
        if (GetProcessInformation(psn, &info) == noErr && info.processSignature == creator)
            return true;
    }
    return false;
}

/*
 * Hand `doc` to the application (`creator`, `app_spec`) via Open Documents Apple Event:
 * sends AESend + SetFrontProcess if already running, or LaunchApplication with
 * typeAppParameters launch arguments otherwise.
 */
static inline OSErr gt_open_document_in_app(OSType creator, const FSSpec *app_spec,
                                            const FSSpec *doc)
{
    AEAddressDesc target = {typeNull, NULL};
    AppleEvent event = {typeNull, NULL}, reply = {typeNull, NULL};
    ProcessSerialNumber psn;
    Boolean running;
    OSErr err;

    if (app_spec == NULL || doc == NULL) return paramErr;
    running = gt_running_process(creator, &psn);

    if (running) {
        err = AECreateDesc(typeProcessSerialNumber, &psn, sizeof psn, &target);
    } else {
        err = AECreateDesc(typeApplSignature, &creator, sizeof creator, &target);
    }
    if (err == noErr) err = gt_build_open_docs_event(&target, doc, &event);

    if (err == noErr && running) {
        err = AESend(&event, &reply, kAENoReply, kAENormalPriority, kAEDefaultTimeout, NULL, NULL);
        if (err == noErr) SetFrontProcess(&psn);
    } else if (err == noErr) {
        /* Not running: launch it with the Open Documents event as its launch parameters,
         * the way the Finder opens a document in an application that is not yet running. */
        AEDesc params = {typeNull, NULL};
        LaunchParamBlockRec lp;
        err = AECoerceDesc(&event, typeAppParameters, &params);
        if (err == noErr) {
            FSSpec app = *app_spec;
            HLock(params.dataHandle);
            memset(&lp, 0, sizeof lp);
            lp.launchBlockID = extendedBlock;
            lp.launchEPBLength = extendedBlockLen;
            lp.launchControlFlags = launchContinue | launchNoFileFlags;
            lp.launchAppSpec = &app;
            lp.launchAppParameters = (AppParametersPtr)*params.dataHandle;
            err = LaunchApplication(&lp);
            HUnlock(params.dataHandle);
            AEDisposeDesc(&params);
        }
    }
    AEDisposeDesc(&event);
    AEDisposeDesc(&reply);
    AEDisposeDesc(&target);
    return err;
}

enum {
    kGtHandshakeProcInfo =
        kCStackBased
        | (kFourByteCode << 4)
        | (kFourByteCode << 6)
        | (kFourByteCode << 8)
};

#if defined(TARGET_CPU_PPC) && TARGET_CPU_PPC && !defined(GT_DISABLE_STATIC_ASSERTS)
_Static_assert(sizeof(void *) == 4 && sizeof(UInt32) == 4,
               "Mixed Mode 68k stub requires PPC32 CFM");
_Static_assert(kGtHandshakeProcInfo == 0x000003f1,
               "kCStackBased | 4B D0 result | 4B pstr | 4B out_regs");
#endif

/*
 * Report Guest Tools installation progress to SheepStation over OP_DEBUG_STR (0xfe67)
 * using zero guest RAM writes. Guarded by gt_host_present() so real Macs, QEMU,
 * DingusPPC, and stock SheepShaver never execute 0xfe67.
 */
static inline Boolean gt_emit_guest_tools_installed(unsigned long disc_version,
                                                    Boolean cert_installed,
                                                    Boolean tz_installed)
{
    static UInt16 stub[] = {
        0x2f02,         /* move.l d2,-(sp) */
        0x2f03,         /* move.l d3,-(sp) */
        0x2f2f, 0x000c, /* move.l 12(sp),-(sp)  -> pstr */
        0x42a7,         /* clr.l  -(sp)         -> dummy return slot */
        0x7000,         /* moveq  #0,d0 */
        0x7200,         /* moveq  #0,d1 */
        0x7400,         /* moveq  #0,d2 */
        0x7600,         /* moveq  #0,d3 */
        kGtHostCallOpcode, /* M68K_EMUL_OP_DEBUG_STR */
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
    static Boolean cache_synced = false;
    char msg[96];
    Str255 pstr;
    UInt32 out_regs[4];

    out_regs[0] = out_regs[1] = out_regs[2] = out_regs[3] = 0u;
    if (!gt_host_present()) {
        return false;
    }
    if (gt_format_guest_tools_installed(msg, sizeof msg, disc_version,
                                        cert_installed ? 1u : 0u,
                                        tz_installed ? 1u : 0u) == 0) {
        return false;
    }
    gt_cstr_to_pstr(msg, pstr);
    if (!cache_synced) {
        MakeDataExecutable(stub, sizeof stub);
        cache_synced = true;
    }
    CallUniversalProc((UniversalProcPtr)(void *)stub, kGtHandshakeProcInfo, pstr, out_regs);
    return out_regs[0] == 1u;
}

/*
 * Return true iff the current boot volume (the one holding the active System
 * Folder) is mounted read-write (neither hardware-locked bit 7 nor
 * software-locked bit 15). Uses ioVolIndex = 0 and ioNamePtr = NULL so
 * PBHGetVInfoSync queries boot_vref directly instead of iterating by index.
 */
static inline Boolean gt_boot_volume_is_writable(void)
{
    short boot_vref = 0;
    long sys_dir = 0;
    HParamBlockRec pb;
    if (FindFolder(-32768 /* kOnSystemDisk */, kSystemFolderType, false, &boot_vref, &sys_dir) != noErr) {
        return false;
    }
    memset(&pb, 0, sizeof pb);
    pb.volumeParam.ioVolIndex = 0;
    pb.volumeParam.ioNamePtr = NULL;
    pb.volumeParam.ioVRefNum = boot_vref;
    if (PBHGetVInfoSync(&pb) != noErr) {
        return false;
    }
    return (pb.volumeParam.ioVAtrb & 0x8080) == 0;
}

#endif /* GUEST_TOOLS_COMMON_H */
