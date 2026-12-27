/*
 * api_compat_probe.c - Issue #205 Section 9 Workstream A pilot probe.
 *
 * Clipped offscreen QuickDraw srcCopy into a 32-bit PixMap whose rows are
 * padded (rowBytes > width * 4), with sentinel-filled border guards, row
 * padding and a tail guard. Anchor B of docs/dev/NATIVE-SERVICES-ARCHITECTURE.md.
 *
 * Portability contract (checked by tools/tests/test_api_compat.py): this file
 * uses only documented Mac OS 9 Toolbox, File Manager, Gestalt, Process
 * Manager and Name Registry calls. It includes no SheepStation testbench
 * header, reads no host low-memory signature, executes no emulator opcode and
 * contains no inline assembly, so the exact same PEF binary runs unmodified on
 * a physical PowerPC Mac OS 9.2.2 machine and inside SheepStation. Results go
 * to "api_compat_probe.txt" on a volume named "TestOut" when one is mounted,
 * otherwise beside the application.
 *
 * Route classification reads only the public Name Registry: SheepStation
 * Display publishes "SheepStation,display-caps" (features 0x1b when 2D
 * acceleration is armed, 0x03 when it is off) and Standard Display publishes
 * model "NewSheep Virtual Display". Anything else is reported as
 * hardware-ppc-922; the host comparator additionally requires an operator
 * attestation before it accepts such a capture as a hardware reference, so
 * this label alone never promotes a capture to a reference.
 */
#include <Multiverse.h>

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define PROBE_ID "qd-srccopy-clipped-padded-v1"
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
    kInputSeed = 0x5EED0205u,
    kSrcW = 112,
    kSrcH = 64,
    kDstGwW = 128,
    kDstGwH = 64,
    kTailGuard = 64,
    kOnSystemDiskVRef = -32768,
    kCapsMagic = 0x53534443u, /* 'SSDC' */
    kCapsAccelBits = 0x00000018u,
    kHoldTicks = 1800u
};

/* Pinned case table. tools/api-compat/api_compat.py PROBE_SPECS mirrors it and
 * test_api_compat.py parses this initializer, so the host model cannot drift. */
typedef struct CaseSpec {
    const char *name;
    short width;
    short height;
    short row_bytes;
    short clip_top, clip_left, clip_bottom, clip_right;
    short dst_top, dst_left, dst_bottom, dst_right;
    short src_left;
    short src_top;
} CaseSpec;

static const CaseSpec kCases[] = {
    /* rowBytes multiple of 4 (+16 pad bytes), clip edges on 8-pixel boundaries */
    {"aligned", 80, 40, 336, 8, 8, 32, 72, 4, 4, 36, 76, 5, 3},
    /* rowBytes 2 mod 4 (+6 pad bytes), odd clip edges */
    {"unaligned", 77, 41, 314, 5, 3, 37, 71, 1, 1, 40, 76, 13, 7},
    /* dstRect covers the whole PixMap; only odd clip edges limit the copy */
    {"clip_edge", 96, 48, 400, 7, 13, 41, 85, 0, 0, 48, 96, 9, 11},
};
enum { kCaseCount = (int)(sizeof kCases / sizeof kCases[0]) };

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

