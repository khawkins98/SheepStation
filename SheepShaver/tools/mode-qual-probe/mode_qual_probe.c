/*
 * mode_qual_probe.c - Phase 2 Mac OS 9.2.2 Display Mode, PixMap, BAR0, Depth,
 *                     Palette, Gamma, Cursor, and Pointer Hit-Target Probe.
 *
 * Driven interactively over VNC/ADB by SheepShaver/e2e/run_display_mode_matrix.py
 * (or one-shot via TestOut:mode_qual_init.txt = "prepare_disable_ati" /
 * "standard_oneshot").
 *
 * Commands in interactive foreground WaitNextEvent loop:
 *   'r' : resample GetMainDevice() + PixMap + cscGetCurMode, resize/reposition
 *         window to active resolution, draw 4-quadrant + 4-corner-target test
 *         pattern, verify QuickDraw GetCPixel + raw BAR0 bytes at active stride,
 *         commit PASS MODE_SAMPLE, and set title "MQ Ready #<step> <W>x<H>x<D>".
 *   '8' : switch to 8-bit depth via SetDepth, verify 8-bit PixMap/BAR0 +
 *         cscSetEntries/cscGetEntries CLUT round-trip, and resample.
 *   '6' : switch to 16-bit depth via SetDepth, verify direct-mode cscGetEntries
 *         statusErr refusal + 16-bit RGB555 PixMap/BAR0, and resample.
 *   '2' : switch to 32-bit depth via SetDepth, verify 32-bit XRGB8888
 *         PixMap/BAR0, and resample.
 *   'g' : install halved 256-entry GammaTbl via cscSetGamma, verify cscGetGamma
 *         readback, commit PASS GAMMA_HALF, and set title "MQ GammaHalf #<step>".
 *   'l' : restore linear GammaTbl via cscSetGamma(NULL), verify cscGetGamma
 *         readback, commit PASS GAMMA_LINEAR, and set title "MQ GammaLin #<step>".
 *   click : verify mouseDown EventRecord.where and live GetMouse() global coords
 *           inside the 4 relocated corner targets; once all 4 hit (mask=0xf),
 *           set title "MQ Hits #<step> <W>x<H>x<D>".
 *   'q' : restore linear gamma and 32-bit depth if modified, commit SUMMARY,
 *         flush TestOut:mode_qual.txt, and return 0 to Finder.
 */

#include "testbench_io.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* Apple Universal Interfaces 3.4 NameRegistry.h C ABI. */
typedef int32_t NsOSStatus;

typedef struct RegEntryID {
    uint32_t contents[4];
} RegEntryID;

typedef void *RegEntryIter;
typedef uint32_t RegEntryIterationOp;
typedef uint32_t RegPropertyValueSize;

extern NsOSStatus RegistryEntryIDInit(RegEntryID *id);
extern NsOSStatus RegistryEntryIDDispose(RegEntryID *id);
extern NsOSStatus RegistryCStrEntryLookup(const RegEntryID *searchPointID,
                                          const char *pathName,
                                          RegEntryID *foundEntry);
extern NsOSStatus RegistryEntryIterateCreate(RegEntryIter *cookie);
extern NsOSStatus RegistryEntryIterateDispose(RegEntryIter *cookie);
extern NsOSStatus RegistryEntryIterate(RegEntryIter *cookie,
                                       RegEntryIterationOp relationship,
                                       RegEntryID *foundEntry,
                                       Boolean *done);
extern NsOSStatus RegistryPropertyGetSize(const RegEntryID *entryID,
                                          const char *propertyName,
                                          RegPropertyValueSize *propertySize);
extern NsOSStatus RegistryPropertyGet(const RegEntryID *entryID,
                                      const char *propertyName,
                                      void *propertyValue,
                                      RegPropertyValueSize *propertySize);

enum {
    kRegIterContinue = 0x00000001u,
    kCapsMagic = 0x53534443u,
    kCapsVersion1 = 0x00010000u,
    kControlAbiVersion1 = 0x00010000u,
    kBar0BaseExpected = 0x81000000u,
    kBar0ApertureBytes = 0x01000000u, /* 16 MiB */
    kBar1BaseExpected = 0x82000000u,
    kBar1SizeBytes = 0x00001000u,     /* 4 KiB */
    kMaxPixMapRowBytes = 0x3fffu,     /* 14-bit classic QuickDraw rowBytes mask */

    /* Video driver Control / Status selectors (Video.h / video_defs.h) */
    kCscSetEntries = 3,
    kCscSetGamma = 4,
    kCscGetEntries = 3,
    kCscGetGamma = 8,
    kCscGetCurMode = 10,
    kCscGetNextResolution = 17,
    kCscGetVideoParameters = 18,

    kDisplayModeIDFindFirst = 0xFFFFFFFEu,
    kDisplayModeIDNoMore = 0xFFFFFFFDu,
    kAppleMode4K = 0x00000090u, /* 3840x2160 */
    kDepthMode1Bit = 0x80u,
    kDepthMode8Bit = 0x83u,
    kDepthMode16Bit = 0x84u,
    kDepthMode32Bit = 0x85u,

    kWinMarginX = 16,
    kWinTopY = 44,
    kWinBottomMargin = 44,
    kTargetInset = 28,
    kTargetHalf = 18,
    kIdleTimeoutTicks = 36000u /* 10 minutes failsafe for interactive runs */
};

typedef struct TargetBox {
    short local_cx;
    short local_cy;
    short global_cx;
    short global_cy;
} TargetBox;

static TbLog g_log;
static uint8_t *g_sys_scratch = NULL;
static WindowPtr g_win = NULL;
static short g_win_w = 576;
static short g_win_h = 360;
static int g_mode_w = 0;
static int g_mode_h = 0;
static int g_depth = 0;
static int g_stride = 0;
static uint32_t g_base_addr = 0u;
static uint32_t g_mode_id = 0u;
static uint16_t g_depth_mode = 0u;
static short g_refnum = 0;
static TargetBox g_targets[4];
static unsigned g_target_hit_mask = 0u;
static unsigned g_step = 0u;
static unsigned g_hits_verified = 0u;
static unsigned g_errors = 0u;
static Boolean g_gamma_modified = false;

static void wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)((v >> 8) & 0xffu);
    p[1] = (uint8_t)(v & 0xffu);
}

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)((v >> 24) & 0xffu);
    p[1] = (uint8_t)((v >> 16) & 0xffu);
    p[2] = (uint8_t)((v >> 8) & 0xffu);
    p[3] = (uint8_t)(v & 0xffu);
}

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t rd32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) |
           ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) |
           (uint32_t)p[3];
}

static OSErr driver_status(short refnum, short cs_code, void *param_block)
{
    CntrlParam pb;
    memset(&pb, 0, sizeof pb);
    pb.ioCRefNum = refnum;
    pb.csCode = cs_code;
    memcpy(pb.csParam, &param_block, sizeof param_block);
    return PBStatusSync((ParmBlkPtr)&pb);
}

static OSErr driver_control(short refnum, short cs_code, void *param_block)
{
    CntrlParam pb;
    memset(&pb, 0, sizeof pb);
    pb.ioCRefNum = refnum;
    pb.csCode = cs_code;
    memcpy(pb.csParam, &param_block, sizeof param_block);
    return PBControlSync((ParmBlkPtr)&pb);
}

