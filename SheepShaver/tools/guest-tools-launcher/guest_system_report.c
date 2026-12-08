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

/* Apple FL08 (https://developer.apple.com/library/archive/qa/fl/fl08.html):
 * PBHGetVInfo's compatibility counts cannot establish modern volume capacity.
 * XVolumeParam appends two byte totals to HVolumeParam; version replaces its
 * reserved long at offset 24. Apple Files.h and big-endian MacTypes.h define
 * the packed-2 layout below. Retro68's Multiverse.h omits the extended API.
 * This declaration is deliberately limited to this helper's PPC32 CFM target. */
#pragma pack(push, 2)
typedef struct GTVolumeWide { UInt32 hi, lo; } GTVolumeWide;
typedef struct GTXVolumeParam {
    HVolumeParam legacy;
    GTVolumeWide total_bytes;
    GTVolumeWide free_bytes;
} GTXVolumeParam;
#pragma pack(pop)

_Static_assert(TARGET_CPU_PPC && sizeof(void *) == 4, "volume query requires PPC32 CFM");
_Static_assert(__BYTE_ORDER__ == __ORDER_BIG_ENDIAN__, "volume byte totals require big-endian PPC");
_Static_assert(sizeof(long) == 4 && sizeof(UInt32) == 4 && sizeof(OSErr) == 2, "FL07 scalar widths");
_Static_assert(sizeof(HVolumeParam) == 122, "HVolumeParam size");
_Static_assert(__builtin_offsetof(HVolumeParam, ioCompletion) == 12, "completion offset");
_Static_assert(__builtin_offsetof(HVolumeParam, pfiller2) == 24, "XVolumeParam version offset");
_Static_assert(sizeof(GTVolumeWide) == 8, "UnsignedWide size");
_Static_assert(__builtin_offsetof(GTVolumeWide, lo) == 4, "big-endian UnsignedWide low word");
_Static_assert(__builtin_offsetof(GTXVolumeParam, total_bytes) == 122, "total bytes offset");
_Static_assert(__builtin_offsetof(GTXVolumeParam, free_bytes) == 130, "free bytes offset");
_Static_assert(sizeof(GTXVolumeParam) == 138, "XVolumeParam size");

/* Apple FL07 (https://developer.apple.com/library/archive/qa/fl/fl07.html):
 * the synchronous FSDispatch call must describe D0 selector, D1 trap word and
 * A0 parameter pointer as THREE four-byte arguments. Omitting D1 can invoke an
 * asynchronous trap with a stack parameter block. MixedMode.h's register fields
 * start at bit 11 and occupy five bits (size then register) per argument.
 * The import is present in the pinned InterfaceLib, but absent from its header. */
extern long CallOSTrapUniversalProc(UniversalProcPtr trap, ProcInfoType info, ...);
enum {
    kGTXGetVolInfoSelector = 0x0012,
    kGTSupports2TBVolumesBit = 5, /* Apple Gestalt.h: gestaltFSSupports2TBVols */
    kGTVolumeResultInfo = kTwoByteCode << 4,
    kGTVolumeD0Info = (kFourByteCode | (kRegisterD0 << 2)) << 11,
    kGTVolumeD1Info = (kFourByteCode | (kRegisterD1 << 2)) << 16,
    kGTVolumeA0Info = (kFourByteCode | (kRegisterA0 << 2)) << 21,
    kGTVolumeProcInfo = kRegisterBased | kGTVolumeResultInfo |
        kGTVolumeD0Info | kGTVolumeD1Info | kGTVolumeA0Info
};
_Static_assert(kGTVolumeProcInfo == 0x02671822, "FL07 synchronous volume ProcInfo");

typedef struct GTVolumeCapacity {
    OSErr gestalt_error, extended_error;
    long fs_attributes;
    Boolean attempted, available;
    short returned_vref;
    unsigned long long total_bytes, free_bytes;
} GTVolumeCapacity;

/* The pinned Retro68 newlib disables _WANT_IO_LONG_LONG. Passing a 64-bit
 * value to %llu therefore consumes the wrong argument words in the guest even
 * though the host fixture's libc accepts it. Decimal conversion here uses no
 * variadic 64-bit arguments; 20 digits plus NUL cover all unsigned 64-bit values. */
