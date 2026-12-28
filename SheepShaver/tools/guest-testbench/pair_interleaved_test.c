/* Host-compiled unit test for opengl_pair_probe.h's interleaved state machine.
 * Exercises A0/B0 -> A1/B0 -> A1/B1 -> A1/B2 -> A2/B2 and proves delaying the
 * first update fails at step 1 even when the final pair A2/B2 agrees. */
#define OPENGL_PAIR_HOST_ONLY
#include "opengl_pair_probe.h"

#include <stdio.h>
#include <string.h>

typedef struct FakePair {
    PairRgb ports[2];
    int cross_bleed_on_right;
    int drop_left_swap_after_prime;
    int swap_events;
    int read_events;
    int first_left_read_before_right1;
    char order[64];
    size_t order_len;
} FakePair;

static void note_event(FakePair *f, char c)
{
    if (f->order_len + 1 < sizeof(f->order)) {
        f->order[f->order_len++] = c;
        f->order[f->order_len] = '\0';
    }
}

static int fake_swap(void *raw, unsigned port, PairRgb color)
{
    FakePair *f = (FakePair *)raw;
    if (f->drop_left_swap_after_prime && port == 0 && f->swap_events >= 2) {
        note_event(f, 'x');
        ++f->swap_events;
        return 1;
    }
    f->ports[port] = color;
    if (f->cross_bleed_on_right && port == 1)
        f->ports[0] = color;
    note_event(f, port == 0 ? 'L' : 'R');
    ++f->swap_events;
    return 1;
}

static PairRgb fake_read(void *raw, unsigned port)
{
    FakePair *f = (FakePair *)raw;
    note_event(f, port == 0 ? 'l' : 'r');
    if (port == 0 && f->swap_events == 3)
        f->first_left_read_before_right1 = 1;
    ++f->read_events;
    return f->ports[port];
}

int main(void)
{
    /* 1. Normal run: all 5 steps pass, left is checked before right1 swap. */
    FakePair ok_ctx;
    memset(&ok_ctx, 0, sizeof(ok_ctx));
    PairProbeOps ops = {&ok_ctx, fake_swap, fake_read, NULL};
    PairInterleavedResult r = run_window_pair_interleaved(&ops, 0);
    if (!r.ok || r.failed_step != -1 || !r.final_pair_agreed ||
        !ok_ctx.first_left_read_before_right1) {
        fprintf(stderr, "FAIL: normal interleaved run failed\n");
        return 1;
    }
    /* Exact event sequence:
     * step 0: L R l r  (A0/B0)
     * step 1: L l r    (A1/B0 -- left checked BEFORE right swapped to B1!)
     * step 2: R l r    (A1/B1)
     * step 3: R l r    (A1/B2)
     * step 4: L l r    (A2/B2) */
    if (strcmp(ok_ctx.order, "LRlrLlrRlrRlrLlr") != 0) {
        fprintf(stderr, "FAIL: unexpected order '%s'\n", ok_ctx.order);
        return 1;
    }

    /* 2. Negative control: delay first update (A1) while final A2/B2 agrees. */
    FakePair neg_ctx;
    memset(&neg_ctx, 0, sizeof(neg_ctx));
    ops.ctx = &neg_ctx;
    r = run_window_pair_interleaved(&ops, 1);
    if (r.ok || r.failed_step != 1 || !r.final_pair_agreed) {
        fprintf(stderr, "FAIL: delayed first update not caught (ok=%d step=%d final=%d)\n",
                r.ok, r.failed_step, r.final_pair_agreed);
        return 1;
    }

    /* 3. Cross-window bleed mutant: swapping right overwrites left. */
    FakePair bleed_ctx;
    memset(&bleed_ctx, 0, sizeof(bleed_ctx));
    bleed_ctx.cross_bleed_on_right = 1;
    ops.ctx = &bleed_ctx;
    r = run_window_pair_interleaved(&ops, 0);
    if (r.ok || r.failed_step != 0) {
        fprintf(stderr, "FAIL: cross-window bleed not caught (ok=%d step=%d)\n",
                r.ok, r.failed_step);
        return 1;
    }

    /* 4. Unapplied left swap after prime: step 1 catches stale A0, step 4 fails A2. */
    FakePair drop_ctx;
    memset(&drop_ctx, 0, sizeof(drop_ctx));
    drop_ctx.drop_left_swap_after_prime = 1;
    ops.ctx = &drop_ctx;
    r = run_window_pair_interleaved(&ops, 0);
    if (r.ok || r.failed_step != 1 || r.final_pair_agreed) {
        fprintf(stderr, "FAIL: dropped left swap not caught (ok=%d step=%d final=%d)\n",
                r.ok, r.failed_step, r.final_pair_agreed);
        return 1;
    }

    printf("PAIR-INTERLEAVED-UNIT PASS order=%s negctrl=step1-fail-final-agreed\n", ok_ctx.order);
    return 0;
}
