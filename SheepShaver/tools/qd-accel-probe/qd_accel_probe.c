/*
 * qd_accel_probe.c - Phase 3 pixel-equivalence, odd-stride, multi-page GWorld,
 *                    fallback, and NameRegistry capability probe for
 *                    SheepStation Display bounded 2D QuickDraw acceleration.
 *
 * Window bounds {top=52, left=48, bottom=392, right=560} (512x340) sit wholly
 * inside 640x480, 800x600, and 1024x768 desktops below the menu bar (y>=20)
 * and above the Control Strip (y<444).
 *
 * An outer 16-pixel guard ring (26,240 pixels) is painted once with sentinel
 * RGB 0x00D91E85 and checked after every sub-suite and in the final digest.
 */
#include "testbench_io.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* Apple Universal Interfaces 3.4 NameRegistry.h C ABI. */
typedef int32_t NsOSStatus;
typedef struct RegEntryID {
    uint32_t contents[4];
} RegEntryID;
typedef uint32_t RegPropertyValueSize;

enum {
    kNrNotFoundErr = -2539,
    kCapsMagic = 0x53534443u,
    kCapsVersion1 = 0x00010000u,
    kControlAbiVersion1 = 0x00010000u,
    kCapBase = 0x00000003u,
    kCapAccel2d = 0x0000001bu
};

extern NsOSStatus RegistryEntryIDInit(RegEntryID *id);
extern NsOSStatus RegistryEntryIDDispose(RegEntryID *id);
extern NsOSStatus RegistryCStrEntryLookup(const RegEntryID *searchPointID,
                                          const char *pathName,
                                          RegEntryID *foundEntry);
extern NsOSStatus RegistryPropertyGetSize(const RegEntryID *entryID,
                                          const char *propertyName,
                                          RegPropertyValueSize *propertySize);
extern NsOSStatus RegistryPropertyGet(const RegEntryID *entryID,
                                      const char *propertyName,
                                      void *propertyValue,
                                      RegPropertyValueSize *propertySize);

enum {
    kWinLeft = 48,
    kWinTop = 52,
    kWinW = 512,
    kWinH = 340,
    kGuardPx = 16,
    kGuardRgb = 0x00D91E85u,
    kSentinelRgb = 0x003478BCu,
    kBigOffW = 320,
    kBigOffH = 260, /* 320 * 260 * 4 = 332,800 B (> 81 4-KiB pages) */
    kMedOffW = 128,
    kMedOffH = 64,
    kCrossOffW = 96,
    kCrossOffH = 64,
    kCscGetCurMode = 10,
    kStartWaitTicks = 3600u,
    kQuitWaitTicks = 1800u
};

typedef struct CanvasDigest {
    uint64_t rgb24_fnv1a;
    uint64_t raw32_fnv1a;
    uint32_t guard_pixels;
    uint32_t guard_bad;
    uint32_t first_guard_bad_val;
    int first_guard_bad_x;
    int first_guard_bad_y;
    uint32_t samples[8];
} CanvasDigest;

static uint32_t xs32(uint32_t *state)
{
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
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

static Boolean read_text_token(const unsigned char *pstr_name, char *out, size_t cap)
{
    FSSpec spec;
    short vref = 0;
    size_t len = 0;
    OSErr err;

    if (out == NULL || cap == 0) {
        return false;
    }
    out[0] = '\0';
    if (tb_find_named_volume("TestOut", &vref)) {
        err = FSMakeFSSpec(vref, 2L, pstr_name, &spec);
    } else {
        err = gt_document_beside_me(pstr_name, &spec);
    }
    if (err != noErr) {
        return false;
    }
    if (gt_read_file_text(&spec, out, cap, &len) != noErr) {
        return false;
    }
    while (len > 0 && (out[len - 1] == '\r' || out[len - 1] == '\n' ||
                       out[len - 1] == ' ' || out[len - 1] == '\t')) {
        out[--len] = '\0';
    }
    return out[0] != '\0';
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

static OSErr issue_task_level_display_status(short refnum, uint32_t *out_mode,
                                             uint16_t *out_depth)
{
    CntrlParam pb;
    uint8_t switch_info[16];
    OSErr err;

    memset(&pb, 0, sizeof pb);
    memset(switch_info, 0, sizeof switch_info);
    pb.ioCRefNum = refnum;
    pb.csCode = kCscGetCurMode;
    {
        void *sw_ptr = switch_info;
        memcpy(pb.csParam, &sw_ptr, sizeof sw_ptr);
    }
    err = PBStatusSync((ParmBlkPtr)&pb);
    if (out_mode != NULL) {
        *out_mode = ((uint32_t)switch_info[2] << 24) |
                    ((uint32_t)switch_info[3] << 16) |
                    ((uint32_t)switch_info[4] << 8) |
                    (uint32_t)switch_info[5];
    }
    if (out_depth != NULL) {
        *out_depth = (uint16_t)(((uint16_t)switch_info[0] << 8) |
                                (uint16_t)switch_info[1]);
    }
    return err;
}

static Boolean check_display_caps(TbLog *log, const char *expect_mode)
{
    RegEntryID video_id;
    NsOSStatus st;
    char model_buf[64];
    RegPropertyValueSize model_sz = sizeof model_buf;
    uint32_t caps[4] = {0u, 0u, 0u, 0u};
    RegPropertyValueSize caps_sz = sizeof caps;
    NsOSStatus caps_st;
    Boolean ok = true;

    (void)RegistryEntryIDInit(&video_id);
    st = RegistryCStrEntryLookup(NULL, "Devices:device-tree:pci:video", &video_id);
    if (st != noErr) {
        tb_log_line(log, "FAIL DISPLAY_CAPS lookup_err=%ld", (long)st);
        return false;
    }

    memset(model_buf, 0, sizeof model_buf);
    st = RegistryPropertyGet(&video_id, "model", model_buf, &model_sz);
    model_buf[sizeof model_buf - 1u] = '\0';
    caps_st = RegistryPropertyGet(&video_id, "SheepStation,display-caps", caps, &caps_sz);

    if (caps_st == noErr && caps_sz == 16u) {
        tb_log_line(log,
                    "INFO DISPLAY_CAPS model=%s present=1 magic=0x%08lx version=0x%08lx "
                    "features=0x%08lx control_abi=0x%08lx expect=%s",
                    st == noErr ? model_buf : "<err>",
                    (unsigned long)caps[0], (unsigned long)caps[1],
                    (unsigned long)caps[2], (unsigned long)caps[3],
                    expect_mode[0] ? expect_mode : "any");
    } else {
        tb_log_line(log,
                    "INFO DISPLAY_CAPS model=%s present=0 status=%ld size=%lu expect=%s",
                    st == noErr ? model_buf : "<err>",
                    (long)caps_st, (unsigned long)caps_sz,
                    expect_mode[0] ? expect_mode : "any");
    }

    if (strcmp(expect_mode, "standard") == 0) {
        ok = (st == noErr && strcmp(model_buf, "NewSheep Virtual Display") == 0 &&
              caps_st == kNrNotFoundErr);
    } else if (strcmp(expect_mode, "sheepstation_off") == 0) {
        ok = (st == noErr && strcmp(model_buf, "SheepStation,Display") == 0 &&
              caps_st == noErr && caps_sz == 16u &&
              caps[0] == kCapsMagic && caps[1] == kCapsVersion1 &&
              caps[2] == kCapBase && caps[3] == kControlAbiVersion1);
    } else if (strcmp(expect_mode, "sheepstation_on") == 0) {
        ok = (st == noErr && strcmp(model_buf, "SheepStation,Display") == 0 &&
              caps_st == noErr && caps_sz == 16u &&
              caps[0] == kCapsMagic && caps[1] == kCapsVersion1 &&
              caps[2] == kCapAccel2d && caps[3] == kControlAbiVersion1);
    }
    (void)RegistryEntryIDDispose(&video_id);
    tb_log_line(log, "%s DISPLAY_CAPS expect=%s",
                ok ? "PASS" : "FAIL",
                expect_mode[0] ? expect_mode : "any");
    return ok;
}

static void digest_window_pixels(const uint8_t *fb_base, uint32_t stride,
                                 int win_scr_x, int win_scr_y,
                                 CanvasDigest *out)
{
    static const int kSampleCoords[8][2] = {
        {4, 4}, {20, 20}, {105, 67}, {255, 169},
        {380, 92}, {148, 275}, {488, 318}, {507, 335}
    };
    uint64_t h_rgb = 14695981039346656037ULL;
    uint64_t h_raw = 14695981039346656037ULL;
    int x, y;
    unsigned s;

    memset(out, 0, sizeof *out);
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
                out->guard_pixels++;
                if (rgb != kGuardRgb) {
                    if (out->guard_bad == 0u) {
                        out->first_guard_bad_val = rgb;
                        out->first_guard_bad_x = x;
                        out->first_guard_bad_y = y;
                    }
                    out->guard_bad++;
                }
            }
        }
    }
    for (s = 0u; s < 8u; ++s) {
        int sx = kSampleCoords[s][0];
        int sy = kSampleCoords[s][1];
        const uint32_t *px = (const uint32_t *)(
            fb_base + (uint32_t)(win_scr_y + sy) * stride +
            (uint32_t)(win_scr_x + sx) * 4u);
        out->samples[s] = (*px) & 0x00FFFFFFu;
    }
    out->rgb24_fnv1a = h_rgb;
    out->raw32_fnv1a = h_raw;
}

static void digest_buffer_32(const uint8_t *base, uint32_t stride,
                             int w, int h,
                             uint64_t *out_rgb24, uint64_t *out_raw32)
{
    uint64_t h_rgb = 14695981039346656037ULL;
    uint64_t h_raw = 14695981039346656037ULL;
    int x, y;

    for (y = 0; y < h; ++y) {
        const uint8_t *rp = base + (uint32_t)y * stride;
        for (x = 0; x < w; ++x) {
            const uint8_t *p = rp + (uint32_t)x * 4u;
            uint32_t raw = ((uint32_t)p[0] << 24) |
                           ((uint32_t)p[1] << 16) |
                           ((uint32_t)p[2] << 8) |
                           (uint32_t)p[3];
            h_rgb = fnv1a_u32(h_rgb, raw & 0x00FFFFFFu);
            h_raw = fnv1a_u32(h_raw, raw);
        }
    }
    *out_rgb24 = h_rgb;
    *out_raw32 = h_raw;
}

static void seed_gworld_32(GWorldPtr gw, int w, int h, uint32_t salt)
{
    PixMapHandle pm = GetGWorldPixMap(gw);
    uint8_t *base = (uint8_t *)GetPixBaseAddr(pm);
    uint32_t stride = (uint32_t)((*pm)->rowBytes & 0x3FFFu);
    int x, y;

    for (y = 0; y < h; ++y) {
        uint8_t *rp = base + (uint32_t)y * stride;
        for (x = 0; x < w; ++x) {
            uint32_t r = (uint32_t)((x * 7 + y * 5 + (int)salt) & 0xff);
            uint32_t g = (uint32_t)(((x * 13) ^ (y * 11) ^ (int)(salt >> 8)) & 0xff);
            uint32_t b = (uint32_t)(((x + y) * 17 + (int)(salt >> 16)) & 0xff);
            uint8_t *p = rp + (uint32_t)x * 4u;
            p[0] = 0x00u;
            p[1] = (uint8_t)r;
            p[2] = (uint8_t)g;
            p[3] = (uint8_t)b;
        }
    }
}

