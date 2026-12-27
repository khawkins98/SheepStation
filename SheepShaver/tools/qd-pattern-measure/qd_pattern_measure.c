/*
 * qd_pattern_measure.c - Issue #205 Section 4 QuickDraw patterned-fill probe.
 *
 * Clean-room PowerPC Mac OS 9.2.2 drawing-app workload measuring guest QuickDraw
 * execution cost and pixel equivalence across:
 *   - Solid patCopy controls (tiny/small/medium/large)
 *   - 1-bit Pattern fills (patCopy across tiny/small/medium/large; patOr, patXor,
 *     notPatCopy at medium)
 *   - Color PixPat fills (32-bit 8x8 multi-color patType=1 patCopy across
 *     small/medium/large + patXor at medium; MakeRGBPat patType=2 at medium)
 *   - No-op timer calibration control
 *
 * Portability contract: uses only documented Mac OS 9 Toolbox (Multiverse.h),
 * InterfaceLib (Microseconds), NameRegistryLib, and standard libc. Contains zero
 * SheepStation testbench headers, low-memory signatures, emulator opcodes, or
 * inline assembly.
 *
 * Handshake with run_qd_pattern_measure_922.py:
 *   1. Opens 576x360 window titled "QD Pattern Ready" inside 640x480 safe area,
 *      paints 16-px sentinel outer guard ring, runs 1-pixel NEG_CONTROL check,
 *      validates updateRgn, and parks in WaitNextEvent until host snapshots
 *      startup counters and sends 'g'.
 *   2. Changes title to "QD Pattern Running", executes all cases x 5 repeats
 *      timed with Microseconds() and TickCount(), checks guard ring and pixel
 *      FNV-1a digests after each case, commits TestOut:qd_pattern_measure.txt,
 *      and changes title to "QD Pattern Done" (or "QD Pattern Fail").
 *   3. Parks in WaitNextEvent until host stops phase counters and sends 'q'.
 */
#include <Multiverse.h>

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* Apple Universal Interfaces 3.4 InterfaceLib Microseconds() C ABI. */
typedef struct PmUnsignedWide {
    uint32_t hi;
    uint32_t lo;
} PmUnsignedWide;
extern void Microseconds(PmUnsignedWide *microTickCount);

/* Apple Universal Interfaces 3.4 NameRegistry.h C ABI (NameRegistryLib). */
typedef int32_t PmOSStatus;
typedef struct PmRegEntryID {
    uint32_t contents[4];
} PmRegEntryID;
typedef uint32_t PmRegPropertyValueSize;
extern PmOSStatus RegistryEntryIDInit(PmRegEntryID *id);
extern PmOSStatus RegistryEntryIDDispose(PmRegEntryID *id);
extern PmOSStatus RegistryCStrEntryLookup(const PmRegEntryID *searchPointID,
                                          const char *pathName,
                                          PmRegEntryID *foundEntry);
extern PmOSStatus RegistryPropertyGet(const PmRegEntryID *entryID,
                                      const char *propertyName,
                                      void *propertyValue,
                                      PmRegPropertyValueSize *propertySize);

#define OUTPUT_NAME "qd_pattern_measure.txt"

enum {
    kWinTop = 44,
    kWinLeft = 32,
    kWinW = 576,
    kWinH = 360,
    kGuardPx = 16,
    kGuardRgb = 0x00D91E85u,
    kRepeats = 5u,
    kCapsMagic = 0x53534443u, /* 'SSDC' */
    kCapsAccelBits = 0x00000018u,
    kStartWaitTicks = 3600u,
    kQuitWaitTicks = 1800u
};

/* ---- plain File Manager journal ---- */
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

static OSErr output_spec(const char *filename, FSSpec *out)
{
    unsigned char pname[256];
    short vref = 0;

    pstr_from_cstr(filename, pname);
    if (find_volume_named("TestOut", &vref)) {
        return FSMakeFSSpec(vref, 2L, pname, out);
    }
    {
        ProcessSerialNumber psn = {0, kCurrentProcess};
        ProcessInfoRec info;
        FSSpec app_spec;
        memset(&info, 0, sizeof info);
        info.processInfoLength = sizeof info;
        info.processAppSpec = &app_spec;
        if (GetProcessInformation(&psn, &info) == noErr) {
            return FSMakeFSSpec(app_spec.vRefNum, app_spec.parID, pname, out);
        }
    }
    return FSMakeFSSpec(0, 0, pname, out);
}

