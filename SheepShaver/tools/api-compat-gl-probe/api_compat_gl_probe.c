/*
 * api_compat_gl_probe.c - Issue #205 Section 9A OpenGL compatibility pilot.
 *
 * Exercises deterministic offscreen AGL/OpenGL rendering (integer-aligned
 * clear + scissor, orthographic axis-aligned solid quads, scissor-clipped
 * flat-shaded triangles), glReadPixels RGBA/BGRA readback, and deterministic
 * glGetError() transitions (GL_NO_ERROR, GL_INVALID_ENUM, GL_INVALID_VALUE)
 * while separating renderer identity strings (GL_VENDOR, GL_RENDERER,
 * GL_VERSION, GL_EXTENSIONS) from portable pixel and error comparisons.
 *
 * Portability contract (checked by tools/tests/test_api_compat_gl.py):
 * this file uses only documented Mac OS 9 Toolbox, File Manager, Gestalt,
 * Process Manager, Code Fragment Manager, Name Registry, and public
 * OpenGLLibrary AGL/GL calls. It includes no SheepStation testbench header,
 * reads no host low-memory signature, executes no emulator opcode, and
 * contains no inline assembly, so the exact same PEF binary runs unmodified
 * on physical PowerPC Mac OS 9.2.2 hardware and inside SheepStation.
 *
 * Results go to "api_compat_probe.txt" on a volume named "TestOut" when one
 * is mounted, otherwise beside the application.
 */
#include <Multiverse.h>

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define PROBE_ID "gl-offscreen-compat-v1"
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

/* Clean-room Apple OpenGL (AGL + GL 1.1/1.2) C ABI declarations for PPC. */
typedef unsigned char GLboolean;
typedef unsigned int GLenum;
typedef unsigned int GLbitfield;
typedef int GLint;
typedef unsigned int GLuint;
typedef int GLsizei;
typedef float GLfloat;
typedef float GLclampf;
typedef unsigned char GLubyte;
typedef double GLdouble;

typedef GDHandle AGLDevice;
typedef CGrafPtr AGLDrawable;
typedef struct __AGLPixelFormatRec *AGLPixelFormat;
typedef struct __AGLRendererInfoRec *AGLRendererInfo;
typedef struct __AGLContextRec *AGLContext;

enum {
    kPowerPCCFragArch = 0x70777063u, /* 'pwpc' */
    kTVectorCFragSym = 2
};

enum {
    kInputSeed = 0x5EED6101u,
    kSurfW = 64,
    kSurfH = 64,
    kSurfRowBytes = kSurfW * 4,
    kSurfRgbRowBytes = kSurfW * 3,
    kSurfImageBytes = kSurfH * kSurfRowBytes,
    kReadX = 24,
    kReadY = 24,
    kReadW = 16,
    kReadH = 16,
    kReadRowBytes = kReadW * 4,
    kReadBytes = kReadH * kReadRowBytes,
    kTailGuard = 64,
    kOnSystemDiskVRef = -32768,
    kCapsMagic = 0x53534443u, /* 'SSDC' */
    kHoldTicks = 1800u
};

/* AGL constants. */
enum {
    kAglNone = 0,
    kAglRgba = 4,
    kAglDoubleBuffer = 5,
    kAglRedSize = 8,
    kAglGreenSize = 9,
    kAglBlueSize = 10,
    kAglAlphaSize = 11,
    kAglDepthSize = 12,
    kAglAccelerated = 73
};

/* GL 1.1/1.2 constants. */
enum {
    kGlNoError = 0x0000u,
    kGlInvalidEnum = 0x0500u,
    kGlInvalidValue = 0x0501u,
    kGlTriangles = 0x0004u,
    kGlQuads = 0x0007u,
    kGlBack = 0x0405u,
    kGlCullFace = 0x0B44u,
    kGlDepthTest = 0x0B71u,
    kGlBlend = 0x0BE2u,
    kGlScissorTest = 0x0C11u,
    kGlPackAlignment = 0x0D05u,
    kGlTexture2D = 0x0DE1u,
    kGlUnsignedByte = 0x1401u,
    kGlModelview = 0x1700u,
    kGlProjection = 0x1701u,
    kGlRgba = 0x1908u,
    kGlFlat = 0x1D00u,
    kGlVendor = 0x1F00u,
    kGlRenderer = 0x1F01u,
    kGlVersion = 0x1F02u,
    kGlExtensions = 0x1F03u,
    kGlColorBufferBit = 0x00004000u,
    kGlBgraExt = 0x80E1u,
    kGlBadEnumProbe = 0xDEADu
};

