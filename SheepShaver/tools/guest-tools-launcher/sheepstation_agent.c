/*
 * "SheepStation Agent": Background-only Mac OS 9 PowerPC cooperative automation
 * agent (#159 C2 / #158 C1).
 *
 * Security & runtime invariants:
 * - Creator 'NSGA', TYPE 'APPL', SIZE resource with onlyBackground.
 * - Checks gt_host_present() ('SHST'/'Baah' at 0x2860/0x2864) FIRST before any
 *   buffer allocation or 0xfe67 trap, exiting silently on non-SheepStation hosts.
 * - Enforces single-instance strictly on dedicated creator 'NSGA'.
 * - Allocates a single 2048-byte buffer inside one 4 KiB page and performs
 *   unconditional volatile guest write touches before every poll trap so
 *   Mac OS 9 Virtual Memory faults in the page and sets R=1, C=1.
 * - Never passes kAEDefaultTimeout (-1 = 60 s in AppleEvents.h) on AESend:
 *   every AESend uses an explicit 120-tick (2 s) timeout.
 * - Strictly enforces the v1 verb allowlist (open, quit, activate,
 *   list_finder_windows, read, plus get_finder_selection and test_work in builds made
 *   for them), refusing Finder ('MACS') and
 *   self ('NSGA') on quit.
 */
#include "guest_tools_common.h"

#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern pascal OSErr CreateObjSpecifier(DescType desiredClass, AEDesc *theContainer,
                                       DescType keyForm, AEDesc *keyData,
                                       Boolean disposeInputs, AEDesc *objSpecifier);
extern pascal ComponentInstance OpenDefaultComponent(OSType componentType, OSType componentSubType);
extern pascal OSErr CloseComponent(ComponentInstance aComponentInstance);

enum { kGaFsSBFullName = 0x00000002L };

enum {
    kGaCreator = 'NSGA',
    kGaFinderCreator = 'MACS',
    kGaProtoMagic = 0x47410100UL,
    kGaNonceMagic = 0x47410000UL,
    kGaReqPacketMagic = 0x47415251UL,   /* 'GARQ' */
    kGaReplyPacketMagic = 0x47415250UL, /* 'GARP' */
    kGaPacketVersion = 1U,

    kGaResultIdle = 0UL,
    kGaResultOk = 1UL,
    kGaResultUnarmed = 2UL,
    kGaResultBadNonce = 3UL,
    kGaResultRateLimited = 4UL,
    kGaResultInvalidBuf = 5UL,
    kGaResultRejected = 6UL,
    kGaResultStop = 7UL,

    kGaVerbOpen = 1U,
    kGaVerbQuit = 2U,
    kGaVerbActivate = 3U,
    kGaVerbListFinderWindows = 4U,
    kGaVerbGetFinderSelection = 5U,
    kGaVerbRead = 6U,
    kGaVerbRunScript = 7U,
    kGaVerbTestWork = 23U,              /* NS_GUEST_AGENT_TEST_VERB builds only */

    /* What this build supports, sent with every poll: 'C', then one bit per verb id. Add the bit
     * when adding a verb: the host refuses a verb whose bit is missing and never sends it. */
    kGaPollCaps = 0x43000000UL |
                  (1UL << kGaVerbOpen) | (1UL << kGaVerbQuit) | (1UL << kGaVerbActivate) |
#ifdef NS_FINDER_SELECTION_SPIKE
                  (1UL << kGaVerbGetFinderSelection) |
#endif
#ifdef NS_GUEST_AGENT_TEST_VERB
                  (1UL << kGaVerbTestWork) |
#endif
                  (1UL << kGaVerbListFinderWindows) | (1UL << kGaVerbRead) |
                  (1UL << kGaVerbRunScript),
    kGaMaxSelection = 32U,

    kGaOpenApp = 0U,
    kGaOpenDoc = 1U,

    kGaBufMaxLen = 2048U,
    kGaReqHeaderLen = 16U,
    kGaLongHeaderLen = 4U,        /* total content length, in a request that may need more */
    kGaMaxScriptSource = 16384U,
    kGaMaxScriptResult = 32768U,
    kGaScriptHeaderLen = 16U,
    kGaScriptStageOk = 0U,
    kGaScriptStageCompile = 1U,
    kGaScriptStageRun = 2U,
    kGaScriptStageDisplay = 3U,
    kGaScriptFlagTruncated = 0x01U,
    kGaScriptFlagBlocked = 0x02U,
    kGaStackReserveBytes = 262144L,
    kGaMinStartFreeMem = 1048576UL, /* refuse new scripts below 1 MB free heap */
    kGaMinRunFreeMem = 262144UL,    /* abort running script below 256 KB free heap */
    kGaScriptGraceTicks = 30UL,     /* ~0.5 s grace before longjmp out of try-wrapped loops */

    kGaOSAComponentType = 'osa ',
    kGaAppleScriptSubtype = 'ascr',
    kGaOSANullScript = 0UL,
    kGaOSAModeNull = 0L,
    kGaOSAModeNeverInteract = 0x00000010L,
    kGaOSAErrorMessage = 'errs',
    kGaOSAErrorNumber = 'errn',
    kGaErrOSAScriptError = -1753,
    kGaErrOSASystemError = -1750,
    kGaErrCFragNoSymbol = -2804,
    kGaErrAEPrivilegeError = -10004,
    kGaSysEventSuite = 'syso',
    kGaAERunScript = 'dsct',
    kGaKeyEventSourceAttr = 'esrc',
    kGaOSAActiveProcInfo = 0x000000E0UL,
    kGaOSASendProcInfo = 0x003FEFE0UL,
    kGaReadResourceFork = 1U,     /* request flag */
    kGaReadMaxEntries = 200U,
    kGaKindFile = 0U,             /* of a folder entry */
    kGaKindFolder = 1U,
    kGaKindAlias = 2U,
    kGaRootDirID = 2L,
    kGaSigHFS = 0x4244U,
    kGaSigHFSPlus = 0x482bU,
    kGaErrWrongVolume = -123,     /* wrgVolTypErr: not a local Mac OS disk */

    kGaCheckTicks = 15UL,         /* 250 ms between checks during long work */
    kGaReplyHeaderLen = 8U,
    kGaMaxWindows = 32U,
    kGaMaxWindowName = 127U,

    kGaIdleSleepTicks = 15UL,     /* 250 ms = 4 Hz idle WaitNextEvent cadence */
    kGaUnarmedSleepTicks = 60UL,  /* 1 s cadence while host channel is unarmed */
    kGaActiveSleepTicks = 2UL,    /* ~33 ms active burst cadence */
    kGaBurstDurationTicks = 120UL,/* 2 s burst window after handling a request */
    kGaAesendTimeoutTicks = 120L, /* Explicit 2 s timeout: NEVER kAEDefaultTimeout */

    kGaOnSystemDisk = -32768,
    kGaDontCreateFolder = false,
    kGaApplicationsFolder = 'apps',
    kGaLaunchDontSwitch = 0x0200,

    kGaAECoreSuite = 'core',
    kGaAEGetData = 'getd',
    kGaFormAbsolutePosition = 'indx',
    kGaFormPropertyID = 'prop',
    kGaClassWindow = 'cwin',
    kGaClassProperty = 'prop',
    kGaPropName = 'pnam',
    kGaPropBounds = 'pbnd',
    kGaPropVisible = 'pvis',
    kGaPropSelection = 'sele',       /* AERegistry.h: pSelection */
    kGaRequestedType = 'rtyp',       /* AERegistry.h: keyAERequestedType */
    kGaAliasList = 'alst',           /* FinderRegistry.h: cAliasList */
    kGaTypeChar = 'TEXT',
    kGaTypeQDRectangle = 'qdrt',
    kGaTypeBoolean = 'bool',
    kGaTypeLongInteger = 'long',
    kGaTypeShortInteger = 'shor',
    kGaKeyErrorNumber = 'errn',
    kGaErrAETimeout = -1712,
    kGaErrAEIllegalIndex = -1719,
    kGaErrAENoSuchObject = -1728,
    kGaErrProcNotFound = -600,

    kGaProcInfo =
        kCStackBased |
        (kFourByteCode << 4) |
        (kFourByteCode << 6) |
        (kFourByteCode << 8) |
        (kFourByteCode << 10) |
        (kFourByteCode << 12) |
        (kFourByteCode << 14) |
        (kFourByteCode << 16)
};

_Static_assert(TARGET_CPU_PPC && sizeof(void *) == 4 && sizeof(UInt32) == 4,
               "Mixed Mode 68k stub requires PPC32 CFM");
_Static_assert(kGaProcInfo == 0x0003fff1UL,
               "kCStackBased | 4B result | six 4B arguments");

static UInt16 g_fe67_stub[] = {
    0x2f02,         /* move.l d2,-(sp) */
    0x2f03,         /* move.l d3,-(sp) */
    0x202f, 0x000c, /* move.l 12(sp),d0 -> in_d0 */
    0x222f, 0x0010, /* move.l 16(sp),d1 -> in_d1 */
    0x242f, 0x0014, /* move.l 20(sp),d2 -> in_d2 */
    0x262f, 0x0018, /* move.l 24(sp),d3 -> in_d3 */
    0x2f2f, 0x001c, /* move.l 28(sp),-(sp) -> pstr */
    0x42a7,         /* clr.l  -(sp) -> dummy return slot */
    0xfe67,         /* M68K_EMUL_OP_DEBUG_STR */
    0x508f,         /* addq.l #8,sp */
    0x226f, 0x0020, /* movea.l 32(sp),a1 -> out_regs */
    0x22c0,         /* move.l d0,(a1)+ */
    0x22c1,         /* move.l d1,(a1)+ */
    0x22c2,         /* move.l d2,(a1)+ */
    0x22c3,         /* move.l d3,(a1)+ */
    0x261f,         /* move.l (sp)+,d3 */
    0x241f,         /* move.l (sp)+,d2 */
    0x4e75          /* rts */
};

static UniversalProcPtr g_fe67_upp = NULL;
static Boolean g_should_quit = false;
static char g_nonce[33];
static Boolean g_has_nonce = false;

static UInt16 read_be16(const unsigned char *p)
{
    return (UInt16)(((UInt16)p[0] << 8) | p[1]);
}

static UInt32 read_be32(const unsigned char *p)
{
    return ((UInt32)p[0] << 24) |
           ((UInt32)p[1] << 16) |
           ((UInt32)p[2] << 8) |
           (UInt32)p[3];
}

static void write_be16(unsigned char *p, UInt16 v)
{
    p[0] = (unsigned char)((v >> 8) & 0xffU);
    p[1] = (unsigned char)(v & 0xffU);
}

static void write_be32(unsigned char *p, UInt32 v)
{
    p[0] = (unsigned char)((v >> 24) & 0xffU);
    p[1] = (unsigned char)((v >> 16) & 0xffU);
    p[2] = (unsigned char)((v >> 8) & 0xffU);
    p[3] = (unsigned char)(v & 0xffU);
}

static void call_0xfe67(UInt32 d0, UInt32 d1, UInt32 d2, UInt32 d3,
                        const char *cstr, UInt32 out_regs[4])
{
    Str255 pstr;
    out_regs[0] = out_regs[1] = out_regs[2] = out_regs[3] = 0UL;
    if (g_fe67_upp == NULL || !gt_host_present()) return;
    gt_cstr_to_pstr(cstr, pstr);
    (void)CallUniversalProc(g_fe67_upp, (ProcInfoType)kGaProcInfo,
                            d0, d1, d2, d3, pstr, out_regs);
}