static Boolean journal_open(Journal *j, const char *filename)
{
    FSSpec spec;
    OSErr err;

    memset(j, 0, sizeof *j);
    err = output_spec(filename, &spec);
    if (err != noErr && err != fnfErr) {
        return false;
    }
    err = FSpCreate(&spec, 'NSPM', 'TEXT', smSystemScript);
    if (err != noErr && err != dupFNErr) {
        return false;
    }
    err = FSpOpenDF(&spec, fsRdWrPerm, &j->refnum);
    if (err != noErr) {
        return false;
    }
    (void)SetEOF(j->refnum, 0);
    j->vrefnum = spec.vRefNum;
    j->open = true;
    return true;
}

static void journal_flush(Journal *j)
{
    if (j->open) {
        (void)FlushVol(NULL, j->vrefnum);
    }
}

static void journal_line(Journal *j, const char *fmt, ...)
{
    char buf[768];
    va_list ap;
    int n;
    LONGINT cnt;

    if (!j->open) {
        return;
    }
    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof buf - 2u, fmt, ap);
    va_end(ap);
    if (n < 0) {
        return;
    }
    if ((size_t)n > sizeof buf - 2u) {
        n = (int)(sizeof buf - 2u);
    }
    buf[n++] = '\n';
    buf[n] = '\0';
    cnt = (LONGINT)n;
    if (FSWrite(j->refnum, &cnt, buf) != noErr) {
        j->io_failed = true;
    }
    journal_flush(j);
}

static void journal_close(Journal *j)
{
    if (!j->open) {
        return;
    }
    journal_flush(j);
    (void)FSClose(j->refnum);
    j->open = false;
}

/* ---- timing and pixel digest helpers ---- */
static uint64_t now_microseconds(void)
{
    PmUnsignedWide u = {0u, 0u};
    Microseconds(&u);
    return (((uint64_t)u.hi) << 32) | (uint64_t)u.lo;
}

static uint64_t fnv1a_u32(uint64_t h, uint32_t v)
{
    h ^= (uint64_t)((v >> 24) & 0xffu);
    h *= 1099511628211ULL;
    h ^= (uint64_t)((v >> 16) & 0xffu);
    h *= 1099511628211ULL;
    h ^= (uint64_t)((v >> 8) & 0xffu);
    h *= 1099511628211ULL;
    h ^= (uint64_t)(v & 0xffu);
    h *= 1099511628211ULL;
    return h;
}

static void rgb_from_u24(uint32_t rgb24, RGBColor *out)
{
    uint16_t r8 = (uint16_t)((rgb24 >> 16) & 0xffu);
    uint16_t g8 = (uint16_t)((rgb24 >> 8) & 0xffu);
    uint16_t b8 = (uint16_t)(rgb24 & 0xffu);
    out->red = (uint16_t)((r8 << 8) | r8);
    out->green = (uint16_t)((g8 << 8) | g8);
    out->blue = (uint16_t)((b8 << 8) | b8);
}

static void digest_window(const uint8_t *fb_base, uint32_t stride,
                          int win_scr_x, int win_scr_y,
                          uint64_t *out_rgb24, uint64_t *out_raw32,
                          uint32_t *out_guard_px, uint32_t *out_guard_bad)
{
    uint64_t h_rgb = 14695981039346656037ULL;
    uint64_t h_raw = 14695981039346656037ULL;
    uint32_t g_px = 0u, g_bad = 0u;
    int x, y;

    for (y = 0; y < kWinH; ++y) {
        const uint32_t *row = (const uint32_t *)(
            fb_base + (uint32_t)(win_scr_y + y) * stride +
            (uint32_t)win_scr_x * 4u);
        for (x = 0; x < kWinW; ++x) {
            uint32_t raw = row[x];
            uint32_t rgb = raw & 0x00FFFFFFu;
            h_rgb = fnv1a_u32(h_rgb, rgb);
            h_raw = fnv1a_u32(h_raw, raw);
            if (x < kGuardPx || x >= kWinW - kGuardPx ||
                y < kGuardPx || y >= kWinH - kGuardPx) {
                ++g_px;
                if (rgb != kGuardRgb) {
                    ++g_bad;
                }
            }
        }
    }
    *out_rgb24 = h_rgb;
    *out_raw32 = h_raw;
    *out_guard_px = g_px;
    *out_guard_bad = g_bad;
}

