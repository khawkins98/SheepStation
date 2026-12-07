/*
 *  ns_instrument_guard.h -- six structural guards for guest-state instruments.
 *
 *  Header-only, allocation-free, no emulator dependencies, and entirely inert until
 *  an instrument constructs one.  Nothing here reads an environment variable or
 *  prints on its own: the instrument stays in charge of its own gate.
 *
 *  WHY (all of them come from measured #1151 failures on 2026-09-02/03, where roughly
 *  two thirds of ~20 retracted claims were "the instrument measured something other
 *  than what its consumers believed"):
 *
 *   1. Control -- POSITIVE CONTROL WITH TEETH.  The best lanes printed a control
 *      that fires on already-proven data and declared their own numbers VOID when it
 *      did not fire.  That discipline was cultural, so it was applied unevenly: the
 *      lanes that skipped it are the ones that published a confident wrong zero.
 *      Control makes the void verdict the DEFAULT rendering: report() physically
 *      cannot print a number until fired() has been called at least once.
 *
 *   2. ViewRead -- VIEW-EXPLICIT READS.  `ReadMacInt32` resolves the PPC/NATMEM view,
 *      while `NS_M18_IRP_ALIAS` re-points only NATMEM_EMU.  One lane nearly reported
 *      "the handler has nothing to dispatch" from a zero that was a wrong-view read;
 *      the tell was that the same zero appeared on every arm INCLUDING the healthy
 *      one.  A separate failure (an "all-zero region" read at atexit over a live,
 *      actively-rewritten stub arena) is the same bug shape in the time axis.  So
 *      this reads BOTH views, reports agreement, and REFUSES -- it never returns a
 *      zero -- when a view has no mapping.
 *
 *   3. Coverage -- RANGE-COMPLETENESS ASSERTIONS.  NS_VM_PAGE_CENSUS_TOUCH sized its
 *      bitmap `RAMSize>>12` and silently dropped every EA >= RAMSize, i.e. 99.2% of
 *      the rows it claimed to cover; its published "touched = 8 of 197,853" was never
 *      a measurement of that set.  Coverage forces an instrument to state the range
 *      it can actually represent and to report what it EXCLUDED alongside what it hit.
 *
 *   4. Measure -- THE ZERO RULE, made unavoidable.  Control offers the void verdict;
 *      Measure removes the alternative.  It exposes NO integer accessor for its
 *      count, so a bare number cannot be printed without the liveness witness that
 *      qualifies it, and a zero witness renders as NON-MEASUREMENT.
 *
 *   5. Bipartition -- DEGENERATE-THRESHOLD detection.  NS_M18_FRAME_WATCH_TOP=64 sat
 *      BELOW the watched routine's own ~490-byte frame, so 100% of observations were
 *      classified DEEP and the FOREGROUND count printed 0.  A classifier that puts
 *      every observation on one side has a threshold outside its data; its empty
 *      side is a NON-MEASUREMENT.
 *
 *   6. Arming -- THE RECEIPT CONTRACT.  A gate that resolved only default-ON catalog
 *      names left a default-off instrument silently unarmable, and three boots were
 *      reported as "armed and inert".  When an owner calls emit() or emit_receipts(),
 *      the receipt is ARMED / NOT-REQUESTED / UNARMABLE(reason), or NO RECEIPT if
 *      arming was never resolved. Registration alone emits nothing: no global exit
 *      sweep is installed. Owners must arrange reporting outside the measured lane;
 *      silence is never success.
 *
 *  Scope note 1: these make an instrument's OWN claim honest.  They cannot tell you the
 *  instrument is in an execution lane that runs -- that is
 *  SheepShaver/tools/lane-visibility-audit.py.
 *
 *  Scope note 2 -- WHAT NO WITNESS CAN CATCH.  Three of the six measured failures are
 *  DOMAIN errors, not liveness errors: the instrument was alive, armed and counting
 *  something real -- just not the thing its consumers believed.
 *    * r24 presents the EXTENSION WORD, so an r24 value at an instruction's last word
 *      was read as entry to what that instruction calls (a UNIT/CONVENTION error).
 *    * NS_PROBE_PC counts DISPATCHED BLOCK ENTRIES, so it reads 0 on an address whose
 *      enclosing function returns 62,813 times (a GRANULARITY error).
 *    * A QEMU write-probe's read-back verified the wrong PHYSICAL PAGE for the same VA
 *      (a DOMAIN error in the address axis, and a false POSITIVE -- so the rule is not
 *      "zeros lie": a write instrument's domain includes which physical page a VA maps
 *      to at the moment it touches it).
 *  A liveness witness is non-zero in every one of those cases.  The countermeasure is a
 *  machine-checked DOMAIN DECLARATION per instrument -- see the `domain` block in
 *  SheepShaver/tools/lane-visibility.json and the checks in lane-visibility-audit.py.
 */

