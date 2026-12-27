/*
 * OtNetRecoveryProbe: clean-room Retro68 Carbon PowerPC Open Transport probe
 * for Mac OS 9.2.2 v02.28 live VDE networking contracts (issue #205).
 *
 * Built with Retro68's retrocarbon.toolchain.cmake (`carb` resource + CarbonLib)
 * and resolves Open Transport InContext symbols at runtime via CFM
 * (GetSharedLibrary + FindSymbol across CarbonLib, Apple;Carbon;Networking,
 * OTClientLib, OTClientUtilLib, and OTInetClientLib) so the PEF has zero hard
 * import on version-specific Carbon sub-fragments.
 */

#include <Multiverse.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Public Open Transport 2.x Carbon PPC ABI (mac68k 2-byte alignment) ---- */

typedef SInt32 OSStatus;
typedef SInt32 OTResult;
typedef UInt32 OTEventCode;
typedef UInt32 OTFlags;
typedef UInt32 OTOpenFlags;
typedef UInt32 OTQLen;
typedef SInt32 OTSequence;
typedef UInt16 OTAddressType;
typedef UInt16 InetPort;
typedef UInt32 InetHost;
typedef char InetDomainName[256];
typedef void *ProviderRef;
typedef void *EndpointRef;
typedef void *OTConfigurationRef;
typedef void *OTClientContextPtr;

enum {
    kInitOTForApplicationMask = 1u,
    kDefaultInetInterface = -1,
    kOTAF_INET = 2u,
    kOTAnyInetAddress = 0u,

    kOT_T_NEGOTIATE = 0x0004u,
    kOT_T_SUCCESS = 0x0020u,
    kOT_INET_IP = 0x0000u,
    kOT_IP_ADD_MEMBERSHIP = 0x1013u,
    kOT_IP_DROP_MEMBERSHIP = 0x1014u,

    kOT_T_LISTEN = 0x0001u,
    kOT_T_CONNECT = 0x0002u,
    kOT_T_DATA = 0x0004u,
    kOT_T_EXDATA = 0x0008u,
    kOT_T_DISCONNECT = 0x0010u,
    kOT_T_ERROR = 0x0020u,
    kOT_T_UDERR = 0x0040u,
    kOT_T_ORDREL = 0x0080u,
    kOT_T_BINDCOMPLETE = 0x20000001u,
    kOT_T_UNBINDCOMPLETE = 0x20000002u,
    kOT_T_OPTMGMTCOMPLETE = 0x20000006u,

    kOTLookErrCode = -3158,
    kOTFlowErrCode = -3161,
    kOTNoDataErrCode = -3162
};

#pragma pack(push, 2)
typedef struct TNetbuf {
    UInt32 maxlen;
    UInt32 len;
    UInt8 *buf;
} TNetbuf;

typedef struct TBind {
    TNetbuf addr;
    OTQLen qlen;
} TBind;

typedef struct TCall {
    TNetbuf addr;
    TNetbuf opt;
    TNetbuf udata;
    OTSequence sequence;
} TCall;

typedef struct TUnitData {
    TNetbuf addr;
    TNetbuf opt;
    TNetbuf udata;
} TUnitData;

typedef struct TOptMgmt {
    TNetbuf opt;
    OTFlags flags;
} TOptMgmt;

typedef struct TOptionHeader {
    UInt32 len;
    UInt32 level;
    UInt32 name;
    UInt32 status;
} TOptionHeader;

typedef struct TMulticastOption {
    TOptionHeader hdr;
    InetHost group_addr;
    InetHost iface_addr;
} TMulticastOption;

typedef struct InetAddress {
    OTAddressType fAddressType;
    InetPort fPort;
    InetHost fHost;
    UInt8 fUnused[8];
} InetAddress;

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

_Static_assert(sizeof(TNetbuf) == 12, "TNetbuf ABI size");
_Static_assert(sizeof(TBind) == 16, "TBind ABI size");
_Static_assert(sizeof(TCall) == 40, "TCall ABI size");
_Static_assert(sizeof(TUnitData) == 36, "TUnitData ABI size");
_Static_assert(sizeof(TOptMgmt) == 16, "TOptMgmt ABI size");
_Static_assert(sizeof(TOptionHeader) == 16, "TOptionHeader ABI size");
_Static_assert(sizeof(TMulticastOption) == 24, "TMulticastOption ABI size");
_Static_assert(sizeof(InetAddress) == 16, "InetAddress ABI size");
_Static_assert(sizeof(InetInterfaceInfo) == 552, "InetInterfaceInfo ABI size");

typedef void (*OTNotifyProcPtr)(void *contextPtr, OTEventCode code,
                                OTResult result, void *cookie);

typedef OSStatus (*InitOTInContextFn)(UInt32 flags, OTClientContextPtr *outCtx);
typedef void (*CloseOTInContextFn)(OTClientContextPtr ctx);
typedef OTConfigurationRef (*OTCreateConfigurationFn)(const char *path);
typedef EndpointRef (*OTOpenEndpointInContextFn)(OTConfigurationRef config, OTOpenFlags oflag,
                                                 void *info, OSStatus *err,
                                                 OTClientContextPtr ctx);
typedef OSStatus (*OTCloseProviderFn)(ProviderRef ref);
typedef OSStatus (*OTSetSynchronousFn)(ProviderRef ref);
typedef OSStatus (*OTSetAsynchronousFn)(ProviderRef ref);
typedef OSStatus (*OTSetBlockingFn)(ProviderRef ref);
typedef OSStatus (*OTSetNonBlockingFn)(ProviderRef ref);
typedef OSStatus (*OTInstallNotifierFn)(ProviderRef ref, OTNotifyProcPtr proc, void *contextPtr);
typedef void (*OTRemoveNotifierFn)(ProviderRef ref);
typedef OSStatus (*OTBindFn)(EndpointRef ref, TBind *reqAddr, TBind *retAddr);
typedef OSStatus (*OTConnectFn)(EndpointRef ref, TCall *sndCall, TCall *rcvCall);
typedef OSStatus (*OTRcvConnectFn)(EndpointRef ref, TCall *call);
typedef OTResult (*OTSndFn)(EndpointRef ref, void *buf, size_t nbytes, OTFlags flags);
typedef OTResult (*OTRcvFn)(EndpointRef ref, void *buf, size_t nbytes, OTFlags *flags);
typedef OSStatus (*OTSndOrderlyDisconnectFn)(EndpointRef ref);
typedef OSStatus (*OTRcvOrderlyDisconnectFn)(EndpointRef ref);
typedef OSStatus (*OTRcvDisconnectFn)(EndpointRef ref, void *discon);
typedef OSStatus (*OTSndUDataFn)(EndpointRef ref, TUnitData *udata);
typedef OSStatus (*OTRcvUDataFn)(EndpointRef ref, TUnitData *udata, OTFlags *flags);
typedef OSStatus (*OTOptionManagementFn)(EndpointRef ref, TOptMgmt *req, TOptMgmt *ret);
typedef OTResult (*OTLookFn)(EndpointRef ref);
typedef OSStatus (*OTInetGetInterfaceInfoFn)(InetInterfaceInfo *info, SInt32 val);