/* Long requests and replies (#353). One request runs at a time, so its state is global.
 *
 * The one buffer holds the request first and then each piece of the reply, so a verb must be done
 * with the request bytes before it sends. Any answer from the host except OK means stop: the request
 * was cancelled, ran out of time, or belongs to a session that is over. */
static unsigned char *g_buf = NULL;
static UInt32 g_seq = 0UL;
static UInt32 g_fill = 0UL;       /* reply bytes waiting in the buffer */
static UInt32 g_sent = 0UL;       /* reply bytes the host has */
static UInt32 g_next_check = 0UL;

static UInt32 transfer(const char *word, Boolean has_off, UInt32 off, UInt32 len, UInt32 regs[4])
{
    char cmd[128];
    char where[24];

    where[0] = '\0';
    if (has_off) snprintf(where, sizeof where, " off=%lu", (unsigned long)off);
    snprintf(cmd, sizeof cmd, "[SHEEPSTATION-AGENT]%s seq=%lu%s nonce=%s",
             word, (unsigned long)g_seq, where, g_nonce);
    call_0xfe67(kGaProtoMagic, len > 0UL ? (UInt32)(uintptr_t)g_buf : 0UL, len, g_seq, cmd, regs);
    return regs[0];
}

/* Call often during long work. Optionally returns host's remaining ms (regs[1]). */
static OSErr check_host_status(Boolean force, UInt32 *out_rem_ms)
{
    UInt32 regs[4];

    if (g_should_quit) return userCanceledErr;
    if (!force && (long)(TickCount() - g_next_check) < 0) return noErr;
    g_next_check = TickCount() + kGaCheckTicks;
    if (transfer("check", false, 0UL, 0UL, regs) != kGaResultOk) return userCanceledErr;
    if (out_rem_ms != NULL) *out_rem_ms = regs[1];
    return noErr;
}

static OSErr check_continue(void)
{
    return check_host_status(false, NULL);
}

static OSErr send_pending(void)
{
    UInt32 regs[4];

    if (g_fill == 0UL) return noErr;
    if (transfer("part", true, g_sent, g_fill, regs) != kGaResultOk) return userCanceledErr;
    g_sent += g_fill;
    g_fill = 0UL;
    return noErr;
}

static OSErr send_bytes(const void *bytes, UInt32 len)
{
    const unsigned char *p = (const unsigned char *)bytes;

    while (len > 0UL) {
        UInt32 n = kGaBufMaxLen - g_fill;
        if (n > len) n = len;
        memcpy(g_buf + g_fill, p, n);
        g_fill += n;
        p += n;
        len -= n;
        if (g_fill == kGaBufMaxLen) {
            OSErr err = send_pending();
            if (err != noErr) return err;
        }
    }
    return noErr;
}

/* Fetch the whole content of a long request. Uses the buffer. Dispose of the result. */
static OSErr fetch_content(const unsigned char *body, UInt32 body_len, Ptr *out, UInt32 *out_len)
{
    UInt32 total, have;
    Ptr copy;

    if (body_len < kGaLongHeaderLen) return paramErr;
    total = read_be32(body);
    have = body_len - kGaLongHeaderLen;
    if (have > total) return paramErr;
    copy = NewPtr((Size)total);
    if (copy == NULL) return memFullErr;
    memcpy(copy, body + kGaLongHeaderLen, have);
    while (have < total) {
        UInt32 regs[4];

        /* Touch the page first, as before a poll: the host writes to it. */
        *(volatile UInt32 *)(void *)g_buf = 0UL;
        if (transfer("more", true, have, kGaBufMaxLen, regs) != kGaResultOk) {
            DisposePtr(copy);
            return userCanceledErr;
        }
        if (regs[1] != have || regs[2] == 0UL || regs[2] > total - have || regs[2] > kGaBufMaxLen) {
            DisposePtr(copy);
            return paramErr;
        }
        memcpy(copy + have, g_buf, regs[2]);
        have += regs[2];
    }
    *out = copy;
    *out_len = total;
    return noErr;
}

#ifdef NS_GUEST_AGENT_TEST_VERB
/* make-guest-tools-disc.py refuses any program that contains this text. Keep it in step with
 * TEST_BUILD_MARKER there. Volatile, so that the compiler keeps it. */
static const volatile char g_test_build[] = "NS-TEST-BUILD-NOT-FOR-GUEST-TOOLS-DISC";

/* Work for a while, then answer with the text that came in, or with a known pattern. Flag 1 stands for
 * work that never checks: it cannot be stopped. Flag 2 stands for a crash: the agent is gone. */
static OSErr handle_test_work_verb(UInt16 flags, const unsigned char *body, UInt32 body_len)
{
    Ptr content = NULL;
    UInt32 len = 0UL, reply_len, until, i;
    OSErr err = fetch_content(body, body_len, &content, &len);

    if (err != noErr) return err;
    if (len < 8UL || g_test_build[0] != 'N') {
        DisposePtr(content);
        return paramErr;
    }
    until = TickCount() + read_be32((unsigned char *)content) * 60UL / 1000UL;
    reply_len = read_be32((unsigned char *)content + 4);
    while (err == noErr && (long)(TickCount() - until) < 0) {
        EventRecord ev;
        (void)WaitNextEvent(0, &ev, 2UL, NULL);
        if ((flags & 1U) == 0U) err = check_continue();
    }
    if ((flags & 2U) != 0U) ExitToShell();
    if (len > 8UL) {
        if (err == noErr) err = send_bytes(content + 8, len - 8UL);
    } else {
        for (i = 0UL; err == noErr && i < reply_len; ++i) {
            unsigned char c = (unsigned char)(i * 7UL ^ (i >> 8));
            err = send_bytes(&c, 1UL);
        }
    }
    if (err == noErr) err = send_pending();
    DisposePtr(content);
    return err;
}
#endif

/* Look up the disk with this name in the list of mounted ones. That does not touch the disk. */
static OSErr find_volume(const unsigned char *path, UInt16 name_len, HParamBlockRec *pb)
{
    Str255 name, wanted;
    OSErr err;

    if (name_len == 0U || name_len > 27U) return nsvErr;
    name[0] = (unsigned char)(name_len + 1U);
    memcpy(name + 1, path, name_len + 1U); /* with its colon, or it is not a disk name */
    wanted[0] = (unsigned char)name_len;
    memcpy(wanted + 1, path, name_len);

    memset(pb, 0, sizeof *pb);
    pb->volumeParam.ioNamePtr = name;
    pb->volumeParam.ioVolIndex = -1;
    err = PBHGetVInfoSync(pb);
    if (err != noErr) return err;
    pb->volumeParam.ioNamePtr = NULL; /* the name ends with this function */
    return EqualString(name, wanted, false, true) ? noErr : nsvErr;
}

/* Find the disk a path starts with, and refuse any but local HFS and HFS Plus disks. The File Manager
 * itself serves those as file system 0. Shared Folders, file servers and foreign disks have their own
 * number, even where they claim an HFS signature. This looks at the disk only, never at the path. */
static OSErr find_local_volume(const unsigned char *path, UInt16 name_len, short *vref)
{
    HParamBlockRec pb;
    unsigned char parms[32];
    OSErr err = find_volume(path, name_len, &pb);

    if (err != noErr) return err;
    if (pb.volumeParam.ioVFSID != 0 ||
        ((UInt16)pb.volumeParam.ioVSigWord != kGaSigHFS &&
         (UInt16)pb.volumeParam.ioVSigWord != kGaSigHFSPlus)) {
        return kGaErrWrongVolume;
    }
    if (gt_is_ejected(&pb)) return volOffLinErr;
    *vref = pb.volumeParam.ioVRefNum;

    memset(&pb, 0, sizeof pb);
    memset(parms, 0, sizeof parms);
    pb.ioParam.ioVRefNum = *vref;
    pb.ioParam.ioBuffer = (Ptr)parms;
    pb.ioParam.ioReqCount = sizeof parms;
    /* Bytes 10 to 13 are vMServerAdr, set for a disk on a server. */
    if (PBHGetVolParmsSync(&pb) == noErr && read_be32(parms + 10) != 0UL) return kGaErrWrongVolume;
    return noErr;
}

static Boolean is_folder(const CInfoPBRec *info)
{
    return (info->hFileInfo.ioFlAttrib & 0x10) != 0;
}

static Boolean is_alias(const CInfoPBRec *info)
{
    return !is_folder(info) && (info->hFileInfo.ioFlFndrInfo.fdFlags & 0x8000) != 0;
}

/* Type, creator, both sizes and the date, as the header and the folder entries hold them. */
static void write_info(unsigned char *p, const CInfoPBRec *info)
{
    if (is_folder(info)) {
        memset(p, 0, 16);
        write_be32(p + 16, info->dirInfo.ioDrMdDat);
        return;
    }
    write_be32(p, info->hFileInfo.ioFlFndrInfo.fdType);
    write_be32(p + 4, info->hFileInfo.ioFlFndrInfo.fdCreator);
    write_be32(p + 8, (UInt32)info->hFileInfo.ioFlLgLen);
    write_be32(p + 12, (UInt32)info->hFileInfo.ioFlRLgLen);
    write_be32(p + 16, info->hFileInfo.ioFlMdDat);
}

static OSErr read_folder(short vref, long dir_id, const CInfoPBRec *folder, UInt32 offset, UInt32 limit)
{
    unsigned char header[24];
    UInt32 i;
    OSErr err;

    memset(header, 0, sizeof header);
    header[0] = 1U;
    write_info(header + 4, folder);
    write_be32(header + 12, folder->dirInfo.ioDrNmFls);
    err = send_bytes(header, sizeof header);
    if (limit > kGaReadMaxEntries) limit = kGaReadMaxEntries;
    /* ioFDirIndex ends at 32,767, so a page past that is short or empty. The host knows the limit too
     * and says that the folder is too large. */
    if (offset > 32767UL) offset = 32767UL;
    if (limit > 32767UL - offset) limit = 32767UL - offset;
    for (i = 1UL; err == noErr && i <= limit; ++i) {
        CInfoPBRec info;
        Str255 name;
        unsigned char entry[22];

        memset(&info, 0, sizeof info);
        info.hFileInfo.ioNamePtr = name;
        info.hFileInfo.ioVRefNum = vref;
        info.hFileInfo.ioDirID = dir_id;
        info.hFileInfo.ioFDirIndex = (short)(offset + i);
        err = PBGetCatInfoSync(&info);
        if (err == fnfErr) {
            err = noErr;
            break;
        }
        if (err != noErr) break;
        entry[0] = is_folder(&info) ? kGaKindFolder : is_alias(&info) ? kGaKindAlias : kGaKindFile;
        entry[1] = name[0];
        write_info(entry + 2, &info);
        err = send_bytes(entry, sizeof entry);
        if (err == noErr) err = send_bytes(name + 1, name[0]);
        if (err == noErr) err = check_continue();
    }
    return err;
}