typedef void (*FnAglGetVersion)(GLint *, GLint *);
typedef AGLRendererInfo (*FnAglQueryRendererInfo)(const AGLDevice *, GLint);
typedef GLboolean (*FnAglDescribeRenderer)(AGLRendererInfo, GLint, GLint *);
typedef void (*FnAglDestroyRendererInfo)(AGLRendererInfo);
typedef AGLPixelFormat (*FnAglChoosePixelFormat)(const AGLDevice *, GLint, const GLint *);
typedef void (*FnAglDestroyPixelFormat)(AGLPixelFormat);
typedef AGLContext (*FnAglCreateContext)(AGLPixelFormat, AGLContext);
typedef GLboolean (*FnAglDestroyContext)(AGLContext);
typedef GLboolean (*FnAglSetCurrentContext)(AGLContext);
typedef GLboolean (*FnAglSetDrawable)(AGLContext, AGLDrawable);
typedef void (*FnAglSwapBuffers)(AGLContext);
typedef GLenum (*FnAglGetError)(void);

typedef void (*FnGlViewport)(GLint, GLint, GLsizei, GLsizei);
typedef void (*FnGlScissor)(GLint, GLint, GLsizei, GLsizei);
typedef void (*FnGlMatrixMode)(GLenum);
typedef void (*FnGlLoadIdentity)(void);
typedef void (*FnGlOrtho)(GLdouble, GLdouble, GLdouble, GLdouble, GLdouble, GLdouble);
typedef void (*FnGlClearColor)(GLclampf, GLclampf, GLclampf, GLclampf);
typedef void (*FnGlClear)(GLbitfield);
typedef void (*FnGlEnable)(GLenum);
typedef void (*FnGlDisable)(GLenum);
typedef void (*FnGlShadeModel)(GLenum);
typedef void (*FnGlBegin)(GLenum);
typedef void (*FnGlEnd)(void);
typedef void (*FnGlColor4f)(GLfloat, GLfloat, GLfloat, GLfloat);
typedef void (*FnGlVertex2f)(GLfloat, GLfloat);
typedef void (*FnGlGenTextures)(GLsizei, GLuint *);
typedef void (*FnGlBindTexture)(GLenum, GLuint);
typedef void (*FnGlPixelStorei)(GLenum, GLint);
typedef void (*FnGlReadBuffer)(GLenum);
typedef void (*FnGlReadPixels)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *);
typedef void (*FnGlFinish)(void);
typedef const GLubyte *(*FnGlGetString)(GLenum);
typedef GLenum (*FnGlGetError)(void);

typedef struct GlApi {
    ConnectionID conn;
    FnAglGetVersion aglGetVersion;
    FnAglQueryRendererInfo aglQueryRendererInfo;
    FnAglDescribeRenderer aglDescribeRenderer;
    FnAglDestroyRendererInfo aglDestroyRendererInfo;
    FnAglChoosePixelFormat aglChoosePixelFormat;
    FnAglDestroyPixelFormat aglDestroyPixelFormat;
    FnAglCreateContext aglCreateContext;
    FnAglDestroyContext aglDestroyContext;
    FnAglSetCurrentContext aglSetCurrentContext;
    FnAglSetDrawable aglSetDrawable;
    FnAglSwapBuffers aglSwapBuffers;
    FnAglGetError aglGetError;

    FnGlViewport glViewport;
    FnGlScissor glScissor;
    FnGlMatrixMode glMatrixMode;
    FnGlLoadIdentity glLoadIdentity;
    FnGlOrtho glOrtho;
    FnGlClearColor glClearColor;
    FnGlClear glClear;
    FnGlEnable glEnable;
    FnGlDisable glDisable;
    FnGlShadeModel glShadeModel;
    FnGlBegin glBegin;
    FnGlEnd glEnd;
    FnGlColor4f glColor4f;
    FnGlVertex2f glVertex2f;
    FnGlGenTextures glGenTextures;
    FnGlBindTexture glBindTexture;
    FnGlPixelStorei glPixelStorei;
    FnGlReadBuffer glReadBuffer;
    FnGlReadPixels glReadPixels;
    FnGlFinish glFinish;
    FnGlGetString glGetString;
    FnGlGetError glGetError;
} GlApi;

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

