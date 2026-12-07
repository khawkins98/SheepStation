/*
 *  test_ns_dwell_work.cpp -- #1166 in-dwell guest-work counter.
 *
 *  These tests drive the REAL logic in ns_dwell_work.h with a synthetic guest
 *  address space, so a PASS proves the counting rule, the base cross-check, the
 *  exit BAND, the Ticks splice and the endpoint observability control behave as
 *  the write-up claims.  They are the reason a number from this instrument may
 *  be quoted at all.
 *
 *  Every test here exists because a specific #1151/#1166 instrument failure is
 *  possible at that exact point; the comment on each says which.
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "ns_dwell_work.h"

using namespace ns_dwell_work;

static int g_fail = 0;
static int g_run  = 0;

#define CHECK(cond, what) do {                                              \
    g_run++;                                                                \
    if (!(cond)) { g_fail++;                                                \
        fprintf(stderr, "FAIL %s:%d  %s\n", __FILE__, __LINE__, (what)); }  \
} while (0)

/* ------------------------------------------------------- synthetic guest ---- */

#define GBASE 0x002c9ff0u          /* payload base: 0x002d1826 - 0x7836      */

static uint32_t g_cell1804, g_cell0570;
static uint32_t g_ticks_lo, g_ticks_hi;       /* the two words straddling $16A */
static int      g_read_fail_all;
static int      g_ticks_flip;                 /* make back-to-back reads differ */
static int      g_ticks_reads;

static int trd(uint32_t va, uint32_t *out)
{
    if (g_read_fail_all) return 0;
    if (va & 3u) return 0;
    switch (va) {
    case DW_BASECELL_A: *out = g_cell1804; return 1;
    case DW_BASECELL_B: *out = g_cell0570; return 1;
    case (DW_TICKS_ADDR & ~3u):
        g_ticks_reads++;
        *out = g_ticks_lo + (g_ticks_flip ? (uint32_t)g_ticks_reads : 0u);
        return 1;
    case ((DW_TICKS_ADDR & ~3u) + 4u): *out = g_ticks_hi; return 1;
    default: return 0;
    }
}

static void set_ticks(uint32_t t)
{
    /* Ticks is a longword at $016A: its high half sits in the word at $0168+2
     * and its low half in the word at $016C+0. */
    g_ticks_lo = (g_ticks_lo & 0xffff0000u) | (t >> 16);
    g_ticks_hi = (g_ticks_hi & 0x0000ffffu) | ((t & 0xffffu) << 16);
}

static void reset_guest(void)
{
    g_cell1804 = GBASE + DW_BASEDELTA_A;
    g_cell0570 = GBASE + DW_BASEDELTA_B;
    g_ticks_lo = g_ticks_hi = 0;
    g_read_fail_all = 0;
    g_ticks_flip = 0;
    g_ticks_reads = 0;
    set_ticks(1000);
}

/* r24 for a payload offset: the DR prefetch convention is leader + 2. */
static uint32_t R(uint32_t off) { return GBASE + off + 2u; }

/* ------------------------------------------------------------------ tests --- */

/* 1. THE BASE IS DERIVED, NOT ASSUMED -- and a single-source base is refused.
 *    A hard-coded 0x002c9ff0 would silently measure the wrong routine on any
 *    other ROM/payload placement, which is exactly the class of error the
 *    campaign's ADDRESS-CODEX exists to prevent. */
static void t_base_derivation(void)
{
    reset_guest();
    DwellWork d;
    CHECK(d.derive_base(trd), "base derives from two agreeing cells");
    CHECK(d.have_base(), "have_base after agreement");
    CHECK(d.base() == GBASE, "derived base equals the known payload base");
    CHECK(d.open_r24() == GBASE + 0x7838u, "open landmark is base+0x7836+2");

    /* Disagreement must REFUSE, not pick one. */
    reset_guest();
    g_cell0570 = GBASE + DW_BASEDELTA_B + 4u;      /* B now yields base+4 */
    DwellWork d2;
    CHECK(!d2.derive_base(trd), "disagreeing cells refuse to yield a base");
    CHECK(!d2.have_base(), "no base after disagreement");

    /* An unreadable guest must refuse too, not derive from 0. */
    reset_guest();
    g_read_fail_all = 1;
    DwellWork d3;
    CHECK(!d3.derive_base(trd), "unreadable guest refuses to yield a base");
}

