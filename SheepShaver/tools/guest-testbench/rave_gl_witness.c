/*
 * Clean-room Rage 128 Pro 2D/3D completion and in-guest RAVE/OpenGL pixel-witness.
 * Technique / contract inspiration (zero code imported): Ptolemy v1.0-gold
 * (dadanobel/ptolemy, commit 0f2112f4686204bd01d5a381d0adaee706b013ab,
 * src/optics/frontend.c, guest/antiochus/os9/main.c, rave.c, gl.c, PROTOCOL.md,
 * GPL-2.0-or-later):
 *   - Pre-commit "FAIL interrupted" + FlushVol journal protocol before synchronous
 *     3D calls so guest crashes self-attribute to the exact sub-test;
 *   - Dynamic CFM GetSharedLibrary/FindSymbol binding for QuickDraw 3D RAVE and
 *     OpenGLLibrary with independent CPU KAT + software-vs-hardware comparison and
 *     a mandatory 1-pixel negative control.
 */

#include "testbench_io.h"
#include "rave_abi.h"
#include "agl_abi.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum {
    kWinW = 64,
    kWinH = 64,
    kWinLeft = 32,
    kWinTop = 44,
    kBlockSize = 16,
    kBlocksX = kWinW / kBlockSize,
    kBlocksY = kWinH / kBlockSize,
    kTotalBlocks = kBlocksX * kBlocksY
};

typedef struct WitnessCompareResult {
    Boolean passed;
    uint32_t bad_pixels;
    uint32_t max_diff;
    double mean_abs_diff;
    uint32_t worst_block_x;
    uint32_t worst_block_y;
    uint32_t worst_block_bad;
    uint32_t first_bad_x;
    uint32_t first_bad_y;
    uint8_t first_got[3];
    uint8_t first_ref[3];
} WitnessCompareResult;

static uint8_t g_buf_hw[kWinW * kWinH * 4];
static uint8_t g_buf_sw[kWinW * kWinH * 4];
static uint8_t g_buf_kat[kWinW * kWinH * 4];
static uint8_t g_gl_raw[kWinW * kWinH * 4];
static float g_kat_z[kWinW * kWinH];

static uint8_t clamp_u8_f(float v)
{
    if (v <= 0.0f) return 0u;
    if (v >= 255.0f) return 255u;
    return (uint8_t)(v + 0.5f);
}

static uint8_t clamp01_u8(float v)
{
    return clamp_u8_f(v * 255.0f);
}

static uint32_t abs_u8_diff(uint8_t a, uint8_t b)
{
    return a >= b ? (uint32_t)(a - b) : (uint32_t)(b - a);
}

static uint32_t pixel_rgb_diff(const uint8_t *a, const uint8_t *b)
{
    uint32_t dr = abs_u8_diff(a[0], b[0]);
    uint32_t dg = abs_u8_diff(a[1], b[1]);
    uint32_t db = abs_u8_diff(a[2], b[2]);
    uint32_t m = dr > dg ? dr : dg;
    return m > db ? m : db;
}

static uint32_t pixel_rgb_sum(const uint8_t *a, const uint8_t *b)
{
    return abs_u8_diff(a[0], b[0]) +
           abs_u8_diff(a[1], b[1]) +
           abs_u8_diff(a[2], b[2]);
}

static WitnessCompareResult compare_rgba_witness(
    const uint8_t *got, const uint8_t *ref,
    uint32_t max_tol, double mean_tol, Boolean allow_edge_tie)
{
    WitnessCompareResult res;
    uint32_t block_bad[kTotalBlocks];
    uint64_t total_sum = 0u;
    uint32_t x, y, b;

    memset(&res, 0, sizeof res);
    memset(block_bad, 0, sizeof block_bad);

    for (y = 0u; y < kWinH; ++y) {
        for (x = 0u; x < kWinW; ++x) {
            const size_t idx = ((size_t)y * kWinW + x) * 4u;
            const uint8_t *pg = got + idx;
            const uint8_t *pr = ref + idx;
            uint32_t d = pixel_rgb_diff(pg, pr);
            uint32_t s = pixel_rgb_sum(pg, pr);

            if (d > max_tol && allow_edge_tie) {
                /* Subpixel edge-rule ties only occur where reference changes across
                 * a 1-pixel neighbor boundary; interior pixels never match a differing
                 * neighbor while differing from center. */
                const int dx[4] = {-1, 1, 0, 0};
                const int dy[4] = {0, 0, -1, 1};
                Boolean is_edge = false;
                Boolean matches_neighbor = false;
                unsigned n;
                for (n = 0u; n < 4u; ++n) {
                    int nx = (int)x + dx[n];
                    int ny = (int)y + dy[n];
                    if (nx >= 0 && nx < kWinW && ny >= 0 && ny < kWinH) {
                        const uint8_t *pn = ref + ((size_t)ny * kWinW + (size_t)nx) * 4u;
                        if (pixel_rgb_diff(pr, pn) > max_tol) {
                            is_edge = true;
                        }
                        if (pixel_rgb_diff(pg, pn) <= max_tol) {
                            matches_neighbor = true;
                        }
                    }
                }
                if (is_edge && matches_neighbor) {
                    d = 0u;
                    s = 0u;
                }
            }

            total_sum += s;
            if (d > res.max_diff) {
                res.max_diff = d;
            }
            if (d > max_tol) {
                uint32_t bx = x / kBlockSize;
                uint32_t by = y / kBlockSize;
                if (res.bad_pixels == 0u) {
                    res.first_bad_x = x;
                    res.first_bad_y = y;
                    res.first_got[0] = pg[0]; res.first_got[1] = pg[1]; res.first_got[2] = pg[2];
                    res.first_ref[0] = pr[0]; res.first_ref[1] = pr[1]; res.first_ref[2] = pr[2];
                }
                ++res.bad_pixels;
                ++block_bad[by * kBlocksX + bx];
            }
        }
    }

    for (b = 0u; b < kTotalBlocks; ++b) {
        if (block_bad[b] > res.worst_block_bad) {
            res.worst_block_bad = block_bad[b];
            res.worst_block_x = b % kBlocksX;
            res.worst_block_y = b / kBlocksX;
        }
    }
    res.mean_abs_diff = (double)total_sum / (double)(kWinW * kWinH * 3u);
    res.passed = (res.bad_pixels == 0u) &&
                 (res.max_diff <= max_tol) &&
                 (res.mean_abs_diff <= mean_tol);
    return res;
}

static Boolean run_negative_control(TbLog *log)
{
    long pos = 0;
    WitnessCompareResult cmp;
    char detail[160];

    if (!tb_journal_begin(log, "NEG_CONTROL", &pos)) {
        return false;
    }
    memset(g_buf_hw, 0, sizeof g_buf_hw);
    memset(g_buf_kat, 0, sizeof g_buf_kat);
    /* Mutate 1 interior pixel by 255 in red channel. */
    g_buf_hw[((size_t)32u * kWinW + 32u) * 4u + 0u] = 255u;

    cmp = compare_rgba_witness(g_buf_hw, g_buf_kat, 9u, 4.0, true);
    if (cmp.passed || cmp.bad_pixels != 1u || cmp.max_diff != 255u) {
        snprintf(detail, sizeof detail,
                 "NEG_CONTROL missed defect passed=%u bad=%lu max=%lu",
                 cmp.passed ? 1u : 0u,
                 (unsigned long)cmp.bad_pixels,
                 (unsigned long)cmp.max_diff);
        (void)tb_journal_commit(log, pos, "FAIL", detail);
        return false;
    }
    snprintf(detail, sizeof detail,
             "NEG_CONTROL bad=%lu max=%lu blk=(%lu,%lu):%lu",
             (unsigned long)cmp.bad_pixels,
             (unsigned long)cmp.max_diff,
             (unsigned long)cmp.worst_block_x,
             (unsigned long)cmp.worst_block_y,
             (unsigned long)cmp.worst_block_bad);
    (void)tb_journal_commit(log, pos, "PASS", detail);
    return true;
}

/* ---------------- Clean-room CPU pixel-center KAT rasterizer ---------------- */

typedef struct KatVert {
    float x, y, z, w;
    float r, g, b, a;
    float u, v;
} KatVert;

typedef struct KatState {
    Boolean z_test;
    Boolean z_write;
    Boolean blend_alpha;
    Boolean fog_linear;
    float fog_start;
    float fog_end;
    float fog_r, fog_g, fog_b;
    Boolean textured;
    Boolean tex_bilinear;
    Boolean tex_clamp;
    Boolean tex_decal;
    const uint8_t *tex_rgba;
    uint32_t tex_w;
    uint32_t tex_h;
} KatState;

