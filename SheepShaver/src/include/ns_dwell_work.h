/*
 *  ns_dwell_work.h -- COUNT THE GUEST'S OWN WORK INSIDE THE UNMASK DWELL,
 *                     in the one unit that crosses emulators.
 *
 *  ISSUE #1166.  WHY THIS EXISTS.
 *
 *  `docs/newworld-boot/I1166-QEMU-DWELL-ORACLE.md` measured a HEALTHY 9.2.1
 *  Finder boot of the SAME park disk on QEMU mac99, read-only, with the payload
 *  authenticated by the same GetResource('ptch',420) identity as our arm:
 *
 *      dwell (payload +0x7836 unmask -> worker exit band) = 0.0112..0.0180 s
 *      68k instruction fetches inside it                  = 16,265..20,863
 *      of those, outside the payload                      = 10,134..13,294
 *      interrupt services inside it (Ticks delta)         =     71..94
 *
 *  Our corpus scores the same interval in HOST SECONDS ONLY (best 0.069 s,
 *  gates-OFF band 10.6..124.8 s).  Host seconds do not cross emulators, so the
 *  campaign cannot currently tell apart the only two readings that matter:
 *
 *      SAME WORK, SLOWER    -> ~16k fetches here too; we are simply slow in the
 *                              arena.  A PERFORMANCE problem.
 *      FAR MORE WORK        -> the guest executes something the healthy machine
 *                              does not (extra services, a retry, a re-entered
 *                              handler).  A FIDELITY DEFECT.
 *
 *  This header counts the comparable unit, on our side, inside the window.
 *
 *  ------------------------------------------------------------------ DOMAIN
 *  WHAT IS COUNTED, AND WHY IT IS COMPARABLE TO A "68k FETCH" (read this before
 *  quoting any number; three of the six #1151 instrument failures were domain
 *  errors on live instruments, which no liveness witness can catch):
 *
 *    fetches         DEDUPED r24 transitions observed at the DR dispatch hook.
 *                    r24 is the DR emulator's 68k prefetch PC (leader + 2).  The
 *                    DR presents the same 68k word at the hook several times
 *                    (several PPC blocks per 68k insn), so the raw hook-call
 *                    count is a MULTIPLE of the execution count; fw_record
 *                    measured that factor at 3 for a single execution.  Deduping
 *                    on "r24 changed" yields ONE ROW PER 68k INSTRUCTION
 *                    DISPATCHED, which is the same quantity the QEMU plugin
 *                    counts (it observes the DR at arena block heads and counts
 *                    distinct 68k leaders).
 *
 *                    ⚠ NOT EXACTLY EQUAL, and the direction of the bias is
 *                    known.  Both instruments UNDERCOUNT the same way: a 68k
 *                    instruction executed twice in a row at the same PC (a tight
 *                    self-branch) is deduped to one on BOTH sides, and neither
 *                    sees a 68k insn whose PPC translation never re-enters the
 *                    hook.  Both are therefore lower bounds on true 68k
 *                    instruction retirements, taken by the same rule.  The
 *                    conversion between them is 1:1 by construction, and the
 *                    residual is bounded by the dedup rule they share.  Do NOT
 *                    compare this number to a PPC instruction count, a block
 *                    count, or an ns_arena_work lane -- those are different
 *                    units and this header never sums them.
 *
 *    outside         fetches whose r24 lies OUTSIDE the authenticated payload
 *                    extent [base, base+0x7c20).  The oracle's "fetches outside
 *                    the payload" column, same definition.
 *
 *    excursions      inside-payload -> outside-payload transitions.  An
 *                    independent, machine-layer-free count of "how many times
 *                    control left the worker", cross-checking the Ticks delta
 *                    WITHOUT assuming any vector number.  (The oracle's vector
 *                    22 is a QEMU-MODEL FACT and must not be carried across.)
 *
 *    ticks           delta of low-memory Ticks ($016A) across the window.
 *                    ⚠ AN EVENT COUNT, NEVER A CLOCK -- the oracle recorded
 *                    71..94 advances in 13 ms (~5,200 Hz), a ~95x burst against
 *                    the run's ~55 Hz background.  Reporting "dwell = N guest
 *                    ticks" would fabricate guest time.  Each read is taken
 *                    TWICE back to back; a disagreement disqualifies the
 *                    endpoint and is printed, never silently averaged.
 *
 *    lanes[4]        ns_arena_work counters, snapshotted at open and at close so
 *                    the window delta of the SIBLING lane's units is reported
 *                    beside ours.  Units are that header's; not summed here.
 *
 *  ---------------------------------------------------------------- ENDPOINTS
 *  The window opens at the unmask (payload +0x7836, so r24 == base+0x7838) and
 *  closes on the FIRST observation of ANY member of the exit BAND
 *  (+0x78aa/78ac/78b0/78f0/78f6/78f8).  It is a band, not an address, because
 *  the oracle lane produced this campaign's signature false headline TWICE by
 *  matching one address: +0x78f8 is fetched ZERO times run-wide at block
 *  granularity even though the payload provably returns.  The band members are
 *  five straight-line instructions with no call between them.
 *
 *  ENDPOINT OBSERVABILITY CONTROL (mandatory, printed every run): run-wide,
 *  window-independent, deduped observation counts of the open landmark and of
 *  EACH exit-band member.  A window that never closed is only evidence of a long
 *  dwell if its exit band was observable at all in that run; if every member
 *  reads 0 run-wide, the correct verdict is NON-MEASUREMENT, not "the guest
 *  never got there".
 *
 *  ------------------------------------------------------------------ THE BASE
 *  The payload base is RUN-LOCAL and is never hard-coded.  It is derived from
 *  the guest's own cells, [$1804] - 0x6a6e and [$0570] - 0x4ba8, and the two
 *  derivations are CROSS-CHECKED: agreement is a receipt, disagreement refuses
 *  to arm.  A single-source base would be a forge waiting to happen.
 *
 *  ------------------------------------------------------------------- COST
 *  One compare against a cached r24 plus (only when a window is open) a handful
 *  of integer updates, on a hook the DR dispatch path already calls.  No lock,
 *  no allocation, no clock read except at window open/close.  Default-inert:
 *  unarmed unless NS_M18_DWELL_WORK is set, and the Arming receipt says which.
 */