typedef struct OtApi {
    ConnectionID conns[5];
    unsigned conn_count;
    InitOTInContextFn init_ctx;
    CloseOTInContextFn close_ctx;
    OTCreateConfigurationFn create_config;
    OTOpenEndpointInContextFn open_ep_ctx;
    OTCloseProviderFn close_provider;
    OTSetSynchronousFn set_sync;
    OTSetAsynchronousFn set_async;
    OTSetBlockingFn set_blocking;
    OTSetNonBlockingFn set_nonblocking;
    OTInstallNotifierFn install_notifier;
    OTRemoveNotifierFn remove_notifier;
    OTBindFn bind;
    OTConnectFn connect;
    OTRcvConnectFn rcv_connect;
    OTSndFn snd;
    OTRcvFn rcv;
    OTSndOrderlyDisconnectFn snd_ordrel;
    OTRcvOrderlyDisconnectFn rcv_ordrel;
    OTRcvDisconnectFn rcv_disconnect;
    OTSndUDataFn snd_udata;
    OTRcvUDataFn rcv_udata;
    OTOptionManagementFn opt_mgmt;
    OTLookFn look;
    OTInetGetInterfaceInfoFn get_iface_info;
    OTClientContextPtr ctx;
    Boolean inited;
} OtApi;

/* ---- Minimal Carbon-safe HFS volume journal on TestOut ---- */

typedef struct ProbeLog {
    short refnum;
    short vrefnum;
    Boolean open;
} ProbeLog;

static void cstr_to_pstr(const char *src, Str255 dst)
{
    size_t n = strlen(src);
    if (n > 255)
        n = 255;
    dst[0] = (unsigned char)n;
    memcpy(dst + 1, src, n);
}

static Boolean find_testout_vref(short *out_vref)
{
    HParamBlockRec pb;
    Str63 vname;
    short idx;
    const char *want = "TestOut";
    size_t wlen = strlen(want);

    for (idx = 1; idx <= 32; ++idx) {
        memset(&pb, 0, sizeof pb);
        memset(vname, 0, sizeof vname);
        pb.volumeParam.ioNamePtr = vname;
        pb.volumeParam.ioVolIndex = idx;
        if (PBHGetVInfoSync(&pb) != noErr)
            break;
        if ((size_t)vname[0] == wlen && memcmp(vname + 1, want, wlen) == 0) {
            *out_vref = pb.volumeParam.ioVRefNum;
            return true;
        }
    }
    return false;
}

static Boolean log_open(ProbeLog *log, short vref, const char *filename)
{
    FSSpec spec;
    Str255 pname;
    OSErr err;
    memset(log, 0, sizeof *log);
    cstr_to_pstr(filename, pname);
    err = FSMakeFSSpec(vref, 2L, pname, &spec);
    if (err != noErr && err != fnfErr)
        return false;
    err = FSpCreate(&spec, 'NSTB', 'TEXT', smSystemScript);
    if (err != noErr && err != dupFNErr)
        return false;
    err = FSpOpenDF(&spec, fsRdWrPerm, &log->refnum);
    if (err != noErr)
        return false;
    (void)SetEOF(log->refnum, 0);
    log->vrefnum = spec.vRefNum;
    log->open = true;
    return true;
}

static void log_flush(ProbeLog *log)
{
    if (log->open)
        (void)FlushVol(NULL, log->vrefnum);
}

static void log_line(ProbeLog *log, const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    int n;
    LONGINT cnt;
    if (!log->open)
        return;
    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof buf - 2, fmt, ap);
    va_end(ap);
    if (n < 0)
        return;
    if ((size_t)n > sizeof buf - 2)
        n = (int)(sizeof buf - 2);
    buf[n++] = '\n';
    buf[n] = '\0';
    cnt = (LONGINT)n;
    (void)FSWrite(log->refnum, &cnt, buf);
    log_flush(log);
}

static void log_close(ProbeLog *log)
{
    if (!log->open)
        return;
    log_flush(log);
    (void)FSClose(log->refnum);
    log->open = false;
}

static Boolean file_exists(short vref, const char *filename)
{
    FSSpec spec;
    Str255 pname;
    FInfo finfo;
    cstr_to_pstr(filename, pname);
    if (FSMakeFSSpec(vref, 2L, pname, &spec) != noErr)
        return false;
    return FSpGetFInfo(&spec, &finfo) == noErr;
}

/* ---- Runtime CFM Open Transport loader ---- */

static Boolean find_in_any(const OtApi *api, ConstStr255Param name, void **out_fn)
{
    unsigned i;
    for (i = 0; i < api->conn_count; ++i) {
        Ptr sym = NULL;
        SymClass sym_class = 0;
        if (FindSymbol(api->conns[i], name, &sym, &sym_class) == noErr && sym != NULL) {
            *out_fn = (void *)sym;
            return true;
        }
    }
    return false;
}