/* Suite 1: Solid 32-bit PaintRect, EraseRect, FillRect (large >=64 px and small <64 px). */
static void run_suite_1_solid_fills(Rect *inner)
{
    uint32_t rng = 0x9E3779B9u;
    RGBColor fg, bg;
    unsigned i;

    PenNormal();
    ClipRect(inner);
    rgb_from_u24(0x0014283Cu, &bg);
    RGBBackColor(&bg);
    EraseRect(inner);

    for (i = 0u; i < 320u; ++i) {
        uint32_t w1 = xs32(&rng);
        uint32_t w2 = xs32(&rng);
        int rw, rh, x0, y0;
        Rect r;

        if ((i & 3u) == 0u) {
            /* Sub-threshold (<64 px) and exact-boundary (8x8 = 64 px) cases. */
            static const int kSmallDims[6][2] = {
                {1, 1}, {2, 16}, {7, 9}, {8, 8}, {4, 15}, {9, 8}
            };
            const int *d = kSmallDims[i % 6u];
            rw = d[0];
            rh = d[1];
        } else {
            rw = 8 + (int)(w1 % 140u);
            rh = 8 + (int)((w1 >> 10) % 96u);
        }
        x0 = inner->left + (int)((w1 >> 18) % (uint32_t)(kWinW - 2 * kGuardPx - rw));
        y0 = inner->top + (int)((w2 >> 5) % (uint32_t)(kWinH - 2 * kGuardPx - rh));
        r.left = (short)x0;
        r.top = (short)y0;
        r.right = (short)(x0 + rw);
        r.bottom = (short)(y0 + rh);

        switch (i % 4u) {
        case 0u:
            rgb_from_u24(w2 & 0x00FFFFFFu, &fg);
            RGBForeColor(&fg);
            PaintRect(&r);
            break;
        case 1u:
            rgb_from_u24(w2 & 0x00FFFFFFu, &bg);
            RGBBackColor(&bg);
            EraseRect(&r);
            break;
        case 2u:
            rgb_from_u24(w2 & 0x00FFFFFFu, &fg);
            RGBForeColor(&fg);
            FillRect(&r, &qd.black);
            break;
        default:
            rgb_from_u24(w2 & 0x00FFFFFFu, &bg);
            RGBBackColor(&bg);
            FillRect(&r, &qd.white);
            break;
        }
    }
}

/* Suite 2: Clipped edges (4-edge rectangular ClipRect + non-rectangular RgnHandle SetClip). */
static void run_suite_2_clipped_edges(WindowPtr win, GWorldPtr med_gw, Rect *inner)
{
    uint32_t rng = 0x243F6A88u;
    RGBColor fg, bg;
    RGBColor white = {0xFFFF, 0xFFFF, 0xFFFF};
    RGBColor black = {0x0000, 0x0000, 0x0000};
    PixMapHandle src_pm = GetGWorldPixMap(med_gw);
    BitMap *win_bits = &((GrafPtr)win)->portBits;
    RgnHandle rgn_a, rgn_b, rgn_union;
    unsigned i;

    PenNormal();
    /* Straddle all 4 outer inner-clip edges (testing 16-px guard preservation). */
    ClipRect(inner);
    for (i = 0u; i < 96u; ++i) {
        uint32_t w1 = xs32(&rng);
        uint32_t w2 = xs32(&rng);
        int rw = 24 + (int)(w1 % 72u);
        int rh = 16 + (int)((w1 >> 8) % 40u); /* <= 55 < kMedOffH (64) */
        int x0, y0;
        Rect dr, sr;

        switch (i & 3u) {
        case 0u: /* left edge straddle */
            x0 = inner->left - 11;
            y0 = inner->top + (int)((w2 >> 4) % 220u);
            break;
        case 1u: /* right edge straddle */
            x0 = inner->right - rw + 13;
            y0 = inner->top + (int)((w2 >> 4) % 220u);
            break;
        case 2u: /* top edge straddle */
            x0 = inner->left + (int)((w2 >> 4) % 380u);
            y0 = inner->top - 10;
            break;
        default: /* bottom edge straddle */
            x0 = inner->left + (int)((w2 >> 4) % 380u);
            y0 = inner->bottom - rh + 12;
            break;
        }
        dr.left = (short)x0;
        dr.top = (short)y0;
        dr.right = (short)(x0 + rw);
        dr.bottom = (short)(y0 + rh);
        if ((i & 1u) == 0u) {
            rgb_from_u24(w2 & 0x00FFFFFFu, &fg);
            RGBForeColor(&fg);
            PaintRect(&dr);
        } else {
            sr.left = (short)(w1 % (uint32_t)(kMedOffW - rw));
            sr.top = (short)(((w1 >> 15) % (uint32_t)(kMedOffH - rh)));
            sr.right = (short)(sr.left + rw);
            sr.bottom = (short)(sr.top + rh);
            RGBForeColor(&black);
            RGBBackColor(&white);
            CopyBits((BitMap *)*src_pm, win_bits, &sr, &dr, srcCopy, NULL);
        }
    }

    /* Non-rectangular region clip (union of an oval and an offset rectangle inside inner). */
    rgn_a = NewRgn();
    rgn_b = NewRgn();
    rgn_union = NewRgn();
    if (rgn_a != NULL && rgn_b != NULL && rgn_union != NULL) {
        Rect box_r = {48, 60, 220, 310};
        Rect oval_r = {90, 180, 300, 460};
        Rect sweep_dst = {36, 44, 312, 476};
        Rect sweep_src = {0, 0, 64, 128};

        RectRgn(rgn_a, &box_r);
        OpenRgn();
        FrameOval(&oval_r);
        CloseRgn(rgn_b);
        UnionRgn(rgn_a, rgn_b, rgn_union);
        SetClip(rgn_union);

        rgb_from_u24(0x00A142E3u, &fg);
        RGBForeColor(&fg);
        PaintRect(&sweep_dst);

        rgb_from_u24(0x0025C769u, &bg);
        RGBBackColor(&bg);
        InsetRect(&sweep_dst, 24, 18);
        EraseRect(&sweep_dst);

        RGBForeColor(&black);
        RGBBackColor(&white);
        {
            Rect cb_dst = {72, 120, 136, 248};
            CopyBits((BitMap *)*src_pm, win_bits, &sweep_src, &cb_dst, srcCopy, NULL);
        }
    }
    if (rgn_a != NULL) DisposeRgn(rgn_a);
    if (rgn_b != NULL) DisposeRgn(rgn_b);
    if (rgn_union != NULL) DisposeRgn(rgn_union);
    ClipRect(inner);
}

/*
 * Suite 3: Odd pixel widths (33, 35, 77 px -> 132, 140, 308 B/row) AND
 *          2-byte-aligned non-multiple-of-4 rowBytes (134 and 310 B/row).
 */
static Boolean run_suite_3_odd_strides(WindowPtr win, GWorldPtr odd_gw,
                                       Rect *inner,
                                       uint64_t *out_odd_rgb,
                                       uint64_t *out_odd_raw)
{
    static const struct {
        short w;
        short h;
        uint16_t stride_bytes;
        short screen_x;
        short screen_y;
    } kCases[5] = {
        {33, 29, 132u, 28,  28},
        {35, 31, 140u, 80,  28},
        {33, 29, 134u, 136, 28}, /* 2-byte-aligned non-multiple-of-4 stride */
        {77, 41, 308u, 192, 28},
        {77, 41, 310u, 290, 28}  /* 2-byte-aligned non-multiple-of-4 stride */
    };
    CGrafPtr saved_port = NULL;
    GDHandle saved_gd = NULL;
    PixMapHandle pm = GetGWorldPixMap(odd_gw);
    short orig_row_bytes = (*pm)->rowBytes;
    Rect orig_bounds = (*pm)->bounds;
    uint8_t *base = (uint8_t *)GetPixBaseAddr(pm);
    BitMap *win_bits = &((GrafPtr)win)->portBits;
    RGBColor white = {0xFFFF, 0xFFFF, 0xFFFF};
    RGBColor black = {0x0000, 0x0000, 0x0000};
    uint64_t acc_rgb = 14695981039346656037ULL;
    uint64_t acc_raw = 14695981039346656037ULL;
    unsigned c;

    GetGWorld(&saved_port, &saved_gd);
    for (c = 0u; c < 5u; ++c) {
        short cw = kCases[c].w;
        short ch = kCases[c].h;
        uint16_t st = kCases[c].stride_bytes;
        Rect custom_b = {0, 0, ch, cw};
        Rect fill_a = {2, 3, (short)(ch - 3), (short)(cw - 4)};
        Rect fill_b = {6, 7, (short)(ch - 7), (short)(cw - 8)};
        Rect ov_src = {2, 2, (short)(ch - 8), (short)(cw - 9)};
        Rect ov_dst = {7, 8, (short)(ch - 3), (short)(cw - 3)};
        Rect scr_dst = {
            kCases[c].screen_y,
            kCases[c].screen_x,
            (short)(kCases[c].screen_y + ch),
            (short)(kCases[c].screen_x + cw)
        };
        RGBColor fg, bg;
        int x, y;
        uint64_t sub_rgb = 0ULL, sub_raw = 0ULL;

        memset(base, 0x5Au, (size_t)st * (size_t)ch + 64u);
        (*pm)->rowBytes = (short)(0x8000u | st);
        (*pm)->bounds = custom_b;

        for (y = 0; y < ch; ++y) {
            uint8_t *rp = base + (uint32_t)y * st;
            for (x = 0; x < cw; ++x) {
                uint8_t *p = rp + (uint32_t)x * 4u;
                p[0] = 0x00u;
                p[1] = (uint8_t)((x * 9 + y * 7 + (int)c * 31) & 0xff);
                p[2] = (uint8_t)((x * 5 ^ y * 13) & 0xff);
                p[3] = (uint8_t)(((x + y) * 19 + 43) & 0xff);
            }
        }

        SetGWorld(odd_gw, NULL);
        PenNormal();
        ClipRect(&custom_b);
        rgb_from_u24(0x00114477u + (uint32_t)c * 0x00221105u, &fg);
        RGBForeColor(&fg);
        PaintRect(&fill_a);

        rgb_from_u24(0x00CC8833u - (uint32_t)c * 0x00151007u, &bg);
        RGBBackColor(&bg);
        EraseRect(&fill_b);

        RGBForeColor(&black);
        RGBBackColor(&white);
        CopyBits((BitMap *)*pm, (BitMap *)*pm, &ov_src, &ov_dst, srcCopy, NULL);

        digest_buffer_32(base, st, cw, ch, &sub_rgb, &sub_raw);
        acc_rgb = fnv1a_u32(acc_rgb, (uint32_t)(sub_rgb >> 32));
        acc_rgb = fnv1a_u32(acc_rgb, (uint32_t)sub_rgb);
        acc_raw = fnv1a_u32(acc_raw, (uint32_t)(sub_raw >> 32));
        acc_raw = fnv1a_u32(acc_raw, (uint32_t)sub_raw);

        SetGWorld(saved_port, saved_gd);
        SetPort(win);
        ClipRect(inner);
        RGBForeColor(&black);
        RGBBackColor(&white);
        CopyBits((BitMap *)*pm, win_bits, &custom_b, &scr_dst, srcCopy, NULL);
    }

    (*pm)->rowBytes = orig_row_bytes;
    (*pm)->bounds = orig_bounds;
    SetGWorld(saved_port, saved_gd);
    SetPort(win);
    ClipRect(inner);
    *out_odd_rgb = acc_rgb;
    *out_odd_raw = acc_raw;
    return true;
}

