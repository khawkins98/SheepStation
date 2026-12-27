/*
 * anchor_b_contract_probe.c - Issue #205 Section 9 Anchor B live contract probe.
 *
 * Clean-room Retro68 PowerPC Mac OS 9 probe (public Multiverse.h + libc only;
 * zero testbench headers, zero emulator opcodes, zero host-signature reads)
 * that directly tests:
 *   1. Direct admission measurement of ApiCompatProbe's exact 3 clipped
 *      offscreen 32-bit srcCopy cases (200 iterations = 600 calls, 1,232,000 px)
 *      via [SHEEPSTATION-QD2D] counter delta when run in "offscreen_only" mode.
 *   2. On-screen 32-bit RAM->BAR0 CopyBits burst (100 iterations x 100x50 =
 *      500,000 px) with a 16-pixel sentinel border guard.
 *   3. Unsupported inputs (Anchor B Axis 6 pre-write decline & no-duplication):
 *      - non-idempotent srcXor transfer mode (mode 2): executing 0x or 2x fails
 *        loudly because A ^ B ^ B == A; only executing exactly once passes;
 *      - small-area CopyBits (7x7 = 49 px < 64 px kMinAccelPixels);
 *      - non-rectangular oval RgnHandle clip (both offscreen and on-screen).
 *
 * Mode selection reads optional "anchor_b_mode.txt" from TestOut ("offscreen_only"
 * or "full"; defaults to "full"). Output writes to "anchor_b_contract_probe.txt"
 * on TestOut (or beside the application).
 */
#include <Multiverse.h>

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define PROBE_SCHEMA "anchor-b-contract-probe-v1"
#define OUTPUT_NAME "anchor_b_contract_probe.txt"
#define MODE_NAME "anchor_b_mode.txt"

enum {
    kInputSeed = 0x5EED0205u,
    kSrcW = 112,
    kSrcH = 64,
    kDstGwW = 128,
    kDstGwH = 64,
    kTailGuard = 64,
    kOffscreenIters = 200,
    kOnscreenIters = 100,
    kWinW = 240,
    kWinH = 140,
    kWinGuard = 16,
    kHoldTicks = 1800u
};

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

/* Identical to ApiCompatProbe kCases so admission measurement tests the exact same geometry. */
static const CaseSpec kCases[] = {
    {"aligned", 80, 40, 336, 8, 8, 32, 72, 4, 4, 36, 76, 5, 3},
    {"unaligned", 77, 41, 314, 5, 3, 37, 71, 1, 1, 40, 76, 13, 7},
    {"clip_edge", 96, 48, 400, 7, 13, 41, 85, 0, 0, 48, 96, 9, 11},
};
enum { kCaseCount = (int)(sizeof kCases / sizeof kCases[0]) };

typedef struct Journal {
    short refnum;
    short vrefnum;
    Boolean open;
    Boolean io_failed;
} Journal;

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

