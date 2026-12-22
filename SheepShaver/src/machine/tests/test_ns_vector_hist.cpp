/*
 *  test_ns_vector_hist.cpp -- #1166 per-vector interrupt histogram.
 *
 *  These tests drive the REAL logic in ns_vector_hist.h with a synthetic guest,
 *  so a PASS proves the stub->vector arithmetic, the window endpoints, the
 *  pre/in/post partition, the log-time binning and every NON-MEASUREMENT
 *  rendering behave as the write-up claims.  They are the reason a vector number
 *  from this instrument may be quoted at all.
 *
 *  Each test names the specific instrument failure it exists to prevent.
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "ns_vector_hist.h"
#include "ns_dwell_work.h"          /* to pin the two lanes' endpoints EQUAL */

using namespace ns_vector_hist;

static int g_fail = 0;
static int g_run  = 0;

#define CHECK(cond, what) do {                                              \
    g_run++;                                                                \
    if (!(cond)) { g_fail++;                                                \
        fprintf(stderr, "FAIL %s:%d  %s\n", __FILE__, __LINE__, (what)); }  \
} while (0)

#define GBASE 0x002c9ff0u

static uint32_t g_cell1804, g_cell0570;
static int      g_read_fail_all;
static int      g_table_corrupt;
static uint32_t g_ticks;      /* make one VBR slot point somewhere else */

static int trd(uint32_t va, uint32_t *out)
{
    if (g_read_fail_all) return 0;
    if (va & 3u) return 0;
    if (va == VH_BASECELL_A) { *out = g_cell1804; return 1; }
    if (va == VH_BASECELL_B) { *out = g_cell0570; return 1; }
    /* ptch 420's installed VBR table: slot i holds the stub for vector i. */
    if (va >= GBASE + VH_VBR_TABLE && va < GBASE + VH_VBR_TABLE + 4u * VH_NSTUB) {
        const uint32_t i = (va - (GBASE + VH_VBR_TABLE)) / 4u;
        *out = GBASE + VH_STUB_FIRST + VH_STUB_STRIDE * i;
        if (g_table_corrupt && i == 25) *out = 0xdeadbeefu;
        return 1;
    }
    /* low-memory vector longwords: a recognisable synthetic handler per vector */
    if (va < 4u * VH_NSTUB) { *out = 0x40000000u + va; return 1; }
    /* the two aligned words straddling Ticks at $016A, so the cadence block has
     * something to read (the value advances one per read, which is enough to
     * prove the four sample points are taken and rendered) */
    if (va == 0x168u) { *out = (g_ticks & 0xffffu); return 1; }   /* STABLE: two back-to-back reads must agree, or dw_read_ticks flags INCONSISTENT */
    if (va == 0x16cu) { *out = 0; return 1; }
    return 0;
}

static void reset_guest(void)
{
    g_cell1804 = GBASE + VH_BASEDELTA_A;
    g_cell0570 = GBASE + VH_BASEDELTA_B;
    g_read_fail_all = 0;
    g_table_corrupt = 0;
    g_ticks = 0;
}

/* r24 for a payload offset: the DR prefetch convention is leader + 2. */
static uint32_t R(uint32_t off) { return GBASE + off + 2u; }
/* r24 at the leader of the stub for vector v. */
static uint32_t RV(int v) { return R((uint32_t)(VH_STUB_FIRST + VH_STUB_STRIDE * v)); }

static void render(VectorHist &h, char *buf, size_t n, double now)
{
    FILE *f = fmemopen(buf, n, "w");
    h.report(f, "@test", now);
    fclose(f);
}

static VectorHist *fresh(void)
{
    reset_guest();
    VectorHist *h = new VectorHist();
    h->request(true);
    h->derive_base(trd);
    h->arm(0.0, 0.0, trd);
    return h;
}

/* ------------------------------------------------------------------ tests --- */

/* 1. THE STUB ARITHMETIC IS THE WHOLE CLAIM.  If stub index != vector number the
 *    instrument names the wrong interrupt while looking perfectly healthy -- a
 *    DOMAIN error, the class no liveness witness can catch (three of the six
 *    #1151 instrument failures were exactly this).  The builder writes 64
 *    longwords with pre-decrement from 0x46a0, so vector i's table slot is
 *    +0x45a0+4i and its stub is +0x46a2+6i; both are pinned here. */