#ifndef NS_INSTRUMENT_GUARD_H
#define NS_INSTRUMENT_GUARD_H

#include <stdint.h>
#include <stdio.h>
#include <stdarg.h>

namespace ns_instrument {

/* ------------------------------------------------------------------ Control */

/*
 * A positive control: something the instrument KNOWS must happen if it is alive.
 *
 *   static ns_instrument::Control ctl("NS_M18_REACH", "any in-arena DR dispatch");
 *   ...
 *   ctl.fired();                       // on the already-proven data
 *   ...
 *   ctl.report(stderr, "[REACH] targets_hit=%u", hits);
 *
 * If fired() was never called, report() prints
 *   [REACH] VOID: positive control "any in-arena DR dispatch" never fired
 *           -- this is NOT a measurement of 0 (instrument NS_M18_REACH)
 * and the number is not printed at all.  A consumer cannot mistake it for a zero.
 */
class Control {
public:
    Control(const char *instrument, const char *what)
        : instrument_(instrument ? instrument : "?"),
          what_(what ? what : "?"), fires_(0) {}

    void fired() { fires_++; }
    void fired(uint64_t n) { fires_ += n; }
    uint64_t fires() const { return fires_; }
    bool live() const { return fires_ != 0; }

    /* Render a result, or the VOID verdict in its place.  Returns true iff the
     * caller's numbers were actually printed. */
    bool report(FILE *out, const char *fmt, ...) const
#if defined(__GNUC__)
        __attribute__((format(printf, 3, 4)))
#endif
    {
        if (!out)
            return false;
        if (!live()) {
            fprintf(out,
                    "%s VOID: positive control \"%s\" never fired -- this is NOT a "
                    "measurement of 0 (instrument %s)\n",
                    prefix(), what_, instrument_);
            return false;
        }
        va_list ap;
        va_start(ap, fmt);
        vfprintf(out, fmt, ap);
        va_end(ap);
        fprintf(out, "  [control %s fired %llu x]\n", what_,
                (unsigned long long)fires_);
        return true;
    }

    /* For callers that format elsewhere: the one-line verdict, or NULL when live. */
    const char *void_reason() const { return live() ? 0 : what_; }

private:
    const char *prefix() const { return "[CONTROL]"; }
    const char *instrument_;
    const char *what_;
    uint64_t fires_;
};

/* ----------------------------------------------------------------- ViewRead */

enum ViewStatus {
    VIEW_AGREE = 0,     /* both views mapped and equal   -- safe to quote      */
    VIEW_DISAGREE,      /* both mapped, DIFFERENT values -- name which view    */
    VIEW_ONLY_PPC,      /* only NATMEM mapped                                  */
    VIEW_ONLY_EMU,      /* only NATMEM_EMU mapped                              */
    VIEW_NONE           /* neither mapped -- REFUSE; there is no value to read */
};

struct ViewRead {
    ViewStatus status;
    uint32_t ppc;       /* valid unless status is VIEW_ONLY_EMU / VIEW_NONE    */
    uint32_t emu;       /* valid unless status is VIEW_ONLY_PPC / VIEW_NONE    */
    uint32_t ea;

    bool usable() const { return status == VIEW_AGREE; }
    bool refused() const { return status == VIEW_NONE; }

    const char *status_name() const {
        switch (status) {
        case VIEW_AGREE:    return "AGREE";
        case VIEW_DISAGREE: return "DISAGREE";
        case VIEW_ONLY_PPC: return "ONLY-NATMEM";
        case VIEW_ONLY_EMU: return "ONLY-NATMEM_EMU";
        default:            return "UNAVAILABLE";
        }
    }