static Boolean wait_for_key_char(WindowPtr window, char lo, char hi,
                                 unsigned long timeout_ticks)
{
    unsigned long deadline = TickCount() + timeout_ticks;
    while ((long)(TickCount() - deadline) < 0) {
        EventRecord ev;
        if (WaitNextEvent(everyEvent, &ev, 4, NULL)) {
            if (ev.what == updateEvt) {
                WindowPtr w = (WindowPtr)ev.message;
                BeginUpdate(w);
                EndUpdate(w);
                SetPort(window);
            } else if (ev.what == keyDown || ev.what == autoKey) {
                char ch = (char)(ev.message & charCodeMask);
                if (ch == lo || ch == hi) {
                    return true;
                }
            }
        }
    }
    return false;
}

static void emit_route_witness(Journal *j)
{
    PmRegEntryID video;
    char model[64];
    uint32_t caps[4] = {0u, 0u, 0u, 0u};
    PmRegPropertyValueSize sz;
    PmOSStatus st;
    const char *route = "unknown";

    memset(model, 0, sizeof model);
    (void)RegistryEntryIDInit(&video);
    st = RegistryCStrEntryLookup(NULL, "Devices:device-tree:pci:video", &video);
    if (st == noErr) {
        sz = sizeof model - 1u;
        (void)RegistryPropertyGet(&video, "model", model, &sz);
        sz = sizeof caps;
        if (RegistryPropertyGet(&video, "SheepStation,display-caps", caps, &sz) == noErr &&
            sz == 16u && caps[0] == kCapsMagic) {
            route = ((caps[2] & kCapsAccelBits) == kCapsAccelBits)
                        ? "sheepstation-accelerated"
                        : "sheepstation-guest-fallback";
        } else if (strcmp(model, "NewSheep Virtual Display") == 0) {
            route = "standard-unaccelerated";
        }
    }
    (void)RegistryEntryIDDispose(&video);
    journal_line(j, "INFO ROUTE route=%s model=%s features=0x%08lx",
                 route, model[0] ? model : "unavailable", (unsigned long)caps[2]);
}

/*
 * Build a deterministic 8x8 32-bit direct-color PixPat (patType=1) using a
 * 32-bit GWorld PixMap template so pmTable/ctSeed/pixelType match Mac OS 9's
 * native direct-color PixMap ABI.
 */
static PixPatHandle make_color_pixpat_8x8(void)
{
    static const uint32_t kTileColors[4] = {
        0x002B5B84u, 0x00D8A438u, 0x004A8C60u, 0x00C24B3Au
    };
    Rect r8 = {0, 0, 8, 8};
    GWorldPtr tmpl_gw = NULL;
    PixPatHandle pp = NULL;
    PixMapHandle src_pm, dst_pm;
    CTabHandle dup_ct = NULL;
    Handle data_h;
    uint32_t *dst_px;
    int x, y;

    if (NewGWorld(&tmpl_gw, 32, &r8, NULL, NULL, 0) != noErr || tmpl_gw == NULL) {
        return NULL;
    }
    pp = NewPixPat();
    if (pp == NULL || (**pp).patMap == NULL || (**pp).patData == NULL) {
        if (pp != NULL) {
            DisposePixPat(pp);
        }
        DisposeGWorld(tmpl_gw);
        return NULL;
    }

    src_pm = GetGWorldPixMap(tmpl_gw);
    dst_pm = (**pp).patMap;
    if ((**src_pm).pmTable != NULL) {
        Handle ct_copy = (Handle)(**src_pm).pmTable;
        if (HandToHand(&ct_copy) == noErr) {
            dup_ct = (CTabHandle)ct_copy;
        }
    }
    if ((**dst_pm).pmTable != NULL && dup_ct != NULL) {
        DisposeCTable((**dst_pm).pmTable);
    }

    (**pp).patType = 1;
    (**dst_pm).baseAddr = NULL;
    (**dst_pm).rowBytes = (short)((8 * 4) | 0x8000);
    (**dst_pm).bounds = r8;
    (**dst_pm).pmVersion = (**src_pm).pmVersion;
    (**dst_pm).packType = 0;
    (**dst_pm).packSize = 0;
    (**dst_pm).hRes = (**src_pm).hRes;
    (**dst_pm).vRes = (**src_pm).vRes;
    (**dst_pm).pixelType = (**src_pm).pixelType;
    (**dst_pm).pixelSize = 32;
    (**dst_pm).cmpCount = (**src_pm).cmpCount;
    (**dst_pm).cmpSize = (**src_pm).cmpSize;
    if (dup_ct != NULL) {
        (**dst_pm).pmTable = dup_ct;
    }

    data_h = (**pp).patData;
    SetHandleSize(data_h, 8 * 8 * 4);
    if (GetHandleSize(data_h) != 8 * 8 * 4) {
        DisposePixPat(pp);
        DisposeGWorld(tmpl_gw);
        return NULL;
    }
    HLock(data_h);
    dst_px = (uint32_t *)(*data_h);
    for (y = 0; y < 8; ++y) {
        for (x = 0; x < 8; ++x) {
            unsigned idx = (unsigned)(((x >> 1) + (y >> 1)) & 3);
            uint32_t c = kTileColors[idx];
            if (((x ^ y) & 1) != 0) {
                c = (c & 0x00FEFEFEu) >> 1;
            }
            dst_px[y * 8 + x] = c;
        }
    }
    HUnlock(data_h);
    PixPatChanged(pp);
    DisposeGWorld(tmpl_gw);
    return pp;
}

