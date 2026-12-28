#ifndef SHEEPSTATION_OPENGL_PAIR_PROBE_H
#define SHEEPSTATION_OPENGL_PAIR_PROBE_H

#ifndef OPENGL_PAIR_HOST_ONLY
/* Hosted GL allows one context per library connection. Use two independent
 * window ports and rebind the same context. The current QuickDraw port is
 * intentionally the other window when we swap. */
static Boolean probe_window_pair(TbLog *journal, WindowPtr left, WindowPtr right,
                                 AGLContext context, FnAglSetDrawable set_drawable,
                                 FnAglSwapBuffers swap, FnGlClearColor clear_color,
                                 FnGlClear clear)
{
    WindowPtr ports[2] = {left, right};
    const RGBColor markers[2][2] = {
        {{0xffff, 0, 0}, {0, 0xffff, 0}},
        {{0, 0, 0xffff}, {0xffff, 0xffff, 0}}
    };
    for (unsigned frame = 0; frame < 2; ++frame) {
        for (unsigned target = 0; target < 2; ++target) {
            SetPort(ports[1 - target]);
            if (!set_drawable(context, (CGrafPtr)ports[target]))
                return false;
            const RGBColor marker = markers[frame][target];
            clear_color(marker.red ? 1 : 0, marker.green ? 1 : 0, marker.blue ? 1 : 0, 1);
            clear(GL_COLOR_BUFFER_BIT);
            swap(context);
        }
        // Both windows must survive the second presentation. A single
        // sample from the latest drawable would miss a write to its peer.
        for (unsigned port = 0; port < 2; ++port) {
            const RGBColor expected = markers[frame][port];
            RGBColor pixel = {0, 0, 0};
            SetPort(ports[port]);
            GetCPixel(64, 64, &pixel);
            tb_log_line(journal, "pair frame=%u port=%u rgb=%04x,%04x,%04x", frame, port,
                        pixel.red, pixel.green, pixel.blue);
            if (pixel.red != expected.red || pixel.green != expected.green ||
                pixel.blue != expected.blue)
                return false;
        }
    }
    return true;
}
#endif /* !OPENGL_PAIR_HOST_ONLY */

#if defined(OPENGL_PAIR_HOST_ONLY) || defined(OPENGL_PAIR_INTERLEAVED_PROBE)
/* Interleaved two-window state machine (shared by guest probe and host unit tests).
 *
 * Primes distinct markers A0/B0, then swaps ONE window at a time and checks BOTH
 * windows before swapping the other:
 *   step 0 (A0/B0): swap left->A0, swap right->B0, check both
 *   step 1 (A1/B0): swap left->A1,                 check both (BEFORE swapping right)
 *   step 2 (A1/B1):                swap right->B1, check both
 *   step 3 (A1/B2):                swap right->B2, check both
 *   step 4 (A2/B2): swap left->A2,                 check both
 *
 * All six markers are pure 0/1 RGB values (exact in 5-5-5, 5-6-5, and 8-8-8):
 *   A0=red, B0=green, A1=blue, B1=yellow, B2=cyan, A2=magenta.
 *
 * Pixel reads force synchronization and MUST stay strictly outside timed runs.
 */
typedef struct PairRgb {
    unsigned short red;
    unsigned short green;
    unsigned short blue;
} PairRgb;

typedef struct PairInterleavedStep {
    const char *label;
    int swap_left;
    int swap_right;
    PairRgb expect_left;
    PairRgb expect_right;
} PairInterleavedStep;

typedef struct PairInterleavedResult {
    int ok;
    int failed_step;
    int final_pair_agreed;
    int delay_first_update;
} PairInterleavedResult;

typedef struct PairProbeOps {
    void *ctx;
    int (*swap_window)(void *ctx, unsigned port, PairRgb color);
    PairRgb (*read_window)(void *ctx, unsigned port);
    void (*log_sample)(void *ctx, unsigned step, const char *label,
                       unsigned port, PairRgb got, int matched);
} PairProbeOps;

static const PairInterleavedStep kPairInterleavedSteps[5] = {
    {"A0/B0", 1, 1, {0xffff, 0x0000, 0x0000}, {0x0000, 0xffff, 0x0000}},
    {"A1/B0", 1, 0, {0x0000, 0x0000, 0xffff}, {0x0000, 0xffff, 0x0000}},
    {"A1/B1", 0, 1, {0x0000, 0x0000, 0xffff}, {0xffff, 0xffff, 0x0000}},
    {"A1/B2", 0, 1, {0x0000, 0x0000, 0xffff}, {0x0000, 0xffff, 0xffff}},
    {"A2/B2", 1, 0, {0xffff, 0x0000, 0xffff}, {0x0000, 0xffff, 0xffff}},
};

static int pair_rgb_equal(PairRgb a, PairRgb b)
{
    return a.red == b.red && a.green == b.green && a.blue == b.blue;
}