    /* Never prints a bare number: the view is always named alongside it, so a
     * reader cannot inherit "0" without also inheriting "which view". */
    void describe(char *buf, size_t n) const {
        switch (status) {
        case VIEW_AGREE:
            snprintf(buf, n, "0x%08x=0x%08x (both views AGREE)", ea, ppc); break;
        case VIEW_DISAGREE:
            snprintf(buf, n, "0x%08x NATMEM=0x%08x NATMEM_EMU=0x%08x (VIEWS DISAGREE "
                     "-- say which one your claim is about)", ea, ppc, emu); break;
        case VIEW_ONLY_PPC:
            snprintf(buf, n, "0x%08x NATMEM=0x%08x NATMEM_EMU=UNMAPPED", ea, ppc); break;
        case VIEW_ONLY_EMU:
            snprintf(buf, n, "0x%08x NATMEM=UNMAPPED NATMEM_EMU=0x%08x", ea, emu); break;
        default:
            snprintf(buf, n, "0x%08x UNAVAILABLE in both views -- REFUSED, not 0", ea);
        }
    }
};

/*
 * Read one big-endian 32-bit guest word through BOTH views.
 *
 * `ppc_host` / `emu_host` are host pointers for `ea` in the NATMEM and NATMEM_EMU
 * views, or NULL when that view has no mapping for `ea`.  Resolving them is the
 * caller's job (it owns the base constants); deciding what a disagreement or an
 * absence MEANS is this helper's job, and its answer is never a silent zero.
 */
inline uint32_t ns_be32(const void *p) {
    const unsigned char *b = (const unsigned char *)p;
    return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) |
           ((uint32_t)b[2] << 8) | (uint32_t)b[3];
}

inline ViewRead read_u32_both(uint32_t ea, const void *ppc_host, const void *emu_host) {
    ViewRead r;
    r.ea = ea;
    r.ppc = 0;
    r.emu = 0;
    if (!ppc_host && !emu_host) {
        r.status = VIEW_NONE;
        return r;
    }
    if (ppc_host && !emu_host) {
        r.ppc = ns_be32(ppc_host);
        r.status = VIEW_ONLY_PPC;
        return r;
    }
    if (!ppc_host && emu_host) {
        r.emu = ns_be32(emu_host);
        r.status = VIEW_ONLY_EMU;
        return r;
    }
    r.ppc = ns_be32(ppc_host);
    r.emu = ns_be32(emu_host);
    r.status = (r.ppc == r.emu) ? VIEW_AGREE : VIEW_DISAGREE;
    return r;
}

/* ----------------------------------------------------------------- Coverage */

/*
 * A range an instrument CLAIMS to cover, versus the subrange it can actually
 * represent.  Every observation is classified, and the report prints the excluded
 * population next to the hit count -- so "8 of 197,853" cannot be printed when
 * 196,241 of those rows were never eligible.
 *
 *   ns_instrument::Coverage cov(0, total_pages, ram_pages);   // claim, capacity
 *   if (cov.observe(page)) bitmap[page] = 1;
 *   cov.report(stderr, "[VM-CENSUS] touched", hits);
 */
class Coverage {
public:
    /* claim_lo/claim_hi: the population the instrument's CLAIM is about.
     * cap_lo/cap_hi:     the subrange its storage can actually represent. */
    Coverage(uint64_t claim_lo, uint64_t claim_hi, uint64_t cap_lo, uint64_t cap_hi)
        : claim_lo_(claim_lo), claim_hi_(claim_hi),
          cap_lo_(cap_lo), cap_hi_(cap_hi),
          seen_(0), eligible_(0), excluded_(0), out_of_claim_(0) {}

    /* Convenience: capacity starts at the claim's low bound (the RAMSize>>12 shape). */
    Coverage(uint64_t claim_lo, uint64_t claim_hi, uint64_t capacity)
        : claim_lo_(claim_lo), claim_hi_(claim_hi),
          cap_lo_(claim_lo), cap_hi_(claim_lo + capacity),
          seen_(0), eligible_(0), excluded_(0), out_of_claim_(0) {}

    /* True iff `v` is representable.  A false return is a DROP the report will name. */
    bool observe(uint64_t v) {
        seen_++;
        if (v < claim_lo_ || v >= claim_hi_) {
            out_of_claim_++;
            return false;
        }
        if (v < cap_lo_ || v >= cap_hi_) {
            excluded_++;
            return false;
        }
        eligible_++;
        return true;
    }

