/*
 * Portable indexed-draw vs immediate-mode correctness probe for Mac OS 9.2.2.
 *
 * Runs the EXACT same unmodified PEF binary against both stock Apple Software
 * OpenGL (NS_OPENGL_SPIKE=0) and SheepStation Hosted OpenGL Preview
 * (NS_OPENGL_SPIKE=1, with NS_OPENGL_SPIKE_CVA=1 or 0) by binding the active
 * system "OpenGLLibrary" via CFM GetSharedLibrary.
 *
 * Checks:
 *  - In-band route identification (vendor, renderer, version, extensions, CVA).
 *  - Equivalent immediate (glBegin/glEnd) and indexed (glDrawElements u16/u8/u32
 *    plus glDrawArrays) rendering using shared, permuted vertex indices.
 *  - In-place vertex data mutation between draws (Set A -> Set B -> Set C).
 *  - Changed-vertex negative control and stale-array comparison negative control.
 *  - Discontiguous non-adjacent 4 KiB page-crossing vertex, color, and index
 *    arrays (plus in-place mutation of the cross-page buffers).
 *  - Non-zero-stride vertex and color arrays.
 *  - Compiled Vertex Arrays (GL_EXT_compiled_vertex_array) when advertised:
 *      locked draw, multi-pass color-pointer rebind while locked, stale-locked
 *      in-place mutation observation (proves cache engagement on Hosted GL),
 *      unlock invalidation, re-lock, and vertex-pointer rebind while locked.
 *
 * Uses aglSetDrawable + CopyBits into a sentinel-guarded 32-bit GWorld so the
 * pixel readback path is identical on Apple GL and Hosted GL (and independent
 * of Hosted GL's known unsupported glReadPixels).
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "testbench_io.h"
#include "agl_abi.h"

enum {
    kSize = 128,
    kRowRgbBytes = kSize * 3,
    kImageRgbBytes = kSize * kRowRgbBytes,
    kTailGuard = 64,
    kNumTiles = 4,
    kNumVerts = 16,
    kNumIndices = 24,
    kPageSize = 4096,

    kGlDither = 0x0BD0,
    kGlLighting = 0x0B50,
    kGlUnsignedShort = 0x1403,
    kGlUnsignedInt = 0x1405,
    kGlFloat = 0x1406,
    kGlExtensions = 0x1F03,
    kGlNoError = 0x0000,
    kGlVertexArray = 0x8074,
    kGlColorArray = 0x8076
};

typedef void (*FnGlColor3f)(GLfloat, GLfloat, GLfloat);
typedef void (*FnGlVertex2f)(GLfloat, GLfloat);
typedef void (*FnGlVertexPointer)(GLint, GLenum, GLsizei, const void *);
typedef void (*FnGlColorPointer)(GLint, GLenum, GLsizei, const void *);
typedef void (*FnGlEnableClientState)(GLenum);
typedef void (*FnGlDisableClientState)(GLenum);
typedef void (*FnGlDrawElements)(GLenum, GLsizei, GLenum, const void *);
typedef void (*FnGlDrawArrays)(GLenum, GLint, GLsizei);
typedef void (*FnGlLockArraysEXT)(GLint, GLsizei);
typedef void (*FnGlUnlockArraysEXT)(void);

typedef struct IndexedGlApi {
    ConnectionID conn;
    FnAglChoosePixelFormat aglChoosePixelFormat;
    FnAglDestroyPixelFormat aglDestroyPixelFormat;
    FnAglCreateContext aglCreateContext;
    FnAglDestroyContext aglDestroyContext;
    FnAglSetCurrentContext aglSetCurrentContext;
    FnAglSetDrawable aglSetDrawable;
    FnAglSwapBuffers aglSwapBuffers;
    FnGlViewport glViewport;
    FnGlMatrixMode glMatrixMode;
    FnGlLoadIdentity glLoadIdentity;
    FnGlOrtho glOrtho;
    FnGlClearColor glClearColor;
    FnGlClear glClear;
    FnGlDisable glDisable;
    FnGlShadeModel glShadeModel;
    FnGlBegin glBegin;
    FnGlEnd glEnd;
    FnGlColor3f glColor3f;
    FnGlVertex2f glVertex2f;
    FnGlGetString glGetString;
    FnGlGetError glGetError;
    FnGlVertexPointer glVertexPointer;
    FnGlColorPointer glColorPointer;
    FnGlEnableClientState glEnableClientState;
    FnGlDisableClientState glDisableClientState;
    FnGlDrawElements glDrawElements;
    FnGlDrawArrays glDrawArrays;
    FnGlLockArraysEXT glLockArraysEXT;
    FnGlUnlockArraysEXT glUnlockArraysEXT;
} IndexedGlApi;

typedef struct TileSpec {
    float x0, y0, x1, y1;
    float r, g, b;
    unsigned char er, eg, eb;
} TileSpec;

/* Shared diagonal vertices per quad with intentionally permuted/reversed
 * triangle indices across tiles (two shared vertices per quad). */
static const uint16_t kIdx16[kNumIndices] = {
    0, 1, 2,  0, 2, 3,
    4, 6, 5,  4, 7, 6,
    8, 9, 10, 8, 10, 11,
    12, 14, 13, 12, 15, 14
};

static const TileSpec kSetA[kNumTiles] = {
    {12, 12, 52, 52,  1, 0, 0,  255,   0,   0},
    {76, 12, 116, 52, 0, 1, 0,    0, 255,   0},
    {12, 76, 52, 116, 0, 0, 1,    0,   0, 255},
    {76, 76, 116, 116, 1, 1, 0, 255, 255,   0},
};

