/*
 *  test_ns_instrument_guard.cpp -- unit tests for the instrument guards.
 *
 *  Each test names the measured #1151 failure it pins.  Standalone: no emulator,
 *  no assets, no GUI.  Part of the portable CI subset.
 */
#include "ns_instrument_guard.h"

#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <cassert>
#include <string>

using namespace ns_instrument;

static int g_checks = 0;
#define CHECK(cond, what)                                                    \
    do {                                                                     \
        g_checks++;                                                          \
        if (!(cond)) {                                                       \
            fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, what);     \
            exit(1);                                                         \
        }                                                                    \
    } while (0)

/* Capture whatever an instrument prints, so the test asserts on the RENDERED
 * text -- what a reader actually inherits -- not on internal state. */
static std::string capture_control(const Control &c, const char *fmt, unsigned v)
{
    char path[] = "/tmp/ns_iguard_XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0, "mkstemp");
    FILE *f = fdopen(fd, "w+");
    CHECK(f != NULL, "fdopen");
    c.report(f, fmt, v);
    fflush(f);
    fseek(f, 0, SEEK_SET);
    std::string out;
    char buf[512];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0)
        out.append(buf, n);
    fclose(f);
    remove(path);
    return out;
}

static std::string capture_coverage(const Coverage &c, const char *label, uint64_t hits)
{
    char path[] = "/tmp/ns_iguard_XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0, "mkstemp");
    FILE *f = fdopen(fd, "w+");
    c.report(f, label, hits);
    fflush(f);
    fseek(f, 0, SEEK_SET);
    std::string out;
    char buf[1024];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0)
        out.append(buf, n);
    fclose(f);
    remove(path);
    return out;
}

/* ------------------------------------------------------------------ Control */

static void test_control_void_when_never_fired(void)
{
    /* #1151 item 9: a census latched the pre-VMInit 1:1 array, where the answer is
     * zero BY CONSTRUCTION, and published a confident wrong 0 on its first run. */
    Control c("NS_TEST_CENSUS", "any post-VMInit page mapping");
    std::string s = capture_control(c, "[CENSUS] mapped=%u", 0);
    CHECK(s.find("VOID") != std::string::npos, "void verdict must be printed");
    CHECK(s.find("NOT a measurement of 0") != std::string::npos, "must deny the zero");
    CHECK(s.find("[CENSUS] mapped=") == std::string::npos,
          "the caller's number must NOT be printed when the control never fired");
    CHECK(c.report(NULL, "x %u", 0u) == false, "report() returns false when void");
}

static void test_control_reports_when_live(void)
{
    Control c("NS_TEST_CENSUS", "any post-VMInit page mapping");
    c.fired();
    c.fired(41);
    CHECK(c.fires() == 42, "fire count accumulates");
    std::string s = capture_control(c, "[CENSUS] mapped=%u", 7);
    CHECK(s.find("[CENSUS] mapped=7") != std::string::npos, "number printed when live");
    CHECK(s.find("control") != std::string::npos, "control liveness stated alongside");
    CHECK(s.find("VOID") == std::string::npos, "no void verdict when live");
}

static void test_control_zero_is_a_real_zero_when_live(void)
{
    /* The point of the whole convention: a live control makes 0 a TRUE negative. */
    Control c("NS_TEST_REACH", "DEC handler entry");
    c.fired();
    std::string s = capture_control(c, "[REACH] hits=%u", 0);
    CHECK(s.find("[REACH] hits=0") != std::string::npos,
          "a zero under a live control is publishable");
    CHECK(c.void_reason() == NULL, "void_reason NULL when live");
}

/* ----------------------------------------------------------------- ViewRead */

static void test_view_refuses_rather_than_returning_zero(void)
{
    /* #1151 item 5: a lane nearly reported "the handler has nothing to dispatch"
     * from a zero produced by reading the wrong view. */
    ViewRead r = read_u32_both(0x68067ed4u, NULL, NULL);
    CHECK(r.refused(), "no mapping in either view must REFUSE");
    CHECK(!r.usable(), "a refused read is not usable");
    char buf[256];
    r.describe(buf, sizeof buf);
    CHECK(strstr(buf, "REFUSED, not 0") != NULL, "must say refused, not zero");
    CHECK(strstr(buf, "0x68067ed4") != NULL, "must name the EA");
}