    uint64_t claim_size() const {
        return claim_hi_ > claim_lo_ ? claim_hi_ - claim_lo_ : 0;
    }
    uint64_t capacity_size() const {
        uint64_t lo = cap_lo_ > claim_lo_ ? cap_lo_ : claim_lo_;
        uint64_t hi = cap_hi_ < claim_hi_ ? cap_hi_ : claim_hi_;
        return hi > lo ? hi - lo : 0;
    }
    /* Rows inside the claim that the storage can never represent. */
    uint64_t structurally_excluded() const { return claim_size() - capacity_size(); }
    bool complete() const { return structurally_excluded() == 0; }
    uint64_t eligible() const { return eligible_; }
    uint64_t excluded() const { return excluded_; }
    uint64_t out_of_claim() const { return out_of_claim_; }
    uint64_t seen() const { return seen_; }

    /* Prints hits against the ELIGIBLE population, and always states what was not
     * eligible.  When coverage is partial the denominator is labelled so nobody
     * quotes it as the whole population. */
    void report(FILE *out, const char *label, uint64_t hits) const {
        if (!out)
            return;
        if (complete()) {
            fprintf(out, "%s = %llu of %llu (coverage COMPLETE)\n", label,
                    (unsigned long long)hits, (unsigned long long)claim_size());
            return;
        }
        fprintf(out,
                "%s = %llu of %llu ELIGIBLE rows -- PARTIAL COVERAGE: %llu of %llu "
                "claimed rows (%.1f%%) are outside this instrument's storage range "
                "[%llu,%llu) and were NEVER eligible; %llu observations were dropped "
                "for that reason%s\n",
                label, (unsigned long long)hits,
                (unsigned long long)capacity_size(),
                (unsigned long long)structurally_excluded(),
                (unsigned long long)claim_size(),
                claim_size() ? 100.0 * (double)structurally_excluded() /
                               (double)claim_size() : 0.0,
                (unsigned long long)cap_lo_, (unsigned long long)cap_hi_,
                (unsigned long long)excluded_,
                out_of_claim_ ? " (plus observations outside the claim entirely)" : "");
    }

private:
    uint64_t claim_lo_, claim_hi_, cap_lo_, cap_hi_;
    uint64_t seen_, eligible_, excluded_, out_of_claim_;
};


/* ---------------------------------------------------------------- Measure */

/*
 * THE ZERO RULE.  This campaign's most-wanted result and its instruments'
 * commonest failure are the same output: a zero.  A non-zero reading carries its
 * own proof of liveness; a zero carries none.  So:
 *
 *   A diagnostic that can report zero must, in the same run and the same arm,
 *   report a LIVENESS WITNESS -- a quantity that is non-zero whenever the
 *   instrument could have seen anything -- and when that witness is zero it
 *   prints NON-MEASUREMENT, never `0`.
 *
 * `Control` (above) makes that verdict available.  `Measure` makes it
 * UNAVOIDABLE: there is deliberately NO accessor that yields the count as an
 * integer, so
 *
 *     fprintf(f, "hits=%llu\n", m.hits());     // does not compile: no hits()
 *
 * is not a thing a caller can write.  The only ways out of a Measure are
 * report() and render(), and both refuse to print the number when the witness
 * is zero.  `is_measurement()` returns a bool, not the count, so it cannot be
 * laundered into a number either.
 *
 * The witness is NOT the same as the count.  It answers "was this instrument in
 * a position to see anything at all?" -- e.g.
 *
 *   count   = DR dispatches whose r24 hit the target
 *   witness = DR dispatches this call site OBSERVED (any r24)
 *
 * so a lane that stopped being executed (trap 1: the block_observers family
 * after the VM shadow publishes) drives the witness to zero and the reading
 * renders as NON-MEASUREMENT rather than "target never hit".
 *
 *   static ns_instrument::Measure m("NS_DR_R24_STREAM", "targets hit",
 *                                   "DR dispatches observed by this site");
 *   ...
 *   m.witnessed();                       // EVERY dispatch, unconditionally
 *   if (r24 == target) m.hit();          // the thing being counted
 *   ...
 *   m.report(stderr, "[R24]");
 */
