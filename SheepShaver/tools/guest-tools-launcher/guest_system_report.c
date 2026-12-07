/*
 * "Guest System Report": SheepStation Guest Tools diagnostic utility (#3769).
 *
 * Gathers read-only guest diagnostics (Mac OS version, machine type, Virtual Memory and RAM,
 * main display resolution/depth, Open Transport IP/subnet/router/DNS, mounted volumes, and
 * time zone/DST) and writes "SheepStation System Report.txt" (TEXT/ttxt, classic Mac \r
 * endings) on the Desktop after explicit user confirmation.
 *
 * Open Transport is resolved dynamically at runtime via Code Fragment Manager
 * (GetSharedLibrary + FindSymbol on CarbonLib / OTClientLib / OTClientUtilLib and
 * OTInetClientLib) rather than static import stubs: Retro68's Multiverse.h omits OT
 * headers and libOpenTransportLib.a omits InitOpenTransport / InitOpenTransportInContext,
 * and dynamic lookup lets the tool still launch and record "Unavailable" when OT is
 * absent or disabled.
 */
#include "guest_tools_common.h"
#include <stdarg.h>
#include <stdio.h>

enum { kOnSystemDisk = -32768 };
enum { kDontCreateFolder = false };

/* Universal Interfaces 3.4 OSUtils.h MachineLocation (mac68k alignment). */
#pragma pack(push, 2)
typedef struct MachineLocation {
    Fract latitude;
    Fract longitude;
    union {
        SInt8 dlsDelta;
        long gmtDelta;
    } u;
} MachineLocation;
#pragma pack(pop)

_Static_assert(sizeof(MachineLocation) == 12, "OSUtils.h MachineLocation size");
_Static_assert(__builtin_offsetof(MachineLocation, u) == 8, "OSUtils.h MachineLocation u offset");

extern pascal void ReadLocation(MachineLocation *loc);

/* Universal Interfaces 3.4 OpenTransport.h / OpenTptInternet.h declarations. */
typedef SInt32 OTStatus;
typedef UInt32 OTInitializationFlags;
typedef struct OpaqueOTClientContextPtr *OTClientContextPtr;
typedef UInt32 InetHost;
typedef char InetDomainName[256];

enum {
    kInitOTForApplicationMask = 1,
    kDefaultInetInterface = -1
};

#pragma pack(push, 2)
typedef struct InetInterfaceInfo {
    InetHost fAddress;
    InetHost fNetmask;
    InetHost fBroadcastAddr;
    InetHost fDefaultGatewayAddr;
    InetHost fDNSAddr;
    UInt16 fVersion;
    UInt16 fHWAddrLen;
    UInt8 *fHWAddr;
    UInt32 fIfMTU;
    UInt8 *fReservedPtrs[2];
    InetDomainName fDomainName;
    UInt32 fIPSecondaryCount;
    UInt8 fReserved[252];
} InetInterfaceInfo;
#pragma pack(pop)

_Static_assert(sizeof(InetInterfaceInfo) == 552, "OpenTptInternet.h InetInterfaceInfo size");
_Static_assert(__builtin_offsetof(InetInterfaceInfo, fDNSAddr) == 16, "fDNSAddr offset");
_Static_assert(__builtin_offsetof(InetInterfaceInfo, fDomainName) == 40, "fDomainName offset");
_Static_assert(__builtin_offsetof(InetInterfaceInfo, fIPSecondaryCount) == 296,
               "fIPSecondaryCount offset");

typedef OTStatus (*InitOTInContextFn)(OTInitializationFlags flags,
                                      OTClientContextPtr *outClientContext);
typedef void (*CloseOTInContextFn)(OTClientContextPtr clientContext);
typedef OTStatus (*OTInetGetInterfaceInfoFn)(InetInterfaceInfo *info, SInt32 val);

typedef struct ReportBuf {
    char data[8192];
    size_t len;
    Boolean truncated;
} ReportBuf;