static void test_view_disagreement_is_named(void)
{
    /* NS_M18_IRP_ALIAS re-points only NATMEM_EMU; ReadMacInt32 sees NATMEM.  A
     * differing pair must never collapse to one number. */
    const unsigned char ppc[4] = {0x00, 0x00, 0x00, 0x00};
    const unsigned char emu[4] = {0xde, 0xad, 0xbe, 0xef};
    ViewRead r = read_u32_both(0x1000u, ppc, emu);
    CHECK(r.status == VIEW_DISAGREE, "differing views must disagree");
    CHECK(!r.usable(), "a disagreeing read is not quotable without naming a view");
    CHECK(r.ppc == 0x00000000u && r.emu == 0xdeadbeefu, "both values retained");
    char buf[256];
    r.describe(buf, sizeof buf);
    CHECK(strstr(buf, "VIEWS DISAGREE") != NULL, "disagreement stated");
    CHECK(strstr(buf, "NATMEM=0x00000000") != NULL, "NATMEM value named");
    CHECK(strstr(buf, "NATMEM_EMU=0xdeadbeef") != NULL, "NATMEM_EMU value named");
}

static void test_view_agreement_is_usable(void)
{
    const unsigned char both[4] = {0x12, 0x34, 0x56, 0x78};
    ViewRead r = read_u32_both(0x2000u, both, both);
    CHECK(r.status == VIEW_AGREE, "identical views agree");
    CHECK(r.usable(), "agreement is quotable");
    CHECK(r.ppc == 0x12345678u, "big-endian decode");
}

static void test_single_view_is_labelled_not_silently_promoted(void)
{
    const unsigned char v[4] = {0, 0, 0, 5};
    ViewRead a = read_u32_both(0x3000u, v, NULL);
    CHECK(a.status == VIEW_ONLY_PPC && !a.usable(), "one-sided read is not AGREE");
    CHECK(strcmp(a.status_name(), "ONLY-NATMEM") == 0, "status named");
    ViewRead b = read_u32_both(0x3000u, NULL, v);
    CHECK(b.status == VIEW_ONLY_EMU && b.emu == 5u, "emu-only read carries emu value");
    char buf[256];
    b.describe(buf, sizeof buf);
    CHECK(strstr(buf, "NATMEM=UNMAPPED") != NULL, "the absent view is named");
}

/* ----------------------------------------------------------------- Coverage */

static void test_coverage_reports_what_it_excluded(void)
{
    /* #1151 item 6, with the real numbers: NS_VM_PAGE_CENSUS_TOUCH claimed 197,853
     * rows but its bitmap was RAMSize>>12 = 1,612, so 99.2% were never eligible and
     * "touched = 8 of 197,853" was never a measurement of that set. */
    const uint64_t claimed = 197853, capacity = 1612;
    Coverage cov(0, claimed, capacity);
    CHECK(!cov.complete(), "partial coverage must be detected");
    CHECK(cov.structurally_excluded() == claimed - capacity, "exclusion arithmetic");
    for (uint64_t p = 0; p < claimed; p += 1000)
        cov.observe(p);
    CHECK(cov.excluded() > 0, "out-of-capacity observations are dropped, and counted");
    std::string s = capture_coverage(cov, "[VM-CENSUS] touched", 8);
    CHECK(s.find("8 of 1612 ELIGIBLE") != std::string::npos,
          "the denominator must be the ELIGIBLE population, not the claim");
    CHECK(s.find("PARTIAL COVERAGE") != std::string::npos, "partiality stated");
    CHECK(s.find("99.2%") != std::string::npos, "the excluded fraction is quantified");
    CHECK(s.find("197853") != std::string::npos, "the claimed population still named");
}

static void test_coverage_complete_prints_plainly(void)
{
    Coverage cov(0, 4096, 4096);
    CHECK(cov.complete(), "full capacity is complete coverage");
    for (uint64_t p = 0; p < 4096; p++)
        CHECK(cov.observe(p), "every row eligible");
    CHECK(cov.excluded() == 0 && cov.out_of_claim() == 0, "nothing dropped");
    std::string s = capture_coverage(cov, "[CENSUS] touched", 4096);
    CHECK(s.find("coverage COMPLETE") != std::string::npos, "completeness stated");
    CHECK(s.find("PARTIAL") == std::string::npos, "no partial warning");
}

static void test_coverage_separates_out_of_claim_from_excluded(void)
{
    /* An EA outside the claim is a different fault from one the storage cannot
     * hold; conflating them hides which of the two is happening. */
    Coverage cov(100, 200, 100, 150);
    CHECK(cov.observe(120), "in claim and in capacity");
    CHECK(!cov.observe(180), "in claim, outside capacity");
    CHECK(!cov.observe(5), "outside the claim entirely");
    CHECK(cov.eligible() == 1 && cov.excluded() == 1 && cov.out_of_claim() == 1,
          "the three populations are counted separately");
    CHECK(cov.seen() == 3, "all observations counted");
}