class Measure {
public:
    Measure(const char *instrument, const char *unit, const char *witness_what)
        : instrument_(instrument ? instrument : "?"),
          unit_(unit ? unit : "?"),
          witness_what_(witness_what ? witness_what : "?"),
          hits_(0), witness_(0) {}

    void hit() { hits_++; }
    void hit(uint64_t n) { hits_ += n; }
    void witnessed() { witness_++; }
    void witnessed(uint64_t n) { witness_ += n; }

    /* A bool, never the count.  True iff the number is safe to quote. */
    bool is_measurement() const { return witness_ != 0; }

    /* The witness is publishable on its own: it is a liveness fact, and a
     * non-zero witness is self-proving.  A zero witness renders as the verdict,
     * so this cannot be used to reconstruct a suppressed count either. */
    uint64_t witness_count() const { return witness_; }

    /* Renders "<label> = N <unit> [witness ...]" or the NON-MEASUREMENT verdict.
     * Always NUL-terminates.  Returns true iff a number was rendered. */
    bool render(char *buf, size_t n, const char *label) const {
        if (!buf || n == 0)
            return false;
        if (witness_ == 0) {
            snprintf(buf, n,
                     "%s = NON-MEASUREMENT (liveness witness \"%s\" is 0: this "
                     "instrument was never in a position to see anything; %s "
                     "reported nothing, which is NOT a count of 0)",
                     label ? label : instrument_, witness_what_, instrument_);
            return false;
        }
        snprintf(buf, n, "%s = %llu %s  [witness %s = %llu]",
                 label ? label : instrument_, (unsigned long long)hits_, unit_,
                 witness_what_, (unsigned long long)witness_);
        return true;
    }

    bool report(FILE *out, const char *label) const {
        char buf[512];
        bool ok = render(buf, sizeof buf, label);
        if (out)
            fprintf(out, "%s\n", buf);
        return ok;
    }

private:
    const char *instrument_, *unit_, *witness_what_;
    uint64_t hits_, witness_;
};

/* -------------------------------------------------------------- Bipartition */

/*
 * TRAP 3 (measured): NS_M18_FRAME_WATCH_TOP defaulted to 64 bytes, BELOW the
 * watched routine's own ~490-byte frame, so every observation was classified
 * DEEP and the instrument printed a FOREGROUND count of zero.  No liveness
 * witness would have caught it -- the instrument was live, running, and
 * classifying; the THRESHOLD was outside the observed range.
 *
 * What did catch it, by hand, was a same-run control at two thresholds.  The
 * cheap structural form of that control is this: if a two-way classifier puts
 * 100% of its observations on ONE side, its threshold is outside the observed
 * distribution and the empty side is a NON-MEASUREMENT, not a zero.  The report
 * prints the observed extremes so the reader can pick a threshold that is
 * actually inside the data.
 *
 *   ns_instrument::Bipartition p("NS_M18_FRAME_WATCH_TOP", "frame bytes",
 *                                "FOREGROUND", "DEEP", top_bytes);
 *   p.observe(frame_size);          // returns true when <= threshold (low side)
 *   p.report(stderr);
 */
class Bipartition {
public:
    Bipartition(const char *instrument, const char *quantity,
                const char *low_label, const char *high_label, uint64_t threshold)
        : instrument_(instrument ? instrument : "?"),
          quantity_(quantity ? quantity : "?"),
          low_label_(low_label ? low_label : "low"),
          high_label_(high_label ? high_label : "high"),
          threshold_(threshold), low_(0), high_(0), min_(0), max_(0), seen_(0) {}

    /* True iff `v` is on the LOW side (v <= threshold). */
    bool observe(uint64_t v) {
        if (seen_ == 0) { min_ = max_ = v; }
        else { if (v < min_) min_ = v; if (v > max_) max_ = v; }
        seen_++;
        if (v <= threshold_) { low_++; return true; }
        high_++;
        return false;
    }

    bool degenerate() const { return seen_ != 0 && (low_ == 0 || high_ == 0); }
    bool empty() const { return seen_ == 0; }
    uint64_t seen() const { return seen_; }

