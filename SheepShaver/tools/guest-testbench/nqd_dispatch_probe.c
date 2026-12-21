/*
 * nqd_dispatch_probe.c - Phase 0 QuickDraw dispatch & pixel-equivalence probe.
 *
 * Modes (selected via optional TestOut:nqd_mode.txt; default "appl_hook"):
 *   - "unhooked"      : stock QuickDraw control arm; zero NQDMisc calls.
 *   - "appl_hook"     : installs pure-guest System-Heap count-and-decline PPC
 *                       hooks via InterfaceLib!NQDMisc(6, &hook) for opcodes
 *                       0..7 at application task time, measures live per-batch
 *                       and per-opcode invocation counts, and disables counting
 *                       before process exit while keeping the resident decline
 *                       stub valid for post-exit Finder redraw and Shut Down.
 *   - "ndrv_workload" : issues one read-only kTaskLevel PBStatusSync(cscGetCurMode)
 *                       against MainDevice (so the stock NDRV's post-READY
 *                       DoDriverIO kTaskLevel registration runs even if Finder
 *                       cursor calls occurred at interrupt level), then runs the
 *                       identical deterministic QuickDraw workload with zero
 *                       app-installed NQDMisc hooks.
 *
 * All three modes draw the exact same deterministic 320x200 32-bit canvas
 * (with a 4-pixel clipped guard border), compute 64-bit FNV-1a digests over
 * every RGB24 and raw32 pixel plus 8 named sample coordinates, and run a
 * mandatory 1-pixel mutation negative control (NEG_CONTROL).
 */

#include "testbench_io.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

extern void NQDMisc(uint32_t selector, void *param);

enum {
    kNqdHookSelector = 6u,
    kNqdOpCount = 8u,
    kWinLeft = 48,
    kWinTop = 56,
    kWinW = 320,
    kWinH = 200,
    kGuardPx = 4,
    kOffW = 96,
    kOffH = 96,
    kGuardRgb = 0x0013579Bu,
    kSentinelRgb = 0x002468ACu,
    kCscGetCurMode = 10
};

typedef struct NqdAcclHookInfo {
    uint32_t draw_func;
    uint32_t sync_func;
    uint32_t code;
} NqdAcclHookInfo;

_Static_assert(sizeof(NqdAcclHookInfo) == 12, "NQDMisc accl_hook_info ABI");

typedef struct NqdTVector {
    uint32_t code_addr;
    uint32_t toc_addr;
} NqdTVector;

typedef struct NqdResidentState {
    uint32_t active;
    uint32_t draw_calls;
    uint32_t sync_calls;
    uint32_t inactive_calls;
    uint32_t first_params;
    uint32_t last_params;
    uint32_t op_calls[kNqdOpCount];
} NqdResidentState;

_Static_assert(offsetof(NqdResidentState, active) == 0x00, "PPC stub offset");
_Static_assert(offsetof(NqdResidentState, draw_calls) == 0x04, "PPC stub offset");
_Static_assert(offsetof(NqdResidentState, sync_calls) == 0x08, "PPC stub offset");
_Static_assert(offsetof(NqdResidentState, inactive_calls) == 0x0c, "PPC stub offset");
_Static_assert(offsetof(NqdResidentState, first_params) == 0x10, "PPC stub offset");
_Static_assert(offsetof(NqdResidentState, last_params) == 0x14, "PPC stub offset");
_Static_assert(offsetof(NqdResidentState, op_calls) == 0x18, "PPC stub offset");

typedef struct NqdResidentBlock {
    NqdResidentState state;
    NqdTVector draw_tvectors[kNqdOpCount];
    NqdTVector sync_tvector;
    NqdAcclHookInfo hooks[kNqdOpCount];
    uint32_t code[44];
} NqdResidentBlock;

typedef uint32_t (*NqdCallbackFn)(uint32_t arg);

typedef enum ProbeMode {
    kModeApplHook = 0,
    kModeUnhooked = 1,
    kModeNdrvWorkload = 2
} ProbeMode;