static void kat_clear(uint8_t r, uint8_t g, uint8_t b, uint8_t a, float depth)
{
    size_t i;
    for (i = 0u; i < (size_t)kWinW * kWinH; ++i) {
        g_buf_kat[i * 4u + 0u] = r;
        g_buf_kat[i * 4u + 1u] = g;
        g_buf_kat[i * 4u + 2u] = b;
        g_buf_kat[i * 4u + 3u] = a;
        g_kat_z[i] = depth;
    }
}

static uint32_t kat_tex_coord(int32_t c, uint32_t dim, Boolean clamp)
{
    if (clamp) {
        if (c <= 0) return 0u;
        if ((uint32_t)c >= dim) return dim - 1u;
        return (uint32_t)c;
    } else {
        int32_t m = c % (int32_t)dim;
        if (m < 0) m += (int32_t)dim;
        return (uint32_t)m;
    }
}

static void kat_sample_tex(const KatState *st, float u, float v, float out[4])
{
    if (!st->tex_bilinear) {
        uint32_t tx = kat_tex_coord((int32_t)floorf(u * (float)st->tex_w), st->tex_w, st->tex_clamp);
        uint32_t ty = kat_tex_coord((int32_t)floorf(v * (float)st->tex_h), st->tex_h, st->tex_clamp);
        const uint8_t *p = st->tex_rgba + ((size_t)ty * st->tex_w + tx) * 4u;
        out[0] = (float)p[0] / 255.0f;
        out[1] = (float)p[1] / 255.0f;
        out[2] = (float)p[2] / 255.0f;
        out[3] = (float)p[3] / 255.0f;
    } else {
        float sx = u * (float)st->tex_w - 0.5f;
        float sy = v * (float)st->tex_h - 0.5f;
        int32_t x0 = (int32_t)floorf(sx);
        int32_t y0 = (int32_t)floorf(sy);
        float fx = sx - (float)x0;
        float fy = sy - (float)y0;
        uint32_t tx0 = kat_tex_coord(x0, st->tex_w, st->tex_clamp);
        uint32_t tx1 = kat_tex_coord(x0 + 1, st->tex_w, st->tex_clamp);
        uint32_t ty0 = kat_tex_coord(y0, st->tex_h, st->tex_clamp);
        uint32_t ty1 = kat_tex_coord(y0 + 1, st->tex_h, st->tex_clamp);
        const uint8_t *p00 = st->tex_rgba + ((size_t)ty0 * st->tex_w + tx0) * 4u;
        const uint8_t *p10 = st->tex_rgba + ((size_t)ty0 * st->tex_w + tx1) * 4u;
        const uint8_t *p01 = st->tex_rgba + ((size_t)ty1 * st->tex_w + tx0) * 4u;
        const uint8_t *p11 = st->tex_rgba + ((size_t)ty1 * st->tex_w + tx1) * 4u;
        unsigned c;
        for (c = 0u; c < 4u; ++c) {
            float top = (float)p00[c] + ((float)p10[c] - (float)p00[c]) * fx;
            float bot = (float)p01[c] + ((float)p11[c] - (float)p01[c]) * fx;
            out[c] = (top + (bot - top) * fy) / 255.0f;
        }
    }
}

static void kat_draw_tri(const KatVert *v0, const KatVert *v1, const KatVert *v2,
                         const KatState *st)
{
    float area = (v1->x - v0->x) * (v2->y - v0->y) -
                 (v1->y - v0->y) * (v2->x - v0->x);
    float inv_area;
    int px, py;

    if (fabsf(area) < 1e-6f) {
        return;
    }
    inv_area = 1.0f / area;

    for (py = 0; py < kWinH; ++py) {
        float sy = (float)py + 0.5f;
        for (px = 0; px < kWinW; ++px) {
            float sx = (float)px + 0.5f;
            float w0 = (v2->x - v1->x) * (sy - v1->y) - (v2->y - v1->y) * (sx - v1->x);
            float w1 = (v0->x - v2->x) * (sy - v2->y) - (v0->y - v2->y) * (sx - v2->x);
            float w2 = (v1->x - v0->x) * (sy - v0->y) - (v1->y - v0->y) * (sx - v0->x);
            float l0, l1, l2, z, fr, fg, fb, fa;
            size_t pidx = (size_t)py * kWinW + (size_t)px;

            if (!((w0 >= 0.0f && w1 >= 0.0f && w2 >= 0.0f) ||
                  (w0 <= 0.0f && w1 <= 0.0f && w2 <= 0.0f))) {
                continue;
            }
            l0 = w0 * inv_area;
            l1 = w1 * inv_area;
            l2 = w2 * inv_area;
            z = l0 * v0->z + l1 * v1->z + l2 * v2->z;
            if (st->z_test && !(z < g_kat_z[pidx])) {
                continue;
            }
            if (st->z_write) {
                g_kat_z[pidx] = z;
            }
            fr = l0 * v0->r + l1 * v1->r + l2 * v2->r;
            fg = l0 * v0->g + l1 * v1->g + l2 * v2->g;
            fb = l0 * v0->b + l1 * v1->b + l2 * v2->b;
            fa = l0 * v0->a + l1 * v1->a + l2 * v2->a;

            if (st->textured && st->tex_rgba != NULL) {
                float iw0 = v0->w > 0.0f ? 1.0f / v0->w : 1.0f;
                float iw1 = v1->w > 0.0f ? 1.0f / v1->w : 1.0f;
                float iw2 = v2->w > 0.0f ? 1.0f / v2->w : 1.0f;
                float iw = l0 * iw0 + l1 * iw1 + l2 * iw2;
                float uow = l0 * (v0->u * iw0) + l1 * (v1->u * iw1) + l2 * (v2->u * iw2);
                float vow = l0 * (v0->v * iw0) + l1 * (v1->v * iw1) + l2 * (v2->v * iw2);
                float u = iw > 1e-6f ? uow / iw : 0.0f;
                float v = iw > 1e-6f ? vow / iw : 0.0f;
                float tc[4];
                kat_sample_tex(st, u, v, tc);
                if (st->tex_decal) {
                    fr = fr * (1.0f - tc[3]) + tc[0] * tc[3];
                    fg = fg * (1.0f - tc[3]) + tc[1] * tc[3];
                    fb = fb * (1.0f - tc[3]) + tc[2] * tc[3];
                } else {
                    fr *= tc[0];
                    fg *= tc[1];
                    fb *= tc[2];
                    fa *= tc[3];
                }
            }

            if (st->fog_linear) {
                float w_eye = l0 * v0->w + l1 * v1->w + l2 * v2->w;
                float span = st->fog_end - st->fog_start;
                float f = span > 1e-6f ? (st->fog_end - w_eye) / span : 1.0f;
                if (f < 0.0f) f = 0.0f;
                if (f > 1.0f) f = 1.0f;
                fr = st->fog_r + (fr - st->fog_r) * f;
                fg = st->fog_g + (fg - st->fog_g) * f;
                fb = st->fog_b + (fb - st->fog_b) * f;
            }

            if (st->blend_alpha) {
                float dr = (float)g_buf_kat[pidx * 4u + 0u] / 255.0f;
                float dg = (float)g_buf_kat[pidx * 4u + 1u] / 255.0f;
                float db = (float)g_buf_kat[pidx * 4u + 2u] / 255.0f;
                fr = fr * fa + dr * (1.0f - fa);
                fg = fg * fa + dg * (1.0f - fa);
                fb = fb * fa + db * (1.0f - fa);
            }

            g_buf_kat[pidx * 4u + 0u] = clamp01_u8(fr);
            g_buf_kat[pidx * 4u + 1u] = clamp01_u8(fg);
            g_buf_kat[pidx * 4u + 2u] = clamp01_u8(fb);
            g_buf_kat[pidx * 4u + 3u] = clamp01_u8(fa);
        }
    }
}

/* ---------------- RAVE Pixel-Witness Suite ---------------- */

static void capture_window_qd_rgba(WindowPtr win, uint8_t *dst_rgba)
{
    GrafPtr old_port = NULL;
    int x, y;

    GetPort(&old_port);
    SetPort(win);
    for (y = 0; y < kWinH; ++y) {
        for (x = 0; x < kWinW; ++x) {
            RGBColor rgb;
            size_t idx = ((size_t)y * kWinW + (size_t)x) * 4u;
            GetCPixel((short)x, (short)y, &rgb);
            dst_rgba[idx + 0u] = (uint8_t)(rgb.red >> 8);
            dst_rgba[idx + 1u] = (uint8_t)(rgb.green >> 8);
            dst_rgba[idx + 2u] = (uint8_t)(rgb.blue >> 8);
            dst_rgba[idx + 3u] = 255u;
        }
    }
    SetPort(old_port);
}