static Boolean ot_api_load(OtApi *api, ProbeLog *log)
{
    static const unsigned char *const kLibs[5] = {
        (const unsigned char *)"\pCarbonLib",
        (const unsigned char *)"\pApple;Carbon;Networking",
        (const unsigned char *)"\pOTClientLib",
        (const unsigned char *)"\pOTClientUtilLib",
        (const unsigned char *)"\pOTInetClientLib"
    };
    unsigned i;
    OSStatus err;

    memset(api, 0, sizeof *api);
    for (i = 0; i < 5; ++i) {
        ConnectionID conn = NULL;
        Ptr main_addr = NULL;
        Str255 err_name;
        OSErr lib_err = GetSharedLibrary(kLibs[i], kPowerPCArch, kReferenceCFrag,
                                         &conn, &main_addr, err_name);
        if (lib_err == noErr && conn != NULL) {
            api->conns[api->conn_count++] = conn;
            log_line(log, "OT_LIB idx=%u loaded=1", i);
        } else {
            log_line(log, "OT_LIB idx=%u loaded=0 err=%d", i, (int)lib_err);
        }
    }

    (void)find_in_any(api, (ConstStr255Param)"\pInitOpenTransportInContext", (void **)&api->init_ctx);
    (void)find_in_any(api, (ConstStr255Param)"\pCloseOpenTransportInContext", (void **)&api->close_ctx);
    (void)find_in_any(api, (ConstStr255Param)"\pOTCreateConfiguration", (void **)&api->create_config);
    (void)find_in_any(api, (ConstStr255Param)"\pOTOpenEndpointInContext", (void **)&api->open_ep_ctx);
    (void)find_in_any(api, (ConstStr255Param)"\pOTCloseProvider", (void **)&api->close_provider);
    (void)find_in_any(api, (ConstStr255Param)"\pOTSetSynchronous", (void **)&api->set_sync);
    (void)find_in_any(api, (ConstStr255Param)"\pOTSetAsynchronous", (void **)&api->set_async);
    (void)find_in_any(api, (ConstStr255Param)"\pOTSetBlocking", (void **)&api->set_blocking);
    (void)find_in_any(api, (ConstStr255Param)"\pOTSetNonBlocking", (void **)&api->set_nonblocking);
    (void)find_in_any(api, (ConstStr255Param)"\pOTInstallNotifier", (void **)&api->install_notifier);
    (void)find_in_any(api, (ConstStr255Param)"\pOTRemoveNotifier", (void **)&api->remove_notifier);
    (void)find_in_any(api, (ConstStr255Param)"\pOTBind", (void **)&api->bind);
    (void)find_in_any(api, (ConstStr255Param)"\pOTConnect", (void **)&api->connect);
    (void)find_in_any(api, (ConstStr255Param)"\pOTRcvConnect", (void **)&api->rcv_connect);
    (void)find_in_any(api, (ConstStr255Param)"\pOTSnd", (void **)&api->snd);
    (void)find_in_any(api, (ConstStr255Param)"\pOTRcv", (void **)&api->rcv);
    (void)find_in_any(api, (ConstStr255Param)"\pOTSndOrderlyDisconnect", (void **)&api->snd_ordrel);
    (void)find_in_any(api, (ConstStr255Param)"\pOTRcvOrderlyDisconnect", (void **)&api->rcv_ordrel);
    (void)find_in_any(api, (ConstStr255Param)"\pOTRcvDisconnect", (void **)&api->rcv_disconnect);
    (void)find_in_any(api, (ConstStr255Param)"\pOTSndUData", (void **)&api->snd_udata);
    (void)find_in_any(api, (ConstStr255Param)"\pOTRcvUData", (void **)&api->rcv_udata);
    (void)find_in_any(api, (ConstStr255Param)"\pOTOptionManagement", (void **)&api->opt_mgmt);
    (void)find_in_any(api, (ConstStr255Param)"\pOTLook", (void **)&api->look);
    (void)find_in_any(api, (ConstStr255Param)"\pOTInetGetInterfaceInfo", (void **)&api->get_iface_info);

    log_line(log, "OT_SYMS conns=%u init=%u open=%u close=%u cfg=%u opt=%u",
             api->conn_count, api->init_ctx ? 1u : 0u, api->open_ep_ctx ? 1u : 0u,
             api->close_provider ? 1u : 0u, api->create_config ? 1u : 0u,
             api->opt_mgmt ? 1u : 0u);

    if (!api->init_ctx || !api->close_ctx || !api->create_config || !api->open_ep_ctx ||
        !api->close_provider || !api->set_sync || !api->set_async || !api->install_notifier ||
        !api->remove_notifier || !api->bind || !api->connect || !api->snd || !api->rcv) {
        log_line(log, "ERROR missing required OT symbols");
        return false;
    }

    err = api->init_ctx(kInitOTForApplicationMask, &api->ctx);
    if (err != noErr) {
        log_line(log, "ERROR InitOpenTransportInContext err=%ld", (long)err);
        return false;
    }
    api->inited = true;
    log_line(log, "OT_API ready using_ctx=1");
    return true;
}

static void ot_api_unload(OtApi *api)
{
    unsigned i;
    if (api->inited && api->close_ctx) {
        api->close_ctx(api->ctx);
        api->inited = false;
    }
    for (i = 0; i < api->conn_count; ++i) {
        if (api->conns[i] != NULL)
            CloseConnection(&api->conns[i]);
    }
    api->conn_count = 0;
}

/* ---- Helpers ---- */

static void init_inet_addr(InetAddress *a, InetHost host, InetPort port)
{
    memset(a, 0, sizeof *a);
    a->fAddressType = kOTAF_INET;
    a->fPort = port;
    a->fHost = host;
}

static Boolean parse_ipv4(const char *s, InetHost *out)
{
    unsigned a = 0, b = 0, c = 0, d = 0;
    if (sscanf(s, "%u.%u.%u.%u", &a, &b, &c, &d) != 4)
        return false;
    if (a > 255 || b > 255 || c > 255 || d > 255)
        return false;
    *out = ((UInt32)a << 24) | ((UInt32)b << 16) | ((UInt32)c << 8) | (UInt32)d;
    return true;
}

static void format_ipv4(InetHost addr, char *out, size_t cap)
{
    snprintf(out, cap, "%u.%u.%u.%u",
             (unsigned)((addr >> 24) & 0xFFu),
             (unsigned)((addr >> 16) & 0xFFu),
             (unsigned)((addr >> 8) & 0xFFu),
             (unsigned)(addr & 0xFFu));
}

static void yield_briefly(void)
{
    EventRecord ev;
    (void)WaitNextEvent(0, &ev, 1, NULL);
}

static void log_iface_info(OtApi *api, ProbeLog *log, InetHost *out_ip)
{
    InetInterfaceInfo info;
    OSStatus err;
    char ip[24], mask[24], gw[24];
    *out_ip = 0;
    if (!api->get_iface_info) {
        log_line(log, "IFACE status=unavailable");
        return;
    }
    memset(&info, 0, sizeof info);
    err = api->get_iface_info(&info, kDefaultInetInterface);
    if (err != noErr) {
        memset(&info, 0, sizeof info);
        err = api->get_iface_info(&info, 0);
    }
    if (err != noErr) {
        log_line(log, "IFACE status=err code=%ld", (long)err);
        return;
    }
    *out_ip = info.fAddress;
    format_ipv4(info.fAddress, ip, sizeof ip);
    format_ipv4(info.fNetmask, mask, sizeof mask);
    format_ipv4(info.fDefaultGatewayAddr, gw, sizeof gw);
    if (info.fHWAddr && info.fHWAddrLen >= 6) {
        log_line(log, "IFACE ip=%s mask=%s gw=%s mtu=%lu mac=%02x:%02x:%02x:%02x:%02x:%02x",
                 ip, mask, gw, (unsigned long)info.fIfMTU,
                 info.fHWAddr[0], info.fHWAddr[1], info.fHWAddr[2],
                 info.fHWAddr[3], info.fHWAddr[4], info.fHWAddr[5]);
    } else {
        log_line(log, "IFACE ip=%s mask=%s gw=%s mtu=%lu mac=none",
                 ip, mask, gw, (unsigned long)info.fIfMTU);
    }
}

