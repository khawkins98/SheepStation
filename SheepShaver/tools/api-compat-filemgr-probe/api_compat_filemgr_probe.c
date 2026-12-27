/*
 * api_compat_filemgr_probe.c - Issue #205 Section 9A File Manager pilot probe.
 *
 * Exercises deterministic Mac OS 9 File Manager and Resource Manager behavior
 * inside a fresh disposable subdirectory on the guest startup volume (and
 * cleans up after itself):
 *   1. Dual-fork read/write and cross-fork isolation (FSpCreate, FSpOpenDF,
 *      FSpOpenRF, deterministic byte payloads, SetEOF/GetEOF, SHA-256 digests
 *      and guarded raw buffer dumps).
 *   2. Catalog / Finder metadata and directory lifecycle (FSpGetFInfo,
 *      FSpSetFInfo, PBGetCatInfoSync logical/physical fork lengths,
 *      FSpDirCreate, FSpRename, FSpDelete, non-asserted crDat/mdDat).
 *   3. Resource Manager type+ID identity (FSpCreateResFile, FSpOpenResFile,
 *      AddResource, WriteResource, Get1Resource with two distinct resource
 *      types sharing ID 128, Count1Resources, RemoveResource).
 *   4. Deterministic OSErr checks (fnfErr=-43, dupFNErr=-48, eofErr=-39,
 *      resNotFound=-192, bdNamErr=-37, rfNumErr=-51).
 *
 * Portability contract (checked by tools/tests/test_api_compat_filemgr.py):
 * this file uses only documented Mac OS 9 Toolbox, File Manager, Resource
 * Manager, Gestalt, Process Manager and Name Registry calls. It includes no
 * SheepStation testbench header, reads no host low-memory signature, executes
 * no emulator opcode and contains no inline assembly, so the exact same PEF
 * binary runs unmodified on a physical PowerPC Mac OS 9.2.2 machine and inside
 * SheepStation. Results go to "api_compat_probe.txt" on a volume named
 * "TestOut" when one is mounted, otherwise beside the application.
 */
#include <Multiverse.h>

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define PROBE_ID "filemgr-dual-fork-rsrc-v1"
#define PROBE_SCHEMA "api-compat-probe-v1"
#define OUTPUT_NAME "api_compat_probe.txt"
#define ROUTE_NAME "api_compat_route.txt"

/* Apple Universal Interfaces 3.4 NameRegistry.h C ABI (NameRegistryLib). */
typedef int32_t AcOSStatus;
typedef struct AcRegEntryID {
    uint32_t contents[4];
} AcRegEntryID;
typedef uint32_t AcRegPropertyValueSize;
extern AcOSStatus RegistryEntryIDInit(AcRegEntryID *id);
extern AcOSStatus RegistryEntryIDDispose(AcRegEntryID *id);
extern AcOSStatus RegistryCStrEntryLookup(const AcRegEntryID *searchPointID,
                                          const char *pathName,
                                          AcRegEntryID *foundEntry);
extern AcOSStatus RegistryPropertyGet(const AcRegEntryID *entryID,
                                      const char *propertyName,
                                      void *propertyValue,
                                      AcRegPropertyValueSize *propertySize);

enum {
    kInputSeed = 0x5EEDF11Eu,
    kGuardBytes = 64,
    kDumpRowBytes = 256,
    kDataV1Bytes = 1536,
    kRsrcV1Bytes = 768,
    kDataV2Bytes = 1024,
    kResAlphaBytes = 512,
    kResBetaBytes = 384,
    kSharedResID = 128,
    kFinderFlagsMask = 0x2800u, /* kHasBundle (0x2000) | kIsStationery (0x0800) */
    kOnSystemDiskVRef = -32768,
    kCapsMagic = 0x53534443u, /* 'SSDC' */
    kHoldTicks = 1800u
};

/* Payload generator tags shared with the host analytic model. */
enum {
    kTagDataV1 = 0xD1000000u,
    kTagRsrcV1 = 0xF1000000u,
    kTagDataV2 = 0xD2000000u,
    kTagResAlpha = 0xA1000000u,
    kTagResBeta = 0xB2000000u
};

/* ---- SHA-256 (FIPS 180-4), byte oriented so host and guest agree ---- */
typedef struct Sha256 {
    uint32_t h[8];
    uint8_t buf[64];
    uint32_t buf_len;
    uint32_t total_lo;
    uint32_t total_hi;
} Sha256;

static const uint32_t kSha256K[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

static uint32_t rotr32(uint32_t x, unsigned n)
{
    return (x >> n) | (x << (32u - n));
}

static void sha256_init(Sha256 *s)
{
    static const uint32_t kInit[8] = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
    };
    memcpy(s->h, kInit, sizeof kInit);
    s->buf_len = 0u;
    s->total_lo = 0u;
    s->total_hi = 0u;
}