/* Suite 4: All 9 bidirectional overlap vectors on Screen->Screen AND RAM->RAM. */
static void run_suite_4_overlap_bidir(WindowPtr win, GWorldPtr med_gw, Rect *inner)
{
    static const short kVectors[9][2] = {
        {-13,   0}, /* pure left */
        { 13,   0}, /* pure right */
        {  0, -11}, /* pure up */
        {  0,  11}, /* pure down */
        { -9,  -7}, /* up-left */
        {  9,  -7}, /* up-right */
        { -9,   7}, /* down-left */
        {  9,   7}, /* down-right */
        {  0,   0}  /* zero-offset self-copy */
    };
    CGrafPtr saved_port = NULL;
    GDHandle saved_gd = NULL;
    PixMapHandle med_pm = GetGWorldPixMap(med_gw);
    BitMap *win_bits = &((GrafPtr)win)->portBits;
    RGBColor white = {0xFFFF, 0xFFFF, 0xFFFF};
    RGBColor black = {0x0000, 0x0000, 0x0000};
    unsigned v;

    PenNormal();
    ClipRect(inner);
    RGBForeColor(&black);
    RGBBackColor(&white);

    /* Screen -> Screen overlaps across all 9 vectors. */
    for (v = 0u; v < 9u; ++v) {
        short sx = (short)(48 + (int)(v % 3u) * 132);
        short sy = (short)(84 + (int)(v / 3u) * 72);
        Rect sr = {sy, sx, (short)(sy + 48), (short)(sx + 84)};
        Rect dr = {
            (short)(sy + kVectors[v][1]),
            (short)(sx + kVectors[v][0]),
            (short)(sy + 48 + kVectors[v][1]),
            (short)(sx + 84 + kVectors[v][0])
        };
        CopyBits(win_bits, win_bits, &sr, &dr, srcCopy, NULL);
    }

    /* Offscreen RAM -> RAM overlaps across all 9 vectors, then blitted to screen. */
    seed_gworld_32(med_gw, kMedOffW, kMedOffH, 0x00512345u);
    GetGWorld(&saved_port, &saved_gd);
    SetGWorld(med_gw, NULL);
    {
        Rect gw_rect = {0, 0, kMedOffH, kMedOffW};
        ClipRect(&gw_rect);
        RGBForeColor(&black);
        RGBBackColor(&white);
        for (v = 0u; v < 9u; ++v) {
            Rect sr = {14, 18, 50, 102};
            Rect dr = {
                (short)(14 + kVectors[v][1]),
                (short)(18 + kVectors[v][0]),
                (short)(50 + kVectors[v][1]),
                (short)(102 + kVectors[v][0])
            };
            CopyBits((BitMap *)*med_pm, (BitMap *)*med_pm, &sr, &dr, srcCopy, NULL);
        }
    }
    SetGWorld(saved_port, saved_gd);
    SetPort(win);
    ClipRect(inner);
    {
        Rect sr = {0, 0, kMedOffH, kMedOffW};
        Rect dr = {244, 352, (short)(244 + kMedOffH), (short)(352 + kMedOffW)};
        RGBForeColor(&black);
        RGBBackColor(&white);
        CopyBits((BitMap *)*med_pm, win_bits, &sr, &dr, srcCopy, NULL);
    }
}

/* Suite 5: CopyMask, CopyBits with non-NULL maskRgn, non-solid FillRect patterns, lines/ovals. */
static void run_suite_5_masks_patterns(WindowPtr win, GWorldPtr med_gw, Rect *inner)
{
    uint32_t rng = 0x517CC1B7u;
    RGBColor fg, bg;
    RGBColor white = {0xFFFF, 0xFFFF, 0xFFFF};
    RGBColor black = {0x0000, 0x0000, 0x0000};
    PixMapHandle src_pm = GetGWorldPixMap(med_gw);
    BitMap *win_bits = &((GrafPtr)win)->portBits;
    uint8_t mask_bytes[32 * 4];
    BitMap mask_bm;
    RgnHandle mask_rgn;
    unsigned i;

    for (i = 0u; i < sizeof mask_bytes; ++i) {
        mask_bytes[i] = (uint8_t)(((i >> 2) & 1u) ? 0xCCu : 0x33u);
    }
    memset(&mask_bm, 0, sizeof mask_bm);
    mask_bm.baseAddr = (Ptr)mask_bytes;
    mask_bm.rowBytes = 4;
    mask_bm.bounds.top = 0;
    mask_bm.bounds.left = 0;
    mask_bm.bounds.bottom = 32;
    mask_bm.bounds.right = 32;

    ClipRect(inner);
    for (i = 0u; i < 16u; ++i) {
        uint32_t w = xs32(&rng);
        short dx = (short)(inner->left + (int)(w % (uint32_t)(kWinW - 2 * kGuardPx - 32)));
        short dy = (short)(inner->top + (int)((w >> 10) % (uint32_t)(kWinH - 2 * kGuardPx - 32)));
        Rect sr = {0, 0, 32, 32};
        Rect mr = {0, 0, 32, 32};
        Rect dr = {dy, dx, (short)(dy + 32), (short)(dx + 32)};
        RGBForeColor(&black);
        RGBBackColor(&white);
        CopyMask((BitMap *)*src_pm, &mask_bm, win_bits, &sr, &mr, &dr);
    }

    /* CopyBits with non-NULL diamond/oval maskRgn. */
    mask_rgn = NewRgn();
    if (mask_rgn != NULL) {
        Rect ov = {140, 200, 220, 320};
        Rect sr = {0, 0, 64, 120};
        Rect dr = {148, 200, 212, 320};
        OpenRgn();
        FrameOval(&ov);
        CloseRgn(mask_rgn);
        RGBForeColor(&black);
        RGBBackColor(&white);
        CopyBits((BitMap *)*src_pm, win_bits, &sr, &dr, srcCopy, mask_rgn);
        DisposeRgn(mask_rgn);
    }

    /* Non-solid FillRect and PenPat patterns (must decline solid_pat check cleanly). */
    for (i = 0u; i < 24u; ++i) {
        uint32_t w1 = xs32(&rng);
        uint32_t w2 = xs32(&rng);
        short dx = (short)(inner->left + (int)(w1 % 390u));
        short dy = (short)(inner->top + (int)((w1 >> 10) % 240u));
        Rect r = {dy, dx, (short)(dy + 20 + (int)(w2 % 32u)), (short)(dx + 24 + (int)((w2 >> 8) % 44u))};
        rgb_from_u24(w1 & 0x00FFFFFFu, &fg);
        rgb_from_u24(w2 & 0x00FFFFFFu, &bg);
        RGBForeColor(&fg);
        RGBBackColor(&bg);
        if ((i % 3u) == 0u) {
            FillRect(&r, &qd.gray);
        } else if ((i % 3u) == 1u) {
            FillRect(&r, &qd.ltGray);
        } else {
            FillRect(&r, &qd.dkGray);
        }
    }
    PenPat(&qd.gray);
    {
        Rect gp = {260, 40, 308, 150};
        rgb_from_u24(0x00F07020u, &fg);
        rgb_from_u24(0x00102090u, &bg);
        RGBForeColor(&fg);
        RGBBackColor(&bg);
        PaintRect(&gp);
    }
    PenNormal();

    for (i = 0u; i < 24u; ++i) {
        uint32_t w1 = xs32(&rng);
        uint32_t w2 = xs32(&rng);
        rgb_from_u24(w1 & 0x00FFFFFFu, &fg);
        RGBForeColor(&fg);
        MoveTo((short)(inner->left + (int)(w1 % 440u)), (short)(inner->top + (int)((w1 >> 10) % 280u)));
        LineTo((short)(inner->left + (int)(w2 % 440u)), (short)(inner->top + (int)((w2 >> 10) % 280u)));
    }
}

/* Suite 6: Unsupported transfer modes, PenModes, InvertRect, and stretched/shrunk CopyBits. */
static void run_suite_6_transfer_modes_scale(WindowPtr win, GWorldPtr med_gw, Rect *inner)
{
    static const short kCopyModes[11] = {
        srcOr, srcXor, srcBic,
        notSrcCopy, notSrcOr, notSrcXor, notSrcBic,
        blend, addPin, transparent, hilite
    };
    static const short kPenModes[4] = {
        patOr, patXor, patBic, notPatXor
    };
    PixMapHandle src_pm = GetGWorldPixMap(med_gw);
    BitMap *win_bits = &((GrafPtr)win)->portBits;
    RGBColor white = {0xFFFF, 0xFFFF, 0xFFFF};
    RGBColor black = {0x0000, 0x0000, 0x0000};
    RGBColor blend_wt = {0x8000, 0x6000, 0xA000};
    RGBColor fg;
    unsigned i;

    ClipRect(inner);
    OpColor(&blend_wt);
    for (i = 0u; i < 11u; ++i) {
        short dx = (short)(24 + (int)(i % 6u) * 76);
        short dy = (short)(96 + (int)(i / 6u) * 56);
        Rect sr = {4, 4, 40, 68};
        Rect dr = {dy, dx, (short)(dy + 36), (short)(dx + 64)};
        RGBForeColor(&black);
        RGBBackColor(&white);
        CopyBits((BitMap *)*src_pm, win_bits, &sr, &dr, kCopyModes[i], NULL);
    }

    /* Stretched and shrunk CopyBits (src_w != dst_w || src_h != dst_h). */
    {
        Rect sr_up = {0, 0, 24, 32};
        Rect dr_up = {216, 36, 255, 89};   /* 32x24 -> 53x39 */
        Rect sr_dn = {0, 0, 48, 64};
        Rect dr_dn = {216, 104, 237, 133}; /* 64x48 -> 29x21 */
        RGBForeColor(&black);
        RGBBackColor(&white);
        CopyBits((BitMap *)*src_pm, win_bits, &sr_up, &dr_up, srcCopy, NULL);
        CopyBits((BitMap *)*src_pm, win_bits, &sr_dn, &dr_dn, srcCopy, NULL);
    }

    /* Non-patCopy PenModes + InvertRect (must preserve exact raw32 pad byte). */
    for (i = 0u; i < 4u; ++i) {
        Rect r = {
            (short)(216 + (int)i * 6),
            (short)(152 + (int)i * 42),
            (short)(264 + (int)i * 6),
            (short)(192 + (int)i * 42)
        };
        PenMode(kPenModes[i]);
        rgb_from_u24(0x0033AA55u + (uint32_t)i * 0x00213311u, &fg);
        RGBForeColor(&fg);
        PaintRect(&r);
    }
    PenNormal();
    {
        Rect inv_a = {120, 64, 184, 176};
        Rect inv_b = {230, 320, 294, 420};
        InvertRect(&inv_a);
        InvertRect(&inv_b);
    }
}

/*
 * Suite 7: Multi-page 32-bit GWorld (320x260 = 332,800 B, >81 4-KiB pages) across
 *          RAM fill, Screen->RAM, RAM->RAM, and RAM->Screen, plus 16-bit and 8-bit
 *          cross-depth GWorlds.
 */