static void volume_bytes_decimal(unsigned long long value, char out[21])
{
    char reversed[20];
    unsigned n = 0, i;
    do {
        reversed[n++] = (char)('0' + value % 10ULL);
        value /= 10ULL;
    } while (value);
    for (i = 0; i < n; ++i) out[i] = reversed[n - i - 1];
    out[n] = '\0';
}

static void query_volume_capacity(short vref, GTVolumeCapacity *out)
{
    GTXVolumeParam xp;
    memset(out, 0, sizeof *out);
    out->gestalt_error = Gestalt(gestaltFSAttr, &out->fs_attributes);
    if (out->gestalt_error != noErr ||
        !(out->fs_attributes & (1UL << kGTSupports2TBVolumesBit))) return;
    memset(&xp, 0, sizeof xp); /* synchronous completion=nil, ioXVersion=0 */
    xp.legacy.ioVRefNum = vref;
    xp.legacy.ioVolIndex = 0; /* query the exact volume just enumerated */
    out->attempted = true;
    out->extended_error = (OSErr)CallOSTrapUniversalProc(
        GetOSTrapAddress(_FSDispatch), kGTVolumeProcInfo,
        (UInt32)kGTXGetVolInfoSelector, (UInt32)_FSDispatch, &xp);
    out->returned_vref = xp.legacy.ioVRefNum;
    if (out->extended_error != noErr) return;
    out->total_bytes = ((unsigned long long)xp.total_bytes.hi << 32) | xp.total_bytes.lo;
    out->free_bytes = ((unsigned long long)xp.free_bytes.hi << 32) | xp.free_bytes.lo;
    out->available = out->returned_vref == vref && out->total_bytes > 0 &&
        out->free_bytes <= out->total_bytes;
}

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
        GTVolumeCapacity capacity;
        OSErr legacy_error;
        char total_text[21], free_text[21];

        memset(&vp, 0, sizeof vp);
        memset(vname, 0, sizeof vname);
        vp.volumeParam.ioNamePtr = vname;
        vp.volumeParam.ioVolIndex = index;
        legacy_error = PBHGetVInfoSync(&vp);
        if (legacy_error != noErr) break;

        gt_pstr_to_cstr(vname, cname, sizeof cname);
        query_volume_capacity(vp.volumeParam.ioVRefNum, &capacity);
        volume_bytes_decimal(capacity.total_bytes, total_text);
        volume_bytes_decimal(capacity.free_bytes, free_text);
        rb_printf(rb, "  - %s (vRef %d): ", cname[0] ? cname : "(unnamed)",
                  (int)vp.volumeParam.ioVRefNum);
        if (capacity.available) {
            rb_printf(rb, "%s bytes free / %s bytes total (PBXGetVolInfoSync)\r",
                      free_text, total_text);
        } else {
            rb_printf(rb, "Capacity unavailable (extended query not qualified)\r");
        }
        /* First live comparison keeps authentic raw inputs, not a second exact
         * capacity claim. Remove this probe detail only after Finder comparison. */
        rb_printf(rb, "    legacy result=%d allocBlocks=%u freeBlocks=%u blockBytes=%lu\r",
                  (int)legacy_error, (unsigned)vp.volumeParam.ioVNmAlBlks,
                  (unsigned)vp.volumeParam.ioVFrBlk, (unsigned long)(UInt32)vp.volumeParam.ioVAlBlkSiz);
        rb_printf(rb, "    Gestalt result=%d fsAttr=0x%08lX; ",
                  (int)capacity.gestalt_error, (unsigned long)capacity.fs_attributes);
        if (capacity.attempted) {
            rb_printf(rb, "extended result=%d vRef=%d; ",
                      (int)capacity.extended_error, (int)capacity.returned_vref);
            if (capacity.extended_error == noErr) {
                rb_printf(rb, "rawFreeBytes=%s rawTotalBytes=%s\r",
                          free_text, total_text);
                rb_printf(rb, "    rawFreeWords=%08lX:%08lX rawTotalWords=%08lX:%08lX\r",
                          (unsigned long)(capacity.free_bytes >> 32),
                          (unsigned long)(UInt32)capacity.free_bytes,
                          (unsigned long)(capacity.total_bytes >> 32),
                          (unsigned long)(UInt32)capacity.total_bytes);
            } else {
                rb_printf(rb, "byte counts unavailable\r");
            }
        } else {
            rb_printf(rb, "extended not queried (capability unavailable)\r");
        }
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