static PairInterleavedResult run_window_pair_interleaved(const PairProbeOps *ops,
                                                         int delay_first_update)
{
    PairInterleavedResult res;
    res.ok = 1;
    res.failed_step = -1;
    res.final_pair_agreed = 0;
    res.delay_first_update = delay_first_update ? 1 : 0;

    for (unsigned step = 0; step < 5; ++step) {
        const PairInterleavedStep *s = &kPairInterleavedSteps[step];
        /* Negative control: suppress the first window's A1 update at step 1
         * while allowing later swaps (including A2/B2 at step 4) to proceed.
         * Checking left before swapping right MUST catch the failure at step 1
         * even though the final pair A2/B2 agrees. */
        if (s->swap_left && !(delay_first_update && step == 1)) {
            if (!ops->swap_window(ops->ctx, 0, s->expect_left)) {
                res.ok = 0;
                if (res.failed_step < 0)
                    res.failed_step = (int)step;
                return res;
            }
        }
        if (s->swap_right) {
            if (!ops->swap_window(ops->ctx, 1, s->expect_right)) {
                res.ok = 0;
                if (res.failed_step < 0)
                    res.failed_step = (int)step;
                return res;
            }
        }

        /* Always sample window 0 (left) BEFORE window 1 (right), and never
         * inside a timed run because pixel readback can force synchronization. */
        const PairRgb expected[2] = {s->expect_left, s->expect_right};
        int step_ok = 1;
        for (unsigned port = 0; port < 2; ++port) {
            const PairRgb got = ops->read_window(ops->ctx, port);
            const int matched = pair_rgb_equal(got, expected[port]);
            if (ops->log_sample)
                ops->log_sample(ops->ctx, step, s->label, port, got, matched);
            if (!matched)
                step_ok = 0;
        }
        if (!step_ok) {
            res.ok = 0;
            if (res.failed_step < 0)
                res.failed_step = (int)step;
        }
        if (step == 4)
            res.final_pair_agreed = step_ok;
    }
    return res;
}

#ifndef OPENGL_PAIR_HOST_ONLY
typedef struct GuestPairCtx {
    TbLog *journal;
    WindowPtr ports[2];
    AGLContext context;
    FnAglSetDrawable set_drawable;
    FnAglSwapBuffers swap;
    FnGlClearColor clear_color;
    FnGlClear clear;
    const char *tag;
} GuestPairCtx;

static int guest_pair_swap(void *raw, unsigned port, PairRgb color)
{
    GuestPairCtx *g = (GuestPairCtx *)raw;
    /* Keep the opposite QuickDraw port active when rebinding/swapping. */
    SetPort(g->ports[1 - port]);
    if (!g->set_drawable(g->context, (CGrafPtr)g->ports[port]))
        return 0;
    g->clear_color(color.red ? 1.0f : 0.0f,
                   color.green ? 1.0f : 0.0f,
                   color.blue ? 1.0f : 0.0f, 1.0f);
    g->clear(GL_COLOR_BUFFER_BIT);
    g->swap(g->context);
    return 1;
}

static PairRgb guest_pair_read(void *raw, unsigned port)
{
    GuestPairCtx *g = (GuestPairCtx *)raw;
    RGBColor pixel = {0, 0, 0};
    PairRgb out;
    SetPort(g->ports[port]);
    /* Readback strictly outside timed runs (may force synchronization). */
    GetCPixel(64, 64, &pixel);
    out.red = pixel.red;
    out.green = pixel.green;
    out.blue = pixel.blue;
    return out;
}

static void guest_pair_log(void *raw, unsigned step, const char *label,
                           unsigned port, PairRgb got, int matched)
{
    GuestPairCtx *g = (GuestPairCtx *)raw;
    tb_log_line(g->journal, "%s step=%u label=%s port=%u rgb=%04x,%04x,%04x ok=%d",
                g->tag, step, label, port, got.red, got.green, got.blue, matched);
}

static Boolean probe_window_pair_interleaved(TbLog *journal, WindowPtr left, WindowPtr right,
                                             AGLContext context, FnAglSetDrawable set_drawable,
                                             FnAglSwapBuffers swap, FnGlClearColor clear_color,
                                             FnGlClear clear)
{
    GuestPairCtx ctx;
    ctx.journal = journal;
    ctx.ports[0] = left;
    ctx.ports[1] = right;
    ctx.context = context;
    ctx.set_drawable = set_drawable;
    ctx.swap = swap;
    ctx.clear_color = clear_color;
    ctx.clear = clear;

    ctx.tag = "pair-interleaved";
    const PairInterleavedResult real_res = run_window_pair_interleaved(&((PairProbeOps){
        .ctx = &ctx,
        .swap_window = guest_pair_swap,
        .read_window = guest_pair_read,
        .log_sample = guest_pair_log,
    }), 0);
    tb_log_line(journal, "pair-interleaved-summary ok=%d failed_step=%d final_agreed=%d",
                real_res.ok, real_res.failed_step, real_res.final_pair_agreed);

    /* Negative control: delay the first A1 update while letting A2/B2 finish.
     * Must fail at step 1 (A1/B0) even though step 4 (A2/B2) agrees. */
    ctx.tag = "pair-delayed";
    const PairInterleavedResult neg_res = run_window_pair_interleaved(&((PairProbeOps){
        .ctx = &ctx,
        .swap_window = guest_pair_swap,
        .read_window = guest_pair_read,
        .log_sample = guest_pair_log,
    }), 1);
    const int neg_caught = (!neg_res.ok && neg_res.failed_step == 1 && neg_res.final_pair_agreed);
    tb_log_line(journal, "pair-delayed-negctrl=%s ok=%d failed_step=%d final_agreed=%d",
                neg_caught ? "pass" : "fail",
                neg_res.ok, neg_res.failed_step, neg_res.final_pair_agreed);

    return real_res.ok && real_res.final_pair_agreed && neg_caught;
}
#endif /* !OPENGL_PAIR_HOST_ONLY */
#endif /* OPENGL_PAIR_HOST_ONLY || OPENGL_PAIR_INTERLEAVED_PROBE */

#endif