/* ---- Plan reader ---- */

typedef struct Plan {
    char mode[32];
    InetHost peer_ip;
    UInt16 port_pre;
    UInt16 port_post;
    UInt16 udp_port;
    UInt16 mcast_port;
    char nonce_pre_sync[64];
    char nonce_pre_async[64];
    char nonce_post_sync[64];
    char nonce_post_async[64];
    InetHost g0_group;
    InetHost g1_group;
    char g0_nonce_join[64];
    char g0_nonce_left[64];
    char g0_nonce_fence[64];
    char g0_nonce_stale[64];
    char g1_nonce_join[64];
    char g1_nonce_left[64];
    char g1_nonce_fence[64];
    char g1_nonce_stale[64];
} Plan;

static Boolean read_plan(short vref, Plan *p)
{
    FSSpec spec;
    Str255 pname;
    short ref = 0;
    char buf[2048];
    LONGINT cnt = (LONGINT)(sizeof buf - 1);
    char *line, *next;

    memset(p, 0, sizeof *p);
    snprintf(p->mode, sizeof p->mode, "tcp-recovery");
    (void)parse_ipv4("10.99.0.1", &p->peer_ip);
    p->port_pre = 7777;
    p->port_post = 7778;
    p->udp_port = 7779;
    p->mcast_port = 7780;
    (void)parse_ipv4("224.0.1.77", &p->g0_group);
    (void)parse_ipv4("224.0.1.78", &p->g1_group);

    cstr_to_pstr("PlanData", pname);
    if (FSMakeFSSpec(vref, 2L, pname, &spec) != noErr)
        return false;
    if (FSpOpenDF(&spec, fsRdPerm, &ref) != noErr)
        return false;
    memset(buf, 0, sizeof buf);
    (void)FSRead(ref, &cnt, buf);
    (void)FSClose(ref);
    if (cnt <= 0)
        return false;
    buf[cnt] = '\0';

    line = buf;
    while (line && *line) {
        char *eq;
        next = strpbrk(line, "\r\n");
        if (next) {
            *next = '\0';
            ++next;
            while (*next == '\r' || *next == '\n')
                ++next;
        }
        eq = strchr(line, '=');
        if (eq) {
            const char *k = line;
            const char *v = eq + 1;
            *eq = '\0';
            if (strcmp(k, "mode") == 0)
                snprintf(p->mode, sizeof p->mode, "%s", v);
            else if (strcmp(k, "peer_ip") == 0)
                (void)parse_ipv4(v, &p->peer_ip);
            else if (strcmp(k, "port_pre") == 0)
                p->port_pre = (UInt16)atoi(v);
            else if (strcmp(k, "port_post") == 0)
                p->port_post = (UInt16)atoi(v);
            else if (strcmp(k, "udp_port") == 0)
                p->udp_port = (UInt16)atoi(v);
            else if (strcmp(k, "mcast_port") == 0)
                p->mcast_port = (UInt16)atoi(v);
            else if (strcmp(k, "nonce_pre_sync") == 0)
                snprintf(p->nonce_pre_sync, sizeof p->nonce_pre_sync, "%s", v);
            else if (strcmp(k, "nonce_pre_async") == 0)
                snprintf(p->nonce_pre_async, sizeof p->nonce_pre_async, "%s", v);
            else if (strcmp(k, "nonce_post_sync") == 0)
                snprintf(p->nonce_post_sync, sizeof p->nonce_post_sync, "%s", v);
            else if (strcmp(k, "nonce_post_async") == 0)
                snprintf(p->nonce_post_async, sizeof p->nonce_post_async, "%s", v);
            else if (strcmp(k, "g0_group") == 0)
                (void)parse_ipv4(v, &p->g0_group);
            else if (strcmp(k, "g1_group") == 0)
                (void)parse_ipv4(v, &p->g1_group);
            else if (strcmp(k, "g0_nonce_join") == 0)
                snprintf(p->g0_nonce_join, sizeof p->g0_nonce_join, "%s", v);
            else if (strcmp(k, "g0_nonce_left") == 0)
                snprintf(p->g0_nonce_left, sizeof p->g0_nonce_left, "%s", v);
            else if (strcmp(k, "g0_nonce_fence") == 0)
                snprintf(p->g0_nonce_fence, sizeof p->g0_nonce_fence, "%s", v);
            else if (strcmp(k, "g0_nonce_stale") == 0)
                snprintf(p->g0_nonce_stale, sizeof p->g0_nonce_stale, "%s", v);
            else if (strcmp(k, "g1_nonce_join") == 0)
                snprintf(p->g1_nonce_join, sizeof p->g1_nonce_join, "%s", v);
            else if (strcmp(k, "g1_nonce_left") == 0)
                snprintf(p->g1_nonce_left, sizeof p->g1_nonce_left, "%s", v);
            else if (strcmp(k, "g1_nonce_fence") == 0)
                snprintf(p->g1_nonce_fence, sizeof p->g1_nonce_fence, "%s", v);
            else if (strcmp(k, "g1_nonce_stale") == 0)
                snprintf(p->g1_nonce_stale, sizeof p->g1_nonce_stale, "%s", v);
        }
        line = next;
    }
    return true;
}

/* ---- Synchronous TCP Echo ---- */

