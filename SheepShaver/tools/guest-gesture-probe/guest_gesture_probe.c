/*
 * GuestGestureProbe - Clean-room Mac OS 9 TrackTest-style interactive input
 * fixture for repeatable gesture measurement (#228, #205).
 *
 * Uses ONLY public Classic Mac OS Toolbox headers (Multiverse.h) and libc.
 * Zero SheepStation testbench traps/opcodes, zero AppleBridge, zero Guest Agent,
 * zero inline assembly, zero emulator low-memory signatures.
 *
 * Concept inspired by Pit Forster's AppleBridge virtual mouse / TrackTest
 * experiments:
 *   https://td5.390er.de/applebridge/virtual-mouse-power-mac-g4-illustrator-8/
 */

#include <Multiverse.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Menu IDs ---- */
enum {
    kMenuApple   = 128,
    kMenuFile    = 129,
    kMenuGesture = 130
};

enum {
    kFileClear = 1,
    kFileArmStall = 2,
    kFileReset = 3,
    kFileQuit = 4
};

/* ---- Window & Widget Geometry (fits both 640x480 and 800x600 screens) ---- */
enum {
    kWinLeft   = 20,
    kWinTop    = 44,
    kWinWidth  = 600,
    kWinHeight = 400,

    /* Drawing pad in window-local coordinates (global: 30..490 x 54..374). */
    kPadLeft   = 10,
    kPadTop    = 10,
    kPadW      = 460,
    kPadH      = 320,

    /* Scrollbar in window-local coordinates (global: 502..518 x 54..374). */
    kScrollLeft   = 482,
    kScrollTop    = 10,
    kScrollRight  = 498,
    kScrollBottom = 330,

    /* Draggable object panel (local: 508..590 x 10..240; global: 528..610 x 54..284). */
    kPanelLeft   = 508,
    kPanelTop    = 10,
    kPanelRight  = 590,
    kPanelBottom = 240,
    kObjInitX    = 528,
    kObjInitY    = 30,
    kObjSize     = 40,

    /* Manual pointer click ping box (local: 508..590 x 260..310; global: 528..610 x 304..354). */
    kPingLeft   = 508,
    kPingTop    = 260,
    kPingRight  = 590,
    kPingBottom = 310,

    /* Stalled-polling duration in guest 60 Hz ticks (3 seconds). */
    kStallDurationTicks = 180
};

/* Five canonical TrackTest global corners from #228. */
static const int kCanonicalX[5] = { 150, 225, 300, 375, 450 };
static const int kCanonicalY[5] = { 210, 275, 200, 275, 210 };

/* ---- Minimal standalone RFC 6234 SHA-256 ---- */
typedef struct {
    uint32_t state[8];
    uint64_t bitlen;
    uint8_t data[64];
    size_t datalen;
} Sha256Ctx;