static Boolean run_suite_7_offscreen_gworlds(WindowPtr win, GWorldPtr big32_gw,
                                             Rect *inner,
                                             uint64_t *out_off_rgb,
                                             uint64_t *out_off_raw)
{
    CGrafPtr saved_port = NULL;
    GDHandle saved_gd = NULL;
    PixMapHandle big_pm = GetGWorldPixMap(big32_gw);
    BitMap *win_bits = &((GrafPtr)win)->portBits;
    RGBColor white = {0xFFFF, 0xFFFF, 0xFFFF};
    RGBColor black = {0x0000, 0x0000, 0x0000};
    RGBColor fg, bg;
    GWorldPtr gw16 = NULL, gw8 = NULL;
    Rect cross_b = {0, 0, kCrossOffH, kCrossOffW};
    Rect big_b = {0, 0, kBigOffH, kBigOffW};

    seed_gworld_32(big32_gw, kBigOffW, kBigOffH, 0x00773399u);
    GetGWorld(&saved_port, &saved_gd);

    /* 1. Multi-page offscreen 32-bit fills straddling dozens of 4-KiB pages. */
    SetGWorld(big32_gw, NULL);
    PenNormal();
    ClipRect(&big_b);
    {
        Rect f1 = {12, 16, 236, 296};
        Rect f2 = {44, 52, 198, 254};
        rgb_from_u24(0x001E5AA0u, &fg);
        RGBForeColor(&fg);
        PaintRect(&f1);
        rgb_from_u24(0x00E4A82Cu, &bg);
        RGBBackColor(&bg);
        EraseRect(&f2);
    }

    /* 2. Screen -> multi-page 32-bit GWorld (BAR0 -> page-straddling RAM). */
    {
        Rect scr_src = {32, 32, 212, 272};
        Rect ram_dst = {24, 36, 204, 276};
        RGBForeColor(&black);
        RGBBackColor(&white);
        CopyBits(win_bits, (BitMap *)*big_pm, &scr_src, &ram_dst, srcCopy, NULL);
    }

    /* 3. Multi-page 32-bit GWorld -> GWorld overlap (RAM -> RAM across 4-KiB pages). */
    {
        Rect ram_src = {16, 20, 216, 260};
        Rect ram_dst = {38, 46, 238, 286};
        RGBForeColor(&black);
        RGBBackColor(&white);
        CopyBits((BitMap *)*big_pm, (BitMap *)*big_pm, &ram_src, &ram_dst, srcCopy, NULL);
    }

    digest_buffer_32((const uint8_t *)GetPixBaseAddr(big_pm),
                     (uint32_t)((*big_pm)->rowBytes & 0x3FFFu),
                     kBigOffW, kBigOffH, out_off_rgb, out_off_raw);

    /* 4. Multi-page 32-bit GWorld -> Screen (page-straddling RAM -> BAR0). */
    SetGWorld(saved_port, saved_gd);
    SetPort(win);
    ClipRect(inner);
    {
        Rect ram_src = {20, 24, 180, 244};
        Rect scr_dst = {144, 24, 304, 244};
        RGBForeColor(&black);
        RGBBackColor(&white);
        CopyBits((BitMap *)*big_pm, win_bits, &ram_src, &scr_dst, srcCopy, NULL);
    }

    /* 5. Cross-depth 16-bit and 8-bit GWorlds (must decline depth check cleanly). */
    if (NewGWorld(&gw16, 16, &cross_b, NULL, NULL, 0) == noErr && gw16 != NULL) {
        PixMapHandle pm16 = GetGWorldPixMap(gw16);
        if (pm16 != NULL && LockPixels(pm16)) {
            Rect a = {0, 0, kCrossOffH, kCrossOffW};
            Rect b = {10, 12, 54, 84};
            Rect scr_src = {40, 40, 88, 120};
            Rect sub_dst = {8, 8, 56, 88};
            Rect scr_dst = {152, 260, 216, 356};

            SetGWorld(gw16, NULL);
            ClipRect(&a);
            rgb_from_u24(0x0030B070u, &fg);
            RGBForeColor(&fg);
            PaintRect(&a);
            rgb_from_u24(0x00D04060u, &bg);
            RGBBackColor(&bg);
            EraseRect(&b);
            RGBForeColor(&black);
            RGBBackColor(&white);
            CopyBits(win_bits, (BitMap *)*pm16, &scr_src, &sub_dst, srcCopy, NULL);

            SetGWorld(saved_port, saved_gd);
            SetPort(win);
            ClipRect(inner);
            RGBForeColor(&black);
            RGBBackColor(&white);
            CopyBits((BitMap *)*pm16, win_bits, &a, &scr_dst, srcCopy, NULL);
        }
        DisposeGWorld(gw16);
    }

    if (NewGWorld(&gw8, 8, &cross_b, NULL, NULL, 0) == noErr && gw8 != NULL) {
        PixMapHandle pm8 = GetGWorldPixMap(gw8);
        if (pm8 != NULL && LockPixels(pm8)) {
            Rect a = {0, 0, kCrossOffH, kCrossOffW};
            Rect b = {12, 16, 52, 80};
            Rect scr_dst = {152, 368, 216, 464};

            SetGWorld(gw8, NULL);
            ClipRect(&a);
            rgb_from_u24(0x002060E0u, &fg);
            RGBForeColor(&fg);
            PaintRect(&a);
            rgb_from_u24(0x00F0D020u, &bg);
            RGBBackColor(&bg);
            EraseRect(&b);

            SetGWorld(saved_port, saved_gd);
            SetPort(win);
            ClipRect(inner);
            RGBForeColor(&black);
            RGBBackColor(&white);
            CopyBits((BitMap *)*pm8, win_bits, &a, &scr_dst, srcCopy, NULL);
        }
        DisposeGWorld(gw8);
    }

    SetGWorld(saved_port, saved_gd);
    SetPort(win);
    ClipRect(inner);
    return true;
}

/* Suite 8: 8x4 boundary surface + non-zero bounds origin PixMap geometry check. */
static Boolean run_suite_8_boundary_geometry(WindowPtr win, GWorldPtr med_gw,
                                             Rect *inner)
{
    CGrafPtr saved_port = NULL;
    GDHandle saved_gd = NULL;
    PixMapHandle pm = GetGWorldPixMap(med_gw);
    short orig_row_bytes = (*pm)->rowBytes;
    Rect orig_bounds = (*pm)->bounds;
    uint8_t *base = (uint8_t *)GetPixBaseAddr(pm);
    BitMap *win_bits = &((GrafPtr)win)->portBits;
    RGBColor white = {0xFFFF, 0xFFFF, 0xFFFF};
    RGBColor black = {0x0000, 0x0000, 0x0000};
    RGBColor fg;
    Boolean guard_clean = true;
    unsigned i;

    /*
     * Carve an 8x4 32-bit surface (stride = 32 B, 128 B total) at base + 64
     * surrounded by 64 leading and 64 trailing 0xA5 guard bytes.
     */
    memset(base, 0xA5u, 256u);
    GetGWorld(&saved_port, &saved_gd);
    (*pm)->baseAddr = (Ptr)(base + 64u);
    (*pm)->rowBytes = (short)(0x8000u | 32u);
    {
        Rect b8x4 = {0, 0, 4, 8};
        Rect clip_8x4 = {0, 0, 4, 8};
        Rect r_edge = {0, 7, 4, 9}; /* x=7, width=2 clipped to x=7, width=1 */
        Rect r_full = {0, 0, 4, 7};
        (*pm)->bounds = b8x4;

        SetGWorld(med_gw, NULL);
        ClipRect(&clip_8x4);
        rgb_from_u24(0x002288EEu, &fg);
        RGBForeColor(&fg);
        PaintRect(&r_full);
        rgb_from_u24(0x00EE4422u, &fg);
        RGBForeColor(&fg);
        PaintRect(&r_edge);
    }

    for (i = 0u; i < 64u; ++i) {
        if (base[i] != 0xA5u || base[192u + i] != 0xA5u) {
            guard_clean = false;
        }
    }

    /* Blit the 8x4 surface onto the main window, plus a shifted-bounds PixMap test. */
    SetGWorld(saved_port, saved_gd);
    SetPort(win);
    ClipRect(inner);
    {
        Rect sr = {0, 0, 4, 8};
        Rect dr = {296, 260, 300, 268};
        RGBForeColor(&black);
        RGBBackColor(&white);
        CopyBits((BitMap *)*pm, win_bits, &sr, &dr, srcCopy, NULL);
    }

    /* Shifted bounds origin {-10, -12, 22, 20} (32x32 at stride 128 B). */
    (*pm)->baseAddr = (Ptr)base;
    (*pm)->rowBytes = (short)(0x8000u | 128u);
    {
        Rect shifted = {-10, -12, 22, 20};
        Rect fill_neg = {-8, -10, 18, 16};
        Rect scr_dst = {276, 280, 308, 312};
        (*pm)->bounds = shifted;

        SetGWorld(med_gw, NULL);
        ClipRect(&shifted);
        rgb_from_u24(0x0066CC44u, &fg);
        RGBForeColor(&fg);
        PaintRect(&shifted);
        rgb_from_u24(0x009933CCu, &fg);
        RGBForeColor(&fg);
        PaintRect(&fill_neg);

        SetGWorld(saved_port, saved_gd);
        SetPort(win);
        ClipRect(inner);
        RGBForeColor(&black);
        RGBBackColor(&white);
        CopyBits((BitMap *)*pm, win_bits, &shifted, &scr_dst, srcCopy, NULL);
    }

    (*pm)->baseAddr = (Ptr)base;
    (*pm)->rowBytes = orig_row_bytes;
    (*pm)->bounds = orig_bounds;
    SetGWorld(saved_port, saved_gd);
    SetPort(win);
    ClipRect(inner);
    return guard_clean;
}

static void digest_subrect_32(const uint8_t *fb_base, uint32_t stride,
                              int win_scr_x, int win_scr_y,
                              const Rect *r,
                              uint64_t *out_rgb24, uint64_t *out_raw32)
{
    uint64_t h_rgb = 14695981039346656037ULL;
    uint64_t h_raw = 14695981039346656037ULL;
    int x, y;

    for (y = r->top; y < r->bottom; ++y) {
        const uint32_t *row = (const uint32_t *)(
            fb_base + (uint32_t)(win_scr_y + y) * stride +
            (uint32_t)win_scr_x * 4u);
        for (x = r->left; x < r->right; ++x) {
            uint32_t raw = row[x];
            h_rgb = fnv1a_u32(h_rgb, raw & 0x00FFFFFFu);
            h_raw = fnv1a_u32(h_raw, raw);
        }
    }
    *out_rgb24 = h_rgb;
    *out_raw32 = h_raw;
}

static uint64_t digest_buffer_16(const uint8_t *base, uint32_t stride, int w, int h)
{
    uint64_t h16 = 14695981039346656037ULL;
    int x, y;

    for (y = 0; y < h; ++y) {
        const uint8_t *rp = base + (uint32_t)y * stride;
        for (x = 0; x < w; ++x) {
            const uint8_t *p = rp + (uint32_t)x * 2u;
            uint32_t v = ((uint32_t)p[0] << 8) | (uint32_t)p[1];
            h16 = fnv1a_u32(h16, v);
        }
    }
    return h16;
}

typedef struct ThresholdDigests {
    uint64_t px63_rgb24;
    uint64_t px63_raw32;
    uint64_t px64_rgb24;
    uint64_t px64_raw32;
    uint64_t px65_rgb24;
    uint64_t px65_raw32;
} ThresholdDigests;

/*
 * Suite 9: Exact 63, 64, and 65 pixel threshold coverage for both eligible
 *          32-bit solid fills (PaintRect/EraseRect) and simple 32-bit srcCopy
 *          CopyBits (RAM->Screen and Screen->Screen), verifying untouched
 *          per-tile sentinel borders and exact raw32 + rgb24 digests.
 */
static Boolean run_suite_9_threshold_63_64_65(WindowPtr win, GWorldPtr med_gw,
                                              const uint8_t *fb_base, uint32_t stride,
                                              int win_scr_x, int win_scr_y,
                                              Rect *inner, ThresholdDigests *out)
{
    static const struct {
        short w;
        short h;
        short w2;
        short h2;
        short tile_x;
        uint32_t fill_rgb;
        uint32_t erase_rgb;
    } kAreas[3] = {
        { 9,  7,  7,  9,  24, 0x00C83040u, 0x0030A860u }, /* 63 px (< 64: decline small) */
        { 8,  8, 16,  4, 176, 0x003060D0u, 0x00D89028u }, /* 64 px (== 64: admit accel)  */
        {13,  5,  5, 13, 328, 0x009040C8u, 0x0028B8A8u }  /* 65 px (> 64: admit accel)   */
    };
    static const uint32_t kTileBorderRgb = 0x00523874u;
    PixMapHandle src_pm = GetGWorldPixMap(med_gw);
    BitMap *win_bits = &((GrafPtr)win)->portBits;
    RGBColor white = {0xFFFF, 0xFFFF, 0xFFFF};
    RGBColor black = {0x0000, 0x0000, 0x0000};
    RGBColor fg, bg;
    Boolean ok = true;
    unsigned a;

    memset(out, 0, sizeof *out);
    seed_gworld_32(med_gw, kMedOffW, kMedOffH, 0x00636465u);
    PenNormal();
    ClipRect(inner);

    for (a = 0u; a < 3u; ++a) {
        short tx = kAreas[a].tile_x;
        short ty = 24;
        short tw = 140;
        short th = 72;
        Rect tile = {ty, tx, (short)(ty + th), (short)(tx + tw)};
        /* Four sub-rects inside tile with >= 4 px sentinel border around all edges:
         *  1. PaintRect (w x h)
         *  2. EraseRect (w2 x h2)
         *  3. RAM->Screen srcCopy (w x h)
         *  4. Screen->Screen srcCopy (w2 x h2) */
        Rect r_fill = {(short)(ty + 8), (short)(tx + 8),
                       (short)(ty + 8 + kAreas[a].h), (short)(tx + 8 + kAreas[a].w)};
        Rect r_erase = {(short)(ty + 8), (short)(tx + 36),
                        (short)(ty + 8 + kAreas[a].h2), (short)(tx + 36 + kAreas[a].w2)};
        Rect sr_ram = {4, 4, (short)(4 + kAreas[a].h), (short)(4 + kAreas[a].w)};
        Rect dr_ram = {(short)(ty + 8), (short)(tx + 68),
                       (short)(ty + 8 + kAreas[a].h), (short)(tx + 68 + kAreas[a].w)};
        Rect dr_scr = {(short)(ty + 40), (short)(tx + 68),
                       (short)(ty + 40 + kAreas[a].h2), (short)(tx + 40 + kAreas[a].w2)};
        Rect sr_scr = {(short)(ty + 8), (short)(tx + 36),
                       (short)(ty + 8 + kAreas[a].h2), (short)(tx + 36 + kAreas[a].w2)};
        uint64_t rgb_h = 0ULL, raw_h = 0ULL;
        int x, y;

        rgb_from_u24(kTileBorderRgb, &fg);
        RGBForeColor(&fg);
        PaintRect(&tile);

        rgb_from_u24(kAreas[a].fill_rgb, &fg);
        RGBForeColor(&fg);
        PaintRect(&r_fill);

        rgb_from_u24(kAreas[a].erase_rgb, &bg);
        RGBBackColor(&bg);
        EraseRect(&r_erase);

        RGBForeColor(&black);
        RGBBackColor(&white);
        CopyBits((BitMap *)*src_pm, win_bits, &sr_ram, &dr_ram, srcCopy, NULL);
        CopyBits(win_bits, win_bits, &sr_scr, &dr_scr, srcCopy, NULL);

        /* Verify 4-px outer border of each area tile stayed untouched. */
        for (y = tile.top; y < tile.bottom; ++y) {
            const uint32_t *row = (const uint32_t *)(
                fb_base + (uint32_t)(win_scr_y + y) * stride +
                (uint32_t)win_scr_x * 4u);
            for (x = tile.left; x < tile.right; ++x) {
                if (x < tile.left + 4 || x >= tile.right - 4 ||
                    y < tile.top + 4 || y >= tile.bottom - 4) {
                    if ((row[x] & 0x00FFFFFFu) != kTileBorderRgb) {
                        ok = false;
                    }
                }
            }
        }

        digest_subrect_32(fb_base, stride, win_scr_x, win_scr_y, &tile, &rgb_h, &raw_h);
        if (a == 0u) {
            out->px63_rgb24 = rgb_h;
            out->px63_raw32 = raw_h;
        } else if (a == 1u) {
            out->px64_rgb24 = rgb_h;
            out->px64_raw32 = raw_h;
        } else {
            out->px65_rgb24 = rgb_h;
            out->px65_raw32 = raw_h;
        }
    }
    return ok;
}