typedef enum CaseKind {
    CASE_NOOP = 0,
    CASE_SOLID_PATCOPY,
    CASE_PAT1_PATCOPY,
    CASE_PAT1_PATOR,
    CASE_PAT1_PATXOR,
    CASE_PAT1_NOTPATCOPY,
    CASE_PIXPAT_COLOR_PATCOPY,
    CASE_PIXPAT_COLOR_PATXOR,
    CASE_PIXPAT_RGB_PATCOPY
} CaseKind;

typedef struct MeasureCase {
    const char *name;
    const char *pat_class;
    const char *mode_name;
    const char *size_bucket;
    CaseKind kind;
    short w;
    short h;
    unsigned ops_per_rep;
} MeasureCase;

static const MeasureCase kCases[] = {
    {"noop_control",              "noop",         "none",       "none",   CASE_NOOP,                 0,   0, 256u},
    {"solid_patcopy_tiny",        "solid",        "patCopy",    "tiny",   CASE_SOLID_PATCOPY,        7,   7, 512u},
    {"solid_patcopy_small",       "solid",        "patCopy",    "small",  CASE_SOLID_PATCOPY,       16,  16, 512u},
    {"solid_patcopy_medium",      "solid",        "patCopy",    "medium", CASE_SOLID_PATCOPY,       64,  64, 256u},
    {"solid_patcopy_large",       "solid",        "patCopy",    "large",  CASE_SOLID_PATCOPY,      256, 192,  64u},
    {"pat1_patcopy_tiny",         "pat1",         "patCopy",    "tiny",   CASE_PAT1_PATCOPY,         7,   7, 512u},
    {"pat1_patcopy_small",        "pat1",         "patCopy",    "small",  CASE_PAT1_PATCOPY,        16,  16, 512u},
    {"pat1_patcopy_medium",       "pat1",         "patCopy",    "medium", CASE_PAT1_PATCOPY,        64,  64, 256u},
    {"pat1_patcopy_large",        "pat1",         "patCopy",    "large",  CASE_PAT1_PATCOPY,       256, 192,  64u},
    {"pat1_pator_medium",         "pat1",         "patOr",      "medium", CASE_PAT1_PATOR,          64,  64, 256u},
    {"pat1_patxor_medium",        "pat1",         "patXor",     "medium", CASE_PAT1_PATXOR,         64,  64, 256u},
    {"pat1_notpatcopy_medium",    "pat1",         "notPatCopy", "medium", CASE_PAT1_NOTPATCOPY,     64,  64, 256u},
    {"pixpat_color_patcopy_small","pixpat_color", "patCopy",    "small",  CASE_PIXPAT_COLOR_PATCOPY,16,  16, 512u},
    {"pixpat_color_patcopy_medium","pixpat_color","patCopy",    "medium", CASE_PIXPAT_COLOR_PATCOPY,64,  64, 256u},
    {"pixpat_color_patcopy_large","pixpat_color", "patCopy",    "large",  CASE_PIXPAT_COLOR_PATCOPY,256, 192,  64u},
    {"pixpat_rgb_patcopy_medium", "pixpat_rgb",   "patCopy",    "medium", CASE_PIXPAT_RGB_PATCOPY,  64,  64, 256u},
    {"pixpat_color_patxor_medium","pixpat_color", "patXor",     "medium", CASE_PIXPAT_COLOR_PATXOR, 64,  64, 256u},
};
enum { kCaseCount = (int)(sizeof kCases / sizeof kCases[0]) };