static void t_stub_arithmetic(void)
{
    CHECK(VH_VBR_TABLE + 4 * VH_NSTUB == 0x46a0,
          "the VBR table ends where the builder's rounded-down a0 starts");
    CHECK(VH_STUB_FIRST + VH_STUB_STRIDE * VH_NSTUB == 0x4822,
          "64 six-byte stubs end exactly at the lea target 0x4822");
    CHECK(VH_STUB_FIRST - VH_VBR_TABLE == 4 * VH_NSTUB + 2,
          "the stub area begins two bytes past the end of the table");

    reset_guest();
    VectorHist h;
    h.request(true);
    CHECK(h.derive_base(trd), "base derives from two agreeing cells");
    CHECK(h.base() == GBASE, "derived base equals the known payload base");
    CHECK(h.stub_r24(0) == GBASE + 0x46a2u + 2u, "vector 0 stub leader");
    CHECK(h.stub_r24(25) == GBASE + 0x46a2u + 25u * 6u + 2u, "vector 25 stub leader");
    CHECK(h.stub_r24(63) == GBASE + 0x481cu + 2u, "vector 63 is the LAST stub");
}

/* 2. THE TWO LANES MUST SCORE THE SAME INTERVAL, or their counts cannot
 *    adjudicate each other -- which is the entire reason this lane is armed
 *    alongside the dwell lane rather than replacing it. */
static void t_endpoints_match_dwell_lane(void)
{
    CHECK((int)VH_OFF_UNMASK == (int)ns_dwell_work::DW_OFF_UNMASK,
          "the unmask landmark is identical in both lanes");
    CHECK((int)VH_PAYLOAD_LEN == (int)ns_dwell_work::DW_PAYLOAD_LEN,
          "the payload extent is identical in both lanes");
    CHECK(VH_EXIT_N == ns_dwell_work::DW_EXIT_N, "same number of exit-band members");
    int same = 1;
    for (int i = 0; i < VH_EXIT_N; i++)
        if (vh_exit_offsets()[i] != ns_dwell_work::dw_exit_offsets()[i]) same = 0;
    CHECK(same, "the exit BAND is member-for-member identical in both lanes");
    CHECK((int)VH_BASECELL_A == (int)ns_dwell_work::DW_BASECELL_A &&
          (int)VH_BASECELL_B == (int)ns_dwell_work::DW_BASECELL_B,
          "both lanes derive the base from the same two cells");
}

/* 3. A DISAGREEING OR UNREADABLE BASE NEVER ARMS.  A single-source base would be
 *    a forge waiting to happen, and a base derived from 0 would point the whole
 *    histogram at low memory. */
static void t_base_refusal(void)
{
    reset_guest();
    g_cell0570 = GBASE + VH_BASEDELTA_B + 4u;
    VectorHist h;
    CHECK(!h.derive_base(trd), "disagreeing cells refuse to yield a base");
    CHECK(!h.have_base(), "no base after disagreement");

    reset_guest();
    g_read_fail_all = 1;
    VectorHist h2;
    CHECK(!h2.derive_base(trd), "an unreadable guest refuses, it does not derive 0");
}

/* 4. ONE ROW PER 68k INSTRUCTION.  The DR presents the same word at the hook
 *    several times; without dedup one exception dispatch would be counted three
 *    times and the histogram would report a fabricated burst. */
static void t_dedup(void)
{
    VectorHist *h = fresh();
    h->observe(R(0x7836), 0.0);        /* open */
    for (int i = 0; i < 5; i++) h->observe(RV(25), 0.001);   /* same r24 five times */
    h->observe(R(0x5000), 0.002);
    h->observe(R(0x78aa), 0.003);      /* close */
    char b[65536]; render(*h, b, sizeof b, 1.0);
    CHECK(strstr(b, "in-window=1 ") != 0, "five identical hook calls are ONE service");
    CHECK(strstr(b, "vec 25") != 0, "the vector is named");
    delete h;
}

/* 5. MID-STUB WORDS ARE NOT LEADERS.  A stub is six bytes, so it contains two
 *    non-leader words; counting them would inflate every service threefold AND
 *    attribute them to neighbouring vectors -- a false histogram, not a false
 *    total.  This is the r24-extension-word failure in its own clothes. */