static void test_coverage_zero_capacity_is_not_a_silent_pass(void)
{
    Coverage cov(0, 1000, (uint64_t)0);
    CHECK(!cov.complete(), "zero capacity is not complete");
    CHECK(!cov.observe(0), "nothing is eligible");
    std::string s = capture_coverage(cov, "[CENSUS] touched", 0);
    CHECK(s.find("0 of 0 ELIGIBLE") != std::string::npos,
          "a zero-capacity instrument must say so instead of printing 0 of 1000");
}

/* ----------------------------------------------- Measure (the zero rule) */

static std::string cap(void (*fill)(FILE *))
{
    char path[] = "/tmp/ns_iguard_XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0, "mkstemp");
    FILE *f = fdopen(fd, "w+");
    CHECK(f != NULL, "fdopen");
    fill(f);
    fflush(f);
    fseek(f, 0, SEEK_SET);
    std::string out;
    char buf[1024];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0)
        out.append(buf, n);
    fclose(f);
    remove(path);
    return out;
}

/*
 * HISTORICAL TRAP 1, reproduced.  The `block_observers` family is hosted only at
 * two legacy-JIT block-entry seams.  Once the VM shadow publishes, execution
 * routes elsewhere and those seams stop running -- the observer's counter stays
 * 0 and was read, twice, as "the guest never did X".  Model that here: the site
 * is never reached, so neither the witness nor the count moves.  The UNGUARDED
 * rendering is "0"; the guarded one refuses.
 */
static void trap1_lane_went_dark(FILE *f)
{
    Measure m("NS_M18_BLOCK_OBSERVER", "target hits",
              "block entries observed by this site");
    /* post-publish: this lane is never entered at all -- no witnessed(), no hit() */
    m.report(f, "[OBS] target");
}

static void test_trap1_dark_lane_renders_non_measurement(void)
{
    std::string s = cap(trap1_lane_went_dark);
    CHECK(s.find("NON-MEASUREMENT") != std::string::npos,
          "a lane that never ran must render NON-MEASUREMENT");
    CHECK(s.find("= 0 ") == std::string::npos,
          "the count must not be printed at all when the witness is 0");
    CHECK(s.find("liveness witness") != std::string::npos, "names the witness");
}

/* The same instrument in a lane that IS running, and genuinely saw zero hits:
 * that is a real zero and must print as one, or the guard is just noise. */
static void trap1_live_lane_real_zero(FILE *f)
{
    Measure m("NS_M18_BLOCK_OBSERVER", "target hits",
              "block entries observed by this site");
    for (int i = 0; i < 4096; i++)
        m.witnessed();
    m.report(f, "[OBS] target");
}

static void test_measure_live_lane_prints_a_real_zero(void)
{
    std::string s = cap(trap1_live_lane_real_zero);
    CHECK(s.find("NON-MEASUREMENT") == std::string::npos,
          "a live lane must not be voided");
    CHECK(s.find("= 0 target hits") != std::string::npos, "a real zero prints");
    CHECK(s.find("witness block entries observed by this site = 4096")
          != std::string::npos, "the witness is published alongside the count");
}

static void test_measure_has_no_integer_count_accessor(void)
{
    /* Structural, not behavioural: `Measure` deliberately exposes no accessor
     * that yields the count as an integer, so `printf("%llu", m.hits())` cannot
     * be written.  The NOCOMPILE arm of tools/instrument-guard-mutation.sh is
     * what actually proves this; this check pins the bool-only surface so a
     * future edit that adds `uint64_t hits()` is a visible API change. */
    Measure m("X", "u", "w");
    CHECK(m.is_measurement() == false, "no witness yet");
    m.witnessed();
    CHECK(m.is_measurement() == true, "witness makes it a measurement");
    CHECK(m.witness_count() == 1, "the witness itself is publishable");
}

/* ------------------------------------------------ Bipartition (trap 3) */

/*
 * HISTORICAL TRAP 3, reproduced.  NS_M18_FRAME_WATCH_TOP=64 was BELOW the
 * watched routine's own ~490-byte frame, so every observation was classified
 * DEEP and the instrument printed a FOREGROUND count of zero.  The instrument
 * was live the whole time -- no liveness witness catches this.  What catches it
 * is that 100% of observations landed on one side of the threshold.
 */
