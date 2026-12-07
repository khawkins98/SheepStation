/*
 * "Network Check": SheepStation Guest Tools network & SheepSSL bridge diagnostic (#3769).
 *
 * Classic non-Carbon PowerPC CFM application (`add_guest_tool`). Resolves public URL Access
 * and Open Transport symbols at runtime via Code Fragment Manager (`GetSharedLibrary` +
 * `FindSymbol` + `CloseConnection`) so Retro68 builds without CarbonLib or OT headers.
 *
 *   1. Probes http://10.0.2.2:4430/ via URLAccessLib with a 180-tick (~3 s) bounded poll.
 *   2. Initializes Open Transport context if available and queries OTInetGetInterfaceInfo
 *      for IP address, subnet mask, default router, and primary DNS server.
 *   3. Displays a summary StandardAlert with "OK" and "Open TCP/IP" (opens Control Panels:TCP/IP).
 */
#include "guest_tools_common.h"
#include <stdio.h>

enum {
    kOnSystemDisk = -32768,
    kDontCreateFolder = 0,
    kInitOTForApplicationMask = 1,
    kDefaultInetInterface = -1
};

typedef SInt32 OSStatus;
typedef UInt32 InetHost;
typedef char InetDomainName[256];

/* OpenTptInternet.h InetInterfaceInfo (mac68k alignment, 552 bytes). */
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

_Static_assert(sizeof(InetInterfaceInfo) == 552, "OpenTptInternet.h layout");
_Static_assert(__builtin_offsetof(InetInterfaceInfo, fAddress) == 0, "fAddress");
_Static_assert(__builtin_offsetof(InetInterfaceInfo, fNetmask) == 4, "fNetmask");
_Static_assert(__builtin_offsetof(InetInterfaceInfo, fBroadcastAddr) == 8, "fBroadcastAddr");
_Static_assert(__builtin_offsetof(InetInterfaceInfo, fDefaultGatewayAddr) == 12, "fDefaultGatewayAddr");
_Static_assert(__builtin_offsetof(InetInterfaceInfo, fDNSAddr) == 16, "fDNSAddr");
_Static_assert(__builtin_offsetof(InetInterfaceInfo, fVersion) == 20, "fVersion");
_Static_assert(__builtin_offsetof(InetInterfaceInfo, fHWAddrLen) == 22, "fHWAddrLen");
_Static_assert(__builtin_offsetof(InetInterfaceInfo, fHWAddr) == 24, "fHWAddr");
_Static_assert(__builtin_offsetof(InetInterfaceInfo, fIfMTU) == 28, "fIfMTU");
_Static_assert(__builtin_offsetof(InetInterfaceInfo, fReservedPtrs) == 32, "fReservedPtrs");
_Static_assert(__builtin_offsetof(InetInterfaceInfo, fDomainName) == 40, "fDomainName");
_Static_assert(__builtin_offsetof(InetInterfaceInfo, fIPSecondaryCount) == 296, "fIPSecondaryCount");
_Static_assert(__builtin_offsetof(InetInterfaceInfo, fReserved) == 300, "fReserved");

typedef OSStatus (*URLNewReferenceFn)(const char *url, void **urlRef);
typedef OSStatus (*URLOpenFn)(void *urlRef, FSSpec *fileSpec, UInt32 openFlags,
                              void *notifyProc, UInt32 eventRegister, void *userContext);
typedef OSStatus (*URLIdleFn)(void);
typedef OSStatus (*URLGetDataAvailableFn)(void *urlRef, Size *dataSize);
typedef OSStatus (*URLGetErrorFn)(void *urlRef, OSStatus *urlError);
typedef OSStatus (*URLAbortFn)(void *urlRef);
typedef OSStatus (*URLDisposeReferenceFn)(void *urlRef);

typedef OSStatus (*InitOTInContextFn)(UInt32 flags, void **outCtx);
typedef void (*CloseOTInContextFn)(void *ctx);
typedef OSStatus (*OTInetGetInterfaceInfoFn)(InetInterfaceInfo *info, SInt32 val);

static Boolean find_symbol_fn(ConnectionID conn, ConstStr255Param name, void **out_fn)
{
    Ptr sym = NULL;
    SymClass sym_class = 0;
    if (FindSymbol(conn, name, &sym, &sym_class) != noErr || sym == NULL) return false;
    *out_fn = (void *)sym;
    return true;
}