static void sanitize_single_line(const char *src, char *dst, size_t cap)
{
    size_t i = 0u;
    if (src == NULL) {
        dst[0] = '\0';
        return;
    }
    while (*src != '\0' && i + 1u < cap) {
        unsigned char c = (unsigned char)*src++;
        if (c == '\r' || c == '\n') {
            c = ' ';
        } else if (c < 0x20u || c > 0x7Eu) {
            c = '?';
        }
        dst[i++] = (char)c;
    }
    dst[i] = '\0';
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

static void emit_route(Journal *j, const char *gl_vendor)
{
    AcRegEntryID video;
    char model[64];
    char root_model[64];
    char hint[64];
    uint32_t caps[4] = {0u, 0u, 0u, 0u};
    AcRegPropertyValueSize sz;
    AcOSStatus st;
    AcOSStatus caps_st = -1;
    Boolean on_sheepstation = false;
    const char *route = "hardware-ppc-922";
    char basis[128];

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
        if ((caps_st == noErr && sz == 16u && caps[0] == kCapsMagic) ||
            strcmp(model, "NewSheep Virtual Display") == 0) {
            on_sheepstation = true;
        }
    }
    (void)RegistryEntryIDDispose(&video);

    if (on_sheepstation) {
        if (gl_vendor != NULL && strcmp(gl_vendor, "SheepStation") == 0) {
            route = "sheepstation-accelerated";
            strcpy(basis, "nr-display+gl-vendor:SheepStation");
        } else {
            route = "sheepstation-guest-fallback";
            strcpy(basis, "nr-display+gl-vendor:apple-sw");
        }
    }

    jline(j, "video_model=%s", model[0] ? model : "unavailable");
    jline(j, "active_route=%s", route);
    jline(j, "route_basis=%s", basis);
    read_route_hint(hint, sizeof hint);
    jline(j, "declared_route=%s", hint[0] ? hint : "none");
}

/* ---- dynamic CFM binding for public OpenGLLibrary ---- */
static Boolean bind_tvector(ConnectionID conn, ConstStr255Param name, void **out_fn)
{
    Ptr sym = NULL;
    SymClass cls = 0;

    if (FindSymbol(conn, name, &sym, &cls) != noErr || sym == NULL || cls != kTVectorCFragSym) {
        return false;
    }
    *out_fn = (void *)sym;
    return true;
}

static Boolean gl_load_api(GlApi *api)
{
    Ptr main_addr = NULL;
    Str255 err_name;

    memset(api, 0, sizeof *api);
    if (GetSharedLibrary("\pOpenGLLibrary", kPowerPCCFragArch, kReferenceCFrag,
                         &api->conn, &main_addr, err_name) != noErr ||
        api->conn == NULL) {
        return false;
    }
#define BIND_GL(sym) bind_tvector(api->conn, "\p" #sym, (void **)&api->sym)
    if (!BIND_GL(aglGetVersion) ||
        !BIND_GL(aglQueryRendererInfo) ||
        !BIND_GL(aglDescribeRenderer) ||
        !BIND_GL(aglDestroyRendererInfo) ||
        !BIND_GL(aglChoosePixelFormat) ||
        !BIND_GL(aglDestroyPixelFormat) ||
        !BIND_GL(aglCreateContext) ||
        !BIND_GL(aglDestroyContext) ||
        !BIND_GL(aglSetCurrentContext) ||
        !BIND_GL(aglSetDrawable) ||
        !BIND_GL(aglSwapBuffers) ||
        !BIND_GL(aglGetError) ||
        !BIND_GL(glViewport) ||
        !BIND_GL(glScissor) ||
        !BIND_GL(glMatrixMode) ||
        !BIND_GL(glLoadIdentity) ||
        !BIND_GL(glOrtho) ||
        !BIND_GL(glClearColor) ||
        !BIND_GL(glClear) ||
        !BIND_GL(glEnable) ||
        !BIND_GL(glDisable) ||
        !BIND_GL(glShadeModel) ||
        !BIND_GL(glBegin) ||
        !BIND_GL(glEnd) ||
        !BIND_GL(glColor4f) ||
        !BIND_GL(glVertex2f) ||
        !BIND_GL(glGenTextures) ||
        !BIND_GL(glBindTexture) ||
        !BIND_GL(glPixelStorei) ||
        !BIND_GL(glReadBuffer) ||
        !BIND_GL(glReadPixels) ||
        !BIND_GL(glFinish) ||
        !BIND_GL(glGetString) ||
        !BIND_GL(glGetError)) {
        (void)CloseConnection(&api->conn);
        api->conn = NULL;
        return false;
    }
#undef BIND_GL
    return true;
}

static void gl_unload_api(GlApi *api)
{
    if (api->conn != NULL) {
        (void)CloseConnection(&api->conn);
        api->conn = NULL;
    }
}

static void drain_gl_errors(const GlApi *api)
{
    int i;
    for (i = 0; i < 16; ++i) {
        if (api->glGetError() == kGlNoError) {
            break;
        }
    }
}

static void fill_sentinel(uint8_t *buf, uint32_t total)
{
    uint32_t i;
    for (i = 0u; i < total; ++i) {
        buf[i] = sentinel_byte(i);
    }
}