typedef struct XorCaseReceipt {
    uint64_t first_rgb24;
    uint64_t first_raw32;
    Boolean changed_ok;
    Boolean restored_ok;
    Boolean clipped_ok;
    Boolean border_ok;
} XorCaseReceipt;

typedef struct XorFallbackReceipts {
    XorCaseReceipt xor32[2];
    XorCaseReceipt xor16[2];
} XorFallbackReceipts;

/*
 * Suite 10: Colored srcXor & notSrcXor fallback contracts at 32-bit and 16-bit
 *           over white (checking 1st XOR result + exact restoration after 2nd
 *           XOR, clipped edge, untouched border), plus clipped pattern fill.
 */
static Boolean run_suite_10_colored_xor_fallback(WindowPtr win,
                                                 GWorldPtr med_gw,
                                                 const uint8_t *fb_base, uint32_t stride,
                                                 int win_scr_x, int win_scr_y,
                                                 Rect *inner,
                                                 XorFallbackReceipts *out)
{
    static const uint32_t kBorderRgb = 0x002A6F4Eu;
    static const uint32_t kWhiteRgb = 0x00FFFFFFu;
    static const struct {
        short mode;
        short tile_x;
    } kModes[2] = {
        { srcXor,     24 },
        { notSrcXor, 120 }
    };
    CGrafPtr saved_port = NULL;
    GDHandle saved_gd = NULL;
    PixMapHandle src32_pm = GetGWorldPixMap(med_gw);
    BitMap *win_bits = &((GrafPtr)win)->portBits;
    RGBColor white = {0xFFFF, 0xFFFF, 0xFFFF};
    RGBColor black = {0x0000, 0x0000, 0x0000};
    RGBColor fg;
    Boolean all_ok = true;
    unsigned m;

    memset(out, 0, sizeof *out);

    /* Paint a vivid colored 32x24 source into med_gw (crimson, cyan, green). */
    GetGWorld(&saved_port, &saved_gd);
    SetGWorld(med_gw, NULL);
    PenNormal();
    {
        Rect full_src = {0, 0, 24, 32};
        Rect b1 = {0, 0, 24, 12};
        Rect b2 = {0, 12, 24, 22};
        Rect b3 = {0, 22, 24, 32};
        ClipRect(&full_src);
        rgb_from_u24(0x00E02040u, &fg); RGBForeColor(&fg); PaintRect(&b1);
        rgb_from_u24(0x0020B0E0u, &fg); RGBForeColor(&fg); PaintRect(&b2);
        rgb_from_u24(0x0040C030u, &fg); RGBForeColor(&fg); PaintRect(&b3);
    }
    SetGWorld(saved_port, saved_gd);
    SetPort(win);
    PenNormal();

    /* 1. 32-bit on-screen colored srcXor and notSrcXor over white. */
    for (m = 0u; m < 2u; ++m) {
        short tx = kModes[m].tile_x;
        short ty = 112;
        Rect tile = {ty, tx, (short)(ty + 44), (short)(tx + 56)};
        Rect white_box = {(short)(ty + 4), (short)(tx + 4),
                          (short)(ty + 40), (short)(tx + 52)};
        Rect dst_r = {(short)(ty + 10), (short)(tx + 10),
                      (short)(ty + 34), (short)(tx + 42)}; /* 32x24 */
        /* Clip off right 8 px and bottom 6 px of dst_r to exercise clipped edge. */
        Rect clip_r = {(short)(ty + 4), (short)(tx + 4),
                       (short)(ty + 28), (short)(tx + 34)};
        Rect src_r = {0, 0, 24, 32};
        uint64_t b_rgb = 0ULL, b_raw = 0ULL;
        uint64_t f_rgb = 0ULL, f_raw = 0ULL;
        uint64_t r_rgb = 0ULL, r_raw = 0ULL;
        Boolean clipped_ok = true;
        Boolean border_ok = true;
        Boolean restored_ok = false;
        Boolean changed_ok = false;
        int x, y;

        ClipRect(inner);
        rgb_from_u24(kBorderRgb, &fg); RGBForeColor(&fg); PaintRect(&tile);
        rgb_from_u24(kWhiteRgb, &fg); RGBForeColor(&fg); PaintRect(&white_box);
        digest_subrect_32(fb_base, stride, win_scr_x, win_scr_y, &tile, &b_rgb, &b_raw);

        /* 1st colored XOR over white with clipped right/bottom edge. */
        ClipRect(&clip_r);
        RGBForeColor(&black);
        RGBBackColor(&white);
        CopyBits((BitMap *)*src32_pm, win_bits, &src_r, &dst_r, kModes[m].mode, NULL);
        digest_subrect_32(fb_base, stride, win_scr_x, win_scr_y, &tile, &f_rgb, &f_raw);
        changed_ok = (f_rgb != b_rgb && f_raw != b_raw);

        for (y = tile.top; y < tile.bottom; ++y) {
            const uint32_t *row = (const uint32_t *)(
                fb_base + (uint32_t)(win_scr_y + y) * stride +
                (uint32_t)win_scr_x * 4u);
            for (x = tile.left; x < tile.right; ++x) {
                uint32_t px = row[x] & 0x00FFFFFFu;
                if (x < white_box.left || x >= white_box.right ||
                    y < white_box.top || y >= white_box.bottom) {
                    if (px != kBorderRgb) border_ok = false;
                } else if (x >= clip_r.right || y >= clip_r.bottom) {
                    if (px != kWhiteRgb) clipped_ok = false;
                }
            }
        }

        /* 2nd colored XOR must restore every pixel back to exact pre-draw state. */
        CopyBits((BitMap *)*src32_pm, win_bits, &src_r, &dst_r, kModes[m].mode, NULL);
        digest_subrect_32(fb_base, stride, win_scr_x, win_scr_y, &tile, &r_rgb, &r_raw);
        restored_ok = (r_rgb == b_rgb && r_raw == b_raw);

        {
            Boolean case_ok = changed_ok && restored_ok && clipped_ok && border_ok;
            out->xor32[m].first_rgb24 = f_rgb;
            out->xor32[m].first_raw32 = f_raw;
            out->xor32[m].changed_ok = changed_ok;
            out->xor32[m].restored_ok = restored_ok;
            out->xor32[m].clipped_ok = clipped_ok;
            out->xor32[m].border_ok = border_ok;
            all_ok = all_ok && case_ok;
        }
    }

    /* 2. 16-bit GWorld colored srcXor and notSrcXor over white. */
    {
        GWorldPtr gw16_src = NULL, gw16_dst = NULL;
        Rect b_src16 = {0, 0, 24, 32};
        Rect b_dst16 = {0, 0, 44, 56};
        if (NewGWorld(&gw16_src, 16, &b_src16, NULL, NULL, 0) == noErr && gw16_src != NULL &&
            NewGWorld(&gw16_dst, 16, &b_dst16, NULL, NULL, 0) == noErr && gw16_dst != NULL) {
            PixMapHandle pm16_s = GetGWorldPixMap(gw16_src);
            PixMapHandle pm16_d = GetGWorldPixMap(gw16_dst);
            if (pm16_s != NULL && pm16_d != NULL && LockPixels(pm16_s) && LockPixels(pm16_d)) {
                const uint8_t *d_base = (const uint8_t *)GetPixBaseAddr(pm16_d);
                uint32_t d_stride = (uint32_t)((*pm16_d)->rowBytes & 0x3FFFu);
                Rect s1 = {0, 0, 24, 12}, s2 = {0, 12, 24, 22}, s3 = {0, 22, 24, 32};
                Rect white_box = {4, 4, 40, 52};
                Rect dst_r = {10, 10, 34, 42};
                Rect clip_r = {4, 4, 28, 34};

                SetGWorld(gw16_src, NULL);
                PenNormal();
                ClipRect(&b_src16);
                rgb_from_u24(0x00E02040u, &fg); RGBForeColor(&fg); PaintRect(&s1);
                rgb_from_u24(0x0020B0E0u, &fg); RGBForeColor(&fg); PaintRect(&s2);
                rgb_from_u24(0x0040C030u, &fg); RGBForeColor(&fg); PaintRect(&s3);

                for (m = 0u; m < 2u; ++m) {
                    uint64_t b16, f16, r16;
                    uint16_t border_px16, white_px16;
                    Boolean clipped_ok = true, border_ok = true;
                    Boolean changed_ok = false, restored_ok = false;
                    int x, y;

                    SetGWorld(gw16_dst, NULL);
                    PenNormal();
                    ClipRect(&b_dst16);
                    rgb_from_u24(kBorderRgb, &fg); RGBForeColor(&fg); PaintRect(&b_dst16);
                    rgb_from_u24(kWhiteRgb, &fg); RGBForeColor(&fg); PaintRect(&white_box);
                    border_px16 = (uint16_t)(((uint16_t)d_base[0] << 8) | d_base[1]);
                    white_px16 = (uint16_t)(((uint16_t)d_base[4u * d_stride + 8u] << 8) |
                                            d_base[4u * d_stride + 9u]);
                    b16 = digest_buffer_16(d_base, d_stride, 56, 44);

                    ClipRect(&clip_r);
                    RGBForeColor(&black);
                    RGBBackColor(&white);
                    CopyBits((BitMap *)*pm16_s, (BitMap *)*pm16_d,
                             &b_src16, &dst_r, kModes[m].mode, NULL);
                    f16 = digest_buffer_16(d_base, d_stride, 56, 44);
                    changed_ok = (f16 != b16);

                    for (y = 0; y < 44; ++y) {
                        const uint8_t *rp = d_base + (uint32_t)y * d_stride;
                        for (x = 0; x < 56; ++x) {
                            uint16_t px16 = (uint16_t)(((uint16_t)rp[x * 2] << 8) | rp[x * 2 + 1]);
                            if (x < 4 || x >= 52 || y < 4 || y >= 40) {
                                if (px16 != border_px16) border_ok = false;
                            } else if (x >= clip_r.right || y >= clip_r.bottom) {
                                if (px16 != white_px16) clipped_ok = false;
                            }
                        }
                    }

                    CopyBits((BitMap *)*pm16_s, (BitMap *)*pm16_d,
                             &b_src16, &dst_r, kModes[m].mode, NULL);
                    r16 = digest_buffer_16(d_base, d_stride, 56, 44);
                    restored_ok = (r16 == b16);

                    {
                        Boolean case_ok = changed_ok && restored_ok && clipped_ok && border_ok;
                        out->xor16[m].first_rgb24 = f16;
                        out->xor16[m].changed_ok = changed_ok;
                        out->xor16[m].restored_ok = restored_ok;
                        out->xor16[m].clipped_ok = clipped_ok;
                        out->xor16[m].border_ok = border_ok;
                        all_ok = all_ok && case_ok;
                    }
                }
            } else {
                all_ok = false;
            }
        } else {
            all_ok = false;
        }
        if (gw16_src != NULL) DisposeGWorld(gw16_src);
        if (gw16_dst != NULL) DisposeGWorld(gw16_dst);
    }

    /* 3. Clipped pattern fill with untouched sentinel border (must decline shape). */
    SetGWorld(saved_port, saved_gd);
    SetPort(win);
    PenNormal();
    {
        Rect pat_tile = {112, 216, 156, 272};
        Rect pat_inner = {116, 220, 152, 268};
        Rect pat_clip = {116, 220, 140, 250};
        Rect pat_draw = {120, 224, 148, 264};
        RGBColor bg;
        int x, y;

        ClipRect(inner);
        rgb_from_u24(kBorderRgb, &fg); RGBForeColor(&fg); PaintRect(&pat_tile);
        rgb_from_u24(kWhiteRgb, &fg); RGBForeColor(&fg); PaintRect(&pat_inner);
        ClipRect(&pat_clip);
        rgb_from_u24(0x001848A8u, &fg); RGBForeColor(&fg);
        rgb_from_u24(0x00E8C030u, &bg); RGBBackColor(&bg);
        FillRect(&pat_draw, &qd.gray);

        for (y = pat_tile.top; y < pat_tile.bottom; ++y) {
            const uint32_t *row = (const uint32_t *)(
                fb_base + (uint32_t)(win_scr_y + y) * stride +
                (uint32_t)win_scr_x * 4u);
            for (x = pat_tile.left; x < pat_tile.right; ++x) {
                uint32_t px = row[x] & 0x00FFFFFFu;
                if (x < pat_inner.left || x >= pat_inner.right ||
                    y < pat_inner.top || y >= pat_inner.bottom) {
                    if (px != kBorderRgb) all_ok = false;
                } else if (x >= pat_clip.right || y >= pat_clip.bottom) {
                    if (px != kWhiteRgb) all_ok = false;
                }
            }
        }
    }

    ClipRect(inner);
    return all_ok;
}