static TQAVGouraud make_qa_gouraud(float x, float y, float z, float invW,
                                  float r, float g, float b, float a)
{
    TQAVGouraud v;
    v.x = (float)kWinLeft + x;
    v.y = (float)kWinTop + y;
    v.z = z;
    v.invW = invW;
    v.r = r;
    v.g = g;
    v.b = b;
    v.a = a;
    return v;
}

static TQAVTexture make_qa_tex(float x, float y, float z, float invW,
                               float u, float v_coord)
{
    TQAVTexture v;
    v.x = (float)kWinLeft + x;
    v.y = (float)kWinTop + y;
    v.z = z;
    v.invW = invW;
    v.r = 1.0f;
    v.g = 1.0f;
    v.b = 1.0f;
    v.a = 1.0f;
    v.uOverW = u * invW;
    v.vOverW = v_coord * invW;
    v.kd_r = 1.0f;
    v.kd_g = 1.0f;
    v.kd_b = 1.0f;
    v.ks_r = 0.0f;
    v.ks_g = 0.0f;
    v.ks_b = 0.0f;
    return v;
}

extern pascal OSErr FindFolder(SInt16 vRefNum, OSType folderType, Boolean createFolder,
                               SInt16 *foundVRefNum, SInt32 *foundDirID);

static void dump_cfrg_entries(TbLog *log, SInt16 vref, SInt32 dir,
                              ConstStr255Param fname, const char *label)
{
    FSSpec spec;
    short rref;
    Handle h;
    if (FSMakeFSSpec(vref, dir, fname, &spec) != noErr) return;
    rref = FSpOpenResFile(&spec, 1 /*fsRdPerm*/);
    if (rref == -1) return;
    h = Get1Resource(0x63667267UL /*'cfrg'*/, 0);
    if (h != NULL) {
        const uint8_t *p = (const uint8_t *)*h;
        uint32_t sz = (uint32_t)GetHandleSize(h);
        if (sz >= 32u) {
            uint32_t cnt = ((uint32_t)p[28] << 24) | ((uint32_t)p[29] << 16) |
                           ((uint32_t)p[30] << 8) | p[31];
            uint32_t off = 32u;
            uint32_t k;
            for (k = 0u; k < cnt && off + 44u <= sz; ++k) {
                uint32_t arch = ((uint32_t)p[off] << 24) | ((uint32_t)p[off+1] << 16) |
                                ((uint32_t)p[off+2] << 8) | p[off+3];
                uint16_t esz = (uint16_t)(((uint16_t)p[off+36] << 8) | p[off+37]);
                uint8_t nlen = p[off+42];
                char fn[256];
                unsigned c = nlen;
                if (off + 43u + c > sz) break;
                if (c >= sizeof fn) c = sizeof fn - 1u;
                memcpy(fn, &p[off+43], c);
                fn[c] = '\0';
                tb_log_line(log, "INFO CFRG %s[%u] arch=0x%08lx usage=%u where=%u len=%u name=\"%s\"",
                            label, k, (unsigned long)arch, (unsigned)p[off+22],
                            (unsigned)p[off+23], (unsigned)nlen, fn);
                if (esz < 44u) break;
                off += esz;
            }
        }
    }
    CloseResFile(rref);
}

static void log_rave_extensions_diag(TbLog *log)
{
    SInt16 ext_vref = 0;
    SInt32 ext_dir = 0;
    OSErr ferr = FindFolder(-32768 /*kOnSystemDisk*/, 0x6578746EUL /*'extn'*/,
                            false, &ext_vref, &ext_dir);
    if (ferr != noErr) {
        tb_log_line(log, "INFO RAVE_DIAG FindFolder('extn') err=%d", (int)ferr);
        return;
    }
    dump_cfrg_entries(log, ext_vref, ext_dir, "\pQuickDraw\xaa 3D RAVE", "qd3d_rave");
    dump_cfrg_entries(log, ext_vref, ext_dir, "\pQuickDraw\xaa 3D", "qd3d");
    dump_cfrg_entries(log, ext_vref, ext_dir, "\pClassic RAVE", "classic_rave");
}