#ifndef NS_DWELL_WORK_H
#define NS_DWELL_WORK_H

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "ns_instrument_guard.h"

namespace ns_dwell_work {

/* Payload-relative landmarks.  Content, not addresses -- these cross the
 * ROM-family gap the way selectors do (see I1151-QEMU-SELECTOR-CENSUS.md sec 1).
 * Source: I1151-PTCH420-VM-ENGINE-DISASM.txt, quoted in the oracle doc sec 0. */
enum {
    DW_OFF_UNMASK   = 0x7836,   /* movew %d0,%sr  -- closes StartVM's IPL-7 section */
    DW_PAYLOAD_LEN  = 0x7c20,   /* authenticated extent = 31776 bytes              */
    DW_OFF_AA81     = 0x7830    /* the last $AA81 of the boot (context only)       */
};

enum { DW_EXIT_N = 6 };
inline const uint32_t *dw_exit_offsets(void)
{
    /* +78aa moveq  +78ac lea  +78b0 bras  +78f0 moveml  +78f6 unlk  +78f8 rts */
    static const uint32_t v[DW_EXIT_N] = {
        0x78aa, 0x78ac, 0x78b0, 0x78f0, 0x78f6, 0x78f8
    };
    return v;
}

/* Base-derivation cells and their payload offsets. */
enum {
    DW_BASECELL_A     = 0x1804, DW_BASEDELTA_A = 0x6a6e,
    DW_BASECELL_B     = 0x0570, DW_BASEDELTA_B = 0x4ba8,
    DW_TICKS_ADDR     = 0x016a   /* low-memory Ticks, NOT longword aligned */
};

enum { DW_MAX_WINDOWS = 8 };
enum { DW_LANES = 4 };

/* Injected guest reader: aligned 32-bit read, returns 0 on refusal.  Injected so
 * the unit test drives the REAL logic with no emulator dependency. */
typedef int (*Read32)(uint32_t va, uint32_t *out);

/* Injected snapshot of the SIBLING lane's counters (ns_arena_work).  A function
 * pointer rather than a per-dispatch argument so the four relaxed atomic loads
 * happen ONLY at window open and close -- never on the hot path. */
typedef void (*LaneSnap)(uint64_t out[4]);

/* Ticks lives at $016A, which is EVEN but never longword aligned.  Splice it
 * from the two aligned words that straddle it.  (The FRAMEW lane learned this
 * the expensive way on the exception frame's PC field: a 4-byte-stride scan
 * reported hits=0 for 87 consecutive samples while the value sat there.) */
inline int dw_read_ticks_once(Read32 rd, uint32_t *out)
{
    uint32_t lo = 0, hi = 0;
    if (!rd || !rd(DW_TICKS_ADDR & ~3u, &lo)) return 0;
    if (!rd((DW_TICKS_ADDR & ~3u) + 4u, &hi)) return 0;
    *out = (lo << 16) | (hi >> 16);
    return 1;
}

/* Two reads back to back.  `consistent` is an OUTPUT, never swallowed: this is
 * the direct guard against the MMU-oracle's hazard 5.3 (the same VA returning
 * different bytes in different address-space contexts). */
inline int dw_read_ticks(Read32 rd, uint32_t *out, int *consistent)
{
    uint32_t a = 0, b = 0;
    *consistent = 0;
    if (!dw_read_ticks_once(rd, &a)) return 0;
    if (!dw_read_ticks_once(rd, &b)) return 0;
    *consistent = (a == b);
    *out = a;
    return 1;
}

struct Window {
    int       closed;
    uint32_t  closed_at_off;      /* which exit-band member closed it */
    double    t_open, t_close;
    uint64_t  fetches;            /* deduped 68k dispatches           */
    uint64_t  outside;            /* of those, outside the payload    */
    uint64_t  excursions;         /* inside -> outside transitions    */
    uint64_t  raw;                /* undeduped hook calls (witness)   */
    uint32_t  ticks_open, ticks_close;
    int       ticks_ok, ticks_consistent;
    uint64_t  lanes_open[DW_LANES], lanes_close[DW_LANES];
    int       lanes_have;
};

class DwellWork {
public:
    DwellWork()
        : arm_("NS_M18_DWELL_WORK",
               "the guest executes ptch 420 +0x7836 (StartVM's IPL-7 unmask) at "
               "least once, AND the payload base is derivable and cross-checked "
               "from BOTH [$1804]-0x6a6e and [$0570]-0x4ba8"),
          open_seen_("NS_M18_DWELL_WORK/open", "observations of the +0x7836 unmask",
                     "deduped 68k dispatches observed anywhere by this site"),
          exit_seen_("NS_M18_DWELL_WORK/exit-band",
                     "observations of any exit-band member",
                     "deduped 68k dispatches observed anywhere by this site"),
          rd_(0), lane_src_(0), armed_(false),
          base_(0), base_a_(0), base_b_(0), have_base_(false),
          base_agree_(0), derive_tries_(0),
          t0_(0.0), raw_calls_(0), dedup_calls_(0),
          prev_r24_(0), have_prev_(false), cur_(-1), nwin_(0), opens_(0),
          inside_prev_(0)
    {
        memset(w_, 0, sizeof w_);
        memset(exit_run_, 0, sizeof exit_run_);
    }