static void trap3_threshold_below_the_frame(FILE *f)
{
    Bipartition p("NS_M18_FRAME_WATCH_TOP", "frame bytes", "FOREGROUND", "DEEP", 64);
    static const uint64_t frames[] = { 488, 496, 496, 512, 490, 496 };
    for (unsigned i = 0; i < sizeof frames / sizeof frames[0]; i++)
        p.observe(frames[i]);
    p.report(f);
}

static void test_trap3_degenerate_threshold_is_named(void)
{
    std::string s = cap(trap3_threshold_below_the_frame);
    CHECK(s.find("DEGENERATE THRESHOLD") != std::string::npos,
          "a one-sided classification must be named as a threshold defect");
    CHECK(s.find("FOREGROUND\" = NON-MEASUREMENT") != std::string::npos ||
          s.find("\"FOREGROUND\"") != std::string::npos,
          "the empty side must be named as the NON-MEASUREMENT");
    CHECK(s.find("[488,512]") != std::string::npos,
          "the observed range must be printed so a valid threshold can be chosen");
}

static void trap3_threshold_inside_the_data(FILE *f)
{
    Bipartition p("NS_M18_FRAME_WATCH_TOP", "frame bytes", "FOREGROUND", "DEEP", 1024);
    static const uint64_t frames[] = { 488, 496, 2048, 512, 4096, 496 };
    for (unsigned i = 0; i < sizeof frames / sizeof frames[0]; i++)
        p.observe(frames[i]);
    p.report(f);
}

static void test_bipartition_real_split_reports_plainly(void)
{
    std::string s = cap(trap3_threshold_inside_the_data);
    CHECK(s.find("DEGENERATE") == std::string::npos, "a real split is not degenerate");
    CHECK(s.find("FOREGROUND=4 DEEP=2 of 6") != std::string::npos,
          "both populations are reported");
}

static void trap3_nothing_classified(FILE *f)
{
    Bipartition p("NS_M18_FRAME_WATCH_TOP", "frame bytes", "FOREGROUND", "DEEP", 64);
    p.report(f);
}

static void test_bipartition_empty_is_not_two_zeros(void)
{
    std::string s = cap(trap3_nothing_classified);
    CHECK(s.find("NON-MEASUREMENT") != std::string::npos,
          "zero observations is not 'both sides are 0'");
}

/* ---------------------------------------------------- Arming (trap 6, 4) */

/* Arming's registry retains raw pointers without deregistration. Every fixture
 * below is process-lifetime so the final sweep observes live objects; stack
 * fixtures made that sweep undefined behavior even with its output set to NULL. */

/*
 * HISTORICAL TRAP 6, reproduced.  The 'flmp' observer's arming precondition was
 * the guest's FIRST FINDER IDLE -- strictly downstream of the park it existed to
 * measure.  On the parked arm it could never arm, and it said nothing at all, so
 * its silence was read as data.  The receipt makes the self-refuting shape
 * visible: "UNARMABLE: first Finder idle never observed" next to a park that by
 * definition never reaches Finder.
 */
static void trap6_arming_gate_downstream_of_the_park(FILE *f)
{
    static Arming a("NS_M18_FLMP_WATCH", "guest reaches its first Finder idle");
    a.request(true);                       /* the operator did ask for it */
    a.refuse("first Finder idle never observed (the run parked before Finder)");
    a.emit(f);
}

static void test_trap6_downstream_precondition_is_loud(void)
{
    std::string s = cap(trap6_arming_gate_downstream_of_the_park);
    CHECK(s.find("UNARMABLE") != std::string::npos, "a gate that cannot arm is loud");
    CHECK(s.find("NON-MEASUREMENT") != std::string::npos,
          "readings from an unarmed instrument are named non-measurements");
    CHECK(s.find("first Finder idle") != std::string::npos,
          "the precondition is printed, which is what makes it self-refuting");
}

/*
 * HISTORICAL TRAP 4, reproduced.  A gate that resolved only default-ON catalog
 * names left a default-off instrument silently unarmable; it printed NO receipt
 * and three boots were reported as "armed and inert".  Under the contract, an
 * instrument that registers and never resolves its arming prints NO RECEIPT and
 * the sweep declares the run unusable as evidence about it.
 */
static void trap4_registered_but_never_resolved(FILE *f)
{
    static Arming a("NS_M18_DEFAULT_OFF_GATE", "catalog gate resolves the name");
    a.request(true);
    /* the catalog silently fails to resolve a default-off name: nothing calls
     * arm() or refuse() -- exactly the historical shape */
    a.emit(f);
}