static void emit_surface_case(Journal *j,
                              const char *name,
                              const uint8_t *xrgb,
                              uint32_t row_bytes,
                              GLenum err_before,
                              GLenum err_after,
                              int sample_x0, int sample_y0,
                              int sample_x1, int sample_y1,
                              Boolean *self_ok)
{
    static uint8_t rgb_row[kSurfRgbRowBytes];
    static char hex[kSurfRgbRowBytes * 2u + 1u];
    Sha256 h_rgb, h_tail;
    char d_rgb[65], d_tail[65];
    unsigned long tail_bad = 0ul;
    uint32_t image_bytes = (uint32_t)kSurfH * row_bytes;
    int y, x;
    uint32_t off;
    const uint8_t *p0 = xrgb + (uint32_t)sample_y0 * row_bytes + (uint32_t)sample_x0 * 4u;
    const uint8_t *p1 = xrgb + (uint32_t)sample_y1 * row_bytes + (uint32_t)sample_x1 * 4u;

    sha256_init(&h_rgb);
    sha256_init(&h_tail);

    jline(j, "case.%s.width=%d", name, kSurfW);
    jline(j, "case.%s.height=%d", name, kSurfH);
    jline(j, "case.%s.gl_err_before=0x%04x", name, (unsigned)err_before);
    jline(j, "case.%s.gl_err_after=0x%04x", name, (unsigned)err_after);
    jline(j, "case.%s.center_rgb=%02x%02x%02x", name, p0[1], p0[2], p0[3]);
    jline(j, "case.%s.bg_rgb=%02x%02x%02x", name, p1[1], p1[2], p1[3]);

    for (y = 0; y < kSurfH; ++y) {
        const uint8_t *src = xrgb + (uint32_t)y * row_bytes;
        for (x = 0; x < kSurfW; ++x) {
            rgb_row[x * 3 + 0] = src[x * 4 + 1];
            rgb_row[x * 3 + 1] = src[x * 4 + 2];
            rgb_row[x * 3 + 2] = src[x * 4 + 3];
        }
        sha256_update(&h_rgb, rgb_row, kSurfRgbRowBytes);
        hex_bytes(rgb_row, kSurfRgbRowBytes, hex);
        jline(j, "dump.%s.r%02d=%s", name, y, hex);
    }

    for (off = 0u; off < kTailGuard; ++off) {
        uint8_t b = xrgb[image_bytes + off];
        sha256_byte(&h_tail, b);
        if (b != sentinel_byte(kSurfImageBytes + off)) {
            tail_bad++;
        }
    }
    sha256_final_hex(&h_rgb, d_rgb);
    sha256_final_hex(&h_tail, d_tail);

    jline(j, "case.%s.rgb_sha256=%s", name, d_rgb);
    jline(j, "case.%s.tail_guard_sha256=%s", name, d_tail);
    jline(j, "case.%s.self_tail_guard_changed_bytes=%lu", name, tail_bad);

    hex_bytes(xrgb + image_bytes, kTailGuard, hex);
    jline(j, "dump.%s.tail=%s", name, hex);

    if (err_before != kGlNoError || err_after != kGlNoError || tail_bad != 0ul) {
        *self_ok = false;
    }
}

static void capture_window_to_gworld(WindowPtr win, GWorldPtr gw, uint8_t *gw_base, uint32_t gw_rb)
{
    PixMapHandle dpm = GetGWorldPixMap(gw);
    CGrafPtr saved_port = NULL;
    GDHandle saved_gd = NULL;
    Rect surf_rect = {0, 0, kSurfH, kSurfW};
    Rect orig_bounds = (**dpm).bounds;
    RGBColor black = {0, 0, 0};
    RGBColor white = {0xFFFF, 0xFFFF, 0xFFFF};
    uint32_t image_bytes = (uint32_t)kSurfH * gw_rb;
    uint32_t off;

    for (off = 0u; off < image_bytes; ++off) {
        gw_base[off] = sentinel_byte(off);
    }
    for (off = 0u; off < kTailGuard; ++off) {
        gw_base[image_bytes + off] = sentinel_byte(kSurfImageBytes + off);
    }
    (**dpm).bounds = surf_rect;
    GetGWorld(&saved_port, &saved_gd);
    SetGWorld(gw, NULL);
    RGBForeColor(&black);
    RGBBackColor(&white);
    CopyBits((BitMap *)*(((CGrafPtr)win)->portPixMap), (BitMap *)*dpm,
             &surf_rect, &surf_rect, srcCopy, NULL);
    SetGWorld(saved_port, saved_gd);
    (**dpm).bounds = orig_bounds;
}