    /* --------------------------------------------------------------- arming */

    void request(bool yes) { arm_.request(yes); }

    /* Attempt the two-source base derivation.  Returns true once it has a
     * cross-checked base.  Safe to call repeatedly; it is cheap and stops as
     * soon as it succeeds. */
    bool derive_base(Read32 rd)
    {
        if (have_base_) return true;
        derive_tries_++;
        uint32_t a = 0, b = 0;
        if (!rd || !rd(DW_BASECELL_A, &a) || !rd(DW_BASECELL_B, &b))
            return false;
        if (a < DW_BASEDELTA_A || b < DW_BASEDELTA_B)
            return false;
        base_a_ = a - (uint32_t)DW_BASEDELTA_A;
        base_b_ = b - (uint32_t)DW_BASEDELTA_B;
        if (base_a_ == 0)
            return false;
        base_agree_ = (base_a_ == base_b_);
        if (!base_agree_)
            return false;               /* a disagreeing base NEVER arms */
        base_ = base_a_;
        have_base_ = true;
        return true;
    }

    void arm(Read32 rd, double t0)
    {
        rd_ = rd; t0_ = t0; armed_ = true; arm_.arm();
    }
    void refuse(const char *why) { armed_ = false; arm_.refuse(why); }
    void set_lane_source(LaneSnap f) { lane_src_ = f; }
    bool armed() const { return armed_; }
    bool have_base() const { return have_base_; }
    uint32_t base() const { return base_; }

    /* r24 value that opens the window (leader + 2, the DR prefetch convention) */
    uint32_t open_r24() const { return base_ + (uint32_t)DW_OFF_UNMASK + 2u; }

    /* ------------------------------------------------------------- observe */