static Boolean run_rave_suite(TbLog *log, WindowPtr win, unsigned *passed, unsigned *failed)
{
    RaveApi rave;
    TQADevice dev;
    TQARect rect;
    TQAEngine *eng;
    TQAEngine *hw_eng = NULL;
    TQAEngine *sw_eng = NULL;
    unsigned eng_count = 0u;
    static const char *const kRaveTags[7] = {
        "RAVE_GOURAUD", "RAVE_ZTEST", "RAVE_ALPHA", "RAVE_HAZE",
        "RAVE_T1555", "RAVE_T555", "RAVE_T8888"
    };
    unsigned ti;

    {
        OSErr e1 = noErr, e2 = noErr;
        const char *fail_sym = NULL;
        Str255 err_name;
        if (!rave_load_api_diag(&rave, &e1, &e2, &fail_sym, err_name)) {
            char ename[256];
            unsigned n = err_name[0];
            if (n >= sizeof ename) n = sizeof ename - 1u;
            memcpy(ename, &err_name[1], n);
            ename[n] = '\0';
            tb_log_line(log, "FAIL RAVE_LOAD unable to load QuickDraw 3D RAVE CFM library err1=%d err2=%d sym=%s err_name=\"%s\"",
                        (int)e1, (int)e2, fail_sym != NULL ? fail_sym : "none", ename);
            log_rave_extensions_diag(log);
            ++(*failed);
            return false;
        }
    }

    dev.deviceType = kQADeviceGDevice;
    dev.device.gDevice = GetMainDevice();
    rect.left = kWinLeft;
    rect.top = kWinTop;
    rect.right = kWinLeft + kWinW;
    rect.bottom = kWinTop + kWinH;

    for (eng = rave.QADeviceGetFirstEngine(&dev);
         eng != NULL;
         eng = rave.QADeviceGetNextEngine(&dev, eng)) {
        char name[128];
        unsigned long opt = 0u;
        memset(name, 0, sizeof name);
        (void)rave.QAEngineGestalt(eng, kQAGestalt_ASCIIName, name);
        (void)rave.QAEngineGestalt(eng, kQAGestalt_OptionalFeatures, &opt);
        tb_log_line(log, "INFO RAVE_ENGINE idx=%u name=\"%s\" opt=0x%08lx",
                    eng_count, name, opt);
        if (strstr(name, "Apple Software") != NULL) {
            if (sw_eng == NULL) sw_eng = eng;
        } else {
            if (hw_eng == NULL) hw_eng = eng;
        }
        ++eng_count;
    }

    if (hw_eng == NULL) {
        tb_log_line(log, "FAIL RAVE_ENGINE no hardware RAVE engine found (count=%u)", eng_count);
        ++(*failed);
        rave_unload_api(&rave);
        return false;
    }

    for (ti = 0u; ti < 7u; ++ti) {
        long pos = 0;
        TQADrawContext *ctx = NULL;
        TQAError err;
        TQATexture *tex = NULL;
        uint16_t tex16[16 * 16];
        uint32_t tex32[16 * 16];
        uint8_t tex_kat[16 * 16 * 4];
        KatState st;
        WitnessCompareResult cmp;
        char detail[192];

        if (!tb_journal_begin(log, kRaveTags[ti], &pos)) {
            ++(*failed);
            continue;
        }

        err = rave.QADrawContextNew(&dev, &rect, NULL, hw_eng, kQAContext_NoDither, &ctx);
        if (err != kQANoErr || ctx == NULL) {
            snprintf(detail, sizeof detail, "QADrawContextNew err=%ld", err);
            (void)tb_journal_commit(log, pos, "FAIL", detail);
            ++(*failed);
            continue;
        }

        ctx->setFloat(ctx, kQATag_ColorBG_a, 1.0f);
        ctx->setFloat(ctx, kQATag_ColorBG_r, 0.05f);
        ctx->setFloat(ctx, kQATag_ColorBG_g, 0.10f);
        ctx->setFloat(ctx, kQATag_ColorBG_b, 0.15f);
        ctx->setInt(ctx, kQATag_PerspectiveZ, kQAPerspectiveZ_On);
        ctx->setInt(ctx, kQATag_ZFunction, kQAZFunction_LT);
        ctx->setInt(ctx, kQATag_Blend, kQABlend_PreMultiply);
        ctx->setInt(ctx, kQATag_FogMode, kQAFogMode_None);

        memset(&st, 0, sizeof st);
        kat_clear(clamp01_u8(0.05f), clamp01_u8(0.10f), clamp01_u8(0.15f), 255u, 1.0f);

        ctx->renderStart(ctx, NULL, NULL);

        if (ti == 0u) {
            /* RAVE_GOURAUD */
            TQAVGouraud v0 = make_qa_gouraud(8.25f, 8.25f, 0.3f, 1.0f, 1.0f, 0.1f, 0.1f, 1.0f);
            TQAVGouraud v1 = make_qa_gouraud(55.75f, 12.25f, 0.3f, 1.0f, 0.1f, 1.0f, 0.1f, 1.0f);
            TQAVGouraud v2 = make_qa_gouraud(24.25f, 55.75f, 0.3f, 1.0f, 0.1f, 0.2f, 1.0f, 1.0f);
            KatVert k0 = {8.25f, 8.25f, 0.3f, 1.0f, 1.0f, 0.1f, 0.1f, 1.0f, 0.0f, 0.0f};
            KatVert k1 = {55.75f, 12.25f, 0.3f, 1.0f, 0.1f, 1.0f, 0.1f, 1.0f, 0.0f, 0.0f};
            KatVert k2 = {24.25f, 55.75f, 0.3f, 1.0f, 0.1f, 0.2f, 1.0f, 1.0f, 0.0f, 0.0f};
            ctx->drawTriGouraud(ctx, &v0, &v1, &v2, kQATriFlags_None);
            st.z_test = true;
            st.z_write = true;
            kat_draw_tri(&k0, &k1, &k2, &st);
        } else if (ti == 1u) {
            /* RAVE_ZTEST: near blue drawn first, far red drawn second must lose */
            TQAVGouraud f0 = make_qa_gouraud(10.25f, 10.25f, 0.2f, 1.0f, 0.1f, 0.3f, 0.95f, 1.0f);
            TQAVGouraud f1 = make_qa_gouraud(54.75f, 10.25f, 0.2f, 1.0f, 0.1f, 0.3f, 0.95f, 1.0f);
            TQAVGouraud f2 = make_qa_gouraud(32.25f, 54.75f, 0.2f, 1.0f, 0.1f, 0.3f, 0.95f, 1.0f);
            TQAVGouraud b0 = make_qa_gouraud(18.25f, 6.25f, 0.7f, 1.0f, 0.95f, 0.15f, 0.15f, 1.0f);
            TQAVGouraud b1 = make_qa_gouraud(58.75f, 32.25f, 0.7f, 1.0f, 0.95f, 0.15f, 0.15f, 1.0f);
            TQAVGouraud b2 = make_qa_gouraud(8.25f, 48.75f, 0.7f, 1.0f, 0.95f, 0.15f, 0.15f, 1.0f);
            KatVert kf0 = {10.25f, 10.25f, 0.2f, 1.0f, 0.1f, 0.3f, 0.95f, 1.0f, 0.0f, 0.0f};
            KatVert kf1 = {54.75f, 10.25f, 0.2f, 1.0f, 0.1f, 0.3f, 0.95f, 1.0f, 0.0f, 0.0f};
            KatVert kf2 = {32.25f, 54.75f, 0.2f, 1.0f, 0.1f, 0.3f, 0.95f, 1.0f, 0.0f, 0.0f};
            KatVert kb0 = {18.25f, 6.25f, 0.7f, 1.0f, 0.95f, 0.15f, 0.15f, 1.0f, 0.0f, 0.0f};
            KatVert kb1 = {58.75f, 32.25f, 0.7f, 1.0f, 0.95f, 0.15f, 0.15f, 1.0f, 0.0f, 0.0f};
            KatVert kb2 = {8.25f, 48.75f, 0.7f, 1.0f, 0.95f, 0.15f, 0.15f, 1.0f, 0.0f, 0.0f};
            ctx->drawTriGouraud(ctx, &f0, &f1, &f2, kQATriFlags_None);
            ctx->drawTriGouraud(ctx, &b0, &b1, &b2, kQATriFlags_None);
            st.z_test = true;
            st.z_write = true;
            kat_draw_tri(&kf0, &kf1, &kf2, &st);
            kat_draw_tri(&kb0, &kb1, &kb2, &st);
        } else if (ti == 2u) {
            /* RAVE_ALPHA: opaque green base, then 50% red triangle blended on top */
            TQAVGouraud g0 = make_qa_gouraud(6.25f, 6.25f, 0.6f, 1.0f, 0.1f, 0.85f, 0.2f, 1.0f);
            TQAVGouraud g1 = make_qa_gouraud(58.75f, 6.25f, 0.6f, 1.0f, 0.1f, 0.85f, 0.2f, 1.0f);
            TQAVGouraud g2 = make_qa_gouraud(58.75f, 58.75f, 0.6f, 1.0f, 0.1f, 0.85f, 0.2f, 1.0f);
            TQAVGouraud g3 = make_qa_gouraud(6.25f, 58.75f, 0.6f, 1.0f, 0.1f, 0.85f, 0.2f, 1.0f);
            TQAVGouraud a0 = make_qa_gouraud(12.25f, 12.25f, 0.3f, 1.0f, 0.9f, 0.1f, 0.1f, 0.5f);
            TQAVGouraud a1 = make_qa_gouraud(52.75f, 18.25f, 0.3f, 1.0f, 0.9f, 0.1f, 0.1f, 0.5f);
            TQAVGouraud a2 = make_qa_gouraud(28.25f, 52.75f, 0.3f, 1.0f, 0.9f, 0.1f, 0.1f, 0.5f);
            KatVert kg0 = {6.25f, 6.25f, 0.6f, 1.0f, 0.1f, 0.85f, 0.2f, 1.0f, 0.0f, 0.0f};
            KatVert kg1 = {58.75f, 6.25f, 0.6f, 1.0f, 0.1f, 0.85f, 0.2f, 1.0f, 0.0f, 0.0f};
            KatVert kg2 = {58.75f, 58.75f, 0.6f, 1.0f, 0.1f, 0.85f, 0.2f, 1.0f, 0.0f, 0.0f};
            KatVert kg3 = {6.25f, 58.75f, 0.6f, 1.0f, 0.1f, 0.85f, 0.2f, 1.0f, 0.0f, 0.0f};
            KatVert ka0 = {12.25f, 12.25f, 0.3f, 1.0f, 0.9f, 0.1f, 0.1f, 0.5f, 0.0f, 0.0f};
            KatVert ka1 = {52.75f, 18.25f, 0.3f, 1.0f, 0.9f, 0.1f, 0.1f, 0.5f, 0.0f, 0.0f};
            KatVert ka2 = {28.25f, 52.75f, 0.3f, 1.0f, 0.9f, 0.1f, 0.1f, 0.5f, 0.0f, 0.0f};
            ctx->drawTriGouraud(ctx, &g0, &g1, &g2, kQATriFlags_None);
            ctx->drawTriGouraud(ctx, &g0, &g2, &g3, kQATriFlags_None);
            ctx->setInt(ctx, kQATag_Blend, kQABlend_Interpolate);
            ctx->drawTriGouraud(ctx, &a0, &a1, &a2, kQATriFlags_None);
            st.z_test = true;
            st.z_write = true;
            kat_draw_tri(&kg0, &kg1, &kg2, &st);
            kat_draw_tri(&kg0, &kg2, &kg3, &st);
            st.blend_alpha = true;
            kat_draw_tri(&ka0, &ka1, &ka2, &st);
        } else if (ti == 3u) {
            /* RAVE_HAZE: linear fog across invW = (1.0, 0.5, 0.2) */
            TQAVGouraud h0 = make_qa_gouraud(8.25f, 8.25f, 0.2f, 1.0f, 0.9f, 0.2f, 0.1f, 1.0f);
            TQAVGouraud h1 = make_qa_gouraud(56.25f, 8.25f, 0.4f, 0.5f, 0.9f, 0.2f, 0.1f, 1.0f);
            TQAVGouraud h2 = make_qa_gouraud(32.25f, 56.25f, 0.8f, 0.2f, 0.9f, 0.2f, 0.1f, 1.0f);
            KatVert kh0 = {8.25f, 8.25f, 0.2f, 1.0f, 0.9f, 0.2f, 0.1f, 1.0f, 0.0f, 0.0f};
            KatVert kh1 = {56.25f, 8.25f, 0.4f, 2.0f, 0.9f, 0.2f, 0.1f, 1.0f, 0.0f, 0.0f};
            KatVert kh2 = {32.25f, 56.25f, 0.8f, 5.0f, 0.9f, 0.2f, 0.1f, 1.0f, 0.0f, 0.0f};
            ctx->setInt(ctx, kQATag_FogMode, kQAFogMode_Linear);
            ctx->setFloat(ctx, kQATag_FogColor_a, 1.0f);
            ctx->setFloat(ctx, kQATag_FogColor_r, 0.25f);
            ctx->setFloat(ctx, kQATag_FogColor_g, 0.50f);
            ctx->setFloat(ctx, kQATag_FogColor_b, 0.75f);
            ctx->setFloat(ctx, kQATag_FogStart, 1.0f);
            ctx->setFloat(ctx, kQATag_FogEnd, 5.0f);
            ctx->drawTriGouraud(ctx, &h0, &h1, &h2, kQATriFlags_None);
            st.z_test = true;
            st.z_write = true;
            st.fog_linear = true;
            st.fog_start = 1.0f;
            st.fog_end = 5.0f;
            st.fog_r = 0.25f;
            st.fog_g = 0.50f;
            st.fog_b = 0.75f;
            kat_draw_tri(&kh0, &kh1, &kh2, &st);
        } else {
            /* RAVE_T1555 (ti==4), RAVE_T555 (ti==5), RAVE_T8888 (ti==6) */
            TQAImage img;
            TQAImagePixelType ptype = (ti == 4u) ? kQAPixel_ARGB16
                                    : (ti == 5u ? kQAPixel_RGB16 : kQAPixel_ARGB32);
            uint32_t tx, ty;
            for (ty = 0u; ty < 16u; ++ty) {
                for (tx = 0u; tx < 16u; ++tx) {
                    uint8_t r8 = (uint8_t)(40u + tx * 13u);
                    uint8_t g8 = (uint8_t)(30u + ty * 14u);
                    uint8_t b8 = (uint8_t)((tx ^ ty) * 16u);
                    uint8_t r5 = r8 >> 3;
                    uint8_t g5 = g8 >> 3;
                    uint8_t b5 = b8 >> 3;
                    size_t pidx = (size_t)ty * 16u + tx;
                    if (ti == 4u || ti == 5u) {
                        uint16_t a1 = (ti == 4u) ? 0x8000u : 0x0000u;
                        tex16[pidx] = (uint16_t)(a1 | ((uint16_t)r5 << 10) |
                                                 ((uint16_t)g5 << 5) | b5);
                        tex_kat[pidx * 4u + 0u] = (uint8_t)(r5 * 255u / 31u);
                        tex_kat[pidx * 4u + 1u] = (uint8_t)(g5 * 255u / 31u);
                        tex_kat[pidx * 4u + 2u] = (uint8_t)(b5 * 255u / 31u);
                        tex_kat[pidx * 4u + 3u] = 255u;
                    } else {
                        tex32[pidx] = 0xff000000u | ((uint32_t)r8 << 16) |
                                      ((uint32_t)g8 << 8) | b8;
                        tex_kat[pidx * 4u + 0u] = r8;
                        tex_kat[pidx * 4u + 1u] = g8;
                        tex_kat[pidx * 4u + 2u] = b8;
                        tex_kat[pidx * 4u + 3u] = 255u;
                    }
                }
            }
            img.width = 16;
            img.height = 16;
            img.rowBytes = (ti == 6u) ? 16 * 4 : 16 * 2;
            img.pixmap = (ti == 6u) ? (void *)tex32 : (void *)tex16;
            err = rave.QATextureNew(hw_eng, kQATexture_NoCompression, ptype, &img, &tex);
            if (err != kQANoErr || tex == NULL) {
                snprintf(detail, sizeof detail, "QATextureNew err=%ld", err);
                (void)ctx->renderEnd(ctx, NULL);
                rave.QADrawContextDelete(ctx);
                (void)tb_journal_commit(log, pos, "FAIL", detail);
                ++(*failed);
                continue;
            }
            ctx->setInt(ctx, kQATag_TextureFilter, kQATextureFilter_Fast);
            ctx->setInt(ctx, kQATag_TextureOp, kQATextureOp_Modulate);
            ctx->setPtr(ctx, kQATag_Texture, tex);
            {
                TQAVTexture v0 = make_qa_tex(8.25f, 8.25f, 0.4f, 1.0f, 0.0f, 1.0f);
                TQAVTexture v1 = make_qa_tex(55.75f, 8.25f, 0.4f, 1.0f, 1.0f, 1.0f);
                TQAVTexture v2 = make_qa_tex(55.75f, 55.75f, 0.4f, 1.0f, 1.0f, 0.0f);
                TQAVTexture v3 = make_qa_tex(8.25f, 55.75f, 0.4f, 1.0f, 0.0f, 0.0f);
                KatVert k0 = {8.25f, 8.25f, 0.4f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 0.0f, 0.0f};
                KatVert k1 = {55.75f, 8.25f, 0.4f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 0.0f};
                KatVert k2 = {55.75f, 55.75f, 0.4f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f};
                KatVert k3 = {8.25f, 55.75f, 0.4f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 0.0f, 1.0f};
                ctx->drawTriTexture(ctx, &v0, &v1, &v2, kQATriFlags_None);
                ctx->drawTriTexture(ctx, &v0, &v2, &v3, kQATriFlags_None);
                st.z_test = true;
                st.z_write = true;
                st.textured = true;
                st.tex_rgba = tex_kat;
                st.tex_w = 16u;
                st.tex_h = 16u;
                kat_draw_tri(&k0, &k1, &k2, &st);
                kat_draw_tri(&k0, &k2, &k3, &st);
            }
        }

        (void)ctx->renderEnd(ctx, NULL);
        (void)ctx->sync(ctx);
        capture_window_qd_rgba(win, g_buf_hw);

        if (tex != NULL) {
            (void)rave.QATextureDetach(hw_eng, tex);
            rave.QATextureDelete(hw_eng, tex);
            tex = NULL;
        }
        rave.QADrawContextDelete(ctx);

        cmp = compare_rgba_witness(g_buf_hw, g_buf_kat, 9u, 4.0, true);
        snprintf(detail, sizeof detail,
                 "%s bad=%lu max=%lu mean=%.2f blk=(%lu,%lu):%lu p0=(%lu,%lu):%u,%u,%u/%u,%u,%u",
                 kRaveTags[ti],
                 (unsigned long)cmp.bad_pixels,
                 (unsigned long)cmp.max_diff,
                 cmp.mean_abs_diff,
                 (unsigned long)cmp.worst_block_x,
                 (unsigned long)cmp.worst_block_y,
                 (unsigned long)cmp.worst_block_bad,
                 (unsigned long)cmp.first_bad_x, (unsigned long)cmp.first_bad_y,
                 (unsigned)cmp.first_got[0], (unsigned)cmp.first_got[1], (unsigned)cmp.first_got[2],
                 (unsigned)cmp.first_ref[0], (unsigned)cmp.first_ref[1], (unsigned)cmp.first_ref[2]);
        (void)tb_journal_commit(log, pos, cmp.passed ? "PASS" : "FAIL", detail);
        if (cmp.passed) ++(*passed);
        else ++(*failed);
    }

    rave_unload_api(&rave);
    return true;
}