static Boolean run_sync_tcp_echo(OtApi *api, ProbeLog *log, const char *tag,
                                 InetHost peer_ip, UInt16 port, const char *nonce,
                                 unsigned max_connect_ticks, unsigned *out_retries)
{
    char payload[128];
    char recv_buf[256];
    size_t want_len, got = 0;
    unsigned retries = 0, completions = 0;
    unsigned long start_ticks = TickCount();
    EndpointRef ep = NULL;
    OSStatus err = noErr;
    Boolean connected = false;

    snprintf(payload, sizeof payload, "SYNC:%s:%s\n", tag, nonce);
    want_len = strlen(payload);
    if (out_retries)
        *out_retries = 0;

    while ((TickCount() - start_ticks) < max_connect_ticks) {
        TBind req_bind;
        InetAddress bind_addr, dst_addr;
        TCall snd_call;
        OTConfigurationRef cfg = api->create_config("tcp");
        if (!cfg) {
            ++retries;
            yield_briefly();
            continue;
        }
        ep = api->open_ep_ctx(cfg, 0, NULL, &err, api->ctx);
        if (!ep || err != noErr) {
            ++retries;
            yield_briefly();
            continue;
        }
        (void)api->set_sync(ep);
        if (api->set_blocking)
            (void)api->set_blocking(ep);

        init_inet_addr(&bind_addr, kOTAnyInetAddress, 0);
        memset(&req_bind, 0, sizeof req_bind);
        req_bind.addr.buf = (UInt8 *)&bind_addr;
        req_bind.addr.len = sizeof bind_addr;
        req_bind.addr.maxlen = sizeof bind_addr;
        err = api->bind(ep, &req_bind, NULL);
        if (err != noErr) {
            (void)api->close_provider(ep);
            ep = NULL;
            ++retries;
            yield_briefly();
            continue;
        }

        init_inet_addr(&dst_addr, peer_ip, port);
        memset(&snd_call, 0, sizeof snd_call);
        snd_call.addr.buf = (UInt8 *)&dst_addr;
        snd_call.addr.len = sizeof dst_addr;
        snd_call.addr.maxlen = sizeof dst_addr;
        err = api->connect(ep, &snd_call, NULL);
        if (err == noErr) {
            connected = true;
            break;
        }
        if (err == kOTLookErrCode && api->look && api->rcv_disconnect &&
            api->look(ep) == (OTResult)kOT_T_DISCONNECT) {
            (void)api->rcv_disconnect(ep, NULL);
        }
        (void)api->close_provider(ep);
        ep = NULL;
        ++retries;
        {
            unsigned long pause_start = TickCount();
            while ((TickCount() - pause_start) < 20UL)
                yield_briefly();
        }
    }

    if (out_retries)
        *out_retries = retries;

    if (!connected || !ep) {
        log_line(log, "FAIL %s reason=connect_failed err=%ld retries=%u",
                 tag, (long)err, retries);
        return false;
    }

    if (api->snd(ep, payload, want_len, 0) != (OTResult)want_len) {
        log_line(log, "FAIL %s reason=send_failed", tag);
        (void)api->close_provider(ep);
        return false;
    }

    if (api->set_nonblocking)
        (void)api->set_nonblocking(ep);
    memset(recv_buf, 0, sizeof recv_buf);
    {
        unsigned long rx_start = TickCount();
        while ((TickCount() - rx_start) < 600UL) {
            OTFlags flags = 0;
            OTResult r = api->rcv(ep, recv_buf + got, sizeof recv_buf - 1 - got, &flags);
            if (r > 0) {
                got += (size_t)r;
                if (got >= want_len)
                    ++completions;
            } else if (r == kOTNoDataErrCode) {
                if (got >= want_len && (TickCount() - rx_start) > 15UL)
                    break;
                yield_briefly();
            } else if (r == kOTLookErrCode && api->look) {
                OTResult ev = api->look(ep);
                if (ev == (OTResult)kOT_T_ORDREL && api->rcv_ordrel) {
                    (void)api->rcv_ordrel(ep);
                    break;
                }
                if (ev == (OTResult)kOT_T_DISCONNECT && api->rcv_disconnect) {
                    (void)api->rcv_disconnect(ep, NULL);
                    break;
                }
                yield_briefly();
            } else {
                break;
            }
        }
    }

    if (api->snd_ordrel)
        (void)api->snd_ordrel(ep);
    (void)api->close_provider(ep);

    if (got != want_len || memcmp(recv_buf, payload, want_len) != 0 || completions != 1u) {
        log_line(log, "FAIL %s reason=mismatch got=%lu want=%lu completions=%u retries=%u",
                 tag, (unsigned long)got, (unsigned long)want_len, completions, retries);
        return false;
    }

    log_line(log, "PASS %s mode=sync nonce=%s bytes=%lu completions=%u retries=%u",
             tag, nonce, (unsigned long)got, completions, retries);
    return true;
}

/* ---- Asynchronous TCP Echo (real guest OTNotifyProcPtr) ---- */

typedef struct AsyncEchoCtx {
    volatile UInt32 notifier_entries;
    volatile UInt32 notifier_returns;
    volatile UInt32 first_event;
    volatile UInt32 bind_events;
    volatile UInt32 connect_events;
    volatile UInt32 data_events;
    volatile UInt32 ordrel_events;
    volatile UInt32 disconnect_events;
    volatile OTResult last_result;
} AsyncEchoCtx;

static void async_echo_notifier(void *contextPtr, OTEventCode code,
                                OTResult result, void *cookie)
{
    AsyncEchoCtx *c = (AsyncEchoCtx *)contextPtr;
    (void)cookie;
    if (!c)
        return;
    c->notifier_entries += 1u;
    if (c->first_event == 0u)
        c->first_event = (UInt32)code;
    c->last_result = result;
    if (code == kOT_T_BINDCOMPLETE)
        c->bind_events += 1u;
    else if (code == kOT_T_CONNECT)
        c->connect_events += 1u;
    else if (code == kOT_T_DATA)
        c->data_events += 1u;
    else if (code == kOT_T_ORDREL)
        c->ordrel_events += 1u;
    else if (code == kOT_T_DISCONNECT)
        c->disconnect_events += 1u;
    c->notifier_returns += 1u;
}