static OSErr read_file(const FSSpec *spec, const CInfoPBRec *info, UInt16 flags, UInt32 offset, UInt32 limit)
{
    unsigned char header[24];
    CInfoPBRec after;
    Str255 name;
    UInt32 left;
    short ref = 0;
    Boolean opened = false;
    OSErr err;

    memset(header, 0, sizeof header);
    header[0] = 2U;
    header[1] = is_alias(info) ? 1U : 0U;
    write_info(header + 4, info);
    err = send_bytes(header, sizeof header);

    left = (UInt32)(flags == kGaReadResourceFork ? info->hFileInfo.ioFlRLgLen : info->hFileInfo.ioFlLgLen);
    left = offset < left ? left - offset : 0UL;
    if (left > limit) left = limit;
    if (err == noErr && left > 0UL) {
        err = flags == kGaReadResourceFork ? HOpenRF(spec->vRefNum, spec->parID, spec->name, fsRdPerm, &ref)
                                           : HOpenDF(spec->vRefNum, spec->parID, spec->name, fsRdPerm, &ref);
        opened = err == noErr;
        if (err == noErr) err = SetFPos(ref, fsFromStart, (long)offset);
    }
    while (err == noErr && left > 0UL) {
        long count = (long)(kGaBufMaxLen - g_fill);
        if ((UInt32)count > left) count = (long)left;
        /* A short read gives eofErr: the file has shrunk since we looked. */
        err = FSRead(ref, &count, g_buf + g_fill);
        if (err != noErr) break;
        g_fill += (UInt32)count;
        left -= (UInt32)count;
        if (g_fill == kGaBufMaxLen) err = send_pending();
    }
    if (opened) (void)FSClose(ref);
    if (err != noErr) return err;

    /* The sizes and date above must belong to the bytes sent. */
    memset(&after, 0, sizeof after);
    memcpy(name, spec->name, sizeof spec->name);
    after.hFileInfo.ioNamePtr = name;
    after.hFileInfo.ioVRefNum = spec->vRefNum;
    after.hFileInfo.ioDirID = spec->parID;
    err = PBGetCatInfoSync(&after);
    if (err == noErr && (after.hFileInfo.ioFlMdDat != info->hFileInfo.ioFlMdDat ||
                         after.hFileInfo.ioFlLgLen != info->hFileInfo.ioFlLgLen ||
                         after.hFileInfo.ioFlRLgLen != info->hFileInfo.ioFlRLgLen)) {
        err = fBsyErr;
    }
    return err;
}

/* List a folder or read part of a file (#353). Nothing here writes to a disk or follows an alias. */
static OSErr handle_read_verb(UInt16 flags, const unsigned char *body, UInt32 body_len)
{
    unsigned char path[256];
    CInfoPBRec info;
    FSSpec spec;
    Str255 name;
    UInt32 offset, limit;
    UInt16 path_len, colon;
    short vref = 0;
    OSErr err;

    /* Always one packet: the total length, then offset, limit, and the path with its length. */
    if (flags > kGaReadResourceFork || body_len < kGaLongHeaderLen + 9U ||
        read_be32(body) != body_len - kGaLongHeaderLen) {
        return paramErr;
    }
    body += kGaLongHeaderLen;
    offset = read_be32(body);
    limit = read_be32(body + 4);
    path_len = body[8];
    if (path_len == 0U || (UInt32)path_len + 9U != body_len - kGaLongHeaderLen ||
        offset > 0x7fffffffUL || limit == 0UL || limit > 65536UL) {
        return paramErr;
    }
    memcpy(path, body + 9, path_len); /* the reply will use the buffer */
    for (colon = 0U; colon < path_len && path[colon] != ':'; ++colon) {}
    if (colon == path_len) return paramErr;
    err = find_local_volume(path, colon, &vref);
    if (err != noErr) return err;

    /* The rest, from its first colon: a partial path, looked up on that disk only. */
    if (path_len > colon + 1U && path[path_len - 1U] == ':') --path_len;
    name[0] = (unsigned char)(path_len - colon);
    memcpy(name + 1, path + colon, name[0]);
    memset(&info, 0, sizeof info);
    info.hFileInfo.ioVRefNum = vref;
    if (name[0] == 1U) {
        info.hFileInfo.ioDirID = kGaRootDirID;
        info.hFileInfo.ioFDirIndex = -1;
        info.hFileInfo.ioNamePtr = name;
    } else {
        err = FSMakeFSSpec(vref, kGaRootDirID, name, &spec);
        if (err != noErr) return err;
        if (spec.vRefNum != vref) return kGaErrWrongVolume;
        memcpy(name, spec.name, sizeof spec.name);
        info.hFileInfo.ioDirID = spec.parID;
        info.hFileInfo.ioNamePtr = name;
    }
    err = PBGetCatInfoSync(&info);
    if (err != noErr) return err;
    if (is_folder(&info)) {
        err = read_folder(vref, info.dirInfo.ioDrDirID, &info, offset, limit);
    } else {
        err = read_file(&spec, &info, flags, offset, limit);
    }
    return err == noErr ? send_pending() : err;
}

static Boolean another_nsga_running(void)
{
    ProcessSerialNumber me = {0, kCurrentProcess};
    ProcessSerialNumber psn = {0, kNoProcess};
    ProcessInfoRec info;

    while (GetNextProcess(&psn) == noErr) {
        Boolean same = false;
        if (SameProcess(&me, &psn, &same) == noErr && same) continue;
        memset(&info, 0, sizeof info);
        info.processInfoLength = sizeof info;
        if (GetProcessInformation(&psn, &info) == noErr &&
            info.processSignature == kGaCreator) {
            return true;
        }
    }
    return false;
}