static void set_window_title_cstr(WindowPtr w, const char *s)
{
    Str255 ptitle;
    if (w == NULL || s == NULL) {
        return;
    }
    gt_cstr_to_pstr(s, ptitle);
    SetWTitle(w, ptitle);
}

static Boolean read_init_mode(char *out, size_t cap)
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
        err = FSMakeFSSpec(vref, 2L, "\pinit_cfg.txt", &spec);
    } else {
        err = gt_document_beside_me("\pinit_cfg.txt", &spec);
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

/* --- ATI Extension Parking Helper for Private VM-Off Base Clones --- */

static Boolean is_ati_extension_name(const unsigned char *pstr)
{
    static const char k_gl_ati[] = "OpenGLRendererATI";
    size_t n;

    if (pstr == NULL) {
        return false;
    }
    n = (size_t)pstr[0];
    if (n >= 4u && memcmp(pstr + 1, "ATI ", 4u) == 0) {
        return true;
    }
    if (n == sizeof(k_gl_ati) - 1u &&
        memcmp(pstr + 1, k_gl_ati, sizeof(k_gl_ati) - 1u) == 0) {
        return true;
    }
    return false;
}

static OSErr scan_or_move_ati_extensions(short vref, long src_dir, long dst_dir,
                                         unsigned *out_matches)
{
    short index = 1;
    *out_matches = 0u;

    while (index > 0) {
        Str255 name;
        CInfoPBRec item;
        OSErr err;

        memset(name, 0, sizeof name);
        memset(&item, 0, sizeof item);
        item.hFileInfo.ioVRefNum = vref;
        item.hFileInfo.ioDirID = src_dir;
        item.hFileInfo.ioFDirIndex = index;
        item.hFileInfo.ioNamePtr = name;
        err = PBGetCatInfoSync(&item);
        if (err == fnfErr) {
            return noErr;
        }
        if (err != noErr) {
            return err;
        }
        if ((item.hFileInfo.ioFlAttrib & 0x10) != 0 || !is_ati_extension_name(name)) {
            index++;
            continue;
        }
        (*out_matches)++;
        if (dst_dir == 0L) {
            index++;
            continue;
        }
        {
            CMovePBRec move;
            memset(&move, 0, sizeof move);
            move.ioVRefNum = vref;
            move.ioDirID = src_dir;
            move.ioNamePtr = name;
            move.ioNewDirID = dst_dir;
            err = PBCatMoveSync(&move);
            if (err != noErr) {
                return err;
            }
        }
    }
    return paramErr;
}

static void announce_oneshot_window(const char *title_cstr)
{
    Rect b = { 60, 40, 180, 360 };
    Str255 ptitle;
    WindowPtr w;
    unsigned long until;

    gt_cstr_to_pstr(title_cstr, ptitle);
    w = NewCWindow(NULL, &b, ptitle, true, documentProc, (WindowPtr)-1, false, 0);
    if (w == NULL) {
        return;
    }
    SelectWindow(w);
    SetPort(w);
    ValidRect(&w->portRect);
    until = TickCount() + 24u;
    while ((long)(TickCount() - until) < 0) {
        EventRecord ev;
        if (WaitNextEvent(everyEvent, &ev, 2, NULL) && ev.what == updateEvt) {
            WindowPtr uw = (WindowPtr)ev.message;
            BeginUpdate(uw);
            EndUpdate(uw);
        }
    }
    DisposeWindow(w);
}

static int run_prepare_disable_ati(void)
{
    short active_vref = 0, disabled_vref = 0;
    long active_dir = 0L, disabled_dir = 0L;
    unsigned moved = 0u, active = 0u, disabled = 0u;
    long jpos = 0L;
    char detail[256];
    OSErr err;
    Boolean ok = false;

    if (!tb_journal_begin(&g_log, "PREP_DISABLE_ATI", &jpos)) {
        return 2;
    }
    err = FindFolder(-32768, kExtensionFolderType, false, &active_vref, &active_dir);
    if (err == noErr) {
        err = FindFolder(-32768, 'extD', true, &disabled_vref, &disabled_dir);
    }
    if (err == noErr && (active_vref != disabled_vref || active_dir == disabled_dir)) {
        err = paramErr;
    }
    if (err == noErr) {
        err = scan_or_move_ati_extensions(active_vref, active_dir, disabled_dir, &moved);
    }
    if (err == noErr) {
        err = FlushVol(NULL, active_vref);
    }
    if (err == noErr) {
        err = scan_or_move_ati_extensions(active_vref, active_dir, 0L, &active);
    }
    if (err == noErr) {
        err = scan_or_move_ati_extensions(disabled_vref, disabled_dir, 0L, &disabled);
    }
    ok = (err == noErr && active == 0u);
    snprintf(detail, sizeof detail,
             "PREP_DISABLE_ATI err=%d moved=%u active=%u disabled=%u",
             (int)err, moved, active, disabled);
    (void)tb_journal_commit(&g_log, jpos, ok ? "PASS" : "FAIL", detail);
    tb_log_close(&g_log);
    announce_oneshot_window(ok ? "MQ Oneshot Done" : "MQ Oneshot Fail");
    return ok ? 0 : 3;
}

/* --- Step A: NameRegistry Display Node Audit --- */

static NsOSStatus get_cstr_prop(const RegEntryID *entry, const char *prop,
                                char *out, size_t cap)
{
    RegPropertyValueSize sz = 0u;
    NsOSStatus st;

    out[0] = '\0';
    st = RegistryPropertyGetSize(entry, prop, &sz);
    if (st != noErr) {
        return st;
    }
    if (sz == 0u || (size_t)sz > cap) {
        return paramErr;
    }
    st = RegistryPropertyGet(entry, prop, out, &sz);
    if (st != noErr) {
        return st;
    }
    out[(sz < cap) ? sz : (cap - 1u)] = '\0';
    return noErr;
}

static NsOSStatus get_u32_prop(const RegEntryID *entry, const char *prop, uint32_t *out)
{
    RegPropertyValueSize sz = 0u;
    uint32_t v = 0u;
    NsOSStatus st = RegistryPropertyGetSize(entry, prop, &sz);
    if (st != noErr || sz != 4u) {
        return st != noErr ? st : paramErr;
    }
    st = RegistryPropertyGet(entry, prop, &v, &sz);
    if (st == noErr) {
        *out = v;
    }
    return st;
}

static Boolean audit_display_node(const char *init_mode)
{
    RegEntryID video;
    long jpos = 0L;
    char model[64];
    char detail[320];
    uint32_t vendor_id = 0u, device_id = 0u;
    uint32_t aapl_addr[2] = { 0u, 0u };
    uint32_t assigned[10] = { 0u };
    uint32_t caps[4] = { 0u, 0u, 0u, 0u };
    RegPropertyValueSize aa_sz = sizeof aapl_addr;
    RegPropertyValueSize as_sz = sizeof assigned;
    RegPropertyValueSize caps_sz = 0u;
    Boolean caps_present = false;
    Boolean expect_standard = (strncmp(init_mode, "standard", 8) == 0);
    Boolean ok = true;

    if (!tb_journal_begin(&g_log, "NODE_AUDIT", &jpos)) {
        return false;
    }
    (void)RegistryEntryIDInit(&video);
    if (RegistryCStrEntryLookup(NULL, "Devices:device-tree:pci:video", &video) != noErr) {
        (void)tb_journal_commit(&g_log, jpos, "FAIL", "NODE_AUDIT lookup_failed");
        g_errors++;
        return false;
    }
    if (get_cstr_prop(&video, "model", model, sizeof model) != noErr) {
        snprintf(model, sizeof model, "missing");
        ok = false;
    }
    if (get_u32_prop(&video, "vendor-id", &vendor_id) != noErr || vendor_id != 0x00001234u) {
        ok = false;
    }
    if (get_u32_prop(&video, "device-id", &device_id) != noErr || device_id != 0x00001111u) {
        ok = false;
    }
    if (RegistryPropertyGet(&video, "AAPL,address", aapl_addr, &aa_sz) != noErr ||
        aa_sz != 8u || aapl_addr[0] != kBar0BaseExpected || aapl_addr[1] != kBar1BaseExpected) {
        ok = false;
    }
    if (RegistryPropertyGet(&video, "assigned-addresses", assigned, &as_sz) != noErr ||
        as_sz != 40u || assigned[2] != kBar0BaseExpected || assigned[4] != kBar0ApertureBytes ||
        assigned[7] != kBar1BaseExpected || assigned[9] != kBar1SizeBytes) {
        ok = false;
    }
    if (RegistryPropertyGetSize(&video, "SheepStation,display-caps", &caps_sz) == noErr &&
        caps_sz == 16u &&
        RegistryPropertyGet(&video, "SheepStation,display-caps", caps, &caps_sz) == noErr) {
        caps_present = true;
    }
    if (expect_standard) {
        if (strcmp(model, "NewSheep Virtual Display") != 0 || caps_present) {
            ok = false;
        }
    } else {
        if (strcmp(model, "SheepStation,Display") != 0 || !caps_present ||
            caps[0] != kCapsMagic || caps[1] != kCapsVersion1 ||
            (caps[2] & 0x3u) != 0x3u || caps[3] != kControlAbiVersion1) {
            ok = false;
        }
    }
    (void)RegistryEntryIDDispose(&video);

    snprintf(detail, sizeof detail,
             "NODE_AUDIT model='%s' pci=%04lx:%04lx bar0=0x%08lx+0x%08lx bar1=0x%08lx+0x%04lx caps=%d features=0x%08lx",
             model, (unsigned long)vendor_id, (unsigned long)device_id,
             (unsigned long)aapl_addr[0], (unsigned long)assigned[4],
             (unsigned long)aapl_addr[1], (unsigned long)assigned[9],
             (int)caps_present, (unsigned long)caps[2]);
    (void)tb_journal_commit(&g_log, jpos, ok ? "PASS" : "FAIL", detail);
    if (!ok) {
        g_errors++;
    }
    return ok;
}

/* --- Step B: Driver Mode & Depth Catalogue Audit --- */

static Boolean audit_driver_catalogue(short refnum)
{
    uint8_t *res = g_sys_scratch;        /* 32 bytes: VDResolutionInfoRec */
    uint8_t *vp_info = g_sys_scratch + 64; /* 32 bytes: VDVideoParametersInfoRec */
    uint8_t *vp_blk = g_sys_scratch + 128; /* 64 bytes: VPBlock */
    uint32_t prev_id = kDisplayModeIDFindFirst;
    unsigned mode_count = 0u;
    unsigned pair_count = 0u;
    unsigned over_limit = 0u;
    uint32_t max_rowbytes = 0u;
    uint32_t max_frame_bytes = 0u;
    Boolean saw_4k_16 = false;
    Boolean refused_4k_32 = false;
    long jpos = 0L;
    char detail[320];
    unsigned iter;

    if (!tb_journal_begin(&g_log, "CATALOGUE_AUDIT", &jpos)) {
        return false;
    }

    for (iter = 0u; iter < 64u; ++iter) {
        uint32_t rid, w, h;
        uint16_t max_depth, dmode;
        OSErr err;

        memset(res, 0, 32);
        wr32(res + 0, prev_id);
        err = driver_status(refnum, kCscGetNextResolution, res);
        if (err != noErr) {
            break;
        }
        rid = rd32(res + 4);
        if (rid == kDisplayModeIDNoMore || rid == 0u || rid == 0xFFFFFFFFu) {
            break;
        }
        w = rd32(res + 8);
        h = rd32(res + 12);
        max_depth = rd16(res + 20);
        mode_count++;

        tb_log_line(&g_log,
                    "INFO CATALOGUE_MODE id=0x%08lx size=%lux%lu maxDepth=0x%04x",
                    (unsigned long)rid, (unsigned long)w, (unsigned long)h,
                    (unsigned)max_depth);

        if (max_depth < kDepthMode1Bit || max_depth > kDepthMode32Bit || w == 0u || h == 0u) {
            over_limit++;
        } else {
            for (dmode = kDepthMode1Bit; dmode <= max_depth; ++dmode) {
                uint16_t vp_rb, vp_b, vp_r, vp_bpp;
                uint64_t frame_bytes;

                memset(vp_info, 0, 32);
                memset(vp_blk, 0, 64);
                wr32(vp_info + 0, rid);
                wr16(vp_info + 4, dmode);
                wr32(vp_info + 6, (uint32_t)(uintptr_t)vp_blk);
                err = driver_status(refnum, kCscGetVideoParameters, vp_info);
                if (err != noErr) {
                    over_limit++;
                    continue;
                }
                vp_rb = rd16(vp_blk + 4);
                vp_b = rd16(vp_blk + 10);
                vp_r = rd16(vp_blk + 12);
                vp_bpp = rd16(vp_blk + 32);
                frame_bytes = (uint64_t)vp_rb * (uint64_t)h;
                pair_count++;

                if (vp_rb == 0u || vp_rb > kMaxPixMapRowBytes ||
                    frame_bytes > (uint64_t)kBar0ApertureBytes ||
                    (uint32_t)vp_r != w || (uint32_t)vp_b != h || vp_bpp == 0u) {
                    over_limit++;
                }
                if (vp_rb > max_rowbytes) {
                    max_rowbytes = vp_rb;
                }
                if ((uint32_t)frame_bytes > max_frame_bytes) {
                    max_frame_bytes = (uint32_t)frame_bytes;
                }
                if (rid == kAppleMode4K && dmode == kDepthMode16Bit &&
                    w == 3840u && h == 2160u && vp_bpp == 16u && vp_rb == 7680u) {
                    saw_4k_16 = true;
                }
            }
        }
        prev_id = rid;
    }

    /* Probe over-limit 3840x2160x32 (0x90 @ 0x85): must ALWAYS refuse with paramErr. */
    {
        OSErr err4k;
        memset(vp_info, 0, 32);
        memset(vp_blk, 0, 64);
        wr32(vp_info + 0, kAppleMode4K);
        wr16(vp_info + 4, kDepthMode32Bit);
        wr32(vp_info + 6, (uint32_t)(uintptr_t)vp_blk);
        err4k = driver_status(refnum, kCscGetVideoParameters, vp_info);
        refused_4k_32 = (err4k != noErr);
    }

    Boolean ok = (mode_count > 0u && pair_count > 0u && over_limit == 0u && refused_4k_32);
    snprintf(detail, sizeof detail,
             "CATALOGUE_AUDIT modes=%u pairs=%u max_rowbytes=%lu max_frame_bytes=%lu over_limit=%u saw_4k16=%d refused_4k32=%d",
             mode_count, pair_count, (unsigned long)max_rowbytes,
             (unsigned long)max_frame_bytes, over_limit,
             (int)saw_4k_16, (int)refused_4k_32);
    (void)tb_journal_commit(&g_log, jpos, ok ? "PASS" : "FAIL", detail);
    if (!ok) {
        g_errors++;
    }
    return ok;
}

/* --- Drawing & Verifying the 4-Quadrant + 4-Corner-Target Test Pattern --- */

static void draw_single_target_box(int idx, Boolean hit)
{
    RGBColor white = { 0xffff, 0xffff, 0xffff };
    RGBColor cyan = { 0x0000, 0xffff, 0xffff };
    RGBColor black = { 0x0000, 0x0000, 0x0000 };
    short cx = g_targets[idx].local_cx;
    short cy = g_targets[idx].local_cy;
    Rect outer = { (short)(cy - kTargetHalf), (short)(cx - kTargetHalf),
                   (short)(cy + kTargetHalf), (short)(cx + kTargetHalf) };
    Rect inner = { (short)(cy - kTargetHalf + 2), (short)(cx - kTargetHalf + 2),
                   (short)(cy + kTargetHalf - 2), (short)(cx + kTargetHalf - 2) };
    Rect hbar = { (short)(cy - 1), (short)(cx - 6), (short)(cy + 1), (short)(cx + 6) };
    Rect vbar = { (short)(cy - 6), (short)(cx - 1), (short)(cy + 6), (short)(cx + 1) };

    RGBForeColor(&black);
    PaintRect(&outer);
    RGBForeColor(hit ? &cyan : &white);
    PaintRect(&inner);
    /* Leave center pixel (cx, cy) untouched white/cyan for exact BAR0 center read,
     * and draw tick marks outside center pixel if desired; keeping inner solid
     * makes both GetCPixel(cx, cy) and BAR0(global_cx, global_cy) exact! */
    (void)hbar;
    (void)vbar;
}

static void draw_current_window_contents(void)
{
    RGBColor red = { 0xffff, 0x0000, 0x0000 };
    RGBColor green = { 0x0000, 0xffff, 0x0000 };
    RGBColor blue = { 0x0000, 0x0000, 0xffff };
    RGBColor yellow = { 0xffff, 0xffff, 0x0000 };
    short mid_x = (short)(g_win_w / 2);
    short mid_y = (short)(g_win_h / 2);
    Rect q0 = { 0, 0, mid_y, mid_x };
    Rect q1 = { 0, mid_x, mid_y, g_win_w };
    Rect q2 = { mid_y, 0, g_win_h, mid_x };
    Rect q3 = { mid_y, mid_x, g_win_h, g_win_w };
    int i;

    if (g_win == NULL) {
        return;
    }
    SetPort(g_win);
    RGBForeColor(&red);
    PaintRect(&q0);
    RGBForeColor(&green);
    PaintRect(&q1);
    RGBForeColor(&blue);
    PaintRect(&q2);
    RGBForeColor(&yellow);
    PaintRect(&q3);

    for (i = 0; i < 4; ++i) {
        Boolean hit = ((g_target_hit_mask & (1u << (unsigned)i)) != 0u);
        draw_single_target_box(i, hit);
    }
}

static Boolean chan_approx(UInt16 got, UInt16 want)
{
    UInt16 diff = (got > want) ? (UInt16)(got - want) : (UInt16)(want - got);
    return diff <= 0x08ffu;
}

static Boolean sample_qd_approx(short lx, short ly, const RGBColor *want)
{
    RGBColor got = { 0, 0, 0 };
    GetCPixel(lx, ly, &got);
    return chan_approx(got.red, want->red) &&
           chan_approx(got.green, want->green) &&
           chan_approx(got.blue, want->blue);
}

static Boolean verify_bar0_pixel(int gx, int gy, const RGBColor *want_rgb,
                                 uint32_t want_32, uint16_t want_16)
{
    const volatile uint8_t *fb;
    uint32_t row_off;

    if (gx < 0 || gy < 0 || gx >= g_mode_w || gy >= g_mode_h || g_base_addr == 0u) {
        return false;
    }
    fb = (const volatile uint8_t *)(uintptr_t)g_base_addr;
    row_off = (uint32_t)gy * (uint32_t)g_stride;

    if (g_depth == 32) {
        uint32_t px = rd32((const uint8_t *)(fb + row_off + (uint32_t)gx * 4u)) & 0x00ffffffu;
        return px == want_32;
    }
    if (g_depth == 16) {
        uint16_t px = rd16((const uint8_t *)(fb + row_off + (uint32_t)gx * 2u)) & 0x7fffu;
        return px == want_16;
    }
    if (g_depth == 8) {
        RGBColor tmp = *want_rgb;
        uint8_t px = fb[row_off + (uint32_t)gx];
        uint8_t idx = (uint8_t)(Color2Index(&tmp) & 0xff);
        return px == idx;
    }
    return false;
}

static Boolean sync_and_draw_pattern(const char *reason_tag)
{
    RGBColor red = { 0xffff, 0x0000, 0x0000 };
    RGBColor green = { 0x0000, 0xffff, 0x0000 };
    RGBColor blue = { 0x0000, 0x0000, 0xffff };
    RGBColor yellow = { 0xffff, 0xffff, 0x0000 };
    RGBColor white = { 0xffff, 0xffff, 0xffff };
    RGBColor black = { 0x0000, 0x0000, 0x0000 };

    GDHandle dev = GetMainDevice();
    PixMapHandle pm;
    uint8_t *cur_sw = g_sys_scratch + 256;
    Point origin = { 0, 0 };
    Rect full_port;
    long jpos = 0L;
    char tag[48];
    char detail[384];
    char title[80];
    OSErr sw_err;
    uint32_t cs_base = 0u;
    int pm_l, pm_t, pm_r, pm_b;
    int gd_l, gd_t, gd_r, gd_b;
    int expected_stride;
    short qx0, qy0, qx1, qy1;
    Boolean layout_ok, qd_ok, neg_ok, bar0_ok, all_ok;
    int i;

    g_step++;
    g_target_hit_mask = 0u;

    snprintf(tag, sizeof tag, "MODE_SAMPLE_%u", g_step);
    if (!tb_journal_begin(&g_log, tag, &jpos)) {
        g_errors++;
        return false;
    }
    if (dev == NULL || (**dev).gdPMap == NULL) {
        (void)tb_journal_commit(&g_log, jpos, "FAIL", "MODE_SAMPLE gdevice_null");
        g_errors++;
        return false;
    }

    pm = (**dev).gdPMap;
    g_refnum = (**dev).gdRefNum;
    gd_l = (int)(**dev).gdRect.left;
    gd_t = (int)(**dev).gdRect.top;
    gd_r = (int)(**dev).gdRect.right;
    gd_b = (int)(**dev).gdRect.bottom;
    g_mode_w = gd_r - gd_l;
    g_mode_h = gd_b - gd_t;

    pm_l = (int)(**pm).bounds.left;
    pm_t = (int)(**pm).bounds.top;
    pm_r = (int)(**pm).bounds.right;
    pm_b = (int)(**pm).bounds.bottom;
    g_depth = (int)(**pm).pixelSize;
    g_stride = (int)((**pm).rowBytes & 0x3fff);
    g_base_addr = (uint32_t)(uintptr_t)(**pm).baseAddr;

    memset(cur_sw, 0, 16);
    sw_err = driver_status(g_refnum, kCscGetCurMode, cur_sw);
    g_depth_mode = rd16(cur_sw + 0);
    g_mode_id = rd32(cur_sw + 2);
    cs_base = rd32(cur_sw + 8);

    expected_stride = g_mode_w * (g_depth / 8);
    layout_ok =
        (sw_err == noErr) &&
        (gd_l == 0 && gd_t == 0 && g_mode_w >= 512 && g_mode_h >= 384) &&
        (pm_l == 0 && pm_t == 0 && pm_r == g_mode_w && pm_b == g_mode_h) &&
        (g_depth == 8 || g_depth == 16 || g_depth == 32) &&
        (g_stride == expected_stride) &&
        ((uint32_t)g_stride <= kMaxPixMapRowBytes) &&
        (((uint64_t)(uint32_t)g_stride * (uint64_t)(uint32_t)g_mode_h) <= (uint64_t)kBar0ApertureBytes) &&
        (g_base_addr == kBar0BaseExpected && cs_base == kBar0BaseExpected) &&
        ((uint16_t)(**dev).gdMode == g_depth_mode);

    if (g_win != NULL) {
        short target_w = (short)(g_mode_w - 2 * kWinMarginX);
        short target_h = (short)(g_mode_h - kWinTopY - kWinBottomMargin);
        if (target_w < 240) target_w = 240;
        if (target_h < 180) target_h = 180;
        MoveWindow(g_win, kWinMarginX, kWinTopY, true);
        SizeWindow(g_win, target_w, target_h, true);
        SelectWindow(g_win);
        SetPort(g_win);
        g_win_w = (short)(g_win->portRect.right - g_win->portRect.left);
        g_win_h = (short)(g_win->portRect.bottom - g_win->portRect.top);
        origin.h = 0;
        origin.v = 0;
        LocalToGlobal(&origin);
    }

    g_targets[0].local_cx = kTargetInset;
    g_targets[0].local_cy = kTargetInset;
    g_targets[1].local_cx = (short)(g_win_w - kTargetInset);
    g_targets[1].local_cy = kTargetInset;
    g_targets[2].local_cx = kTargetInset;
    g_targets[2].local_cy = (short)(g_win_h - kTargetInset);
    g_targets[3].local_cx = (short)(g_win_w - kTargetInset);
    g_targets[3].local_cy = (short)(g_win_h - kTargetInset);

    for (i = 0; i < 4; ++i) {
        g_targets[i].global_cx = (short)(origin.h + g_targets[i].local_cx);
        g_targets[i].global_cy = (short)(origin.v + g_targets[i].local_cy);
    }

    HideCursor();
    draw_current_window_contents();
    full_port.left = 0;
    full_port.top = 0;
    full_port.right = g_win_w;
    full_port.bottom = g_win_h;
    ValidRect(&full_port);

    qx0 = (short)(g_win_w / 4);
    qy0 = (short)(g_win_h / 4);
    qx1 = (short)((g_win_w * 3) / 4);
    qy1 = (short)((g_win_h * 3) / 4);

    /* 1-pixel mismatch negative control: white corner center must not match black. */
    neg_ok = !sample_qd_approx(g_targets[0].local_cx, g_targets[0].local_cy, &black) &&
             !verify_bar0_pixel(g_targets[0].global_cx, g_targets[0].global_cy,
                                &black, 0x000000u, 0x0000u);

    qd_ok =
        sample_qd_approx(qx0, qy0, &red) &&
        sample_qd_approx(qx1, qy0, &green) &&
        sample_qd_approx(qx0, qy1, &blue) &&
        sample_qd_approx(qx1, qy1, &yellow) &&
        sample_qd_approx(g_targets[0].local_cx, g_targets[0].local_cy, &white) &&
        sample_qd_approx(g_targets[3].local_cx, g_targets[3].local_cy, &white);

    bar0_ok =
        verify_bar0_pixel(origin.h + qx0, origin.v + qy0, &red, 0xff0000u, 0x7c00u) &&
        verify_bar0_pixel(origin.h + qx1, origin.v + qy0, &green, 0x00ff00u, 0x03e0u) &&
        verify_bar0_pixel(origin.h + qx0, origin.v + qy1, &blue, 0x0000ffu, 0x001fu) &&
        verify_bar0_pixel(origin.h + qx1, origin.v + qy1, &yellow, 0xffff00u, 0x7fe0u) &&
        verify_bar0_pixel(g_targets[0].global_cx, g_targets[0].global_cy, &white, 0xffffffu, 0x7fffu) &&
        verify_bar0_pixel(g_targets[1].global_cx, g_targets[1].global_cy, &white, 0xffffffu, 0x7fffu) &&
        verify_bar0_pixel(g_targets[2].global_cx, g_targets[2].global_cy, &white, 0xffffffu, 0x7fffu) &&
        verify_bar0_pixel(g_targets[3].global_cx, g_targets[3].global_cy, &white, 0xffffffu, 0x7fffu);

    if (g_depth == 8) {
        uint8_t ir = (uint8_t)Color2Index(&red);
        uint8_t ig = (uint8_t)Color2Index(&green);
        uint8_t ib = (uint8_t)Color2Index(&blue);
        uint8_t iy = (uint8_t)Color2Index(&yellow);
        if (ir == ig || ir == ib || ir == iy || ig == ib || ig == iy || ib == iy) {
            bar0_ok = false;
        }
    }
    ShowCursor();

    all_ok = layout_ok && neg_ok && qd_ok && bar0_ok;
    snprintf(detail, sizeof detail,
             "MODE_SAMPLE step=%u reason=%s mode=%dx%dx%d id=0x%08lx depthMode=0x%04x stride=%d base=0x%08lx bounds=%d,%d,%d,%d layout=%d neg=%d qd=%d bar0=%d targets=(%d,%d),(%d,%d),(%d,%d),(%d,%d)",
             g_step, reason_tag, g_mode_w, g_mode_h, g_depth,
             (unsigned long)g_mode_id, (unsigned)g_depth_mode, g_stride,
             (unsigned long)g_base_addr, pm_l, pm_t, pm_r, pm_b,
             (int)layout_ok, (int)neg_ok, (int)qd_ok, (int)bar0_ok,
             (int)g_targets[0].global_cx, (int)g_targets[0].global_cy,
             (int)g_targets[1].global_cx, (int)g_targets[1].global_cy,
             (int)g_targets[2].global_cx, (int)g_targets[2].global_cy,
             (int)g_targets[3].global_cx, (int)g_targets[3].global_cy);
    (void)tb_journal_commit(&g_log, jpos, all_ok ? "PASS" : "FAIL", detail);
    if (!all_ok) {
        g_errors++;
    }

    if (g_win != NULL) {
        snprintf(title, sizeof title, "MQ %s #%u %dx%dx%d",
                 all_ok ? "Ready" : "Fail", g_step, g_mode_w, g_mode_h, g_depth);
        set_window_title_cstr(g_win, title);
    }
    return all_ok;
}

/* --- Depth Switching, 8-Bit CLUT Palette, and Gamma Tests --- */

static Boolean run_palette_8bit_check(short refnum)
{
    uint8_t *se_rec = g_sys_scratch + 320;    /* 16 bytes: VDSetEntryRecord */
    uint8_t *cspec = g_sys_scratch + 352;     /* 16 bytes: ColorSpec[2] */
    uint8_t *gget = g_sys_scratch + 384;      /* 8 bytes: VDGammaRecord out */
    uint16_t orig_r = 0u, orig_g = 0u, orig_b = 0u;
    uint16_t pm_r = 0u, pm_g = 0u, pm_b = 0u;
    uint16_t exp_r = 0x1212u, exp_g = 0xababu, exp_b = 0x5656u;
    uint16_t got_r = 0u, got_g = 0u, got_b = 0u;
    uint16_t rest_r = 0u, rest_g = 0u, rest_b = 0u;
    uint32_t gtbl_addr = 0u;
    GDHandle dev = GetMainDevice();
    long jpos = 0L;
    char detail[320];
    OSErr eg, e1, e2, e3, e4, e5;
    Boolean ok;

    if (!tb_journal_begin(&g_log, "PALETTE_8BIT", &jpos)) {
        g_errors++;
        return false;
    }

    /* Compute expected gamma-corrected output for (0x12, 0xab, 0x56) from active GammaTbl. */
    memset(gget, 0, 8);
    eg = driver_status(refnum, kCscGetGamma, gget);
    gtbl_addr = rd32(gget + 0);
    if (eg == noErr && gtbl_addr != 0u) {
        const uint8_t *gt = (const uint8_t *)(uintptr_t)gtbl_addr;
        uint16_t fsz = rd16(gt + 4);
        uint16_t chans = rd16(gt + 6);
        uint16_t cnt = rd16(gt + 8);
        uint16_t dw = rd16(gt + 10);
        if (dw >= 1u && dw <= 8u && cnt == (uint16_t)(1u << dw)) {
            const uint8_t *rg = gt + 12 + fsz;
            const uint8_t *gg = (chans == 1u) ? rg : (rg + cnt);
            const uint8_t *bg = (chans == 1u) ? rg : (gg + cnt);
            unsigned sh = 8u - (unsigned)dw;
            exp_r = (uint16_t)((uint16_t)rg[0x12u >> sh] * 0x0101u);
            exp_g = (uint16_t)((uint16_t)gg[0xabu >> sh] * 0x0101u);
            exp_b = (uint16_t)((uint16_t)bg[0x56u >> sh] * 0x0101u);
        }
    }

    /* Find un-corrected source RGB for index 12 from MainDevice PixMap pmTable. */
    if (dev != NULL && (**dev).gdPMap != NULL && (**(**dev).gdPMap).pmTable != NULL) {
        CTabHandle ctab = (**(**dev).gdPMap).pmTable;
        int cmax = (int)(**ctab).ctSize;
        int ci;
        pm_r = (**ctab).ctTable[12].rgb.red;
        pm_g = (**ctab).ctTable[12].rgb.green;
        pm_b = (**ctab).ctTable[12].rgb.blue;
        for (ci = 0; ci <= cmax; ++ci) {
            if ((**ctab).ctTable[ci].value == 12) {
                pm_r = (**ctab).ctTable[ci].rgb.red;
                pm_g = (**ctab).ctTable[ci].rgb.green;
                pm_b = (**ctab).ctTable[ci].rgb.blue;
                break;
            }
        }
    }

    /* 1. Read original hardware CLUT index 12 sequentially (start=12, count=1). */
    memset(se_rec, 0, 16);
    memset(cspec, 0, 16);
    wr32(se_rec + 0, (uint32_t)(uintptr_t)cspec);
    wr16(se_rec + 4, 12u);
    wr16(se_rec + 6, 1u);
    e1 = driver_status(refnum, kCscGetEntries, se_rec);
    orig_r = rd16(cspec + 2);
    orig_g = rd16(cspec + 4);
    orig_b = rd16(cspec + 6);

    /* 2. Write sentinel color (0x1212, 0xabab, 0x5656) to index 12 in indexed mode. */
    memset(cspec, 0, 16);
    wr16(cspec + 0, 12u);
    wr16(cspec + 2, 0x1212u);
    wr16(cspec + 4, 0xababu);
    wr16(cspec + 6, 0x5656u);
    wr32(se_rec + 0, (uint32_t)(uintptr_t)cspec);
    wr16(se_rec + 4, 0xffffu);
    wr16(se_rec + 6, 0u);
    e2 = driver_control(refnum, kCscSetEntries, se_rec);

    /* 3. Read back index 12 via cscGetEntries (start=12, count=1). */
    memset(cspec, 0, 16);
    wr32(se_rec + 0, (uint32_t)(uintptr_t)cspec);
    wr16(se_rec + 4, 12u);
    wr16(se_rec + 6, 1u);
    e3 = driver_status(refnum, kCscGetEntries, se_rec);
    got_r = rd16(cspec + 2);
    got_g = rd16(cspec + 4);
    got_b = rd16(cspec + 6);

    /* 4. Restore un-corrected pmTable RGB for index 12 and verify hardware CLUT matches orig. */
    memset(cspec, 0, 16);
    wr16(cspec + 0, 12u);
    wr16(cspec + 2, pm_r);
    wr16(cspec + 4, pm_g);
    wr16(cspec + 6, pm_b);
    wr32(se_rec + 0, (uint32_t)(uintptr_t)cspec);
    wr16(se_rec + 4, 0xffffu);
    wr16(se_rec + 6, 0u);
    e4 = driver_control(refnum, kCscSetEntries, se_rec);

    memset(cspec, 0, 16);
    wr32(se_rec + 0, (uint32_t)(uintptr_t)cspec);
    wr16(se_rec + 4, 12u);
    wr16(se_rec + 6, 1u);
    e5 = driver_status(refnum, kCscGetEntries, se_rec);
    rest_r = rd16(cspec + 2);
    rest_g = rd16(cspec + 4);
    rest_b = rd16(cspec + 6);

    ok = (eg == noErr && e1 == noErr && e2 == noErr && e3 == noErr && e4 == noErr && e5 == noErr &&
          got_r == exp_r && got_g == exp_g && got_b == exp_b &&
          rest_r == orig_r && rest_g == orig_g && rest_b == orig_b);
    snprintf(detail, sizeof detail,
             "PALETTE_8BIT errs=%d,%d,%d,%d,%d,%d sentinel=0x%04x,0x%04x,0x%04x expected=0x%04x,0x%04x,0x%04x restored=%d",
             (int)eg, (int)e1, (int)e2, (int)e3, (int)e4, (int)e5,
             (unsigned)got_r, (unsigned)got_g, (unsigned)got_b,
             (unsigned)exp_r, (unsigned)exp_g, (unsigned)exp_b,
             (int)(rest_r == orig_r && rest_g == orig_g && rest_b == orig_b));
    (void)tb_journal_commit(&g_log, jpos, ok ? "PASS" : "FAIL", detail);
    if (!ok) {
        g_errors++;
    }
    return ok;
}

static Boolean switch_guest_depth(short target_bits)
{
    GDHandle dev = GetMainDevice();
    short dmode;
    OSErr err;
    long jpos = 0L;
    char tag[32];
    char detail[256];
    Boolean extra_ok = true;

    snprintf(tag, sizeof tag, "SET_DEPTH_%d", (int)target_bits);
    if (!tb_journal_begin(&g_log, tag, &jpos)) {
        g_errors++;
        return false;
    }
    if (dev == NULL) {
        (void)tb_journal_commit(&g_log, jpos, "FAIL", "SET_DEPTH gdevice_null");
        g_errors++;
        return false;
    }
    dmode = HasDepth(dev, target_bits, 1, 1);
    if (dmode == 0) {
        snprintf(detail, sizeof detail, "%s HasDepth=0", tag);
        (void)tb_journal_commit(&g_log, jpos, "FAIL", detail);
        g_errors++;
        return false;
    }
    err = SetDepth(dev, target_bits, 1, 1);
    if (err != noErr) {
        snprintf(detail, sizeof detail, "%s SetDepth_err=%d dmode=0x%04x",
                 tag, (int)err, (unsigned)(uint16_t)dmode);
        (void)tb_journal_commit(&g_log, jpos, "FAIL", detail);
        g_errors++;
        return false;
    }

    dev = GetMainDevice();
    if (target_bits == 16 && dev != NULL) {
        /* Direct-mode negative control: cscGetEntries must refuse in 16-bit mode. */
        uint8_t *se_rec = g_sys_scratch + 320;
        uint8_t *cspec = g_sys_scratch + 352;
        OSErr direct_err;
        memset(se_rec, 0, 16);
        memset(cspec, 0, 16);
        wr32(se_rec + 0, (uint32_t)(uintptr_t)cspec);
        wr16(se_rec + 4, 0u);
        wr16(se_rec + 6, 1u);
        direct_err = driver_status((**dev).gdRefNum, kCscGetEntries, se_rec);
        extra_ok = (direct_err != noErr);
    }

    snprintf(detail, sizeof detail, "%s dmode=0x%04x err=0 direct_guard=%d",
             tag, (unsigned)(uint16_t)dmode, (int)extra_ok);
    (void)tb_journal_commit(&g_log, jpos, extra_ok ? "PASS" : "FAIL", detail);
    if (!extra_ok) {
        g_errors++;
    }

    if (target_bits == 8 && dev != NULL) {
        (void)run_palette_8bit_check((**dev).gdRefNum);
    }
    return sync_and_draw_pattern(tag) && extra_ok;
}

static Boolean apply_gamma_test(Boolean half_ramp)
{
    uint8_t *grec = g_sys_scratch + 400;   /* 8 bytes: VDGammaRecord */
    uint8_t *gtbl = g_sys_scratch + 512;   /* 12 + 256 bytes: GammaTbl */
    uint8_t *gget = g_sys_scratch + 384;   /* 8 bytes: VDGammaRecord out */
    const uint8_t *drv_tbl = NULL;
    uint32_t drv_tbl_addr = 0u;
    OSErr set_err, get_err;
    uint16_t data_cnt = 0u, data_w = 0u;
    uint8_t v128 = 0u, v255 = 0u;
    long jpos = 0L;
    const char *tag = half_ramp ? "GAMMA_HALF" : "GAMMA_LINEAR";
    char detail[256];
    char title[80];
    Boolean ok;
    int i;

    g_step++;
    if (!tb_journal_begin(&g_log, tag, &jpos)) {
        g_errors++;
        return false;
    }

    memset(grec, 0, 8);
    if (half_ramp) {
        memset(gtbl, 0, 12 + 256);
        wr16(gtbl + 0, 0u);   /* gVersion = 0 */
        wr16(gtbl + 2, 0u);   /* gType = 0 */
        wr16(gtbl + 4, 0u);   /* gFormulaSize = 0 */
        wr16(gtbl + 6, 1u);   /* gChanCnt = 1 */
        wr16(gtbl + 8, 256u); /* gDataCnt = 256 */
        wr16(gtbl + 10, 8u);  /* gDataWidth = 8 */
        for (i = 0; i < 256; ++i) {
            gtbl[12 + i] = (uint8_t)(i / 2);
        }
        wr32(grec + 0, (uint32_t)(uintptr_t)gtbl);
    } else {
        wr32(grec + 0, 0u); /* NULL restores linear ramp */
    }

    set_err = driver_control(g_refnum, kCscSetGamma, grec);
    memset(gget, 0, 8);
    get_err = driver_status(g_refnum, kCscGetGamma, gget);
    drv_tbl_addr = rd32(gget + 0);
    if (get_err == noErr && drv_tbl_addr != 0u) {
        drv_tbl = (const uint8_t *)(uintptr_t)drv_tbl_addr;
        data_cnt = rd16(drv_tbl + 8);
        data_w = rd16(drv_tbl + 10);
        v128 = drv_tbl[12 + rd16(drv_tbl + 4) + 128];
        v255 = drv_tbl[12 + rd16(drv_tbl + 4) + 255];
    }

    if (half_ramp) {
        ok = (set_err == noErr && get_err == noErr && drv_tbl != NULL &&
              data_cnt == 256u && data_w == 8u && v128 == 64u && v255 == 127u);
        g_gamma_modified = ok;
    } else {
        ok = (set_err == noErr && get_err == noErr && drv_tbl != NULL &&
              data_cnt == 256u && data_w == 8u && v128 == 128u && v255 == 255u);
        if (ok) {
            g_gamma_modified = false;
        }
    }

    snprintf(detail, sizeof detail,
             "%s step=%u set_err=%d get_err=%d tbl=0x%08lx cnt=%u width=%u v128=%u v255=%u",
             tag, g_step, (int)set_err, (int)get_err, (unsigned long)drv_tbl_addr,
             (unsigned)data_cnt, (unsigned)data_w, (unsigned)v128, (unsigned)v255);
    (void)tb_journal_commit(&g_log, jpos, ok ? "PASS" : "FAIL", detail);
    if (!ok) {
        g_errors++;
    }

    if (g_win != NULL) {
        snprintf(title, sizeof title, "MQ %s #%u %dx%dx%d",
                 ok ? (half_ramp ? "GammaHalf" : "GammaLin") : "Fail",
                 g_step, g_mode_w, g_mode_h, g_depth);
        set_window_title_cstr(g_win, title);
    }
    return ok;
}

/* --- Pointer Hit-Target Handling --- */

static void handle_content_click(const EventRecord *ev)
{
    Point cur_mouse = { 0, 0 };
    int matched = -1;
    int i;

    if (g_win == NULL || ev == NULL) {
        return;
    }
    SetPort(g_win);
    GetMouse(&cur_mouse);
    LocalToGlobal(&cur_mouse);

    for (i = 0; i < 4; ++i) {
        short gx = g_targets[i].global_cx;
        short gy = g_targets[i].global_cy;
        if (ev->where.h >= gx - kTargetHalf && ev->where.h <= gx + kTargetHalf &&
            ev->where.v >= gy - kTargetHalf && ev->where.v <= gy + kTargetHalf) {
            matched = i;
            break;
        }
    }

    if (matched >= 0) {
        g_target_hit_mask |= (1u << (unsigned)matched);
        g_hits_verified++;
        draw_single_target_box(matched, true);
        tb_log_line(&g_log,
                    "PASS HIT_TARGET step=%u idx=%d expected=(%d,%d) ev_where=(%d,%d) cur_mouse=(%d,%d) mask=0x%x",
                    g_step, matched,
                    (int)g_targets[matched].global_cx, (int)g_targets[matched].global_cy,
                    (int)ev->where.h, (int)ev->where.v,
                    (int)cur_mouse.h, (int)cur_mouse.v,
                    g_target_hit_mask);
        if (g_target_hit_mask == 0x0fu) {
            char title[80];
            snprintf(title, sizeof title, "MQ Hits #%u %dx%dx%d",
                     g_step, g_mode_w, g_mode_h, g_depth);
            set_window_title_cstr(g_win, title);
        }
    } else {
        tb_log_line(&g_log,
                    "INFO CLICK_MISS step=%u ev_where=(%d,%d) cur_mouse=(%d,%d) mode=%dx%d",
                    g_step, (int)ev->where.h, (int)ev->where.v,
                    (int)cur_mouse.h, (int)cur_mouse.v, g_mode_w, g_mode_h);
    }
}

int main(void)
{
    char init_mode[64];
    Rect init_bounds = { kWinTopY, kWinMarginX, 436, 624 };
    GDHandle dev;
    unsigned long deadline;

    gt_init_toolbox();
    if (!tb_log_open(&g_log, "journal_mq.txt", 1)) {
        return 1;
    }

    if (!read_init_mode(init_mode, sizeof init_mode)) {
        snprintf(init_mode, sizeof init_mode, "sheepstation");
    }
    tb_log_line(&g_log, "INFO INIT mode='%s'", init_mode);

    if (strcmp(init_mode, "prepare_disable_ati") == 0) {
        return run_prepare_disable_ati();
    }

    g_sys_scratch = (uint8_t *)NewPtrSysClear(2048);
    if (g_sys_scratch == NULL) {
        tb_log_line(&g_log, "FAIL SYS_SCRATCH alloc");
        tb_log_close(&g_log);
        return 2;
    }

    dev = GetMainDevice();
    if (dev == NULL || (**dev).gdPMap == NULL) {
        tb_log_line(&g_log, "FAIL GDEVICE missing");
        DisposePtr((Ptr)g_sys_scratch);
        tb_log_close(&g_log);
        return 3;
    }
    g_refnum = (**dev).gdRefNum;

    (void)audit_display_node(init_mode);
    (void)audit_driver_catalogue(g_refnum);

    g_win = NewCWindow(NULL, &init_bounds, "\pMQ Init", true,
                       documentProc, (WindowPtr)-1, false, 0);
    if (g_win == NULL) {
        tb_log_line(&g_log, "FAIL WINDOW create");
        DisposePtr((Ptr)g_sys_scratch);
        tb_log_close(&g_log);
        return 4;
    }
    SelectWindow(g_win);
    SetPort(g_win);

    (void)sync_and_draw_pattern("INIT");

    if (strstr(init_mode, "oneshot") != NULL) {
        unsigned long until = TickCount() + 24u;
        set_window_title_cstr(g_win, g_errors == 0u ? "MQ Oneshot Done" : "MQ Oneshot Fail");
        while ((long)(TickCount() - until) < 0) {
            EventRecord ev;
            if (WaitNextEvent(everyEvent, &ev, 2, NULL) && ev.what == updateEvt) {
                WindowPtr uw = (WindowPtr)ev.message;
                BeginUpdate(uw);
                if (uw == g_win) {
                    draw_current_window_contents();
                }
                EndUpdate(uw);
            }
        }
        tb_log_line(&g_log,
                    "SUMMARY probe=%s steps=%u hits_verified=%u errors=%u",
                    g_errors == 0u ? "pass" : "fail",
                    g_step, g_hits_verified, g_errors);
        DisposeWindow(g_win);
        DisposePtr((Ptr)g_sys_scratch);
        tb_log_close(&g_log);
        return g_errors == 0u ? 0 : 5;
    }

    deadline = TickCount() + kIdleTimeoutTicks;
    while ((long)(TickCount() - deadline) < 0) {
        EventRecord ev;
        if (WaitNextEvent(everyEvent, &ev, 4, NULL)) {
            deadline = TickCount() + kIdleTimeoutTicks;
            if (ev.what == updateEvt) {
                WindowPtr w = (WindowPtr)ev.message;
                BeginUpdate(w);
                if (w == g_win) {
                    draw_current_window_contents();
                }
                EndUpdate(w);
                SetPort(g_win);
            } else if (ev.what == mouseDown) {
                WindowPtr hit_win = NULL;
                short part = FindWindow(ev.where, &hit_win);
                if (hit_win == g_win && part == inContent) {
                    SelectWindow(g_win);
                    handle_content_click(&ev);
                } else if (hit_win == g_win) {
                    SelectWindow(g_win);
                }
            } else if (ev.what == keyDown || ev.what == autoKey) {
                char ch = (char)(ev.message & charCodeMask);
                if (ch == 'r' || ch == 'R') {
                    (void)sync_and_draw_pattern("RESAMPLE");
                } else if (ch == '8') {
                    (void)switch_guest_depth(8);
                } else if (ch == '6') {
                    (void)switch_guest_depth(16);
                } else if (ch == '2') {
                    (void)switch_guest_depth(32);
                } else if (ch == 'g' || ch == 'G') {
                    (void)apply_gamma_test(true);
                } else if (ch == 'l' || ch == 'L') {
                    (void)apply_gamma_test(false);
                } else if (ch == 'q' || ch == 'Q') {
                    break;
                }
            }
        }
    }

    if (g_gamma_modified) {
        (void)apply_gamma_test(false);
    }
    if (g_depth != 32) {
        GDHandle cur_dev = GetMainDevice();
        if (cur_dev != NULL && HasDepth(cur_dev, 32, 1, 1) != 0) {
            (void)SetDepth(cur_dev, 32, 1, 1);
        }
    }

    tb_log_line(&g_log,
                "SUMMARY probe=%s steps=%u hits_verified=%u errors=%u",
                g_errors == 0u ? "pass" : "fail",
                g_step, g_hits_verified, g_errors);
    DisposeWindow(g_win);
    g_win = NULL;
    DisposePtr((Ptr)g_sys_scratch);
    g_sys_scratch = NULL;
    tb_log_close(&g_log);
    return g_errors == 0u ? 0 : 6;
}