/*
 * Suite 11: the screen in Thousands (NS_SHEEPSTATION_DISPLAY_ACCEL_16BIT).
 * Every line it logs must match the unaccelerated arm. It leaves the 32-bit suites'
 * digests alone: they are taken before the depth changes, and main() restores it.
 */
static void log_depth16(TbLog *log, const char *step, const uint8_t *origin16,
                        uint32_t stride, uint64_t *running)
{
    uint64_t h = digest_buffer_16(origin16, stride, kWinW, kWinH);
    *running = fnv1a_u32(fnv1a_u32(*running, (uint32_t)(h >> 32)), (uint32_t)h);
    tb_log_line(log, "DEPTH16_STEP %s raw16=0x%08lx%08lx", step,
                (unsigned long)(h >> 32), (unsigned long)(h & 0xffffffffu));
}

static void color16(uint32_t rgb, Boolean fore)
{
    RGBColor c;
    rgb_from_u24(rgb, &c);
    if (fore) RGBForeColor(&c); else RGBBackColor(&c);
}

static Boolean run_suite_11_depth16(TbLog *log, WindowPtr win, GDHandle gd)
{
    static const short kShift[9][2] = {
        {0, 0}, {7, 0}, {-7, 0}, {0, 5}, {0, -5}, {3, 9}, {-3, -9}, {11, -4}, {-11, 4}
    };
    static const short kModes[4] = { srcOr, srcXor, notSrcCopy, srcBic };
    Rect full = {0, 0, kWinH, kWinW};
    Rect inner = {kGuardPx, kGuardPx, kWinH - kGuardPx, kWinW - kGuardPx};
    Rect gw_b = {0, 0, 180, 241};       /* odd width: rows end on half a word */
    CGrafPtr saved_port;
    GDHandle saved_gd;
    PixMapHandle pm;
    GWorldPtr gw = NULL, gw32 = NULL;
    BitMap *bits = &((GrafPtr)win)->portBits;
    uint8_t *origin16, *base;
    uint32_t stride, gw_stride, rng = 0x16161616u;
    uint64_t running = 14695981039346656037ULL, before, mutated;
    Point pt = {0, 0};
    uint16_t *px, keep;
    uint32_t guard16, guard_bad = 0u;
    Boolean ok;
    int i, x, y;

    if (SetDepth(gd, 16, 1, 1) != noErr || (*(*gd)->gdPMap)->pixelSize != 16) {
        tb_log_line(log, "FAIL DEPTH16 set_depth pixelSize=%d",
                    (int)(*(*gd)->gdPMap)->pixelSize);
        return false;
    }
    SetPort(win);
    HideCursor();
    PenNormal();
    pm = (*gd)->gdPMap;
    stride = (uint32_t)((*pm)->rowBytes & 0x3FFFu);
    LocalToGlobal(&pt);
    origin16 = (uint8_t *)GetPixBaseAddr(pm) +
               (uint32_t)(pt.v - (*pm)->bounds.top) * stride +
               (uint32_t)(pt.h - (*pm)->bounds.left) * 2u;
    tb_log_line(log, "INFO DEPTH16 rowBytes=%lu", (unsigned long)stride);

    if (NewGWorld(&gw, 16, &gw_b, NULL, NULL, 0) != noErr || gw == NULL ||
        NewGWorld(&gw32, 32, &gw_b, NULL, NULL, 0) != noErr || gw32 == NULL ||
        !LockPixels(GetGWorldPixMap(gw)) || !LockPixels(GetGWorldPixMap(gw32))) {
        tb_log_line(log, "FAIL DEPTH16 gworld");
        if (gw != NULL) DisposeGWorld(gw);
        if (gw32 != NULL) DisposeGWorld(gw32);
        ShowCursor();
        return false;
    }
    base = (uint8_t *)GetPixBaseAddr(GetGWorldPixMap(gw));
    gw_stride = (uint32_t)((*GetGWorldPixMap(gw))->rowBytes & 0x3FFFu);

    ClipRect(&full);
    color16(kGuardRgb, true);
    PaintRect(&full);
    guard16 = ((uint32_t)origin16[0] << 8) | origin16[1];
    ClipRect(&inner);

    /* Solid fills: odd left edges and widths, both pens, clipping, 63/64/65 px, columns. */
    for (i = 0; i < 160; ++i) {
        Rect rc;
        uint32_t a = xs32(&rng), b = xs32(&rng);
        rc.left = (short)(a % 500u) - 4;
        rc.top = (short)((a >> 16) % 320u);
        rc.right = rc.left + 1 + (short)(b % 97u);
        rc.bottom = rc.top + 1 + (short)((b >> 16) % 61u);
        color16(xs32(&rng) & 0xffffffu, true);
        color16(xs32(&rng) & 0xffffffu, false);
        switch (i & 3) {
        case 0: PaintRect(&rc); break;
        case 1: EraseRect(&rc); break;
        case 2: FillRect(&rc, &qd.black); break;
        default: PenMode(notPatCopy); PaintRect(&rc); PenNormal(); break;
        }
    }
    for (i = 0; i < 8; ++i) {
        static const short kWH[8][2] = {
            {9, 7}, {8, 8}, {13, 5}, {1, 100}, {2, 100}, {3, 100}, {1, 64}, {64, 1}
        };
        Rect rc;
        rc.left = 21 + i * 53 + (i & 1);
        rc.top = 40 + i * 3;
        rc.right = rc.left + kWH[i][0];
        rc.bottom = rc.top + kWH[i][1];
        color16(0x00FF8010u + (uint32_t)i * 0x00000A07u, true);
        PaintRect(&rc);
    }
    log_depth16(log, "fills", origin16, stride, &running);

    /* Screen to screen, every overlap direction. */
    color16(0x000000u, true);
    color16(0xFFFFFFu, false);
    for (i = 0; i < 9; ++i) {
        Rect sr = {60, 61, 201, 262}, dr = sr;
        OffsetRect(&sr, (short)(i * 17), (short)(i * 5));
        dr = sr;
        OffsetRect(&dr, kShift[i][0], kShift[i][1]);
        CopyBits(bits, bits, &sr, &dr, srcCopy, NULL);
    }
    log_depth16(log, "overlap", origin16, stride, &running);

    /* Offscreen: raw pixels with the unused top bit set, then fills and RAM overlap. */
    for (y = 0; y < 180; ++y) {
        for (x = 0; x < 241; ++x) {
            *(uint16_t *)(base + (uint32_t)y * gw_stride + (uint32_t)x * 2u) =
                (uint16_t)xs32(&rng);
        }
    }
    GetGWorld(&saved_port, &saved_gd);
    SetGWorld(gw, NULL);
    ClipRect(&gw_b);
    {
        Rect f = {11, 13, 90, 114}, e = {30, 5, 41, 240};
        color16(0x0040C0E8u, true);
        PaintRect(&f);
        color16(0x00C02848u, false);
        EraseRect(&e);
        color16(0x000000u, true);
        color16(0xFFFFFFu, false);
        for (i = 0; i < 9; ++i) {
            Rect sr = {20, 21, 150, 200}, dr = sr;
            OffsetRect(&dr, kShift[i][0], kShift[i][1]);
            CopyBits((BitMap *)*GetGWorldPixMap(gw), (BitMap *)*GetGWorldPixMap(gw),
                     &sr, &dr, srcCopy, NULL);
        }
    }
    SetGWorld(gw32, NULL);
    ClipRect(&gw_b);
    color16(0x00207850u, true);
    PaintRect(&gw_b);
    SetGWorld(saved_port, saved_gd);
    SetPort(win);
    color16(0x000000u, true);
    color16(0xFFFFFFu, false);
    {
        Rect a = {0, 0, 121, 201}, b = {31, 33, 152, 234}, c = {150, 251, 271, 452};
        Rect d = {100, 41, 160, 98}, e = {60, 300, 120, 357};
        BitMap *off = (BitMap *)*GetGWorldPixMap(gw);
        CopyBits(off, bits, &a, &b, srcCopy, NULL);     /* RAM to screen */
        CopyBits(bits, off, &b, &a, srcCopy, NULL);     /* and back */
        CopyBits(off, bits, &a, &c, srcCopy, NULL);
        CopyBits((BitMap *)*GetGWorldPixMap(gw32), bits, &d, &e, srcCopy, NULL);
        log_depth16(log, "offscreen", origin16, stride, &running);

        /* Colorized copies, other modes, scaling and patterns. */
        color16(0x00D02020u, true);
        color16(0x0020D0F0u, false);
        CopyBits(off, bits, &a, &c, srcCopy, NULL);
        CopyBits(bits, bits, &b, &c, srcCopy, NULL);
        log_depth16(log, "colorized", origin16, stride, &running);
        for (i = 0; i < 4; ++i) {
            OffsetRect(&c, -9, 7);
            CopyBits(off, bits, &a, &c, kModes[i], NULL);
        }
        CopyBits(off, bits, &a, &e, srcCopy, NULL);
        FillRect(&d, &qd.gray);
        InvertRect(&e);
        log_depth16(log, "other_modes", origin16, stride, &running);
    }
    before = digest_buffer_16(base, gw_stride, 241, 180);
    tb_log_line(log, "DEPTH16_STEP gworld raw16=0x%08lx%08lx",
                (unsigned long)(before >> 32), (unsigned long)(before & 0xffffffffu));

    for (y = 0; y < kWinH; ++y) {
        for (x = 0; x < kWinW; ++x) {
            const uint8_t *p = origin16 + (uint32_t)y * stride + (uint32_t)x * 2u;
            if ((x < kGuardPx || x >= kWinW - kGuardPx || y < kGuardPx ||
                 y >= kWinH - kGuardPx) &&
                (((uint32_t)p[0] << 8) | p[1]) != guard16) ++guard_bad;
        }
    }
    /* One changed pixel must change the digest. */
    before = digest_buffer_16(origin16, stride, kWinW, kWinH);
    px = (uint16_t *)(origin16 + 170u * stride + 512u);
    keep = *px;
    *px = keep ^ 1u;
    mutated = digest_buffer_16(origin16, stride, kWinW, kWinH);
    *px = keep;
    ShowCursor();

    ok = guard_bad == 0u && mutated != before;
    tb_log_line(log, "%s DEPTH16_DIGEST all=0x%08lx%08lx guard_bad=%lu neg_control=%d",
                ok ? "PASS" : "FAIL", (unsigned long)(running >> 32),
                (unsigned long)(running & 0xffffffffu), (unsigned long)guard_bad,
                (int)(mutated != before));
    DisposeGWorld(gw);
    DisposeGWorld(gw32);
    return ok;
}

