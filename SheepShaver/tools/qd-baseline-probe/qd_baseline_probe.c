/*
 * qd_baseline_probe.c - Deterministic 32-bit QuickDraw baseline probe for
 *                       Phase 0 matched Standard Display vs. ATI Rage 128 Pro.
 *
 * Window bounds {top=44, left=32, bottom=404, right=608} (576x360) sit wholly
 * inside the 640x480 desktop below the menu bar (y>=20) and above the Control
 * Strip (y<444), so 640x480x32 and 1024x768x32 execute the exact same unclipped
 * pixel spans rather than clipping the right edge at 640 px.
 *
 * Handshake contract with run_display_baseline.py (un-padded phase window):
 *   1. Creates frontmost window titled "QD Baseline Ready", records GDevice mode,
 *      paints the 16-px magenta guard ring, executes the 1-pixel NEG_CONTROL
 *      check, validates the window update region, and idles in WaitNextEvent
 *      until the host sees [APP] frontApp='QdBaselineProbe' title='QD Baseline Ready',
 *      starts phase counters, and sends 'g'.
 *   2. Executes 4 x 512 opaque solid PaintRect pairs (4,096 fills) and 4 x 256
 *      overlapping screen-to-screen CopyBits (1,024 blits + 2,048 setup fills)
 *      with per-batch GetCPixel interior + guard-ring oracle checks, commits
 *      SUMMARY to TestOut:qd_baseline.txt, sets window title to "QD Baseline Done"
 *      (or "QD Baseline Fail"), and idles in WaitNextEvent so [APP] immediately
 *      emits title='QD Baseline Done' with zero 0.5s debounce.
 *   3. Holds foreground idle until the host stops phase counters, captures VNC
 *      output, and sends 'q', then logs PASS HANDSHAKE and returns to Finder.
 */
#include "testbench_io.h"

#include <stdint.h>

enum {
    kFillBatches = 4u,
    kFillPairsPerBatch = 512u,
    kCopyBatches = 4u,
    kCopyOpsPerBatch = 256u,
    kStartWaitTicks = 3600u, /* 60s failsafe waiting for host 'g' trigger */
    kQuitWaitTicks = 1800u   /* 30s failsafe waiting for host 'q' trigger */
};

static Boolean sample_rgb(short x, short y, UInt16 r, UInt16 g, UInt16 b)
{
    RGBColor pixel = { 0, 0, 0 };
    GetCPixel(x, y, &pixel);
    return pixel.red == r && pixel.green == g && pixel.blue == b;
}

static Boolean guard_ring_intact(void)
{
    return sample_rgb(8, 8, 0xffff, 0x0000, 0xffff) &&
           sample_rgb(568, 8, 0xffff, 0x0000, 0xffff) &&
           sample_rgb(8, 352, 0xffff, 0x0000, 0xffff) &&
           sample_rgb(568, 352, 0xffff, 0x0000, 0xffff);
}

/*
 * Pump WaitNextEvent so Mac OS 9 grants foreground ownership, services window
 * updates (clearing updateRgn so WaitNextEvent enters OP_IDLE_TIME and emits
 * [APP] frontApp='QdBaselineProbe' title='...'), and awaits a host key trigger.
 */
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