static Boolean run_async_tcp_echo(OtApi *api, ProbeLog *log, const char *tag,
                                  InetHost peer_ip, UInt16 port, const char *nonce,
                                  unsigned max_connect_ticks)
{
    char payload[128];
    char recv_buf[256];
    size_t want_len, got = 0;
    unsigned completions = 0;
    EndpointRef ep = NULL;
    OSStatus err = noErr;
    AsyncEchoCtx ac;
    TBind req_bind;
    InetAddress bind_addr, dst_addr;
    TCall snd_call;
    unsigned long start_ticks;

    snprintf(payload, sizeof payload, "ASYNC:%s:%s\n", tag, nonce);
    want_len = strlen(payload);
    memset(&ac, 0, sizeof ac);

    ep = api->open_ep_ctx(api->create_config("tcp"), 0, NULL, &err, api->ctx);
    if (!ep || err != noErr) {
        log_line(log, "FAIL %s reason=open_failed err=%ld", tag, (long)err);
        return false;
    }

    err = api->install_notifier(ep, async_echo_notifier, &ac);
    if (err != noErr) {
        (void)api->close_provider(ep);
        log_line(log, "FAIL %s reason=install_notifier err=%ld", tag, (long)err);
        return false;
    }
    err = api->set_async(ep);
    if (err != noErr) {
        api->remove_notifier(ep);
        (void)api->close_provider(ep);
        log_line(log, "FAIL %s reason=set_async err=%ld", tag, (long)err);
        return false;
    }

    init_inet_addr(&bind_addr, kOTAnyInetAddress, 0);
    memset(&req_bind, 0, sizeof req_bind);
    req_bind.addr.buf = (UInt8 *)&bind_addr;
    req_bind.addr.len = sizeof bind_addr;
    req_bind.addr.maxlen = sizeof bind_addr;
    err = api->bind(ep, &req_bind, NULL);
    if (err != noErr) {
        api->remove_notifier(ep);
        (void)api->close_provider(ep);
        log_line(log, "FAIL %s reason=bind_failed err=%ld", tag, (long)err);
        return false;
    }

    start_ticks = TickCount();
    while (ac.bind_events == 0u && (TickCount() - start_ticks) < 300UL)
        yield_briefly();
    if (ac.bind_events == 0u) {
        api->remove_notifier(ep);
        (void)api->close_provider(ep);
        log_line(log, "FAIL %s reason=bind_timeout entries=%lu returns=%lu first=0x%08lx res=%ld",
                 tag, (unsigned long)ac.notifier_entries, (unsigned long)ac.notifier_returns,
                 (unsigned long)ac.first_event, (long)ac.last_result);
        return false;
    }

    init_inet_addr(&dst_addr, peer_ip, port);
    memset(&snd_call, 0, sizeof snd_call);
    snd_call.addr.buf = (UInt8 *)&dst_addr;
    snd_call.addr.len = sizeof dst_addr;
    snd_call.addr.maxlen = sizeof dst_addr;
    err = api->connect(ep, &snd_call, NULL);
    if (err != noErr && err != kOTNoDataErrCode) {
        api->remove_notifier(ep);
        (void)api->close_provider(ep);
        log_line(log, "FAIL %s reason=connect_call err=%ld", tag, (long)err);
        return false;
    }

    start_ticks = TickCount();
    while (ac.connect_events == 0u && ac.disconnect_events == 0u &&
           (TickCount() - start_ticks) < max_connect_ticks) {
        yield_briefly();
    }
    if (ac.connect_events == 0u) {
        api->remove_notifier(ep);
        (void)api->close_provider(ep);
        log_line(log, "FAIL %s reason=connect_timeout disc=%lu entries=%lu returns=%lu",
                 tag, (unsigned long)ac.disconnect_events,
                 (unsigned long)ac.notifier_entries, (unsigned long)ac.notifier_returns);
        return false;
    }

    if (api->rcv_connect)
        (void)api->rcv_connect(ep, NULL);
    if (api->snd(ep, payload, want_len, 0) != (OTResult)want_len) {
        api->remove_notifier(ep);
        (void)api->close_provider(ep);
        log_line(log, "FAIL %s reason=send_failed", tag);
        return false;
    }

    memset(recv_buf, 0, sizeof recv_buf);
    start_ticks = TickCount();
    while ((TickCount() - start_ticks) < 600UL) {
        if (ac.data_events > 0u || got > 0u) {
            OTFlags flags = 0;
            OTResult r = api->rcv(ep, recv_buf + got, sizeof recv_buf - 1 - got, &flags);
            if (r > 0) {
                got += (size_t)r;
                if (got >= want_len)
                    ++completions;
                continue;
            }
            if (r == kOTLookErrCode && api->look) {
                OTResult ev = api->look(ep);
                if (ev == (OTResult)kOT_T_ORDREL && api->rcv_ordrel) {
                    (void)api->rcv_ordrel(ep);
                    break;
                }
                if (ev == (OTResult)kOT_T_DISCONNECT && api->rcv_disconnect) {
                    (void)api->rcv_disconnect(ep, NULL);
                    break;
                }
            }
        }
        if (ac.ordrel_events > 0u || ac.disconnect_events > 0u) {
            OTFlags flags = 0;
            OTResult r = api->rcv(ep, recv_buf + got, sizeof recv_buf - 1 - got, &flags);
            if (r > 0) {
                got += (size_t)r;
                if (got >= want_len)
                    ++completions;
            }
            if (ac.ordrel_events > 0u && api->rcv_ordrel)
                (void)api->rcv_ordrel(ep);
            if (ac.disconnect_events > 0u && api->rcv_disconnect)
                (void)api->rcv_disconnect(ep, NULL);
            break;
        }
        if (got >= want_len && (TickCount() - start_ticks) > 20UL)
            break;
        yield_briefly();
    }

    if (api->snd_ordrel)
        (void)api->snd_ordrel(ep);
    api->remove_notifier(ep);
    (void)api->close_provider(ep);

    if (got != want_len || memcmp(recv_buf, payload, want_len) != 0 ||
        completions != 1u || ac.notifier_entries == 0u ||
        ac.notifier_entries != ac.notifier_returns ||
        ac.connect_events != 1u || ac.data_events == 0u) {
        log_line(log,
                 "FAIL %s reason=async_mismatch got=%lu want=%lu completions=%u "
                 "entries=%lu returns=%lu first=0x%08lx conn=%lu data=%lu ordrel=%lu",
                 tag, (unsigned long)got, (unsigned long)want_len, completions,
                 (unsigned long)ac.notifier_entries, (unsigned long)ac.notifier_returns,
                 (unsigned long)ac.first_event, (unsigned long)ac.connect_events,
                 (unsigned long)ac.data_events, (unsigned long)ac.ordrel_events);
        return false;
    }

    log_line(log,
             "PASS %s mode=async nonce=%s bytes=%lu completions=%u "
             "notifier_entries=%lu notifier_returns=%lu first_event=0x%08lx "
             "connect_events=%lu data_events=%lu ordrel_events=%lu",
             tag, nonce, (unsigned long)got, completions,
             (unsigned long)ac.notifier_entries, (unsigned long)ac.notifier_returns,
             (unsigned long)ac.first_event, (unsigned long)ac.connect_events,
             (unsigned long)ac.data_events, (unsigned long)ac.ordrel_events);
    return true;
}

static int run_tcp_recovery_mode(OtApi *api, ProbeLog *log, const Plan *plan)
{
    unsigned passed = 0, failed = 0;
    unsigned retries_pre = 0, retries_post = 0;
    unsigned long outage_start, outage_ticks = 0;

    if (run_sync_tcp_echo(api, log, "PRE_SYNC", plan->peer_ip, plan->port_pre,
                          plan->nonce_pre_sync, 900UL, &retries_pre))
        ++passed;
    else
        ++failed;

    if (failed == 0 &&
        run_async_tcp_echo(api, log, "PRE_ASYNC", plan->peer_ip, plan->port_pre,
                           plan->nonce_pre_async, 600UL))
        ++passed;
    else if (failed == 0)
        ++failed;

    outage_start = TickCount();
    if (failed == 0 &&
        run_sync_tcp_echo(api, log, "POST_SYNC", plan->peer_ip, plan->port_post,
                          plan->nonce_post_sync, 2400UL, &retries_post)) {
        ++passed;
        outage_ticks = TickCount() - outage_start;
    } else if (failed == 0) {
        ++failed;
    }

    if (failed == 0 &&
        run_async_tcp_echo(api, log, "POST_ASYNC", plan->peer_ip, plan->port_post,
                           plan->nonce_post_async, 600UL))
        ++passed;
    else if (failed == 0)
        ++failed;

    log_line(log, "OUTAGE retries=%u ticks=%lu", retries_post, outage_ticks);
    log_line(log, "SUMMARY mode=tcp-recovery passed=%u failed=%u", passed, failed);
    return failed == 0 ? 0 : 1;
}