static const TileSpec kSetB[kNumTiles] = {
    {16, 16, 56, 56,  0, 1, 1,    0, 255, 255},
    {80, 16, 120, 56, 1, 0, 1,  255,   0, 255},
    {16, 80, 56, 120, 1, 0, 0,  255,   0,   0},
    {80, 80, 120, 120, 0, 1, 0,   0, 255,   0},
};

static const TileSpec kSetC[kNumTiles] = {
    {8, 16, 48, 56,   1, 1, 0,  255, 255,   0},
    {72, 16, 112, 56, 0, 0, 1,    0,   0, 255},
    {8, 80, 48, 120,  1, 0, 1,  255,   0, 255},
    {72, 80, 112, 120, 0, 1, 1,   0, 255, 255},
};

/* Set A positions paired with Set B colors for multi-pass CVA color rebind. */
static const TileSpec kSetABCol[kNumTiles] = {
    {12, 12, 52, 52,  0, 1, 1,    0, 255, 255},
    {76, 12, 116, 52, 1, 0, 1,  255,   0, 255},
    {12, 76, 52, 116, 1, 0, 0,  255,   0,   0},
    {76, 76, 116, 116, 0, 1, 0,   0, 255,   0},
};

/* Fixed interior sample points (GL coords; converted to QD row via 127 - y). */
static const int kSampleGl[kNumTiles][2] = {
    {32, 32}, {96, 32}, {32, 96}, {96, 96}
};

static unsigned char sentinel_byte(uint32_t i)
{
    return (unsigned char)((i * 37u + 0xA5u) & 0xFFu);
}