int main(void)
{
    TbLog journal;
    RGBColor magenta = { 0xffff, 0x0000, 0xffff };
    RGBColor navy = { 0x0000, 0x0000, 0xffff };
    RGBColor gold = { 0xffff, 0xffff, 0x0000 };
    RGBColor white = { 0xffff, 0xffff, 0xffff };
    RGBColor black = { 0x0000, 0x0000, 0x0000 };

    /* 576x360 content window inside 640x480 safe desktop area. */
    Rect win_bounds = { 44, 32, 404, 608 };
    Rect full_port = { 0, 0, 360, 576 };
    Rect canvas = { 16, 16, 344, 560 };
    Rect accent = { 48, 48, 280, 480 };
    Rect neg_box = { 20, 20, 28, 28 };
    Rect tile = { 32, 32, 128, 160 };
    Rect copy_src = { 32, 32, 224, 416 };
    Rect copy_dst = { 96, 128, 288, 512 };

    long jpos = 0;
    char detail[256];
    Boolean all_ok = true;
    UInt32 fill_ticks_total = 0;
    UInt32 copy_ticks_total = 0;
    unsigned batch, i;

    gt_init_toolbox();
    if (!tb_log_open(&journal, "qd_baseline.txt", 1)) {
        return 1;
    }

    WindowPtr window = NewCWindow(NULL, &win_bounds, "\pQD Baseline Ready", true,
                                  documentProc, (WindowPtr)-1, false, 0);
    if (!window) {
        tb_log_line(&journal, "FAIL WINDOW create");
        tb_log_close(&journal);
        return 2;
    }
    SelectWindow(window);
    SetPort(window);

    GDHandle dev = GetMainDevice();
    if (!dev || !(**dev).gdPMap) {
        tb_log_line(&journal, "FAIL GDEVICE missing");
        DisposeWindow(window);
        tb_log_close(&journal);
        return 3;
    }
    PixMapHandle pix = (**dev).gdPMap;
    int depth = (int)(**pix).pixelSize;
    int mode_w = (int)((**dev).gdRect.right - (**dev).gdRect.left);
    int mode_h = (int)((**dev).gdRect.bottom - (**dev).gdRect.top);
    int row_bytes = (int)((**pix).rowBytes & 0x3fff);
    unsigned long base_addr = (unsigned long)(uintptr_t)(**pix).baseAddr;
    int refnum = (int)(**dev).gdRefNum;

    tb_log_line(&journal,
                "INFO MODE depth=%d mode=%dx%d rowBytes=%d baseAddr=0x%08lx gdRefNum=%d",
                depth, mode_w, mode_h, row_bytes, base_addr, refnum);

    /* Paint outer 16-px sentinel guard frame once; batches touch only canvas. */
    RGBForeColor(&magenta);
    PaintRect(&full_port);

    /* Mandatory 1-pixel mismatch negative control before any positive verdict. */
    if (!tb_journal_begin(&journal, "NEG_CONTROL", &jpos)) {
        DisposeWindow(window);
        tb_log_close(&journal);
        return 4;
    }
    RGBForeColor(&white);
    PaintRect(&neg_box);
    Boolean mismatch_rejected = !sample_rgb(22, 22, 0x0000, 0x0000, 0x0000);
    Boolean exact_accepted = sample_rgb(22, 22, 0xffff, 0xffff, 0xffff);
    Boolean neg_ok = mismatch_rejected && exact_accepted && guard_ring_intact();
    snprintf(detail, sizeof detail, "NEG_CONTROL mismatch_rejected=%d exact_accepted=%d",
             (int)mismatch_rejected, (int)exact_accepted);
    (void)tb_journal_commit(&journal, jpos, neg_ok ? "PASS" : "FAIL", detail);
    all_ok = all_ok && neg_ok;

    /* Clear neg_box back to canvas navy and validate updateRgn before idling. */
    RGBForeColor(&navy);
    PaintRect(&canvas);
    ValidRect(&full_port);

    /* Park in WaitNextEvent until host observes 'QD Baseline Ready' and sends 'g'. */
    if (!wait_for_key_char(window, 'g', 'G', kStartWaitTicks)) {
        tb_log_line(&journal, "FAIL HANDSHAKE start_timeout");
        DisposeWindow(window);
        tb_log_close(&journal);
        return 6;
    }
    SetWTitle(window, "\pQD Baseline Running");
    SetPort(window);

    /* Sub-workload 1: deterministic opaque solid fills (4 x 512 pairs = 4,096 fills). */
    for (batch = 0; batch < kFillBatches; ++batch) {
        char tag[32];
        snprintf(tag, sizeof tag, "FILL_BATCH_%u", batch + 1u);
        if (!tb_journal_begin(&journal, tag, &jpos)) {
            all_ok = false;
            break;
        }
        UInt32 t0 = TickCount();
        for (i = 0; i < kFillPairsPerBatch; ++i) {
            RGBForeColor(&navy);
            PaintRect(&canvas);
            RGBForeColor(&gold);
            PaintRect(&accent);
        }
        UInt32 dt = TickCount() - t0;
        fill_ticks_total += dt;
        Boolean pixels_ok =
            sample_rgb(120, 120, 0xffff, 0xffff, 0x0000) &&
            sample_rgb(470, 270, 0xffff, 0xffff, 0x0000) &&
            sample_rgb(32, 32, 0x0000, 0x0000, 0xffff) &&
            sample_rgb(520, 320, 0x0000, 0x0000, 0xffff) &&
            guard_ring_intact();
        snprintf(detail, sizeof detail,
                 "%s pairs=%u fills=%u ticks=%lu pixels=%s",
                 tag, (unsigned)kFillPairsPerBatch,
                 (unsigned)(kFillPairsPerBatch * 2u),
                 (unsigned long)dt, pixels_ok ? "pass" : "fail");
        (void)tb_journal_commit(&journal, jpos, pixels_ok ? "PASS" : "FAIL", detail);
        all_ok = all_ok && pixels_ok;
    }

    /* Sub-workload 2: overlapping screen-to-screen CopyBits (4 x 256 = 1,024 blits). */
    BitMap *bits = (BitMap *)*((CGrafPtr)window)->portPixMap;
    for (batch = 0; batch < kCopyBatches; ++batch) {
        char tag[32];
        snprintf(tag, sizeof tag, "COPYBITS_BATCH_%u", batch + 1u);
        if (!tb_journal_begin(&journal, tag, &jpos)) {
            all_ok = false;
            break;
        }
        UInt32 t0 = TickCount();
        for (i = 0; i < kCopyOpsPerBatch; ++i) {
            RGBForeColor(&white);
            PaintRect(&canvas);
            RGBForeColor(&black);
            PaintRect(&tile);
            CopyBits(bits, bits, &copy_src, &copy_dst, srcCopy, NULL);
        }
        UInt32 dt = TickCount() - t0;
        copy_ticks_total += dt;
        /*
         * Oracle after overlapping CopyBits({32,32,224,416} -> {96,128,288,512}):
         *   (48, 48)   remains black in unoverlapped top-left of tile {32,32,128,160}
         *   (160, 120) becomes black inside copied tile {96,128,192,256}
         *   (320, 200) becomes white inside copied white region of copy_src
         *   (540, 330) remains white outside copy_dst inside canvas
         *   outer 16-px guard ring remains magenta
         */
        Boolean pixels_ok =
            sample_rgb(48, 48, 0x0000, 0x0000, 0x0000) &&
            sample_rgb(160, 120, 0x0000, 0x0000, 0x0000) &&
            sample_rgb(320, 200, 0xffff, 0xffff, 0xffff) &&
            sample_rgb(540, 330, 0xffff, 0xffff, 0xffff) &&
            guard_ring_intact();
        snprintf(detail, sizeof detail,
                 "%s ops=%u ticks=%lu pixels=%s",
                 tag, (unsigned)kCopyOpsPerBatch,
                 (unsigned long)dt, pixels_ok ? "pass" : "fail");
        (void)tb_journal_commit(&journal, jpos, pixels_ok ? "PASS" : "FAIL", detail);
        all_ok = all_ok && pixels_ok;
    }

    tb_log_line(&journal,
                "SUMMARY probe=%s depth=%d mode=%dx%d fill_ops=%u fill_ticks=%lu copy_ops=%u copy_ticks=%lu",
                all_ok ? "pass" : "fail", depth, mode_w, mode_h,
                (unsigned)(kFillBatches * kFillPairsPerBatch * 2u),
                (unsigned long)fill_ticks_total,
                (unsigned)(kCopyBatches * kCopyOpsPerBatch),
                (unsigned long)copy_ticks_total);
    tb_log_flush(&journal);

    /*
     * Signal authentic in-band completion via immediate title-change [APP] emit
     * and remain idle in foreground until host stops phase counters and sends 'q'.
     */
    ValidRect(&full_port);
    SetWTitle(window, all_ok ? "\pQD Baseline Done" : "\pQD Baseline Fail");
    if (!wait_for_key_char(window, 'q', 'Q', kQuitWaitTicks)) {
        tb_log_line(&journal, "FAIL HANDSHAKE quit_timeout");
        DisposeWindow(window);
        tb_log_close(&journal);
        return 7;
    }
    tb_log_line(&journal, "PASS HANDSHAKE start=g done=title quit=q");

    DisposeWindow(window);
    tb_log_close(&journal);
    return all_ok ? 0 : 5;
}