/* ---------------- OpenGL Pixel-Witness Suite ---------------- */

static void gl_flip_readpixels(const uint8_t *raw, uint8_t *top_down)
{
    uint32_t y;
    for (y = 0u; y < kWinH; ++y) {
        memcpy(top_down + (size_t)y * kWinW * 4u,
               raw + (size_t)(kWinH - 1u - y) * kWinW * 4u,
               kWinW * 4u);
    }
}

static void gl_build_checker_tex(uint8_t *rgba, uint32_t dim, uint32_t shift_color)
{
    uint32_t x, y;
    for (y = 0u; y < dim; ++y) {
        for (x = 0u; x < dim; ++x) {
            size_t idx = ((size_t)y * dim + x) * 4u;
            Boolean odd = (((x >> 2) ^ (y >> 2)) & 1u) != 0u;
            if (shift_color == 0u) {
                rgba[idx + 0u] = odd ? 240u : 40u;
                rgba[idx + 1u] = odd ? 220u : 90u;
                rgba[idx + 2u] = odd ? 60u : 210u;
                rgba[idx + 3u] = odd ? 220u : 120u;
            } else {
                /* Distinct solid per mip level for mipmap test */
                rgba[idx + 0u] = (uint8_t)(40u + shift_color * 40u);
                rgba[idx + 1u] = (uint8_t)(220u - shift_color * 35u);
                rgba[idx + 2u] = (uint8_t)(80u + shift_color * 30u);
                rgba[idx + 3u] = 255u;
            }
        }
    }
}