    /*
     * One DR dispatch.  `lanes` may be NULL (then lane deltas are not reported).
     * `now` is only read at open/close; the caller passes it because the hot
     * path must not call clock_gettime.
     */
    void observe(uint32_t r24, double now, const uint64_t *lanes)
    {
        raw_calls_++;
        if (cur_ >= 0) w_[cur_].raw++;
        if (!armed_ || !have_base_) return;

        /* ONE ROW PER 68k INSTRUCTION.  Undeduped counts are a multiple of the
         * real execution count (fw_record measured the factor at 3). */
        if (have_prev_ && r24 == prev_r24_) return;
        prev_r24_ = r24; have_prev_ = true;
        dedup_calls_++;
        open_seen_.witnessed(); exit_seen_.witnessed();

        const uint32_t off = r24 - base_;          /* wraps harmlessly if outside */
        const int inside = (off < (uint32_t)DW_PAYLOAD_LEN + 2u);

        /* --- endpoint observability control: run-wide, window-independent --- */
        if (r24 == open_r24()) open_seen_.hit();
        int exit_idx = -1;
        for (int i = 0; i < DW_EXIT_N; i++) {
            if (r24 == base_ + dw_exit_offsets()[i] + 2u) { exit_idx = i; break; }
        }
        if (exit_idx >= 0) { exit_run_[exit_idx]++; exit_seen_.hit(); }

        /* --------------------------------- window open ---------------------- */
        if (cur_ < 0) {
            if (r24 != open_r24()) { inside_prev_ = inside; return; }
            opens_++;
            if (nwin_ >= DW_MAX_WINDOWS) { inside_prev_ = inside; return; }
            cur_ = nwin_++;
            Window &w = w_[cur_];
            memset(&w, 0, sizeof w);
            w.t_open = now;
            w.ticks_ok = dw_read_ticks(rd_, &w.ticks_open, &w.ticks_consistent);
            uint64_t tmp[DW_LANES];
            const uint64_t *src = lanes;
            if (!src && lane_src_) { lane_src_(tmp); src = tmp; }
            if (src) { for (int i = 0; i < DW_LANES; i++) w.lanes_open[i] = src[i]; w.lanes_have = 1; }
            inside_prev_ = 1;
            return;                    /* the unmask itself is not in-window work */
        }

        /* --------------------------------- in window ------------------------ */
        Window &w = w_[cur_];
        w.fetches++;
        if (!inside) w.outside++;
        if (inside_prev_ && !inside) w.excursions++;
        inside_prev_ = inside;

        if (exit_idx >= 0) {
            w.closed = 1;
            w.closed_at_off = dw_exit_offsets()[exit_idx];
            w.t_close = now;
            int cons = 0;
            uint32_t tc = 0;
            int ok = dw_read_ticks(rd_, &tc, &cons);
            w.ticks_close = tc;
            w.ticks_ok = w.ticks_ok && ok;
            w.ticks_consistent = w.ticks_consistent && cons;
            uint64_t tmp2[DW_LANES];
            const uint64_t *src2 = lanes;
            if (!src2 && lane_src_) { lane_src_(tmp2); src2 = tmp2; }
            if (src2 && w.lanes_have)
                for (int i = 0; i < DW_LANES; i++) w.lanes_close[i] = src2[i];
            cur_ = -1;
        }
    }

    /* -------------------------------------------------------------- report */