static void t_mid_stub_words_rejected(void)
{
    VectorHist *h = fresh();
    h->observe(R(0x7836), 0.0);
    h->observe(R(VH_STUB_FIRST + 6 * 25 + 2), 0.001);   /* second word of stub 25 */
    h->observe(R(VH_STUB_FIRST + 6 * 25 + 4), 0.002);   /* third  word of stub 25 */
    h->observe(R(0x78aa), 0.003);
    char b[65536]; render(*h, b, sizeof b, 1.0);
    CHECK(strstr(b, "vec 25") == 0, "mid-stub words are NOT counted as vector 25");
    CHECK(strstr(b, "totals run=0 ") != 0, "and are not counted as any vector");
    CHECK(strstr(b, "BOUNDED negative") != 0,
          "an all-zero histogram renders as a bounded negative, never a bare 0");
    delete h;
}

/* 6. THE PRE / IN-WINDOW / POST PARTITION IS THE BACKLOG-VS-ARRIVALS TEST.  If a
 *    service landed in the wrong bucket the arrival background -- the refill term
 *    the margin model has never had -- would be wrong by construction. */
static void t_partition(void)
{
    VectorHist *h = fresh();
    h->observe(RV(25), 0.10);          /* pre */
    h->observe(R(0x1000), 0.11);
    h->observe(RV(25), 0.20);          /* pre */
    h->observe(R(0x1000), 0.21);
    h->observe(R(0x7836), 0.30);       /* open, gap_before = 0.10 s */
    h->observe(RV(25), 0.31);
    h->observe(R(0x1000), 0.32);
    h->observe(RV(26), 0.33);
    h->observe(R(0x78aa), 0.40);       /* close, dwell = 0.10 s */
    h->observe(RV(25), 0.50);          /* post */
    char b[65536]; render(*h, b, sizeof b, 1.0);
    CHECK(strstr(b, "vec 25") && strstr(b, "run=4 pre=2 in-window=1 post=1") != 0,
          "vector 25 partitions 2 pre / 1 in-window / 1 post");
    CHECK(strstr(b, "totals run=5 pre=2 in-window=2 post=1") != 0,
          "the totals partition exactly, with no service lost or double counted");
    CHECK(strstr(b, "HOLD-OFF gap before the unmask = 0.100000 s") != 0,
          "the hold-off gap is the interval from the last pre service to the unmask");
    CHECK(strstr(b, "distinct_vectors=2") != 0, "two distinct vectors are reported");
    delete h;
}

/* 7. A CENSORED WINDOW HAS NO RATE.  The sibling lane's own measured defect was
 *    printing ticks_delta = -659 for a window that never closed: a number with no
 *    referent in the exact place a reader looks for the service count.  A
 *    never-closed window here must refuse the split, not divide by a guess. */
static void t_censored_window(void)
{
    VectorHist *h = fresh();
    h->observe(RV(25), 0.10);
    h->observe(R(0x1000), 0.11);
    h->observe(R(0x7836), 0.20);
    for (int i = 0; i < 4; i++) {
        h->observe(RV(25), 0.30 + 0.01 * i);
        h->observe(R(0x1000), 0.305 + 0.01 * i);
    }
    char b[65536]; render(*h, b, sizeof b, 9.0);      /* never closed */
    CHECK(strstr(b, "WINDOW CENSORED") != 0, "an unclosed window says so");
    CHECK(strstr(b, "NO backlog/arrival") != 0, "and refuses the split");
    CHECK(strstr(b, "in-window rate=") == 0, "no in-window rate is printed at all");
    CHECK(strstr(b, "OPEN-AT-EXIT (CENSORED)") != 0, "the window state says CENSORED");
    delete h;
}

/* 8. A WINDOW THAT NEVER OPENED IS NOT A DWELL MEASUREMENT.  Reporting the
 *    run-wide histogram as if it were in-window would be the campaign's
 *    signature scope-widening error in instrument form. */
static void t_window_never_opened(void)
{
    VectorHist *h = fresh();
    for (int i = 0; i < 3; i++) { h->observe(RV(25), 0.1 * i); h->observe(R(0x1000), 0.1 * i + 0.01); }
    char b[65536]; render(*h, b, sizeof b, 1.0);
    CHECK(strstr(b, "WINDOW NEVER OPENED") != 0, "the unmask was never observed, and it says so");
    CHECK(strstr(b, "Nothing here is about the dwell") != 0, "and it scopes the histogram");
    CHECK(strstr(b, "run=3 pre=3 in-window=0 post=0") != 0,
          "the run-wide histogram is still reported, correctly labelled pre");
    delete h;
}