static void emit_readpixels_case(Journal *j,
                                 const char *name,
                                 const uint8_t *buf,
                                 GLenum gl_err,
                                 Boolean *self_ok)
{
    static char hex[kReadRowBytes * 2u + 1u];
    Sha256 h_px, h_tail;
    char d_px[65], d_tail[65];
    unsigned long changed = 0ul;
    unsigned long tail_bad = 0ul;
    uint32_t off;
    int y;
    const uint8_t *ctr = buf + (uint32_t)(kReadH / 2) * kReadRowBytes + (uint32_t)(kReadW / 2) * 4u;

    sha256_init(&h_px);
    sha256_init(&h_tail);
    for (off = 0u; off < kReadBytes; ++off) {
        uint8_t b = buf[off];
        sha256_byte(&h_px, b);
        if (b != sentinel_byte(off)) {
            changed++;
        }
    }
    for (off = 0u; off < kTailGuard; ++off) {
        uint8_t b = buf[kReadBytes + off];
        sha256_byte(&h_tail, b);
        if (b != sentinel_byte(kReadBytes + off)) {
            tail_bad++;
        }
    }
    sha256_final_hex(&h_px, d_px);
    sha256_final_hex(&h_tail, d_tail);

    jline(j, "case.%s.width=%d", name, kReadW);
    jline(j, "case.%s.height=%d", name, kReadH);
    jline(j, "case.%s.gl_err=0x%04x", name, (unsigned)gl_err);
    jline(j, "case.%s.changed_bytes=%lu", name, changed);
    jline(j, "case.%s.center_rgba=%02x%02x%02x%02x", name, ctr[0], ctr[1], ctr[2], ctr[3]);
    jline(j, "case.%s.pixels_sha256=%s", name, d_px);
    jline(j, "case.%s.tail_guard_sha256=%s", name, d_tail);
    jline(j, "case.%s.self_tail_guard_changed_bytes=%lu", name, tail_bad);
    for (y = 0; y < kReadH; ++y) {
        hex_bytes(buf + (uint32_t)y * kReadRowBytes, kReadRowBytes, hex);
        jline(j, "dump.%s.r%02d=%s", name, y, hex);
    }
    hex_bytes(buf + kReadBytes, kTailGuard, hex);
    jline(j, "dump.%s.tail=%s", name, hex);

    if (gl_err != kGlNoError || tail_bad != 0ul) {
        *self_ok = false;
    }
}

static void draw_solid_quad(const GlApi *api, float r, float g, float b,
                            float x0, float y0, float x1, float y1)
{
    api->glBegin(kGlQuads);
    api->glColor4f(r, g, b, 1.0f);
    api->glVertex2f(x0, y0);
    api->glVertex2f(x1, y0);
    api->glVertex2f(x1, y1);
    api->glVertex2f(x0, y1);
    api->glEnd();
}