static void rb_printf(ReportBuf *rb, const char *fmt, ...)
{
    va_list ap;
    int n;
    size_t avail;

    if (rb->len >= sizeof rb->data - 1) {
        rb->truncated = true;
        return;
    }
    avail = sizeof rb->data - rb->len;
    va_start(ap, fmt);
    n = vsnprintf(rb->data + rb->len, avail, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if ((size_t)n >= avail) {
        rb->len = sizeof rb->data - 1;
        rb->data[rb->len] = '\0';
        rb->truncated = true;
    } else {
        rb->len += (size_t)n;
    }
}

static void format_ipv4(InetHost addr, char *out, size_t cap)
{
    if (addr == 0) {
        snprintf(out, cap, "None");
        return;
    }
    snprintf(out, cap, "%u.%u.%u.%u",
             (unsigned)((addr >> 24) & 0xFFU),
             (unsigned)((addr >> 16) & 0xFFU),
             (unsigned)((addr >> 8) & 0xFFU),
             (unsigned)(addr & 0xFFU));
}

static Boolean find_symbol_fn(ConnectionID conn, ConstStr255Param name, void **out_fn)
{
    Ptr sym = NULL;
    SymClass sym_class = 0;
    if (FindSymbol(conn, name, &sym, &sym_class) != noErr || sym == NULL) return false;
    *out_fn = (void *)sym;
    return true;
}

static void append_system_info(ReportBuf *rb)
{
    long val = 0;

    rb_printf(rb, "[System]\r");
    if (Gestalt(gestaltSystemVersion, &val) == noErr) {
        int major = (int)(((val >> 12) & 0xF) * 10 + ((val >> 8) & 0xF));
        int minor = (int)((val >> 4) & 0xF);
        int patch = (int)(val & 0xF);
        rb_printf(rb, "Mac OS version: %d.%d.%d (0x%04lX)\r",
                  major, minor, patch, (unsigned long)val);
    } else {
        rb_printf(rb, "Mac OS version: Unavailable\r");
    }

    if (Gestalt(gestaltMachineType, &val) == noErr) {
        rb_printf(rb, "Machine type: %ld\r", val);
    } else {
        rb_printf(rb, "Machine type: Unavailable\r");
    }

    if (Gestalt(gestaltNativeCPUtype, &val) == noErr) {
        rb_printf(rb, "Native CPU type: %ld (0x%lX)\r", val, (unsigned long)val);
    }
    rb_printf(rb, "\r");
}

static void append_memory_info(ReportBuf *rb)
{
    long val = 0;
    OSErr err;

    rb_printf(rb, "[Memory]\r");
    err = Gestalt(gestaltVMAttr, &val);
    if (err == noErr) {
        rb_printf(rb, "Virtual Memory: %s (0x%08lX)\r",
                  (val & gestaltVMPresent) ? "On" : "Off", (unsigned long)val);
    } else if (err == gestaltUndefSelectorErr) {
        rb_printf(rb, "Virtual Memory: Off (selector unavailable)\r");
    } else {
        rb_printf(rb, "Virtual Memory: Unavailable (err %d)\r", (int)err);
    }

    if (Gestalt(gestaltPhysicalRAMSize, &val) == noErr) {
        unsigned long bytes = (unsigned long)val;
        rb_printf(rb, "Physical RAM: %lu MiB (%lu bytes)\r",
                  bytes / (1024UL * 1024UL), bytes);
    } else {
        rb_printf(rb, "Physical RAM: Unavailable\r");
    }

    if (Gestalt(gestaltLogicalRAMSize, &val) == noErr) {
        unsigned long bytes = (unsigned long)val;
        rb_printf(rb, "Logical RAM: %lu MiB (%lu bytes)\r",
                  bytes / (1024UL * 1024UL), bytes);
    } else {
        rb_printf(rb, "Logical RAM: Unavailable\r");
    }
    rb_printf(rb, "\r");
}

static void append_display_info(ReportBuf *rb)
{
    GDHandle gd = GetMainDevice();

    rb_printf(rb, "[Display]\r");
    if (gd != NULL && *gd != NULL) {
        Rect r = (**gd).gdRect;
        int width = (int)(r.right - r.left);
        int height = (int)(r.bottom - r.top);
        if ((**gd).gdPMap != NULL && *(**gd).gdPMap != NULL) {
            int depth = (int)(**(**gd).gdPMap).pixelSize;
            rb_printf(rb, "Main display: %d x %d, %d-bit\r", width, height, depth);
        } else {
            rb_printf(rb, "Main display: %d x %d, depth unavailable\r", width, height);
        }
    } else {
        rb_printf(rb, "Main display: Unavailable\r");
    }
    rb_printf(rb, "\r");
}

static void append_open_transport_info(ReportBuf *rb)
{
    static const unsigned char *const kOTInitLibs[] = {
        (const unsigned char *) "\pCarbonLib",
        (const unsigned char *) "\pOTClientLib",
        (const unsigned char *) "\pOTClientUtilLib"
    };
    ConnectionID utilConn = NULL;
    ConnectionID inetConn = NULL;
    Ptr mainAddr = NULL;
    Str255 errName;
    InitOTInContextFn initOT = NULL;
    CloseOTInContextFn closeOT = NULL;
    OTInetGetInterfaceInfoFn getInfo = NULL;
    OTClientContextPtr otCtx = NULL;
    Boolean ot_inited = false;
    InetInterfaceInfo info;
    size_t i;

    rb_printf(rb, "[Open Transport]\r");

    for (i = 0; i < sizeof kOTInitLibs / sizeof kOTInitLibs[0]; i++) {
        ConnectionID cand = NULL;
        if (GetSharedLibrary(kOTInitLibs[i], kPowerPCArch, kReferenceCFrag,
                             &cand, &mainAddr, errName) == noErr && cand != NULL) {
            if (find_symbol_fn(cand, "\pInitOpenTransportInContext", (void **)&initOT) &&
                find_symbol_fn(cand, "\pCloseOpenTransportInContext", (void **)&closeOT)) {
                utilConn = cand;
                break;
            }
            initOT = NULL;
            closeOT = NULL;
            CloseConnection(&cand);
        }
    }

    if (initOT != NULL && initOT(kInitOTForApplicationMask, &otCtx) == noErr) {
        ot_inited = true;
    }

    if (GetSharedLibrary((ConstStr63Param) "\pOTInetClientLib", kPowerPCArch, kReferenceCFrag,
                         &inetConn, &mainAddr, errName) == noErr &&
        inetConn != NULL &&
        find_symbol_fn(inetConn, "\pOTInetGetInterfaceInfo", (void **)&getInfo)) {
        OTStatus otErr;
        memset(&info, 0, sizeof info);
        otErr = getInfo(&info, kDefaultInetInterface);
        if (otErr != noErr) {
            memset(&info, 0, sizeof info);
            otErr = getInfo(&info, 0);
        }
        if (otErr == noErr) {
            char ip[32], mask[32], router[32], dns[32];
            format_ipv4(info.fAddress, ip, sizeof ip);
            format_ipv4(info.fNetmask, mask, sizeof mask);
            format_ipv4(info.fDefaultGatewayAddr, router, sizeof router);
            format_ipv4(info.fDNSAddr, dns, sizeof dns);
            rb_printf(rb, "Status: Active\r");
            rb_printf(rb, "IP address: %s\r", ip);
            rb_printf(rb, "Subnet mask: %s\r", mask);
            rb_printf(rb, "Default router: %s\r", router);
            rb_printf(rb, "DNS server: %s\r", dns);
            if (info.fDomainName[0] != '\0') {
                char dom[sizeof info.fDomainName + 1];
                size_t n = 0;
                while (n < sizeof info.fDomainName && info.fDomainName[n] != '\0') n++;
                memcpy(dom, info.fDomainName, n);
                dom[n] = '\0';
                rb_printf(rb, "Domain name: %s\r", dom);
            }
        } else {
            rb_printf(rb, "Status: Unavailable (interface err %ld)\r", (long)otErr);
            rb_printf(rb, "IP address: Unavailable\r");
            rb_printf(rb, "Subnet mask: Unavailable\r");
            rb_printf(rb, "Default router: Unavailable\r");
            rb_printf(rb, "DNS server: Unavailable\r");
        }
    } else {
        rb_printf(rb, "Status: Unavailable\r");
        rb_printf(rb, "IP address: Unavailable\r");
        rb_printf(rb, "Subnet mask: Unavailable\r");
        rb_printf(rb, "Default router: Unavailable\r");
        rb_printf(rb, "DNS server: Unavailable\r");
    }

    if (ot_inited && closeOT != NULL) closeOT(otCtx);
    if (inetConn != NULL) CloseConnection(&inetConn);
    if (utilConn != NULL) CloseConnection(&utilConn);
    rb_printf(rb, "\r");
}

static void append_volumes_info(ReportBuf *rb)
{
    short index;
    int count = 0;

    rb_printf(rb, "[Mounted Volumes]\r");
    for (index = 1;; index++) {
        HParamBlockRec vp;
        Str255 vname;
        char cname[256];
        unsigned long long blk_size;
        unsigned long total_mb;
        unsigned long free_mb;

        memset(&vp, 0, sizeof vp);
        memset(vname, 0, sizeof vname);
        vp.volumeParam.ioNamePtr = vname;
        vp.volumeParam.ioVolIndex = index;
        if (PBHGetVInfoSync(&vp) != noErr) break;

        gt_pstr_to_cstr(vname, cname, sizeof cname);
        blk_size = (vp.volumeParam.ioVAlBlkSiz > 0)
                       ? (unsigned long long)(unsigned long)vp.volumeParam.ioVAlBlkSiz
                       : 0ULL;
        total_mb = (unsigned long)(((unsigned long long)vp.volumeParam.ioVNmAlBlks * blk_size) /
                                   (1024ULL * 1024ULL));
        free_mb = (unsigned long)(((unsigned long long)vp.volumeParam.ioVFrBlk * blk_size) /
                                  (1024ULL * 1024ULL));
        rb_printf(rb, "  - %s: %lu MB free / %lu MB total (vRef %d)\r",
                  cname[0] ? cname : "(unnamed)", free_mb, total_mb,
                  (int)vp.volumeParam.ioVRefNum);
        count++;
    }
    if (count == 0) {
        rb_printf(rb, "  (none)\r");
    }
    rb_printf(rb, "\r");
}

static void append_timezone_info(ReportBuf *rb)
{
    MachineLocation loc;
    SInt32 gmt_sec;
    Boolean dst;
    char sign;
    unsigned long abs_sec;
    unsigned long total_min;
    unsigned long hours;
    unsigned long mins;

    memset(&loc, 0, sizeof loc);
    ReadLocation(&loc);

    /* Low 24 bits of gmtDelta are signed seconds east of GMT; high byte holds dlsDelta. */
    gmt_sec = (SInt32)(loc.u.gmtDelta & 0x00FFFFFFL);
    if (gmt_sec & 0x00800000L) {
        gmt_sec |= (SInt32)0xFF000000L;
    }
    dst = (((UInt32)loc.u.gmtDelta >> 24) & 0xFFU) != 0;

    sign = (gmt_sec < 0) ? '-' : '+';
    abs_sec = (gmt_sec < 0) ? (unsigned long)(-gmt_sec) : (unsigned long)gmt_sec;
    total_min = abs_sec / 60UL;
    hours = total_min / 60UL;
    mins = total_min % 60UL;

    rb_printf(rb, "[Time Zone]\r");
    rb_printf(rb, "GMT offset: %ld seconds (%c%02lu:%02lu)\r",
              (long)gmt_sec, sign, hours, mins);
    rb_printf(rb, "Daylight Saving Time: %s\r", dst ? "On" : "Off");
}

static void build_report(ReportBuf *rb)
{
    DateTimeRec dt;

    memset(rb, 0, sizeof *rb);
    memset(&dt, 0, sizeof dt);
    GetTime(&dt);

    rb_printf(rb, "SheepStation Guest System Report\r");
    rb_printf(rb, "Generated: %04d-%02d-%02d %02d:%02d:%02d\r\r",
              (int)dt.year, (int)dt.month, (int)dt.day,
              (int)dt.hour, (int)dt.minute, (int)dt.second);

    append_system_info(rb);
    append_memory_info(rb);
    append_display_info(rb);
    append_open_transport_info(rb);
    append_volumes_info(rb);
    append_timezone_info(rb);

    if (rb->truncated) {
        /* Keep final newline clean even if buffer filled. */
        rb->data[sizeof rb->data - 2] = '\r';
        rb->data[sizeof rb->data - 1] = '\0';
        rb->len = sizeof rb->data - 1;
    }
}

static OSErr write_report_file(const FSSpec *spec, Boolean exists, const char *data, size_t len)
{
    short refNum = 0;
    long count = (long)len;
    OSErr err;
    OSErr closeErr;

    if (exists) {
        err = FSpDelete((FSSpec *)spec);
        if (err != noErr) return err;
    }
    err = FSpCreate((FSSpec *)spec, 'ttxt', 'TEXT', smSystemScript);
    if (err != noErr) return err;

    err = FSpOpenDF((FSSpec *)spec, fsWrPerm, &refNum);
    if (err != noErr) return err;

    err = FSWrite(refNum, &count, data);
    closeErr = FSClose(refNum);
    if (err == noErr && count != (long)len) err = ioErr;
    if (err != noErr) {
        FSpDelete((FSSpec *)spec);
        return err;
    }
    if (closeErr != noErr) return closeErr;
    FlushVol(NULL, spec->vRefNum);
    return noErr;
}

int main(void)
{
    short desktopVRef = 0;
    long desktopDirID = 0;
    FSSpec reportSpec;
    OSErr err;
    Boolean exists = false;
    ReportBuf rb;
    AlertStdAlertParamRec p;
    SInt16 item = 0;

    gt_init_toolbox();

    if (!gt_confirm((ConstStringPtr) "\pSave a read-only SheepStation System Report to your Desktop?",
                    (ConstStringPtr) "\pThis writes \"SheepStation System Report.txt\" with Mac OS, "
                                     "memory, display, network, volume, and time zone details. "
                                     "Nothing else is changed.",
                    (ConstStringPtr) "\pCreate Report",
                    (ConstStringPtr) "\pCancel")) {
        return 0;
    }

    err = FindFolder(kOnSystemDisk, kDesktopFolderType, kDontCreateFolder,
                     &desktopVRef, &desktopDirID);
    if (err != noErr) {
        gt_alert(kAlertStopAlert,
                 (ConstStringPtr) "\pCould not locate the Desktop folder.",
                 NULL);
        return 0;
    }

    err = FSMakeFSSpec(desktopVRef, desktopDirID,
                       (ConstStr255Param) "\pSheepStation System Report.txt", &reportSpec);
    if (err == noErr) {
        exists = true;
        if (!gt_confirm((ConstStringPtr) "\p\"SheepStation System Report.txt\" already exists on your Desktop. Replace it?",
                        (ConstStringPtr) "\pReplacing it overwrites the existing report file.",
                        (ConstStringPtr) "\pReplace",
                        (ConstStringPtr) "\pCancel")) {
            return 0;
        }
    } else if (err != fnfErr) {
        gt_alert(kAlertStopAlert,
                 (ConstStringPtr) "\pCould not prepare the Desktop report file.",
                 NULL);
        return 0;
    }

    build_report(&rb);

    if (write_report_file(&reportSpec, exists, rb.data, rb.len) != noErr) {
        gt_alert(kAlertStopAlert,
                 (ConstStringPtr) "\pCould not write \"SheepStation System Report.txt\" to the Desktop. "
                                  "Check that the startup disk is writable and has free space.",
                 NULL);
        return 0;
    }

    memset(&p, 0, sizeof p);
    p.movable = false;
    p.defaultText = (ConstStringPtr) "\pOpen Report";
    p.cancelText = (ConstStringPtr) "\pDone";
    p.defaultButton = kAlertStdAlertOKButton;
    p.cancelButton = kAlertStdAlertCancelButton;
    p.position = kWindowDefaultPosition;
    StandardAlert(kAlertNoteAlert,
                  (ConstStringPtr) "\pSaved \"SheepStation System Report.txt\" on your Desktop.",
                  (ConstStringPtr) "\pYou can attach this file when reporting an issue or reviewing your Mac's configuration.",
                  &p, &item);
    if (item == kAlertStdAlertOKButton) {
        if (gt_open_in_finder(&reportSpec) != noErr) {
            gt_alert(kAlertCautionAlert,
                     (ConstStringPtr) "\pThe report was saved on the Desktop, but SimpleText could not be opened automatically.",
                     NULL);
        }
    }

    return 0;
}