/* 9. THE ZERO RULE.  With no dispatch observed at all, no per-vector count may be
 *    printed -- the witness is the only honest output. */
static void t_zero_rule(void)
{
    reset_guest();
    VectorHist h;
    h.request(true);
    h.derive_base(trd);
    h.arm(0.0, 0.0, trd);
    char b[65536]; render(h, b, sizeof b, 1.0);
    CHECK(strstr(b, "NO VECTOR HISTOGRAM") != 0,
          "a dead site renders as NON-MEASUREMENT, not as a vector count of 0");
    CHECK(strstr(b, "per-vector (only non-zero rows") == 0,
          "and prints no per-vector table at all");
}

/* 10. AN UNREQUESTED INSTRUMENT PRINTS ITS RECEIPT AND STOPS.  Silence is never
 *     success, but a full receipt of zeros on every boot would train readers to
 *     skip the line that matters. */
static void t_not_requested(void)
{
    reset_guest();
    VectorHist h;
    h.request(false);
    char b[65536]; render(h, b, sizeof b, 1.0);
    CHECK(strstr(b, "NOT-REQUESTED") != 0, "an unrequested instrument still emits a receipt");
    CHECK(strstr(b, "[VECHIST] @test armed=") == 0, "and prints nothing else");
}

/* 11. THE LOG-TIME BINS ARE THE SHAPE TEST.  A drained backlog piles into the
 *     early bins; steady arrivals spread with roughly constant per-bin rate.  If
 *     the binning were wrong the whole backlog-vs-refill answer would be. */
static void t_bins(void)
{
    CHECK(vh_bin_of(0.0000) == 0, "0 ms lands in bin 0");
    CHECK(vh_bin_of(0.0009) == 0, "0.9 ms lands in bin 0");
    CHECK(vh_bin_of(0.0010) == 1, "1 ms opens bin 1");
    CHECK(vh_bin_of(0.0019) == 1, "1.9 ms is still bin 1");
    CHECK(vh_bin_of(0.0020) == 2, "2 ms opens bin 2");
    CHECK(vh_bin_of(0.0040) == 3, "4 ms opens bin 3");
    CHECK(vh_bin_of(0.6) == vh_bin_of(0.9), "600 ms and 900 ms share the [512,1024) ms bin");
    CHECK(vh_bin_of(1.1) != vh_bin_of(0.9), "1100 ms crosses into the [1024,2048) ms bin");
    CHECK(vh_bin_of(1e9) == VH_NBIN - 1, "an absurd dt saturates in the tail bin");
    CHECK(vh_bin_lo_ms(1) == 1.0 && vh_bin_hi_ms(1) == 2.0, "bin 1 is [1,2) ms");
    CHECK(vh_bin_lo_ms(3) == 4.0 && vh_bin_hi_ms(3) == 8.0, "bin 3 is [4,8) ms");
    CHECK(vh_bin_hi_ms(VH_NBIN - 1) == 0.0, "the tail bin is open-ended");

    /* Front-loaded: every service inside the first millisecond. */
    VectorHist *h = fresh();
    h->observe(R(0x7836), 0.0);
    for (int i = 0; i < 20; i++) {
        h->observe(RV(25), 0.00001 * i);
        h->observe(R(0x1000 + i * 4), 0.00001 * i + 0.000001);
    }
    h->observe(R(0x78aa), 1.0);
    char b[65536]; render(*h, b, sizeof b, 2.0);
    CHECK(strstr(b, "TIME PROFILE") != 0, "the time profile is printed");
    CHECK(strstr(b, "[    0.000,    1.000) ms  n=20") != 0,
          "a front-loaded burst lands entirely in the first bin");
    delete h;
}

/* 12. THE FIRST-N VERBATIM LIST is what lets a reader check the aggregate by
 *     hand -- the cheap defence against an aggregation bug that a total hides. */
static void t_samples(void)
{
    VectorHist *h = fresh();
    h->observe(R(0x7836), 0.0);
    h->observe(RV(25), 0.001); h->observe(R(0x1000), 0.0011);
    h->observe(RV(26), 0.002); h->observe(R(0x1000), 0.0021);
    h->observe(R(0x78aa), 0.003);
    char b[65536]; render(*h, b, sizeof b, 1.0);
    CHECK(strstr(b, "first 2 in-window services") != 0, "the verbatim list is printed");
    CHECK(strstr(b, "25@1.000 26@2.000") != 0, "with vector and dt in ms, in order");
    delete h;
}