static void sha256_block(Sha256 *s, const uint8_t *p)
{
    uint32_t w[64];
    uint32_t a, b, c, d, e, f, g, h;
    unsigned i;

    for (i = 0u; i < 16u; ++i) {
        w[i] = ((uint32_t)p[4u * i] << 24) | ((uint32_t)p[4u * i + 1u] << 16) |
               ((uint32_t)p[4u * i + 2u] << 8) | (uint32_t)p[4u * i + 3u];
    }
    for (i = 16u; i < 64u; ++i) {
        uint32_t s0 = rotr32(w[i - 15u], 7) ^ rotr32(w[i - 15u], 18) ^ (w[i - 15u] >> 3);
        uint32_t s1 = rotr32(w[i - 2u], 17) ^ rotr32(w[i - 2u], 19) ^ (w[i - 2u] >> 10);
        w[i] = w[i - 16u] + s0 + w[i - 7u] + s1;
    }
    a = s->h[0]; b = s->h[1]; c = s->h[2]; d = s->h[3];
    e = s->h[4]; f = s->h[5]; g = s->h[6]; h = s->h[7];
    for (i = 0u; i < 64u; ++i) {
        uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        uint32_t ch = (e & f) ^ (~e & g);
        uint32_t t1 = h + S1 + ch + kSha256K[i] + w[i];
        uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        uint32_t mj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + mj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    s->h[0] += a; s->h[1] += b; s->h[2] += c; s->h[3] += d;
    s->h[4] += e; s->h[5] += f; s->h[6] += g; s->h[7] += h;
}

static void sha256_update(Sha256 *s, const void *data, uint32_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t old_lo = s->total_lo;

    s->total_lo += len;
    if (s->total_lo < old_lo) {
        s->total_hi++;
    }
    while (len > 0u) {
        uint32_t take = 64u - s->buf_len;
        if (take > len) {
            take = len;
        }
        memcpy(s->buf + s->buf_len, p, take);
        s->buf_len += take;
        p += take;
        len -= take;
        if (s->buf_len == 64u) {
            sha256_block(s, s->buf);
            s->buf_len = 0u;
        }
    }
}

static void sha256_byte(Sha256 *s, uint8_t b)
{
    sha256_update(s, &b, 1u);
}

static void sha256_final_hex(Sha256 *s, char out[65])
{
    static const char kHex[] = "0123456789abcdef";
    uint32_t bits_hi = (s->total_hi << 3) | (s->total_lo >> 29);
    uint32_t bits_lo = s->total_lo << 3;
    uint8_t len_be[8];
    unsigned i;

    sha256_byte(s, 0x80u);
    while (s->buf_len != 56u) {
        sha256_byte(s, 0x00u);
    }
    for (i = 0u; i < 4u; ++i) {
        len_be[i] = (uint8_t)(bits_hi >> (24u - 8u * i));
        len_be[4u + i] = (uint8_t)(bits_lo >> (24u - 8u * i));
    }
    sha256_update(s, len_be, 8u);
    for (i = 0u; i < 32u; ++i) {
        uint8_t v = (uint8_t)(s->h[i / 4u] >> (24u - 8u * (i % 4u)));
        out[2u * i] = kHex[v >> 4];
        out[2u * i + 1u] = kHex[v & 15u];
    }
    out[64] = '\0';
}

static void sha256_buffer_hex(const uint8_t *data, uint32_t len, char out[65])
{
    Sha256 s;
    sha256_init(&s);
    sha256_update(&s, data, len);
    sha256_final_hex(&s, out);
}

/* ---- deterministic payload and guard generators shared with host model ---- */
static uint32_t mix32(uint32_t x)
{
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

static uint8_t sentinel_byte(uint32_t offset)
{
    return (uint8_t)(((offset * 0x9Du) ^ 0xC3u) & 0xFFu);
}

static uint8_t payload_byte(uint32_t tag, uint32_t index)
{
    return (uint8_t)(mix32(kInputSeed ^ (tag | index)) & 0xFFu);
}

static void fill_payload(uint8_t *dst, uint32_t len, uint32_t tag)
{
    uint32_t i;
    for (i = 0u; i < len; ++i) {
        dst[i] = payload_byte(tag, i);
    }
}

static void init_guarded_rx(uint8_t *buf, uint32_t payload_bytes)
{
    uint32_t i;
    for (i = 0u; i < (uint32_t)kGuardBytes; ++i) {
        buf[i] = sentinel_byte(i);
        buf[kGuardBytes + payload_bytes + i] =
            sentinel_byte((uint32_t)kGuardBytes + payload_bytes + i);
    }
    memset(buf + kGuardBytes, 0x5Au, payload_bytes);
}

/* Guarded static buffers: [64B head guard][payload][64B tail guard]. */
static uint8_t g_tx_buf[kDataV1Bytes];
static uint8_t g_df_v1_rx[kGuardBytes + kDataV1Bytes + kGuardBytes];
static uint8_t g_rf_v1_rx[kGuardBytes + kRsrcV1Bytes + kGuardBytes];
static uint8_t g_df_v2_rx[kGuardBytes + kDataV2Bytes + kGuardBytes];
static uint8_t g_rf_iso_rx[kGuardBytes + kRsrcV1Bytes + kGuardBytes];
static uint8_t g_res_alpha_rx[kGuardBytes + kResAlphaBytes + kGuardBytes];
static uint8_t g_res_beta_rx[kGuardBytes + kResBetaBytes + kGuardBytes];
static uint8_t g_res_beta_post_rx[kGuardBytes + kResBetaBytes + kGuardBytes];

/* ---- output journal: plain File Manager calls only ---- */
typedef struct Journal {
    short refnum;
    short vrefnum;
    Boolean open;
    Boolean io_failed;
} Journal;

static void pstr_from_cstr(const char *c, unsigned char p[256])
{
    size_t n = strlen(c);
    if (n > 255u) {
        n = 255u;
    }
    p[0] = (unsigned char)n;
    memcpy(p + 1, c, n);
}

static Boolean find_volume_named(const char *name, short *out_vref)
{
    HParamBlockRec pb;
    Str63 vname;
    short idx;
    size_t len = strlen(name);

    for (idx = 1; idx <= 32; ++idx) {
        memset(&pb, 0, sizeof pb);
        memset(vname, 0, sizeof vname);
        pb.volumeParam.ioNamePtr = vname;
        pb.volumeParam.ioVolIndex = idx;
        if (PBHGetVInfoSync(&pb) != noErr) {
            break;
        }
        if ((size_t)vname[0] == len && memcmp(vname + 1, name, len) == 0) {
            *out_vref = pb.volumeParam.ioVRefNum;
            return true;
        }
    }
    return false;
}

static OSErr own_app_spec(FSSpec *spec)
{
    ProcessSerialNumber psn;
    ProcessInfoRec info;
    OSErr err = GetCurrentProcess(&psn);

    if (err != noErr) {
        return err;
    }
    memset(&info, 0, sizeof info);
    info.processInfoLength = sizeof info;
    info.processName = NULL;
    info.processAppSpec = spec;
    return GetProcessInformation(&psn, &info);
}

static OSErr output_spec(const char *name, FSSpec *spec)
{
    Str255 pname;
    FSSpec app;
    short vref = 0;
    OSErr err;

    pstr_from_cstr(name, pname);
    if (find_volume_named("TestOut", &vref)) {
        return FSMakeFSSpec(vref, 2L, pname, spec);
    }
    err = own_app_spec(&app);
    if (err != noErr) {
        return err;
    }
    return FSMakeFSSpec(app.vRefNum, app.parID, pname, spec);
}

static Boolean journal_open(Journal *j)
{
    FSSpec spec;
    OSErr err;

    memset(j, 0, sizeof *j);
    err = output_spec(OUTPUT_NAME, &spec);
    if (err != noErr && err != fnfErr) {
        return false;
    }
    err = FSpCreate(&spec, 'ttxt', 'TEXT', smSystemScript);
    if (err != noErr && err != dupFNErr) {
        return false;
    }
    if (FSpOpenDF(&spec, fsRdWrPerm, &j->refnum) != noErr) {
        return false;
    }
    (void)SetEOF(j->refnum, 0);
    j->vrefnum = spec.vRefNum;
    j->open = true;
    return true;
}

static void journal_write(Journal *j, const char *text, size_t n)
{
    LONGINT cnt = (LONGINT)n;
    if (!j->open) {
        return;
    }
    if (FSWrite(j->refnum, &cnt, text) != noErr || cnt != (LONGINT)n) {
        j->io_failed = true;
    }
}

static void jline(Journal *j, const char *fmt, ...)
{
    static char buf[1200];
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof buf - 2u, fmt, ap);
    va_end(ap);
    if (n < 0) {
        j->io_failed = true;
        return;
    }
    if ((size_t)n > sizeof buf - 2u) {
        j->io_failed = true;
        n = (int)(sizeof buf - 2u);
    }
    buf[n++] = '\n';
    journal_write(j, buf, (size_t)n);
}

static void journal_close(Journal *j)
{
    if (!j->open) {
        return;
    }
    (void)FlushVol(NULL, j->vrefnum);
    (void)FSClose(j->refnum);
    j->open = false;
}

static void hex_bytes(const uint8_t *p, uint32_t n, char *out)
{
    static const char kHex[] = "0123456789abcdef";
    uint32_t i;
    for (i = 0u; i < n; ++i) {
        out[2u * i] = kHex[p[i] >> 4];
        out[2u * i + 1u] = kHex[p[i] & 15u];
    }
    out[2u * n] = '\0';
}

/* ---- provenance ---- */
static void emit_gestalt(Journal *j, const char *key, OSType sel, int mode)
{
    LONGINT resp = 0;
    OSErr err = Gestalt(sel, &resp);
    if (err != noErr) {
        jline(j, "%s=unavailable(err=%d)", key, (int)err);
    } else if (mode == 4) {
        jline(j, "%s=0x%04lx", key, (unsigned long)resp & 0xFFFFul);
    } else if (mode == 8) {
        jline(j, "%s=0x%08lx", key, (unsigned long)resp & 0xFFFFFFFFul);
    } else {
        jline(j, "%s=%ld", key, (long)resp);
    }
}

static void emit_probe_sha256(Journal *j)
{
    FSSpec app;
    short ref = 0;
    static uint8_t chunk[4096];
    Sha256 s;
    char hex[65];
    unsigned long total = 0ul;
    OSErr err = own_app_spec(&app);

    if (err == noErr) {
        err = FSpOpenDF(&app, fsRdPerm, &ref);
    }
    if (err != noErr) {
        jline(j, "probe_sha256=unavailable(err=%d)", (int)err);
        return;
    }
    sha256_init(&s);
    for (;;) {
        LONGINT cnt = (LONGINT)sizeof chunk;
        err = FSRead(ref, &cnt, chunk);
        if (cnt > 0) {
            sha256_update(&s, chunk, (uint32_t)cnt);
            total += (unsigned long)cnt;
        }
        if (err != noErr) {
            break;
        }
    }
    (void)FSClose(ref);
    if (err != eofErr) {
        jline(j, "probe_sha256=unavailable(err=%d)", (int)err);
        return;
    }
    sha256_final_hex(&s, hex);
    jline(j, "probe_sha256=%s", hex);
    jline(j, "probe_data_fork_bytes=%lu", total);
}

static void emit_extensions(Journal *j)
{
    short vref = 0;
    int32_t dir_id = 0;
    short idx;
    unsigned long count = 0ul;
    Sha256 s;
    char hex[65];
    OSErr err = FindFolder(kOnSystemDiskVRef, 'extn', false, &vref, &dir_id);

    if (err != noErr) {
        jline(j, "extensions=unavailable(err=%d)", (int)err);
        return;
    }
    sha256_init(&s);
    for (idx = 1; idx < 2048; ++idx) {
        CInfoPBRec pb;
        Str255 name;
        memset(&pb, 0, sizeof pb);
        name[0] = 0;
        pb.hFileInfo.ioNamePtr = name;
        pb.hFileInfo.ioVRefNum = vref;
        pb.hFileInfo.ioDirID = dir_id;
        pb.hFileInfo.ioFDirIndex = idx;
        if (PBGetCatInfoSync(&pb) != noErr) {
            break;
        }
        sha256_update(&s, name, (uint32_t)name[0] + 1u);
        if (pb.hFileInfo.ioFlAttrib & 0x10) {
            sha256_update(&s, "fold", 4u);
        } else {
            OSType t = pb.hFileInfo.ioFlFndrInfo.fdType;
            OSType c = pb.hFileInfo.ioFlFndrInfo.fdCreator;
            uint8_t tc[8];
            unsigned k;
            for (k = 0u; k < 4u; ++k) {
                tc[k] = (uint8_t)(t >> (24u - 8u * k));
                tc[4u + k] = (uint8_t)(c >> (24u - 8u * k));
            }
            sha256_update(&s, tc, 8u);
        }
        count++;
    }
    sha256_final_hex(&s, hex);
    jline(j, "extensions=count:%lu,sha256:%s", count, hex);
}

static void emit_display(Journal *j)
{
    GDHandle gd = GetMainDevice();
    if (gd == NULL || (**gd).gdPMap == NULL) {
        jline(j, "display_pixel_format=unavailable");
        return;
    }
    {
        PixMapHandle pm = (**gd).gdPMap;
        jline(j, "display_pixel_format=%dbpp/type%d/cmp%dx%d",
              (int)(**pm).pixelSize, (int)(**pm).pixelType,
              (int)(**pm).cmpCount, (int)(**pm).cmpSize);
    }
}

static void read_route_hint(char *out, size_t cap)
{
    FSSpec spec;
    short ref = 0;
    LONGINT cnt;
    size_t n;

    out[0] = '\0';
    if (output_spec(ROUTE_NAME, &spec) != noErr || FSpOpenDF(&spec, fsRdPerm, &ref) != noErr) {
        return;
    }
    cnt = (LONGINT)(cap - 1u);
    (void)FSRead(ref, &cnt, out);
    (void)FSClose(ref);
    n = (cnt > 0) ? (size_t)cnt : 0u;
    out[n] = '\0';
    while (n > 0u && (out[n - 1u] == '\r' || out[n - 1u] == '\n' || out[n - 1u] == ' ')) {
        out[--n] = '\0';
    }
}

static void emit_route(Journal *j)
{
    AcRegEntryID node;
    char model[64];
    char root_model[64];
    char hint[64];
    uint32_t caps[4] = {0u, 0u, 0u, 0u};
    AcRegPropertyValueSize sz;
    AcOSStatus st;
    AcOSStatus caps_st = -1;
    const char *route = "hardware-ppc-922";
    char basis[96];

    memset(model, 0, sizeof model);
    memset(root_model, 0, sizeof root_model);
    strcpy(basis, "no-sheepstation-identity");

    (void)RegistryEntryIDInit(&node);
    st = RegistryCStrEntryLookup(NULL, "Devices:device-tree", &node);
    if (st == noErr) {
        sz = sizeof root_model - 1u;
        (void)RegistryPropertyGet(&node, "model", root_model, &sz);
    }
    (void)RegistryEntryIDDispose(&node);
    jline(j, "machine_model=%s", root_model[0] ? root_model : "unavailable");

    (void)RegistryEntryIDInit(&node);
    st = RegistryCStrEntryLookup(NULL, "Devices:device-tree:pci:video", &node);
    if (st == noErr) {
        sz = sizeof model - 1u;
        (void)RegistryPropertyGet(&node, "model", model, &sz);
        sz = sizeof caps;
        caps_st = RegistryPropertyGet(&node, "SheepStation,display-caps", caps, &sz);
        if ((caps_st == noErr && sz == 16u && caps[0] == kCapsMagic) ||
            strcmp(model, "NewSheep Virtual Display") == 0) {
            /* Local HFS+ startup volume runs stock guest Mac OS 9 File Manager
             * and Resource Manager over emulated Core99 ATA. */
            route = "sheepstation-guest-fallback";
            strcpy(basis, "nr-guest-file-manager:ata-hfsplus");
        }
    }
    (void)RegistryEntryIDDispose(&node);
    jline(j, "video_model=%s", model[0] ? model : "unavailable");
    jline(j, "active_route=%s", route);
    jline(j, "route_basis=%s", basis);
    read_route_hint(hint, sizeof hint);
    jline(j, "declared_route=%s", hint[0] ? hint : "none");
}

/* ---- guarded buffer audit + raw hex dump helper ---- */
static void emit_buffer_audit(Journal *j, const char *name, const uint8_t *buf,
                              uint32_t payload_bytes, uint32_t tag, Boolean *self_ok)
{
    static char hex[2u * kDumpRowBytes + 1u];
    char payload_sha[65], head_sha[65], tail_sha[65];
    unsigned long payload_changed = 0ul, head_changed = 0ul, tail_changed = 0ul;
    uint32_t i;
    uint32_t row = 0u;
    uint32_t pos = 0u;

    sha256_buffer_hex(buf, (uint32_t)kGuardBytes, head_sha);
    sha256_buffer_hex(buf + kGuardBytes, payload_bytes, payload_sha);
    sha256_buffer_hex(buf + kGuardBytes + payload_bytes, (uint32_t)kGuardBytes, tail_sha);

    for (i = 0u; i < (uint32_t)kGuardBytes; ++i) {
        if (buf[i] != sentinel_byte(i)) {
            head_changed++;
        }
        if (buf[kGuardBytes + payload_bytes + i] !=
            sentinel_byte((uint32_t)kGuardBytes + payload_bytes + i)) {
            tail_changed++;
        }
    }
    for (i = 0u; i < payload_bytes; ++i) {
        if (buf[kGuardBytes + i] != payload_byte(tag, i)) {
            payload_changed++;
        }
    }

    jline(j, "case.%s.payload_bytes=%lu", name, (unsigned long)payload_bytes);
    jline(j, "case.%s.guard_bytes=%d", name, (int)kGuardBytes);
    jline(j, "case.%s.payload_sha256=%s", name, payload_sha);
    jline(j, "case.%s.head_guard_sha256=%s", name, head_sha);
    jline(j, "case.%s.tail_guard_sha256=%s", name, tail_sha);
    jline(j, "case.%s.self_payload_changed_bytes=%lu", name, payload_changed);
    jline(j, "case.%s.self_head_guard_changed_bytes=%lu", name, head_changed);
    jline(j, "case.%s.self_tail_guard_changed_bytes=%lu", name, tail_changed);

    /* Dump format: r00 = 64B head guard, r01..rNN = 256B payload rows, tail = 64B tail guard. */
    hex_bytes(buf, (uint32_t)kGuardBytes, hex);
    jline(j, "dump.%s.r%02lu=%s", name, (unsigned long)row++, hex);
    while (pos < payload_bytes) {
        uint32_t chunk = payload_bytes - pos;
        if (chunk > (uint32_t)kDumpRowBytes) {
            chunk = (uint32_t)kDumpRowBytes;
        }
        hex_bytes(buf + kGuardBytes + pos, chunk, hex);
        jline(j, "dump.%s.r%02lu=%s", name, (unsigned long)row++, hex);
        pos += chunk;
    }
    hex_bytes(buf + kGuardBytes + payload_bytes, (uint32_t)kGuardBytes, hex);
    jline(j, "dump.%s.tail=%s", name, hex);

    if (payload_changed != 0ul || head_changed != 0ul || tail_changed != 0ul) {
        *self_ok = false;
    }
}

/* ---- File Manager helpers ---- */
static OSErr make_child_spec(short vref, int32_t dir_id, const char *name, FSSpec *out)
{
    Str255 pname;
    pstr_from_cstr(name, pname);
    return FSMakeFSSpec(vref, dir_id, pname, out);
}

static void best_effort_purge_scratch(short vref, const char *dir_name)
{
    FSSpec dir_spec;
    CInfoPBRec pb;
    Str255 pname;
    int32_t dir_id;
    static const char *const kChildren[] = {
        "DualFork.dat", "RsrcId.rsrc", "SubDir_A", "SubDir_B"
    };
    unsigned i;

    pstr_from_cstr(dir_name, pname);
    if (FSMakeFSSpec(vref, 2L, pname, &dir_spec) != noErr) {
        return;
    }
    memset(&pb, 0, sizeof pb);
    pb.dirInfo.ioNamePtr = dir_spec.name;
    pb.dirInfo.ioVRefNum = dir_spec.vRefNum;
    pb.dirInfo.ioDrDirID = dir_spec.parID;
    pb.dirInfo.ioFDirIndex = 0;
    if (PBGetCatInfoSync(&pb) == noErr && (pb.dirInfo.ioFlAttrib & 0x10)) {
        dir_id = pb.dirInfo.ioDrDirID;
        for (i = 0u; i < (unsigned)(sizeof kChildren / sizeof kChildren[0]); ++i) {
            FSSpec child;
            if (make_child_spec(vref, dir_id, kChildren[i], &child) == noErr) {
                (void)FSpDelete(&child);
            }
        }
    }
    (void)FSpDelete(&dir_spec);
}

static OSErr read_entire_fork(const FSSpec *spec, Boolean is_rsrc, uint8_t *guarded_buf,
                              uint32_t expected_len, LONGINT *out_eof, LONGINT *out_read)
{
    short ref = 0;
    OSErr err;
    LONGINT eof = -1;
    LONGINT cnt = (LONGINT)expected_len;

    init_guarded_rx(guarded_buf, expected_len);
    *out_eof = -1;
    *out_read = 0;

    err = is_rsrc ? FSpOpenRF((FSSpecPtr)spec, fsRdPerm, &ref)
                  : FSpOpenDF((FSSpecPtr)spec, fsRdPerm, &ref);
    if (err != noErr) {
        return err;
    }
    err = GetEOF(ref, &eof);
    if (err == noErr) {
        *out_eof = eof;
        err = FSRead(ref, &cnt, guarded_buf + kGuardBytes);
        *out_read = cnt;
    }
    (void)FSClose(ref);
    return err;
}

/* ---- Case 1: dual-fork read/write and cross-fork isolation ---- */
static void run_dual_fork(Journal *j, short vref, int32_t scratch_dir_id,
                          FSSpec *out_dual_spec, Boolean *self_ok)
{
    FSSpec spec;
    short ref = 0;
    OSErr err_make, err_create;
    OSErr err_open_df = -1, err_write_df = -1, err_eof_df1 = -1;
    OSErr err_open_rf = -1, err_write_rf = -1, err_eof_rf1 = -1;
    OSErr err_read_df1 = -1, err_read_rf1 = -1;
    OSErr err_open_df2 = -1, err_write_df2 = -1, err_seteof_df2 = -1, err_eof_df2 = -1;
    OSErr err_read_rf_iso = -1, err_read_df2 = -1;
    LONGINT eof_df1 = -1, eof_rf1 = -1, eof_df2 = -1;
    LONGINT rx_eof_df1 = -1, rx_cnt_df1 = 0;
    LONGINT rx_eof_rf1 = -1, rx_cnt_rf1 = 0;
    LONGINT rx_eof_rf_iso = -1, rx_cnt_rf_iso = 0;
    LONGINT rx_eof_df2 = -1, rx_cnt_df2 = 0;
    char rf_v1_sha[65], rf_iso_sha[65];
    Boolean rf_isolated = false;

    err_make = make_child_spec(vref, scratch_dir_id, "DualFork.dat", &spec);
    *out_dual_spec = spec;
    err_create = FSpCreate(&spec, 'FMPT', 'FMDT', smSystemScript);

    /* Phase 1: write data fork (1536 B) and resource fork (768 B). */
    if (err_create == noErr) {
        err_open_df = FSpOpenDF(&spec, fsRdWrPerm, &ref);
        if (err_open_df == noErr) {
            LONGINT cnt = (LONGINT)kDataV1Bytes;
            fill_payload(g_tx_buf, (uint32_t)kDataV1Bytes, (uint32_t)kTagDataV1);
            err_write_df = FSWrite(ref, &cnt, g_tx_buf);
            if (err_write_df == noErr && cnt != (LONGINT)kDataV1Bytes) {
                err_write_df = ioErr;
            }
            err_eof_df1 = GetEOF(ref, &eof_df1);
            (void)FSClose(ref);
        }

        err_open_rf = FSpOpenRF(&spec, fsRdWrPerm, &ref);
        if (err_open_rf == noErr) {
            LONGINT cnt = (LONGINT)kRsrcV1Bytes;
            fill_payload(g_tx_buf, (uint32_t)kRsrcV1Bytes, (uint32_t)kTagRsrcV1);
            err_write_rf = FSWrite(ref, &cnt, g_tx_buf);
            if (err_write_rf == noErr && cnt != (LONGINT)kRsrcV1Bytes) {
                err_write_rf = ioErr;
            }
            err_eof_rf1 = GetEOF(ref, &eof_rf1);
            (void)FSClose(ref);
        }

        err_read_df1 = read_entire_fork(&spec, false, g_df_v1_rx, (uint32_t)kDataV1Bytes,
                                        &rx_eof_df1, &rx_cnt_df1);
        err_read_rf1 = read_entire_fork(&spec, true, g_rf_v1_rx, (uint32_t)kRsrcV1Bytes,
                                        &rx_eof_rf1, &rx_cnt_rf1);

        /* Phase 2: overwrite + truncate data fork to 1024 B; verify resource fork untouched. */
        err_open_df2 = FSpOpenDF(&spec, fsRdWrPerm, &ref);
        if (err_open_df2 == noErr) {
            LONGINT cnt = (LONGINT)kDataV2Bytes;
            fill_payload(g_tx_buf, (uint32_t)kDataV2Bytes, (uint32_t)kTagDataV2);
            (void)SetFPos(ref, fsFromStart, 0);
            err_write_df2 = FSWrite(ref, &cnt, g_tx_buf);
            if (err_write_df2 == noErr && cnt != (LONGINT)kDataV2Bytes) {
                err_write_df2 = ioErr;
            }
            err_seteof_df2 = SetEOF(ref, (LONGINT)kDataV2Bytes);
            err_eof_df2 = GetEOF(ref, &eof_df2);
            (void)FSClose(ref);
        }

        err_read_rf_iso = read_entire_fork(&spec, true, g_rf_iso_rx, (uint32_t)kRsrcV1Bytes,
                                           &rx_eof_rf_iso, &rx_cnt_rf_iso);
        err_read_df2 = read_entire_fork(&spec, false, g_df_v2_rx, (uint32_t)kDataV2Bytes,
                                        &rx_eof_df2, &rx_cnt_df2);
    }

    sha256_buffer_hex(g_rf_v1_rx + kGuardBytes, (uint32_t)kRsrcV1Bytes, rf_v1_sha);
    sha256_buffer_hex(g_rf_iso_rx + kGuardBytes, (uint32_t)kRsrcV1Bytes, rf_iso_sha);
    rf_isolated = (err_read_rf_iso == noErr && rx_eof_rf_iso == (LONGINT)kRsrcV1Bytes &&
                   rx_cnt_rf_iso == (LONGINT)kRsrcV1Bytes &&
                   strcmp(rf_v1_sha, rf_iso_sha) == 0);

    jline(j, "case.dual_fork.makespec_err=%d", (int)err_make);
    jline(j, "case.dual_fork.create_err=%d", (int)err_create);
    jline(j, "case.dual_fork.open_df_err=%d", (int)err_open_df);
    jline(j, "case.dual_fork.write_df_err=%d", (int)err_write_df);
    jline(j, "case.dual_fork.eof_df_v1_err=%d", (int)err_eof_df1);
    jline(j, "case.dual_fork.eof_df_v1=%ld", (long)eof_df1);
    jline(j, "case.dual_fork.open_rf_err=%d", (int)err_open_rf);
    jline(j, "case.dual_fork.write_rf_err=%d", (int)err_write_rf);
    jline(j, "case.dual_fork.eof_rf_v1_err=%d", (int)err_eof_rf1);
    jline(j, "case.dual_fork.eof_rf_v1=%ld", (long)eof_rf1);
    jline(j, "case.dual_fork.read_df_v1_err=%d", (int)err_read_df1);
    jline(j, "case.dual_fork.read_df_v1_bytes=%ld", (long)rx_cnt_df1);
    jline(j, "case.dual_fork.read_rf_v1_err=%d", (int)err_read_rf1);
    jline(j, "case.dual_fork.read_rf_v1_bytes=%ld", (long)rx_cnt_rf1);
    jline(j, "case.dual_fork.open_df_v2_err=%d", (int)err_open_df2);
    jline(j, "case.dual_fork.write_df_v2_err=%d", (int)err_write_df2);
    jline(j, "case.dual_fork.seteof_df_v2_err=%d", (int)err_seteof_df2);
    jline(j, "case.dual_fork.eof_df_v2_err=%d", (int)err_eof_df2);
    jline(j, "case.dual_fork.eof_df_v2=%ld", (long)eof_df2);
    jline(j, "case.dual_fork.read_rf_after_df_overwrite_err=%d", (int)err_read_rf_iso);
    jline(j, "case.dual_fork.read_rf_after_df_overwrite_bytes=%ld", (long)rx_cnt_rf_iso);
    jline(j, "case.dual_fork.rf_after_df_overwrite_sha256=%s", rf_iso_sha);
    jline(j, "case.dual_fork.rf_isolated_from_df_overwrite=%d", rf_isolated ? 1 : 0);
    jline(j, "case.dual_fork.read_df_v2_err=%d", (int)err_read_df2);
    jline(j, "case.dual_fork.read_df_v2_bytes=%ld", (long)rx_cnt_df2);

    emit_buffer_audit(j, "dual_df_v1", g_df_v1_rx, (uint32_t)kDataV1Bytes,
                      (uint32_t)kTagDataV1, self_ok);
    emit_buffer_audit(j, "dual_rf_v1", g_rf_v1_rx, (uint32_t)kRsrcV1Bytes,
                      (uint32_t)kTagRsrcV1, self_ok);
    emit_buffer_audit(j, "dual_df_v2", g_df_v2_rx, (uint32_t)kDataV2Bytes,
                      (uint32_t)kTagDataV2, self_ok);

    if ((err_make != noErr && err_make != fnfErr) || err_create != noErr ||
        err_open_df != noErr || err_write_df != noErr || err_eof_df1 != noErr ||
        eof_df1 != (LONGINT)kDataV1Bytes || err_open_rf != noErr ||
        err_write_rf != noErr || err_eof_rf1 != noErr || eof_rf1 != (LONGINT)kRsrcV1Bytes ||
        err_read_df1 != noErr || rx_eof_df1 != (LONGINT)kDataV1Bytes ||
        rx_cnt_df1 != (LONGINT)kDataV1Bytes || err_read_rf1 != noErr ||
        rx_eof_rf1 != (LONGINT)kRsrcV1Bytes || rx_cnt_rf1 != (LONGINT)kRsrcV1Bytes ||
        err_open_df2 != noErr || err_write_df2 != noErr || err_seteof_df2 != noErr ||
        err_eof_df2 != noErr || eof_df2 != (LONGINT)kDataV2Bytes || !rf_isolated ||
        err_read_df2 != noErr || rx_eof_df2 != (LONGINT)kDataV2Bytes ||
        rx_cnt_df2 != (LONGINT)kDataV2Bytes) {
        *self_ok = false;
    }
}

/* ---- Case 2: catalog / Finder metadata & directory create/rename/delete ---- */
static void run_catalog_meta(Journal *j, short vref, int32_t scratch_dir_id,
                             uint32_t alloc_blk_size, const FSSpec *dual_spec,
                             Boolean *self_ok)
{
    FInfo fi1, fi2;
    CInfoPBRec pb;
    FSSpec sub_a, sub_b, probe_old, probe_new;
    Str255 new_name;
    int32_t sub_dir_id = 0;
    OSErr err_get1, err_set = -1, err_get2 = -1, err_cat = -1;
    OSErr err_dir_create = -1, err_dir_cat1 = -1, err_dir_rename = -1;
    OSErr err_old_after = noErr, err_new_after = -1, err_dir_cat2 = -1;
    OSErr err_dir_del = -1, err_after_del = noErr;
    Boolean dir_is_folder = false, renamed_is_folder = false;
    Boolean data_py_valid = false, rsrc_py_valid = false, ts_valid = false;
    uint32_t cr_dat = 0u, md_dat = 0u;

    memset(&fi1, 0, sizeof fi1);
    memset(&fi2, 0, sizeof fi2);
    memset(&pb, 0, sizeof pb);

    err_get1 = FSpGetFInfo((FSSpecPtr)dual_spec, &fi1);
    if (err_get1 == noErr) {
        FInfo updated = fi1;
        updated.fdType = 'FMM2';
        updated.fdCreator = 'NSFM';
        updated.fdFlags = (uint16_t)((updated.fdFlags & ~0x7FFFu) | kFinderFlagsMask);
        err_set = FSpSetFInfo((FSSpecPtr)dual_spec, &updated);
        if (err_set == noErr) {
            err_get2 = FSpGetFInfo((FSSpecPtr)dual_spec, &fi2);
        }
    }

    {
        Str255 fname;
        memcpy(fname, dual_spec->name, (size_t)dual_spec->name[0] + 1u);
        pb.hFileInfo.ioNamePtr = fname;
        pb.hFileInfo.ioVRefNum = dual_spec->vRefNum;
        pb.hFileInfo.ioDirID = dual_spec->parID;
        pb.hFileInfo.ioFDirIndex = 0;
        err_cat = PBGetCatInfoSync(&pb);
    }
    if (err_cat == noErr) {
        cr_dat = (uint32_t)pb.hFileInfo.ioFlCrDat;
        md_dat = (uint32_t)pb.hFileInfo.ioFlMdDat;
        ts_valid = (cr_dat != 0u && md_dat != 0u && md_dat >= cr_dat);
        /* Note: PBHGetVInfoSync scales ioVAlBlkSiz upward on HFS+ volumes > 2 GiB
         * (Apple TN1150) while ioFlPyLen/ioFlRPyLen report the true physical fork
         * allocation in 512-byte sector multiples (4096 B on standard HFS+). */
        if (alloc_blk_size > 0u) {
            data_py_valid = (pb.hFileInfo.ioFlPyLen >= pb.hFileInfo.ioFlLgLen &&
                             pb.hFileInfo.ioFlPyLen > 0 &&
                             ((uint32_t)pb.hFileInfo.ioFlPyLen % 512u) == 0u);
            rsrc_py_valid = (pb.hFileInfo.ioFlRPyLen >= pb.hFileInfo.ioFlRLgLen &&
                             pb.hFileInfo.ioFlRPyLen > 0 &&
                             ((uint32_t)pb.hFileInfo.ioFlRPyLen % 512u) == 0u);
        }
    }

    /* Directory create -> catinfo -> rename -> verify -> delete -> verify gone. */
    (void)make_child_spec(vref, scratch_dir_id, "SubDir_A", &sub_a);
    err_dir_create = FSpDirCreate(&sub_a, smSystemScript, &sub_dir_id);
    if (err_dir_create == noErr) {
        CInfoPBRec dpb;
        Str255 dname;
        memset(&dpb, 0, sizeof dpb);
        memcpy(dname, sub_a.name, (size_t)sub_a.name[0] + 1u);
        dpb.dirInfo.ioNamePtr = dname;
        dpb.dirInfo.ioVRefNum = sub_a.vRefNum;
        dpb.dirInfo.ioDrDirID = sub_a.parID;
        dpb.dirInfo.ioFDirIndex = 0;
        err_dir_cat1 = PBGetCatInfoSync(&dpb);
        if (err_dir_cat1 == noErr) {
            dir_is_folder = ((dpb.dirInfo.ioFlAttrib & 0x10) != 0);
        }

        pstr_from_cstr("SubDir_B", new_name);
        err_dir_rename = FSpRename(&sub_a, new_name);
        err_old_after = make_child_spec(vref, scratch_dir_id, "SubDir_A", &probe_old);
        err_new_after = make_child_spec(vref, scratch_dir_id, "SubDir_B", &sub_b);
        if (err_new_after == noErr) {
            memset(&dpb, 0, sizeof dpb);
            memcpy(dname, sub_b.name, (size_t)sub_b.name[0] + 1u);
            dpb.dirInfo.ioNamePtr = dname;
            dpb.dirInfo.ioVRefNum = sub_b.vRefNum;
            dpb.dirInfo.ioDrDirID = sub_b.parID;
            dpb.dirInfo.ioFDirIndex = 0;
            err_dir_cat2 = PBGetCatInfoSync(&dpb);
            if (err_dir_cat2 == noErr) {
                renamed_is_folder = ((dpb.dirInfo.ioFlAttrib & 0x10) != 0);
            }
            err_dir_del = FSpDelete(&sub_b);
            err_after_del = make_child_spec(vref, scratch_dir_id, "SubDir_B", &probe_new);
        }
    }

    jline(j, "case.catalog_meta.initial_getfinfo_err=%d", (int)err_get1);
    jline(j, "case.catalog_meta.initial_fd_type=0x%08lx", (unsigned long)fi1.fdType);
    jline(j, "case.catalog_meta.initial_fd_creator=0x%08lx", (unsigned long)fi1.fdCreator);
    jline(j, "case.catalog_meta.setfinfo_err=%d", (int)err_set);
    jline(j, "case.catalog_meta.updated_getfinfo_err=%d", (int)err_get2);
    jline(j, "case.catalog_meta.updated_fd_type=0x%08lx", (unsigned long)fi2.fdType);
    jline(j, "case.catalog_meta.updated_fd_creator=0x%08lx", (unsigned long)fi2.fdCreator);
    jline(j, "case.catalog_meta.updated_fd_flags=0x%04x",
          (unsigned)(fi2.fdFlags & kFinderFlagsMask));
    jline(j, "case.catalog_meta.catinfo_err=%d", (int)err_cat);
    jline(j, "case.catalog_meta.cat_fd_type=0x%08lx", (unsigned long)pb.hFileInfo.ioFlFndrInfo.fdType);
    jline(j, "case.catalog_meta.cat_fd_creator=0x%08lx", (unsigned long)pb.hFileInfo.ioFlFndrInfo.fdCreator);
    jline(j, "case.catalog_meta.cat_fd_flags=0x%04x",
          (unsigned)(pb.hFileInfo.ioFlFndrInfo.fdFlags & kFinderFlagsMask));
    jline(j, "case.catalog_meta.data_lg_len=%ld", (long)pb.hFileInfo.ioFlLgLen);
    jline(j, "case.catalog_meta.rsrc_lg_len=%ld", (long)pb.hFileInfo.ioFlRLgLen);
    jline(j, "case.catalog_meta.data_py_len=%ld", (long)pb.hFileInfo.ioFlPyLen);
    jline(j, "case.catalog_meta.rsrc_py_len=%ld", (long)pb.hFileInfo.ioFlRPyLen);
    jline(j, "case.catalog_meta.data_py_valid=%d", data_py_valid ? 1 : 0);
    jline(j, "case.catalog_meta.rsrc_py_valid=%d", rsrc_py_valid ? 1 : 0);
    jline(j, "case.catalog_meta.cr_dat=0x%08lx", (unsigned long)cr_dat);
    jline(j, "case.catalog_meta.md_dat=0x%08lx", (unsigned long)md_dat);
    jline(j, "case.catalog_meta.timestamps_valid=%d", ts_valid ? 1 : 0);
    jline(j, "case.catalog_meta.dir_create_err=%d", (int)err_dir_create);
    jline(j, "case.catalog_meta.dir_id_valid=%d", (sub_dir_id > 2L) ? 1 : 0);
    jline(j, "case.catalog_meta.dir_catinfo_err=%d", (int)err_dir_cat1);
    jline(j, "case.catalog_meta.dir_is_folder=%d", dir_is_folder ? 1 : 0);
    jline(j, "case.catalog_meta.dir_rename_err=%d", (int)err_dir_rename);
    jline(j, "case.catalog_meta.dir_old_name_err=%d", (int)err_old_after);
    jline(j, "case.catalog_meta.dir_new_name_err=%d", (int)err_new_after);
    jline(j, "case.catalog_meta.dir_renamed_catinfo_err=%d", (int)err_dir_cat2);
    jline(j, "case.catalog_meta.dir_renamed_is_folder=%d", renamed_is_folder ? 1 : 0);
    jline(j, "case.catalog_meta.dir_delete_err=%d", (int)err_dir_del);
    jline(j, "case.catalog_meta.dir_after_delete_err=%d", (int)err_after_del);

    if (err_get1 != noErr || fi1.fdType != 'FMDT' || fi1.fdCreator != 'FMPT' ||
        err_set != noErr || err_get2 != noErr ||
        fi2.fdType != 'FMM2' || fi2.fdCreator != 'NSFM' ||
        (fi2.fdFlags & kFinderFlagsMask) != kFinderFlagsMask ||
        err_cat != noErr || pb.hFileInfo.ioFlFndrInfo.fdType != 'FMM2' ||
        pb.hFileInfo.ioFlFndrInfo.fdCreator != 'NSFM' ||
        pb.hFileInfo.ioFlLgLen != (LONGINT)kDataV2Bytes ||
        pb.hFileInfo.ioFlRLgLen != (LONGINT)kRsrcV1Bytes ||
        !data_py_valid || !rsrc_py_valid || !ts_valid ||
        err_dir_create != noErr || sub_dir_id <= 2L ||
        err_dir_cat1 != noErr || !dir_is_folder || err_dir_rename != noErr ||
        err_old_after != fnfErr || err_new_after != noErr ||
        err_dir_cat2 != noErr || !renamed_is_folder ||
        err_dir_del != noErr || err_after_del != fnfErr) {
        *self_ok = false;
    }
}

/* ---- Case 3: Resource Manager type+ID identity (two types sharing ID 128) ---- */
static void run_rsrc_identity(Journal *j, short vref, int32_t scratch_dir_id,
                              FSSpec *out_rsrc_spec, Boolean *self_ok)
{
    FSSpec spec;
    INTEGER prev_res = CurResFile();
    INTEGER res_ref = -1;
    OSErr err_make, err_create_res = -1, err_open1 = -1;
    OSErr err_add_a = -1, err_write_a = -1, err_add_b = -1, err_write_b = -1;
    OSErr err_upd1 = -1, err_close1 = -1, err_open2 = -1;
    OSErr err_get_a = -1, err_get_b = -1, err_rm_a = -1, err_upd2 = -1;
    OSErr err_get_a_after = 0, err_get_b_after = -1, err_close2 = -1;
    INTEGER cnt_a_before = -1, cnt_b_before = -1, cnt_missing = -1;
    INTEGER cnt_a_after = -1, cnt_b_after = -1;
    LONGINT sz_a = -1, sz_b = -1, sz_b_after = -1;
    Boolean a_after_null = false, beta_preserved = false, payloads_distinct = false;
    Boolean data_fork_empty = false;
    char sha_a[65], sha_b[65], sha_b_after[65];

    init_guarded_rx(g_res_alpha_rx, (uint32_t)kResAlphaBytes);
    init_guarded_rx(g_res_beta_rx, (uint32_t)kResBetaBytes);
    init_guarded_rx(g_res_beta_post_rx, (uint32_t)kResBetaBytes);

    err_make = make_child_spec(vref, scratch_dir_id, "RsrcId.rsrc", &spec);
    *out_rsrc_spec = spec;

    FSpCreateResFile(&spec, 'NSFM', 'FMRS', smSystemScript);
    err_create_res = ResError();

    if (err_create_res == noErr) {
        res_ref = FSpOpenResFile(&spec, fsRdWrPerm);
        err_open1 = ResError();
        if (res_ref != -1 && err_open1 == noErr) {
            Handle ha = NewHandle((Size)kResAlphaBytes);
            Handle hb = NewHandle((Size)kResBetaBytes);
            UseResFile(res_ref);
            if (ha != NULL && hb != NULL) {
                HLock(ha);
                fill_payload((uint8_t *)*ha, (uint32_t)kResAlphaBytes, (uint32_t)kTagResAlpha);
                HUnlock(ha);
                AddResource(ha, 'FMA1', kSharedResID, (ConstStringPtr)"\005Alpha");
                err_add_a = ResError();
                if (err_add_a == noErr) {
                    WriteResource(ha);
                    err_write_a = ResError();
                } else {
                    DisposeHandle(ha);
                }

                HLock(hb);
                fill_payload((uint8_t *)*hb, (uint32_t)kResBetaBytes, (uint32_t)kTagResBeta);
                HUnlock(hb);
                AddResource(hb, 'FMB2', kSharedResID, (ConstStringPtr)"\004Beta");
                err_add_b = ResError();
                if (err_add_b == noErr) {
                    WriteResource(hb);
                    err_write_b = ResError();
                } else {
                    DisposeHandle(hb);
                }
            } else {
                if (ha != NULL) DisposeHandle(ha);
                if (hb != NULL) DisposeHandle(hb);
            }
            UpdateResFile(res_ref);
            err_upd1 = ResError();
            CloseResFile(res_ref);
            err_close1 = ResError();
            UseResFile(prev_res);
        }
    }

    /* Re-open resource file from disk to verify persisted type+ID separation. */
    if (err_close1 == noErr) {
        res_ref = FSpOpenResFile(&spec, fsRdWrPerm);
        err_open2 = ResError();
        if (res_ref != -1 && err_open2 == noErr) {
            Handle ha, hb, ha2, hb2;
            UseResFile(res_ref);
            cnt_a_before = Count1Resources('FMA1');
            cnt_b_before = Count1Resources('FMB2');
            cnt_missing = Count1Resources('FMZZ');

            ha = Get1Resource('FMA1', kSharedResID);
            err_get_a = ResError();
            if (ha != NULL) {
                sz_a = GetHandleSize(ha);
                if (sz_a == (LONGINT)kResAlphaBytes) {
                    HLock(ha);
                    memcpy(g_res_alpha_rx + kGuardBytes, *ha, (size_t)kResAlphaBytes);
                    HUnlock(ha);
                }
            }

            hb = Get1Resource('FMB2', kSharedResID);
            err_get_b = ResError();
            if (hb != NULL) {
                sz_b = GetHandleSize(hb);
                if (sz_b == (LONGINT)kResBetaBytes) {
                    HLock(hb);
                    memcpy(g_res_beta_rx + kGuardBytes, *hb, (size_t)kResBetaBytes);
                    HUnlock(hb);
                }
            }

            /* Remove only 'FMA1' ID 128; 'FMB2' ID 128 must remain intact. */
            if (ha != NULL) {
                RemoveResource(ha);
                err_rm_a = ResError();
                DisposeHandle(ha);
            }
            UpdateResFile(res_ref);
            err_upd2 = ResError();

            cnt_a_after = Count1Resources('FMA1');
            cnt_b_after = Count1Resources('FMB2');

            ha2 = Get1Resource('FMA1', kSharedResID);
            err_get_a_after = ResError();
            a_after_null = (ha2 == NULL);

            hb2 = Get1Resource('FMB2', kSharedResID);
            err_get_b_after = ResError();
            if (hb2 != NULL) {
                sz_b_after = GetHandleSize(hb2);
                if (sz_b_after == (LONGINT)kResBetaBytes) {
                    HLock(hb2);
                    memcpy(g_res_beta_post_rx + kGuardBytes, *hb2, (size_t)kResBetaBytes);
                    HUnlock(hb2);
                }
            }

            CloseResFile(res_ref);
            err_close2 = ResError();
            UseResFile(prev_res);
        }
    }

    /* Confirm RsrcId.rsrc has an empty data fork and a populated resource fork. */
    {
        CInfoPBRec pb;
        Str255 fname;
        memset(&pb, 0, sizeof pb);
        memcpy(fname, spec.name, (size_t)spec.name[0] + 1u);
        pb.hFileInfo.ioNamePtr = fname;
        pb.hFileInfo.ioVRefNum = spec.vRefNum;
        pb.hFileInfo.ioDirID = spec.parID;
        pb.hFileInfo.ioFDirIndex = 0;
        if (PBGetCatInfoSync(&pb) == noErr) {
            data_fork_empty = (pb.hFileInfo.ioFlLgLen == 0 && pb.hFileInfo.ioFlRLgLen > 0);
        }
    }

    sha256_buffer_hex(g_res_alpha_rx + kGuardBytes, (uint32_t)kResAlphaBytes, sha_a);
    sha256_buffer_hex(g_res_beta_rx + kGuardBytes, (uint32_t)kResBetaBytes, sha_b);
    sha256_buffer_hex(g_res_beta_post_rx + kGuardBytes, (uint32_t)kResBetaBytes, sha_b_after);
    payloads_distinct = (strcmp(sha_a, sha_b) != 0);
    beta_preserved = (err_get_b_after == noErr && sz_b_after == (LONGINT)kResBetaBytes &&
                      strcmp(sha_b, sha_b_after) == 0);

    jline(j, "case.rsrc_identity.makespec_err=%d", (int)err_make);
    jline(j, "case.rsrc_identity.create_resfile_err=%d", (int)err_create_res);
    jline(j, "case.rsrc_identity.open_resfile_err=%d", (int)err_open1);
    jline(j, "case.rsrc_identity.shared_res_id=%d", (int)kSharedResID);
    jline(j, "case.rsrc_identity.add_alpha_err=%d", (int)err_add_a);
    jline(j, "case.rsrc_identity.write_alpha_err=%d", (int)err_write_a);
    jline(j, "case.rsrc_identity.add_beta_err=%d", (int)err_add_b);
    jline(j, "case.rsrc_identity.write_beta_err=%d", (int)err_write_b);
    jline(j, "case.rsrc_identity.update1_err=%d", (int)err_upd1);
    jline(j, "case.rsrc_identity.close1_err=%d", (int)err_close1);
    jline(j, "case.rsrc_identity.reopen_err=%d", (int)err_open2);
    jline(j, "case.rsrc_identity.count_alpha_before=%d", (int)cnt_a_before);
    jline(j, "case.rsrc_identity.count_beta_before=%d", (int)cnt_b_before);
    jline(j, "case.rsrc_identity.count_missing_type=%d", (int)cnt_missing);
    jline(j, "case.rsrc_identity.get_alpha_err=%d", (int)err_get_a);
    jline(j, "case.rsrc_identity.alpha_bytes=%ld", (long)sz_a);
    jline(j, "case.rsrc_identity.get_beta_err=%d", (int)err_get_b);
    jline(j, "case.rsrc_identity.beta_bytes=%ld", (long)sz_b);
    jline(j, "case.rsrc_identity.payloads_distinct=%d", payloads_distinct ? 1 : 0);
    jline(j, "case.rsrc_identity.remove_alpha_err=%d", (int)err_rm_a);
    jline(j, "case.rsrc_identity.update2_err=%d", (int)err_upd2);
    jline(j, "case.rsrc_identity.count_alpha_after=%d", (int)cnt_a_after);
    jline(j, "case.rsrc_identity.count_beta_after=%d", (int)cnt_b_after);
    jline(j, "case.rsrc_identity.removed_alpha_null=%d", a_after_null ? 1 : 0);
    jline(j, "case.rsrc_identity.removed_alpha_err=%d", (int)err_get_a_after);
    jline(j, "case.rsrc_identity.get_beta_after_err=%d", (int)err_get_b_after);
    jline(j, "case.rsrc_identity.beta_after_sha256=%s", sha_b_after);
    jline(j, "case.rsrc_identity.beta_preserved=%d", beta_preserved ? 1 : 0);
    jline(j, "case.rsrc_identity.close2_err=%d", (int)err_close2);
    jline(j, "case.rsrc_identity.data_fork_empty=%d", data_fork_empty ? 1 : 0);

    emit_buffer_audit(j, "rsrc_alpha", g_res_alpha_rx, (uint32_t)kResAlphaBytes,
                      (uint32_t)kTagResAlpha, self_ok);
    emit_buffer_audit(j, "rsrc_beta", g_res_beta_rx, (uint32_t)kResBetaBytes,
                      (uint32_t)kTagResBeta, self_ok);

    if ((err_make != noErr && err_make != fnfErr) || err_create_res != noErr ||
        err_open1 != noErr || err_add_a != noErr || err_write_a != noErr ||
        err_add_b != noErr || err_write_b != noErr || err_upd1 != noErr ||
        err_close1 != noErr || err_open2 != noErr ||
        cnt_a_before != 1 || cnt_b_before != 1 || cnt_missing != 0 ||
        err_get_a != noErr || sz_a != (LONGINT)kResAlphaBytes ||
        err_get_b != noErr || sz_b != (LONGINT)kResBetaBytes ||
        !payloads_distinct || err_rm_a != noErr || err_upd2 != noErr ||
        cnt_a_after != 0 || cnt_b_after != 1 || !a_after_null ||
        err_get_a_after != noErr || !beta_preserved ||
        err_close2 != noErr || !data_fork_empty) {
        *self_ok = false;
    }
}

/* ---- Case 4: deterministic OSErr checks ---- */
static void run_error_codes(Journal *j, short vref, int32_t scratch_dir_id,
                            const FSSpec *dual_spec, const FSSpec *rsrc_spec,
                            Boolean *self_ok)
{
    FSSpec missing_spec, bad_name_spec;
    short dummy_ref = 0;
    short open_ref = 0;
    INTEGER prev_res = CurResFile();
    INTEGER res_ref = -1;
    OSErr err_fnf_make, err_fnf_open, err_dup_create;
    OSErr err_eof_read = 0, err_get1_missing = -1, err_res_not_found = 0;
    OSErr err_bdnam = 0, err_rfnum = 0;
    LONGINT eof_actual = -1;
    LONGINT dummy_eof = 0;
    INTEGER home_nonres_ref = 0;
    uint8_t tiny[16];
    Boolean res_missing_null = false;

    /* fnfErr (-43): nonexistent file */
    err_fnf_make = make_child_spec(vref, scratch_dir_id, "NoSuchFile.fm", &missing_spec);
    err_fnf_open = FSpOpenDF(&missing_spec, fsRdPerm, &dummy_ref);

    /* dupFNErr (-48): duplicate create on existing DualFork.dat */
    err_dup_create = FSpCreate((FSSpecPtr)dual_spec, 'FMPT', 'FMDT', smSystemScript);

    /* eofErr (-39): read past end of DualFork.dat data fork */
    if (FSpOpenDF((FSSpecPtr)dual_spec, fsRdPerm, &open_ref) == noErr) {
        LONGINT cnt = (LONGINT)sizeof tiny;
        (void)SetFPos(open_ref, fsFromStart, (LONGINT)kDataV2Bytes);
        err_eof_read = FSRead(open_ref, &cnt, tiny);
        eof_actual = cnt;
        (void)FSClose(open_ref);
    }

    /* Absent resource lookup (Get1Resource returns NULL + noErr per Inside Macintosh)
     * plus resNotFound (-192) via HomeResFile on a valid non-resource Handle. */
    res_ref = FSpOpenResFile((FSSpecPtr)rsrc_spec, fsRdPerm);
    if (res_ref != -1 && ResError() == noErr) {
        Handle hm;
        Handle non_res = NewHandle(4);
        UseResFile(res_ref);
        hm = Get1Resource('FMA1', 999);
        err_get1_missing = ResError();
        res_missing_null = (hm == NULL);
        if (non_res != NULL) {
            home_nonres_ref = HomeResFile(non_res);
            err_res_not_found = ResError();
            DisposeHandle(non_res);
        }
        CloseResFile(res_ref);
        UseResFile(prev_res);
    }

    /* bdNamErr (-37): classic FSSpec filename exceeding 31-character HFS limit */
    err_bdnam = make_child_spec(vref, scratch_dir_id,
                                "ThisFileNameExceeds31CharactersLimit", &bad_name_spec);

    /* rfNumErr (-51): GetEOF on an invalid positive file reference number */
    err_rfnum = GetEOF(30000, &dummy_eof);

    jline(j, "case.error_codes.fnf_makespec_err=%d", (int)err_fnf_make);
    jline(j, "case.error_codes.fnf_open_err=%d", (int)err_fnf_open);
    jline(j, "case.error_codes.dup_create_err=%d", (int)err_dup_create);
    jline(j, "case.error_codes.eof_read_err=%d", (int)err_eof_read);
    jline(j, "case.error_codes.eof_read_actual=%ld", (long)eof_actual);
    jline(j, "case.error_codes.res_not_found_null=%d", res_missing_null ? 1 : 0);
    jline(j, "case.error_codes.get1_missing_err=%d", (int)err_get1_missing);
    jline(j, "case.error_codes.home_nonres_ref=%d", (int)home_nonres_ref);
    jline(j, "case.error_codes.res_not_found_err=%d", (int)err_res_not_found);
    jline(j, "case.error_codes.bdnam_err=%d", (int)err_bdnam);
    jline(j, "case.error_codes.rfnum_err=%d", (int)err_rfnum);

    if (err_fnf_make != fnfErr || err_fnf_open != fnfErr ||
        err_dup_create != dupFNErr || err_eof_read != eofErr || eof_actual != 0 ||
        !res_missing_null || err_get1_missing != noErr || home_nonres_ref != -1 ||
        err_res_not_found != resNotFound ||
        err_bdnam != bdNamErr || err_rfnum != rfNumErr) {
        *self_ok = false;
    }
}

static void hold_result_window(Boolean ok)
{
    Rect r = {60, 40, 120, 320};
    WindowPtr w = NewCWindow(NULL, &r,
                             ok ? (ConstStringPtr)"\020API FileMgr Done"
                                : (ConstStringPtr)"\020API FileMgr Fail",
                             true, 4 /* noGrowDocProc */, (WindowPtr)-1L, false, 0);
    unsigned long deadline = TickCount() + kHoldTicks;

    while ((long)(TickCount() - deadline) < 0) {
        EventRecord ev;
        if (WaitNextEvent(everyEvent, &ev, 6, NULL)) {
            if (ev.what == keyDown || ev.what == autoKey || ev.what == mouseDown) {
                break;
            }
            if (ev.what == updateEvt) {
                BeginUpdate((WindowPtr)ev.message);
                EndUpdate((WindowPtr)ev.message);
            }
        }
    }
    if (w != NULL) {
        DisposeWindow(w);
    }
}

int main(void)
{
    Journal j;
    Boolean self_ok = true;
    Boolean complete = true;
    short sys_vref = 0;
    int32_t sys_dir_id = 0;
    uint32_t vol_alloc_blk = 0u;
    uint16_t vol_sig = 0u;
    FSSpec scratch_spec, dual_spec, rsrc_spec, verify_spec;
    int32_t scratch_dir_id = 0;
    OSErr err_find, err_scratch_create;
    OSErr err_del_dual = -1, err_del_rsrc = -1, err_del_dir = -1, err_dir_gone = 0;

    InitGraf(&qd.thePort);
    InitFonts();
    InitWindows();
    InitMenus();
    TEInit();
    InitDialogs(NULL);
    InitCursor();

    if (!journal_open(&j)) {
        hold_result_window(false);
        return 1;
    }

    jline(&j, "schema=%s", PROBE_SCHEMA);
    jline(&j, "probe_status=started");
    jline(&j, "probe_id=%s", PROBE_ID);
    emit_probe_sha256(&j);
    jline(&j, "input_seed=0x%08lx", (unsigned long)kInputSeed);
    jline(&j, "ticks_start=%lu", (unsigned long)TickCount());
    emit_gestalt(&j, "gestalt_machine", 'mach', 0);
    emit_gestalt(&j, "os_version", 'sysv', 4);
    emit_gestalt(&j, "rom_version", 'romv', 4);
    emit_gestalt(&j, "gestalt_fs_attr", 'fs  ', 8);
    {
        LONGINT vm = 0;
        OSErr err = Gestalt('vm  ', &vm);
        if (err != noErr) {
            jline(&j, "vm_state=unavailable(err=%d)", (int)err);
        } else {
            jline(&j, "vm_state=%s", (vm & 1) ? "on" : "off");
        }
    }
    emit_extensions(&j);
    emit_display(&j);
    emit_route(&j);

    /* Resolve startup volume (local HFS+) and create a disposable scratch folder. */
    err_find = FindFolder(kOnSystemDiskVRef, 'macs', false, &sys_vref, &sys_dir_id);
    if (err_find == noErr) {
        HParamBlockRec vpb;
        memset(&vpb, 0, sizeof vpb);
        vpb.volumeParam.ioVRefNum = sys_vref;
        vpb.volumeParam.ioVolIndex = 0;
        if (PBHGetVInfoSync(&vpb) == noErr) {
            vol_sig = (uint16_t)vpb.volumeParam.ioVSigWord;
            vol_alloc_blk = (uint32_t)vpb.volumeParam.ioVAlBlkSiz;
        }
    }
    jline(&j, "target_vol_sig=0x%04x", (unsigned)vol_sig);
    jline(&j, "target_vol_alloc_blk_size=%lu", (unsigned long)vol_alloc_blk);
    jline(&j, "case_count=4");

    memset(&scratch_spec, 0, sizeof scratch_spec);
    memset(&dual_spec, 0, sizeof dual_spec);
    memset(&rsrc_spec, 0, sizeof rsrc_spec);

    if (err_find != noErr || vol_alloc_blk == 0u) {
        jline(&j, "scratch_setup_err=%d", (int)err_find);
        complete = false;
        self_ok = false;
    } else {
        best_effort_purge_scratch(sys_vref, "ApiCompatFM_Tmp");
        (void)make_child_spec(sys_vref, 2L, "ApiCompatFM_Tmp", &scratch_spec);
        err_scratch_create = FSpDirCreate(&scratch_spec, smSystemScript, &scratch_dir_id);
        jline(&j, "scratch_setup_err=%d", (int)err_scratch_create);
        if (err_scratch_create != noErr || scratch_dir_id <= 2L) {
            complete = false;
            self_ok = false;
        } else {
            run_dual_fork(&j, sys_vref, scratch_dir_id, &dual_spec, &self_ok);
            run_catalog_meta(&j, sys_vref, scratch_dir_id, vol_alloc_blk, &dual_spec, &self_ok);
            run_rsrc_identity(&j, sys_vref, scratch_dir_id, &rsrc_spec, &self_ok);
            run_error_codes(&j, sys_vref, scratch_dir_id, &dual_spec, &rsrc_spec, &self_ok);

            /* Clean up all disposable files and the scratch directory itself. */
            err_del_dual = FSpDelete(&dual_spec);
            err_del_rsrc = FSpDelete(&rsrc_spec);
            err_del_dir = FSpDelete(&scratch_spec);
            err_dir_gone = make_child_spec(sys_vref, 2L, "ApiCompatFM_Tmp", &verify_spec);
            (void)FlushVol(NULL, sys_vref);

            jline(&j, "case.cleanup.delete_dual_err=%d", (int)err_del_dual);
            jline(&j, "case.cleanup.delete_rsrc_err=%d", (int)err_del_rsrc);
            jline(&j, "case.cleanup.delete_dir_err=%d", (int)err_del_dir);
            jline(&j, "case.cleanup.dir_gone_err=%d", (int)err_dir_gone);
            if (err_del_dual != noErr || err_del_rsrc != noErr ||
                err_del_dir != noErr || err_dir_gone != fnfErr) {
                self_ok = false;
            }
        }
    }

    jline(&j, "ticks_end=%lu", (unsigned long)TickCount());
    jline(&j, "self_check=%s", self_ok ? "pass" : "fail");
    complete = complete && !j.io_failed;
    jline(&j, "probe_status=%s", complete ? "complete" : "incomplete");
    journal_close(&j);
    hold_result_window(complete && self_ok);
    return (complete && self_ok) ? 0 : 1;
}