static void gl_render_scene(AglApi *agl, unsigned scene, Boolean build_kat)
{
    static uint8_t tex0[16 * 16 * 4];
    static uint8_t tex_m1[8 * 8 * 4];
    static uint8_t tex_m2[4 * 4 * 4];
    static uint8_t tex_m3[2 * 2 * 4];
    static uint8_t tex_m4[1 * 1 * 4];
    GLuint tex_id = 0u;
    KatState st;

    memset(&st, 0, sizeof st);
    agl->glViewport(0, 0, kWinW, kWinH);
    agl->glMatrixMode(GL_PROJECTION);
    agl->glLoadIdentity();
    agl->glOrtho(0.0, (double)kWinW, (double)kWinH, 0.0, 0.0, 1.0);
    agl->glMatrixMode(GL_MODELVIEW);
    agl->glLoadIdentity();

    agl->glDisable(GL_TEXTURE_2D);
    agl->glDisable(GL_BLEND);
    agl->glDisable(GL_FOG);
    agl->glDisable(GL_CULL_FACE);
    agl->glEnable(GL_DEPTH_TEST);
    agl->glDepthFunc(GL_LESS);
    agl->glShadeModel(GL_SMOOTH);
    agl->glClearColor(0.05f, 0.10f, 0.15f, 1.0f);
    agl->glClearDepth(1.0);
    agl->glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    if (build_kat) {
        kat_clear(clamp01_u8(0.05f), clamp01_u8(0.10f), clamp01_u8(0.15f), 255u, 1.0f);
    }

    if (scene == 0u) {
        /* GL_GOURAUD */
        KatVert v0 = {8.25f, 8.25f, 0.3f, 1.0f, 1.0f, 0.1f, 0.1f, 1.0f, 0.0f, 0.0f};
        KatVert v1 = {55.75f, 12.25f, 0.3f, 1.0f, 0.1f, 1.0f, 0.1f, 1.0f, 0.0f, 0.0f};
        KatVert v2 = {24.25f, 55.75f, 0.3f, 1.0f, 0.1f, 0.2f, 1.0f, 1.0f, 0.0f, 0.0f};
        agl->glBegin(GL_TRIANGLES);
        agl->glColor4f(v0.r, v0.g, v0.b, v0.a); agl->glVertex3f(v0.x, v0.y, -v0.z);
        agl->glColor4f(v1.r, v1.g, v1.b, v1.a); agl->glVertex3f(v1.x, v1.y, -v1.z);
        agl->glColor4f(v2.r, v2.g, v2.b, v2.a); agl->glVertex3f(v2.x, v2.y, -v2.z);
        agl->glEnd();
        if (build_kat) {
            st.z_test = true; st.z_write = true;
            kat_draw_tri(&v0, &v1, &v2, &st);
        }
    } else if (scene == 1u) {
        /* GL_ZTEST */
        KatVert f0 = {10.25f, 10.25f, 0.2f, 1.0f, 0.1f, 0.3f, 0.95f, 1.0f, 0.0f, 0.0f};
        KatVert f1 = {54.75f, 10.25f, 0.2f, 1.0f, 0.1f, 0.3f, 0.95f, 1.0f, 0.0f, 0.0f};
        KatVert f2 = {32.25f, 54.75f, 0.2f, 1.0f, 0.1f, 0.3f, 0.95f, 1.0f, 0.0f, 0.0f};
        KatVert b0 = {18.25f, 6.25f, 0.7f, 1.0f, 0.95f, 0.15f, 0.15f, 1.0f, 0.0f, 0.0f};
        KatVert b1 = {58.75f, 32.25f, 0.7f, 1.0f, 0.95f, 0.15f, 0.15f, 1.0f, 0.0f, 0.0f};
        KatVert b2 = {8.25f, 48.75f, 0.7f, 1.0f, 0.95f, 0.15f, 0.15f, 1.0f, 0.0f, 0.0f};
        agl->glBegin(GL_TRIANGLES);
        agl->glColor4f(f0.r, f0.g, f0.b, 1.0f); agl->glVertex3f(f0.x, f0.y, -f0.z);
        agl->glColor4f(f1.r, f1.g, f1.b, 1.0f); agl->glVertex3f(f1.x, f1.y, -f1.z);
        agl->glColor4f(f2.r, f2.g, f2.b, 1.0f); agl->glVertex3f(f2.x, f2.y, -f2.z);
        agl->glColor4f(b0.r, b0.g, b0.b, 1.0f); agl->glVertex3f(b0.x, b0.y, -b0.z);
        agl->glColor4f(b1.r, b1.g, b1.b, 1.0f); agl->glVertex3f(b1.x, b1.y, -b1.z);
        agl->glColor4f(b2.r, b2.g, b2.b, 1.0f); agl->glVertex3f(b2.x, b2.y, -b2.z);
        agl->glEnd();
        if (build_kat) {
            st.z_test = true; st.z_write = true;
            kat_draw_tri(&f0, &f1, &f2, &st);
            kat_draw_tri(&b0, &b1, &b2, &st);
        }
    } else if (scene == 2u) {
        /* GL_ALPHA */
        KatVert g0 = {6.25f, 6.25f, 0.6f, 1.0f, 0.1f, 0.85f, 0.2f, 1.0f, 0.0f, 0.0f};
        KatVert g1 = {58.75f, 6.25f, 0.6f, 1.0f, 0.1f, 0.85f, 0.2f, 1.0f, 0.0f, 0.0f};
        KatVert g2 = {58.75f, 58.75f, 0.6f, 1.0f, 0.1f, 0.85f, 0.2f, 1.0f, 0.0f, 0.0f};
        KatVert g3 = {6.25f, 58.75f, 0.6f, 1.0f, 0.1f, 0.85f, 0.2f, 1.0f, 0.0f, 0.0f};
        KatVert a0 = {12.25f, 12.25f, 0.3f, 1.0f, 0.9f, 0.1f, 0.1f, 0.5f, 0.0f, 0.0f};
        KatVert a1 = {52.75f, 18.25f, 0.3f, 1.0f, 0.9f, 0.1f, 0.1f, 0.5f, 0.0f, 0.0f};
        KatVert a2 = {28.25f, 52.75f, 0.3f, 1.0f, 0.9f, 0.1f, 0.1f, 0.5f, 0.0f, 0.0f};
        agl->glBegin(GL_TRIANGLES);
        agl->glColor4f(0.1f, 0.85f, 0.2f, 1.0f);
        agl->glVertex3f(g0.x, g0.y, -g0.z); agl->glVertex3f(g1.x, g1.y, -g1.z); agl->glVertex3f(g2.x, g2.y, -g2.z);
        agl->glVertex3f(g0.x, g0.y, -g0.z); agl->glVertex3f(g2.x, g2.y, -g2.z); agl->glVertex3f(g3.x, g3.y, -g3.z);
        agl->glEnd();
        agl->glEnable(GL_BLEND);
        agl->glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        agl->glBegin(GL_TRIANGLES);
        agl->glColor4f(a0.r, a0.g, a0.b, a0.a); agl->glVertex3f(a0.x, a0.y, -a0.z);
        agl->glColor4f(a1.r, a1.g, a1.b, a1.a); agl->glVertex3f(a1.x, a1.y, -a1.z);
        agl->glColor4f(a2.r, a2.g, a2.b, a2.a); agl->glVertex3f(a2.x, a2.y, -a2.z);
        agl->glEnd();
        if (build_kat) {
            st.z_test = true; st.z_write = true;
            kat_draw_tri(&g0, &g1, &g2, &st);
            kat_draw_tri(&g0, &g2, &g3, &st);
            st.blend_alpha = true;
            kat_draw_tri(&a0, &a1, &a2, &st);
        }
    } else if (scene == 3u) {
        /* GL_FOG */
        static const GLfloat fog_col[4] = {0.25f, 0.50f, 0.75f, 1.0f};
        KatVert h0 = {8.25f, 8.25f, 0.1f, 0.1f, 0.9f, 0.2f, 0.1f, 1.0f, 0.0f, 0.0f};
        KatVert h1 = {56.25f, 8.25f, 0.5f, 0.5f, 0.9f, 0.2f, 0.1f, 1.0f, 0.0f, 0.0f};
        KatVert h2 = {32.25f, 56.25f, 0.9f, 0.9f, 0.9f, 0.2f, 0.1f, 1.0f, 0.0f, 0.0f};
        agl->glEnable(GL_FOG);
        agl->glFogi(GL_FOG_MODE, GL_LINEAR);
        agl->glFogf(GL_FOG_START, 0.0f);
        agl->glFogf(GL_FOG_END, 1.0f);
        agl->glFogfv(GL_FOG_COLOR, fog_col);
        agl->glBegin(GL_TRIANGLES);
        agl->glColor4f(h0.r, h0.g, h0.b, 1.0f); agl->glVertex3f(h0.x, h0.y, -h0.z);
        agl->glColor4f(h1.r, h1.g, h1.b, 1.0f); agl->glVertex3f(h1.x, h1.y, -h1.z);
        agl->glColor4f(h2.r, h2.g, h2.b, 1.0f); agl->glVertex3f(h2.x, h2.y, -h2.z);
        agl->glEnd();
        if (build_kat) {
            st.z_test = true; st.z_write = true;
            st.fog_linear = true; st.fog_start = 0.0f; st.fog_end = 1.0f;
            st.fog_r = 0.25f; st.fog_g = 0.50f; st.fog_b = 0.75f;
            kat_draw_tri(&h0, &h1, &h2, &st);
        }
    } else if (scene == 4u || scene == 5u || scene == 6u || scene == 7u) {
        /* 4: TEX_NEAREST, 5: TEX_BILINEAR, 6: TEX_MIPMAP, 7: TEX_WRAP_CLAMP */
        Boolean bilinear = (scene == 5u || scene == 6u);
        Boolean mipmap = (scene == 6u);
        Boolean clamp = (scene == 7u);
        float u0 = clamp ? -0.25f : 0.0f;
        float u1 = clamp ? 1.25f : (scene == 7u ? 2.0f : 1.0f);
        KatVert v0 = {8.25f, 8.25f, 0.4f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, u0, u0};
        KatVert v1 = {55.75f, 8.25f, 0.4f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, u1, u0};
        KatVert v2 = {55.75f, 55.75f, 0.4f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, u1, u1};
        KatVert v3 = {8.25f, 55.75f, 0.4f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, u0, u1};

        gl_build_checker_tex(tex0, 16u, 0u);
        agl->glEnable(GL_TEXTURE_2D);
        agl->glGenTextures(1, &tex_id);
        agl->glBindTexture(GL_TEXTURE_2D, tex_id);
        agl->glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        agl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, bilinear ? GL_LINEAR : GL_NEAREST);
        agl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
                             mipmap ? GL_LINEAR_MIPMAP_LINEAR : (bilinear ? GL_LINEAR : GL_NEAREST));
        agl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, clamp ? GL_CLAMP_TO_EDGE : GL_REPEAT);
        agl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, clamp ? GL_CLAMP_TO_EDGE : GL_REPEAT);
        agl->glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE,
                       scene == 7u ? GL_DECAL : GL_MODULATE);
        agl->glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, tex0);
        if (mipmap) {
            gl_build_checker_tex(tex_m1, 8u, 1u);
            gl_build_checker_tex(tex_m2, 4u, 2u);
            gl_build_checker_tex(tex_m3, 2u, 3u);
            gl_build_checker_tex(tex_m4, 1u, 4u);
            agl->glTexImage2D(GL_TEXTURE_2D, 1, GL_RGBA, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, tex_m1);
            agl->glTexImage2D(GL_TEXTURE_2D, 2, GL_RGBA, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, tex_m2);
            agl->glTexImage2D(GL_TEXTURE_2D, 3, GL_RGBA, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, tex_m3);
            agl->glTexImage2D(GL_TEXTURE_2D, 4, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, tex_m4);
        }
        agl->glBegin(GL_TRIANGLES);
        agl->glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
        agl->glTexCoord2f(v0.u, v0.v); agl->glVertex3f(v0.x, v0.y, -v0.z);
        agl->glTexCoord2f(v1.u, v1.v); agl->glVertex3f(v1.x, v1.y, -v1.z);
        agl->glTexCoord2f(v2.u, v2.v); agl->glVertex3f(v2.x, v2.y, -v2.z);
        agl->glTexCoord2f(v0.u, v0.v); agl->glVertex3f(v0.x, v0.y, -v0.z);
        agl->glTexCoord2f(v2.u, v2.v); agl->glVertex3f(v2.x, v2.y, -v2.z);
        agl->glTexCoord2f(v3.u, v3.v); agl->glVertex3f(v3.x, v3.y, -v3.z);
        agl->glEnd();
        agl->glDeleteTextures(1, &tex_id);

        if (build_kat) {
            st.z_test = true; st.z_write = true;
            st.textured = true;
            st.tex_bilinear = bilinear;
            st.tex_clamp = clamp;
            st.tex_decal = (scene == 7u);
            st.tex_rgba = tex0;
            st.tex_w = 16u;
            st.tex_h = 16u;
            kat_draw_tri(&v0, &v1, &v2, &st);
            kat_draw_tri(&v0, &v2, &v3, &st);
        }
    } else {
        /* 8: GL_STRIP_FAN (exercises ring topology expansion for strip + fan;
         * ATY,Rage128Ps OpenGL leaves VC_FPU_SETUP un-culled and switches to
         * 0x4159 when GL_CULL_FACE is active, so culling is unit-tested in C++). */
        KatVert s0 = {8.25f, 10.25f, 0.3f, 1.0f, 0.9f, 0.2f, 0.2f, 1.0f, 0.0f, 0.0f};
        KatVert s1 = {8.25f, 34.25f, 0.3f, 1.0f, 0.2f, 0.9f, 0.2f, 1.0f, 0.0f, 0.0f};
        KatVert s2 = {30.25f, 10.25f, 0.3f, 1.0f, 0.2f, 0.2f, 0.9f, 1.0f, 0.0f, 0.0f};
        KatVert s3 = {30.25f, 34.25f, 0.3f, 1.0f, 0.9f, 0.9f, 0.2f, 1.0f, 0.0f, 0.0f};
        KatVert f0 = {44.25f, 44.25f, 0.3f, 1.0f, 0.85f, 0.4f, 0.1f, 1.0f, 0.0f, 0.0f};
        KatVert f1 = {56.25f, 34.25f, 0.3f, 1.0f, 0.2f, 0.85f, 0.7f, 1.0f, 0.0f, 0.0f};
        KatVert f2 = {34.25f, 34.25f, 0.3f, 1.0f, 0.4f, 0.3f, 0.95f, 1.0f, 0.0f, 0.0f};
        KatVert f3 = {34.25f, 56.25f, 0.3f, 1.0f, 0.9f, 0.2f, 0.7f, 1.0f, 0.0f, 0.0f};
        agl->glBegin(GL_TRIANGLE_STRIP);
        agl->glColor4f(s0.r, s0.g, s0.b, 1.0f); agl->glVertex3f(s0.x, s0.y, -s0.z);
        agl->glColor4f(s1.r, s1.g, s1.b, 1.0f); agl->glVertex3f(s1.x, s1.y, -s1.z);
        agl->glColor4f(s2.r, s2.g, s2.b, 1.0f); agl->glVertex3f(s2.x, s2.y, -s2.z);
        agl->glColor4f(s3.r, s3.g, s3.b, 1.0f); agl->glVertex3f(s3.x, s3.y, -s3.z);
        agl->glEnd();
        agl->glBegin(GL_TRIANGLE_FAN);
        agl->glColor4f(f0.r, f0.g, f0.b, 1.0f); agl->glVertex3f(f0.x, f0.y, -f0.z);
        agl->glColor4f(f1.r, f1.g, f1.b, 1.0f); agl->glVertex3f(f1.x, f1.y, -f1.z);
        agl->glColor4f(f2.r, f2.g, f2.b, 1.0f); agl->glVertex3f(f2.x, f2.y, -f2.z);
        agl->glColor4f(f3.r, f3.g, f3.b, 1.0f); agl->glVertex3f(f3.x, f3.y, -f3.z);
        agl->glEnd();
        if (build_kat) {
            st.z_test = true; st.z_write = true;
            kat_draw_tri(&s0, &s1, &s2, &st);
            kat_draw_tri(&s2, &s1, &s3, &st);
            kat_draw_tri(&f0, &f1, &f2, &st);
            kat_draw_tri(&f0, &f2, &f3, &st);
        }
    }
    agl->glFinish();
}