typedef struct CanvasDigest {
    uint64_t rgb24_fnv1a;
    uint64_t raw32_fnv1a;
    uint32_t guard_pixels;
    uint32_t guard_bad;
    uint32_t first_guard_bad_val;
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

static Boolean read_mode_file(char *out, size_t cap)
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
        err = FSMakeFSSpec(vref, 2L, "\pnqd_mode.txt", &spec);
    } else {
        err = gt_document_beside_me("\pnqd_mode.txt", &spec);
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

static ProbeMode resolve_mode(const char **out_name)
{
    char buf[64];
    if (read_mode_file(buf, sizeof buf)) {
        if (strcmp(buf, "unhooked") == 0) {
            *out_name = "unhooked";
            return kModeUnhooked;
        }
        if (strcmp(buf, "ndrv_workload") == 0) {
            *out_name = "ndrv_workload";
            return kModeNdrvWorkload;
        }
        if (strcmp(buf, "appl_hook") == 0) {
            *out_name = "appl_hook";
            return kModeApplHook;
        }
    }
    *out_name = "appl_hook";
    return kModeApplHook;
}

static void build_resident_ppc_stub(NqdResidentBlock *blk)
{
    unsigned op;
    const uint32_t state_addr = (uint32_t)(uintptr_t)&blk->state;

    memset(blk, 0, sizeof *blk);

    /* Words 0..15: per-opcode trampolines tagging r0 = op and branching to word 16. */
    for (op = 0u; op < kNqdOpCount; ++op) {
        const uint32_t word_idx = op * 2u;
        const uint32_t disp_bytes = (16u - (word_idx + 1u)) * 4u;
        blk->code[word_idx + 0u] = 0x38000000u | op; /* li r0, op */
        blk->code[word_idx + 1u] = 0x48000000u | (disp_bytes & 0x03FFFFFCu);
    }

    /* Words 16..38: pure-guest count-and-decline draw_func leaf callback. */
    blk->code[16] = 0x81220000u; /* lwz r9, 0x00(r2)   ; state.active */
    blk->code[17] = 0x2C090000u; /* cmpwi cr0, r9, 0 */
    blk->code[18] = 0x41820040u; /* beq +0x40 (word 34: inactive) */
    blk->code[19] = 0x81220004u; /* lwz r9, 0x04(r2)   ; state.draw_calls */
    blk->code[20] = 0x39290001u; /* addi r9, r9, 1 */
    blk->code[21] = 0x91220004u; /* stw r9, 0x04(r2) */
    blk->code[22] = 0x540A103Au; /* rlwinm r10, r0, 2, 0, 29 (slwi r10, r0, 2) */
    blk->code[23] = 0x394A0018u; /* addi r10, r10, 0x18 ; state.op_calls */
    blk->code[24] = 0x7D22502Eu; /* lwzx r9, r2, r10 */
    blk->code[25] = 0x39290001u; /* addi r9, r9, 1 */
    blk->code[26] = 0x7D22512Eu; /* stwx r9, r2, r10 */
    blk->code[27] = 0x81220010u; /* lwz r9, 0x10(r2)   ; state.first_params */
    blk->code[28] = 0x2C090000u; /* cmpwi cr0, r9, 0 */
    blk->code[29] = 0x40820008u; /* bne +0x08 (word 31) */
    blk->code[30] = 0x90620010u; /* stw r3, 0x10(r2) */
    blk->code[31] = 0x90620014u; /* stw r3, 0x14(r2)   ; state.last_params */
    blk->code[32] = 0x38600000u; /* li r3, 0           ; decline acceleration */
    blk->code[33] = 0x4E800020u; /* blr */

    /* Word 34: inactive post-window decline path. */
    blk->code[34] = 0x8122000Cu; /* lwz r9, 0x0c(r2)   ; state.inactive_calls */
    blk->code[35] = 0x39290001u; /* addi r9, r9, 1 */
    blk->code[36] = 0x9122000Cu; /* stw r9, 0x0c(r2) */
    blk->code[37] = 0x38600000u; /* li r3, 0           ; decline acceleration */
    blk->code[38] = 0x4E800020u; /* blr */

    /* Words 39..43: sync_func leaf callback returning true (1). */
    blk->code[39] = 0x81220008u; /* lwz r9, 0x08(r2)   ; state.sync_calls */
    blk->code[40] = 0x39290001u; /* addi r9, r9, 1 */
    blk->code[41] = 0x91220008u; /* stw r9, 0x08(r2) */
    blk->code[42] = 0x38600001u; /* li r3, 1           ; sync idle/ready */
    blk->code[43] = 0x4E800020u; /* blr */

    MakeDataExecutable(blk->code, sizeof blk->code);

    blk->sync_tvector.code_addr = (uint32_t)(uintptr_t)&blk->code[39];
    blk->sync_tvector.toc_addr = state_addr;
    for (op = 0u; op < kNqdOpCount; ++op) {
        blk->draw_tvectors[op].code_addr =
            (uint32_t)(uintptr_t)&blk->code[op * 2u];
        blk->draw_tvectors[op].toc_addr = state_addr;
        blk->hooks[op].draw_func =
            (uint32_t)(uintptr_t)&blk->draw_tvectors[op];
        blk->hooks[op].sync_func =
            (uint32_t)(uintptr_t)&blk->sync_tvector;
        blk->hooks[op].code = op;
    }
}

static Boolean selftest_resident_stub(NqdResidentBlock *blk)
{
    unsigned op;
    NqdCallbackFn sync_fn =
        (NqdCallbackFn)(uintptr_t)&blk->sync_tvector;

    blk->state.active = 1u;
    for (op = 0u; op < kNqdOpCount; ++op) {
        NqdCallbackFn draw_fn =
            (NqdCallbackFn)(uintptr_t)&blk->draw_tvectors[op];
        uint32_t rc = draw_fn(0x10000000u + op);
        if (rc != 0u || blk->state.op_calls[op] != 1u) {
            return false;
        }
    }
    if (blk->state.draw_calls != kNqdOpCount ||
        blk->state.first_params != 0x10000000u ||
        blk->state.last_params != 0x10000007u) {
        return false;
    }
    if (sync_fn(0u) != 1u || blk->state.sync_calls != 1u) {
        return false;
    }
    blk->state.active = 0u;
    {
        NqdCallbackFn draw0 =
            (NqdCallbackFn)(uintptr_t)&blk->draw_tvectors[0];
        if (draw0(0x22222222u) != 0u ||
            blk->state.inactive_calls != 1u ||
            blk->state.draw_calls != kNqdOpCount) {
            return false;
        }
    }
    memset(&blk->state, 0, sizeof blk->state);
    return true;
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

static GWorldPtr build_source_gworld(void)
{
    GWorldPtr gw = NULL;
    Rect bounds = {0, 0, kOffH, kOffW};
    PixMapHandle pm;
    uint8_t *base;
    uint32_t stride;
    int x, y;

    if (NewGWorld(&gw, 32, &bounds, NULL, NULL, 0) != noErr || gw == NULL) {
        return NULL;
    }
    pm = GetGWorldPixMap(gw);
    if (pm == NULL || !LockPixels(pm)) {
        DisposeGWorld(gw);
        return NULL;
    }
    base = (uint8_t *)GetPixBaseAddr(pm);
    stride = (uint32_t)((*pm)->rowBytes & 0x3FFFu);
    for (y = 0; y < kOffH; ++y) {
        uint32_t *row = (uint32_t *)(base + (uint32_t)y * stride);
        for (x = 0; x < kOffW; ++x) {
            uint32_t r = (uint32_t)((x * 5 + y * 3 + 17) & 0xff);
            uint32_t g = (uint32_t)((x * 11 ^ y * 7) & 0xff);
            uint32_t b = (uint32_t)(((x + y) * 13 + 91) & 0xff);
            row[x] = (r << 16) | (g << 8) | b;
        }
    }
    return gw;
}

static void run_draw_batch_fill_invert(void)
{
    uint32_t rng = 0x9E3779B9u;
    RGBColor fg, bg;
    Rect inner = {kGuardPx, kGuardPx, kWinH - kGuardPx, kWinW - kGuardPx};
    unsigned i;

    ClipRect(&inner);
    rgb_from_u24(0x00102030u, &bg);
    RGBBackColor(&bg);
    EraseRect(&inner);

    for (i = 0u; i < 1024u; ++i) {
        uint32_t w1 = xs32(&rng);
        uint32_t w2 = xs32(&rng);
        int x0 = (int)(w1 % (uint32_t)(kWinW + 16)) - 8;
        int y0 = (int)((w1 >> 10) % (uint32_t)(kWinH + 16)) - 8;
        int rw = 3 + (int)((w1 >> 20) % 61u);
        int rh = 2 + (int)((w2 >> 4) % 45u);
        Rect r;
        r.left = (short)x0;
        r.top = (short)y0;
        r.right = (short)(x0 + rw);
        r.bottom = (short)(y0 + rh);

        if ((i & 15u) == 15u) {
            InvertRect(&r);
        } else if ((i & 31u) == 7u) {
            rgb_from_u24(w2 & 0x00FFFFFFu, &bg);
            RGBBackColor(&bg);
            EraseRect(&r);
        } else {
            rgb_from_u24(w2 & 0x00FFFFFFu, &fg);
            RGBForeColor(&fg);
            PaintRect(&r);
        }
    }
}

static void run_draw_batch_copybits(WindowPtr win, GWorldPtr src_gw)
{
    uint32_t rng = 0xA5A5F00Du;
    RGBColor white = {0xFFFF, 0xFFFF, 0xFFFF};
    RGBColor black = {0x0000, 0x0000, 0x0000};
    Rect inner = {kGuardPx, kGuardPx, kWinH - kGuardPx, kWinW - kGuardPx};
    PixMapHandle src_pm = GetGWorldPixMap(src_gw);
    BitMap *win_bits = &((GrafPtr)win)->portBits;
    unsigned i;

    ClipRect(&inner);
    RGBForeColor(&black);
    RGBBackColor(&white);

    /* 256 offscreen GWorld -> screen CopyBits calls. */
    for (i = 0u; i < 256u; ++i) {
        uint32_t w1 = xs32(&rng);
        uint32_t w2 = xs32(&rng);
        int bw = 8 + (int)(w1 % 48u);
        int bh = 8 + (int)((w1 >> 8) % 40u);
        int sx = (int)((w1 >> 16) % (uint32_t)(kOffW - bw));
        int sy = (int)((w2 >> 4) % (uint32_t)(kOffH - bh));
        int dx = (int)((w2 >> 12) % (uint32_t)(kWinW + 8)) - 4;
        int dy = (int)((w2 >> 21) % (uint32_t)(kWinH + 8)) - 4;
        short mode = (i & 7u) == 3u ? srcOr : ((i & 15u) == 7u ? srcXor : srcCopy);
        Rect sr = {(short)sy, (short)sx, (short)(sy + bh), (short)(sx + bw)};
        Rect dr = {(short)dy, (short)dx, (short)(dy + bh), (short)(dx + bw)};
        CopyBits((BitMap *)*src_pm, win_bits, &sr, &dr, mode, NULL);
    }

    /* 256 overlapping screen -> screen CopyBits calls across all 4 shift directions. */
    for (i = 0u; i < 256u; ++i) {
        uint32_t w1 = xs32(&rng);
        int bw = 24 + (int)(w1 % 72u);
        int bh = 20 + (int)((w1 >> 7) % 52u);
        int sx = kGuardPx + 12 + (int)((w1 >> 14) % (uint32_t)(kWinW - 2 * kGuardPx - 24 - bw));
        int sy = kGuardPx + 12 + (int)((w1 >> 21) % (uint32_t)(kWinH - 2 * kGuardPx - 24 - bh));
        static const int kShiftX[4] = {7, -7, 5, -5};
        static const int kShiftY[4] = {5, 5, -6, -6};
        int dx = sx + kShiftX[i & 3u];
        int dy = sy + kShiftY[i & 3u];
        Rect sr = {(short)sy, (short)sx, (short)(sy + bh), (short)(sx + bw)};
        Rect dr = {(short)dy, (short)dx, (short)(dy + bh), (short)(dx + bw)};
        CopyBits(win_bits, win_bits, &sr, &dr, srcCopy, NULL);
    }
}

static void run_draw_batch_mask_shapes(WindowPtr win, GWorldPtr src_gw)
{
    uint32_t rng = 0x517CC1B7u;
    RGBColor fg;
    RGBColor white = {0xFFFF, 0xFFFF, 0xFFFF};
    RGBColor black = {0x0000, 0x0000, 0x0000};
    Rect inner = {kGuardPx, kGuardPx, kWinH - kGuardPx, kWinW - kGuardPx};
    PixMapHandle src_pm = GetGWorldPixMap(src_gw);
    BitMap *win_bits = &((GrafPtr)win)->portBits;
    uint8_t mask_bytes[32 * 4]; /* 32x32 1-bit mask, rowBytes = 4 */
    BitMap mask_bm;
    unsigned i;

    for (i = 0u; i < sizeof mask_bytes; ++i) {
        mask_bytes[i] = (uint8_t)((i & 4u) ? 0xAAu : 0x55u);
    }
    memset(&mask_bm, 0, sizeof mask_bm);
    mask_bm.baseAddr = (Ptr)mask_bytes;
    mask_bm.rowBytes = 4;
    mask_bm.bounds.top = 0;
    mask_bm.bounds.left = 0;
    mask_bm.bounds.bottom = 32;
    mask_bm.bounds.right = 32;

    ClipRect(&inner);
    for (i = 0u; i < 32u; ++i) {
        uint32_t w = xs32(&rng);
        int dx = kGuardPx + (int)(w % (uint32_t)(kWinW - 2 * kGuardPx - 32));
        int dy = kGuardPx + (int)((w >> 10) % (uint32_t)(kWinH - 2 * kGuardPx - 32));
        Rect sr = {0, 0, 32, 32};
        Rect mr = {0, 0, 32, 32};
        Rect dr = {(short)dy, (short)dx, (short)(dy + 32), (short)(dx + 32)};
        RGBForeColor(&black);
        RGBBackColor(&white);
        CopyMask((BitMap *)*src_pm, &mask_bm, win_bits, &sr, &mr, &dr);
    }

    PenNormal();
    for (i = 0u; i < 48u; ++i) {
        uint32_t w1 = xs32(&rng);
        uint32_t w2 = xs32(&rng);
        rgb_from_u24(w1 & 0x00FFFFFFu, &fg);
        RGBForeColor(&fg);
        MoveTo((short)(w1 % kWinW), (short)((w1 >> 10) % kWinH));
        LineTo((short)(w2 % kWinW), (short)((w2 >> 10) % kWinH));
    }

    for (i = 0u; i < 48u; ++i) {
        uint32_t w1 = xs32(&rng);
        uint32_t w2 = xs32(&rng);
        int ox = (int)(w1 % (uint32_t)(kWinW - 24));
        int oy = (int)((w1 >> 10) % (uint32_t)(kWinH - 24));
        Rect ov = {(short)oy, (short)ox,
                   (short)(oy + 10 + (int)(w2 % 22u)),
                   (short)(ox + 10 + (int)((w2 >> 8) % 26u))};
        rgb_from_u24(w2 & 0x00FFFFFFu, &fg);
        RGBForeColor(&fg);
        PaintOval(&ov);
    }
}

static void digest_window_pixels(const uint8_t *fb_base, uint32_t stride,
                                 int win_scr_x, int win_scr_y,
                                 CanvasDigest *out)
{
    static const int kSampleCoords[8][2] = {
        {0, 0}, {8, 8}, {79, 43}, {159, 99},
        {241, 67}, {112, 155}, {305, 188}, {319, 199}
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

int main(void)
{
    TbLog log;
    const char *mode_name = "appl_hook";
    ProbeMode mode;
    GDHandle main_gd;
    PixMapHandle screen_pm;
    uint8_t *fb_base;
    uint32_t stride;
    int scr_w, scr_h, depth, win_scr_x, win_scr_y;
    Rect win_bounds = {kWinTop, kWinLeft, kWinTop + kWinH, kWinLeft + kWinW};
    Rect full_rect = {0, 0, kWinH, kWinW};
    WindowPtr win = NULL;
    GWorldPtr src_gw = NULL;
    NqdResidentBlock *stub = NULL;
    Point origin = {0, 0};
    RGBColor fg;
    CanvasDigest digest, mutated, restored;
    long jpos = -1;
    unsigned rc = 0u;
    uint32_t b0_calls = 0u, b1_calls = 0u, b2_calls = 0u, b3_calls = 0u;
    char detail[384];

    gt_init_toolbox();
    gt_yield_ticks(15);
    mode = resolve_mode(&mode_name);
    (void)tb_log_open(&log, "nqd_dispatch_probe.txt", 1u);
    tb_log_line(&log, "BEGIN nqd_dispatch_probe mode=%s host_present=%u ticks=%lu",
                mode_name, (unsigned)gt_host_present(), (unsigned long)TickCount());

    main_gd = GetMainDevice();
    if (main_gd == NULL || (*main_gd)->gdPMap == NULL) {
        tb_log_line(&log, "FAIL SCREEN_DEVICE main_gd_null");
        rc = 10u;
        goto out;
    }
    screen_pm = (*main_gd)->gdPMap;
    (void)LockPixels(screen_pm);
    fb_base = (uint8_t *)GetPixBaseAddr(screen_pm);
    stride = (uint32_t)((*screen_pm)->rowBytes & 0x3FFFu);
    depth = (int)(*screen_pm)->pixelSize;
    scr_w = (int)((*screen_pm)->bounds.right - (*screen_pm)->bounds.left);
    scr_h = (int)((*screen_pm)->bounds.bottom - (*screen_pm)->bounds.top);
    tb_log_line(&log, "SCREEN_MODE refnum=%d base=0x%08lx stride=%lu size=%dx%d depth=%d",
                (int)(*main_gd)->gdRefNum, (unsigned long)(uintptr_t)fb_base,
                (unsigned long)stride, scr_w, scr_h, depth);

    if (fb_base == NULL || depth != 32 ||
        scr_w < kWinLeft + kWinW || scr_h < kWinTop + kWinH) {
        tb_log_line(&log, "FAIL SCREEN_GEOMETRY unsupported depth=%d size=%dx%d",
                    depth, scr_w, scr_h);
        rc = 11u;
        goto out;
    }

    if (mode == kModeNdrvWorkload || mode == kModeUnhooked) {
        uint32_t cur_mode_id = 0u;
        uint16_t cur_depth_mode = 0u;
        OSErr st_err;
        if (!tb_journal_begin(&log, "DRIVER_STATUS_TASK_LEVEL", &jpos)) {
            rc = 12u;
            goto out;
        }
        st_err = issue_task_level_display_status(
            (*main_gd)->gdRefNum, &cur_mode_id, &cur_depth_mode);
        snprintf(detail, sizeof detail,
                 "DRIVER_STATUS_TASK_LEVEL err=%d mode_id=0x%08lx depth_mode=0x%04x",
                 (int)st_err, (unsigned long)cur_mode_id, (unsigned)cur_depth_mode);
        (void)tb_journal_commit(&log, jpos, st_err == noErr ? "PASS" : "FAIL", detail);
        if (st_err != noErr) {
            rc = 13u;
            goto out;
        }
    }

    if (mode == kModeApplHook) {
        unsigned op;
        if (!tb_journal_begin(&log, "STUB_SELFTEST", &jpos)) {
            rc = 14u;
            goto out;
        }
        stub = (NqdResidentBlock *)NewPtrSysClear((Size)sizeof(NqdResidentBlock));
        if (stub == NULL) {
            (void)tb_journal_commit(&log, jpos, "FAIL", "STUB_SELFTEST NewPtrSysClear_null");
            rc = 15u;
            goto out;
        }
        build_resident_ppc_stub(stub);
        if (!selftest_resident_stub(stub)) {
            (void)tb_journal_commit(&log, jpos, "FAIL", "STUB_SELFTEST callback_mismatch");
            rc = 16u;
            goto out;
        }
        snprintf(detail, sizeof detail, "STUB_SELFTEST block=0x%08lx code=0x%08lx",
                 (unsigned long)(uintptr_t)stub,
                 (unsigned long)(uintptr_t)stub->code);
        (void)tb_journal_commit(&log, jpos, "PASS", detail);

        if (!tb_journal_begin(&log, "NQDMISC_REGISTER", &jpos)) {
            rc = 17u;
            goto out;
        }
        stub->state.active = 1u;
        for (op = 0u; op < kNqdOpCount; ++op) {
            NQDMisc(kNqdHookSelector, &stub->hooks[op]);
        }
        snprintf(detail, sizeof detail,
                 "NQDMISC_REGISTER hooks=%u selector=%u returned=1",
                 (unsigned)kNqdOpCount, (unsigned)kNqdHookSelector);
        (void)tb_journal_commit(&log, jpos, "PASS", detail);
    }

    src_gw = build_source_gworld();
    if (src_gw == NULL) {
        tb_log_line(&log, "FAIL SOURCE_GWORLD alloc_failed");
        rc = 18u;
        goto out;
    }

    win = NewCWindow(NULL, &win_bounds, "\pNqdDispatchProbe", true,
                     plainDBox, (WindowPtr)-1L, false, 0L);
    if (win == NULL) {
        tb_log_line(&log, "FAIL WINDOW_CREATE NewCWindow_null");
        rc = 19u;
        goto out;
    }
    SelectWindow(win);
    SetPort(win);
    origin.h = 0;
    origin.v = 0;
    LocalToGlobal(&origin);
    win_scr_x = (int)(origin.h - (*screen_pm)->bounds.left);
    win_scr_y = (int)(origin.v - (*screen_pm)->bounds.top);

    HideCursor();

    /* Authenticate direct screen PixMap mapping before running batches. */
    ClipRect(&full_rect);
    rgb_from_u24(kSentinelRgb, &fg);
    RGBForeColor(&fg);
    PaintRect(&full_rect);
    {
        const uint32_t *p0 = (const uint32_t *)(
            fb_base + (uint32_t)win_scr_y * stride + (uint32_t)win_scr_x * 4u);
        uint32_t got_sentinel = (*p0) & 0x00FFFFFFu;
        if (got_sentinel != kSentinelRgb) {
            ShowCursor();
            tb_log_line(&log, "FAIL PIXMAP_AUTH expected=0x%06lx got=0x%06lx at=(%d,%d)",
                        (unsigned long)kSentinelRgb, (unsigned long)got_sentinel,
                        win_scr_x, win_scr_y);
            rc = 20u;
            goto out;
        }
        tb_log_line(&log, "PASS PIXMAP_AUTH win_origin=(%d,%d) sentinel=0x%06lx",
                    win_scr_x, win_scr_y, (unsigned long)got_sentinel);
    }

    /* Paint outer guard border, then run the three deterministic QuickDraw batches. */
    rgb_from_u24(kGuardRgb, &fg);
    RGBForeColor(&fg);
    PaintRect(&full_rect);

    if (stub != NULL) {
        b0_calls = stub->state.draw_calls;
    }
    run_draw_batch_fill_invert();
    if (stub != NULL) {
        b1_calls = stub->state.draw_calls;
    }
    run_draw_batch_copybits(win, src_gw);
    if (stub != NULL) {
        b2_calls = stub->state.draw_calls;
    }
    run_draw_batch_mask_shapes(win, src_gw);
    if (stub != NULL) {
        b3_calls = stub->state.draw_calls;
        stub->state.active = 0u;
    }

    digest_window_pixels(fb_base, stride, win_scr_x, win_scr_y, &digest);

    /* Mandatory 1-pixel negative control in live framebuffer memory, then restore. */
    {
        uint32_t *center_px = (uint32_t *)(
            fb_base + (uint32_t)(win_scr_y + kWinH / 2) * stride +
            (uint32_t)(win_scr_x + kWinW / 2) * 4u);
        uint32_t orig_word = *center_px;
        *center_px = orig_word ^ 0x00000100u;
        digest_window_pixels(fb_base, stride, win_scr_x, win_scr_y, &mutated);
        *center_px = orig_word;
        digest_window_pixels(fb_base, stride, win_scr_x, win_scr_y, &restored);
    }

    ShowCursor();

    if (mutated.rgb24_fnv1a == digest.rgb24_fnv1a ||
        mutated.raw32_fnv1a == digest.raw32_fnv1a ||
        restored.rgb24_fnv1a != digest.rgb24_fnv1a ||
        restored.raw32_fnv1a != digest.raw32_fnv1a) {
        tb_log_line(&log, "FAIL NEG_CONTROL digest_invariant_broken");
        rc = 21u;
        goto out;
    }
    tb_log_line(&log,
                "PASS NEG_CONTROL clean_rgb24=0x%08lx%08lx mutated_rgb24=0x%08lx%08lx",
                (unsigned long)(digest.rgb24_fnv1a >> 32),
                (unsigned long)(digest.rgb24_fnv1a & 0xffffffffu),
                (unsigned long)(mutated.rgb24_fnv1a >> 32),
                (unsigned long)(mutated.rgb24_fnv1a & 0xffffffffu));

    if (digest.guard_bad != 0u) {
        tb_log_line(&log,
                    "FAIL GUARD_BORDER guard_pixels=%lu bad=%lu first_val=0x%06lx",
                    (unsigned long)digest.guard_pixels,
                    (unsigned long)digest.guard_bad,
                    (unsigned long)digest.first_guard_bad_val);
        rc = 22u;
        goto out;
    }
    tb_log_line(&log, "PASS GUARD_BORDER guard_pixels=%lu bad=0 sentinel=0x%06lx",
                (unsigned long)digest.guard_pixels, (unsigned long)kGuardRgb);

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

    if (mode == kModeApplHook && stub != NULL) {
        uint32_t d_fill = b1_calls - b0_calls;
        uint32_t d_blit = b2_calls - b1_calls;
        uint32_t d_mask = b3_calls - b2_calls;
        uint32_t d_win = b3_calls - b0_calls;

        tb_log_line(&log,
                    "APPL_DISPATCH total=%lu window_total=%lu batch_fill=%lu "
                    "batch_copybits=%lu batch_mask_shapes=%lu sync=%lu "
                    "first_params=0x%08lx last_params=0x%08lx "
                    "ops=%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu",
                    (unsigned long)stub->state.draw_calls,
                    (unsigned long)d_win,
                    (unsigned long)d_fill,
                    (unsigned long)d_blit,
                    (unsigned long)d_mask,
                    (unsigned long)stub->state.sync_calls,
                    (unsigned long)stub->state.first_params,
                    (unsigned long)stub->state.last_params,
                    (unsigned long)stub->state.op_calls[0],
                    (unsigned long)stub->state.op_calls[1],
                    (unsigned long)stub->state.op_calls[2],
                    (unsigned long)stub->state.op_calls[3],
                    (unsigned long)stub->state.op_calls[4],
                    (unsigned long)stub->state.op_calls[5],
                    (unsigned long)stub->state.op_calls[6],
                    (unsigned long)stub->state.op_calls[7]);

        if (d_win == 0u || d_fill == 0u || d_blit == 0u) {
            tb_log_line(&log,
                        "FAIL APPL_DISPATCH_LIVE zero_callbacks window_total=%lu "
                        "fill=%lu copybits=%lu",
                        (unsigned long)d_win, (unsigned long)d_fill,
                        (unsigned long)d_blit);
            rc = 23u;
            goto out;
        }
        tb_log_line(&log,
                    "PASS APPL_DISPATCH_LIVE window_total=%lu fill=%lu copybits=%lu",
                    (unsigned long)d_win, (unsigned long)d_fill,
                    (unsigned long)d_blit);
    } else {
        tb_log_line(&log, "PASS WORKLOAD_COMPLETE mode=%s", mode_name);
    }

out:
    if (win != NULL) {
        DisposeWindow(win);
    }
    if (src_gw != NULL) {
        DisposeGWorld(src_gw);
    }
    tb_log_line(&log, "END nqd_dispatch_probe mode=%s rc=%u", mode_name, rc);
    tb_log_close(&log);
    if (gt_host_present()) {
        (void)tb_report_auto(rc);
    }
    return (int)rc;
}