/* 13. VECTOR NAMES ARE 68k ARCHITECTURE, not a claim about our machine.  A
 *     reader must never have to look up a bare number, and the names must be
 *     right or the write-up inherits the error. */
static void t_vector_names(void)
{
    CHECK(strcmp(vh_vector_name(2), "bus error") == 0, "vector 2 is bus error");
    CHECK(strcmp(vh_vector_name(10), "line 1010 emulator (A-trap)") == 0, "vector 10 is A-trap");
    CHECK(strcmp(vh_vector_name(24), "spurious interrupt") == 0, "vector 24 is spurious");
    CHECK(strcmp(vh_vector_name(25), "level 1 autovector") == 0, "vector 25 is level 1");
    CHECK(strcmp(vh_vector_name(26), "level 2 autovector") == 0, "vector 26 is level 2");
    CHECK(strcmp(vh_vector_name(31), "level 7 autovector (NMI)") == 0, "vector 31 is NMI");
    CHECK(strcmp(vh_vector_name(20), "reserved (16-23)") == 0, "vector 20 is reserved");
    CHECK(strcmp(vh_vector_name(32), "TRAP #0-15") == 0, "vector 32 is TRAP #0");
}

/* 14. A SECOND UNMASK MUST BE COUNTED, NOT SILENT.  Only the first window is
 *     scored (the oracle has no counterpart for a later one), but a run with two
 *     opens is a different run and the reader has to be able to see that. */
static void t_second_open_counted(void)
{
    VectorHist *h = fresh();
    h->observe(R(0x7836), 0.0);
    h->observe(RV(25), 0.001); h->observe(R(0x1000), 0.0011);
    h->observe(R(0x78aa), 0.002);
    h->observe(R(0x1000), 0.003);
    h->observe(R(0x7836), 0.004);          /* a SECOND unmask */
    h->observe(RV(26), 0.005); h->observe(R(0x1000), 0.0051);
    char b[65536]; render(*h, b, sizeof b, 1.0);
    CHECK(strstr(b, "windows_opened=2") != 0, "a second unmask is counted");
    CHECK(strstr(b, "window_state=CLOSED") != 0, "the scored window stays the first one");
    CHECK(strstr(b, "run=1 pre=0 in-window=0 post=1") != 0,
          "services after the first close are POST, not silently in-window");
    delete h;
}

/* 15. THE INSTALL CONTROL bounds the histogram's blindness: if ptch 420's VBR was
 *     never installed, a zero histogram says nothing about interrupts. */
static void t_install_control(void)
{
    VectorHist *h = fresh();
    h->observe(R(VH_OFF_INSTALL), 0.0);
    h->observe(R(0x1000), 0.001);
    char b[65536]; render(*h, b, sizeof b, 1.0);
    CHECK(strstr(b, "CONTROL VBR install +0x459a = 1 ") != 0,
          "executing movec %a0,%vbr is observed and reported");
    delete h;
}

/* 16. THE LIVE VBR-TABLE CHECK IS THE LABEL'S ONLY WARRANT.  Every claim this
 *     lane makes is a vector NAME, and the name rests on "table slot i holds stub
 *     i" -- which comes from a static listing.  A listing is not an oracle for a
 *     running guest.  If the guest disagrees the labels must be declared void, in
 *     the same receipt, or the write-up inherits a silent domain error. */