static Boolean run_gl_suite(TbLog *log, WindowPtr win, unsigned *passed, unsigned *failed)
{
    AglApi agl;
    AGLDevice gdev = GetMainDevice();
    AGLRendererInfo rinfo;
    AGLRendererInfo cur;
    GLint hw_id = 0;
    GLint sw_id = 0;
    Boolean has_hw = false;
    Boolean has_sw = false;
    AGLPixelFormat hw_pf = NULL, sw_pf = NULL;
    AGLContext hw_ctx = NULL, sw_ctx = NULL;
    static const char *const kGlTags[9] = {
        "GL_GOURAUD", "GL_ZTEST", "GL_ALPHA", "GL_FOG",
        "GL_TEX_NEAREST", "GL_TEX_BILINEAR", "GL_TEX_MIPMAP",
        "GL_TEX_WRAP_CLAMP", "GL_STRIP_FAN"
    };
    unsigned si;

    if (!agl_load_api(&agl)) {
        tb_log_line(log, "FAIL AGL_LOAD unable to load OpenGLLibrary CFM library");
        ++(*failed);
        return false;
    }

    rinfo = agl.aglQueryRendererInfo(&gdev, 1);
    if (rinfo == NULL) {
        tb_log_line(log, "FAIL AGL_INFO aglQueryRendererInfo returned NULL");
        ++(*failed);
        agl_unload_api(&agl);
        return false;
    }
    for (cur = rinfo; cur != NULL; cur = agl.aglNextRendererInfo(cur)) {
        GLint rid = 0, acc = 0;
        (void)agl.aglDescribeRenderer(cur, AGL_RENDERER_ID, &rid);
        (void)agl.aglDescribeRenderer(cur, AGL_ACCELERATED, &acc);
        tb_log_line(log, "INFO AGL_RENDERER id=0x%08lx accelerated=%ld",
                    (unsigned long)rid, (long)acc);
        if (acc && !has_hw) {
            has_hw = true;
            hw_id = rid;
        } else if (!acc && !has_sw) {
            has_sw = true;
            sw_id = rid;
        }
    }
    agl.aglDestroyRendererInfo(rinfo);

    if (!has_hw || !has_sw) {
        tb_log_line(log, "FAIL AGL_CAPS missing hw(%u) or sw(%u) renderer",
                    has_hw ? 1u : 0u, has_sw ? 1u : 0u);
        ++(*failed);
        agl_unload_api(&agl);
        return false;
    }

    {
        GLint hw_attr[] = {
            AGL_RGBA, AGL_DOUBLEBUFFER, AGL_DEPTH_SIZE, 16,
            AGL_ACCELERATED, AGL_NO_RECOVERY, AGL_RENDERER_ID, hw_id, AGL_NONE
        };
        GLint sw_attr[] = {
            AGL_RGBA, AGL_DOUBLEBUFFER, AGL_DEPTH_SIZE, 16,
            AGL_RENDERER_ID, sw_id, AGL_NONE
        };
        hw_pf = agl.aglChoosePixelFormat(&gdev, 1, hw_attr);
        sw_pf = agl.aglChoosePixelFormat(&gdev, 1, sw_attr);
    }
    if (hw_pf == NULL || sw_pf == NULL) {
        tb_log_line(log, "FAIL AGL_PF hw=%p sw=%p", (void *)hw_pf, (void *)sw_pf);
        if (hw_pf != NULL) agl.aglDestroyPixelFormat(hw_pf);
        if (sw_pf != NULL) agl.aglDestroyPixelFormat(sw_pf);
        ++(*failed);
        agl_unload_api(&agl);
        return false;
    }

    hw_ctx = agl.aglCreateContext(hw_pf, NULL);
    sw_ctx = agl.aglCreateContext(sw_pf, NULL);
    agl.aglDestroyPixelFormat(hw_pf);
    agl.aglDestroyPixelFormat(sw_pf);
    if (hw_ctx == NULL || sw_ctx == NULL ||
        !agl.aglSetDrawable(hw_ctx, (AGLDrawable)win) ||
        !agl.aglSetDrawable(sw_ctx, (AGLDrawable)win)) {
        tb_log_line(log, "FAIL AGL_CTX hw=%p sw=%p", (void *)hw_ctx, (void *)sw_ctx);
        if (hw_ctx != NULL) agl.aglDestroyContext(hw_ctx);
        if (sw_ctx != NULL) agl.aglDestroyContext(sw_ctx);
        ++(*failed);
        agl_unload_api(&agl);
        return false;
    }

    for (si = 0u; si < 9u; ++si) {
        long pos = 0;
        WitnessCompareResult cmp_hw_kat, cmp_sw_kat, cmp_hw_sw;
        Boolean ok;
        char detail[256];

        if (!tb_journal_begin(log, kGlTags[si], &pos)) {
            ++(*failed);
            continue;
        }

        /* Render HW and readPixels BEFORE aglSwapBuffers. */
        (void)agl.aglSetCurrentContext(hw_ctx);
        gl_render_scene(&agl, si, true);
        agl.glPixelStorei(GL_PACK_ALIGNMENT, 1);
        agl.glReadBuffer(GL_BACK);
        agl.glReadPixels(0, 0, kWinW, kWinH, GL_RGBA, GL_UNSIGNED_BYTE, g_gl_raw);
        gl_flip_readpixels(g_gl_raw, g_buf_hw);
        agl.aglSwapBuffers(hw_ctx);

        /* Render SW and readPixels BEFORE aglSwapBuffers. */
        (void)agl.aglSetCurrentContext(sw_ctx);
        gl_render_scene(&agl, si, false);
        agl.glPixelStorei(GL_PACK_ALIGNMENT, 1);
        agl.glReadBuffer(GL_BACK);
        agl.glReadPixels(0, 0, kWinW, kWinH, GL_RGBA, GL_UNSIGNED_BYTE, g_gl_raw);
        gl_flip_readpixels(g_gl_raw, g_buf_sw);
        agl.aglSwapBuffers(sw_ctx);

        (void)agl.aglSetCurrentContext(NULL);

        cmp_hw_kat = compare_rgba_witness(g_buf_hw, g_buf_kat, 12u, 4.0, true);
        cmp_sw_kat = compare_rgba_witness(g_buf_sw, g_buf_kat, 12u, 4.0, true);
        cmp_hw_sw = compare_rgba_witness(g_buf_hw, g_buf_sw, 12u, 4.0, true);
        ok = cmp_hw_kat.passed && cmp_sw_kat.passed && cmp_hw_sw.passed;

        snprintf(detail, sizeof detail,
                 "%s hw_kat=%lu/%lu sw_kat=%lu/%lu hw_sw=%lu/%lu blk=(%lu,%lu):%lu p0=(%lu,%lu):%u,%u,%u/%u,%u,%u",
                 kGlTags[si],
                 (unsigned long)cmp_hw_kat.bad_pixels, (unsigned long)cmp_hw_kat.max_diff,
                 (unsigned long)cmp_sw_kat.bad_pixels, (unsigned long)cmp_sw_kat.max_diff,
                 (unsigned long)cmp_hw_sw.bad_pixels, (unsigned long)cmp_hw_sw.max_diff,
                 (unsigned long)cmp_hw_sw.worst_block_x,
                 (unsigned long)cmp_hw_sw.worst_block_y,
                 (unsigned long)cmp_hw_sw.worst_block_bad,
                 (unsigned long)cmp_hw_kat.first_bad_x,
                 (unsigned long)cmp_hw_kat.first_bad_y,
                 (unsigned)cmp_hw_kat.first_got[0], (unsigned)cmp_hw_kat.first_got[1], (unsigned)cmp_hw_kat.first_got[2],
                 (unsigned)cmp_hw_kat.first_ref[0], (unsigned)cmp_hw_kat.first_ref[1], (unsigned)cmp_hw_kat.first_ref[2]);
        (void)tb_journal_commit(log, pos, ok ? "PASS" : "FAIL", detail);
        if (ok) ++(*passed);
        else ++(*failed);
    }

    (void)agl.aglSetCurrentContext(NULL);
    agl.aglDestroyContext(hw_ctx);
    agl.aglDestroyContext(sw_ctx);
    agl_unload_api(&agl);
    return true;
}