static void format_ipv4(InetHost addr, char *out, size_t cap)
{
    if (addr == 0) {
        snprintf(out, cap, "None");
        return;
    }
    snprintf(out, cap, "%u.%u.%u.%u",
             (unsigned)((addr >> 24) & 0xFF),
             (unsigned)((addr >> 16) & 0xFF),
             (unsigned)((addr >> 8) & 0xFF),
             (unsigned)(addr & 0xFF));
}

static void check_bridge(char *status_out, size_t cap)
{
    ConnectionID conn = NULL;
    Ptr main_addr = NULL;
    Str255 err_name;
    URLNewReferenceFn fn_new = NULL;
    URLOpenFn fn_open = NULL;
    URLIdleFn fn_idle = NULL;
    URLGetDataAvailableFn fn_avail = NULL;
    URLGetErrorFn fn_err = NULL;
    URLAbortFn fn_abort = NULL;
    URLDisposeReferenceFn fn_dispose = NULL;
    void *ref = NULL;
    OSStatus err;
    unsigned long start;

    if (GetSharedLibrary("\pURLAccessLib", kPowerPCArch, kReferenceCFrag,
                         &conn, &main_addr, err_name) != noErr || conn == NULL) {
        snprintf(status_out, cap, "Unavailable (URLAccessLib missing)");
        return;
    }

    if (!find_symbol_fn(conn, "\pURLNewReference", (void **)&fn_new) ||
        !find_symbol_fn(conn, "\pURLOpen", (void **)&fn_open) ||
        !find_symbol_fn(conn, "\pURLIdle", (void **)&fn_idle) ||
        !find_symbol_fn(conn, "\pURLGetDataAvailable", (void **)&fn_avail) ||
        !find_symbol_fn(conn, "\pURLGetError", (void **)&fn_err) ||
        !find_symbol_fn(conn, "\pURLAbort", (void **)&fn_abort) ||
        !find_symbol_fn(conn, "\pURLDisposeReference", (void **)&fn_dispose)) {
        CloseConnection(&conn);
        snprintf(status_out, cap, "Unavailable (URLAccess symbols missing)");
        return;
    }

    err = fn_new("http://10.0.2.2:4430/", &ref);
    if (err != noErr || ref == NULL) {
        CloseConnection(&conn);
        snprintf(status_out, cap, "Unreachable (error %ld)", (long)err);
        return;
    }

    err = fn_open(ref, NULL, 0, NULL, 0, NULL);
    if (err != noErr) {
        snprintf(status_out, cap, "Unreachable (error %ld)", (long)err);
    } else {
        Boolean decided = false;
        start = TickCount();
        while ((TickCount() - start) < 180UL) {
            Size avail = 0;
            OSStatus uerr = noErr;
            fn_idle();
            if (fn_avail(ref, &avail) == noErr && avail > 0) {
                snprintf(status_out, cap, "Reachable (HTTP response from 10.0.2.2:4430)");
                decided = true;
                break;
            }
            if (fn_err(ref, &uerr) == noErr && uerr != noErr) {
                snprintf(status_out, cap, "Unreachable (error %ld)", (long)uerr);
                decided = true;
                break;
            }
        }
        if (!decided) {
            snprintf(status_out, cap, "Timed out (10.0.2.2:4430 did not answer)");
        }
    }

    fn_abort(ref);
    fn_dispose(ref);
    CloseConnection(&conn);
}