static Boolean fetch_host_nonce(void)
{
    char nonce_buf[33];
    unsigned int part;
    unsigned int pos = 0U;

    memset(nonce_buf, 0, sizeof nonce_buf);
    for (part = 0U; part < 3U; ++part) {
        char cmd[48];
        UInt32 regs[4];
        UInt32 want_len = (part < 2U) ? 12UL : 8UL;
        UInt32 want_d0 = kGaNonceMagic | ((UInt32)part << 8) | want_len;
        unsigned int i;

        snprintf(cmd, sizeof cmd, "[SHEEPSTATION-AGENT]nonce part=%u", part);
        call_0xfe67(0UL, 0UL, 0UL, 0UL, cmd, regs);
        if (regs[0] != want_d0) {
            return false;
        }
        for (i = 0U; i < want_len; ++i) {
            unsigned int reg_idx = 1U + (i / 4U);
            unsigned int shift = 24U - 8U * (i % 4U);
            unsigned char ch = (unsigned char)((regs[reg_idx] >> shift) & 0xffU);
            Boolean is_hex = (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
            if (!is_hex) return false;
            nonce_buf[pos++] = (char)ch;
        }
    }
    if (pos != 32U) return false;
    nonce_buf[32] = '\0';
    memcpy(g_nonce, nonce_buf, sizeof g_nonce);
    return true;
}

static Boolean pstr_eq_ci_bytes(ConstStr255Param pstr, const char *bytes, size_t len)
{
    size_t i;
    if (pstr == NULL || pstr[0] != len) return false;
    for (i = 0; i < len; ++i) {
        unsigned char a = pstr[1 + i];
        unsigned char b = (unsigned char)bytes[i];
        if (a >= 'A' && a <= 'Z') a = (unsigned char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = (unsigned char)(b - 'A' + 'a');
        if (a != b) return false;
    }
    return true;
}

static Boolean find_running_target(OSType creator, const char *name_mr, size_t name_len,
                                   ProcessSerialNumber *out_psn, ProcessInfoRec *out_info,
                                   FSSpec *out_spec)
{
    ProcessSerialNumber psn = {0, kNoProcess};
    Str255 pname;
    ProcessInfoRec info;

    while (GetNextProcess(&psn) == noErr) {
        memset(&info, 0, sizeof info);
        memset(pname, 0, sizeof pname);
        info.processInfoLength = sizeof info;
        info.processName = pname;
        info.processAppSpec = out_spec;
        if (GetProcessInformation(&psn, &info) != noErr) continue;
        if (creator != 0 && info.processSignature != creator) continue;
        if (name_len > 0 && !pstr_eq_ci_bytes(pname, name_mr, name_len)) continue;
        if (out_psn != NULL) *out_psn = psn;
        if (out_info != NULL) *out_info = info;
        return true;
    }
    return false;
}

static Boolean find_app_by_name(const char *name_mr, size_t name_len, FSSpec *out_spec)
{
    Str255 pname;
    short vref = 0;
    long dir_id = 0;
    short idx;

    if (name_mr == NULL || name_len == 0 || name_len > 63 || out_spec == NULL) return false;
    pname[0] = (unsigned char)name_len;
    memcpy(pname + 1, name_mr, name_len);

    /* Fast check in Applications (Mac OS 9) and startup disk root first. */
    if (FindFolder(kGaOnSystemDisk, kGaApplicationsFolder, kGaDontCreateFolder,
                   &vref, &dir_id) == noErr) {
        FSSpec cand;
        FInfo finfo;
        if (FSMakeFSSpec(vref, dir_id, pname, &cand) == noErr &&
            FSpGetFInfo(&cand, &finfo) == noErr && finfo.fdType == 'APPL') {
            *out_spec = cand;
            return true;
        }
    }

    /* Catalog search across mounted volumes for APPL matching file name. */
    for (idx = 1; ; ++idx) {
        HParamBlockRec vp;
        Str255 vname;
        FSSpec cand;
        FInfo finfo;
        CSParam pb;
        CInfoPBRec spec1, spec2;
        FSSpec match;
        OSErr err;

        memset(&vp, 0, sizeof vp);
        vp.volumeParam.ioNamePtr = vname;
        vp.volumeParam.ioVolIndex = idx;
        if (PBHGetVInfoSync(&vp) != noErr) break;
        if (gt_is_ejected(&vp)) continue;

        if (FSMakeFSSpec(vp.volumeParam.ioVRefNum, 2, pname, &cand) == noErr &&
            FSpGetFInfo(&cand, &finfo) == noErr && finfo.fdType == 'APPL') {
            *out_spec = cand;
            return true;
        }

        memset(&pb, 0, sizeof pb);
        memset(&spec1, 0, sizeof spec1);
        memset(&spec2, 0, sizeof spec2);
        spec1.hFileInfo.ioNamePtr = pname;
        spec1.hFileInfo.ioFlFndrInfo.fdType = 'APPL';
        spec2.hFileInfo.ioFlFndrInfo.fdType = (OSType)0xFFFFFFFFUL;
        spec1.hFileInfo.ioFlAttrib = 0;
        spec2.hFileInfo.ioFlAttrib = 0x10;
        pb.ioVRefNum = vp.volumeParam.ioVRefNum;
        pb.ioMatchPtr = &match;
        pb.ioReqMatchCount = 1;
        pb.ioSearchBits = kGaFsSBFullName | fsSBFlFndrInfo | fsSBFlAttrib;
        pb.ioSearchInfo1 = &spec1;
        pb.ioSearchInfo2 = &spec2;
        err = PBCatSearchSync((ParmBlkPtr)&pb);
        if ((err == noErr || err == eofErr) && pb.ioActMatchCount > 0 &&
            FSpGetFInfo(&match, &finfo) == noErr && finfo.fdType == 'APPL') {
            *out_spec = match;
            return true;
        }
    }
    return false;
}

/* Creator search across mounted volumes, passing over ejected disks. */
static Boolean find_app_by_creator(OSType creator, FSSpec *out)
{
    short pass, idx;

    for (pass = 0; pass < 2; ++pass) {
        for (idx = 1; ; ++idx) {
            HParamBlockRec vp;
            Str255 vname;

            memset(&vp, 0, sizeof vp);
            vp.volumeParam.ioNamePtr = vname;
            vp.volumeParam.ioVolIndex = idx;
            if (PBHGetVInfoSync(&vp) != noErr) break;
            if (gt_is_ejected(&vp)) continue;
            if (pass == 0 ? gt_find_in_desktop_db(vp.volumeParam.ioVRefNum, creator, out)
                          : gt_find_by_catalog_search(vp.volumeParam.ioVRefNum, creator, out)) {
                return true;
            }
        }
    }
    return false;
}

static Boolean find_app_spec(OSType creator, const char *name_mr, size_t name_len, FSSpec *out_spec)
{
    FSSpec spec;
    if (find_running_target(creator, name_mr, name_len, NULL, NULL, &spec)) {
        *out_spec = spec;
        return true;
    }
    if (creator != 0 && find_app_by_creator(creator, &spec)) {
        if (name_len == 0 || pstr_eq_ci_bytes(spec.name, name_mr, name_len)) {
            *out_spec = spec;
            return true;
        }
    }
    if (name_len > 0 && find_app_by_name(name_mr, name_len, &spec)) {
        if (creator == 0) {
            *out_spec = spec;
            return true;
        }
        FInfo finfo;
        if (FSpGetFInfo(&spec, &finfo) == noErr && finfo.fdCreator == creator) {
            *out_spec = spec;
            return true;
        }
    }
    return false;
}

static OSErr ae_reply_error(AppleEvent *reply)
{
    DescType actual_type = 0;
    Size actual_size = 0;
    SInt32 err_val = 0;
    if (AEGetParamPtr(reply, kGaKeyErrorNumber, kGaTypeLongInteger, &actual_type,
                      (Ptr)&err_val, sizeof err_val, &actual_size) == noErr &&
        actual_size == (Size)sizeof err_val) {
        return (OSErr)err_val;
    }
    return noErr;
}

static OSErr open_doc_explicit_timeout(OSType creator, const FSSpec *app_spec, const FSSpec *doc)
{
    AEAddressDesc target = {typeNull, NULL};
    AppleEvent event = {typeNull, NULL}, reply = {typeNull, NULL};
    ProcessSerialNumber psn;
    Boolean running = false;
    OSErr err;

    if (doc == NULL) return paramErr;
    if (creator != 0) {
        running = find_running_target(creator, NULL, 0, &psn, NULL, NULL);
    }
    if (running) {
        err = AECreateDesc(typeProcessSerialNumber, &psn, sizeof psn, &target);
    } else if (creator != 0 && app_spec == NULL) {
        err = AECreateDesc(typeApplSignature, &creator, sizeof creator, &target);
    } else if (creator != 0) {
        err = AECreateDesc(typeApplSignature, &creator, sizeof creator, &target);
    } else {
        return paramErr;
    }

    if (err == noErr) err = gt_build_open_docs_event(&target, doc, &event);
    if (err == noErr && (running || app_spec == NULL)) {
        /* The Finder may answer by launching an application or passing the document to one, which
         * must end up in front. So bring the Finder forward before it opens the item, not after. */
        Boolean via_finder = (creator == kGaFinderCreator);
        if (running && via_finder) (void)SetFrontProcess(&psn);
        err = AESend(&event, &reply, kAEWaitReply | kAECanSwitchLayer, kAENormalPriority,
                     kGaAesendTimeoutTicks, NULL, NULL);
        if (err == noErr) err = ae_reply_error(&reply);
        if (err == noErr && running && !via_finder) (void)SetFrontProcess(&psn);
    } else if (err == noErr) {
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

static OSErr handle_open_verb(UInt16 flags, const unsigned char *body, size_t body_len)
{
    if (flags == kGaOpenApp) {
        OSType creator;
        size_t name_len;
        const char *name_mr;
        ProcessSerialNumber psn;
        FSSpec app_spec;
        LaunchParamBlockRec lp;
        OSErr err;

        if (body_len < 5U) return paramErr;
        creator = (OSType)read_be32(body);
        name_len = body[4];
        if (name_len > 63U || 5U + name_len != body_len) return paramErr;
        if (creator == 0 && name_len == 0) return paramErr;
        name_mr = (const char *)(body + 5);

        if (find_running_target(creator, name_mr, name_len, &psn, NULL, NULL)) {
            return SetFrontProcess(&psn);
        }
        if (!find_app_spec(creator, name_mr, name_len, &app_spec)) {
            return fnfErr;
        }
        memset(&lp, 0, sizeof lp);
        lp.launchBlockID = extendedBlock;
        lp.launchEPBLength = extendedBlockLen;
        lp.launchControlFlags = launchContinue | launchNoFileFlags;
        lp.launchAppSpec = &app_spec;
        err = LaunchApplication(&lp);
        return err;
    }

    if (flags == kGaOpenDoc) {
        OSType app_creator;
        size_t app_name_len;
        size_t path_len;
        const char *app_name_mr;
        const char *path_mr;
        Str255 p_path;
        FSSpec doc_spec;
        HParamBlockRec volume;
        UInt16 colon;
        OSErr err;

        if (body_len < 6U) return paramErr;
        app_creator = (OSType)read_be32(body);
        app_name_len = body[4];
        path_len = body[5];
        if (app_name_len > 63U || path_len == 0U || path_len > 255U ||
            6U + app_name_len + path_len != body_len) {
            return paramErr;
        }
        app_name_mr = (const char *)(body + 6);
        path_mr = (const char *)(body + 6 + app_name_len);
        if (path_mr[0] == '/' || memchr(path_mr, ':', path_len) == NULL) return paramErr;

        /* Any kind of disk will do here, as long as it is in its drive. */
        for (colon = 0U; path_mr[colon] != ':'; ++colon) {}
        if (find_volume((const unsigned char *)path_mr, colon, &volume) == noErr && gt_is_ejected(&volume)) {
            return volOffLinErr;
        }

        p_path[0] = (unsigned char)path_len;
        memcpy(p_path + 1, path_mr, path_len);
        err = FSMakeFSSpec(0, 0, p_path, &doc_spec);
        if (err != noErr) return err;

        if (app_creator == 0 && app_name_len == 0) {
            return open_doc_explicit_timeout(kGaFinderCreator, NULL, &doc_spec);
        }
        if (app_creator != 0) {
            ProcessSerialNumber psn;
            FSSpec app_spec;
            if (find_running_target(app_creator, app_name_mr, app_name_len, &psn, NULL, NULL)) {
                return open_doc_explicit_timeout(app_creator, NULL, &doc_spec);
            }
            if (!find_app_spec(app_creator, app_name_mr, app_name_len, &app_spec)) {
                return fnfErr;
            }
            return open_doc_explicit_timeout(app_creator, &app_spec, &doc_spec);
        } else {
            FSSpec app_spec;
            FInfo finfo;
            if (!find_app_spec(0, app_name_mr, app_name_len, &app_spec)) {
                return fnfErr;
            }
            err = FSpGetFInfo(&app_spec, &finfo);
            if (err != noErr) return err;
            return open_doc_explicit_timeout(finfo.fdCreator, &app_spec, &doc_spec);
        }
    }

    return paramErr;
}

static OSErr handle_quit_verb(const unsigned char *body, size_t body_len)
{
    OSType creator;
    size_t name_len;
    const char *name_mr;
    ProcessSerialNumber me = {0, kCurrentProcess};
    ProcessSerialNumber psn;
    ProcessInfoRec info;
    Boolean same = false;
    AEAddressDesc target = {typeNull, NULL};
    AppleEvent ev = {typeNull, NULL}, rep = {typeNull, NULL};
    OSErr err;

    if (body_len < 5U) return paramErr;
    creator = (OSType)read_be32(body);
    name_len = body[4];
    if (name_len > 63U || 5U + name_len != body_len) return paramErr;
    if (creator == 0 && name_len == 0) return paramErr;
    name_mr = (const char *)(body + 5);

    if (creator == kGaFinderCreator || creator == kGaCreator) return paramErr;
    if (name_len == 6U && strncasecmp(name_mr, "Finder", 6U) == 0) return paramErr;
    if (name_len == 6U && strncasecmp(name_mr, "System", 6U) == 0) return paramErr;

    if (!find_running_target(creator, name_mr, name_len, &psn, &info, NULL)) {
        return kGaErrProcNotFound;
    }
    if (info.processSignature == kGaFinderCreator || info.processSignature == kGaCreator) {
        return paramErr;
    }
    if (SameProcess(&me, &psn, &same) == noErr && same) {
        return paramErr;
    }
    if ((info.processMode & modeOnlyBackground) != 0) {
        return paramErr;
    }

    err = AECreateDesc(typeProcessSerialNumber, &psn, sizeof psn, &target);
    if (err == noErr) {
        err = AECreateAppleEvent(kCoreEventClass, kAEQuitApplication, &target,
                                 kAutoGenerateReturnID, kAnyTransactionID, &ev);
    }
    if (err == noErr) {
        /* Explicit 120-tick timeout with kAEWaitReply so dirty-document "Save changes?"
         * modal sheets cleanly return -1712 (errAETimeout) instead of wedging. */
        err = AESend(&ev, &rep, kAEWaitReply | kAECanInteract | kAECanSwitchLayer,
                     kAENormalPriority, kGaAesendTimeoutTicks, NULL, NULL);
        if (err == noErr) err = ae_reply_error(&rep);
    }
    AEDisposeDesc(&rep);
    AEDisposeDesc(&ev);
    AEDisposeDesc(&target);
    return err;
}

static OSErr handle_activate_verb(const unsigned char *body, size_t body_len)
{
    OSType creator;
    size_t name_len;
    const char *name_mr;
    ProcessSerialNumber psn;
    ProcessInfoRec info;

    if (body_len < 5U) return paramErr;
    creator = (OSType)read_be32(body);
    name_len = body[4];
    if (name_len > 63U || 5U + name_len != body_len) return paramErr;
    if (creator == 0 && name_len == 0) return paramErr;
    name_mr = (const char *)(body + 5);

    if (!find_running_target(creator, name_mr, name_len, &psn, &info, NULL)) {
        return kGaErrProcNotFound;
    }
    if ((info.processMode & modeOnlyBackground) != 0) {
        return paramErr;
    }
    return SetFrontProcess(&psn);
}

static OSErr query_finder_window_prop(const AEAddressDesc *finder_target,
                                      long win_index,
                                      DescType prop_id,
                                      DescType desired_type,
                                      void *out_buf,
                                      Size max_size,
                                      Size *actual_size)
{
    AEDesc null_desc = {typeNull, NULL};
    AEDesc idx_desc = {typeNull, NULL};
    AEDesc win_spec = {typeNull, NULL};
    AEDesc prop_desc = {typeNull, NULL};
    AEDesc prop_spec = {typeNull, NULL};
    AppleEvent ev = {typeNull, NULL}, rep = {typeNull, NULL};
    DescType actual_type = 0;
    OSErr err;

    err = AECreateDesc(kGaTypeLongInteger, &win_index, sizeof win_index, &idx_desc);
    if (err == noErr) {
        err = CreateObjSpecifier(kGaClassWindow, &null_desc, kGaFormAbsolutePosition,
                                 &idx_desc, false, &win_spec);
    }
    if (err == noErr) {
        err = AECreateDesc(typeType, &prop_id, sizeof prop_id, &prop_desc);
    }
    if (err == noErr) {
        err = CreateObjSpecifier(kGaClassProperty, &win_spec, kGaFormPropertyID,
                                 &prop_desc, false, &prop_spec);
    }
    if (err == noErr) {
        err = AECreateAppleEvent(kGaAECoreSuite, kGaAEGetData, (AEAddressDesc *)finder_target,
                                 kAutoGenerateReturnID, kAnyTransactionID, &ev);
    }
    if (err == noErr) err = AEPutParamDesc(&ev, keyDirectObject, &prop_spec);
    if (err == noErr) {
        err = AESend(&ev, &rep, kAEWaitReply | kAECanSwitchLayer, kAENormalPriority,
                     kGaAesendTimeoutTicks, NULL, NULL);
    }
    if (err == noErr) err = ae_reply_error(&rep);
    if (err == noErr) {
        err = AEGetParamPtr(&rep, keyDirectObject, desired_type, &actual_type,
                            (Ptr)out_buf, max_size, actual_size);
    }
    AEDisposeDesc(&rep);
    AEDisposeDesc(&ev);
    AEDisposeDesc(&prop_spec);
    AEDisposeDesc(&prop_desc);
    AEDisposeDesc(&win_spec);
    AEDisposeDesc(&idx_desc);
    return err;
}

static OSErr handle_list_finder_windows_verb(const unsigned char *body,
                                             size_t body_len,
                                             unsigned char *reply_buf,
                                             UInt32 *out_reply_len)
{
    UInt8 max_windows = kGaMaxWindows;
    ProcessSerialNumber finder_psn;
    AEAddressDesc finder_target = {typeNull, NULL};
    UInt8 count = 0U;
    UInt8 truncated = 0U;
    size_t pos = kGaReplyHeaderLen;
    long idx;
    OSErr err;

    *out_reply_len = 0UL;
    if (body_len != 1U) return paramErr;
    max_windows = body[0];
    if (max_windows == 0U || max_windows > kGaMaxWindows) max_windows = kGaMaxWindows;

    if (!find_running_target(kGaFinderCreator, NULL, 0, &finder_psn, NULL, NULL)) {
        return kGaErrProcNotFound;
    }
    err = AECreateDesc(typeProcessSerialNumber, &finder_psn, sizeof finder_psn, &finder_target);
    if (err != noErr) return err;

    for (idx = 1L; idx <= (long)max_windows; ++idx) {
        char name_buf[kGaMaxWindowName + 1];
        Size name_sz = 0;
        Boolean visible = true;
        Size vis_sz = 0;
        Rect bounds = {0, 0, 0, 0};
        Size bnd_sz = 0;
        UInt8 name_len;

        err = query_finder_window_prop(&finder_target, idx, kGaPropName, kGaTypeChar,
                                       name_buf, sizeof name_buf - 1, &name_sz);
        if (err == kGaErrAEIllegalIndex || err == kGaErrAENoSuchObject) {
            err = noErr;
            break;
        }
        if (err != noErr) {
            AEDisposeDesc(&finder_target);
            return err;
        }
        if (name_sz < 0) name_sz = 0;
        if (name_sz > (Size)kGaMaxWindowName) name_sz = (Size)kGaMaxWindowName;
        name_len = (UInt8)name_sz;

        if (pos + 12U + (size_t)name_len > kGaBufMaxLen) {
            truncated = 1U;
            break;
        }

        if (query_finder_window_prop(&finder_target, idx, kGaPropVisible, kGaTypeBoolean,
                                     &visible, sizeof visible, &vis_sz) != noErr) {
            visible = true;
        }
        if (query_finder_window_prop(&finder_target, idx, kGaPropBounds, kGaTypeQDRectangle,
                                     &bounds, sizeof bounds, &bnd_sz) != noErr) {
            memset(&bounds, 0, sizeof bounds);
        }

        write_be16(reply_buf + pos + 0, (UInt16)(SInt16)idx);
        reply_buf[pos + 2] = visible ? 1U : 0U;
        write_be16(reply_buf + pos + 3, (UInt16)bounds.top);
        write_be16(reply_buf + pos + 5, (UInt16)bounds.left);
        write_be16(reply_buf + pos + 7, (UInt16)bounds.bottom);
        write_be16(reply_buf + pos + 9, (UInt16)bounds.right);
        reply_buf[pos + 11] = name_len;
        if (name_len > 0U) {
            memcpy(reply_buf + pos + 12, name_buf, name_len);
        }
        pos += 12U + (size_t)name_len;
        ++count;
    }

    if (err == noErr && truncated == 0U && count == max_windows) {
        char probe_buf[16];
        Size probe_sz = 0;
        OSErr perr = query_finder_window_prop(&finder_target, (long)max_windows + 1L,
                                              kGaPropName, kGaTypeChar,
                                              probe_buf, sizeof probe_buf, &probe_sz);
        if (perr == noErr) truncated = 1U;
    }

    AEDisposeDesc(&finder_target);

    write_be32(reply_buf + 0, kGaReplyPacketMagic);
    write_be16(reply_buf + 4, kGaPacketVersion);
    reply_buf[6] = count;
    reply_buf[7] = truncated;
    *out_reply_len = (UInt32)pos;
    return noErr;
}

#ifdef NS_FINDER_SELECTION_SPIKE
/* Ask Finder for one selection, not one property per item. Finder can change
 * selection between events. An empty list is meaningful only on success.
 * This cooperative read does not prove which window has keyboard focus. */
static OSErr get_finder_selection(unsigned char *buf, UInt32 *reply_len)
{
    ProcessSerialNumber psn;
    AEAddressDesc target = {typeNull, NULL};
    AEDesc root = {typeNull, NULL}, key = {typeNull, NULL}, spec = {typeNull, NULL};
    AppleEvent ev = {typeNull, NULL}, rep = {typeNull, NULL};
    AEDescList items = {typeNull, NULL};
    DescType prop = kGaPropSelection, requested = kGaAliasList;
    SInt32 count = 0, emitted = 0;
    size_t pos = kGaReplyHeaderLen;
    OSErr err;

    if (!find_running_target(kGaFinderCreator, NULL, 0, &psn, NULL, NULL))
        return kGaErrProcNotFound;
    err = AECreateDesc(typeProcessSerialNumber, &psn, sizeof psn, &target);
    if (err == noErr) err = AECreateDesc(typeType, &prop, sizeof prop, &key);
    if (err == noErr)
        err = CreateObjSpecifier(kGaClassProperty, &root, kGaFormPropertyID, &key, false, &spec);
    if (err == noErr)
        err = AECreateAppleEvent(kGaAECoreSuite, kGaAEGetData, &target,
                                 kAutoGenerateReturnID, kAnyTransactionID, &ev);
    if (err == noErr) err = AEPutParamDesc(&ev, keyDirectObject, &spec);
    if (err == noErr)
        err = AEPutParamPtr(&ev, kGaRequestedType, typeType, &requested, sizeof requested);
    if (err == noErr)
        err = AESend(&ev, &rep, kAEWaitReply | kAENeverInteract, kAENormalPriority,
                     kGaAesendTimeoutTicks, NULL, NULL);
    if (err == noErr) err = ae_reply_error(&rep);
    if (err == noErr) err = AEGetParamDesc(&rep, keyDirectObject, typeAEList, &items);
    if (err == noErr) err = AECountItems(&items, &count);
    if (err == noErr && count < 0) err = paramErr;
    while (err == noErr && emitted < count && emitted < (SInt32)kGaMaxSelection) {
        FSSpec file;
        AEKeyword keyword;
        DescType type;
        Size size;
        err = AEGetNthPtr(&items, emitted + 1, typeFSS, &keyword, &type,
                          &file, sizeof file, &size);
        if (err != noErr) break;
        if (type != typeFSS || size != (Size)sizeof file ||
            file.name[0] == 0 || file.name[0] > 63) {
            err = paramErr;
            break;
        }
        /* GARP records retain volume and parent so duplicate names in
         * different folders cannot silently compare equal. */
        if (pos + 7U + file.name[0] > kGaBufMaxLen) break;
        write_be16(buf + pos, (UInt16)file.vRefNum);
        write_be32(buf + pos + 2, (UInt32)file.parID);
        memcpy(buf + pos + 6, file.name, 1U + file.name[0]);
        pos += 7U + file.name[0];
        ++emitted;
    }
    AEDisposeDesc(&items);
    AEDisposeDesc(&rep);
    AEDisposeDesc(&ev);
    AEDisposeDesc(&spec);
    AEDisposeDesc(&key);
    AEDisposeDesc(&target);
    if (err != noErr) return err;
    write_be32(buf, kGaReplyPacketMagic);
    write_be16(buf + 4, kGaPacketVersion);
    buf[6] = (UInt8)emitted;
    buf[7] = emitted < count;
    *reply_len = (UInt32)pos;
    return noErr;
}

#endif
static pascal OSErr handle_quit_ae(const AppleEvent *ev, AppleEvent *rep, long refcon);

typedef SInt32 OSAError;
typedef UInt32 OSAID;

typedef OSAError (*OSACompileFn)(ComponentInstance, const AEDesc *, SInt32, OSAID *);
typedef OSAError (*OSAExecuteFn)(ComponentInstance, OSAID, OSAID, SInt32, OSAID *);
typedef OSAError (*OSADisplayFn)(ComponentInstance, OSAID, DescType, SInt32, AEDesc *);
typedef OSAError (*OSADisposeFn)(ComponentInstance, OSAID);
typedef OSAError (*OSAScriptErrorFn)(ComponentInstance, OSType, DescType, AEDesc *);
typedef OSAError (*OSASetActiveProcFn)(ComponentInstance, UniversalProcPtr, long);
typedef OSAError (*OSAGetActiveProcFn)(ComponentInstance, UniversalProcPtr *, long *);
typedef OSAError (*OSASetSendProcFn)(ComponentInstance, UniversalProcPtr, long);
typedef OSAError (*OSAGetSendProcFn)(ComponentInstance, UniversalProcPtr *, long *);

static struct {
    Boolean loaded;
    ConnectionID conn;
    OSACompileFn compile;
    OSAExecuteFn execute;
    OSADisplayFn display;
    OSADisposeFn dispose;
    OSAScriptErrorFn script_error;
    OSASetActiveProcFn set_active_proc;
    OSAGetActiveProcFn get_active_proc;
    OSASetSendProcFn set_send_proc;
    OSAGetSendProcFn get_send_proc;
} g_osa;

static jmp_buf g_script_jmp;

static struct {
    Boolean active;
    volatile Boolean jmp_armed;
    Boolean host_stop;
    Boolean oom_stop;
    Boolean stop_timer_started;
    UInt32 stop_start_ticks;
    UInt32 last_wne_ticks;
    UInt32 in_osa_send;
    Boolean blocked;
    char block_msg[160];
    ComponentInstance comp;
    OSAID compiled_id;
    OSAID result_id;
    Ptr source_buf;
    AEDesc source_desc;
    AEDesc result_desc;
    AEDesc err_desc;
    UniversalProcPtr orig_active_proc;
    long orig_active_refcon;
    Boolean has_orig_active;
    UniversalProcPtr orig_send_proc;
    long orig_send_refcon;
    Boolean has_orig_send;
    UniversalProcPtr active_upp;
    UniversalProcPtr send_upp;
    short saved_res;
    Boolean has_saved_res;
} g_script;

static OSErr load_applescript_lib(void)
{
    ConnectionID conn = NULL;
    Ptr main_addr = NULL;
    Str255 err_name;
    SymClass sym_class = 0;
    Ptr sym = NULL;
    OSErr err;

    if (g_osa.loaded) return noErr;

    memset(err_name, 0, sizeof err_name);
    err = GetSharedLibrary((ConstStr63Param)"\pAppleScriptLib",
                           kPowerPCArch, kReferenceCFrag,
                           &conn, &main_addr, err_name);
    if (err != noErr) return err;

#define RESOLVE_OSA_SYM(field, pname)                                       \
    do {                                                                    \
        sym = NULL;                                                         \
        err = FindSymbol(conn, (ConstStr255Param)(pname), &sym, &sym_class);\
        if (err != noErr || sym == NULL) {                                  \
            (void)CloseConnection(&conn);                                   \
            memset(&g_osa, 0, sizeof g_osa);                                \
            return err != noErr ? err : (OSErr)kGaErrCFragNoSymbol;         \
        }                                                                   \
        memcpy(&g_osa.field, &sym, sizeof g_osa.field);                     \
    } while (0)

    RESOLVE_OSA_SYM(compile, "\pOSACompile");
    RESOLVE_OSA_SYM(execute, "\pOSAExecute");
    RESOLVE_OSA_SYM(display, "\pOSADisplay");
    RESOLVE_OSA_SYM(dispose, "\pOSADispose");
    RESOLVE_OSA_SYM(script_error, "\pOSAScriptError");
    RESOLVE_OSA_SYM(set_active_proc, "\pOSASetActiveProc");
    RESOLVE_OSA_SYM(get_active_proc, "\pOSAGetActiveProc");
    RESOLVE_OSA_SYM(set_send_proc, "\pOSASetSendProc");
    RESOLVE_OSA_SYM(get_send_proc, "\pOSAGetSendProc");

#undef RESOLVE_OSA_SYM

    g_osa.conn = conn;
    g_osa.loaded = true;
    return noErr;
}

static pascal OSErr script_active_proc(long refcon)
{
    UInt32 now;
    (void)refcon;

    now = TickCount();
    if (now != g_script.last_wne_ticks) {
        int i;
        g_script.last_wne_ticks = now;
        for (i = 0; i < 4; ++i) {
            EventRecord ev;
            if (!WaitNextEvent(everyEvent, &ev, 0UL, NULL)) break;
            if (ev.what == kHighLevelEvent) {
                (void)AEProcessAppleEvent(&ev);
            }
        }
    }

    if (g_should_quit) {
        g_script.host_stop = true;
        if (!g_script.stop_timer_started) {
            g_script.stop_timer_started = true;
            g_script.stop_start_ticks = now;
        }
    } else if (!g_script.host_stop && check_continue() != noErr) {
        g_script.host_stop = true;
        if (!g_script.stop_timer_started) {
            g_script.stop_timer_started = true;
            g_script.stop_start_ticks = TickCount();
        }
    }

    if (!g_script.oom_stop && (UInt32)FreeMem() < kGaMinRunFreeMem) {
        g_script.oom_stop = true;
        if (!g_script.stop_timer_started) {
            g_script.stop_timer_started = true;
            g_script.stop_start_ticks = TickCount();
        }
    }

    if (g_script.host_stop || g_script.oom_stop) {
        /* Never longjmp while a synchronous AESend is on the stack, or AE
         * transaction state leaks. After the 30-tick grace period outside a
         * send, unwind so try-wrapped infinite loops still stop cleanly. */
        if (g_script.jmp_armed && g_script.in_osa_send == 0UL &&
            (UInt32)(TickCount() - g_script.stop_start_ticks) >= kGaScriptGraceTicks) {
            longjmp(g_script_jmp, 1);
        }
        return userCanceledErr;
    }

    return noErr;
}

/* Clamp an outgoing Apple Event timeout (in 60 Hz ticks) to the host's remaining
 * script budget (in ms). Negative/zero requests cover kAEDefaultTimeout (-1) and
 * kNoTimeOut (-2), which must not outlive the shared script deadline. */
static long clamp_ae_timeout_ticks(long requested, UInt32 rem_ms)
{
    UInt32 secs;
    UInt32 frac_ms;
    UInt32 rem_ticks;

    if (rem_ms == 0UL) return 0L;
    secs = rem_ms / 1000UL;
    frac_ms = rem_ms % 1000UL;
    if (secs > (0x7FFFFFFFUL / 60UL) - 1UL) {
        rem_ticks = 0x7FFFFFFFUL;
    } else {
        rem_ticks = secs * 60UL + (frac_ms * 60UL + 999UL) / 1000UL;
        if (rem_ticks > 0x7FFFFFFFUL) rem_ticks = 0x7FFFFFFFUL;
    }
    if (requested <= 0L || (UInt32)requested > rem_ticks) {
        return (long)rem_ticks;
    }
    return requested;
}

static void mark_script_host_stop(void)
{
    g_script.host_stop = true;
    if (!g_script.stop_timer_started) {
        g_script.stop_timer_started = true;
        g_script.stop_start_ticks = TickCount();
    }
}

static pascal OSErr script_send_proc(const AppleEvent *theAppleEvent,
                                     AppleEvent *reply,
                                     AESendMode sendMode,
                                     AESendPriority sendPriority,
                                     long timeOutInTicks,
                                     IdleUPP idleProc,
                                     EventFilterUPP filterProc,
                                     long refcon)
{
    DescType actual_type = 0;
    Size actual_size = 0;
    OSType ev_class = 0;
    OSType ev_id = 0;
    UInt32 rem_ms = 0UL;
    long clamped_ticks;
    OSErr err;
    (void)refcon;

    if (theAppleEvent != NULL &&
        AEGetAttributePtr((AppleEvent *)theAppleEvent, keyEventClassAttr, typeType,
                          &actual_type, &ev_class, sizeof ev_class, &actual_size) == noErr &&
        AEGetAttributePtr((AppleEvent *)theAppleEvent, keyEventIDAttr, typeType,
                          &actual_type, &ev_id, sizeof ev_id, &actual_size) == noErr) {
        if (ev_class == kGaSysEventSuite && ev_id == kGaAERunScript) {
            g_script.blocked = true;
            snprintf(g_script.block_msg, sizeof g_script.block_msg,
                     "run script ('syso'/'dsct') is blocked by SheepStation Agent; inline the script text instead");
            return (OSErr)kGaErrAEPrivilegeError;
        }
        if (ev_class == kCoreEventClass && ev_id == kAEQuitApplication) {
            Boolean targets_self = false;
            ProcessSerialNumber target_psn;
            ProcessSerialNumber self_psn;
            OSType target_sig = 0;

            if (AEGetAttributePtr((AppleEvent *)theAppleEvent, keyAddressAttr,
                                  typeProcessSerialNumber, &actual_type,
                                  &target_psn, sizeof target_psn, &actual_size) == noErr &&
                actual_size == (Size)sizeof target_psn) {
                Boolean same = false;
                if (target_psn.highLongOfPSN == 0UL &&
                    target_psn.lowLongOfPSN == (UInt32)kCurrentProcess) {
                    targets_self = true;
                } else if (GetCurrentProcess(&self_psn) == noErr &&
                           SameProcess(&target_psn, &self_psn, &same) == noErr &&
                           same) {
                    targets_self = true;
                }
            }
            if (!targets_self &&
                AEGetAttributePtr((AppleEvent *)theAppleEvent, keyAddressAttr,
                                  typeApplSignature, &actual_type,
                                  &target_sig, sizeof target_sig, &actual_size) == noErr &&
                actual_size == (Size)sizeof target_sig &&
                target_sig == kGaCreator) {
                targets_self = true;
            }
            if (targets_self) {
                g_script.blocked = true;
                snprintf(g_script.block_msg, sizeof g_script.block_msg,
                         "SheepStation Agent cannot quit itself via script");
                return (OSErr)kGaErrAEPrivilegeError;
            }
        }
    }

    if (g_should_quit || g_script.host_stop || g_script.oom_stop) {
        return userCanceledErr;
    }
    if (check_host_status(true, &rem_ms) != noErr || rem_ms == 0UL) {
        mark_script_host_stop();
        return userCanceledErr;
    }
    clamped_ticks = clamp_ae_timeout_ticks(timeOutInTicks, rem_ms);
    if (clamped_ticks <= 0L) {
        mark_script_host_stop();
        return userCanceledErr;
    }
    timeOutInTicks = clamped_ticks;

    ++g_script.in_osa_send;
    if (g_script.orig_send_proc != NULL) {
        err = (OSErr)CallUniversalProc(g_script.orig_send_proc,
                                       (ProcInfoType)kGaOSASendProcInfo,
                                       theAppleEvent, reply, sendMode,
                                       sendPriority, timeOutInTicks,
                                       idleProc, filterProc,
                                       g_script.orig_send_refcon);
    } else {
        err = AESend((AppleEvent *)theAppleEvent, reply, sendMode, sendPriority,
                     (int32_t)timeOutInTicks, idleProc, filterProc);
    }
    --g_script.in_osa_send;
    if (err == kGaErrAETimeout && !g_script.host_stop) {
        /* If the host deadline expired while waiting on AESend, flag host_stop
         * so the script reports timed_out cleanly instead of AppleScript -1712. */
        if (check_host_status(true, NULL) != noErr) {
            mark_script_host_stop();
            return userCanceledErr;
        }
    }
    return err;
}

static void cleanup_script_component(void)
{
    g_script.jmp_armed = false;
    g_script.active = false;
    if (g_script.source_buf != NULL) {
        DisposePtr(g_script.source_buf);
        g_script.source_buf = NULL;
    }
    if (g_script.source_desc.dataHandle != NULL) {
        AEDisposeDesc(&g_script.source_desc);
        g_script.source_desc.descriptorType = typeNull;
        g_script.source_desc.dataHandle = NULL;
    }
    if (g_script.comp != NULL) {
        if (g_script.result_id != kGaOSANullScript) {
            (void)g_osa.dispose(g_script.comp, g_script.result_id);
            g_script.result_id = kGaOSANullScript;
        }
        if (g_script.compiled_id != kGaOSANullScript) {
            (void)g_osa.dispose(g_script.comp, g_script.compiled_id);
            g_script.compiled_id = kGaOSANullScript;
        }
        if (g_script.has_orig_active) {
            (void)g_osa.set_active_proc(g_script.comp, g_script.orig_active_proc,
                                        g_script.orig_active_refcon);
            g_script.has_orig_active = false;
        }
        if (g_script.has_orig_send) {
            (void)g_osa.set_send_proc(g_script.comp, g_script.orig_send_proc,
                                      g_script.orig_send_refcon);
            g_script.has_orig_send = false;
        }
        (void)CloseComponent(g_script.comp);
        g_script.comp = NULL;
    }
    if (g_script.active_upp != NULL) {
        DisposeRoutineDescriptor(g_script.active_upp);
        g_script.active_upp = NULL;
    }
    if (g_script.send_upp != NULL) {
        DisposeRoutineDescriptor(g_script.send_upp);
        g_script.send_upp = NULL;
    }
    if (g_script.has_saved_res) {
        UseResFile(g_script.saved_res);
        g_script.has_saved_res = false;
    }
}

static OSErr send_script_reply(UInt8 stage, UInt8 flags, SInt32 error_number,
                               const void *text, UInt32 text_len)
{
    unsigned char hdr[kGaScriptHeaderLen];
    OSErr err;

    if (text_len > kGaMaxScriptResult) {
        text_len = kGaMaxScriptResult;
        flags |= kGaScriptFlagTruncated;
    }
    hdr[0] = 'N';
    hdr[1] = 'S';
    hdr[2] = 'G';
    hdr[3] = 'S';
    hdr[4] = stage;
    hdr[5] = flags;
    write_be16(hdr + 6, 0U);
    write_be32(hdr + 8, (UInt32)error_number);
    write_be32(hdr + 12, text_len);

    err = send_bytes(hdr, sizeof hdr);
    if (err == noErr && text_len > 0UL && text != NULL) {
        err = send_bytes(text, text_len);
    }
    if (err == noErr) {
        err = send_pending();
    }
    return err;
}

static OSErr send_script_desc_reply(UInt8 stage, UInt8 flags, SInt32 error_number,
                                    const AEDesc *desc, const char *fallback_text)
{
    if (desc != NULL && desc->dataHandle != NULL) {
        Size sz = GetHandleSize(desc->dataHandle);
        if (sz > 0) {
            OSErr err;
            HLock(desc->dataHandle);
            err = send_script_reply(stage, flags, error_number, *desc->dataHandle, (UInt32)sz);
            HUnlock(desc->dataHandle);
            return err;
        }
    }
    if (fallback_text != NULL) {
        return send_script_reply(stage, flags, error_number, fallback_text,
                                 (UInt32)strlen(fallback_text));
    }
    return send_script_reply(stage, flags, error_number, NULL, 0UL);
}

static void extract_osa_error(ComponentInstance comp, OSAError fallback_err,
                              SInt32 *out_err_num, AEDesc *out_msg_desc)
{
    AEDesc num_desc = {typeNull, NULL};
    SInt32 err_num = (SInt32)fallback_err;

    if (comp != NULL && fallback_err == kGaErrOSAScriptError) {
        if (g_osa.script_error(comp, kGaOSAErrorNumber, kGaTypeLongInteger, &num_desc) == noErr &&
            num_desc.dataHandle != NULL &&
            GetHandleSize(num_desc.dataHandle) >= (Size)sizeof(SInt32)) {
            HLock(num_desc.dataHandle);
            err_num = *(const SInt32 *)(*num_desc.dataHandle);
            HUnlock(num_desc.dataHandle);
        }
        AEDisposeDesc(&num_desc);

        if (out_msg_desc != NULL) {
            if (g_osa.script_error(comp, kGaOSAErrorMessage, kGaTypeChar, out_msg_desc) != noErr) {
                AEDisposeDesc(out_msg_desc);
                out_msg_desc->descriptorType = typeNull;
                out_msg_desc->dataHandle = NULL;
            }
        }
    }
    if (err_num == 0L) {
        err_num = (fallback_err != 0L) ? (SInt32)fallback_err : -1L;
    }
    *out_err_num = err_num;
}

static OSErr handle_run_script_verb(UInt16 flags, const unsigned char *body, UInt32 body_len)
{
    static const char kLowMemStartMsg[] =
        "Insufficient free memory in SheepStation Agent (< 1 MB); restart SheepStation Agent";
    static const char kLowMemRunMsg[] =
        "Insufficient free memory during script execution (< 256 KB); restart SheepStation Agent";
    UInt32 total;
    Ptr source_buf = NULL;
    UInt32 source_len = 0UL;
    short saved_res;
    ComponentInstance comp = NULL;
    OSAError osa_err;
    SInt32 err_num = 0L;
    OSErr err;
    char msg[160];

    if (flags != 0U || body_len < kGaLongHeaderLen) return paramErr;
    total = read_be32(body);
    if (total == 0UL || total > kGaMaxScriptSource) return paramErr;

    if ((UInt32)FreeMem() < kGaMinStartFreeMem) {
        return send_script_reply(kGaScriptStageCompile, 0U, (SInt32)memFullErr,
                                 kLowMemStartMsg, (UInt32)strlen(kLowMemStartMsg));
    }

    err = fetch_content(body, body_len, &source_buf, &source_len);
    if (err == memFullErr) {
        return send_script_reply(kGaScriptStageCompile, 0U, (SInt32)memFullErr,
                                 kLowMemStartMsg, (UInt32)strlen(kLowMemStartMsg));
    }
    if (err != noErr) return err;

    saved_res = CurResFile();
    err = load_applescript_lib();
    if (err != noErr) {
        DisposePtr(source_buf);
        UseResFile(saved_res);
        snprintf(msg, sizeof msg, "AppleScriptLib unavailable (error %d)", (int)err);
        return send_script_reply(kGaScriptStageCompile, 0U, (SInt32)err,
                                 msg, (UInt32)strlen(msg));
    }

    comp = OpenDefaultComponent(kGaOSAComponentType, kGaAppleScriptSubtype);
    if (comp == NULL) {
        DisposePtr(source_buf);
        UseResFile(saved_res);
        snprintf(msg, sizeof msg, "AppleScript component unavailable");
        return send_script_reply(kGaScriptStageCompile, 0U, (SInt32)kGaErrOSASystemError,
                                 msg, (UInt32)strlen(msg));
    }

    memset(&g_script, 0, sizeof g_script);
    g_script.active = true;
    g_script.last_wne_ticks = TickCount();
    g_script.comp = comp;
    g_script.compiled_id = kGaOSANullScript;
    g_script.result_id = kGaOSANullScript;
    g_script.source_buf = source_buf;
    g_script.saved_res = saved_res;
    g_script.has_saved_res = true;

    g_script.has_orig_active =
        (g_osa.get_active_proc(comp, &g_script.orig_active_proc,
                               &g_script.orig_active_refcon) == noErr);
    g_script.has_orig_send =
        (g_osa.get_send_proc(comp, &g_script.orig_send_proc,
                             &g_script.orig_send_refcon) == noErr);

    g_script.active_upp = NewRoutineDescriptor((ProcPtr)script_active_proc,
                                               (ProcInfoType)kGaOSAActiveProcInfo,
                                               GetCurrentArchitecture());
    g_script.send_upp = NewRoutineDescriptor((ProcPtr)script_send_proc,
                                             (ProcInfoType)kGaOSASendProcInfo,
                                             GetCurrentArchitecture());
    if (g_script.active_upp == NULL || g_script.send_upp == NULL) {
        cleanup_script_component();
        return send_script_reply(kGaScriptStageCompile, 0U, (SInt32)memFullErr,
                                 kLowMemStartMsg, (UInt32)strlen(kLowMemStartMsg));
    }

    (void)g_osa.set_active_proc(comp, g_script.active_upp, 0L);
    (void)g_osa.set_send_proc(comp, g_script.send_upp, 0L);

    err = AECreateDesc(kGaTypeChar, source_buf, (Size)source_len, &g_script.source_desc);
    DisposePtr(source_buf);
    g_script.source_buf = NULL;
    if (err != noErr) {
        cleanup_script_component();
        snprintf(msg, sizeof msg, "Failed to allocate script source descriptor (%d)", (int)err);
        return send_script_reply(kGaScriptStageCompile, 0U, (SInt32)err,
                                 msg, (UInt32)strlen(msg));
    }

    osa_err = g_osa.compile(comp, &g_script.source_desc, kGaOSAModeNeverInteract,
                            &g_script.compiled_id);
    AEDisposeDesc(&g_script.source_desc);
    g_script.source_desc.descriptorType = typeNull;
    g_script.source_desc.dataHandle = NULL;
    if (g_script.host_stop || g_should_quit) {
        cleanup_script_component();
        return userCanceledErr;
    }
    if (g_script.oom_stop) {
        cleanup_script_component();
        return send_script_reply(kGaScriptStageRun, 0U, (SInt32)memFullErr,
                                 kLowMemRunMsg, (UInt32)strlen(kLowMemRunMsg));
    }
    if (osa_err != noErr) {
        extract_osa_error(comp, osa_err, &err_num, &g_script.err_desc);
        cleanup_script_component();
        snprintf(msg, sizeof msg, "AppleScript compile error (%ld)", (long)err_num);
        err = send_script_desc_reply(kGaScriptStageCompile, 0U, err_num,
                                     &g_script.err_desc, msg);
        AEDisposeDesc(&g_script.err_desc);
        return err;
    }

    if (setjmp(g_script_jmp) != 0) {
        g_script.jmp_armed = false;
        if (g_script.result_desc.dataHandle != NULL) {
            AEDisposeDesc(&g_script.result_desc);
            g_script.result_desc.descriptorType = typeNull;
            g_script.result_desc.dataHandle = NULL;
        }
        if (g_script.err_desc.dataHandle != NULL) {
            AEDisposeDesc(&g_script.err_desc);
            g_script.err_desc.descriptorType = typeNull;
            g_script.err_desc.dataHandle = NULL;
        }
        cleanup_script_component();
        if (g_script.host_stop || g_should_quit) {
            return userCanceledErr;
        }
        if (g_script.oom_stop) {
            return send_script_reply(kGaScriptStageRun, 0U, (SInt32)memFullErr,
                                     kLowMemRunMsg, (UInt32)strlen(kLowMemRunMsg));
        }
        return userCanceledErr;
    }

    g_script.jmp_armed = true;
    osa_err = g_osa.execute(comp, g_script.compiled_id, kGaOSANullScript,
                            kGaOSAModeNeverInteract, &g_script.result_id);
    g_script.jmp_armed = false;

    if (g_script.host_stop || g_should_quit) {
        cleanup_script_component();
        return userCanceledErr;
    }
    if (g_script.oom_stop) {
        cleanup_script_component();
        return send_script_reply(kGaScriptStageRun, 0U, (SInt32)memFullErr,
                                 kLowMemRunMsg, (UInt32)strlen(kLowMemRunMsg));
    }
    if (osa_err != noErr) {
        extract_osa_error(comp, osa_err, &err_num, &g_script.err_desc);
        cleanup_script_component();
        if (g_script.blocked &&
            (err_num == kGaErrAEPrivilegeError ||
             err_num == (SInt32)errAEEventNotHandled ||
             err_num == kGaErrOSAScriptError)) {
            if (err_num == kGaErrOSAScriptError) err_num = (SInt32)errAEEventNotHandled;
            AEDisposeDesc(&g_script.err_desc);
            return send_script_reply(kGaScriptStageRun, kGaScriptFlagBlocked, err_num,
                                     g_script.block_msg, (UInt32)strlen(g_script.block_msg));
        }
        snprintf(msg, sizeof msg, "AppleScript runtime error (%ld)", (long)err_num);
        err = send_script_desc_reply(kGaScriptStageRun, 0U, err_num,
                                     &g_script.err_desc, msg);
        AEDisposeDesc(&g_script.err_desc);
        return err;
    }

    if (g_script.result_id == kGaOSANullScript) {
        cleanup_script_component();
        return send_script_reply(kGaScriptStageOk, 0U, 0L, NULL, 0UL);
    }

    g_script.jmp_armed = true;
    osa_err = g_osa.display(comp, g_script.result_id, kGaTypeChar,
                            kGaOSAModeNull, &g_script.result_desc);
    g_script.jmp_armed = false;

    if (g_script.host_stop || g_should_quit) {
        AEDisposeDesc(&g_script.result_desc);
        cleanup_script_component();
        return userCanceledErr;
    }
    if (g_script.oom_stop) {
        AEDisposeDesc(&g_script.result_desc);
        cleanup_script_component();
        return send_script_reply(kGaScriptStageRun, 0U, (SInt32)memFullErr,
                                 kLowMemRunMsg, (UInt32)strlen(kLowMemRunMsg));
    }
    if (osa_err != noErr) {
        AEDisposeDesc(&g_script.result_desc);
        extract_osa_error(comp, osa_err, &err_num, &g_script.err_desc);
        cleanup_script_component();
        snprintf(msg, sizeof msg, "AppleScript display error (%ld)", (long)err_num);
        err = send_script_desc_reply(kGaScriptStageDisplay, 0U, err_num,
                                     &g_script.err_desc, msg);
        AEDisposeDesc(&g_script.err_desc);
        return err;
    }

    cleanup_script_component();
    err = send_script_desc_reply(kGaScriptStageOk, 0U, 0L, &g_script.result_desc, "");
    AEDisposeDesc(&g_script.result_desc);
    return err;
}

static pascal OSErr handle_quit_ae(const AppleEvent *ev, AppleEvent *rep, long refcon)
{
    DescType actual_type = 0;
    Size actual_size = 0;
    UInt8 src_bytes[4];
    SInt32 source = 0;
    Boolean has_source = false;
    (void)rep;
    (void)refcon;

    /* Ignore self-sourced kAEQuitApplication (bare `quit` inside an AppleScript)
     * while allowing external Quit events (kAELocalProcess) from Shut Down / Setup Agent. */
    if (ev != NULL) {
        memset(src_bytes, 0, sizeof src_bytes);
        if (AEGetAttributePtr((AppleEvent *)ev, kGaKeyEventSourceAttr, typeWildCard,
                              &actual_type, src_bytes, sizeof src_bytes, &actual_size) == noErr) {
            if (actual_size == 1) {
                source = (SInt32)src_bytes[0];
                has_source = true;
            } else if (actual_size == 2) {
                source = (SInt32)(SInt16)(((UInt16)src_bytes[0] << 8) | (UInt16)src_bytes[1]);
                has_source = true;
            } else if (actual_size == 4) {
                source = (SInt32)(((UInt32)src_bytes[0] << 24) | ((UInt32)src_bytes[1] << 16) |
                                  ((UInt32)src_bytes[2] << 8) | (UInt32)src_bytes[3]);
                has_source = true;
            }
        }
        if (!has_source) {
            SInt16 short_source = 0;
            if (AEGetAttributePtr((AppleEvent *)ev, kGaKeyEventSourceAttr, kGaTypeShortInteger,
                                  &actual_type, &short_source, sizeof short_source,
                                  &actual_size) == noErr &&
                actual_size == (Size)sizeof short_source) {
                source = (SInt32)short_source;
                has_source = true;
            }
        }
    }

    if (has_source && (source == kAESameProcess || source == kAEDirectCall)) {
        if (g_script.active) {
            g_script.blocked = true;
            snprintf(g_script.block_msg, sizeof g_script.block_msg,
                     "SheepStation Agent cannot quit itself via script");
        }
        return errAEEventNotHandled;
    }

    g_should_quit = true;
    return noErr;
}

static void execute_request_and_reply(unsigned char *buf, UInt32 payload_len, UInt32 expected_seq)
{
    UInt32 magic;
    UInt16 version;
    UInt16 verb_id;
    UInt32 seq;
    UInt16 flags;
    UInt16 body_len;
    const unsigned char *body;
    OSErr oserr = paramErr;
    UInt32 reply_ptr = 0UL;
    UInt32 reply_len = 0UL;
    char reply_cmd[160];
    UInt32 rep_regs[4];

    g_seq = expected_seq;
    g_fill = 0UL;
    g_sent = 0UL;
    g_next_check = TickCount();

    if (payload_len < kGaReqHeaderLen || payload_len > kGaBufMaxLen) {
        snprintf(reply_cmd, sizeof reply_cmd,
                 "[SHEEPSTATION-AGENT]reply seq=%u status=err oserr=%d nonce=%s",
                 (unsigned)expected_seq, (int)paramErr, g_nonce);
        call_0xfe67(kGaProtoMagic, 0UL, 0UL, expected_seq, reply_cmd, rep_regs);
        return;
    }

    magic = read_be32(buf + 0);
    version = read_be16(buf + 4);
    verb_id = read_be16(buf + 6);
    seq = read_be32(buf + 8);
    flags = read_be16(buf + 12);
    body_len = read_be16(buf + 14);
    if (magic != kGaReqPacketMagic || version != kGaPacketVersion ||
        seq != expected_seq || (UInt32)kGaReqHeaderLen + (UInt32)body_len != payload_len) {
        snprintf(reply_cmd, sizeof reply_cmd,
                 "[SHEEPSTATION-AGENT]reply seq=%u status=err oserr=%d nonce=%s",
                 (unsigned)expected_seq, (int)paramErr, g_nonce);
        call_0xfe67(kGaProtoMagic, 0UL, 0UL, expected_seq, reply_cmd, rep_regs);
        return;
    }

    body = buf + kGaReqHeaderLen;
    switch (verb_id) {
        case kGaVerbOpen:
            oserr = handle_open_verb(flags, body, body_len);
            break;
        case kGaVerbQuit:
            oserr = handle_quit_verb(body, body_len);
            break;
        case kGaVerbActivate:
            oserr = handle_activate_verb(body, body_len);
            break;
#ifdef NS_FINDER_SELECTION_SPIKE
        case kGaVerbGetFinderSelection:
            if (flags != 0 || body_len != 0) break;
            oserr = get_finder_selection(buf, &reply_len);
            if (oserr == noErr) reply_ptr = (UInt32)(uintptr_t)buf;
            break;
#endif
        case kGaVerbListFinderWindows: {
            UInt32 out_len = 0UL;
            oserr = handle_list_finder_windows_verb(body, body_len, buf, &out_len);
            if (oserr == noErr && out_len >= kGaReplyHeaderLen && out_len <= kGaBufMaxLen) {
                reply_ptr = (UInt32)(uintptr_t)buf;
                reply_len = out_len;
            }
            break;
        }
        case kGaVerbRead:
            oserr = handle_read_verb(flags, body, body_len);
            reply_len = g_sent;
            break;
        case kGaVerbRunScript:
            oserr = handle_run_script_verb(flags, body, body_len);
            reply_len = g_sent;
            break;
#ifdef NS_GUEST_AGENT_TEST_VERB
        case kGaVerbTestWork:
            oserr = handle_test_work_verb(flags, body, body_len);
            reply_len = g_sent;
            break;
#endif
        default:
            oserr = paramErr;
            break;
    }

    if (oserr == noErr) {
        snprintf(reply_cmd, sizeof reply_cmd,
                 "[SHEEPSTATION-AGENT]reply seq=%u status=ok oserr=0 nonce=%s",
                 (unsigned)seq, g_nonce);
    } else {
        reply_ptr = 0UL;
        reply_len = 0UL;
        snprintf(reply_cmd, sizeof reply_cmd,
                 "[SHEEPSTATION-AGENT]reply seq=%u status=err oserr=%d nonce=%s",
                 (unsigned)seq, (int)oserr, g_nonce);
    }
    call_0xfe67(kGaProtoMagic, reply_ptr, reply_len, seq, reply_cmd, rep_regs);
}

int main(void)
{
    Ptr raw_mem = NULL;
    unsigned char *buf = NULL;
    AEEventHandlerUPP quit_upp = NULL;
    UInt32 burst_until = 0UL;

    /* Host guard FIRST: do nothing on real Macs, QEMU, DingusPPC, or stock SheepShaver. */
    if (!gt_host_present()) {
        ExitToShell();
        return 0;
    }

    /* Reserve a 256 KB stack before expanding the application heap so AppleScript
     * and Scripting Additions do not overflow the default 36 KB PPC stack. */
    SetApplLimit((Ptr)((char *)GetApplLimit() - kGaStackReserveBytes));
    MaxApplZone();
    InitGraf(&qd.thePort);

    if (another_nsga_running()) {
        ExitToShell();
        return 0;
    }

    raw_mem = NewPtrClear(8192);
    if (raw_mem == NULL) {
        ExitToShell();
        return 0;
    }
    buf = (unsigned char *)(((uintptr_t)raw_mem + 0xfffUL) & ~(uintptr_t)0xfffUL);
    g_buf = buf;

    MakeDataExecutable(g_fe67_stub, sizeof g_fe67_stub);
    g_fe67_upp = NewRoutineDescriptor((ProcPtr)g_fe67_stub,
                                      (ProcInfoType)kGaProcInfo,
                                      kM68kISA);
    if (g_fe67_upp == NULL) {
        DisposePtr(raw_mem);
        ExitToShell();
        return 0;
    }

    quit_upp = NewAEEventHandlerUPP(handle_quit_ae);
    if (quit_upp != NULL) {
        (void)AEInstallEventHandler(kCoreEventClass, kAEQuitApplication, quit_upp, 0, false);
    }

    g_has_nonce = fetch_host_nonce();

    while (!g_should_quit) {
        EventRecord ev;
        UInt32 sleep_ticks = kGaIdleSleepTicks;

        if (!g_has_nonce) {
            sleep_ticks = kGaUnarmedSleepTicks;
        } else if ((long)(TickCount() - burst_until) < 0) {
            sleep_ticks = kGaActiveSleepTicks;
        }

        if (WaitNextEvent(everyEvent, &ev, sleep_ticks, NULL)) {
            if (ev.what == kHighLevelEvent) {
                (void)AEProcessAppleEvent(&ev);
            }
        }
        if (g_should_quit) break;

        if (!g_has_nonce) {
            g_has_nonce = fetch_host_nonce();
        }
        if (g_has_nonce) {
            char poll_cmd[80];
            UInt32 regs[4];
            volatile UInt32 *head_w = (volatile UInt32 *)(void *)buf;
            volatile UInt32 *tail_w = (volatile UInt32 *)(void *)(buf + kGaBufMaxLen - 4U);

            /* Mandatory guest write-touch rule: fault in any paged-out VM page and
             * mark R=1, C=1 natively before entering 0xfe67. */
            *head_w = 0UL;
            *tail_w = 0UL;
            __asm__ volatile("" ::: "memory");

            snprintf(poll_cmd, sizeof poll_cmd, "[SHEEPSTATION-AGENT]poll nonce=%s", g_nonce);
            /* SheepStation RC4 and earlier reject a poll with capabilities before touching the
             * buffer or mailbox, so ask again the way they know. */
            call_0xfe67(kGaProtoMagic, (UInt32)(uintptr_t)buf, kGaBufMaxLen, kGaPollCaps, poll_cmd, regs);
            if (regs[0] == kGaResultRejected)
                call_0xfe67(kGaProtoMagic, (UInt32)(uintptr_t)buf, kGaBufMaxLen, 0UL, poll_cmd, regs);

            if (regs[0] == kGaResultOk) {
                execute_request_and_reply(buf, regs[2], regs[1]);
                burst_until = TickCount() + kGaBurstDurationTicks;
            } else if (regs[0] == kGaResultBadNonce) {
                g_has_nonce = fetch_host_nonce();
            } else if (regs[0] == kGaResultUnarmed) {
                g_has_nonce = false;
            }
        }
    }

    if (g_osa.loaded && g_osa.conn != NULL) (void)CloseConnection(&g_osa.conn);
    if (quit_upp != NULL) DisposeAEEventHandlerUPP(quit_upp);
    if (g_fe67_upp != NULL) DisposeRoutineDescriptor(g_fe67_upp);
    DisposePtr(raw_mem);
    ExitToShell();
    return 0;
}