static void test_trap4_no_receipt_is_not_armed(void)
{
    std::string s = cap(trap4_registered_but_never_resolved);
    CHECK(s.find("NO RECEIPT") != std::string::npos,
          "an unresolved gate must print NO RECEIPT, not nothing");
    CHECK(s.find("UNUSABLE as evidence") != std::string::npos,
          "the run must be declared unusable for that instrument");
}

static void test_arming_states_are_three_not_two(void)
{
    static Arming armed("A", "p");
    armed.request(true); armed.arm();
    CHECK(armed.state() == ARM_ARMED && armed.usable_as_evidence(), "armed");

    static Arming off("B", "p");
    off.request(false);
    CHECK(off.state() == ARM_NOT_REQUESTED && off.usable_as_evidence(),
          "not requested is a legitimate, usable state -- it is not a failure");

    static Arming bad("C", "p");
    bad.request(true); bad.refuse("catalog would not resolve the name");
    CHECK(bad.state() == ARM_REFUSED && !bad.usable_as_evidence(), "refused");

    static Arming quiet("D", "p");
    quiet.request(true);
    CHECK(quiet.state() == ARM_UNRESOLVED && !quiet.usable_as_evidence(),
          "unresolved is NOT the same as not-requested");
}

static void emit_live_registry(FILE *f)
{
    /* Refused: FLMP, C, E. Unresolved: DEFAULT_OFF, D. Armed A and unrequested B
     * are usable. Check the exact total, not "at least one", which hid bad counts. */
    CHECK(ns_instrument::emit_receipts(f) == 5,
          "the seven live registrations have exactly five unusable receipts");
}

static void test_registry_counts_unusable_instruments(void)
{
    unsigned before = ns_instrument::ns_arming_count();
    static Arming a("E-SWEEP", "p");
    a.request(true);
    a.refuse("deliberately unarmable");
    CHECK(ns_instrument::ns_arming_count() == before + 1,
          "constructing an Arming registers it");

    const char *names[] = {"NS_M18_FLMP_WATCH", "NS_M18_DEFAULT_OFF_GATE",
                           "A", "B", "C", "D", "E-SWEEP"};
    const ArmState states[] = {ARM_REFUSED, ARM_UNRESOLVED, ARM_ARMED,
                               ARM_NOT_REQUESTED, ARM_REFUSED, ARM_UNRESOLVED,
                               ARM_REFUSED};
    CHECK(ns_instrument::ns_arming_count() == 7, "exactly seven live fixtures registered");
    CHECK(ns_instrument::ns_arming_overflow() == 0, "fixture registry did not overflow");
    for (unsigned i = 0; i < 7; ++i) {
        const Arming *entry = ns_instrument::ns_arming_slots()[i];
        CHECK(entry != NULL && strcmp(entry->instrument(), names[i]) == 0,
              "registry membership matches the live fixture names");
        CHECK(entry->state() == states[i], "registered fixture retains its expected state");
    }
    std::string s = cap(emit_live_registry);
    CHECK(s.find("[ARM] receipts=7 unusable=5") != std::string::npos,
          "rendered sweep reports the same exact membership and unusable count");
    for (unsigned i = 0; i < 7; ++i) {
        std::string prefix = std::string("[ARM] ") + names[i] + " ";
        size_t first = s.find(prefix);
        CHECK(first != std::string::npos && s.find(prefix, first + 1) == std::string::npos,
              "each live registration emits exactly one receipt");
    }
}

int main(void)
{
    test_control_void_when_never_fired();
    test_control_reports_when_live();
    test_control_zero_is_a_real_zero_when_live();
    test_view_refuses_rather_than_returning_zero();
    test_view_disagreement_is_named();
    test_view_agreement_is_usable();
    test_single_view_is_labelled_not_silently_promoted();
    test_coverage_reports_what_it_excluded();
    test_coverage_complete_prints_plainly();
    test_coverage_separates_out_of_claim_from_excluded();
    test_coverage_zero_capacity_is_not_a_silent_pass();
    test_trap1_dark_lane_renders_non_measurement();
    test_measure_live_lane_prints_a_real_zero();
    test_measure_has_no_integer_count_accessor();
    test_trap3_degenerate_threshold_is_named();
    test_bipartition_real_split_reports_plainly();
    test_bipartition_empty_is_not_two_zeros();
    test_trap6_downstream_precondition_is_loud();
    test_trap4_no_receipt_is_not_armed();
    test_arming_states_are_three_not_two();
    test_registry_counts_unusable_instruments();
    printf("test_ns_instrument_guard: all %d checks passed\n", g_checks);
    return 0;
}