static uint64_t fnv1a64(const unsigned char *data, size_t n)
{
    uint64_t h = 14695981039346656037ULL;
    for (size_t i = 0; i < n; ++i) {
        h ^= (uint64_t)data[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static unsigned long diff_rgb_pixels(const unsigned char *a, const unsigned char *b,
                                     unsigned *out_max_delta)
{
    unsigned long bad = 0;
    unsigned max_d = 0;
    for (unsigned p = 0; p < kSize * kSize; ++p) {
        unsigned dr = (unsigned)(a[p * 3 + 0] > b[p * 3 + 0]
                                 ? a[p * 3 + 0] - b[p * 3 + 0]
                                 : b[p * 3 + 0] - a[p * 3 + 0]);
        unsigned dg = (unsigned)(a[p * 3 + 1] > b[p * 3 + 1]
                                 ? a[p * 3 + 1] - b[p * 3 + 1]
                                 : b[p * 3 + 1] - a[p * 3 + 1]);
        unsigned db = (unsigned)(a[p * 3 + 2] > b[p * 3 + 2]
                                 ? a[p * 3 + 2] - b[p * 3 + 2]
                                 : b[p * 3 + 2] - a[p * 3 + 2]);
        unsigned dm = dr > dg ? dr : dg;
        if (db > dm)
            dm = db;
        if (dm > max_d)
            max_d = dm;
        if (dm != 0)
            ++bad;
    }
    if (out_max_delta)
        *out_max_delta = max_d;
    return bad;
}

static Boolean check_tile_samples(const unsigned char *rgb, const TileSpec *tiles,
                                  unsigned *out_bad_samples)
{
    unsigned bad = 0;
    for (unsigned t = 0; t < kNumTiles; ++t) {
        const int gx = kSampleGl[t][0];
        const int qy = (kSize - 1) - kSampleGl[t][1];
        const unsigned char *px = rgb + ((size_t)qy * kSize + (size_t)gx) * 3u;
        if (px[0] != tiles[t].er || px[1] != tiles[t].eg || px[2] != tiles[t].eb)
            ++bad;
    }
    /* Background at GL (4, 4) -> QD (4, 123) must be pure black. */
    const unsigned char *bg = rgb + ((size_t)(kSize - 1 - 4) * kSize + 4u) * 3u;
    if (bg[0] != 0 || bg[1] != 0 || bg[2] != 0)
        ++bad;
    if (out_bad_samples)
        *out_bad_samples = bad;
    return bad == 0;
}

static Boolean has_extension_token(const char *exts, const char *needle)
{
    if (!exts || !needle || !*needle)
        return false;
    const size_t nlen = strlen(needle);
    const char *p = exts;
    while (*p) {
        while (*p == ' ')
            ++p;
        const char *start = p;
        while (*p && *p != ' ')
            ++p;
        if ((size_t)(p - start) == nlen && memcmp(start, needle, nlen) == 0)
            return true;
    }
    return false;
}

static void fill_vertices(const TileSpec *tiles, float *vtx_out, float *col_out)
{
    for (unsigned t = 0; t < kNumTiles; ++t) {
        const TileSpec *s = &tiles[t];
        const unsigned b = t * 4u;
        vtx_out[(b + 0) * 2 + 0] = s->x0; vtx_out[(b + 0) * 2 + 1] = s->y0;
        vtx_out[(b + 1) * 2 + 0] = s->x1; vtx_out[(b + 1) * 2 + 1] = s->y0;
        vtx_out[(b + 2) * 2 + 0] = s->x1; vtx_out[(b + 2) * 2 + 1] = s->y1;
        vtx_out[(b + 3) * 2 + 0] = s->x0; vtx_out[(b + 3) * 2 + 1] = s->y1;
        for (unsigned k = 0; k < 4u; ++k) {
            col_out[(b + k) * 3 + 0] = s->r;
            col_out[(b + k) * 3 + 1] = s->g;
            col_out[(b + k) * 3 + 2] = s->b;
        }
    }
}

static void fill_strided(const TileSpec *tiles, unsigned char *vtx_buf, size_t vtx_stride,
                         unsigned char *col_buf, size_t col_stride)
{
    float v[kNumVerts * 2];
    float c[kNumVerts * 3];
    fill_vertices(tiles, v, c);
    for (unsigned i = 0; i < kNumVerts; ++i) {
        memset(vtx_buf + i * vtx_stride, 0x5A, vtx_stride);
        memcpy(vtx_buf + i * vtx_stride, &v[i * 2], 2 * sizeof(float));
        memset(col_buf + i * col_stride, 0xC3, col_stride);
        memcpy(col_buf + i * col_stride, &c[i * 3], 3 * sizeof(float));
    }
}

static void drain_gl_errors(const IndexedGlApi *api)
{
    for (int i = 0; i < 16; ++i) {
        if (api->glGetError() == kGlNoError)
            break;
    }
}

static Boolean capture_rgb(const IndexedGlApi *api, AGLContext ctx, WindowPtr win,
                           GWorldPtr gw, unsigned char *gw_base, uint32_t gw_rb,
                           unsigned char *out_rgb, Boolean *out_tail_ok, GLenum *out_err)
{
    api->aglSwapBuffers(ctx);
    *out_err = api->glGetError();

    PixMapHandle dpm = GetGWorldPixMap(gw);
    CGrafPtr saved_port = NULL;
    GDHandle saved_gd = NULL;
    Rect surf_rect = {0, 0, kSize, kSize};
    Rect orig_bounds = (**dpm).bounds;
    RGBColor black = {0, 0, 0};
    RGBColor white = {0xffff, 0xffff, 0xffff};
    const uint32_t image_bytes = (uint32_t)kSize * gw_rb;

    for (uint32_t i = 0; i < image_bytes; ++i)
        gw_base[i] = sentinel_byte(i);
    for (uint32_t i = 0; i < kTailGuard; ++i)
        gw_base[image_bytes + i] = sentinel_byte(image_bytes + i);

    HideCursor();
    (**dpm).bounds = surf_rect;
    GetGWorld(&saved_port, &saved_gd);
    SetGWorld(gw, NULL);
    RGBForeColor(&black);
    RGBBackColor(&white);
    CopyBits((BitMap *)*(((CGrafPtr)win)->portPixMap), (BitMap *)*dpm,
             &surf_rect, &surf_rect, srcCopy, NULL);
    SetGWorld(saved_port, saved_gd);
    (**dpm).bounds = orig_bounds;
    ShowCursor();

    Boolean tail_ok = true;
    for (uint32_t i = 0; i < kTailGuard; ++i) {
        if (gw_base[image_bytes + i] != sentinel_byte(image_bytes + i))
            tail_ok = false;
    }
    *out_tail_ok = tail_ok;

    for (unsigned y = 0; y < kSize; ++y) {
        const unsigned char *src = gw_base + (size_t)y * gw_rb;
        unsigned char *dst = out_rgb + (size_t)y * kRowRgbBytes;
        for (unsigned x = 0; x < kSize; ++x) {
            dst[x * 3 + 0] = src[x * 4 + 1];
            dst[x * 3 + 1] = src[x * 4 + 2];
            dst[x * 3 + 2] = src[x * 4 + 3];
        }
    }
    return tail_ok && (*out_err == kGlNoError);
}

static void draw_immediate(const IndexedGlApi *api, const TileSpec *tiles)
{
    float v[kNumVerts * 2];
    float c[kNumVerts * 3];
    fill_vertices(tiles, v, c);
    api->glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    api->glClear(GL_COLOR_BUFFER_BIT);
    api->glBegin(GL_TRIANGLES);
    for (unsigned i = 0; i < kNumIndices; ++i) {
        const unsigned idx = kIdx16[i];
        api->glColor3f(c[idx * 3 + 0], c[idx * 3 + 1], c[idx * 3 + 2]);
        api->glVertex2f(v[idx * 2 + 0], v[idx * 2 + 1]);
    }
    api->glEnd();
}

static Boolean load_gl_api(IndexedGlApi *api)
{
    Ptr main_addr = NULL;
    Str255 err_name;
    memset(api, 0, sizeof(*api));
    if (GetSharedLibrary("\pOpenGLLibrary", kPowerPCCFragArchAgl, kReferenceCFrag,
                         &api->conn, &main_addr, err_name) != noErr || !api->conn) {
        return false;
    }
#define BIND(sym) agl_find_tvector(api->conn, "\p" #sym, (void **)&api->sym)
    if (!BIND(aglChoosePixelFormat) || !BIND(aglDestroyPixelFormat) ||
        !BIND(aglCreateContext) || !BIND(aglDestroyContext) ||
        !BIND(aglSetCurrentContext) || !BIND(aglSetDrawable) ||
        !BIND(aglSwapBuffers) || !BIND(glViewport) ||
        !BIND(glMatrixMode) || !BIND(glLoadIdentity) || !BIND(glOrtho) ||
        !BIND(glClearColor) || !BIND(glClear) || !BIND(glDisable) ||
        !BIND(glShadeModel) || !BIND(glBegin) || !BIND(glEnd) ||
        !BIND(glColor3f) || !BIND(glVertex2f) || !BIND(glGetString) ||
        !BIND(glGetError) || !BIND(glVertexPointer) || !BIND(glColorPointer) ||
        !BIND(glEnableClientState) || !BIND(glDisableClientState) ||
        !BIND(glDrawElements) || !BIND(glDrawArrays)) {
        (void)CloseConnection(&api->conn);
        api->conn = NULL;
        return false;
    }
#undef BIND
    return true;
}

static void log_safe_str(TbLog *log, const char *key, const char *value)
{
    char clean[220];
    size_t i = 0;
    const char *s = value ? value : "";
    while (s[i] && i + 1 < sizeof(clean)) {
        unsigned char ch = (unsigned char)s[i];
        clean[i] = (ch >= 0x20 && ch <= 0x7E) ? (char)ch : '?';
        ++i;
    }
    clean[i] = '\0';
    tb_log_line(log, "%s=%s", key, clean);
}

static Boolean log_case(TbLog *log, const char *name, const char *path,
                        const unsigned char *actual, const unsigned char *expected,
                        const TileSpec *tiles, GLenum err, Boolean tail_ok)
{
    unsigned max_d = 0;
    unsigned bad_samples = 0;
    const unsigned long diff = diff_rgb_pixels(actual, expected, &max_d);
    const Boolean samples_ok = check_tile_samples(actual, tiles, &bad_samples);
    const uint64_t digest = fnv1a64(actual, kImageRgbBytes);
    const Boolean ok = (err == kGlNoError) && tail_ok && (diff == 0) && samples_ok;
    tb_log_line(log, "case=%s path=%s status=%s diff=%lu max_d=%u bad_samples=%u err=%lx tail=%d hash=%016llx",
                name, path, ok ? "pass" : "fail", diff, max_d, bad_samples,
                (unsigned long)err, tail_ok ? 1 : 0, (unsigned long long)digest);
    return ok;
}

static void log_sample_quad(TbLog *log, const char *name, const unsigned char *rgb)
{
    unsigned char s[4][3];
    for (unsigned t = 0; t < kNumTiles; ++t) {
        const int gx = kSampleGl[t][0];
        const int qy = (kSize - 1) - kSampleGl[t][1];
        const unsigned char *px = rgb + ((size_t)qy * kSize + (size_t)gx) * 3u;
        s[t][0] = px[0];
        s[t][1] = px[1];
        s[t][2] = px[2];
    }
    tb_log_line(log, "samples=%s t0=%02x%02x%02x t1=%02x%02x%02x t2=%02x%02x%02x t3=%02x%02x%02x",
                name,
                s[0][0], s[0][1], s[0][2], s[1][0], s[1][1], s[1][2],
                s[2][0], s[2][1], s[2][2], s[3][0], s[3][1], s[3][2]);
}

/* Scratch frame buffers live in static BSS to avoid Mac OS 9 stack limits. */
static unsigned char g_ref_a[kImageRgbBytes];
static unsigned char g_ref_b[kImageRgbBytes];
static unsigned char g_ref_c[kImageRgbBytes];
static unsigned char g_ref_ab_col[kImageRgbBytes];
static unsigned char g_idx_a[kImageRgbBytes];
static unsigned char g_work[kImageRgbBytes];

int main(void)
{
    TbLog journal;
    IndexedGlApi api;
    AGLDevice device = NULL;
    AGLPixelFormat format = NULL;
    AGLContext context = NULL;
    WindowPtr win = NULL;
    GWorldPtr gw = NULL;
    PixMapHandle gw_pm = NULL;
    Boolean gw_locked = false;
    Ptr xp_alloc = NULL;
    Boolean all_ok = false;
    unsigned swaps = 0;
    const Rect win_rect = {100, 100, 100 + kSize, 100 + kSize};
    const Rect gw_rect = {0, 0, kSize + 2, kSize};
    const GLint attrs[] = {
        AGL_RGBA, AGL_DOUBLEBUFFER,
        AGL_RED_SIZE, 8, AGL_GREEN_SIZE, 8, AGL_BLUE_SIZE, 8,
        AGL_DEPTH_SIZE, 16, AGL_NONE
    };

    gt_init_toolbox();
    if (!tb_log_open(&journal, "opengl_indexed_probe.txt", 1))
        return 1;
    tb_log_line(&journal, "app-entry");

    if (!load_gl_api(&api)) {
        tb_log_line(&journal, "gl-load=fail");
        goto done;
    }
    tb_log_line(&journal, "gl-load=pass");

    device = GetMainDevice();
    format = api.aglChoosePixelFormat(&device, 1, attrs);
    if (!format) {
        tb_log_line(&journal, "agl-format=fail");
        goto done;
    }
    context = api.aglCreateContext(format, NULL);
    if (!context || !api.aglSetCurrentContext(context)) {
        tb_log_line(&journal, "agl-context=fail");
        goto done;
    }
    win = NewCWindow(NULL, &win_rect, "\pGL Indexed Probe", true, 0,
                     (WindowPtr)-1L, false, 0);
    if (!win || !api.aglSetDrawable(context, (CGrafPtr)win)) {
        tb_log_line(&journal, "agl-drawable=fail");
        goto done;
    }
    SetPort(win);
    if (NewGWorld(&gw, 32, &gw_rect, NULL, NULL, 0) != noErr || !gw) {
        tb_log_line(&journal, "gworld=fail");
        goto done;
    }
    gw_pm = GetGWorldPixMap(gw);
    gw_locked = LockPixels(gw_pm);
    if (!gw_locked) {
        tb_log_line(&journal, "gworld-lock=fail");
        goto done;
    }
    unsigned char *gw_base = (unsigned char *)GetPixBaseAddr(gw_pm);
    const uint32_t gw_rb = (uint32_t)((**gw_pm).rowBytes & 0x3FFFu);
    if (!gw_base || gw_rb < kSize * 4u) {
        tb_log_line(&journal, "gworld-geom=fail");
        goto done;
    }

    const char *vendor = (const char *)api.glGetString(GL_VENDOR);
    const char *renderer = (const char *)api.glGetString(GL_RENDERER);
    const char *version = (const char *)api.glGetString(GL_VERSION);
    const char *exts = (const char *)api.glGetString(kGlExtensions);
    const Boolean is_hosted = vendor && strcmp(vendor, "SheepStation") == 0;
    const Boolean is_apple = vendor && strstr(vendor, "Apple") != NULL;
    const char *route_class = is_hosted ? "hosted-gl" : (is_apple ? "apple-gl" : "other");
    const Boolean cva_ext = has_extension_token(exts, "GL_EXT_compiled_vertex_array");
    log_safe_str(&journal, "route_vendor", vendor);
    log_safe_str(&journal, "route_renderer", renderer);
    log_safe_str(&journal, "route_version", version);
    log_safe_str(&journal, "route_extensions", exts);
    tb_log_line(&journal, "route_class=%s route_cva_ext=%d", route_class, cva_ext ? 1 : 0);

    api.glViewport(0, 0, kSize, kSize);
    api.glMatrixMode(GL_PROJECTION);
    api.glLoadIdentity();
    api.glOrtho(0.0, (GLdouble)kSize, 0.0, (GLdouble)kSize, -1.0, 1.0);
    api.glMatrixMode(GL_MODELVIEW);
    api.glLoadIdentity();
    api.glDisable(GL_DEPTH_TEST);
    api.glDisable(kGlLighting);
    api.glDisable(GL_TEXTURE_2D);
    api.glDisable(GL_BLEND);
    api.glDisable(GL_CULL_FACE);
    api.glDisable(kGlDither);
    api.glShadeModel(GL_FLAT);
    drain_gl_errors(&api);

    all_ok = true;
    GLenum err = 0;
    Boolean tail_ok = false;

    /* 1. Immediate-mode reference frames (Set A, Set B, Set C, Set A-pos/B-col). */
    draw_immediate(&api, kSetA);
    all_ok = capture_rgb(&api, context, win, gw, gw_base, gw_rb, g_ref_a, &tail_ok, &err) && all_ok;
    ++swaps;
    all_ok = log_case(&journal, "imm_a", "immediate", g_ref_a, g_ref_a, kSetA, err, tail_ok) && all_ok;
    log_sample_quad(&journal, "imm_a", g_ref_a);

    draw_immediate(&api, kSetB);
    all_ok = capture_rgb(&api, context, win, gw, gw_base, gw_rb, g_ref_b, &tail_ok, &err) && all_ok;
    ++swaps;
    all_ok = log_case(&journal, "imm_b", "immediate", g_ref_b, g_ref_b, kSetB, err, tail_ok) && all_ok;
    log_sample_quad(&journal, "imm_b", g_ref_b);

    draw_immediate(&api, kSetC);
    all_ok = capture_rgb(&api, context, win, gw, gw_base, gw_rb, g_ref_c, &tail_ok, &err) && all_ok;
    ++swaps;
    all_ok = log_case(&journal, "imm_c", "immediate", g_ref_c, g_ref_c, kSetC, err, tail_ok) && all_ok;
    log_sample_quad(&journal, "imm_c", g_ref_c);

    draw_immediate(&api, kSetABCol);
    all_ok = capture_rgb(&api, context, win, gw, gw_base, gw_rb, g_ref_ab_col, &tail_ok, &err) && all_ok;
    ++swaps;
    all_ok = log_case(&journal, "imm_ab_col", "immediate", g_ref_ab_col, g_ref_ab_col, kSetABCol, err, tail_ok) && all_ok;

    /* Ensure reference sets are all mutually distinct. */
    unsigned md = 0;
    const unsigned long d_ab = diff_rgb_pixels(g_ref_a, g_ref_b, &md);
    const unsigned long d_ac = diff_rgb_pixels(g_ref_a, g_ref_c, &md);
    const unsigned long d_bc = diff_rgb_pixels(g_ref_b, g_ref_c, &md);
    const unsigned long d_aab = diff_rgb_pixels(g_ref_a, g_ref_ab_col, &md);
    const Boolean distinct_ok = d_ab > 0 && d_ac > 0 && d_bc > 0 && d_aab > 0;
    tb_log_line(&journal, "ref-distinct=%s ab=%lu ac=%lu bc=%lu a_abcol=%lu",
                distinct_ok ? "pass" : "fail", d_ab, d_ac, d_bc, d_aab);
    all_ok = all_ok && distinct_ok;

    /* 2. Indexed draws (u16, u8, u32) and glDrawArrays against Set A. */
    float vtx[kNumVerts * 2];
    float col[kNumVerts * 3];
    float col_b[kNumVerts * 3];
    float vtx_c[kNumVerts * 2];
    float col_c[kNumVerts * 3];
    float exp_vtx[kNumIndices * 2];
    float exp_col[kNumIndices * 3];
    uint8_t idx8[kNumIndices];
    uint32_t idx32[kNumIndices];
    for (unsigned i = 0; i < kNumIndices; ++i) {
        idx8[i] = (uint8_t)kIdx16[i];
        idx32[i] = (uint32_t)kIdx16[i];
    }
    fill_vertices(kSetA, vtx, col);
    fill_vertices(kSetB, exp_vtx, col_b); /* reuse exp_vtx momentarily */
    fill_vertices(kSetC, vtx_c, col_c);
    for (unsigned i = 0; i < kNumIndices; ++i) {
        const unsigned k = kIdx16[i];
        exp_vtx[i * 2 + 0] = vtx[k * 2 + 0];
        exp_vtx[i * 2 + 1] = vtx[k * 2 + 1];
        exp_col[i * 3 + 0] = col[k * 3 + 0];
        exp_col[i * 3 + 1] = col[k * 3 + 1];
        exp_col[i * 3 + 2] = col[k * 3 + 2];
    }

    api.glEnableClientState(kGlVertexArray);
    api.glEnableClientState(kGlColorArray);
    api.glVertexPointer(2, kGlFloat, 0, vtx);
    api.glColorPointer(3, kGlFloat, 0, col);

    api.glClear(GL_COLOR_BUFFER_BIT);
    api.glDrawElements(GL_TRIANGLES, kNumIndices, kGlUnsignedShort, kIdx16);
    all_ok = capture_rgb(&api, context, win, gw, gw_base, gw_rb, g_idx_a, &tail_ok, &err) && all_ok;
    ++swaps;
    all_ok = log_case(&journal, "idx_u16_a", "indexed-u16", g_idx_a, g_ref_a, kSetA, err, tail_ok) && all_ok;

    api.glClear(GL_COLOR_BUFFER_BIT);
    api.glDrawElements(GL_TRIANGLES, kNumIndices, GL_UNSIGNED_BYTE, idx8);
    all_ok = capture_rgb(&api, context, win, gw, gw_base, gw_rb, g_work, &tail_ok, &err) && all_ok;
    ++swaps;
    all_ok = log_case(&journal, "idx_u8_a", "indexed-u8", g_work, g_ref_a, kSetA, err, tail_ok) && all_ok;

    api.glClear(GL_COLOR_BUFFER_BIT);
    api.glDrawElements(GL_TRIANGLES, kNumIndices, kGlUnsignedInt, idx32);
    all_ok = capture_rgb(&api, context, win, gw, gw_base, gw_rb, g_work, &tail_ok, &err) && all_ok;
    ++swaps;
    all_ok = log_case(&journal, "idx_u32_a", "indexed-u32", g_work, g_ref_a, kSetA, err, tail_ok) && all_ok;

    /* glDrawArrays (expanded) */
    api.glVertexPointer(2, kGlFloat, 0, exp_vtx);
    api.glColorPointer(3, kGlFloat, 0, exp_col);
    api.glClear(GL_COLOR_BUFFER_BIT);
    api.glDrawArrays(GL_TRIANGLES, 0, kNumIndices);
    all_ok = capture_rgb(&api, context, win, gw, gw_base, gw_rb, g_work, &tail_ok, &err) && all_ok;
    ++swaps;
    all_ok = log_case(&journal, "draw_arrays_a", "draw-arrays", g_work, g_ref_a, kSetA, err, tail_ok) && all_ok;

    /* 3. Vary vertex/color data in place (CVA unlocked): A -> B -> C. */
    api.glVertexPointer(2, kGlFloat, 0, vtx);
    api.glColorPointer(3, kGlFloat, 0, col);
    fill_vertices(kSetB, vtx, col);
    api.glClear(GL_COLOR_BUFFER_BIT);
    api.glDrawElements(GL_TRIANGLES, kNumIndices, kGlUnsignedShort, kIdx16);
    all_ok = capture_rgb(&api, context, win, gw, gw_base, gw_rb, g_work, &tail_ok, &err) && all_ok;
    ++swaps;
    all_ok = log_case(&journal, "idx_varied_b", "indexed-u16", g_work, g_ref_b, kSetB, err, tail_ok) && all_ok;

    /* Changed-vertex negative control: Set B draw MUST differ from Set A ref. */
    const unsigned long changed_diff = diff_rgb_pixels(g_work, g_ref_a, &md);
    tb_log_line(&journal, "negctrl_changed_vtx=%s diff_vs_a=%lu",
                changed_diff > 0 ? "pass" : "fail", changed_diff);
    all_ok = all_ok && (changed_diff > 0);

    /* Stale-array negative control: stale Set A render MUST fail against Set B ref. */
    const unsigned long stale_diff = diff_rgb_pixels(g_idx_a, g_ref_b, &md);
    tb_log_line(&journal, "negctrl_stale_array=%s diff_a_vs_b=%lu",
                stale_diff > 0 ? "pass" : "fail", stale_diff);
    all_ok = all_ok && (stale_diff > 0);

    fill_vertices(kSetC, vtx, col);
    api.glClear(GL_COLOR_BUFFER_BIT);
    api.glDrawElements(GL_TRIANGLES, kNumIndices, kGlUnsignedShort, kIdx16);
    all_ok = capture_rgb(&api, context, win, gw, gw_base, gw_rb, g_work, &tail_ok, &err) && all_ok;
    ++swaps;
    all_ok = log_case(&journal, "idx_varied_c", "indexed-u16", g_work, g_ref_c, kSetC, err, tail_ok) && all_ok;

    /* 4. Discontiguous guest-page case: vertices, colors, and indices each
     * straddle a distinct 4 KiB page boundary separated by unused gap pages. */
    xp_alloc = NewPtr(12 * kPageSize);
    if (!xp_alloc) {
        tb_log_line(&journal, "discontig-alloc=fail");
        all_ok = false;
        goto done;
    }
    const uintptr_t base_pg = ((uintptr_t)xp_alloc + kPageSize - 1u) & ~(uintptr_t)(kPageSize - 1u);
    float *vtx_xp = (float *)(base_pg + 1u * kPageSize - 12u); /* crosses pg1->pg2 */
    float *col_xp = (float *)(base_pg + 5u * kPageSize - 16u); /* crosses pg5->pg6 (gap: pg3,pg4) */
    uint16_t *idx_xp = (uint16_t *)(base_pg + 9u * kPageSize - 6u); /* crosses pg9->pg10 (gap: pg7,pg8) */
    const unsigned vtx_cross = (((uintptr_t)vtx_xp) >> 12) != (((uintptr_t)vtx_xp + sizeof(vtx) - 1u) >> 12);
    const unsigned col_cross = (((uintptr_t)col_xp) >> 12) != (((uintptr_t)col_xp + sizeof(col) - 1u) >> 12);
    const unsigned idx_cross = (((uintptr_t)idx_xp) >> 12) != (((uintptr_t)idx_xp + sizeof(kIdx16) - 1u) >> 12);
    tb_log_line(&journal, "discontig-geom vtx_pg=%lx-%lx col_pg=%lx-%lx idx_pg=%lx-%lx cross=%u,%u,%u gap_pages=2",
                (unsigned long)(((uintptr_t)vtx_xp) >> 12),
                (unsigned long)(((uintptr_t)vtx_xp + sizeof(vtx) - 1u) >> 12),
                (unsigned long)(((uintptr_t)col_xp) >> 12),
                (unsigned long)(((uintptr_t)col_xp + sizeof(col) - 1u) >> 12),
                (unsigned long)(((uintptr_t)idx_xp) >> 12),
                (unsigned long)(((uintptr_t)idx_xp + sizeof(kIdx16) - 1u) >> 12),
                vtx_cross, col_cross, idx_cross);
    all_ok = all_ok && vtx_cross && col_cross && idx_cross;

    fill_vertices(kSetB, vtx_xp, col_xp);
    memcpy(idx_xp, kIdx16, sizeof(kIdx16));
    api.glVertexPointer(2, kGlFloat, 0, vtx_xp);
    api.glColorPointer(3, kGlFloat, 0, col_xp);
    api.glClear(GL_COLOR_BUFFER_BIT);
    api.glDrawElements(GL_TRIANGLES, kNumIndices, kGlUnsignedShort, idx_xp);
    all_ok = capture_rgb(&api, context, win, gw, gw_base, gw_rb, g_work, &tail_ok, &err) && all_ok;
    ++swaps;
    all_ok = log_case(&journal, "idx_discontig_b", "indexed-discontig", g_work, g_ref_b, kSetB, err, tail_ok) && all_ok;

    /* Mutate cross-page buffers in place to Set C. */
    fill_vertices(kSetC, vtx_xp, col_xp);
    api.glClear(GL_COLOR_BUFFER_BIT);
    api.glDrawElements(GL_TRIANGLES, kNumIndices, kGlUnsignedShort, idx_xp);
    all_ok = capture_rgb(&api, context, win, gw, gw_base, gw_rb, g_work, &tail_ok, &err) && all_ok;
    ++swaps;
    all_ok = log_case(&journal, "idx_discontig_c", "indexed-discontig", g_work, g_ref_c, kSetC, err, tail_ok) && all_ok;

    /* 5. Non-zero-stride vertex and color arrays. */
    unsigned char vtx_strided[kNumVerts * 16];
    unsigned char col_strided[kNumVerts * 20];
    fill_strided(kSetB, vtx_strided, 16, col_strided, 20);
    api.glVertexPointer(2, kGlFloat, 16, vtx_strided);
    api.glColorPointer(3, kGlFloat, 20, col_strided);
    api.glClear(GL_COLOR_BUFFER_BIT);
    api.glDrawElements(GL_TRIANGLES, kNumIndices, kGlUnsignedShort, kIdx16);
    all_ok = capture_rgb(&api, context, win, gw, gw_base, gw_rb, g_work, &tail_ok, &err) && all_ok;
    ++swaps;
    all_ok = log_case(&journal, "idx_strided_b", "indexed-strided", g_work, g_ref_b, kSetB, err, tail_ok) && all_ok;

    /* 6. Compiled Vertex Arrays (GL_EXT_compiled_vertex_array), when advertised. */
    if (cva_ext) {
        const Boolean bound_cva =
            agl_find_tvector(api.conn, "\pglLockArraysEXT", (void **)&api.glLockArraysEXT) &&
            agl_find_tvector(api.conn, "\pglUnlockArraysEXT", (void **)&api.glUnlockArraysEXT);
        tb_log_line(&journal, "cva_bind=%s", bound_cva ? "pass" : "fail");
        if (!bound_cva) {
            all_ok = false;
        } else {
            fill_vertices(kSetA, vtx, col);
            api.glVertexPointer(2, kGlFloat, 0, vtx);
            api.glColorPointer(3, kGlFloat, 0, col);
            api.glLockArraysEXT(0, kNumVerts);
            api.glClear(GL_COLOR_BUFFER_BIT);
            api.glDrawElements(GL_TRIANGLES, kNumIndices, kGlUnsignedShort, kIdx16);
            all_ok = capture_rgb(&api, context, win, gw, gw_base, gw_rb, g_work, &tail_ok, &err) && all_ok;
            ++swaps;
            all_ok = log_case(&journal, "idx_cva_locked_a", "indexed-cva-locked", g_work, g_ref_a, kSetA, err, tail_ok) && all_ok;

            /* Multi-pass color-pointer rebind while vertex array stays locked. */
            api.glColorPointer(3, kGlFloat, 0, col_b);
            api.glClear(GL_COLOR_BUFFER_BIT);
            api.glDrawElements(GL_TRIANGLES, kNumIndices, kGlUnsignedShort, kIdx16);
            all_ok = capture_rgb(&api, context, win, gw, gw_base, gw_rb, g_work, &tail_ok, &err) && all_ok;
            ++swaps;
            all_ok = log_case(&journal, "idx_cva_rebind_col", "indexed-cva-rebind-col", g_work, g_ref_ab_col, kSetABCol, err, tail_ok) && all_ok;

            /* Stale-locked mutation observation: overwrite vertex positions ONLY
             * in place to Set B WITHOUT calling glUnlockArraysEXT. On Hosted GL
             * with CVA enabled (lighting off, MVP unchanged), lock_cache hits and
             * returns stale Set A positions while colors stay Set A (diff_vs_a=0,
             * diff_vs_b>0). */
            float unused_col[kNumVerts * 3];
            api.glColorPointer(3, kGlFloat, 0, col);
            fill_vertices(kSetB, vtx, unused_col);
            api.glClear(GL_COLOR_BUFFER_BIT);
            api.glDrawElements(GL_TRIANGLES, kNumIndices, kGlUnsignedShort, kIdx16);
            all_ok = capture_rgb(&api, context, win, gw, gw_base, gw_rb, g_work, &tail_ok, &err) && all_ok;
            ++swaps;
            const unsigned long lock_diff_a = diff_rgb_pixels(g_work, g_ref_a, &md);
            const unsigned long lock_diff_b = diff_rgb_pixels(g_work, g_ref_b, &md);
            const Boolean stale_hit = !is_hosted || (lock_diff_a == 0 && lock_diff_b > 0);
            tb_log_line(&journal, "cva_stale_locked path=indexed-cva-stale-locked status=%s diff_vs_a=%lu diff_vs_b=%lu err=%lx tail=%d",
                        (err == kGlNoError && tail_ok && stale_hit) ? "pass" : "fail",
                        lock_diff_a, lock_diff_b, (unsigned long)err, tail_ok ? 1 : 0);
            all_ok = all_ok && (err == kGlNoError) && tail_ok && stale_hit;

            /* Unlock must invalidate cached positions so Set B renders cleanly. */
            api.glUnlockArraysEXT();
            fill_vertices(kSetB, vtx, col);
            api.glClear(GL_COLOR_BUFFER_BIT);
            api.glDrawElements(GL_TRIANGLES, kNumIndices, kGlUnsignedShort, kIdx16);
            all_ok = capture_rgb(&api, context, win, gw, gw_base, gw_rb, g_work, &tail_ok, &err) && all_ok;
            ++swaps;
            all_ok = log_case(&journal, "idx_cva_unlock_b", "indexed-cva-unlocked", g_work, g_ref_b, kSetB, err, tail_ok) && all_ok;

            /* Re-lock on Set B. */
            api.glLockArraysEXT(0, kNumVerts);
            api.glClear(GL_COLOR_BUFFER_BIT);
            api.glDrawElements(GL_TRIANGLES, kNumIndices, kGlUnsignedShort, kIdx16);
            all_ok = capture_rgb(&api, context, win, gw, gw_base, gw_rb, g_work, &tail_ok, &err) && all_ok;
            ++swaps;
            all_ok = log_case(&journal, "idx_cva_relock_b", "indexed-cva-relocked", g_work, g_ref_b, kSetB, err, tail_ok) && all_ok;

            /* Rebind glVertexPointer to Set C buffer while locked (must invalidate). */
            api.glVertexPointer(2, kGlFloat, 0, vtx_c);
            api.glColorPointer(3, kGlFloat, 0, col_c);
            api.glClear(GL_COLOR_BUFFER_BIT);
            api.glDrawElements(GL_TRIANGLES, kNumIndices, kGlUnsignedShort, kIdx16);
            all_ok = capture_rgb(&api, context, win, gw, gw_base, gw_rb, g_work, &tail_ok, &err) && all_ok;
            ++swaps;
            all_ok = log_case(&journal, "idx_cva_rebind_vtx_c", "indexed-cva-rebind-vtx", g_work, g_ref_c, kSetC, err, tail_ok) && all_ok;

            api.glUnlockArraysEXT();
        }
    } else {
        tb_log_line(&journal, "cva_cases=skipped_not_advertised");
    }

    api.glDisableClientState(kGlColorArray);
    api.glDisableClientState(kGlVertexArray);

done:
    if (context) {
        (void)api.aglSetDrawable(context, NULL);
        (void)api.aglSetCurrentContext(NULL);
        (void)api.aglDestroyContext(context);
    }
    if (xp_alloc)
        DisposePtr(xp_alloc);
    if (gw_locked)
        UnlockPixels(gw_pm);
    if (gw)
        DisposeGWorld(gw);
    if (win)
        DisposeWindow(win);
    if (format)
        api.aglDestroyPixelFormat(format);
    if (api.conn)
        (void)CloseConnection(&api.conn);

    tb_log_line(&journal, "swaps=%u", swaps);
    tb_log_line(&journal, "indexed-probe=%s", all_ok ? "pass" : "fail");
    tb_log_line(&journal, "app-exit");
    tb_log_close(&journal);
    return all_ok ? 0 : 1;
}