/* 2. THE TICKS SPLICE.  $016A is EVEN but never longword aligned; a naive
 *    aligned read returns garbage.  The FRAMEW lane lost 87 samples to exactly
 *    this stride error on the exception frame's PC field. */
static void t_ticks_splice(void)
{
    reset_guest();
    set_ticks(0x12345678u);
    uint32_t v = 0; int cons = 0;
    CHECK(dw_read_ticks(trd, &v, &cons), "ticks read succeeds");
    CHECK(v == 0x12345678u, "ticks spliced correctly across the two words");
    CHECK(cons, "two back-to-back reads agree on a stable cell");

    /* Hazard 5.3: the same VA returning different bytes.  Must be REPORTED. */
    reset_guest();
    g_ticks_flip = 1;
    CHECK(dw_read_ticks(trd, &v, &cons), "ticks read still returns");
    CHECK(!cons, "a changing cell is flagged INCONSISTENT, not averaged");

    reset_guest();
    g_read_fail_all = 1;
    CHECK(!dw_read_ticks(trd, &v, &cons), "a refused guest read is not a 0 tick");
}

/* 3. THE DEDUP RULE -- one row per 68k instruction.  The DR presents the same
 *    68k word at the hook several times (fw_record measured factor 3).  An
 *    undeduped count would inflate our side against the oracle's and manufacture
 *    a "we do 3x the work" fidelity defect out of nothing. */
static void t_dedup(void)
{
    reset_guest();
    DwellWork d;
    d.request(true);
    d.derive_base(trd);
    d.arm(trd, 0.0);

    d.observe(R(0x7836), 1.0, 0);            /* open */
    for (int i = 0; i < 3; i++)              /* same 68k insn, 3 hook calls */
        d.observe(R(0x7838), 1.0, 0);
    for (int i = 0; i < 3; i++)
        d.observe(R(0x783a), 1.0, 0);
    d.observe(R(0x78aa), 2.0, 0);            /* close */

    CHECK(d.windows() == 1, "exactly one window recorded");
    const Window &w = d.window(0);
    CHECK(w.closed, "window closed");
    /* 0x7838, 0x783a, 0x78aa = 3 deduped fetches */
    CHECK(w.fetches == 3, "3 deduped fetches from 7 hook calls");
    CHECK(w.raw == 7, "raw hook calls counted separately as the witness");
}

/* 4. THE EXIT BAND, not one address.  This is the campaign's signature false
 *    headline: the oracle lane twice reported "the rts never executes" because
 *    +0x78f8 is fetched ZERO times run-wide at block granularity.  A window that
 *    only matched +0x78f8 would read exactly like our park. */
static void t_exit_band(void)
{
    const uint32_t *ex = dw_exit_offsets();
    for (int i = 0; i < DW_EXIT_N; i++) {
        reset_guest();
        DwellWork d;
        d.request(true); d.derive_base(trd); d.arm(trd, 0.0);
        d.observe(R(0x7836), 1.0, 0);
        d.observe(R(0x7840), 1.0, 0);
        d.observe(R(ex[i]),  2.0, 0);
        CHECK(d.windows() == 1, "band member opens exactly one window");
        CHECK(d.window(0).closed, "each exit-band member closes the window");
        CHECK(d.window(0).closed_at_off == ex[i], "closed_at names the member");
    }

    /* And a run that never reaches the band leaves the window CENSORED, not
     * silently zeroed. */
    reset_guest();
    DwellWork d;
    d.request(true); d.derive_base(trd); d.arm(trd, 0.0);
    d.observe(R(0x7836), 1.0, 0);
    for (int i = 0; i < 50; i++) d.observe(R(0x7840 + (uint32_t)i * 2u), 1.0, 0);
    CHECK(d.windows() == 1, "window opened");
    CHECK(!d.window(0).closed, "an unreached exit band leaves the window OPEN");
    CHECK(d.window(0).fetches == 50, "in-window work still counted while censored");

    /* A CENSORED window has NO ticks delta. Found by this instrument's own first
     * ladder: an unclosed window printed ticks_delta=-659, a number with no
     * referent, exactly where a reader looks for the service count. */
    char cb[8192];
    FILE *cf = fmemopen(cb, sizeof cb, "w");
    d.report(cf, "@test");
    fclose(cf);
    CHECK(strstr(cb, "the window never closed") != 0,
          "a censored window says it has no ticks delta");
    CHECK(strstr(cb, "ticks_delta") == 0,
          "and prints no delta at all, not a garbage one");
}