    /* Returns true iff BOTH sides are populated, i.e. the split is real. */
    bool report(FILE *out) const {
        if (!out)
            return !empty() && !degenerate();
        if (empty()) {
            fprintf(out,
                    "[%s] NON-MEASUREMENT: nothing was classified (0 observations "
                    "of %s) -- neither \"%s\" nor \"%s\" is a count of 0\n",
                    instrument_, quantity_, low_label_, high_label_);
            return false;
        }
        if (degenerate()) {
            const char *empty_side = (low_ == 0) ? low_label_ : high_label_;
            fprintf(out,
                    "[%s] DEGENERATE THRESHOLD: all %llu observations of %s fell on "
                    "ONE side of threshold %llu (observed range [%llu,%llu]) -- \"%s\" "
                    "= NON-MEASUREMENT, not 0. Pick a threshold inside the observed "
                    "range and re-run; a same-run second threshold is the control.\n",
                    instrument_, (unsigned long long)seen_, quantity_,
                    (unsigned long long)threshold_, (unsigned long long)min_,
                    (unsigned long long)max_, empty_side);
            return false;
        }
        fprintf(out, "[%s] %s=%llu %s=%llu of %llu (threshold %llu, observed %s "
                     "range [%llu,%llu])\n",
                instrument_, low_label_, (unsigned long long)low_,
                high_label_, (unsigned long long)high_, (unsigned long long)seen_,
                (unsigned long long)threshold_, quantity_,
                (unsigned long long)min_, (unsigned long long)max_);
        return true;
    }

private:
    const char *instrument_, *quantity_, *low_label_, *high_label_;
    uint64_t threshold_, low_, high_, min_, max_, seen_;
};

/* ----------------------------------------------------------------- Arming */

/*
 * TRAP 4 (measured): a gate resolved only DEFAULT-ON catalog names, so a
 * default-off gate was silently unarmable.  It printed no receipt, and three
 * boots were reported as "armed and inert" when nothing had ever armed.
 * TRAP 6 (measured): the 'flmp' observer's arming precondition was the guest's
 * FIRST FINDER IDLE -- downstream of the very park it was built to measure --
 * so it could never arm on the arm that mattered, and said nothing about it.
 *
 * The contract this encodes:
 *
 *   1. Construction REGISTERS an instrument, but installs no reporting callback.
 *      A function-local static whose accessor never runs is not registered at all.
 *   2. arm()/refuse() records what actually happened, with a REASON on refusal.
 *   3. An OWNER must call emit() for its instrument, or explicitly call
 *      emit_receipts() for the registry. No production-wide exit sweep is installed.
 *      The reporting callback must be reachable even when the measured lane is not;
 *      putting registration and reporting inside that lane preserves the blind spot.
 *   4. Only when called does emission print ARMED / NOT-REQUESTED / UNARMABLE(reason),
 *      or NO RECEIPT for unresolved arming. The optional sweep returns the count of
 *      unusable registrations; no automatic consumer turns that count into a run gate.
 *      Unconstructed instruments cannot appear in that sweep. Silence is never success.
 *   5. ss-slot-boot.sh --require-arming names required owners independently of this
 *      registry: missing/unusable receipts forbid success, even for a never-created
 *      lazy owner. It proves arming snapshots only, not observation liveness or a
 *      completed shutdown; see tools/README-slots.md, Required instrument receipts.
 *
 * The arming PRECONDITION is prose the instrument must state at construction.
 * That is what makes trap 6 visible in the log: "first Finder idle" printed next
 * to a park that never reaches Finder is self-refuting to a reader, where a
 * missing line was not.
 *
 *   static ns_instrument::Arming a("NS_M18_FLMP_WATCH", "guest reaches first "
 *                                  "Finder idle");
 *   a.request(getenv("NS_M18_FLMP_WATCH") != NULL);
 *   ...
 *   if (idle_seen) a.arm(); else a.refuse("first Finder idle never observed");
 *   ...  (from an explicitly registered owner report, independent of idle_seen)
 *   a.emit(stderr);
 *
 * For example, i1366_receipts_register() in guest_instruction_jit_live.cpp installs
 * an owner report through NSExitDumpRegisterNamed. Its final .emit() calls, not
 * this registry, make the absent-lane NO RECEIPT observable.
 */
enum ArmState { ARM_UNRESOLVED = 0, ARM_NOT_REQUESTED, ARM_ARMED, ARM_REFUSED };