static Boolean commit_stage_digest(TbLog *log, long jpos, const char *tag,
                                   const uint8_t *fb_base, uint32_t stride,
                                   int win_scr_x, int win_scr_y,
                                   Boolean extra_ok)
{
    CanvasDigest d;
    char detail[320];
    Boolean ok;

    digest_window_pixels(fb_base, stride, win_scr_x, win_scr_y, &d);
    ok = extra_ok && (d.guard_bad == 0u);
    snprintf(detail, sizeof detail,
             "%s rgb24=0x%08lx%08lx raw32=0x%08lx%08lx guard_bad=%lu",
             tag,
             (unsigned long)(d.rgb24_fnv1a >> 32),
             (unsigned long)(d.rgb24_fnv1a & 0xffffffffu),
             (unsigned long)(d.raw32_fnv1a >> 32),
             (unsigned long)(d.raw32_fnv1a & 0xffffffffu),
             (unsigned long)d.guard_bad);
    (void)tb_journal_commit(log, jpos, ok ? "PASS" : "FAIL", detail);
    return ok;
}

int main(void)
{
    TbLog log;
    char expect_mode[64];
    GDHandle main_gd;
    PixMapHandle screen_pm;
    uint8_t *fb_base;
    uint32_t stride;
    int scr_w, scr_h, depth, win_scr_x, win_scr_y;
    Rect win_bounds = {kWinTop, kWinLeft, kWinTop + kWinH, kWinLeft + kWinW};
    Rect full_rect = {0, 0, kWinH, kWinW};
    Rect inner_rect = {kGuardPx, kGuardPx, kWinH - kGuardPx, kWinW - kGuardPx};
    WindowPtr win = NULL;
    GWorldPtr med_gw = NULL;
    GWorldPtr big32_gw = NULL;
    Point origin = {0, 0};
    RGBColor fg;
    CanvasDigest digest, mutated_rgb, mutated_pad, restored;
    uint64_t odd_rgb = 0ULL, odd_raw = 0ULL;
    uint64_t off_rgb = 0ULL, off_raw = 0ULL;
    ThresholdDigests thresh_digests;
    XorFallbackReceipts xor_receipts;
    long jpos = 0;
    Boolean all_ok = true;
    unsigned rc = 0u;

    gt_init_toolbox();
    expect_mode[0] = '\0';
    (void)read_text_token("\pqd_accel_expect.txt", expect_mode, sizeof expect_mode);

    if (!tb_log_open(&log, "qd_accel_probe.txt", 1u)) {
        return 1;
    }
    tb_log_line(&log, "BEGIN qd_accel_probe expect=%s ticks=%lu",
                expect_mode[0] ? expect_mode : "any",
                (unsigned long)TickCount());

    main_gd = GetMainDevice();
    if (main_gd == NULL || (*main_gd)->gdPMap == NULL) {
        tb_log_line(&log, "FAIL SCREEN_DEVICE main_gd_null");
        rc = 2u;
        goto out;
    }
    screen_pm = (*main_gd)->gdPMap;
    (void)LockPixels(screen_pm);
    fb_base = (uint8_t *)GetPixBaseAddr(screen_pm);
    stride = (uint32_t)((*screen_pm)->rowBytes & 0x3FFFu);
    depth = (int)(*screen_pm)->pixelSize;
    scr_w = (int)((*screen_pm)->bounds.right - (*screen_pm)->bounds.left);
    scr_h = (int)((*screen_pm)->bounds.bottom - (*screen_pm)->bounds.top);
    tb_log_line(&log,
                "INFO MODE depth=%d mode=%dx%d rowBytes=%lu baseAddr=0x%08lx gdRefNum=%d",
                depth, scr_w, scr_h, (unsigned long)stride,
                (unsigned long)(uintptr_t)fb_base, (int)(*main_gd)->gdRefNum);

    if (fb_base == NULL || depth != 32 ||
        scr_w < kWinLeft + kWinW || scr_h < kWinTop + kWinH) {
        tb_log_line(&log, "FAIL SCREEN_GEOMETRY depth=%d size=%dx%d",
                    depth, scr_w, scr_h);
        rc = 3u;
        goto out;
    }

    /* Trigger kTaskLevel DoDriverIO status so post-READY NDRV registration is armed. */
    {
        uint32_t cur_mode_id = 0u;
        uint16_t cur_depth_mode = 0u;
        OSErr st_err = issue_task_level_display_status(
            (*main_gd)->gdRefNum, &cur_mode_id, &cur_depth_mode);
        tb_log_line(&log,
                    "%s DRIVER_STATUS err=%d mode_id=0x%08lx depth_mode=0x%04x",
                    st_err == noErr ? "PASS" : "FAIL",
                    (int)st_err, (unsigned long)cur_mode_id, (unsigned)cur_depth_mode);
        if (st_err != noErr) {
            all_ok = false;
        }
    }

    if (!check_display_caps(&log, expect_mode)) {
        all_ok = false;
    }

    {
        Rect med_b = {0, 0, kMedOffH, kMedOffW};
        Rect big_b = {0, 0, kBigOffH, kBigOffW};
        if (NewGWorld(&med_gw, 32, &med_b, NULL, NULL, 0) != noErr || med_gw == NULL ||
            !LockPixels(GetGWorldPixMap(med_gw))) {
            tb_log_line(&log, "FAIL GWORLD_ALLOC med_gw");
            rc = 4u;
            goto out;
        }
        if (NewGWorld(&big32_gw, 32, &big_b, NULL, NULL, 0) != noErr || big32_gw == NULL ||
            !LockPixels(GetGWorldPixMap(big32_gw))) {
            tb_log_line(&log, "FAIL GWORLD_ALLOC big32_gw");
            rc = 5u;
            goto out;
        }
        seed_gworld_32(med_gw, kMedOffW, kMedOffH, 0x00112233u);
    }

    win = NewCWindow(NULL, &win_bounds, "\pQD Accel Ready", true,
                     documentProc, (WindowPtr)-1L, false, 0L);
    if (win == NULL) {
        tb_log_line(&log, "FAIL WINDOW create");
        rc = 6u;
        goto out;
    }
    SelectWindow(win);
    SetPort(win);

    /* Paint sentinel + outer 16-px guard ring and validate updateRgn before Ready wait. */
    ClipRect(&full_rect);
    rgb_from_u24(kGuardRgb, &fg);
    RGBForeColor(&fg);
    PaintRect(&full_rect);
    ValidRect(&full_rect);

    if (!wait_for_key_char(win, 'g', 'G', kStartWaitTicks)) {
        tb_log_line(&log, "FAIL HANDSHAKE start_timeout");
        rc = 7u;
        goto out;
    }
    SetWTitle(win, "\pQD Accel Running");
    SetPort(win);

    /* Re-read live GDevice PixMap after foreground handshake in case mode switched. */
    screen_pm = (*main_gd)->gdPMap;
    (void)LockPixels(screen_pm);
    fb_base = (uint8_t *)GetPixBaseAddr(screen_pm);
    stride = (uint32_t)((*screen_pm)->rowBytes & 0x3FFFu);
    origin.h = 0;
    origin.v = 0;
    LocalToGlobal(&origin);
    win_scr_x = (int)(origin.h - (*screen_pm)->bounds.left);
    win_scr_y = (int)(origin.v - (*screen_pm)->bounds.top);

    HideCursor();

    /* Authenticate direct framebuffer correspondence. */
    ClipRect(&full_rect);
    rgb_from_u24(kSentinelRgb, &fg);
    RGBForeColor(&fg);
    PaintRect(&full_rect);
    {
        const uint32_t *p0 = (const uint32_t *)(
            fb_base + (uint32_t)win_scr_y * stride + (uint32_t)win_scr_x * 4u);
        uint32_t got = (*p0) & 0x00FFFFFFu;
        if (got != kSentinelRgb) {
            ShowCursor();
            tb_log_line(&log, "FAIL PIXMAP_AUTH expected=0x%06lx got=0x%06lx at=(%d,%d)",
                        (unsigned long)kSentinelRgb, (unsigned long)got,
                        win_scr_x, win_scr_y);
            rc = 8u;
            goto out;
        }
        tb_log_line(&log, "PASS PIXMAP_AUTH win_origin=(%d,%d) sentinel=0x%06lx",
                    win_scr_x, win_scr_y, (unsigned long)got);
    }

    /* Paint outer 16-px guard ring once; all 8 suites must leave all 26,240 px intact. */
    ClipRect(&full_rect);
    rgb_from_u24(kGuardRgb, &fg);
    RGBForeColor(&fg);
    PaintRect(&full_rect);

    if (!tb_journal_begin(&log, "SUITE_1_SOLID_FILLS", &jpos)) { rc = 9u; ShowCursor(); goto out; }
    run_suite_1_solid_fills(&inner_rect);
    all_ok = commit_stage_digest(&log, jpos, "SUITE_1_SOLID_FILLS", fb_base, stride, win_scr_x, win_scr_y, true) && all_ok;

    if (!tb_journal_begin(&log, "SUITE_2_CLIPPED_EDGES", &jpos)) { rc = 10u; ShowCursor(); goto out; }
    run_suite_2_clipped_edges(win, med_gw, &inner_rect);
    all_ok = commit_stage_digest(&log, jpos, "SUITE_2_CLIPPED_EDGES", fb_base, stride, win_scr_x, win_scr_y, true) && all_ok;

    if (!tb_journal_begin(&log, "SUITE_3_ODD_STRIDES", &jpos)) { rc = 11u; ShowCursor(); goto out; }
    {
        Boolean odd_ok = run_suite_3_odd_strides(win, med_gw, &inner_rect, &odd_rgb, &odd_raw);
        all_ok = commit_stage_digest(&log, jpos, "SUITE_3_ODD_STRIDES", fb_base, stride, win_scr_x, win_scr_y, odd_ok) && all_ok;
    }
    seed_gworld_32(med_gw, kMedOffW, kMedOffH, 0x00445566u);

    if (!tb_journal_begin(&log, "SUITE_4_OVERLAP_BIDIR", &jpos)) { rc = 12u; ShowCursor(); goto out; }
    run_suite_4_overlap_bidir(win, med_gw, &inner_rect);
    all_ok = commit_stage_digest(&log, jpos, "SUITE_4_OVERLAP_BIDIR", fb_base, stride, win_scr_x, win_scr_y, true) && all_ok;

    if (!tb_journal_begin(&log, "SUITE_5_MASKS_PATTERNS", &jpos)) { rc = 13u; ShowCursor(); goto out; }
    run_suite_5_masks_patterns(win, med_gw, &inner_rect);
    all_ok = commit_stage_digest(&log, jpos, "SUITE_5_MASKS_PATTERNS", fb_base, stride, win_scr_x, win_scr_y, true) && all_ok;

    if (!tb_journal_begin(&log, "SUITE_6_TRANSFER_MODES_SCALE", &jpos)) { rc = 14u; ShowCursor(); goto out; }
    run_suite_6_transfer_modes_scale(win, med_gw, &inner_rect);
    all_ok = commit_stage_digest(&log, jpos, "SUITE_6_TRANSFER_MODES_SCALE", fb_base, stride, win_scr_x, win_scr_y, true) && all_ok;

    if (!tb_journal_begin(&log, "SUITE_7_OFFSCREEN_GWORLDS", &jpos)) { rc = 15u; ShowCursor(); goto out; }
    {
        Boolean off_ok = run_suite_7_offscreen_gworlds(win, big32_gw, &inner_rect, &off_rgb, &off_raw);
        all_ok = commit_stage_digest(&log, jpos, "SUITE_7_OFFSCREEN_GWORLDS", fb_base, stride, win_scr_x, win_scr_y, off_ok) && all_ok;
    }

    if (!tb_journal_begin(&log, "SUITE_8_BOUNDARY_GEOMETRY", &jpos)) { rc = 16u; ShowCursor(); goto out; }
    {
        Boolean geo_ok = run_suite_8_boundary_geometry(win, med_gw, &inner_rect);
        all_ok = commit_stage_digest(&log, jpos, "SUITE_8_BOUNDARY_GEOMETRY", fb_base, stride, win_scr_x, win_scr_y, geo_ok) && all_ok;
    }

    if (!tb_journal_begin(&log, "SUITE_9_THRESHOLD_63_64_65", &jpos)) { rc = 19u; ShowCursor(); goto out; }
    {
        Boolean t_ok = run_suite_9_threshold_63_64_65(
            win, med_gw, fb_base, stride, win_scr_x, win_scr_y, &inner_rect, &thresh_digests);
        all_ok = commit_stage_digest(&log, jpos, "SUITE_9_THRESHOLD_63_64_65", fb_base, stride, win_scr_x, win_scr_y, t_ok) && all_ok;
    }

    if (!tb_journal_begin(&log, "SUITE_10_COLORED_XOR_FALLBACK", &jpos)) { rc = 20u; ShowCursor(); goto out; }
    {
        Boolean x_ok = run_suite_10_colored_xor_fallback(
            win, med_gw, fb_base, stride, win_scr_x, win_scr_y, &inner_rect, &xor_receipts);
        all_ok = commit_stage_digest(&log, jpos, "SUITE_10_COLORED_XOR_FALLBACK", fb_base, stride, win_scr_x, win_scr_y, x_ok) && all_ok;
    }
    {
        static const char *const kTag32[2] = { "XOR32_SRCXOR", "XOR32_NOTSRCXOR" };
        static const char *const kTag16[2] = { "XOR16_SRCXOR", "XOR16_NOTSRCXOR" };
        unsigned m;
        for (m = 0u; m < 2u; ++m) {
            Boolean ok32 = xor_receipts.xor32[m].changed_ok &&
                           xor_receipts.xor32[m].restored_ok &&
                           xor_receipts.xor32[m].clipped_ok &&
                           xor_receipts.xor32[m].border_ok;
            tb_log_line(&log,
                        "%s %s first_rgb24=0x%08lx%08lx first_raw32=0x%08lx%08lx "
                        "restored=%d clipped_ok=%d border_ok=%d",
                        ok32 ? "PASS" : "FAIL",
                        kTag32[m],
                        (unsigned long)(xor_receipts.xor32[m].first_rgb24 >> 32),
                        (unsigned long)(xor_receipts.xor32[m].first_rgb24 & 0xffffffffu),
                        (unsigned long)(xor_receipts.xor32[m].first_raw32 >> 32),
                        (unsigned long)(xor_receipts.xor32[m].first_raw32 & 0xffffffffu),
                        (int)xor_receipts.xor32[m].restored_ok,
                        (int)xor_receipts.xor32[m].clipped_ok,
                        (int)xor_receipts.xor32[m].border_ok);
        }
        for (m = 0u; m < 2u; ++m) {
            Boolean ok16 = xor_receipts.xor16[m].changed_ok &&
                           xor_receipts.xor16[m].restored_ok &&
                           xor_receipts.xor16[m].clipped_ok &&
                           xor_receipts.xor16[m].border_ok;
            tb_log_line(&log,
                        "%s %s first_fnv16=0x%08lx%08lx "
                        "restored=%d clipped_ok=%d border_ok=%d",
                        ok16 ? "PASS" : "FAIL",
                        kTag16[m],
                        (unsigned long)(xor_receipts.xor16[m].first_rgb24 >> 32),
                        (unsigned long)(xor_receipts.xor16[m].first_rgb24 & 0xffffffffu),
                        (int)xor_receipts.xor16[m].restored_ok,
                        (int)xor_receipts.xor16[m].clipped_ok,
                        (int)xor_receipts.xor16[m].border_ok);
        }
    }

    digest_window_pixels(fb_base, stride, win_scr_x, win_scr_y, &digest);

    /* Mandatory 1-pixel mismatch negative control (both RGB24 bit and raw32 pad MSB bit). */
    {
        uint32_t *center_px = (uint32_t *)(
            fb_base + (uint32_t)(win_scr_y + kWinH / 2) * stride +
            (uint32_t)(win_scr_x + kWinW / 2) * 4u);
        uint32_t orig_word = *center_px;
        *center_px = orig_word ^ 0x00000100u;
        digest_window_pixels(fb_base, stride, win_scr_x, win_scr_y, &mutated_rgb);
        *center_px = orig_word ^ 0x01000000u;
        digest_window_pixels(fb_base, stride, win_scr_x, win_scr_y, &mutated_pad);
        *center_px = orig_word;
        digest_window_pixels(fb_base, stride, win_scr_x, win_scr_y, &restored);
    }

    ShowCursor();

    {
        Boolean neg_ok =
            mutated_rgb.rgb24_fnv1a != digest.rgb24_fnv1a &&
            mutated_rgb.raw32_fnv1a != digest.raw32_fnv1a &&
            mutated_pad.rgb24_fnv1a == digest.rgb24_fnv1a &&
            mutated_pad.raw32_fnv1a != digest.raw32_fnv1a &&
            restored.rgb24_fnv1a == digest.rgb24_fnv1a &&
            restored.raw32_fnv1a == digest.raw32_fnv1a;
        if (!neg_ok) {
            tb_log_line(&log, "FAIL NEG_CONTROL digest_invariant_broken");
            all_ok = false;
        } else {
            tb_log_line(&log,
                        "PASS NEG_CONTROL clean_rgb24=0x%08lx%08lx mutated_rgb24=0x%08lx%08lx "
                        "clean_raw32=0x%08lx%08lx mutated_pad_raw32=0x%08lx%08lx",
                        (unsigned long)(digest.rgb24_fnv1a >> 32),
                        (unsigned long)(digest.rgb24_fnv1a & 0xffffffffu),
                        (unsigned long)(mutated_rgb.rgb24_fnv1a >> 32),
                        (unsigned long)(mutated_rgb.rgb24_fnv1a & 0xffffffffu),
                        (unsigned long)(digest.raw32_fnv1a >> 32),
                        (unsigned long)(digest.raw32_fnv1a & 0xffffffffu),
                        (unsigned long)(mutated_pad.raw32_fnv1a >> 32),
                        (unsigned long)(mutated_pad.raw32_fnv1a & 0xffffffffu));
        }
    }

    if (digest.guard_bad != 0u) {
        tb_log_line(&log,
                    "FAIL GUARD_RING_16PX guard_pixels=%lu bad=%lu first_at=(%d,%d) first_val=0x%06lx",
                    (unsigned long)digest.guard_pixels,
                    (unsigned long)digest.guard_bad,
                    digest.first_guard_bad_x,
                    digest.first_guard_bad_y,
                    (unsigned long)digest.first_guard_bad_val);
        all_ok = false;
    } else {
        tb_log_line(&log,
                    "PASS GUARD_RING_16PX guard_pixels=%lu bad=0 sentinel=0x%06lx",
                    (unsigned long)digest.guard_pixels,
                    (unsigned long)kGuardRgb);
    }

    tb_log_line(&log,
                "ODD_STRIDE_DIGEST rgb24=0x%08lx%08lx raw32=0x%08lx%08lx",
                (unsigned long)(odd_rgb >> 32),
                (unsigned long)(odd_rgb & 0xffffffffu),
                (unsigned long)(odd_raw >> 32),
                (unsigned long)(odd_raw & 0xffffffffu));

    tb_log_line(&log,
                "THRESHOLD_63_64_65_DIGEST px63_rgb24=0x%08lx%08lx px63_raw32=0x%08lx%08lx "
                "px64_rgb24=0x%08lx%08lx px64_raw32=0x%08lx%08lx "
                "px65_rgb24=0x%08lx%08lx px65_raw32=0x%08lx%08lx",
                (unsigned long)(thresh_digests.px63_rgb24 >> 32),
                (unsigned long)(thresh_digests.px63_rgb24 & 0xffffffffu),
                (unsigned long)(thresh_digests.px63_raw32 >> 32),
                (unsigned long)(thresh_digests.px63_raw32 & 0xffffffffu),
                (unsigned long)(thresh_digests.px64_rgb24 >> 32),
                (unsigned long)(thresh_digests.px64_rgb24 & 0xffffffffu),
                (unsigned long)(thresh_digests.px64_raw32 >> 32),
                (unsigned long)(thresh_digests.px64_raw32 & 0xffffffffu),
                (unsigned long)(thresh_digests.px65_rgb24 >> 32),
                (unsigned long)(thresh_digests.px65_rgb24 & 0xffffffffu),
                (unsigned long)(thresh_digests.px65_raw32 >> 32),
                (unsigned long)(thresh_digests.px65_raw32 & 0xffffffffu));

    tb_log_line(&log,
                "OFFSCREEN_BIG32_DIGEST rgb24=0x%08lx%08lx raw32=0x%08lx%08lx baseAddr=0x%08lx bytes=%lu",
                (unsigned long)(off_rgb >> 32),
                (unsigned long)(off_rgb & 0xffffffffu),
                (unsigned long)(off_raw >> 32),
                (unsigned long)(off_raw & 0xffffffffu),
                (unsigned long)(uintptr_t)GetPixBaseAddr(GetGWorldPixMap(big32_gw)),
                (unsigned long)((uint32_t)((*GetGWorldPixMap(big32_gw))->rowBytes & 0x3FFFu) * (uint32_t)kBigOffH));

    tb_log_line(&log,
                "PIXEL_DIGEST rgb24=0x%08lx%08lx raw32=0x%08lx%08lx "
                "samples=%06lx,%06lx,%06lx,%06lx,%06lx,%06lx,%06lx,%06lx",
                (unsigned long)(digest.rgb24_fnv1a >> 32),
                (unsigned long)(digest.rgb24_fnv1a & 0xffffffffu),
                (unsigned long)(digest.raw32_fnv1a >> 32),
                (unsigned long)(digest.raw32_fnv1a & 0xffffffffu),
                (unsigned long)digest.samples[0],
                (unsigned long)digest.samples[1],
                (unsigned long)digest.samples[2],
                (unsigned long)digest.samples[3],
                (unsigned long)digest.samples[4],
                (unsigned long)digest.samples[5],
                (unsigned long)digest.samples[6],
                (unsigned long)digest.samples[7]);

    all_ok = run_suite_11_depth16(&log, win, main_gd) && all_ok;
    if (SetDepth(main_gd, 32, 1, 1) != noErr) {
        tb_log_line(&log, "FAIL DEPTH16 restore_32");
        all_ok = false;
    }
    SetPort(win);

    tb_log_line(&log, "SUMMARY probe=%s depth=%d mode=%dx%d",
                all_ok ? "pass" : "fail", depth, scr_w, scr_h);
    tb_log_flush(&log);

    ClipRect(&full_rect);
    ValidRect(&full_rect);
    SetWTitle(win, all_ok ? "\pQD Accel Done" : "\pQD Accel Fail");
    if (!wait_for_key_char(win, 'q', 'Q', kQuitWaitTicks)) {
        tb_log_line(&log, "FAIL HANDSHAKE quit_timeout");
        rc = 17u;
        goto out;
    }
    tb_log_line(&log, "PASS HANDSHAKE start=g done=title quit=q");
    rc = all_ok ? 0u : 18u;

out:
    if (win != NULL) {
        DisposeWindow(win);
    }
    if (big32_gw != NULL) {
        DisposeGWorld(big32_gw);
    }
    if (med_gw != NULL) {
        DisposeGWorld(med_gw);
    }
    tb_log_line(&log, "END qd_accel_probe rc=%u", rc);
    tb_log_close(&log);
    return (int)rc;
}