static void t_live_table_check(void)
{
    VectorHist *h = fresh();
    h->observe(R(0x7836), 0.0);
    h->observe(RV(25), 0.001); h->observe(R(0x1000), 0.0011);
    h->observe(R(0x78aa), 0.002);
    char b[65536]; render(*h, b, sizeof b, 1.0);
    CHECK(strstr(b, "VBR-TABLE LIVE CHECK") != 0, "the live check is printed");
    CHECK(strstr(b, "AGREE") != 0, "an agreeing slot is reported AGREE");
    CHECK(strstr(b, "checked=1 agree=1 refused=0") != 0, "the tally is exact");
    CHECK(strstr(b, "every vector that fired IN-WINDOW is live-confirmed") != 0,
          "a fully agreeing table confirms the labels the answer rests on");
    CHECK(strstr(b, "in-window-vectors checked=1 agree=1") != 0,
          "and the in-window tally is exact");
    CHECK(strstr(b, "low-mem [0x64] = 0x40000064") != 0,
          "vector 25 forwards through low-mem 0x64, and the handler is named");
    delete h;

    /* A guest that disagrees must VOID the labels, not print them anyway. */
    reset_guest();
    g_table_corrupt = 1;
    VectorHist *h2 = new VectorHist();
    h2->request(true); h2->derive_base(trd); h2->arm(0.0, 0.0, trd);
    h2->observe(R(0x7836), 0.0);
    h2->observe(RV(25), 0.001); h2->observe(R(0x1000), 0.0011);
    h2->observe(R(0x78aa), 0.002);
    char c[65536]; render(*h2, c, sizeof c, 1.0);
    CHECK(strstr(c, "*** MISMATCH ***") != 0, "a disagreeing slot is called out");
    CHECK(strstr(c, "AT LEAST ONE IN-WINDOW VECTOR IS NOT CONFIRMED") != 0,
          "and the label of a re-pointed in-window vector is declared unquotable");
    CHECK(strstr(c, "RE-POINTED that vector away") != 0,
          "with the reason named: the GUEST moved it, the instrument did not fail");
    CHECK(strstr(c, "is live-confirmed") == 0, "the confirmation is NOT printed");
    delete h2;
}

/* 17. WORDS PER LEADER IS THE UNDERCOUNT CHECK.  The oracle counted stub WORDS
 *     and divided by three to reach its exception count (213/3 = 71 = its Ticks
 *     delta).  Counting leaders is the same quantity only if the DR really
 *     presents all three words; the ratio is printed so that assumption is
 *     visible rather than load-bearing and silent. */
static void t_words_per_leader(void)
{
    VectorHist *h = fresh();
    h->observe(R(0x7836), 0.0);
    /* one exception, all three words of stub 26 presented */
    h->observe(R(VH_STUB_FIRST + 6 * 26 + 0), 0.001);
    h->observe(R(VH_STUB_FIRST + 6 * 26 + 2), 0.0011);
    h->observe(R(VH_STUB_FIRST + 6 * 26 + 4), 0.0012);
    h->observe(R(0x1000), 0.002);
    h->observe(R(0x78aa), 0.003);
    char b[65536]; render(*h, b, sizeof b, 1.0);
    CHECK(strstr(b, "in-window=1 post=0 words=3 words_per_leader=3.00") != 0,
          "three words and one leader render as a 3.00 ratio");
    delete h;

    /* Leader only: the ratio says 1.00, which is the tell that the DR is NOT
     * re-presenting the rest of the stub -- information, not an error. */
    VectorHist *h2 = fresh();
    h2->observe(R(0x7836), 0.0);
    h2->observe(RV(26), 0.001);
    h2->observe(R(0x1000), 0.002);
    h2->observe(R(0x78aa), 0.003);
    char c[65536]; render(*h2, c, sizeof c, 1.0);
    CHECK(strstr(c, "words=1 words_per_leader=1.00") != 0,
          "a leader-only presentation renders as a 1.00 ratio");
    delete h2;
}

/* 18. THE PRE-WINDOW RATE'S DENOMINATOR IS THE OBSERVABLE INTERVAL.  MEASURED on
 *     this lane's own smoke boot: seven pre-window services inside 342 us gave
 *     "17,544/s" when divided by first-to-last, a number with no referent as a
 *     background rate, printed in the exact place a reader looks for the refill
 *     term.  arm..open is the interval a pre-window service could have been seen
 *     in, and it is what the rate is divided by. */
static void t_pre_rate_denominator(void)
{
    VectorHist *h = fresh();                 /* armed at t = 0 */
    h->observe(RV(26), 1.000);
    h->observe(R(0x1000), 1.0001);
    h->observe(RV(26), 1.001);
    h->observe(R(0x1000), 1.0011);
    h->observe(R(0x7836), 3.000);            /* open at t = 3: arm..open = 3 s */
    h->observe(RV(26), 3.001);
    h->observe(R(0x1000), 3.002);
    h->observe(R(0x78aa), 3.100);
    char b[65536]; render(*h, b, sizeof b, 10.0);
    CHECK(strstr(b, "pre n=2 over 3.000000 s") != 0,
          "the pre denominator is arm..open, not first-service..last-service");
    CHECK(strstr(b, "the services themselves spanned 0.001000 s") != 0,
          "and the burst span is printed for contrast, clearly labelled");
    CHECK(strstr(b, "-> 0.7/s") != 0, "2 services over 3 s is 0.7/s, not 1000/s");
    delete h;
}