static void query_interface_info(char *ip_out, size_t ip_cap,
                                 char *mask_out, size_t mask_cap,
                                 char *router_out, size_t router_cap,
                                 char *dns_out, size_t dns_cap)
{
    static const unsigned char *const kCtxLibs[3] = {
        "\pCarbonLib",
        "\pOTClientLib",
        "\pOTClientUtilLib"
    };
    ConnectionID ctx_conn = NULL;
    InitOTInContextFn fn_init = NULL;
    CloseOTInContextFn fn_close = NULL;
    void *ot_ctx = NULL;
    Boolean ot_inited = false;
    ConnectionID inet_conn = NULL;
    OTInetGetInterfaceInfoFn fn_info = NULL;
    InetInterfaceInfo info;
    Ptr main_addr = NULL;
    Str255 err_name;
    size_t i;

    snprintf(ip_out, ip_cap, "Unavailable");
    snprintf(mask_out, mask_cap, "Unavailable");
    snprintf(router_out, router_cap, "Unavailable");
    snprintf(dns_out, dns_cap, "Unavailable");

    for (i = 0; i < sizeof(kCtxLibs) / sizeof(kCtxLibs[0]); i++) {
        ConnectionID cand = NULL;
        if (GetSharedLibrary(kCtxLibs[i], kPowerPCArch, kReferenceCFrag,
                             &cand, &main_addr, err_name) == noErr && cand != NULL) {
            if (find_symbol_fn(cand, "\pInitOpenTransportInContext", (void **)&fn_init) &&
                find_symbol_fn(cand, "\pCloseOpenTransportInContext", (void **)&fn_close)) {
                ctx_conn = cand;
                break;
            }
            CloseConnection(&cand);
        }
    }

    if (fn_init != NULL && fn_init(kInitOTForApplicationMask, &ot_ctx) == noErr) {
        ot_inited = true;
    }

    if (GetSharedLibrary("\pOTInetClientLib", kPowerPCArch, kReferenceCFrag,
                         &inet_conn, &main_addr, err_name) == noErr && inet_conn != NULL) {
        if (find_symbol_fn(inet_conn, "\pOTInetGetInterfaceInfo", (void **)&fn_info)) {
            OSStatus err;
            memset(&info, 0, sizeof info);
            err = fn_info(&info, kDefaultInetInterface);
            if (err != noErr) {
                memset(&info, 0, sizeof info);
                err = fn_info(&info, 0);
            }
            if (err == noErr) {
                format_ipv4(info.fAddress, ip_out, ip_cap);
                format_ipv4(info.fNetmask, mask_out, mask_cap);
                format_ipv4(info.fDefaultGatewayAddr, router_out, router_cap);
                format_ipv4(info.fDNSAddr, dns_out, dns_cap);
            }
        }
        CloseConnection(&inet_conn);
    }

    if (ot_inited && fn_close != NULL) fn_close(ot_ctx);
    if (ctx_conn != NULL) CloseConnection(&ctx_conn);
}

int main(void)
{
    char bridge[80];
    char ip[20], mask[20], router[20], dns[20];
    char summary[256];
    Str255 summary_pstr;
    AlertStdAlertParamRec p;
    SInt16 item = 0;

    gt_init_toolbox();

    /* Run the URLAccess bridge probe first so Open Transport is active even if
     * InitOpenTransportInContext is unavailable on this system. */
    check_bridge(bridge, sizeof bridge);
    query_interface_info(ip, sizeof ip, mask, sizeof mask, router, sizeof router, dns, sizeof dns);

    snprintf(summary, sizeof summary,
             "IP: %s  Mask: %s\rRouter: %s  DNS: %s\rSheepSSL (10.0.2.2:4430): %s",
             ip, mask, router, dns, bridge);
    gt_cstr_to_pstr(summary, summary_pstr);

    memset(&p, 0, sizeof p);
    p.movable = false;
    p.defaultText = (ConstStringPtr) "\pOK";
    p.otherText = (ConstStringPtr) "\pOpen TCP/IP";
    p.defaultButton = kAlertStdAlertOKButton;
    p.cancelButton = 0;
    p.position = kWindowDefaultPosition;
    if (StandardAlert(kAlertNoteAlert, (ConstStringPtr) "\pSheepStation Network Check",
                      summary_pstr, &p, &item) != noErr) {
        return 0;
    }

    if (item == kAlertStdAlertOtherButton) {
        short cp_vref = 0;
        long cp_dir = 0;
        FSSpec tcp_spec;
        if (FindFolder(kOnSystemDisk, kControlPanelFolderType, kDontCreateFolder,
                       &cp_vref, &cp_dir) != noErr ||
            FSMakeFSSpec(cp_vref, cp_dir, "\pTCP/IP", &tcp_spec) != noErr ||
            gt_open_in_finder(&tcp_spec) != noErr) {
            gt_alert(kAlertStopAlert,
                     "\pCould not open the TCP/IP control panel.",
                     "\pOpen Apple Menu -> Control Panels -> TCP/IP manually.");
        }
    }
    return 0;
}