/* ---- Mode 2: Multicast join/leave/traffic across Special -> Restart ---- */

static OSStatus set_udp_multicast(OtApi *api, EndpointRef ep, UInt32 opt_name,
                                  InetHost group_ip, InetHost iface_ip)
{
    TMulticastOption req_opt, ret_opt;
    TOptMgmt req, ret;
    OSStatus err;

    memset(&req_opt, 0, sizeof req_opt);
    memset(&ret_opt, 0, sizeof ret_opt);
    req_opt.hdr.len = sizeof req_opt;
    req_opt.hdr.level = kOT_INET_IP;
    req_opt.hdr.name = opt_name;
    req_opt.hdr.status = 0;
    req_opt.group_addr = group_ip;
    req_opt.iface_addr = iface_ip;

    memset(&req, 0, sizeof req);
    memset(&ret, 0, sizeof ret);
    req.opt.buf = (UInt8 *)&req_opt;
    req.opt.len = sizeof req_opt;
    req.opt.maxlen = sizeof req_opt;
    req.flags = kOT_T_NEGOTIATE;

    ret.opt.buf = (UInt8 *)&ret_opt;
    ret.opt.len = 0;
    ret.opt.maxlen = sizeof ret_opt;

    err = api->opt_mgmt(ep, &req, &ret);
    if (err != noErr)
        return err;
    if (ret_opt.hdr.status != kOT_T_SUCCESS)
        return -(OSStatus)(ret_opt.hdr.status ? ret_opt.hdr.status : 1);
    return noErr;
}

static OSStatus send_udp_text(OtApi *api, EndpointRef ep, InetHost dst_ip,
                              UInt16 dst_port, const char *text)
{
    InetAddress dst;
    TUnitData ud;
    init_inet_addr(&dst, dst_ip, dst_port);
    memset(&ud, 0, sizeof ud);
    ud.addr.buf = (UInt8 *)&dst;
    ud.addr.len = sizeof dst;
    ud.addr.maxlen = sizeof dst;
    ud.udata.buf = (UInt8 *)text;
    ud.udata.len = (UInt32)strlen(text);
    ud.udata.maxlen = ud.udata.len;
    return api->snd_udata(ep, &ud);
}

static int run_multicast_gen(OtApi *api, ProbeLog *log, const Plan *plan,
                             unsigned gen, InetHost iface_ip)
{
    const InetHost group_active = (gen == 0u) ? plan->g0_group : plan->g1_group;
    const InetHost group_stale = (gen == 0u) ? plan->g1_group : plan->g0_group;
    const char *n_join = (gen == 0u) ? plan->g0_nonce_join : plan->g1_nonce_join;
    const char *n_left = (gen == 0u) ? plan->g0_nonce_left : plan->g1_nonce_left;
    const char *n_fence = (gen == 0u) ? plan->g0_nonce_fence : plan->g1_nonce_fence;
    const char *n_stale = (gen == 0u) ? plan->g0_nonce_stale : plan->g1_nonce_stale;
    char grp_s[24], stale_s[24], beacon[192], rx_buf[256];
    EndpointRef ep = NULL;
    OSStatus err = noErr;
    TBind req_bind;
    InetAddress bind_addr, src_addr;
    unsigned passed = 0, failed = 0;
    unsigned join_rx = 0, stale_rx = 0, left_rx = 0, fence_rx = 0;
    unsigned long start_ticks, last_beacon;

    format_ipv4(group_active, grp_s, sizeof grp_s);
    format_ipv4(group_stale, stale_s, sizeof stale_s);

    ep = api->open_ep_ctx(api->create_config("udp"), 0, NULL, &err, api->ctx);
    if (!ep || err != noErr) {
        log_line(log, "FAIL MCAST_OPEN gen=%u err=%ld", gen, (long)err);
        log_line(log, "SUMMARY mode=multicast-restart gen=%u passed=0 failed=1", gen);
        return 1;
    }
    (void)api->set_sync(ep);
    if (api->set_blocking)
        (void)api->set_blocking(ep);

    init_inet_addr(&bind_addr, kOTAnyInetAddress, plan->mcast_port);
    memset(&req_bind, 0, sizeof req_bind);
    req_bind.addr.buf = (UInt8 *)&bind_addr;
    req_bind.addr.len = sizeof bind_addr;
    req_bind.addr.maxlen = sizeof bind_addr;
    err = api->bind(ep, &req_bind, NULL);
    if (err != noErr) {
        (void)api->close_provider(ep);
        log_line(log, "FAIL MCAST_BIND gen=%u err=%ld", gen, (long)err);
        log_line(log, "SUMMARY mode=multicast-restart gen=%u passed=0 failed=1", gen);
        return 1;
    }

    err = set_udp_multicast(api, ep, kOT_IP_ADD_MEMBERSHIP, group_active,
                            iface_ip ? iface_ip : kOTAnyInetAddress);
    if (err != noErr) {
        (void)api->close_provider(ep);
        log_line(log, "FAIL MCAST_JOIN gen=%u group=%s err=%ld", gen, grp_s, (long)err);
        log_line(log, "SUMMARY mode=multicast-restart gen=%u passed=0 failed=1", gen);
        return 1;
    }
    if (api->set_nonblocking)
        (void)api->set_nonblocking(ep);

    snprintf(beacon, sizeof beacon, "JOIN:%u:%s:%s:%s:%s\n",
             gen, grp_s, n_join, stale_s, n_stale);
    start_ticks = TickCount();
    last_beacon = 0;
    while ((TickCount() - start_ticks) < 900UL) {
        TUnitData ud;
        OTFlags flags = 0;
        if (last_beacon == 0 || (TickCount() - last_beacon) >= 45UL) {
            (void)send_udp_text(api, ep, plan->peer_ip, plan->udp_port, beacon);
            last_beacon = TickCount();
        }
        memset(&src_addr, 0, sizeof src_addr);
        memset(rx_buf, 0, sizeof rx_buf);
        memset(&ud, 0, sizeof ud);
        ud.addr.buf = (UInt8 *)&src_addr;
        ud.addr.maxlen = sizeof src_addr;
        ud.udata.buf = (UInt8 *)rx_buf;
        ud.udata.maxlen = sizeof rx_buf - 1;
        err = api->rcv_udata(ep, &ud, &flags);
        if (err == noErr && ud.udata.len > 0) {
            rx_buf[ud.udata.len] = '\0';
            if (strstr(rx_buf, n_stale) != NULL)
                ++stale_rx;
            if (strstr(rx_buf, n_join) != NULL)
                ++join_rx;
            if (join_rx > 0u)
                break;
        } else {
            yield_briefly();
        }
    }
    if (join_rx > 0u && stale_rx == 0u) {
        ++passed;
        log_line(log, "PASS MCAST_JOIN gen=%u group=%s nonce=%s join_rx=%u stale_rx=%u",
                 gen, grp_s, n_join, join_rx, stale_rx);
    } else {
        ++failed;
        log_line(log, "FAIL MCAST_JOIN gen=%u group=%s join_rx=%u stale_rx=%u",
                 gen, grp_s, join_rx, stale_rx);
    }

    if (api->set_blocking)
        (void)api->set_blocking(ep);
    err = set_udp_multicast(api, ep, kOT_IP_DROP_MEMBERSHIP, group_active,
                            iface_ip ? iface_ip : kOTAnyInetAddress);
    if (err != noErr) {
        ++failed;
        log_line(log, "FAIL MCAST_LEAVE gen=%u group=%s err=%ld", gen, grp_s, (long)err);
        (void)api->close_provider(ep);
        log_line(log, "SUMMARY mode=multicast-restart gen=%u passed=%u failed=%u",
                 gen, passed, failed);
        return 1;
    }
    if (api->set_nonblocking)
        (void)api->set_nonblocking(ep);

    start_ticks = TickCount();
    while ((TickCount() - start_ticks) < 15UL) {
        TUnitData ud;
        OTFlags flags = 0;
        memset(&ud, 0, sizeof ud);
        ud.addr.buf = (UInt8 *)&src_addr;
        ud.addr.maxlen = sizeof src_addr;
        ud.udata.buf = (UInt8 *)rx_buf;
        ud.udata.maxlen = sizeof rx_buf - 1;
        if (api->rcv_udata(ep, &ud, &flags) != noErr)
            yield_briefly();
    }

    snprintf(beacon, sizeof beacon, "LEAVE:%u:%s:%s:%s\n",
             gen, grp_s, n_left, n_fence);
    start_ticks = TickCount();
    last_beacon = 0;
    while ((TickCount() - start_ticks) < 900UL) {
        TUnitData ud;
        OTFlags flags = 0;
        if (last_beacon == 0 || (TickCount() - last_beacon) >= 45UL) {
            (void)send_udp_text(api, ep, plan->peer_ip, plan->udp_port, beacon);
            last_beacon = TickCount();
        }
        memset(&src_addr, 0, sizeof src_addr);
        memset(rx_buf, 0, sizeof rx_buf);
        memset(&ud, 0, sizeof ud);
        ud.addr.buf = (UInt8 *)&src_addr;
        ud.addr.maxlen = sizeof src_addr;
        ud.udata.buf = (UInt8 *)rx_buf;
        ud.udata.maxlen = sizeof rx_buf - 1;
        err = api->rcv_udata(ep, &ud, &flags);
        if (err == noErr && ud.udata.len > 0) {
            rx_buf[ud.udata.len] = '\0';
            if (strstr(rx_buf, n_left) != NULL)
                ++left_rx;
            if (strstr(rx_buf, n_stale) != NULL)
                ++stale_rx;
            if (strstr(rx_buf, n_fence) != NULL) {
                ++fence_rx;
                break;
            }
        } else {
            yield_briefly();
        }
    }

    if (fence_rx == 1u && left_rx == 0u && stale_rx == 0u) {
        ++passed;
        log_line(log, "PASS MCAST_LEAVE gen=%u group=%s fence=%s left_rx=%u fence_rx=%u stale_rx=%u",
                 gen, grp_s, n_fence, left_rx, fence_rx, stale_rx);
    } else {
        ++failed;
        log_line(log, "FAIL MCAST_LEAVE gen=%u group=%s left_rx=%u fence_rx=%u stale_rx=%u",
                 gen, grp_s, left_rx, fence_rx, stale_rx);
    }

    (void)api->close_provider(ep);
    log_line(log, "SUMMARY mode=multicast-restart gen=%u passed=%u failed=%u",
             gen, passed, failed);
    return failed == 0 ? 0 : 1;
}