static uint64_t fnv1a_bytes(const uint8_t *p, size_t n)
{
    uint64_t h = 14695981039346656037ULL;
    size_t i;
    for (i = 0; i < n; ++i) {
        h ^= (uint64_t)p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static uint64_t fnv1a_byte(uint64_t h, uint8_t b)
{
    h ^= (uint64_t)b;
    h *= 1099511628211ULL;
    return h;
}

static void cstr_to_pstr(const char *src, Str255 dst)
{
    size_t len = strlen(src);
    if (len > 255u) len = 255u;
    dst[0] = (unsigned char)len;
    if (len > 0u) memcpy(dst + 1, src, len);
}

static Boolean find_named_volume(const char *target_name, short *out_vref)
{
    HParamBlockRec pb;
    Str63 vname;
    short idx;
    size_t tlen = strlen(target_name);

    for (idx = 1; idx <= 32; ++idx) {
        memset(&pb, 0, sizeof pb);
        memset(vname, 0, sizeof vname);
        pb.volumeParam.ioNamePtr = vname;
        pb.volumeParam.ioVolIndex = idx;
        if (PBHGetVInfoSync(&pb) != noErr) break;
        if ((size_t)vname[0] == tlen && memcmp(vname + 1, target_name, tlen) == 0) {
            *out_vref = pb.volumeParam.ioVRefNum;
            return true;
        }
    }
    return false;
}

static OSErr doc_beside_me(ConstStr255Param filename, FSSpec *out_spec)
{
    ProcessSerialNumber psn;
    ProcessInfoRec info;
    FSSpec app_spec;
    OSErr err = GetCurrentProcess(&psn);
    if (err != noErr) return err;
    memset(&info, 0, sizeof info);
    memset(&app_spec, 0, sizeof app_spec);
    info.processInfoLength = sizeof info;
    info.processAppSpec = &app_spec;
    err = GetProcessInformation(&psn, &info);
    if (err != noErr) return err;
    return FSMakeFSSpec(app_spec.vRefNum, app_spec.parID, filename, out_spec);
}

static void read_mode_token(char *out, size_t cap)
{
    FSSpec spec;
    Str255 pname;
    short vref = 0;
    short ref = 0;
    OSErr err;
    LONGINT cnt;

    snprintf(out, cap, "%s", "full");
    cstr_to_pstr(MODE_NAME, pname);
    if (find_named_volume("TestOut", &vref)) {
        err = FSMakeFSSpec(vref, 2L, pname, &spec);
    } else {
        err = doc_beside_me(pname, &spec);
    }
    if (err != noErr) return;
    if (FSpOpenDF(&spec, fsRdPerm, &ref) != noErr) return;
    cnt = (LONGINT)(cap - 1u);
    err = FSRead(ref, &cnt, out);
    (void)FSClose(ref);
    if ((err == noErr || err == eofErr) && cnt > 0) {
        size_t i = 0;
        out[cnt] = '\0';
        while (out[i] != '\0' && out[i] != '\r' && out[i] != '\n' && out[i] != ' ') ++i;
        out[i] = '\0';
    }
}

static Boolean journal_open(Journal *j)
{
    FSSpec spec;
    Str255 pname;
    short vref = 0;
    OSErr err;

    memset(j, 0, sizeof *j);
    cstr_to_pstr(OUTPUT_NAME, pname);
    if (find_named_volume("TestOut", &vref)) {
        err = FSMakeFSSpec(vref, 2L, pname, &spec);
    } else {
        err = doc_beside_me(pname, &spec);
    }
    if (err != noErr && err != fnfErr) return false;
    err = FSpCreate(&spec, 'NSAB', 'TEXT', smSystemScript);
    if (err != noErr && err != dupFNErr) return false;
    err = FSpOpenDF(&spec, fsRdWrPerm, &j->refnum);
    if (err != noErr) return false;
    (void)SetEOF(j->refnum, 0);
    j->vrefnum = spec.vRefNum;
    j->open = true;
    return true;
}

static void jline(Journal *j, const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    int n;
    LONGINT cnt;

    if (!j->open) return;
    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof buf - 2u, fmt, ap);
    va_end(ap);
    if (n < 0) {
        j->io_failed = true;
        return;
    }
    if ((size_t)n > sizeof buf - 2u) n = (int)(sizeof buf - 2u);
    buf[n++] = '\n';
    buf[n] = '\0';
    cnt = (LONGINT)n;
    if (FSWrite(j->refnum, &cnt, buf) != noErr) j->io_failed = true;
    (void)FlushVol(NULL, j->vrefnum);
}

static void journal_close(Journal *j)
{
    if (!j->open) return;
    (void)FlushVol(NULL, j->vrefnum);
    if (FSClose(j->refnum) != noErr) j->io_failed = true;
    j->open = false;
}

static Boolean fill_source(GWorldPtr src)
{
    PixMapHandle pm = GetGWorldPixMap(src);
    uint8_t *base;
    uint32_t rb;
    int y, x;

    if (!LockPixels(pm)) return false;
    base = (uint8_t *)GetPixBaseAddr(pm);
    rb = (uint32_t)((**pm).rowBytes & 0x3FFFu);
    for (y = 0; y < kSrcH; ++y) {
        uint8_t *row = base + (uint32_t)y * rb;
        for (x = 0; x < kSrcW; ++x) {
            uint32_t v = source_pixel(x, y);
            row[x * 4 + 0] = (uint8_t)((v >> 24) & 0xFFu);
            row[x * 4 + 1] = (uint8_t)((v >> 16) & 0xFFu);
            row[x * 4 + 2] = (uint8_t)((v >> 8) & 0xFFu);
            row[x * 4 + 3] = (uint8_t)(v & 0xFFu);
        }
    }
    return true;
}

static Boolean run_offscreen_case(Journal *j, const CaseSpec *c, GWorldPtr src, GWorldPtr dst,
                                  int iters, Boolean *all_ok)
{
    PixMapHandle spm = GetGWorldPixMap(src);
    PixMapHandle dpm = GetGWorldPixMap(dst);
    CGrafPtr saved_port = NULL;
    GDHandle saved_gd = NULL;
    short orig_rb = (**dpm).rowBytes;
    Rect orig_bounds = (**dpm).bounds;
    uint32_t rb = (uint32_t)c->row_bytes;
    uint32_t image_bytes = (uint32_t)c->height * rb;
    uint32_t total_bytes = image_bytes + (uint32_t)kTailGuard;
    uint32_t orig_cap = (uint32_t)(orig_bounds.bottom - orig_bounds.top) * (uint32_t)(orig_rb & 0x3FFFu);
    uint8_t *base = (uint8_t *)GetPixBaseAddr(dpm);
    Rect sr, dr, cr;
    RGBColor black = {0, 0, 0};
    RGBColor white = {0xFFFF, 0xFFFF, 0xFFFF};
    uint32_t o;
    int iter;
    short roi_top, roi_left, roi_bottom, roi_right;
    uint32_t roi_bad = 0u, pad_bad = 0u, guard_bad = 0u, tail_bad = 0u;
    uint64_t roi_h = 14695981039346656037ULL;
    uint64_t pad_h = 14695981039346656037ULL;
    uint64_t guard_h = 14695981039346656037ULL;
    uint64_t tail_h = 14695981039346656037ULL;
    short qd_err = 0;

    if (total_bytes > orig_cap) {
        *all_ok = false;
        return false;
    }

    sr.top = c->src_top;
    sr.left = c->src_left;
    sr.bottom = (short)(c->src_top + (c->dst_bottom - c->dst_top));
    sr.right = (short)(c->src_left + (c->dst_right - c->dst_left));
    dr.top = c->dst_top;
    dr.left = c->dst_left;
    dr.bottom = c->dst_bottom;
    dr.right = c->dst_right;
    cr.top = c->clip_top;
    cr.left = c->clip_left;
    cr.bottom = c->clip_bottom;
    cr.right = c->clip_right;

    GetGWorld(&saved_port, &saved_gd);
    SetGWorld(dst, NULL);
    (**dpm).rowBytes = (short)((orig_rb & 0xC000) | (c->row_bytes & 0x3FFF));
    SetRect(&(**dpm).bounds, 0, 0, c->width, c->height);
    dst->portRect = (**dpm).bounds;
    RectRgn(dst->visRgn, &(**dpm).bounds);
    ClipRect(&cr);
    RGBForeColor(&black);
    RGBBackColor(&white);

    for (iter = 0; iter < iters; ++iter) {
        if (iter == iters - 1) {
            for (o = 0; o < total_bytes; ++o) base[o] = sentinel_byte(o);
        }
        CopyBits((BitMap *)*spm, (BitMap *)*dpm, &sr, &dr, srcCopy, NULL);
        if (iter == iters - 1) qd_err = QDError();
    }

    SetGWorld(saved_port, saved_gd);

    roi_top = c->clip_top > c->dst_top ? c->clip_top : c->dst_top;
    roi_left = c->clip_left > c->dst_left ? c->clip_left : c->dst_left;
    roi_bottom = c->clip_bottom < c->dst_bottom ? c->clip_bottom : c->dst_bottom;
    roi_right = c->clip_right < c->dst_right ? c->clip_right : c->dst_right;
    if (roi_top < 0) roi_top = 0;
    if (roi_left < 0) roi_left = 0;
    if (roi_bottom > c->height) roi_bottom = c->height;
    if (roi_right > c->width) roi_right = c->width;

    for (o = 0; o < image_bytes; ++o) {
        int y = (int)(o / rb);
        uint32_t col = o % rb;
        if (col >= (uint32_t)c->width * 4u) {
            pad_h = fnv1a_byte(pad_h, base[o]);
            if (base[o] != sentinel_byte(o)) ++pad_bad;
        } else if (y >= roi_top && y < roi_bottom &&
                   (int)(col / 4u) >= roi_left && (int)(col / 4u) < roi_right) {
            int x = (int)(col / 4u);
            uint32_t v = source_pixel(x - c->dst_left + c->src_left, y - c->dst_top + c->src_top);
            uint8_t want = (uint8_t)((v >> ((3u - (col & 3u)) * 8u)) & 0xFFu);
            roi_h = fnv1a_byte(roi_h, base[o]);
            if (base[o] != want) ++roi_bad;
        } else {
            guard_h = fnv1a_byte(guard_h, base[o]);
            if (base[o] != sentinel_byte(o)) ++guard_bad;
        }
    }
    for (o = image_bytes; o < total_bytes; ++o) {
        tail_h = fnv1a_byte(tail_h, base[o]);
        if (base[o] != sentinel_byte(o)) ++tail_bad;
    }

    (**dpm).rowBytes = orig_rb;
    (**dpm).bounds = orig_bounds;

    jline(j, "offscreen.%s.iters=%d", c->name, iters);
    jline(j, "offscreen.%s.qd_error=%d", c->name, (int)qd_err);
    jline(j, "offscreen.%s.roi_bad=%lu", c->name, (unsigned long)roi_bad);
    jline(j, "offscreen.%s.pad_bad=%lu", c->name, (unsigned long)pad_bad);
    jline(j, "offscreen.%s.guard_bad=%lu", c->name, (unsigned long)guard_bad);
    jline(j, "offscreen.%s.tail_bad=%lu", c->name, (unsigned long)tail_bad);
    jline(j, "offscreen.%s.roi_fnv=0x%08lx%08lx", c->name, (unsigned long)(roi_h >> 32), (unsigned long)(roi_h & 0xFFFFFFFFu));
    jline(j, "offscreen.%s.pad_fnv=0x%08lx%08lx", c->name, (unsigned long)(pad_h >> 32), (unsigned long)(pad_h & 0xFFFFFFFFu));
    jline(j, "offscreen.%s.guard_fnv=0x%08lx%08lx", c->name, (unsigned long)(guard_h >> 32), (unsigned long)(guard_h & 0xFFFFFFFFu));
    jline(j, "offscreen.%s.tail_fnv=0x%08lx%08lx", c->name, (unsigned long)(tail_h >> 32), (unsigned long)(tail_h & 0xFFFFFFFFu));
    if (qd_err != 0 || roi_bad != 0u || pad_bad != 0u || guard_bad != 0u || tail_bad != 0u) {
        *all_ok = false;
    }
    return true;
}

/* Unsupported input 1: non-idempotent srcXor (transfer mode 2) on padded 32-bit GWorld. */
static void run_unsupported_srcxor(Journal *j, GWorldPtr src, GWorldPtr dst, Boolean *all_ok)
{
    const CaseSpec *c = &kCases[0];
    PixMapHandle spm = GetGWorldPixMap(src);
    PixMapHandle dpm = GetGWorldPixMap(dst);
    CGrafPtr saved_port = NULL;
    GDHandle saved_gd = NULL;
    short orig_rb = (**dpm).rowBytes;
    Rect orig_bounds = (**dpm).bounds;
    uint32_t rb = (uint32_t)c->row_bytes;
    uint32_t image_bytes = (uint32_t)c->height * rb;
    uint32_t total_bytes = image_bytes + (uint32_t)kTailGuard;
    uint8_t *base = (uint8_t *)GetPixBaseAddr(dpm);
    Rect sr = {3, 5, 35, 77};
    Rect dr = {4, 4, 36, 76};
    Rect cr = {8, 8, 32, 72};
    RGBColor black = {0, 0, 0};
    RGBColor white = {0xFFFF, 0xFFFF, 0xFFFF};
    uint32_t o;
    uint32_t untouched_roi_bytes = 0u, pad_bad = 0u, guard_bad = 0u, tail_bad = 0u;
    uint64_t roi_h = 14695981039346656037ULL;
    short qd_err;

    for (o = 0; o < total_bytes; ++o) base[o] = sentinel_byte(o);

    GetGWorld(&saved_port, &saved_gd);
    SetGWorld(dst, NULL);
    (**dpm).rowBytes = (short)((orig_rb & 0xC000) | (c->row_bytes & 0x3FFF));
    SetRect(&(**dpm).bounds, 0, 0, c->width, c->height);
    dst->portRect = (**dpm).bounds;
    RectRgn(dst->visRgn, &(**dpm).bounds);
    ClipRect(&cr);
    RGBForeColor(&black);
    RGBBackColor(&white);

    CopyBits((BitMap *)*spm, (BitMap *)*dpm, &sr, &dr, srcXor, NULL);
    qd_err = QDError();
    SetGWorld(saved_port, saved_gd);

    for (o = 0; o < image_bytes; ++o) {
        int y = (int)(o / rb);
        uint32_t col = o % rb;
        if (col >= (uint32_t)c->width * 4u) {
            if (base[o] != sentinel_byte(o)) ++pad_bad;
        } else if (y >= 8 && y < 32 && (int)(col / 4u) >= 8 && (int)(col / 4u) < 72) {
            roi_h = fnv1a_byte(roi_h, base[o]);
            /* Only count RGB channels (bytes 1..3); byte 0 is unused pad in 32-bit RGBDirect. */
            if ((col & 3u) != 0u && base[o] == sentinel_byte(o)) ++untouched_roi_bytes;
        } else {
            if (base[o] != sentinel_byte(o)) ++guard_bad;
        }
    }
    for (o = image_bytes; o < total_bytes; ++o) {
        if (base[o] != sentinel_byte(o)) ++tail_bad;
    }
    (**dpm).rowBytes = orig_rb;
    (**dpm).bounds = orig_bounds;

    /* If srcXor ran 0x or 2x, all 4608 RGB bytes would equal their pre-call sentinel. */
    jline(j, "unsupported.srcxor.qd_error=%d", (int)qd_err);
    jline(j, "unsupported.srcxor.roi_fnv=0x%08lx%08lx", (unsigned long)(roi_h >> 32), (unsigned long)(roi_h & 0xFFFFFFFFu));
    jline(j, "unsupported.srcxor.roi_rgb_same_as_sentinel=%lu", (unsigned long)untouched_roi_bytes);
    jline(j, "unsupported.srcxor.pad_bad=%lu", (unsigned long)pad_bad);
    jline(j, "unsupported.srcxor.guard_bad=%lu", (unsigned long)guard_bad);
    jline(j, "unsupported.srcxor.tail_bad=%lu", (unsigned long)tail_bad);
    if (qd_err != 0 || untouched_roi_bytes > 200u || pad_bad != 0u || guard_bad != 0u || tail_bad != 0u) {
        *all_ok = false;
    }
}

/* Unsupported input 2: sub-threshold small rect (7x7 = 49 px < 64 px kMinAccelPixels). */
static void run_unsupported_small(Journal *j, GWorldPtr src, GWorldPtr dst, Boolean *all_ok)
{
    const CaseSpec small_case = {"small49", 80, 40, 336, 10, 10, 17, 17, 10, 10, 17, 17, 4, 2};
    (void)run_offscreen_case(j, &small_case, src, dst, 1, all_ok);
}

/* Unsupported input 3: non-rectangular oval RgnHandle clip (SHAPE decline). */
static void run_unsupported_oval_clip(Journal *j, GWorldPtr src, GWorldPtr dst, Boolean *all_ok)
{
    const CaseSpec *c = &kCases[0];
    PixMapHandle spm = GetGWorldPixMap(src);
    PixMapHandle dpm = GetGWorldPixMap(dst);
    CGrafPtr saved_port = NULL;
    GDHandle saved_gd = NULL;
    short orig_rb = (**dpm).rowBytes;
    Rect orig_bounds = (**dpm).bounds;
    uint32_t rb = (uint32_t)c->row_bytes;
    uint32_t image_bytes = (uint32_t)c->height * rb;
    uint32_t total_bytes = image_bytes + (uint32_t)kTailGuard;
    uint8_t *base = (uint8_t *)GetPixBaseAddr(dpm);
    Rect sr = {3, 5, 35, 77};
    Rect dr = {4, 4, 36, 76};
    Rect oval_r = {8, 8, 32, 72};
    RGBColor black = {0, 0, 0};
    RGBColor white = {0xFFFF, 0xFFFF, 0xFFFF};
    RgnHandle oval = NewRgn();
    uint32_t o;
    uint32_t pad_bad = 0u, tail_bad = 0u;
    uint64_t img_h;
    short qd_err;

    for (o = 0; o < total_bytes; ++o) base[o] = sentinel_byte(o);

    GetGWorld(&saved_port, &saved_gd);
    SetGWorld(dst, NULL);
    (**dpm).rowBytes = (short)((orig_rb & 0xC000) | (c->row_bytes & 0x3FFF));
    SetRect(&(**dpm).bounds, 0, 0, c->width, c->height);
    dst->portRect = (**dpm).bounds;
    RectRgn(dst->visRgn, &(**dpm).bounds);
    OpenRgn();
    FrameOval(&oval_r);
    CloseRgn(oval);
    SetClip(oval);
    RGBForeColor(&black);
    RGBBackColor(&white);

    CopyBits((BitMap *)*spm, (BitMap *)*dpm, &sr, &dr, srcCopy, NULL);
    qd_err = QDError();
    DisposeRgn(oval);
    SetGWorld(saved_port, saved_gd);

    img_h = fnv1a_bytes(base, image_bytes);
    for (o = 0; o < image_bytes; ++o) {
        if ((o % rb) >= (uint32_t)c->width * 4u && base[o] != sentinel_byte(o)) ++pad_bad;
    }
    for (o = image_bytes; o < total_bytes; ++o) {
        if (base[o] != sentinel_byte(o)) ++tail_bad;
    }
    (**dpm).rowBytes = orig_rb;
    (**dpm).bounds = orig_bounds;

    jline(j, "unsupported.oval_clip.qd_error=%d", (int)qd_err);
    jline(j, "unsupported.oval_clip.img_fnv=0x%08lx%08lx", (unsigned long)(img_h >> 32), (unsigned long)(img_h & 0xFFFFFFFFu));
    jline(j, "unsupported.oval_clip.pad_bad=%lu", (unsigned long)pad_bad);
    jline(j, "unsupported.oval_clip.tail_bad=%lu", (unsigned long)tail_bad);
    if (qd_err != 0 || pad_bad != 0u || tail_bad != 0u) *all_ok = false;
}

/* On-screen RAM->BAR0 CopyBits burst (100 x 100x50 = 500,000 px) + on-screen oval clip + srcXor. */
static void run_onscreen_burst(Journal *j, GWorldPtr src, Boolean *all_ok)
{
    Rect wr = {80, 60, 80 + kWinH, 60 + kWinW};
    WindowPtr w = NewCWindow(NULL, &wr, (ConstStringPtr)"\014AnchorB Work",
                             true, 4, (WindowPtr)-1L, false, 0);
    PixMapHandle spm = GetGWorldPixMap(src);
    Rect full_r = {0, 0, kWinH, kWinW};
    Rect inner_r = {kWinGuard, kWinGuard, kWinH - kWinGuard, kWinW - kWinGuard};
    Rect sr = {0, 0, 50, 100};
    Rect dr_copy = {kWinGuard + 4, kWinGuard + 4, kWinGuard + 54, kWinGuard + 104};
    Rect dr_small = {kWinGuard + 60, kWinGuard + 4, kWinGuard + 67, kWinGuard + 11};
    Rect sr_small = {0, 0, 7, 7};
    Rect dr_xor = {kWinGuard + 60, kWinGuard + 20, kWinGuard + 100, kWinGuard + 100};
    Rect sr_xor = {0, 0, 40, 80};
    RGBColor guard_c = {0xD9D9, 0x1E1E, 0x8585};
    RGBColor black = {0, 0, 0};
    RGBColor white = {0xFFFF, 0xFFFF, 0xFFFF};
    RgnHandle oval = NewRgn();
    int i;
    short qd_err = 0;

    if (w == NULL) {
        *all_ok = false;
        return;
    }
    SetPort(w);
    ClipRect(&full_r);
    RGBForeColor(&guard_c);
    PaintRect(&full_r);

    ClipRect(&inner_r);
    RGBForeColor(&black);
    RGBBackColor(&white);
    for (i = 0; i < kOnscreenIters; ++i) {
        CopyBits((BitMap *)*spm, &w->portBits, &sr, &dr_copy, srcCopy, NULL);
    }
    /* On-screen unsupported calls hitting NQD_bitblt_hook_ctx directly: */
    CopyBits((BitMap *)*spm, &w->portBits, &sr_small, &dr_small, srcCopy, NULL);
    CopyBits((BitMap *)*spm, &w->portBits, &sr_xor, &dr_xor, srcXor, NULL);
    OpenRgn();
    FrameOval(&dr_copy);
    CloseRgn(oval);
    SetClip(oval);
    CopyBits((BitMap *)*spm, &w->portBits, &sr, &dr_copy, srcCopy, NULL);
    qd_err = QDError();
    DisposeRgn(oval);
    DisposeWindow(w);

    jline(j, "onscreen.iters=%d", kOnscreenIters);
    jline(j, "onscreen.pixels_per_iter=%d", 100 * 50);
    jline(j, "onscreen.qd_error=%d", (int)qd_err);
    if (qd_err != 0) *all_ok = false;
}

static void hold_result_window(Boolean ok)
{
    Rect r = {60, 40, 120, 320};
    WindowPtr w = NewCWindow(NULL, &r,
                             ok ? (ConstStringPtr)"\014AnchorB Done"
                                : (ConstStringPtr)"\014AnchorB Fail",
                             true, 4, (WindowPtr)-1L, false, 0);
    unsigned long deadline = TickCount() + kHoldTicks;

    while ((long)(TickCount() - deadline) < 0) {
        EventRecord ev;
        if (WaitNextEvent(everyEvent, &ev, 6, NULL)) {
            if (ev.what == keyDown || ev.what == autoKey || ev.what == mouseDown) break;
            if (ev.what == updateEvt) {
                BeginUpdate((WindowPtr)ev.message);
                EndUpdate((WindowPtr)ev.message);
            }
        }
    }
    if (w != NULL) DisposeWindow(w);
}

int main(void)
{
    Journal j;
    GWorldPtr src = NULL;
    GWorldPtr dst = NULL;
    Rect src_r = {0, 0, kSrcH, kSrcW};
    Rect dst_r = {0, 0, kDstGwH, kDstGwW};
    char mode[64];
    Boolean all_ok = true;
    QDErr gw_err;
    int i;

    InitGraf(&qd.thePort);
    InitFonts();
    InitWindows();
    InitMenus();
    TEInit();
    InitDialogs(NULL);
    InitCursor();

    read_mode_token(mode, sizeof mode);
    if (!journal_open(&j)) {
        hold_result_window(false);
        return 1;
    }

    jline(&j, "schema=%s", PROBE_SCHEMA);
    jline(&j, "mode=%s", mode);
    jline(&j, "probe_status=started");
    jline(&j, "ticks_start=%lu", (unsigned long)TickCount());
    {
        LONGINT sysv = 0;
        if (Gestalt('sysv', &sysv) == noErr) {
            jline(&j, "os_version=0x%04lx", (unsigned long)(uint32_t)sysv);
        }
    }

    gw_err = NewGWorld(&src, 32, &src_r, NULL, NULL, 0);
    if (gw_err == noErr) gw_err = NewGWorld(&dst, 32, &dst_r, NULL, NULL, 0);
    if (gw_err != noErr || src == NULL || dst == NULL || !fill_source(src) ||
        !LockPixels(GetGWorldPixMap(dst))) {
        jline(&j, "gworld_error=%d", (int)gw_err);
        all_ok = false;
    } else {
        for (i = 0; i < kCaseCount; ++i) {
            (void)run_offscreen_case(&j, &kCases[i], src, dst, kOffscreenIters, &all_ok);
        }
        if (strcmp(mode, "offscreen_only") != 0) {
            run_unsupported_srcxor(&j, src, dst, &all_ok);
            run_unsupported_small(&j, src, dst, &all_ok);
            run_unsupported_oval_clip(&j, src, dst, &all_ok);
            run_onscreen_burst(&j, src, &all_ok);
        }
    }

    if (dst != NULL) DisposeGWorld(dst);
    if (src != NULL) DisposeGWorld(src);

    jline(&j, "ticks_end=%lu", (unsigned long)TickCount());
    jline(&j, "self_check=%s", all_ok ? "pass" : "fail");
    jline(&j, "probe_status=%s", !j.io_failed ? "complete" : "incomplete");
    journal_close(&j);
    hold_result_window(all_ok && !j.io_failed);
    return (all_ok && !j.io_failed) ? 0 : 1;
}