/* 5. OUTSIDE-PAYLOAD AND EXCURSIONS.  The oracle's transferable columns.  The
 *    excursion count is the machine-layer-FREE cross-check on the Ticks delta:
 *    it assumes no vector number, so QEMU's stub-22 fact is never carried
 *    across. */
static void t_outside_and_excursions(void)
{
    reset_guest();
    DwellWork d;
    d.request(true); d.derive_base(trd); d.arm(trd, 0.0);
    d.observe(R(0x7836), 1.0, 0);                 /* open, inside */

    const uint32_t OUT = 0xffc0e2a2u;             /* far outside the payload */
    /* two excursions, each of two outside fetches, separated by inside work */
    d.observe(OUT,        1.0, 0);
    d.observe(OUT + 4u,   1.0, 0);
    d.observe(R(0x7840),  1.0, 0);
    d.observe(OUT,        1.0, 0);
    d.observe(OUT + 4u,   1.0, 0);
    d.observe(R(0x7842),  1.0, 0);
    d.observe(R(0x78aa),  2.0, 0);

    const Window &w = d.window(0);
    CHECK(w.fetches == 7, "7 deduped fetches in window");
    CHECK(w.outside == 4, "4 of them outside the payload extent");
    CHECK(w.excursions == 2, "2 inside->outside transitions");

    /* The payload extent boundary is the authenticated one, not a guess. */
    reset_guest();
    DwellWork d2;
    d2.request(true); d2.derive_base(trd); d2.arm(trd, 0.0);
    d2.observe(R(0x7836), 1.0, 0);
    d2.observe(GBASE + DW_PAYLOAD_LEN - 2u, 1.0, 0);   /* last byte inside  */
    d2.observe(GBASE + DW_PAYLOAD_LEN + 8u, 1.0, 0);   /* first byte outside */
    d2.observe(R(0x78aa), 2.0, 0);
    CHECK(d2.window(0).outside == 1, "extent boundary classifies at 0x7c20");
}

/* 6. THE TICKS DELTA IS AN EVENT COUNT taken at BOTH endpoints, and a window
 *    that never closed must not report one.  The oracle explicitly refused to
 *    treat 71-94 ticks in 13 ms as 1.2 s of guest time. */
static void t_ticks_delta(void)
{
    reset_guest();
    DwellWork d;
    d.request(true); d.derive_base(trd); d.arm(trd, 0.0);
    set_ticks(1000);
    d.observe(R(0x7836), 1.0, 0);
    set_ticks(1077);
    d.observe(R(0x7840), 1.0, 0);
    d.observe(R(0x78aa), 2.0, 0);
    const Window &w = d.window(0);
    CHECK(w.ticks_ok && w.ticks_consistent, "both endpoints read consistently");
    CHECK(w.ticks_open == 1000 && w.ticks_close == 1077, "delta is 77 services");
}

/* 7. THE ENDPOINT OBSERVABILITY CONTROL.  A never-closed window is evidence of a
 *    long dwell ONLY if the exit band was observable in that run.  The control
 *    is run-wide and window-independent, so it can distinguish the two. */
static void t_endpoint_control(void)
{
    reset_guest();
    DwellWork d;
    d.request(true); d.derive_base(trd); d.arm(trd, 0.0);
    /* exit-band traffic BEFORE any window opens: run-wide, window-independent */
    d.observe(R(0x78f0), 0.5, 0);
    d.observe(R(0x7836), 1.0, 0);
    d.observe(R(0x7840), 1.0, 0);

    char buf[8192];
    FILE *f = fmemopen(buf, sizeof buf, "w");
    CHECK(f != 0, "fmemopen");
    d.report(f, "@test");
    fclose(f);
    CHECK(strstr(buf, "CONTROL exit-band per member run-wide") != 0,
          "per-member control is printed");
    CHECK(strstr(buf, "+78f0:1") != 0,
          "a band member observed OUTSIDE the window is still counted run-wide");
    CHECK(strstr(buf, "OPEN-AT-EXIT") != 0, "censored window is labelled");
    CHECK(strstr(buf, "CENSORED") != 0, "censoring is stated, not implied");
}

/* 8. AN UNARMED / BASELESS INSTRUMENT RENDERS AS NON-MEASUREMENT.  The zero
 *    rule: a zero from a blind lane is a non-measurement, and this campaign
 *    produced six false "never happened" verdicts in one night from exactly
 *    that confusion. */