/* 19. THE TICKS CADENCE BLOCK exists because the two lanes count services by
 *     different rules and MEASURABLY disagree.  Sampling $016A at arm, open,
 *     close and report is what lets a reader see whether $016A advances at the
 *     guest's own interrupt cadence at all -- without it, a disagreement between
 *     "Ticks delta" and "dispatches observed" has no adjudicator and the campaign
 *     would be free to pick whichever supported its story. */
static void t_ticks_cadence(void)
{
    VectorHist *h = fresh();
    h->observe(R(0x7836), 1.0);
    h->observe(RV(26), 1.001); h->observe(R(0x1000), 1.002);
    h->observe(R(0x78aa), 1.100);
    h->observe(R(0x1000), 2.000);
    char b[65536]; render(*h, b, sizeof b, 3.0);
    CHECK(strstr(b, "TICKS ($016A) cadence: arm=ok open=ok close=ok report=ok") != 0,
          "all four Ticks sample points are taken and their status reported");
    CHECK(strstr(b, "arm..open   Ticks") != 0, "the pre-window cadence is printed");
    CHECK(strstr(b, "IN-WINDOW   Ticks") != 0, "the in-window cadence is printed");
    CHECK(strstr(b, "Ticks per dispatch") != 0,
          "and the Ticks-per-dispatch ratio, which is the adjudicator itself");
    CHECK(strstr(b, "close..end  Ticks") != 0, "the post-window cadence is printed");
    delete h;
}

/* 20. THE BACKLOG BOUND MUST BE COMPUTED WITH THE RATE ITS OWN LABEL NAMES.
 *     MEASURED DEFECT in this instrument's first ladder: the line read "backlog
 *     UPPER BOUND at the background rate" and computed with the PRE rate, two
 *     lines after the report had declared the POST rate to be the background it
 *     quotes -- a bound two orders of magnitude out with the right label on it,
 *     in the exact place a reader decides backlog versus refill.  Both rates are
 *     now printed and each is named. */
static void t_backlog_bound_names_its_rate(void)
{
    VectorHist *h = fresh();                    /* armed at t = 0 */
    h->observe(RV(26), 0.500);                  /* one pre-window service */
    h->observe(R(0x1000), 0.501);
    h->observe(R(0x7836), 1.000);               /* open: gap_before = 0.5 s */
    h->observe(RV(26), 1.001); h->observe(R(0x1000), 1.002);
    h->observe(R(0x78aa), 1.100);               /* close: dwell = 0.1 s */
    for (int i = 0; i < 100; i++) {             /* 100 post services over 10 s */
        h->observe(RV(26), 1.2 + 0.1 * i);
        h->observe(R(0x1000 + 4 * i), 1.25 + 0.1 * i);
    }
    char b[65536]; render(*h, b, sizeof b, 11.2);
    /* post: 100 services over 10.1 s = 9.9/s; pre: 1 over 1.0 s = 1.0/s */
    CHECK(strstr(b, "at the POST background (9.9/s) = 5.0 services") != 0,
          "the POST bound is gap x POST rate, and says which rate it used");
    CHECK(strstr(b, "at the PRE rate (1.0/s) = 0.5 services") != 0,
          "the PRE bound is printed too, and is named as the PRE rate");
    CHECK(strstr(b, "at the POST background = 1.0;") != 0,
          "expected arrivals during the dwell are given at the POST background");
    CHECK(strstr(b, "NEITHER backlog NOR background refill") != 0,
          "and the decision rule names the POST background explicitly");
    delete h;
}

int main(void)
{
    t_stub_arithmetic();
    t_endpoints_match_dwell_lane();
    t_base_refusal();
    t_dedup();
    t_mid_stub_words_rejected();
    t_partition();
    t_censored_window();
    t_window_never_opened();
    t_zero_rule();
    t_not_requested();
    t_bins();
    t_samples();
    t_vector_names();
    t_second_open_counted();
    t_install_control();
    t_live_table_check();
    t_words_per_leader();
    t_pre_rate_denominator();
    t_ticks_cadence();
    t_backlog_bound_names_its_rate();

    printf("test_ns_vector_hist: %d checks, %d failures\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