    void report(FILE *out, const char *where) const
    {
        if (!out) return;
        /* Silence is never success, but a run that never asked for this
         * instrument should say exactly that in one line and stop -- a full
         * receipt of zeros on every boot in the tree would be noise that trains
         * readers to skip the line that matters. */
        arm_.emit(out);
        if (arm_.state() == ns_instrument::ARM_NOT_REQUESTED)
            return;
        fprintf(out, "[DWELLWORK] %s armed=%d base=0x%08x (from [$1804]-0x6a6e=0x%08x, "
                     "[$0570]-0x4ba8=0x%08x, agree=%d, derive_tries=%llu)\n",
                where, armed_ ? 1 : 0, base_, base_a_, base_b_, base_agree_,
                (unsigned long long)derive_tries_);
        fprintf(out, "[DWELLWORK] %s raw_hook_calls=%llu deduped_68k_dispatches=%llu "
                     "windows_opened=%llu windows_recorded=%d\n",
                where, (unsigned long long)raw_calls_,
                (unsigned long long)dedup_calls_,
                (unsigned long long)opens_, nwin_);

        /* The control that makes a never-closed window interpretable. */
        open_seen_.report(out, "[DWELLWORK] CONTROL open-landmark +0x7836");
        exit_seen_.report(out, "[DWELLWORK] CONTROL exit-band (any member)");
        fprintf(out, "[DWELLWORK] CONTROL exit-band per member run-wide:");
        for (int i = 0; i < DW_EXIT_N; i++)
            fprintf(out, " +%04x:%llu", dw_exit_offsets()[i],
                    (unsigned long long)exit_run_[i]);
        fprintf(out, "  <-- if EVERY member is 0 this run cannot distinguish "
                     "'long dwell' from 'unobservable endpoint'\n");

        for (int i = 0; i < nwin_; i++) {
            const Window &w = w_[i];
            const double dur = (w.closed ? w.t_close : 0.0) - w.t_open;
            fprintf(out, "[DWELLWORK] W%d %s t_open=%.6f%s", i,
                    w.closed ? "CLOSED" : "OPEN-AT-EXIT", w.t_open - t0_,
                    w.closed ? "" : "  <-- CENSORED: dwell > (run end - t_open)");
            if (w.closed)
                fprintf(out, " closed_at=+0x%04x dwell_host_s=%.6f", w.closed_at_off, dur);
            fprintf(out, "\n");
            if (w.raw == 0) {
                fprintf(out, "[DWELLWORK] W%d = NON-MEASUREMENT (no hook call was "
                             "observed while this window was open)\n", i);
                continue;
            }
            fprintf(out, "[DWELLWORK] W%d fetches=%llu outside_payload=%llu "
                         "excursions=%llu raw_hook_calls=%llu dedup_factor=%.2f\n",
                    i, (unsigned long long)w.fetches,
                    (unsigned long long)w.outside,
                    (unsigned long long)w.excursions,
                    (unsigned long long)w.raw,
                    w.fetches ? (double)w.raw / (double)w.fetches : 0.0);
            if (!w.closed)
                /* MEASURED DEFECT, found in this instrument's own first ladder: an
                 * unclosed window has NO close-endpoint read, so ticks_close is
                 * still 0 and the delta printed as -659 -- a number with no
                 * referent, in the exact place a reader looks for the service
                 * count. A censored window has no delta, and must say so. */
                fprintf(out, "[DWELLWORK] W%d ticks = NON-MEASUREMENT (the window never "
                             "closed, so no close-endpoint read was taken; ticks_open=%u "
                             "is the only reading and there is NO delta)\n",
                        i, w.ticks_open);
            else if (!w.ticks_ok)
                fprintf(out, "[DWELLWORK] W%d ticks = NON-MEASUREMENT (guest read "
                             "refused)\n", i);
            else if (!w.ticks_consistent)
                fprintf(out, "[DWELLWORK] W%d TICKS-READ-INCONSISTENT (two back-to-back "
                             "reads disagreed) -- endpoint DISQUALIFIED\n", i);
            else
                fprintf(out, "[DWELLWORK] W%d ticks_open=%u ticks_close=%u "
                             "ticks_delta=%d  (EVENT COUNT, NOT A CLOCK)\n",
                        i, w.ticks_open, w.ticks_close,
                        (int)(w.ticks_close - w.ticks_open));
            if (w.lanes_have) {
                static const char *ln[DW_LANES] = {
                    "legacy-blocks", "ijit-dispatch", "arena-insn", "interp-insn"
                };
                fprintf(out, "[DWELLWORK] W%d arena-work deltas:", i);
                for (int k = 0; k < DW_LANES; k++)
                    fprintf(out, " %s=%llu", ln[k],
                            (unsigned long long)(w.lanes_close[k] >= w.lanes_open[k]
                                ? w.lanes_close[k] - w.lanes_open[k] : 0));
                fprintf(out, "  (ns_arena_work units; NOT summable with fetches)\n");
            }
        }
    }

    /* Test-only accessors.  Deliberately NOT on the counting quantities that can
     * be zero -- those leave only through report(). */
    int windows() const { return nwin_; }
    const Window &window(int i) const { return w_[i]; }

private:
    ns_instrument::Arming  arm_;
    ns_instrument::Measure open_seen_, exit_seen_;
    Read32   rd_;
    LaneSnap lane_src_;
    bool     armed_;
    uint32_t base_, base_a_, base_b_;
    bool     have_base_;
    int      base_agree_;
    uint64_t derive_tries_;
    double   t0_;
    uint64_t raw_calls_, dedup_calls_;
    uint32_t prev_r24_;
    bool     have_prev_;
    int      cur_, nwin_;
    uint64_t opens_;
    int      inside_prev_;
    Window   w_[DW_MAX_WINDOWS];
    uint64_t exit_run_[DW_EXIT_N];
};

}  /* namespace ns_dwell_work */

#endif  /* NS_DWELL_WORK_H */