int main(void)
{
    short vref = 0;
    ProbeLog log;
    Plan plan;
    OtApi api;
    InetHost iface_ip = 0;
    const char *log_name = "ot_net_recovery.txt";
    unsigned mcast_gen = 0u;
    int rc = 1;

    if (!find_testout_vref(&vref))
        return 1;
    (void)read_plan(vref, &plan);
    if (strcmp(plan.mode, "multicast-restart") == 0) {
        if (file_exists(vref, "ot_net_mcast_g0.txt")) {
            mcast_gen = 1u;
            log_name = "ot_net_mcast_g1.txt";
        } else {
            mcast_gen = 0u;
            log_name = "ot_net_mcast_g0.txt";
        }
    }

    if (!log_open(&log, vref, log_name))
        return 1;

    log_line(&log, "BEGIN probe=OtNetRecoveryProbe mode=%s gen=%u", plan.mode, mcast_gen);
    if (!ot_api_load(&api, &log)) {
        log_line(&log, "SUMMARY mode=%s passed=0 failed=1", plan.mode);
        log_close(&log);
        return 1;
    }

    {
        unsigned long wait_start = TickCount();
        OSStatus werr = noErr;
        EndpointRef warm = api.open_ep_ctx(api.create_config("udp"), 0, NULL, &werr, api.ctx);
        if (warm && werr == noErr) {
            TBind wb;
            InetAddress wa;
            (void)api.set_sync(warm);
            init_inet_addr(&wa, kOTAnyInetAddress, 0);
            memset(&wb, 0, sizeof wb);
            wb.addr.buf = (UInt8 *)&wa;
            wb.addr.len = sizeof wa;
            wb.addr.maxlen = sizeof wa;
            (void)api.bind(warm, &wb, NULL);
            while ((TickCount() - wait_start) < 600UL) {
                log_iface_info(&api, &log, &iface_ip);
                if (iface_ip != 0u)
                    break;
                {
                    unsigned long pause_start = TickCount();
                    while ((TickCount() - pause_start) < 30UL)
                        yield_briefly();
                }
            }
            (void)api.close_provider(warm);
        } else {
            log_line(&log, "WARN warm udp open err=%ld", (long)werr);
            log_iface_info(&api, &log, &iface_ip);
        }
    }

    if (strcmp(plan.mode, "multicast-restart") == 0)
        rc = run_multicast_gen(&api, &log, &plan, mcast_gen, iface_ip);
    else
        rc = run_tcp_recovery_mode(&api, &log, &plan);

    ot_api_unload(&api);
    log_close(&log);
    return rc;
}