int main(void)
{
    TbLog log;
    char nonce[64];
    Rect win_rect;
    WindowPtr win = NULL;
    unsigned passed = 0u;
    unsigned failed = 0u;
    unsigned rc = 0u;

    gt_init_toolbox();
    memset(nonce, 0, sizeof nonce);
    (void)tb_query_nonce(nonce, sizeof nonce);

    tb_log_open(&log, "rave_gl_witness.txt", 1);
    tb_log_line(&log, "INFO START RaveGlWitness win=%ux%u", (unsigned)kWinW, (unsigned)kWinH);

    SetRect(&win_rect, kWinLeft, kWinTop, kWinLeft + kWinW, kWinTop + kWinH);
    win = NewCWindow(NULL, &win_rect, "\pRaveGlWitness", true, 0,
                     (WindowPtr)-1L, false, 0);
    if (win == NULL) {
        tb_log_line(&log, "FAIL WINDOW NewCWindow failed");
        tb_log_close(&log);
        (void)tb_report_auto(2u);
        return 2;
    }

    if (!run_negative_control(&log)) {
        ++failed;
    } else {
        ++passed;
    }

    (void)run_rave_suite(&log, win, &passed, &failed);
    (void)run_gl_suite(&log, win, &passed, &failed);

    tb_log_line(&log, "INFO SUMMARY passed=%u failed=%u", passed, failed);
    tb_log_close(&log);
    DisposeWindow(win);

    rc = (failed == 0u && passed > 0u) ? 0u : 1u;
    (void)tb_report_auto(rc);
    return (int)rc;
}