static void t_non_measurement(void)
{
    reset_guest();
    DwellWork d;
    d.request(false);                       /* nobody asked for it */
    /* never armed, never derived */
    d.observe(R(0x7836), 1.0, 0);
    d.observe(R(0x78aa), 2.0, 0);
    CHECK(d.windows() == 0, "an unarmed instrument opens no window");

    char buf[8192];
    FILE *f = fmemopen(buf, sizeof buf, "w");
    d.report(f, "@test");
    fclose(f);
    CHECK(strstr(buf, "NOT-REQUESTED") != 0,
          "a run that never asked says so in one line");
    CHECK(strstr(buf, "that is not a 0") != 0,
          "and says explicitly that silence is not a zero");

    /* REQUESTED but never able to derive a base: this one MUST print the full
     * receipt with NON-MEASUREMENT verdicts, because a reader could otherwise
     * mistake it for "the guest never reached the unmask". */
    reset_guest();
    g_read_fail_all = 1;
    DwellWork d2;
    d2.request(true);
    CHECK(!d2.derive_base(trd), "base cannot be derived from a dead reader");
    d2.refuse("payload base never derivable ([$1804]/[$0570] unreadable)");
    d2.observe(R(0x7836), 1.0, 0);
    d2.observe(R(0x78aa), 2.0, 0);
    CHECK(d2.windows() == 0, "no window without a base");
    char b2[8192];
    FILE *f2 = fmemopen(b2, sizeof b2, "w");
    d2.report(f2, "@test");
    fclose(f2);
    CHECK(strstr(b2, "UNARMABLE") != 0, "a refused arm is LOUD");
    CHECK(strstr(b2, "NON-MEASUREMENT") != 0,
          "its controls render as NON-MEASUREMENT, never as 0");
    CHECK(strstr(b2, "armed=0") != 0, "the receipt states it was not armed");
}

/* 9. LANE DELTAS are a WINDOW DELTA of the sibling counter, never a run total,
 *    and are never summed with fetches (different units). */
static void t_lane_deltas(void)
{
    reset_guest();
    DwellWork d;
    d.request(true); d.derive_base(trd); d.arm(trd, 0.0);
    uint64_t lanes[DW_LANES] = { 100, 200, 300, 400 };
    d.observe(R(0x7836), 1.0, lanes);
    lanes[0] = 111; lanes[1] = 250; lanes[2] = 333; lanes[3] = 444;
    d.observe(R(0x7840), 1.0, lanes);
    d.observe(R(0x78aa), 2.0, lanes);
    const Window &w = d.window(0);
    CHECK(w.lanes_have, "lane snapshot taken");
    CHECK(w.lanes_close[0] - w.lanes_open[0] == 11, "legacy-blocks delta");
    CHECK(w.lanes_close[2] - w.lanes_open[2] == 33, "arena-insn delta");

    char buf[8192];
    FILE *f = fmemopen(buf, sizeof buf, "w");
    d.report(f, "@test");
    fclose(f);
    CHECK(strstr(buf, "arena-insn=33") != 0, "the window delta is what is printed");
    CHECK(strstr(buf, "NOT summable with fetches") != 0,
          "the units warning travels with the number");
}

/* 10. MULTIPLE WINDOWS.  The unmask can be reached more than once; each gets its
 *     own record, and the count of opens is reported even past the cap so a
 *     truncated record set cannot read as "it only happened N times". */
static void t_multiple_windows(void)
{
    reset_guest();
    DwellWork d;
    d.request(true); d.derive_base(trd); d.arm(trd, 0.0);
    for (int i = 0; i < DW_MAX_WINDOWS + 3; i++) {
        d.observe(R(0x7836), (double)i, 0);
        d.observe(R(0x7840), (double)i, 0);
        d.observe(R(0x78aa), (double)i + 0.5, 0);
        d.observe(R(0x5000), (double)i, 0);      /* leave, so the next open is fresh */
    }
    CHECK(d.windows() == DW_MAX_WINDOWS, "records are capped");

    char buf[16384];
    FILE *f = fmemopen(buf, sizeof buf, "w");
    d.report(f, "@test");
    fclose(f);
    CHECK(strstr(buf, "windows_opened=11") != 0,
          "the TRUE open count is reported even when records are capped");
}

int main(void)
{
    t_base_derivation();
    t_ticks_splice();
    t_dedup();
    t_exit_band();
    t_outside_and_excursions();
    t_ticks_delta();
    t_endpoint_control();
    t_non_measurement();
    t_lane_deltas();
    t_multiple_windows();

    printf("test_ns_dwell_work: %d checks, %d failures\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