class Arming;
/* Fixed-capacity, allocation-free registry.  Registration happens in Arming's
 * constructor; the objects are expected to be statics with process lifetime. */
enum { NS_ARMING_MAX = 64 };
inline Arming **ns_arming_slots() { static Arming *v[NS_ARMING_MAX]; return v; }
inline unsigned &ns_arming_count() { static unsigned n = 0; return n; }
inline unsigned &ns_arming_overflow() { static unsigned n = 0; return n; }

class Arming {
public:
    Arming(const char *instrument, const char *precondition)
        : instrument_(instrument ? instrument : "?"),
          precondition_(precondition ? precondition : "<UNSTATED -- state it>"),
          state_(ARM_UNRESOLVED), requested_(false), why_(0) {
        unsigned &n = ns_arming_count();
        if (n < NS_ARMING_MAX)
            ns_arming_slots()[n++] = this;
        else
            ns_arming_overflow()++;
    }

    /* Did anything ask for this instrument in this run? */
    void request(bool yes) {
        requested_ = yes;
        if (!yes && state_ == ARM_UNRESOLVED)
            state_ = ARM_NOT_REQUESTED;
        else if (yes && state_ == ARM_NOT_REQUESTED)
            state_ = ARM_UNRESOLVED;
    }
    void arm() { state_ = ARM_ARMED; }
    /* A gate that cannot arm must be LOUD.  `why` is mandatory prose. */
    void refuse(const char *why) {
        state_ = ARM_REFUSED;
        why_ = (why && *why) ? why : "<no reason given -- itself a defect>";
    }

    bool armed() const { return state_ == ARM_ARMED; }
    /* True iff this run can be cited as evidence about this instrument. */
    bool usable_as_evidence() const {
        return state_ == ARM_ARMED || state_ == ARM_NOT_REQUESTED;
    }
    ArmState state() const { return state_; }
    const char *instrument() const { return instrument_; }

    void emit(FILE *out) const {
        if (!out)
            return;
        switch (state_) {
        case ARM_ARMED:
            fprintf(out, "[ARM] %s ARMED (precondition: %s)\n",
                    instrument_, precondition_);
            break;
        case ARM_NOT_REQUESTED:
            fprintf(out, "[ARM] %s NOT-REQUESTED -- nothing in this run asked for "
                         "it; it reported nothing and that is not a 0\n",
                    instrument_);
            break;
        case ARM_REFUSED:
            fprintf(out, "[ARM] %s UNARMABLE: %s (precondition: %s) -- any reading "
                         "attributed to this instrument in this run is a "
                         "NON-MEASUREMENT\n",
                    instrument_, why_, precondition_);
            break;
        default:
            fprintf(out, "[ARM] %s NO RECEIPT -- requested=%s but arming was never "
                         "resolved. This run is UNUSABLE as evidence about %s "
                         "(precondition: %s)\n",
                    instrument_, requested_ ? "yes" : "unknown", instrument_,
                    precondition_);
            break;
        }
    }

private:
    const char *instrument_, *precondition_;
    ArmState state_;
    bool requested_;
    const char *why_;
};

/*
 * Optional explicit sweep: print every constructed, registered instrument's
 * receipt. No production-wide caller is installed. Returns the number of
 * registrations unusable as evidence (UNARMABLE or NO RECEIPT); an owner that
 * wants a gate must consume this return value itself. Registered objects must
 * still be alive: the registry stores raw pointers and does not deregister them.
 */
inline unsigned emit_receipts(FILE *out) {
    unsigned bad = 0;
    unsigned n = ns_arming_count();
    for (unsigned i = 0; i < n; i++) {
        Arming *a = ns_arming_slots()[i];
        if (!a)
            continue;
        a->emit(out);
        if (!a->usable_as_evidence())
            bad++;
    }
    if (ns_arming_overflow() && out)
        fprintf(out, "[ARM] REGISTRY OVERFLOW: %u instruments could not register "
                     "(capacity %d) -- their absence from this list means NOTHING\n",
                ns_arming_overflow(), (int)NS_ARMING_MAX);
    bad += ns_arming_overflow();
    if (out)
        fprintf(out, "[ARM] receipts=%u unusable=%u\n", n, bad);
    return bad;
}

}  /* namespace ns_instrument */

#endif  /* NS_INSTRUMENT_GUARD_H */