static const uint32_t kSha256K[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
    0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
    0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
    0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
    0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
    0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
    0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

static uint32_t sha_rotr(uint32_t x, uint32_t n) {
    return (x >> n) | (x << (32u - n));
}

static void sha256_transform(Sha256Ctx *ctx, const uint8_t block[64]) {
    uint32_t w[64];
    for (int i = 0; i < 16; ++i) {
        w[i] = ((uint32_t)block[i * 4] << 24) |
               ((uint32_t)block[i * 4 + 1] << 16) |
               ((uint32_t)block[i * 4 + 2] << 8) |
               ((uint32_t)block[i * 4 + 3]);
    }
    for (int i = 16; i < 64; ++i) {
        uint32_t s0 = sha_rotr(w[i - 15], 7) ^ sha_rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = sha_rotr(w[i - 2], 17) ^ sha_rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = ctx->state[0], b = ctx->state[1], c = ctx->state[2], d = ctx->state[3];
    uint32_t e = ctx->state[4], f = ctx->state[5], g = ctx->state[6], h = ctx->state[7];
    for (int i = 0; i < 64; ++i) {
        uint32_t s1 = sha_rotr(e, 6) ^ sha_rotr(e, 11) ^ sha_rotr(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + s1 + ch + kSha256K[i] + w[i];
        uint32_t s0 = sha_rotr(a, 2) ^ sha_rotr(a, 13) ^ sha_rotr(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = s0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    ctx->state[0] += a; ctx->state[1] += b; ctx->state[2] += c; ctx->state[3] += d;
    ctx->state[4] += e; ctx->state[5] += f; ctx->state[6] += g; ctx->state[7] += h;
}

static void sha256_init(Sha256Ctx *ctx) {
    ctx->datalen = 0;
    ctx->bitlen = 0;
    ctx->state[0] = 0x6a09e667u; ctx->state[1] = 0xbb67ae85u;
    ctx->state[2] = 0x3c6ef372u; ctx->state[3] = 0xa54ff53au;
    ctx->state[4] = 0x510e527fu; ctx->state[5] = 0x9b05688cu;
    ctx->state[6] = 0x1f83d9abu; ctx->state[7] = 0x5be0cd19u;
}

static void sha256_update(Sha256Ctx *ctx, const uint8_t *data, size_t len) {
    for (size_t i = 0; i < len; ++i) {
        ctx->data[ctx->datalen++] = data[i];
        if (ctx->datalen == 64) {
            sha256_transform(ctx, ctx->data);
            ctx->bitlen += 512;
            ctx->datalen = 0;
        }
    }
}

static void sha256_final_hex(Sha256Ctx *ctx, char out_hex[65]) {
    size_t i = ctx->datalen;
    uint64_t total_bits = ctx->bitlen + (uint64_t)ctx->datalen * 8u;
    ctx->data[i++] = 0x80u;
    if (i > 56) {
        while (i < 64) ctx->data[i++] = 0;
        sha256_transform(ctx, ctx->data);
        i = 0;
    }
    while (i < 56) ctx->data[i++] = 0;
    for (int j = 7; j >= 0; --j) {
        ctx->data[56 + (7 - j)] = (uint8_t)((total_bits >> (j * 8)) & 0xffu);
    }
    sha256_transform(ctx, ctx->data);
    static const char kHex[] = "0123456789abcdef";
    for (int j = 0; j < 8; ++j) {
        uint32_t v = ctx->state[j];
        out_hex[j * 8 + 0] = kHex[(v >> 28) & 0xfu];
        out_hex[j * 8 + 1] = kHex[(v >> 24) & 0xfu];
        out_hex[j * 8 + 2] = kHex[(v >> 20) & 0xfu];
        out_hex[j * 8 + 3] = kHex[(v >> 16) & 0xfu];
        out_hex[j * 8 + 4] = kHex[(v >> 12) & 0xfu];
        out_hex[j * 8 + 5] = kHex[(v >> 8) & 0xfu];
        out_hex[j * 8 + 6] = kHex[(v >> 4) & 0xfu];
        out_hex[j * 8 + 7] = kHex[v & 0xfu];
    }
    out_hex[64] = '\0';
}

/* ---- Global application state ---- */
static WindowPtr g_win = NULL;
static ControlHandle g_scroll = NULL;
static uint8_t *g_pad_bits = NULL; /* kPadW * kPadH bytes: 0=white, 1=drawn */
static uint8_t *g_ref_bits = NULL; /* known-good canonical 5-point reference bitmap */
static char g_ref_sha256[65] = "";
static unsigned long g_ref_px = 0;
static short g_journal_vref = 0;
static short g_journal_ref = 0;

static int g_obj_x = kObjInitX;
static int g_obj_y = kObjInitY;
static bool g_stall_armed = false;
static bool g_quit = false;

static unsigned long g_seq_stroke = 0;
static unsigned long g_seq_menu = 0;
static unsigned long g_seq_scroll = 0;
static unsigned long g_seq_windrag = 0;
static unsigned long g_seq_objdrag = 0;
static unsigned long g_seq_click = 0;
static unsigned long g_seq_stall = 0;

/* ---- Journal file I/O (TestOut:gesture_probe.txt or beside app) ---- */
static bool find_testout_vref(short *out_vref) {
    HVolumeParam vp;
    Str255 name;
    for (short idx = 1; idx <= 64; ++idx) {
        memset(&vp, 0, sizeof(vp));
        memset(name, 0, sizeof(name));
        vp.ioNamePtr = name;
        vp.ioVolIndex = idx;
        if (PBHGetVInfoSync((HParmBlkPtr)&vp) != noErr) {
            break;
        }
        if (name[0] == 7 && memcmp(name + 1, "TestOut", 7) == 0) {
            *out_vref = vp.ioVRefNum;
            return true;
        }
    }
    return false;
}

static void open_journal(void) {
    FSSpec spec;
    short vref = 0;
    long dir_id = 2L; /* fsRtDirID */
    if (!find_testout_vref(&vref)) {
        ProcessSerialNumber psn = { 0, kCurrentProcess };
        ProcessInfoRec pir;
        FSSpec app_spec;
        memset(&pir, 0, sizeof(pir));
        pir.processInfoLength = sizeof(pir);
        pir.processAppSpec = &app_spec;
        if (GetProcessInformation(&psn, &pir) == noErr) {
            vref = app_spec.vRefNum;
            dir_id = app_spec.parID;
        }
    }
    Str63 fname;
    const char *cname = "gesture_probe.txt";
    size_t nlen = strlen(cname);
    fname[0] = (unsigned char)nlen;
    memcpy(fname + 1, cname, nlen);
    if (FSMakeFSSpec(vref, dir_id, fname, &spec) == fnfErr) {
        FSpCreate(&spec, 'ttxt', 'TEXT', smSystemScript);
    }
    short ref = 0;
    if (FSpOpenDF(&spec, fsRdWrPerm, &ref) == noErr) {
        SetEOF(ref, 0);
        SetFPos(ref, fsFromStart, 0);
        g_journal_vref = spec.vRefNum;
        g_journal_ref = ref;
    }
}

static void journal_printf(const char *fmt, ...) {
    if (g_journal_ref == 0) return;
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    long count = (long)((size_t)n < sizeof(buf) ? (size_t)n : (sizeof(buf) - 1));
    FSWrite(g_journal_ref, &count, buf);
    FlushVol(NULL, g_journal_vref);
}

static void close_journal(void) {
    if (g_journal_ref != 0) {
        FSClose(g_journal_ref);
        FlushVol(NULL, g_journal_vref);
        g_journal_ref = 0;
    }
}

/* ---- Environment provenance helpers ---- */
static void compute_self_sha256(char out_hex[65]) {
    ProcessSerialNumber psn = { 0, kCurrentProcess };
    ProcessInfoRec pir;
    FSSpec app_spec;
    memset(&pir, 0, sizeof(pir));
    pir.processInfoLength = sizeof(pir);
    pir.processAppSpec = &app_spec;
    strcpy(out_hex, "unreadable");
    if (GetProcessInformation(&psn, &pir) != noErr) return;
    short ref = 0;
    if (FSpOpenDF(&app_spec, fsRdPerm, &ref) != noErr) return;
    Sha256Ctx ctx;
    sha256_init(&ctx);
    uint8_t chunk[4096];
    for (;;) {
        long n = (long)sizeof(chunk);
        OSErr err = FSRead(ref, &n, chunk);
        if (n > 0) sha256_update(&ctx, chunk, (size_t)n);
        if (err == eofErr || n <= 0) break;
        if (err != noErr) {
            FSClose(ref);
            return;
        }
    }
    FSClose(ref);
    sha256_final_hex(&ctx, out_hex);
}

static bool pstr_contains_ci(const unsigned char *pstr, const char *needle) {
    size_t plen = pstr[0];
    size_t nlen = strlen(needle);
    if (nlen == 0 || plen < nlen) return false;
    for (size_t i = 0; i + nlen <= plen; ++i) {
        bool match = true;
        for (size_t j = 0; j < nlen; ++j) {
            unsigned char a = pstr[1 + i + j];
            unsigned char b = (unsigned char)needle[j];
            if (a >= 'A' && a <= 'Z') a = (unsigned char)(a - 'A' + 'a');
            if (b >= 'A' && b <= 'Z') b = (unsigned char)(b - 'A' + 'a');
            if (a != b) { match = false; break; }
        }
        if (match) return true;
    }
    return false;
}

static void inspect_extensions(int *direct_pointer_ext, int *applebridge_ext,
                               int *guest_agent_ext, int *ext_count) {
    *direct_pointer_ext = 0;
    *applebridge_ext = 0;
    *guest_agent_ext = 0;
    *ext_count = 0;
    short vref = 0;
    long dir_id = 0;
    if (FindFolder(-32768, kExtensionFolderType, false,
                   &vref, &dir_id) != noErr) {
        return;
    }
    CInfoPBRec pb;
    Str255 name;
    for (short idx = 1; idx <= 2048; ++idx) {
        memset(&pb, 0, sizeof(pb));
        memset(name, 0, sizeof(name));
        pb.hFileInfo.ioNamePtr = name;
        pb.hFileInfo.ioVRefNum = vref;
        pb.hFileInfo.ioFDirIndex = idx;
        pb.hFileInfo.ioDirID = dir_id;
        if (PBGetCatInfoSync(&pb) != noErr) break;
        (*ext_count)++;
        if (pstr_contains_ci(name, "SheepStation Pointer")) *direct_pointer_ext = 1;
        if (pstr_contains_ci(name, "AppleBridge")) *applebridge_ext = 1;
        if (pstr_contains_ci(name, "SheepStation Agent")) *guest_agent_ext = 1;
    }
}

/* ---- Pad pixel plotting & geometry scoring ---- */
static void pad_clear(void) {
    if (g_pad_bits) {
        memset(g_pad_bits, 0, (size_t)kPadW * (size_t)kPadH);
    }
}

static void buf_plot(uint8_t *buf, int px, int py) {
    if (!buf) return;
    if (px < 0 || px >= kPadW || py < 0 || py >= kPadH) return;
    buf[(size_t)py * (size_t)kPadW + (size_t)px] = 1u;
}

static void buf_line(uint8_t *buf, int x0, int y0, int x1, int y1) {
    int dx = abs(x1 - x0);
    int sx = (x0 < x1) ? 1 : -1;
    int dy = -abs(y1 - y0);
    int sy = (y0 < y1) ? 1 : -1;
    int err = dx + dy;
    for (;;) {
        buf_plot(buf, x0, y0);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

static void pad_plot(int px, int py) {
    buf_plot(g_pad_bits, px, py);
}

static void pad_line(int x0, int y0, int x1, int y1) {
    buf_line(g_pad_bits, x0, y0, x1, y1);
}

static void build_reference_pad(void) {
    if (!g_ref_bits) return;
    memset(g_ref_bits, 0, (size_t)kPadW * (size_t)kPadH);
    const int pad_gx = kWinLeft + kPadLeft;
    const int pad_gy = kWinTop + kPadTop;
    for (int s = 0; s < 4; ++s) {
        buf_line(g_ref_bits,
                 kCanonicalX[s] - pad_gx, kCanonicalY[s] - pad_gy,
                 kCanonicalX[s + 1] - pad_gx, kCanonicalY[s + 1] - pad_gy);
    }
    Sha256Ctx sha;
    sha256_init(&sha);
    sha256_update(&sha, g_ref_bits, (size_t)kPadW * (size_t)kPadH);
    sha256_final_hex(&sha, g_ref_sha256);
    g_ref_px = 0;
    for (size_t i = 0; i < (size_t)kPadW * (size_t)kPadH; ++i) {
        if (g_ref_bits[i]) g_ref_px++;
    }
}

static bool has_lit_within(const uint8_t *buf, int cx, int cy, int rad) {
    int y0 = cy - rad; if (y0 < 0) y0 = 0;
    int y1 = cy + rad; if (y1 >= kPadH) y1 = kPadH - 1;
    int x0 = cx - rad; if (x0 < 0) x0 = 0;
    int x1 = cx + rad; if (x1 >= kPadW) x1 = kPadW - 1;
    for (int y = y0; y <= y1; ++y) {
        const uint8_t *row = buf + (size_t)y * (size_t)kPadW;
        for (int x = x0; x <= x1; ++x) {
            if (row[x]) return true;
        }
    }
    return false;
}

static int chebyshev_dist(int x0, int y0, int x1, int y1) {
    int dx = abs(x0 - x1);
    int dy = abs(y0 - y1);
    return dx > dy ? dx : dy;
}

/* Minimum squared distance from point (px,py) to segment (ax,ay)-(bx,by),
 * returned as integer tenths of a pixel (approximate sqrt via integer binary search). */
static int isqrt_u64(uint64_t v) {
    uint64_t lo = 0, hi = 1u << 24;
    if (v == 0) return 0;
    while (lo < hi) {
        uint64_t mid = lo + (hi - lo + 1) / 2;
        if (mid <= v / mid) lo = mid;
        else hi = mid - 1;
    }
    return (int)lo;
}

static int point_to_segment_d10(int px, int py, int ax, int ay, int bx, int by) {
    long long vx = (long long)(bx - ax);
    long long vy = (long long)(by - ay);
    long long wx = (long long)(px - ax);
    long long wy = (long long)(py - ay);
    long long c1 = vx * wx + vy * wy;
    if (c1 <= 0) {
        uint64_t d2 = (uint64_t)(wx * wx + wy * wy);
        return isqrt_u64(d2 * 100u);
    }
    long long c2 = vx * vx + vy * vy;
    if (c2 <= c1) {
        long long dx = (long long)(px - bx);
        long long dy = (long long)(py - by);
        uint64_t d2 = (uint64_t)(dx * dx + dy * dy);
        return isqrt_u64(d2 * 100u);
    }
    /* Perpendicular distance^2 = (vx*wy - vy*wx)^2 / c2 */
    long long cross = vx * wy - vy * wx;
    uint64_t num = (uint64_t)(cross * cross) * 100u;
    uint64_t d2_100 = num / (uint64_t)c2;
    return isqrt_u64(d2_100);
}

static int point_to_canonical_polyline_d10(int gx, int gy) {
    int best = 999999;
    for (int s = 0; s < 4; ++s) {
        int d = point_to_segment_d10(gx, gy,
                                     kCanonicalX[s], kCanonicalY[s],
                                     kCanonicalX[s + 1], kCanonicalY[s + 1]);
        if (d < best) best = d;
    }
    return best;
}

/* ---- Drawing ---- */
static void get_win_global_origin(int *out_x, int *out_y) {
    Point pt = { 0, 0 };
    SetPort(g_win);
    LocalToGlobal(&pt);
    *out_x = pt.h;
    *out_y = pt.v;
}

static void draw_window_contents(void) {
    if (!g_win) return;
    SetPort(g_win);
    Rect bounds = g_win->portRect;
    EraseRect(&bounds);

    /* Pad frame */
    Rect pad_r;
    SetRect(&pad_r, kPadLeft, kPadTop, kPadLeft + kPadW, kPadTop + kPadH);
    FrameRect(&pad_r);

    /* Draw subtle crosshairs for the 5 canonical targets (screen-only; not in g_pad_bits). */
    int ox = 0, oy = 0;
    get_win_global_origin(&ox, &oy);
    for (int i = 0; i < 5; ++i) {
        int lx = kCanonicalX[i] - ox;
        int ly = kCanonicalY[i] - oy;
        MoveTo((short)(lx - 3), (short)ly);
        LineTo((short)(lx + 3), (short)ly);
        MoveTo((short)lx, (short)(ly - 3));
        LineTo((short)lx, (short)(ly + 3));
    }

    /* Replay drawn stroke pixels onto screen */
    if (g_pad_bits) {
        for (int y = 0; y < kPadH; ++y) {
            const uint8_t *row = g_pad_bits + (size_t)y * (size_t)kPadW;
            int x = 0;
            while (x < kPadW) {
                while (x < kPadW && !row[x]) ++x;
                if (x >= kPadW) break;
                int run_start = x;
                while (x < kPadW && row[x]) ++x;
                MoveTo((short)(kPadLeft + run_start), (short)(kPadTop + y));
                LineTo((short)(kPadLeft + x - 1), (short)(kPadTop + y));
            }
        }
    }

    /* Object drag panel */
    Rect panel_r;
    SetRect(&panel_r, kPanelLeft, kPanelTop, kPanelRight, kPanelBottom);
    FrameRect(&panel_r);
    Rect obj_r;
    SetRect(&obj_r, (short)g_obj_x, (short)g_obj_y,
            (short)(g_obj_x + kObjSize), (short)(g_obj_y + kObjSize));
    PaintRect(&obj_r);

    /* Ping click box */
    Rect ping_r;
    SetRect(&ping_r, kPingLeft, kPingTop, kPingRight, kPingBottom);
    FrameRect(&ping_r);
    MoveTo((short)(kPingLeft + 16), (short)(kPingTop + 30));
    DrawString("\pPING");

    /* Status line */
    char status[128];
    snprintf(status, sizeof(status),
             "S=%lu M=%lu SC=%lu W=%lu O=%lu C=%lu STALL=%d",
             g_seq_stroke, g_seq_menu, g_seq_scroll, g_seq_windrag,
             g_seq_objdrag, g_seq_click, g_stall_armed ? 1 : 0);
    Str255 pstat;
    size_t slen = strlen(status);
    if (slen > 250) slen = 250;
    pstat[0] = (unsigned char)slen;
    memcpy(pstat + 1, status, slen);
    MoveTo(10, 365);
    DrawString(pstat);

    DrawControls(g_win);
}

/* ---- Interaction handlers ---- */
static void handle_pad_stroke(Point local_start, Point global_start) {
    if (g_stall_armed) {
        g_stall_armed = false;
        g_seq_stall++;
        unsigned long t0 = TickCount();
        int btn0 = Button() ? 1 : 0;
        journal_printf("STALL_BEGIN seq=%lu x=%d y=%d start_ticks=%lu btn=%d duration_ticks=%d\n",
                       g_seq_stall, (int)global_start.h, (int)global_start.v,
                       t0, btn0, kStallDurationTicks);
        /* Deliberately stop polling StillDown/Button/WaitNextEvent for kStallDurationTicks. */
        while ((TickCount() - t0) < (unsigned long)kStallDurationTicks) {
            /* busy wait on guest TickCount */
        }
        Point end_local;
        SetPort(g_win);
        GetMouse(&end_local);
        Point end_global = end_local;
        LocalToGlobal(&end_global);
        unsigned long dt = TickCount() - t0;
        int btn_end = Button() ? 1 : 0;
        journal_printf("STALL_END seq=%lu end_x=%d end_y=%d elapsed_ticks=%lu final_btn=%d\n",
                       g_seq_stall, (int)end_global.h, (int)end_global.v, dt, btn_end);
        draw_window_contents();
        return;
    }

    g_seq_stroke++;
    pad_clear();

    int ox = 0, oy = 0;
    get_win_global_origin(&ox, &oy);

    unsigned long t0 = TickCount();
    int prev_px = local_start.h - kPadLeft;
    int prev_py = local_start.v - kPadTop;
    pad_plot(prev_px, prev_py);

    int ordered_tol3 = 0;
    int ordered_tol1 = 0;
    int corner_min[5] = { 9999, 9999, 9999, 9999, 9999 };
    unsigned long samples = 1;

    int cur_gx = ox + local_start.h;
    int cur_gy = oy + local_start.v;
    for (int i = 0; i < 5; ++i) {
        int d = chebyshev_dist(cur_gx, cur_gy, kCanonicalX[i], kCanonicalY[i]);
        if (d < corner_min[i]) corner_min[i] = d;
    }
    if (ordered_tol3 < 5 && chebyshev_dist(cur_gx, cur_gy, kCanonicalX[ordered_tol3], kCanonicalY[ordered_tol3]) <= 3)
        ordered_tol3++;
    if (ordered_tol1 < 5 && chebyshev_dist(cur_gx, cur_gy, kCanonicalX[ordered_tol1], kCanonicalY[ordered_tol1]) <= 1)
        ordered_tol1++;

    SetPort(g_win);
    Point cur_local = local_start;
    while (StillDown()) {
        GetMouse(&cur_local);
        int px = cur_local.h - kPadLeft;
        int py = cur_local.v - kPadTop;
        if (px != prev_px || py != prev_py) {
            pad_line(prev_px, prev_py, px, py);
            MoveTo((short)(kPadLeft + prev_px), (short)(kPadTop + prev_py));
            LineTo((short)(kPadLeft + px), (short)(kPadTop + py));
            prev_px = px;
            prev_py = py;
            samples++;

            cur_gx = ox + cur_local.h;
            cur_gy = oy + cur_local.v;
            for (int i = 0; i < 5; ++i) {
                int d = chebyshev_dist(cur_gx, cur_gy, kCanonicalX[i], kCanonicalY[i]);
                if (d < corner_min[i]) corner_min[i] = d;
            }
            if (ordered_tol3 < 5 &&
                chebyshev_dist(cur_gx, cur_gy, kCanonicalX[ordered_tol3], kCanonicalY[ordered_tol3]) <= 3) {
                ordered_tol3++;
            }
            if (ordered_tol1 < 5 &&
                chebyshev_dist(cur_gx, cur_gy, kCanonicalX[ordered_tol1], kCanonicalY[ordered_tol1]) <= 1) {
                ordered_tol1++;
            }
        }
    }

    Point end_local;
    GetMouse(&end_local);
    Point end_global = end_local;
    LocalToGlobal(&end_global);
    unsigned long elapsed_ticks = TickCount() - t0;
    int final_btn = Button() ? 1 : 0;

    /* Compute exact pad bitmap SHA-256, pixel count, bounding box, and max polyline deviation. */
    Sha256Ctx sha;
    sha256_init(&sha);
    sha256_update(&sha, g_pad_bits, (size_t)kPadW * (size_t)kPadH);
    char digest[65];
    sha256_final_hex(&sha, digest);

    unsigned long px_count = 0;
    unsigned long symdiff = 0;
    unsigned long out1 = 0;
    unsigned long out2 = 0;
    int min_x = 9999, min_y = 9999, max_x = -1, max_y = -1;
    int max_dev_d10 = 0;
    for (int y = 0; y < kPadH; ++y) {
        const uint8_t *row = g_pad_bits + (size_t)y * (size_t)kPadW;
        const uint8_t *rrow = g_ref_bits ? (g_ref_bits + (size_t)y * (size_t)kPadW) : NULL;
        for (int x = 0; x < kPadW; ++x) {
            const uint8_t dbit = row[x];
            const uint8_t rbit = rrow ? rrow[x] : 0u;
            if (dbit != rbit) symdiff++;
            if (dbit) {
                px_count++;
                int gx = ox + kPadLeft + x;
                int gy = oy + kPadTop + y;
                if (gx < min_x) min_x = gx;
                if (gy < min_y) min_y = gy;
                if (gx > max_x) max_x = gx;
                if (gy > max_y) max_y = gy;
                int d10 = point_to_canonical_polyline_d10(gx, gy);
                if (d10 > max_dev_d10) max_dev_d10 = d10;
                if (g_ref_bits && !has_lit_within(g_ref_bits, x, y, 1)) out1++;
                if (g_ref_bits && !has_lit_within(g_ref_bits, x, y, 2)) out2++;
            }
            if (rbit) {
                if (!has_lit_within(g_pad_bits, x, y, 1)) out1++;
                if (!has_lit_within(g_pad_bits, x, y, 2)) out2++;
            }
        }
    }
    const int ref_match = (strcmp(digest, g_ref_sha256) == 0) ? 1 : 0;

    journal_printf(
        "STROKE seq=%lu sha256=%s ref_match=%d symdiff=%lu out1=%lu out2=%lu "
        "px=%lu samples=%lu "
        "start_x=%d start_y=%d end_x=%d end_y=%d "
        "c0=%d c1=%d c2=%d c3=%d c4=%d "
        "ordered3=%d ordered1=%d max_dev_d10=%d "
        "bbox=%d,%d,%d,%d ticks=%lu final_btn=%d\n",
        g_seq_stroke, digest, ref_match, symdiff, out1, out2,
        px_count, samples,
        (int)global_start.h, (int)global_start.v,
        (int)end_global.h, (int)end_global.v,
        corner_min[0], corner_min[1], corner_min[2], corner_min[3], corner_min[4],
        ordered_tol3, ordered_tol1, max_dev_d10,
        min_x, min_y, max_x, max_y, elapsed_ticks, final_btn);

    draw_window_contents();
}

static void handle_menu_choice(long choice, unsigned long elapsed_ticks) {
    short menu_id = (short)(((unsigned long)choice >> 16) & 0xffffu);
    short item_id = (short)((unsigned long)choice & 0xffffu);
    int final_btn = Button() ? 1 : 0;
    HiliteMenu(0);
    if (menu_id == 0) return;

    g_seq_menu++;
    journal_printf("MENU seq=%lu menu=%d item=%d ticks=%lu final_btn=%d\n",
                   g_seq_menu, (int)menu_id, (int)item_id, elapsed_ticks, final_btn);

    if (menu_id == kMenuFile) {
        if (item_id == kFileClear) {
            pad_clear();
            draw_window_contents();
        } else if (item_id == kFileArmStall) {
            g_stall_armed = true;
            journal_printf("STALL_ARMED seq=%lu duration_ticks=%d\n",
                           g_seq_stall + 1, kStallDurationTicks);
            draw_window_contents();
        } else if (item_id == kFileReset) {
            pad_clear();
            MoveWindow(g_win, kWinLeft, kWinTop, true);
            SetControlValue(g_scroll, 0);
            g_obj_x = kObjInitX;
            g_obj_y = kObjInitY;
            g_stall_armed = false;
            draw_window_contents();
        } else if (item_id == kFileQuit) {
            g_quit = true;
        }
    }
}

static void handle_scrollbar(ControlHandle ctrl, short part, Point local_start, Point global_start) {
    g_seq_scroll++;
    short before_val = GetControlValue(ctrl);
    unsigned long t0 = TickCount();
    short tracked = TrackControl(ctrl, local_start, NULL);
    short after_val = GetControlValue(ctrl);
    if (tracked != 0 && part != inThumb) {
        short delta = 0;
        if (part == inUpButton) delta = -5;
        else if (part == inDownButton) delta = 5;
        else if (part == inPageUp) delta = -20;
        else if (part == inPageDown) delta = 20;
        if (delta != 0) {
            short nv = (short)(before_val + delta);
            if (nv < 0) nv = 0;
            if (nv > 100) nv = 100;
            SetControlValue(ctrl, nv);
            after_val = nv;
        }
    }
    Point end_local;
    SetPort(g_win);
    GetMouse(&end_local);
    Point end_global = end_local;
    LocalToGlobal(&end_global);
    unsigned long dt = TickCount() - t0;
    int final_btn = Button() ? 1 : 0;
    journal_printf(
        "SCROLL seq=%lu part=%d tracked=%d before=%d after=%d "
        "start_x=%d start_y=%d end_x=%d end_y=%d ticks=%lu final_btn=%d\n",
        g_seq_scroll, (int)part, (int)tracked, (int)before_val, (int)after_val,
        (int)global_start.h, (int)global_start.v,
        (int)end_global.h, (int)end_global.v, dt, final_btn);
    draw_window_contents();
}

static void handle_obj_drag(Point local_start) {
    g_seq_objdrag++;
    int before_x = g_obj_x;
    int before_y = g_obj_y;
    int off_x = local_start.h - g_obj_x;
    int off_y = local_start.v - g_obj_y;
    unsigned long t0 = TickCount();
    SetPort(g_win);
    Point cur = local_start;
    while (StillDown()) {
        GetMouse(&cur);
        int nx = cur.h - off_x;
        int ny = cur.v - off_y;
        if (nx < kPanelLeft + 2) nx = kPanelLeft + 2;
        if (nx > kPanelRight - kObjSize - 2) nx = kPanelRight - kObjSize - 2;
        if (ny < kPanelTop + 2) ny = kPanelTop + 2;
        if (ny > kPanelBottom - kObjSize - 2) ny = kPanelBottom - kObjSize - 2;
        if (nx != g_obj_x || ny != g_obj_y) {
            g_obj_x = nx;
            g_obj_y = ny;
            Rect panel_r;
            SetRect(&panel_r, kPanelLeft + 1, kPanelTop + 1, kPanelRight - 1, kPanelBottom - 1);
            EraseRect(&panel_r);
            Rect obj_r;
            SetRect(&obj_r, (short)g_obj_x, (short)g_obj_y,
                    (short)(g_obj_x + kObjSize), (short)(g_obj_y + kObjSize));
            PaintRect(&obj_r);
        }
    }
    unsigned long dt = TickCount() - t0;
    int final_btn = Button() ? 1 : 0;
    journal_printf("OBJDRAG seq=%lu before_x=%d before_y=%d after_x=%d after_y=%d ticks=%lu final_btn=%d\n",
                   g_seq_objdrag, before_x, before_y, g_obj_x, g_obj_y, dt, final_btn);
    draw_window_contents();
}

static void handle_window_drag(Point global_start) {
    g_seq_windrag++;
    int before_x = 0, before_y = 0;
    get_win_global_origin(&before_x, &before_y);
    Rect limit;
    SetRect(&limit, 0, 20, 800, 600);
    unsigned long t0 = TickCount();
    DragWindow(g_win, global_start, &limit);
    unsigned long dt = TickCount() - t0;
    int after_x = 0, after_y = 0;
    get_win_global_origin(&after_x, &after_y);
    int final_btn = Button() ? 1 : 0;
    journal_printf("WINDRAG seq=%lu before_x=%d before_y=%d after_x=%d after_y=%d ticks=%lu final_btn=%d\n",
                   g_seq_windrag, before_x, before_y, after_x, after_y, dt, final_btn);
}

static void setup_menus(void) {
    ClearMenuBar();
    MenuHandle apple_m = NewMenu(kMenuApple, "\p\024");
    AppendMenu(apple_m, "\pAbout Gesture Probe");
    InsertMenu(apple_m, 0);

    MenuHandle file_m = NewMenu(kMenuFile, "\pFile");
    AppendMenu(file_m, "\pClear Pad/K;Arm Stall Mode/S;Reset State/R;Quit/Q");
    InsertMenu(file_m, 0);

    MenuHandle gest_m = NewMenu(kMenuGesture, "\pGesture");
    AppendMenu(gest_m, "\pAction Alpha;Action Beta;Action Gamma;Action Delta");
    InsertMenu(gest_m, 0);

    DrawMenuBar();
}

int main(void) {
    InitGraf(&qd.thePort);
    InitFonts();
    InitWindows();
    InitMenus();
    TEInit();
    InitDialogs(NULL);
    InitCursor();

    g_pad_bits = (uint8_t *)calloc((size_t)kPadW * (size_t)kPadH, 1u);
    g_ref_bits = (uint8_t *)calloc((size_t)kPadW * (size_t)kPadH, 1u);
    if (!g_pad_bits || !g_ref_bits) {
        free(g_pad_bits);
        free(g_ref_bits);
        return 1;
    }
    build_reference_pad();

    open_journal();

    long os_ver = 0, rom_ver = 0, vm_attr = 0;
    Gestalt(gestaltSystemVersion, &os_ver);
    Gestalt(gestaltROMVersion, &rom_ver);
    Gestalt(gestaltVMAttr, &vm_attr);

    int dp_ext = 0, ab_ext = 0, ga_ext = 0, ext_cnt = 0;
    inspect_extensions(&dp_ext, &ab_ext, &ga_ext, &ext_cnt);
    char self_sha[65];
    compute_self_sha256(self_sha);

    journal_printf(
        "INIT probe=GuestGestureProbe sha256=%s os=0x%04lx rom=0x%04lx vm=0x%lx "
        "direct_pointer_ext=%d applebridge_ext=%d guest_agent_ext=%d ext_count=%d "
        "pad_global=%d,%d,%d,%d scroll_global=%d,%d,%d,%d ticks=%lu\n",
        self_sha, os_ver, rom_ver, vm_attr,
        dp_ext, ab_ext, ga_ext, ext_cnt,
        kWinLeft + kPadLeft, kWinTop + kPadTop,
        kWinLeft + kPadLeft + kPadW, kWinTop + kPadTop + kPadH,
        kWinLeft + kScrollLeft, kWinTop + kScrollTop,
        kWinLeft + kScrollRight, kWinTop + kScrollBottom,
        (unsigned long)TickCount());

    setup_menus();

    Rect win_r;
    SetRect(&win_r, kWinLeft, kWinTop, kWinLeft + kWinWidth, kWinTop + kWinHeight);
    g_win = NewCWindow(NULL, &win_r, "\pGesture Probe", true, documentProc,
                       (WindowPtr)-1L, true, 0);
    if (!g_win) {
        close_journal();
        free(g_pad_bits);
        return 1;
    }
    SetPort(g_win);

    Rect scroll_r;
    SetRect(&scroll_r, kScrollLeft, kScrollTop, kScrollRight, kScrollBottom);
    g_scroll = NewControl(g_win, &scroll_r, "\p", true, 0, 0, 100, scrollBarProc, 0);

    /* Probe exact thumb global center via public TestControl (works for both
     * classic and Appearance Manager platinum smart-scrollbars). */
    int thumb_first = -1, thumb_last = -1;
    for (int ly = kScrollTop; ly < kScrollBottom; ++ly) {
        Point probe_pt;
        probe_pt.h = (short)((kScrollLeft + kScrollRight) / 2);
        probe_pt.v = (short)ly;
        if (TestControl(g_scroll, probe_pt) == inThumb) {
            if (thumb_first < 0) thumb_first = ly;
            thumb_last = ly;
        }
    }
    int thumb_gx = kWinLeft + (kScrollLeft + kScrollRight) / 2;
    int thumb_gy = (thumb_first >= 0) ? (kWinTop + (thumb_first + thumb_last) / 2)
                                      : (kWinTop + kScrollTop + 24);
    journal_printf("LAYOUT thumb_global=%d,%d obj_global=%d,%d title_global=%d,%d ping_global=%d,%d\n",
                   thumb_gx, thumb_gy,
                   kWinLeft + kObjInitX + kObjSize / 2, kWinTop + kObjInitY + kObjSize / 2,
                   kWinLeft + 180, kWinTop - 10,
                   kWinLeft + (kPingLeft + kPingRight) / 2, kWinTop + (kPingTop + kPingBottom) / 2);
    journal_printf("REF sha256=%s px=%lu\n", g_ref_sha256, g_ref_px);

    draw_window_contents();

    EventRecord ev;
    while (!g_quit) {
        if (!WaitNextEvent(everyEvent, &ev, 1, NULL)) {
            continue;
        }
        switch (ev.what) {
        case mouseDown: {
            WindowPtr hit_win = NULL;
            short part = FindWindow(ev.where, &hit_win);
            if (part == inMenuBar) {
                unsigned long t0 = TickCount();
                long sel = MenuSelect(ev.where);
                unsigned long dt = TickCount() - t0;
                handle_menu_choice(sel, dt);
            } else if (part == inDrag && hit_win == g_win) {
                handle_window_drag(ev.where);
            } else if (part == inGoAway && hit_win == g_win) {
                if (TrackGoAway(g_win, ev.where)) g_quit = true;
            } else if (part == inContent && hit_win == g_win) {
                if (hit_win != FrontWindow()) {
                    SelectWindow(hit_win);
                }
                SetPort(g_win);
                Point local_pt = ev.where;
                GlobalToLocal(&local_pt);

                ControlHandle hit_ctrl = NULL;
                short cpart = FindControl(local_pt, g_win, &hit_ctrl);
                if (cpart != 0 && hit_ctrl == g_scroll) {
                    handle_scrollbar(hit_ctrl, cpart, local_pt, ev.where);
                } else {
                    Rect pad_r, obj_r, ping_r;
                    SetRect(&pad_r, kPadLeft, kPadTop, kPadLeft + kPadW, kPadTop + kPadH);
                    SetRect(&obj_r, (short)g_obj_x, (short)g_obj_y,
                            (short)(g_obj_x + kObjSize), (short)(g_obj_y + kObjSize));
                    SetRect(&ping_r, kPingLeft, kPingTop, kPingRight, kPingBottom);
                    if (PtInRect(local_pt, &pad_r)) {
                        handle_pad_stroke(local_pt, ev.where);
                    } else if (PtInRect(local_pt, &obj_r)) {
                        handle_obj_drag(local_pt);
                    } else if (PtInRect(local_pt, &ping_r)) {
                        g_seq_click++;
                        journal_printf("CLICK seq=%lu x=%d y=%d ticks=%lu final_btn=%d\n",
                                       g_seq_click, (int)ev.where.h, (int)ev.where.v,
                                       (unsigned long)TickCount(), Button() ? 1 : 0);
                        draw_window_contents();
                    }
                }
            }
            break;
        }
        case keyDown:
        case autoKey: {
            char ch = (char)(ev.message & charCodeMask);
            if (ev.modifiers & cmdKey) {
                unsigned long t0 = TickCount();
                long sel = MenuKey(ch);
                unsigned long dt = TickCount() - t0;
                handle_menu_choice(sel, dt);
            } else if (ch == 'q' || ch == 'Q') {
                g_quit = true;
            } else if (ch == 's' || ch == 'S') {
                g_stall_armed = true;
                journal_printf("STALL_ARMED seq=%lu duration_ticks=%d\n",
                               g_seq_stall + 1, kStallDurationTicks);
                draw_window_contents();
            } else if (ch == 'c' || ch == 'C') {
                pad_clear();
                draw_window_contents();
            } else if (ch == 'r' || ch == 'R') {
                pad_clear();
                MoveWindow(g_win, kWinLeft, kWinTop, true);
                SetControlValue(g_scroll, 0);
                g_obj_x = kObjInitX;
                g_obj_y = kObjInitY;
                g_stall_armed = false;
                draw_window_contents();
            }
            break;
        }
        case updateEvt: {
            WindowPtr uwin = (WindowPtr)ev.message;
            if (uwin == g_win) {
                BeginUpdate(g_win);
                draw_window_contents();
                EndUpdate(g_win);
            }
            break;
        }
        default:
            break;
        }
    }

    journal_printf(
        "EXIT strokes=%lu menus=%lu scrolls=%lu windrags=%lu objdrags=%lu clicks=%lu stalls=%lu final_btn=%d\n",
        g_seq_stroke, g_seq_menu, g_seq_scroll, g_seq_windrag,
        g_seq_objdrag, g_seq_click, g_seq_stall, Button() ? 1 : 0);
    close_journal();
    DisposeWindow(g_win);
    free(g_pad_bits);
    free(g_ref_bits);
    return 0;
}