static void hold_result_window(Boolean ok)
{
    Rect r = {60, 40, 120, 320};
    WindowPtr w = NewCWindow(NULL, &r,
                             ok ? (ConstStringPtr)"\013API GL Done"
                                : (ConstStringPtr)"\013API GL Fail",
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
    GlApi api;
    AGLDevice device = NULL;
    AGLPixelFormat format = NULL;
    AGLContext context = NULL;
    WindowPtr gl_win = NULL;
    GWorldPtr read_gw = NULL;
    PixMapHandle read_pm = NULL;
    Boolean read_locked = false;
    Boolean cursor_hidden = false;
    uint32_t gw_rb = 0u;
    Ptr raw_rgba = NULL;
    Ptr raw_bgra = NULL;
    uint8_t *surface = NULL;
    uint8_t *rgba_buf = NULL;
    uint8_t *bgra_buf = NULL;
    Boolean self_ok = true;
    Boolean complete = false;
    GLint agl_major = 0, agl_minor = 0, accel = -1;
    char s_vendor[256], s_renderer[256], s_version[256], s_exts[512];
    const Rect win_rect = {100, 100, 100 + kSurfH, 100 + kSurfW};
    const Rect gw_rect = {0, 0, kSurfH + 2, kSurfW};
    const GLint attrs_rgb[] = {
        kAglRgba, kAglDoubleBuffer,
        kAglRedSize, 8, kAglGreenSize, 8, kAglBlueSize, 8,
        kAglDepthSize, 16, kAglNone
    };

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
    jline(&j, "probe_id=%s", PROBE_ID);
    jline(&j, "probe_status=started");
    jline(&j, "input_seed=0x%08x", (unsigned)kInputSeed);
    jline(&j, "ticks_start=%lu", (unsigned long)TickCount());
    emit_probe_sha256(&j);
    emit_gestalt(&j, "gestalt_machine", 'mach', false);
    emit_gestalt(&j, "os_version", 'sysv', true);
    emit_gestalt(&j, "rom_version", 'romv', true);
    {
        LONGINT vma = 0;
        if (Gestalt('vm  ', &vma) == noErr) {
            jline(&j, "vm_state=%s", (vma & 1) ? "on" : "off");
        } else {
            jline(&j, "vm_state=unavailable");
        }
    }
    emit_extensions(&j);
    emit_display(&j);

    if (!gl_load_api(&api)) {
        emit_route(&j, NULL);
        jline(&j, "gl_error=cfm_load_failed");
        goto cleanup;
    }

    gl_win = NewCWindow(NULL, &win_rect, (ConstStringPtr)"\016API GL Surface",
                        true, 2 /* plainDBox */, (WindowPtr)-1L, false, 0);
    if (gl_win == NULL) {
        emit_route(&j, NULL);
        jline(&j, "gl_error=window_create_failed");
        goto cleanup;
    }
    SetPort(gl_win);
    ShowWindow(gl_win);
    SelectWindow(gl_win);

    if (NewGWorld(&read_gw, 32, &gw_rect, NULL, NULL, 0) != noErr || read_gw == NULL) {
        emit_route(&j, NULL);
        jline(&j, "gl_error=gworld_create_failed");
        goto cleanup;
    }
    read_pm = GetGWorldPixMap(read_gw);
    read_locked = LockPixels(read_pm);
    if (!read_locked) {
        emit_route(&j, NULL);
        jline(&j, "gl_error=gworld_lock_failed");
        goto cleanup;
    }
    surface = (uint8_t *)GetPixBaseAddr(read_pm);
    gw_rb = (uint32_t)((**read_pm).rowBytes & 0x3FFF);
    if (surface == NULL || gw_rb < (uint32_t)kSurfRowBytes) {
        emit_route(&j, NULL);
        jline(&j, "gl_error=gworld_layout_failed");
        goto cleanup;
    }

    raw_rgba = NewPtr((Size)(kReadBytes + kTailGuard + 16u));
    raw_bgra = NewPtr((Size)(kReadBytes + kTailGuard + 16u));
    if (raw_rgba == NULL || raw_bgra == NULL) {
        emit_route(&j, NULL);
        jline(&j, "gl_error=alloc_failed");
        goto cleanup;
    }
    rgba_buf = (uint8_t *)(((uintptr_t)raw_rgba + 3u) & ~(uintptr_t)3u);
    bgra_buf = (uint8_t *)(((uintptr_t)raw_bgra + 3u) & ~(uintptr_t)3u);

    device = GetMainDevice();
    format = api.aglChoosePixelFormat(&device, 1, attrs_rgb);
    if (format != NULL) {
        context = api.aglCreateContext(format, NULL);
    }
    if (context == NULL ||
        !api.aglSetDrawable(context, (AGLDrawable)gl_win) ||
        !api.aglSetCurrentContext(context)) {
        emit_route(&j, NULL);
        jline(&j, "gl_error=context_bind_failed agl_err=0x%04x", (unsigned)api.aglGetError());
        goto cleanup;
    }

    HideCursor();
    cursor_hidden = true;

    /* Renderer identity metadata: separated from portable pixel & error checks. */
    api.aglGetVersion(&agl_major, &agl_minor);
    {
        AGLRendererInfo ri = api.aglQueryRendererInfo(&device, 1);
        if (ri != NULL) {
            (void)api.aglDescribeRenderer(ri, kAglAccelerated, &accel);
            api.aglDestroyRendererInfo(ri);
        }
    }
    {
        const GLubyte *v = api.glGetString(kGlVendor);
        const GLubyte *r = api.glGetString(kGlRenderer);
        const GLubyte *ver = api.glGetString(kGlVersion);
        const GLubyte *ext = api.glGetString(kGlExtensions);
        Boolean strings_ok = (v != NULL && v[0] != '\0' &&
                              r != NULL && r[0] != '\0' &&
                              ver != NULL && ver[0] != '\0' &&
                              ext != NULL);
        sanitize_single_line((const char *)v, s_vendor, sizeof s_vendor);
        sanitize_single_line((const char *)r, s_renderer, sizeof s_renderer);
        sanitize_single_line((const char *)ver, s_version, sizeof s_version);
        sanitize_single_line((const char *)ext, s_exts, sizeof s_exts);

        emit_route(&j, s_vendor);
        jline(&j, "renderer.gl_vendor=%s", s_vendor);
        jline(&j, "renderer.gl_renderer=%s", s_renderer);
        jline(&j, "renderer.gl_version=%s", s_version);
        jline(&j, "renderer.gl_extensions=%s", s_exts);
        jline(&j, "renderer.agl_version=%d.%d", (int)agl_major, (int)agl_minor);
        jline(&j, "renderer.accelerated=%d", (int)accel);
        jline(&j, "gl_strings_nonempty=%d", strings_ok ? 1 : 0);
        if (!strings_ok) {
            self_ok = false;
        }
    }

    jline(&j, "case_count=6");
    jline(&j, "offscreen_base_addr=0x%08lx", (unsigned long)(uintptr_t)surface);
    jline(&j, "readpixels_rgba_addr=0x%08lx", (unsigned long)(uintptr_t)rgba_buf);
    jline(&j, "readpixels_bgra_addr=0x%08lx", (unsigned long)(uintptr_t)bgra_buf);

    /* Case 1: integer-aligned clear + scissor clear. */
    {
        GLenum eb, ea;
        drain_gl_errors(&api);
        api.glViewport(0, 0, kSurfW, kSurfH);
        api.glDisable(kGlScissorTest);
        api.glDisable(kGlDepthTest);
        api.glDisable(kGlBlend);
        api.glDisable(kGlCullFace);
        eb = api.glGetError();
        api.glClearColor(0.0f, 0.0f, 1.0f, 1.0f);
        api.glClear(kGlColorBufferBit);
        api.glEnable(kGlScissorTest);
        api.glScissor(16, 16, 32, 32);
        api.glClearColor(1.0f, 0.0f, 0.0f, 1.0f);
        api.glClear(kGlColorBufferBit);
        api.glDisable(kGlScissorTest);
        ea = api.glGetError();
        api.glFinish();
        api.aglSwapBuffers(context);
        capture_window_to_gworld(gl_win, read_gw, surface, gw_rb);
        emit_surface_case(&j, "clear_scissor", surface, gw_rb, eb, ea, 32, 32, 4, 4, &self_ok);
    }

    /* Case 2: orthographic integer-aligned solid axis-aligned quads. */
    {
        GLenum eb, ea;
        const uint8_t *p_red, *p_green, *p_cyan;
        drain_gl_errors(&api);
        api.glViewport(0, 0, kSurfW, kSurfH);
        api.glDisable(kGlScissorTest);
        api.glMatrixMode(kGlProjection);
        api.glLoadIdentity();
        api.glOrtho(0.0, 64.0, 0.0, 64.0, -1.0, 1.0);
        api.glMatrixMode(kGlModelview);
        api.glLoadIdentity();
        api.glShadeModel(kGlFlat);
        eb = api.glGetError();
        api.glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
        api.glClear(kGlColorBufferBit);
        draw_solid_quad(&api, 1.0f, 0.0f, 0.0f, 8.0f, 8.0f, 28.0f, 28.0f);
        draw_solid_quad(&api, 0.0f, 1.0f, 0.0f, 36.0f, 8.0f, 56.0f, 28.0f);
        draw_solid_quad(&api, 0.0f, 1.0f, 1.0f, 8.0f, 36.0f, 56.0f, 56.0f);
        ea = api.glGetError();
        api.glFinish();
        api.aglSwapBuffers(context);
        capture_window_to_gworld(gl_win, read_gw, surface, gw_rb);
        p_red = surface + 46u * gw_rb + 18u * 4u;
        p_green = surface + 46u * gw_rb + 46u * 4u;
        p_cyan = surface + 18u * gw_rb + 32u * 4u;
        jline(&j, "case.ortho_quads.quad_red_rgb=%02x%02x%02x", p_red[1], p_red[2], p_red[3]);
        jline(&j, "case.ortho_quads.quad_green_rgb=%02x%02x%02x", p_green[1], p_green[2], p_green[3]);
        jline(&j, "case.ortho_quads.quad_cyan_rgb=%02x%02x%02x", p_cyan[1], p_cyan[2], p_cyan[3]);
        emit_surface_case(&j, "ortho_quads", surface, gw_rb, eb, ea, 32, 18, 2, 2, &self_ok);
    }

    /* Case 3: scissor-clipped flat-shaded triangles + Cases 4 & 5: glReadPixels RGBA & BGRA. */
    {
        GLenum eb, ea, rp_rgba_err, rp_bgra_err;
        fill_sentinel(rgba_buf, kReadBytes + kTailGuard);
        fill_sentinel(bgra_buf, kReadBytes + kTailGuard);
        drain_gl_errors(&api);
        api.glViewport(0, 0, kSurfW, kSurfH);
        api.glDisable(kGlScissorTest);
        api.glMatrixMode(kGlProjection);
        api.glLoadIdentity();
        api.glOrtho(0.0, 64.0, 0.0, 64.0, -1.0, 1.0);
        api.glMatrixMode(kGlModelview);
        api.glLoadIdentity();
        api.glShadeModel(kGlFlat);
        eb = api.glGetError();
        api.glClearColor(1.0f, 0.0f, 1.0f, 1.0f);
        api.glClear(kGlColorBufferBit);
        api.glScissor(20, 20, 24, 24);
        api.glEnable(kGlScissorTest);
        api.glBegin(kGlTriangles);
        api.glColor4f(1.0f, 1.0f, 0.0f, 1.0f);
        api.glVertex2f(8.0f, 8.0f);
        api.glVertex2f(56.0f, 8.0f);
        api.glVertex2f(56.0f, 56.0f);
        api.glVertex2f(8.0f, 8.0f);
        api.glVertex2f(56.0f, 56.0f);
        api.glVertex2f(8.0f, 56.0f);
        api.glEnd();
        api.glDisable(kGlScissorTest);
        ea = api.glGetError();
        api.glFinish();

        /* Read back from the active back buffer BEFORE aglSwapBuffers. */
        api.glPixelStorei(kGlPackAlignment, 1);
        api.glReadBuffer(kGlBack);
        drain_gl_errors(&api);
        api.glReadPixels(kReadX, kReadY, kReadW, kReadH, kGlRgba, kGlUnsignedByte, rgba_buf);
        rp_rgba_err = api.glGetError();
        api.glReadPixels(kReadX, kReadY, kReadW, kReadH, kGlBgraExt, kGlUnsignedByte, bgra_buf);
        rp_bgra_err = api.glGetError();

        api.aglSwapBuffers(context);
        capture_window_to_gworld(gl_win, read_gw, surface, gw_rb);
        emit_surface_case(&j, "clipped_triangles", surface, gw_rb, eb, ea, 32, 32, 10, 10, &self_ok);
        emit_readpixels_case(&j, "readpixels_rgba", rgba_buf, rp_rgba_err, &self_ok);
        emit_readpixels_case(&j, "readpixels_bgra", bgra_buf, rp_bgra_err, &self_ok);
    }

    /* Case 6: deterministic glGetError() state transitions. */
    {
        GLenum valid_err, bad_enum_err, bad_enum_drain;
        GLenum bad_vp_err, bad_vp_drain;
        GLenum bad_sc_err, bad_sc_drain;
        GLenum bad_gt_err, bad_gt_drain;
        GLuint dummy_tex = 0u;

        drain_gl_errors(&api);
        api.glViewport(0, 0, kSurfW, kSurfH);
        api.glScissor(0, 0, kSurfW, kSurfH);
        api.glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
        api.glClear(kGlColorBufferBit);
        valid_err = api.glGetError();

        api.glBindTexture(kGlBadEnumProbe, 0u);
        bad_enum_err = api.glGetError();
        bad_enum_drain = api.glGetError();

        api.glViewport(0, 0, -1, kSurfH);
        bad_vp_err = api.glGetError();
        bad_vp_drain = api.glGetError();

        api.glScissor(0, 0, kSurfW, -1);
        bad_sc_err = api.glGetError();
        bad_sc_drain = api.glGetError();

        api.glGenTextures(-1, &dummy_tex);
        bad_gt_err = api.glGetError();
        bad_gt_drain = api.glGetError();

        jline(&j, "case.gl_errors.valid_err=0x%04x", (unsigned)valid_err);
        jline(&j, "case.gl_errors.bad_enum_err=0x%04x", (unsigned)bad_enum_err);
        jline(&j, "case.gl_errors.bad_enum_drain_err=0x%04x", (unsigned)bad_enum_drain);
        jline(&j, "case.gl_errors.bad_viewport_err=0x%04x", (unsigned)bad_vp_err);
        jline(&j, "case.gl_errors.bad_viewport_drain_err=0x%04x", (unsigned)bad_vp_drain);
        jline(&j, "case.gl_errors.bad_scissor_err=0x%04x", (unsigned)bad_sc_err);
        jline(&j, "case.gl_errors.bad_scissor_drain_err=0x%04x", (unsigned)bad_sc_drain);
        jline(&j, "case.gl_errors.bad_gentex_err=0x%04x", (unsigned)bad_gt_err);
        jline(&j, "case.gl_errors.bad_gentex_drain_err=0x%04x", (unsigned)bad_gt_drain);

        if (valid_err != kGlNoError ||
            bad_enum_err != kGlInvalidEnum || bad_enum_drain != kGlNoError ||
            bad_vp_err != kGlInvalidValue || bad_vp_drain != kGlNoError ||
            bad_sc_err != kGlInvalidValue || bad_sc_drain != kGlNoError ||
            bad_gt_err != kGlInvalidValue || bad_gt_drain != kGlNoError) {
            self_ok = false;
        }
    }

    complete = true;

cleanup:
    if (cursor_hidden) {
        ShowCursor();
    }
    if (context != NULL) {
        (void)api.aglSetDrawable(context, NULL);
        (void)api.aglSetCurrentContext(NULL);
        (void)api.aglDestroyContext(context);
    }
    if (format != NULL) {
        api.aglDestroyPixelFormat(format);
    }
    if (raw_bgra != NULL) {
        DisposePtr(raw_bgra);
    }
    if (raw_rgba != NULL) {
        DisposePtr(raw_rgba);
    }
    if (read_locked) {
        UnlockPixels(read_pm);
    }
    if (read_gw != NULL) {
        DisposeGWorld(read_gw);
    }
    if (gl_win != NULL) {
        DisposeWindow(gl_win);
    }
    gl_unload_api(&api);

    jline(&j, "ticks_end=%lu", (unsigned long)TickCount());
    jline(&j, "self_check=%s", (complete && self_ok && !j.io_failed) ? "pass" : "fail");
    jline(&j, "probe_status=%s", (complete && !j.io_failed) ? "complete" : "failed");
    journal_close(&j);
    hold_result_window(complete && self_ok && !j.io_failed);
    return (complete && self_ok && !j.io_failed) ? 0 : 1;
}