int main(void)
{
    Journal journal;
    Rect win_bounds = {kWinTop, kWinLeft, kWinTop + kWinH, kWinLeft + kWinW};
    Rect full_port = {0, 0, kWinH, kWinW};
    Rect inner = {kGuardPx, kGuardPx, kWinH - kGuardPx, kWinW - kGuardPx};
    Pattern diag_pat = {{0xAAu, 0x55u, 0x99u, 0x66u, 0xCCu, 0x33u, 0xAAu, 0x55u}};
    RGBColor guard_c, fg_a, bg_a, fg_b, bg_b, canvas_bg, dither_c;
    WindowPtr window;
    GDHandle dev;
    PixMapHandle pix;
    const uint8_t *fb_base;
    uint32_t stride;
    int depth, mode_w, mode_h;
    Point win_origin;
    PixPatHandle color_pp = NULL;
    PixPatHandle rgb_pp = NULL;
    Boolean all_ok = true;
    int ci;

    InitGraf(&qd.thePort);
    InitFonts();
    InitWindows();
    InitMenus();
    TEInit();
    InitDialogs(NULL);
    InitCursor();

    if (!journal_open(&journal, OUTPUT_NAME)) {
        return 1;
    }
    journal_line(&journal, "BEGIN qd_pattern_measure repeats=%u cases=%d",
                 (unsigned)kRepeats, kCaseCount);
    emit_route_witness(&journal);

    window = NewCWindow(NULL, &win_bounds, "\pQD Pattern Ready", true,
                        documentProc, (WindowPtr)-1, false, 0);
    if (!window) {
        journal_line(&journal, "FAIL WINDOW create");
        journal_close(&journal);
        return 2;
    }
    SelectWindow(window);
    SetPort(window);

    dev = GetMainDevice();
    if (!dev || !(**dev).gdPMap) {
        journal_line(&journal, "FAIL GDEVICE missing");
        DisposeWindow(window);
        journal_close(&journal);
        return 3;
    }
    pix = (**dev).gdPMap;
    depth = (int)(**pix).pixelSize;
    mode_w = (int)((**dev).gdRect.right - (**dev).gdRect.left);
    mode_h = (int)((**dev).gdRect.bottom - (**dev).gdRect.top);
    stride = (uint32_t)((**pix).rowBytes & 0x3FFFu);
    fb_base = (const uint8_t *)(**pix).baseAddr;
    win_origin.h = 0;
    win_origin.v = 0;
    LocalToGlobal(&win_origin);

    journal_line(&journal,
                 "INFO MODE depth=%d mode=%dx%d rowBytes=%lu baseAddr=0x%08lx win_origin=(%d,%d)",
                 depth, mode_w, mode_h, (unsigned long)stride,
                 (unsigned long)(uintptr_t)fb_base, (int)win_origin.h, (int)win_origin.v);

    if (depth != 32 || fb_base == NULL) {
        journal_line(&journal, "FAIL MODE require_32bit depth=%d", depth);
        DisposeWindow(window);
        journal_close(&journal);
        return 4;
    }

    color_pp = make_color_pixpat_8x8();
    rgb_pp = NewPixPat();
    if (color_pp == NULL || rgb_pp == NULL) {
        journal_line(&journal, "FAIL PIXPAT alloc");
        if (color_pp) DisposePixPat(color_pp);
        if (rgb_pp) DisposePixPat(rgb_pp);
        DisposeWindow(window);
        journal_close(&journal);
        return 5;
    }
    dither_c.red = 0x3A3Au;
    dither_c.green = 0x7C7Cu;
    dither_c.blue = 0xC4C4u;
    MakeRGBPat(rgb_pp, &dither_c);

    /* Paint sentinel guard ring + baseline canvas. */
    rgb_from_u24(kGuardRgb, &guard_c);
    rgb_from_u24(0x00182436u, &canvas_bg);
    rgb_from_u24(0x002468ACu, &fg_a);
    rgb_from_u24(0x00E8D4A0u, &bg_a);
    rgb_from_u24(0x00C03848u, &fg_b);
    rgb_from_u24(0x00203040u, &bg_b);

    PenNormal();
    ClipRect(&full_port);
    RGBForeColor(&guard_c);
    PaintRect(&full_port);

    /* Mandatory 1-pixel mismatch negative control before waiting for 'g'. */
    {
        Rect neg_r = {20, 20, 28, 28};
        RGBColor white = {0xFFFF, 0xFFFF, 0xFFFF};
        RGBColor px = {0, 0, 0};
        Boolean mismatch_rej, exact_ok;
        uint64_t r24, raw32;
        uint32_t gpx, gbad;

        RGBForeColor(&white);
        PaintRect(&neg_r);
        GetCPixel(24, 24, &px);
        mismatch_rej = !(px.red == 0 && px.green == 0 && px.blue == 0);
        exact_ok = (px.red == 0xFFFF && px.green == 0xFFFF && px.blue == 0xFFFF);
        digest_window(fb_base, stride, win_origin.h, win_origin.v, &r24, &raw32, &gpx, &gbad);
        if (!mismatch_rej || !exact_ok || gbad != 0u) {
            journal_line(&journal, "FAIL NEG_CONTROL mismatch=%d exact=%d guard_bad=%lu",
                         (int)mismatch_rej, (int)exact_ok, (unsigned long)gbad);
            all_ok = false;
        } else {
            journal_line(&journal, "PASS NEG_CONTROL mismatch_rejected=1 exact_accepted=1 guard_pixels=%lu guard_bad=0",
                         (unsigned long)gpx);
        }
    }

    RGBForeColor(&canvas_bg);
    PaintRect(&inner);
    ValidRect(&full_port);

    /* Park until host snapshots startup counters and sends 'g'. */
    if (!wait_for_key_char(window, 'g', 'G', kStartWaitTicks)) {
        journal_line(&journal, "FAIL HANDSHAKE start_timeout");
        DisposePixPat(color_pp);
        DisposePixPat(rgb_pp);
        DisposeWindow(window);
        journal_close(&journal);
        return 6;
    }
    SetWTitle(window, "\pQD Pattern Running");
    SetPort(window);

    for (ci = 0; ci < kCaseCount; ++ci) {
        const MeasureCase *mc = &kCases[ci];
        uint64_t rep_us[kRepeats];
        unsigned long rep_ticks[kRepeats];
        uint64_t r24 = 0, raw32 = 0;
        uint32_t gpx = 0, gbad = 0;
        unsigned rep, i;
        volatile uint32_t noop_sink = 0u;

        /* Reset inner canvas deterministically before each case so patOr/patXor
         * always operate on identical starting pixels across arms. */
        PenNormal();
        ClipRect(&inner);
        RGBForeColor(&canvas_bg);
        PaintRect(&inner);

        for (rep = 0u; rep < kRepeats; ++rep) {
            uint64_t t0_us = now_microseconds();
            unsigned long t0_tk = TickCount();

            if (mc->kind == CASE_NOOP) {
                for (i = 0u; i < mc->ops_per_rep; ++i) {
                    noop_sink += (uint32_t)(i ^ rep);
                }
            } else {
                short max_dx = (short)(kWinW - 2 * kGuardPx - mc->w);
                short max_dy = (short)(kWinH - 2 * kGuardPx - mc->h);

                if (mc->kind == CASE_PAT1_PATOR) {
                    PenNormal();
                    PenMode(patOr);
                    PenPat(&qd.dkGray);
                } else if (mc->kind == CASE_PAT1_PATXOR) {
                    PenNormal();
                    PenMode(patXor);
                    PenPat(&qd.gray);
                } else if (mc->kind == CASE_PAT1_NOTPATCOPY) {
                    PenNormal();
                    PenMode(notPatCopy);
                    PenPat(&diag_pat);
                } else if (mc->kind == CASE_PIXPAT_COLOR_PATXOR) {
                    PenNormal();
                    PenMode(patXor);
                    PenPixPat(color_pp);
                } else {
                    PenNormal();
                }

                for (i = 0u; i < mc->ops_per_rep; ++i) {
                    short ox = (max_dx > 0) ? (short)((i * 19u + rep * 7u) % (unsigned)(max_dx + 1)) : 0;
                    short oy = (max_dy > 0) ? (short)((i * 13u + rep * 5u) % (unsigned)(max_dy + 1)) : 0;
                    Rect r;
                    r.left = (short)(inner.left + ox);
                    r.top = (short)(inner.top + oy);
                    r.right = (short)(r.left + mc->w);
                    r.bottom = (short)(r.top + mc->h);

                    if ((i & 1u) == 0u) {
                        RGBForeColor(&fg_a);
                        RGBBackColor(&bg_a);
                    } else {
                        RGBForeColor(&fg_b);
                        RGBBackColor(&bg_b);
                    }

                    switch (mc->kind) {
                    case CASE_SOLID_PATCOPY:
                        PaintRect(&r);
                        break;
                    case CASE_PAT1_PATCOPY:
                        if (mc->w == 64) {
                            FillRect(&r, &diag_pat);
                        } else if (mc->w == 256) {
                            FillRect(&r, &qd.ltGray);
                        } else {
                            FillRect(&r, &qd.gray);
                        }
                        break;
                    case CASE_PAT1_PATOR:
                    case CASE_PAT1_PATXOR:
                    case CASE_PAT1_NOTPATCOPY:
                    case CASE_PIXPAT_COLOR_PATXOR:
                        PaintRect(&r);
                        break;
                    case CASE_PIXPAT_COLOR_PATCOPY:
                        FillCRect(&r, color_pp);
                        break;
                    case CASE_PIXPAT_RGB_PATCOPY:
                        FillCRect(&r, rgb_pp);
                        break;
                    default:
                        break;
                    }
                }
                PenNormal();
            }

            rep_ticks[rep] = TickCount() - t0_tk;
            rep_us[rep] = now_microseconds() - t0_us;
        }
        (void)noop_sink;

        digest_window(fb_base, stride, win_origin.h, win_origin.v, &r24, &raw32, &gpx, &gbad);
        if (gbad != 0u) {
            all_ok = false;
        }
        {
            unsigned long total_ops = (unsigned long)mc->ops_per_rep * (unsigned long)kRepeats;
            unsigned long px_per_op = (unsigned long)(uint32_t)mc->w * (unsigned long)(uint32_t)mc->h;
            unsigned long total_px = total_ops * px_per_op;
            journal_line(
                &journal,
                "%s CASE %s pat_class=%s mode=%s size=%s w=%d h=%d ops_per_rep=%u reps=%u "
                "total_ops=%lu total_pixels=%lu "
                "rep_us=%lu,%lu,%lu,%lu,%lu "
                "rep_ticks=%lu,%lu,%lu,%lu,%lu "
                "rgb24=0x%08lx%08lx raw32=0x%08lx%08lx guard_bad=%lu",
                gbad == 0u ? "PASS" : "FAIL",
                mc->name, mc->pat_class, mc->mode_name, mc->size_bucket,
                (int)mc->w, (int)mc->h, mc->ops_per_rep, (unsigned)kRepeats,
                total_ops, total_px,
                (unsigned long)rep_us[0], (unsigned long)rep_us[1],
                (unsigned long)rep_us[2], (unsigned long)rep_us[3],
                (unsigned long)rep_us[4],
                rep_ticks[0], rep_ticks[1], rep_ticks[2], rep_ticks[3], rep_ticks[4],
                (unsigned long)(r24 >> 32), (unsigned long)(r24 & 0xffffffffu),
                (unsigned long)(raw32 >> 32), (unsigned long)(raw32 & 0xffffffffu),
                (unsigned long)gbad);
        }
    }

    journal_line(&journal, "SUMMARY probe=%s depth=%d mode=%dx%d cases=%d repeats=%u",
                 all_ok ? "pass" : "fail", depth, mode_w, mode_h, kCaseCount, (unsigned)kRepeats);

    ValidRect(&full_port);
    SetWTitle(window, all_ok ? "\pQD Pattern Done" : "\pQD Pattern Fail");
    if (!wait_for_key_char(window, 'q', 'Q', kQuitWaitTicks)) {
        journal_line(&journal, "FAIL HANDSHAKE quit_timeout");
        DisposePixPat(color_pp);
        DisposePixPat(rgb_pp);
        DisposeWindow(window);
        journal_close(&journal);
        return 7;
    }
    journal_line(&journal, "PASS HANDSHAKE start=g done=title quit=q");
    journal_line(&journal, "END qd_pattern_measure rc=%d", all_ok ? 0 : 8);

    DisposePixPat(color_pp);
    DisposePixPat(rgb_pp);
    DisposeWindow(window);
    journal_close(&journal);
    return all_ok ? 0 : 8;
}