/* ---- deterministic inputs shared with the host model ---- */
static uint32_t mix32(uint32_t x)
{
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

static uint32_t source_pixel(int x, int y)
{
    return mix32(kInputSeed ^ (uint32_t)(y * kSrcW + x)) & 0x00FFFFFFu;
}

static uint8_t sentinel_byte(uint32_t offset)
{
    return (uint8_t)(((offset * 0x9Du) ^ 0xC3u) & 0xFFu);
}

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

/* TestOut:<name> when the exchange volume exists, otherwise :<name> beside the app. */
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
static void emit_gestalt(Journal *j, const char *key, OSType sel, Boolean hex4)
{
    LONGINT resp = 0;
    OSErr err = Gestalt(sel, &resp);
    if (err != noErr) {
        jline(j, "%s=unavailable(err=%d)", key, (int)err);
    } else if (hex4) {
        jline(j, "%s=0x%04lx", key, (unsigned long)resp & 0xFFFFul);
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
    AcRegEntryID video;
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
    strcpy(basis, "no-sheepstation-display-identity");

    (void)RegistryEntryIDInit(&video);
    st = RegistryCStrEntryLookup(NULL, "Devices:device-tree", &video);
    if (st == noErr) {
        sz = sizeof root_model - 1u;
        (void)RegistryPropertyGet(&video, "model", root_model, &sz);
    }
    (void)RegistryEntryIDDispose(&video);
    jline(j, "machine_model=%s", root_model[0] ? root_model : "unavailable");

    (void)RegistryEntryIDInit(&video);
    st = RegistryCStrEntryLookup(NULL, "Devices:device-tree:pci:video", &video);
    if (st == noErr) {
        sz = sizeof model - 1u;
        (void)RegistryPropertyGet(&video, "model", model, &sz);
        sz = sizeof caps;
        caps_st = RegistryPropertyGet(&video, "SheepStation,display-caps", caps, &sz);
        if (caps_st == noErr && sz == 16u && caps[0] == kCapsMagic) {
            route = ((caps[2] & kCapsAccelBits) == kCapsAccelBits)
                        ? "sheepstation-accelerated"
                        : "sheepstation-guest-fallback";
            snprintf(basis, sizeof basis, "nr-caps:features=0x%08lx", (unsigned long)caps[2]);
        } else if (strcmp(model, "NewSheep Virtual Display") == 0) {
            route = "sheepstation-guest-fallback";
            strcpy(basis, "nr-model:NewSheep Virtual Display");
        }
    }
    (void)RegistryEntryIDDispose(&video);
    jline(j, "video_model=%s", model[0] ? model : "unavailable");
    jline(j, "active_route=%s", route);
    jline(j, "route_basis=%s", basis);
    read_route_hint(hint, sizeof hint);
    jline(j, "declared_route=%s", hint[0] ? hint : "none");
}

/* ---- the probe ---- */
static Boolean fill_source(GWorldPtr src)
{
    PixMapHandle pm = GetGWorldPixMap(src);
    uint8_t *base;
    uint32_t stride;
    int x, y;

    if (!LockPixels(pm)) {
        return false;
    }
    base = (uint8_t *)GetPixBaseAddr(pm);
    stride = (uint32_t)((**pm).rowBytes & 0x3FFF);
    for (y = 0; y < kSrcH; ++y) {
        for (x = 0; x < kSrcW; ++x) {
            uint32_t v = source_pixel(x, y);
            uint8_t *p = base + (uint32_t)y * stride + (uint32_t)x * 4u;
            p[0] = (uint8_t)(v >> 24);
            p[1] = (uint8_t)(v >> 16);
            p[2] = (uint8_t)(v >> 8);
            p[3] = (uint8_t)v;
        }
    }
    return true;
}

static int imax(int a, int b) { return a > b ? a : b; }
static int imin(int a, int b) { return a < b ? a : b; }

static Boolean run_case(Journal *j, const CaseSpec *c, GWorldPtr src, GWorldPtr dst,
                        Boolean *self_ok)
{
    static char hex[2u * 512u + 1u];
    PixMapHandle spm = GetGWorldPixMap(src);
    PixMapHandle dpm = GetGWorldPixMap(dst);
    CGrafPtr saved_port = NULL;
    GDHandle saved_gd = NULL;
    short orig_rb;
    Rect orig_bounds;
    uint8_t *base;
    uint32_t capacity;
    uint32_t rb = (uint32_t)c->row_bytes;
    uint32_t image_bytes = (uint32_t)c->height * rb;
    uint32_t total = image_bytes + (uint32_t)kTailGuard;
    Rect bounds, clip, dr, sr;
    RGBColor black = {0, 0, 0};
    RGBColor white = {0xFFFF, 0xFFFF, 0xFFFF};
    short qd_err;
    int roi_top, roi_left, roi_bottom, roi_right;
    Sha256 h_roi, h_pad, h_guard, h_tail;
    char d_roi[65], d_pad[65], d_guard[65], d_tail[65];
    unsigned long roi_px = 0ul, pad_bytes = 0ul, guard_bytes = 0ul;
    unsigned long roi_model_bad = 0ul, guard_bad = 0ul, pad_bad = 0ul, tail_bad = 0ul;
    uint32_t off;
    int row;

    if (!LockPixels(dpm)) {
        jline(j, "case.%s.error=lockpixels", c->name);
        return false;
    }
    base = (uint8_t *)GetPixBaseAddr(dpm);
    orig_rb = (**dpm).rowBytes;
    orig_bounds = (**dpm).bounds;
    capacity = (uint32_t)(orig_rb & 0x3FFF) * (uint32_t)kDstGwH;
    if (base == NULL || total > capacity || (uint32_t)c->width * 4u >= rb) {
        jline(j, "case.%s.error=layout capacity=%lu need=%lu", c->name,
              (unsigned long)capacity, (unsigned long)total);
        return false;
    }
    for (off = 0u; off < total; ++off) {
        base[off] = sentinel_byte(off);
    }

    bounds.top = 0;
    bounds.left = 0;
    bounds.bottom = c->height;
    bounds.right = c->width;
    clip.top = c->clip_top;
    clip.left = c->clip_left;
    clip.bottom = c->clip_bottom;
    clip.right = c->clip_right;
    dr.top = c->dst_top;
    dr.left = c->dst_left;
    dr.bottom = c->dst_bottom;
    dr.right = c->dst_right;
    sr.top = c->src_top;
    sr.left = c->src_left;
    sr.bottom = (short)(c->src_top + (c->dst_bottom - c->dst_top));
    sr.right = (short)(c->src_left + (c->dst_right - c->dst_left));

    (**dpm).rowBytes = (short)(0x8000 | c->row_bytes);
    (**dpm).bounds = bounds;
    GetGWorld(&saved_port, &saved_gd);
    SetGWorld(dst, NULL);
    ClipRect(&clip);
    RGBForeColor(&black);
    RGBBackColor(&white);
    CopyBits((BitMap *)*spm, (BitMap *)*dpm, &sr, &dr, srcCopy, NULL);
    qd_err = QDError();
    SetGWorld(saved_port, saved_gd);

    roi_top = imax(imax(clip.top, dr.top), 0);
    roi_left = imax(imax(clip.left, dr.left), 0);
    roi_bottom = imin(imin(clip.bottom, dr.bottom), c->height);
    roi_right = imin(imin(clip.right, dr.right), c->width);

    sha256_init(&h_roi);
    sha256_init(&h_pad);
    sha256_init(&h_guard);
    sha256_init(&h_tail);
    for (off = 0u; off < image_bytes; ++off) {
        uint32_t y = off / rb;
        uint32_t col = off % rb;
        uint8_t b = base[off];
        if (col >= (uint32_t)c->width * 4u) {
            sha256_byte(&h_pad, b);
            pad_bytes++;
            if (b != sentinel_byte(off)) pad_bad++;
        } else {
            int x = (int)(col / 4u);
            if ((int)y >= roi_top && (int)y < roi_bottom && x >= roi_left && x < roi_right) {
                uint32_t v = source_pixel(x - dr.left + sr.left, (int)y - dr.top + sr.top);
                uint8_t want = (uint8_t)(v >> (24u - 8u * (col % 4u)));
                sha256_byte(&h_roi, b);
                if ((col % 4u) == 0u) roi_px++;
                if (b != want) roi_model_bad++;
            } else {
                sha256_byte(&h_guard, b);
                guard_bytes++;
                if (b != sentinel_byte(off)) guard_bad++;
            }
        }
    }
    for (off = image_bytes; off < total; ++off) {
        sha256_byte(&h_tail, base[off]);
        if (base[off] != sentinel_byte(off)) tail_bad++;
    }
    sha256_final_hex(&h_roi, d_roi);
    sha256_final_hex(&h_pad, d_pad);
    sha256_final_hex(&h_guard, d_guard);
    sha256_final_hex(&h_tail, d_tail);

    jline(j, "case.%s.width=%d", c->name, (int)c->width);
    jline(j, "case.%s.height=%d", c->name, (int)c->height);
    jline(j, "case.%s.row_bytes=%d", c->name, (int)c->row_bytes);
    jline(j, "case.%s.clip=%d,%d,%d,%d", c->name, clip.top, clip.left, clip.bottom, clip.right);
    jline(j, "case.%s.dst_rect=%d,%d,%d,%d", c->name, dr.top, dr.left, dr.bottom, dr.right);
    jline(j, "case.%s.src_rect=%d,%d,%d,%d", c->name, sr.top, sr.left, sr.bottom, sr.right);
    jline(j, "case.%s.roi=%d,%d,%d,%d", c->name, roi_top, roi_left, roi_bottom, roi_right);
    jline(j, "case.%s.dst_base_addr=0x%08lx", c->name, (unsigned long)(uintptr_t)base);
    jline(j, "case.%s.qd_error=%d", c->name, (int)qd_err);
    jline(j, "case.%s.roi_pixels=%lu", c->name, roi_px);
    jline(j, "case.%s.padding_bytes=%lu", c->name, pad_bytes);
    jline(j, "case.%s.border_guard_bytes=%lu", c->name, guard_bytes);
    jline(j, "case.%s.roi_sha256=%s", c->name, d_roi);
    jline(j, "case.%s.padding_sha256=%s", c->name, d_pad);
    jline(j, "case.%s.border_guard_sha256=%s", c->name, d_guard);
    jline(j, "case.%s.tail_guard_sha256=%s", c->name, d_tail);
    jline(j, "case.%s.self_roi_model_mismatch_bytes=%lu", c->name, roi_model_bad);
    jline(j, "case.%s.self_padding_changed_bytes=%lu", c->name, pad_bad);
    jline(j, "case.%s.self_border_guard_changed_bytes=%lu", c->name, guard_bad);
    jline(j, "case.%s.self_tail_guard_changed_bytes=%lu", c->name, tail_bad);
    for (row = 0; row < c->height; ++row) {
        hex_bytes(base + (uint32_t)row * rb, rb, hex);
        jline(j, "dump.%s.r%02d=%s", c->name, row, hex);
    }
    hex_bytes(base + image_bytes, (uint32_t)kTailGuard, hex);
    jline(j, "dump.%s.tail=%s", c->name, hex);

    (**dpm).rowBytes = orig_rb;
    (**dpm).bounds = orig_bounds;
    if (qd_err != 0 || roi_model_bad != 0ul || pad_bad != 0ul || guard_bad != 0ul ||
        tail_bad != 0ul) {
        *self_ok = false;
    }
    return true;
}

static void hold_result_window(Boolean ok)
{
    Rect r = {60, 40, 120, 320};
    WindowPtr w = NewCWindow(NULL, &r,
                             ok ? (ConstStringPtr)"\017API Compat Done"
                                : (ConstStringPtr)"\017API Compat Fail",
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
    GWorldPtr src = NULL;
    GWorldPtr dst = NULL;
    Rect src_r = {0, 0, kSrcH, kSrcW};
    Rect dst_r = {0, 0, kDstGwH, kDstGwW};
    Boolean self_ok = true;
    Boolean complete = true;
    QDErr gw_err;
    int i;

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
    emit_gestalt(&j, "gestalt_machine", 'mach', false);
    emit_gestalt(&j, "os_version", 'sysv', true);
    emit_gestalt(&j, "rom_version", 'romv', true);
    emit_gestalt(&j, "quickdraw_version", 'qd  ', true);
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
    jline(&j, "case_count=%d", kCaseCount);

    gw_err = NewGWorld(&src, 32, &src_r, NULL, NULL, 0);
    if (gw_err == noErr) {
        gw_err = NewGWorld(&dst, 32, &dst_r, NULL, NULL, 0);
    }
    if (gw_err != noErr || src == NULL || dst == NULL || !fill_source(src)) {
        jline(&j, "gworld_error=%d", (int)gw_err);
        complete = false;
    } else {
        jline(&j, "src_base_addr=0x%08lx",
              (unsigned long)(uintptr_t)GetPixBaseAddr(GetGWorldPixMap(src)));
        for (i = 0; i < kCaseCount; ++i) {
            if (!run_case(&j, &kCases[i], src, dst, &self_ok)) {
                complete = false;
            }
        }
    }
    if (dst != NULL) DisposeGWorld(dst);
    if (src != NULL) DisposeGWorld(src);

    jline(&j, "ticks_end=%lu", (unsigned long)TickCount());
    jline(&j, "self_check=%s", self_ok ? "pass" : "fail");
    complete = complete && !j.io_failed;
    jline(&j, "probe_status=%s", complete ? "complete" : "incomplete");
    journal_close(&j);
    hold_result_window(complete && self_ok);
    return (complete && self_ok) ? 0 : 1;
}
