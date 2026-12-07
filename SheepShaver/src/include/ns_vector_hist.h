/*
 *  ns_vector_hist.h -- NAME THE INTERRUPT WE SERVICE INSIDE THE UNMASK DWELL,
 *                      per exception vector, on OUR machine.
 *
 *  ISSUE #1166.  WHY THIS EXISTS.
 *
 *  `docs/newworld-boot/I1166-IN-DWELL-WORK.md` measured, in the guest's own
 *  units, that inside `StartVM`'s IPL-7 unmask dwell we do the HEALTHY amount of
 *  work at gates ON (18,839 68k fetches against the oracle's 16,265..20,863) and
 *  absorb 113 interrupt services against its 71..94 -- but it left TWO things
 *  open, both of which turn on the identity of the interrupt:
 *
 *    1. THE PER-SERVICE COST GAP.  Ours is ~167 68k fetches per service, the
 *       oracle's 222..229 -- consistently CHEAPER.  Either we service a
 *       DIFFERENT (cheaper) source, or the SAME source down a SHORTER path
 *       because we skip work the real machine does.  Those are very different
 *       findings and one of them is a fidelity defect.  Nothing measured so far
 *       distinguishes them, because nothing on our side names a vector.
 *
 *    2. THE REFILL TERM of the drain-vs-refill margin.  113 services in 0.123 s
 *       is ~920/s; a 60 Hz source supplies ~7 in that interval.  So most of what
 *       we drain was either ALREADY PENDING when the mask lifted (a backlog) or
 *       arrives far faster than 60 Hz (a refill).  The oracle saw the same shape
 *       and labelled "held-off backlog" explicitly as INFERENCE, not
 *       measurement.  Separating the two needs an arrival rate measured OUTSIDE
 *       the window and a time profile measured INSIDE it.
 *
 *  ⛔ THE ORACLE'S VECTOR IDENTITY IS NOT CARRIED ACROSS.  The QEMU lane saw
 *  every one of its services through its stub 22, with stub 26 at zero, and said
 *  in terms that this is a QEMU-MODEL fact.  This header derives ours
 *  independently, from our own guest, and never compares stub indices with that
 *  document except as a separately-labelled aside.
 *
 *  ------------------------------------------------------- HOW A VECTOR IS SEEN
 *  `ptch` 420 builds and installs its OWN 68k VBR forwarding table.  From the
 *  committed listing docs/newworld-boot/I1151-PTCH420-VM-ENGINE-DISASM.txt:
 *
 *      4576: lea %pc@(0x46a2),%a0     ; a0 = stub area start
 *      457a: exg %d0,%a0
 *      457c: andil #-4,%d0            ; ... rounded DOWN to a longword: 0x46a0
 *      4582: exg %d0,%a0
 *      4584: lea %pc@(0x4822),%a1     ; a1 = one past the last stub
 *      4588: movew #63,%d0            ; 64 iterations
 *      458c: subql #6,%a1             ; <- each stub is SIX bytes
 *      458e: movel %a1,%a0@-          ; ... written into the table BACKWARDS
 *      4590: dbf %d0,0x458c
 *      4594: movel 0x70,%a0@(112)     ; vector 28 kept pointing at the original
 *      459a: movec %a0,%vbr           ; <- INSTALL
 *
 *  Sixty-four longwords written with pre-decrement from 0x46a0 downwards puts
 *  the TABLE at payload +0x45a0..+0x46a0, and vector i's longword at
 *  +0x45a0 + 4*i holds +0x46a2 + 6*i.  So
 *
 *          STUB INDEX == 68k EXCEPTION VECTOR NUMBER,
 *
 *  and the stub bodies confirm it independently: the listing shows
 *  `jmp @(c)@(0)` at +0x46b4, `jmp @(10)@(0)` at +0x46ba, `jmp @(14)@(0)` at
 *  +0x46c0 -- a memory-indirect jump whose displacement is 4*i, i.e. each stub
 *  forwards through the ORIGINAL low-memory vector table entry for its own
 *  vector.  Index and displacement agree at every stub the listing renders, and
 *  the arithmetic is checked in the unit suite rather than asserted here.
 *
 *  Because ptch 420 installs this table itself, observing r24 at a stub leader
 *  is observing an exception DISPATCH, with the vector number carried by the
 *  ADDRESS.  No PIC read, no SR read, no machine-layer address is involved --
 *  which is exactly why it can be compared with a different emulator's answer.
 *
 *  ------------------------------------------------------------------ DOMAIN
 *  services        deduped r24 transitions landing exactly on a stub LEADER,
 *                  i.e. r24 == base + 0x46a2 + 6*i + 2 (the DR's prefetch
 *                  convention: r24 is leader + 2, always, whatever the
 *                  instruction's length).  ONE per exception dispatch through
 *                  the installed table.
 *
 *                  ⚠ THIS IS NOT "all interrupts".  It is every exception that
 *                  goes through ptch 420's OWN VBR while that VBR is installed.
 *                  An exception taken while some other VBR is live, or a service
 *                  the arena delivers without a 68k exception at all, is INVISIBLE
 *                  here.  That is why the run-wide totals and the builder control
 *                  are printed: they say whether the table was installed and used
 *                  at all, which bounds the blindness instead of hiding it.
 *
 *  in-window       services between the unmask (+0x7836) and the exit band, the
 *                  IDENTICAL window ns_dwell_work.h scores, so the two lanes'
 *                  counts adjudicate each other.  ns_dwell_work counts services
 *                  by the Ticks ($016A) delta -- an inference; this counts them
 *                  by dispatch address -- a direct observation.  Agreement is a
 *                  receipt; disagreement is a finding, and the report prints
 *                  both rather than picking one.
 *
 *  pre / post      services observed BEFORE the first window opens and AFTER it
 *                  closes, with the host interval each was observed over.  These
 *                  give the BACKGROUND ARRIVAL RATE measured on our own machine,
 *                  which is the refill term the margin model has never had.
 *
 *  gap_before      host seconds from the LAST pre-window service to the window
 *                  open.  If the IPL-7 section really holds interrupts off, this
 *                  is the length of the hold -- and backlog is bounded above by
 *                  gap_before * arrival_rate.  A short gap with a large in-window
 *                  count REFUTES the backlog reading directly.
 *
 *  log-time bins   in-window services binned by host time since the window
 *                  opened, in POWER-OF-TWO milliseconds.  Online, unbounded, no
 *                  cap.  This is the shape test and it is the point:
 *                    - a BACKLOG drained at maximum rate piles into the earliest
 *                      bins and stops;
 *                    - STEADY ARRIVALS give counts that roughly DOUBLE per bin
 *                      (each bin is twice as wide as the one before it);
 *                    - a mixture shows both, and the crossover is readable.
 *                  Bin widths double, so "flat" counts across bins already mean
 *                  a falling rate.  The report prints per-bin RATE as well as
 *                  count so the reader never has to do that division.
 *
 *  ------------------------------------------------------------------- COST
 *  On the hot path: one compare against a cached r24 (shared with nothing -- this
 *  lane dedups independently), then a range test and a modulo only for r24 values
 *  inside a 384-byte window.  No clock read except at window open/close and on an
 *  actual service.  Default-inert: unarmed unless NS_M18_VECTOR_HIST is set, and
 *  the Arming receipt says which.
 *
 *  ⛔ REGISTER THE ATEXIT HOOK LATE.  main_unix.cpp's [DUMP-DONE] atexit handler
 *  calls _exit(0), so LIFO unwinding stops there and EVERYTHING registered
 *  earlier -- static init included -- is skipped on every NS_TERM_DUMP boot.
 *  That silently cost the sibling lane its first smoke run.  The wiring in
 *  ppc-cpu.cpp registers from both static init and the first dispatch, behind a
 *  once-guard; do not "simplify" it.
 */

#ifndef NS_VECTOR_HIST_H
#define NS_VECTOR_HIST_H

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "ns_instrument_guard.h"
#include "ns_dwell_work.h"   /* dw_read_ticks: the SAME $016A splice, reused not rebuilt */

namespace ns_vector_hist {

/* ---------------------------------------------------------------- landmarks */
/* All payload-relative.  Content, not addresses: these cross the ROM-family gap
 * the way selectors do.  Source: I1151-PTCH420-VM-ENGINE-DISASM.txt. */
enum {
    VH_STUB_FIRST   = 0x46a2,   /* stub for vector 0                          */
    VH_STUB_STRIDE  = 6,        /* `subql #6,%a1` -- six bytes per stub        */
    VH_NSTUB        = 64,       /* `movew #63,%d0` + dbf -- 64 iterations      */
    VH_VBR_TABLE    = 0x45a0,   /* 0x46a0 - 64*4, the table `movec` installs   */
    VH_OFF_INSTALL  = 0x459a,   /* movec %a0,%vbr -- the install itself        */
    VH_OFF_BUILDER  = 0x4576,   /* lea %pc@(0x46a2),%a0 -- builder entry       */

    /* The dwell window, IDENTICAL to ns_dwell_work.h's.  Duplicated as
     * constants rather than included so the two lanes stay independently
     * auditable; the unit suite pins them equal. */
    VH_OFF_UNMASK   = 0x7836,
    VH_PAYLOAD_LEN  = 0x7c20,

    VH_BASECELL_A   = 0x1804, VH_BASEDELTA_A = 0x6a6e,
    VH_BASECELL_B   = 0x0570, VH_BASEDELTA_B = 0x4ba8
};

enum { VH_EXIT_N = 6 };
inline const uint32_t *vh_exit_offsets(void)
{
    static const uint32_t v[VH_EXIT_N] = {
        0x78aa, 0x78ac, 0x78b0, 0x78f0, 0x78f6, 0x78f8
    };
    return v;
}

/* Architectural names for the 68k exception vectors, so the receipt does not
 * hand the reader a bare number to look up.  These are 68k ARCHITECTURE facts
 * (M68000PRM table 8-2), not facts about our machine or about QEMU. */
inline const char *vh_vector_name(int v)
{
    switch (v) {
    case 0:  return "reset SSP";
    case 1:  return "reset PC";
    case 2:  return "bus error";
    case 3:  return "address error";
    case 4:  return "illegal instruction";
    case 5:  return "zero divide";
    case 6:  return "CHK/CHK2";
    case 7:  return "TRAPcc/TRAPV";
    case 8:  return "privilege violation";
    case 9:  return "trace";
    case 10: return "line 1010 emulator (A-trap)";
    case 11: return "line 1111 emulator (F-line)";
    case 12: return "reserved (12)";
    case 13: return "coprocessor protocol violation";
    case 14: return "format error";
    case 15: return "uninitialized interrupt";
    case 24: return "spurious interrupt";
    case 25: return "level 1 autovector";
    case 26: return "level 2 autovector";
    case 27: return "level 3 autovector";
    case 28: return "level 4 autovector";
    case 29: return "level 5 autovector";
    case 30: return "level 6 autovector";
    case 31: return "level 7 autovector (NMI)";
    default:
        if (v >= 16 && v <= 23) return "reserved (16-23)";
        if (v >= 32 && v <= 47) return "TRAP #0-15";
        if (v >= 48 && v <= 63) return "FP/MMU/reserved (48-63)";
        return "?";
    }
}

/* Log2-millisecond bins for the in-window time profile.  Bin k covers
 * [2^(k-1), 2^k) ms for k>=1, bin 0 covers [0,1) ms, and the last bin is the
 * open-ended tail.  18 bins reaches ~2 minutes, which covers the all-off arm. */
enum { VH_NBIN = 18 };
inline int vh_bin_of(double dt_s)
{
    if (dt_s < 0.0) return 0;
    double ms = dt_s * 1000.0;
    if (ms < 1.0) return 0;
    int k = 1;
    double hi = 2.0;
    while (k < VH_NBIN - 1 && ms >= hi) { hi *= 2.0; k++; }
    return k;
}
/* Upper edge of bin k in milliseconds (the tail bin reports 0 = unbounded). */
inline double vh_bin_hi_ms(int k)
{
    if (k <= 0) return 1.0;
    if (k >= VH_NBIN - 1) return 0.0;
    double hi = 2.0;
    for (int i = 1; i < k; i++) hi *= 2.0;
    return hi;
}
inline double vh_bin_lo_ms(int k)
{
    if (k <= 0) return 0.0;
    double lo = 1.0;
    for (int i = 1; i < k; i++) lo *= 2.0;
    return lo;
}

typedef int (*Read32)(uint32_t va, uint32_t *out);

/* Low-memory longword holding vector i's handler: the stub does jmp ([4*i]). */
inline uint32_t vh_lowmem_vector_addr(int i) { return (uint32_t)(4 * i); }

enum { VH_SAMPLES = 192 };      /* exact (vector, dt) for the first N services */

struct Sample { uint8_t vec; float dt_s; };

class VectorHist {
public:
    VectorHist()
        : arm_("NS_M18_VECTOR_HIST",
               "the guest executes ptch 420 +0x7836 (StartVM's IPL-7 unmask) at "
               "least once, AND the payload base is derivable and cross-checked "
               "from BOTH [$1804]-0x6a6e and [$0570]-0x4ba8"),
          svc_("NS_M18_VECTOR_HIST", "exception dispatches through ptch 420's VBR",
               "deduped 68k dispatches observed by this site"),
          install_("NS_M18_VECTOR_HIST/install",
                   "executions of +0x459a (movec %a0,%vbr)",
                   "deduped 68k dispatches observed by this site"),
          armed_(false), have_base_(false), base_(0), base_a_(0), base_b_(0),
          base_agree_(0), derive_tries_(0), t0_(0.0), t_arm_(0.0),
          prev_r24_(0), have_prev_(false), dedup_(0),
          win_state_(0), t_open_(0.0), t_close_(0.0), closed_at_(0),
          opens_(0), pre_n_(0), t_pre_first_(0.0), t_pre_last_(0.0),
          win_n_(0), post_n_(0), t_post_last_(0.0), rd_(0),
          tk_arm_(0), tk_open_(0), tk_close_(0),
          tk_arm_ok_(0), tk_open_ok_(0), tk_close_ok_(0),
          tk_arm_cons_(0), tk_open_cons_(0), tk_close_cons_(0), nsamp_(0),
          win_first_dt_(-1.0), win_last_dt_(-1.0), min_gap_(-1.0), t_prev_svc_(-1.0)
    {
        memset(run_, 0, sizeof run_);
        memset(words_, 0, sizeof words_);
        memset(pre_, 0, sizeof pre_);
        memset(win_, 0, sizeof win_);
        memset(post_, 0, sizeof post_);
        memset(bin_, 0, sizeof bin_);
        memset(samp_, 0, sizeof samp_);
        memset(exit_run_, 0, sizeof exit_run_);
    }

    void request(bool yes) { arm_.request(yes); }
    void refuse(const char *why) { armed_ = false; arm_.refuse(why); }
    bool armed() const { return armed_; }
    bool have_base() const { return have_base_; }
    uint32_t base() const { return base_; }
    uint32_t open_r24() const { return base_ + (uint32_t)VH_OFF_UNMASK + 2u; }
    uint32_t stub_r24(int i) const
    { return base_ + (uint32_t)VH_STUB_FIRST + (uint32_t)(VH_STUB_STRIDE * i) + 2u; }

    /* Same two-source cross-checked derivation as the dwell lane.  A single
     * source would be a forge waiting to happen; a disagreeing pair NEVER arms. */
    bool derive_base(Read32 rd)
    {
        if (have_base_) return true;
        derive_tries_++;
        uint32_t a = 0, b = 0;
        if (!rd || !rd(VH_BASECELL_A, &a) || !rd(VH_BASECELL_B, &b)) return false;
        if (a < VH_BASEDELTA_A || b < VH_BASEDELTA_B) return false;
        base_a_ = a - (uint32_t)VH_BASEDELTA_A;
        base_b_ = b - (uint32_t)VH_BASEDELTA_B;
        if (base_a_ == 0) return false;
        base_agree_ = (base_a_ == base_b_);
        if (!base_agree_) return false;
        base_ = base_a_;
        have_base_ = true;
        return true;
    }

    void arm(double t0, double now, Read32 rd)
    {
        armed_ = true; t0_ = t0; t_arm_ = now; rd_ = rd; arm_.arm();
        /* Ticks at ARM.  The sibling lane samples $016A only at the two window
         * endpoints, which cannot say whether an in-window Ticks rate is a local
         * burst or simply what the counter does all run.  That distinction is
         * exactly what separates "Ticks counts our services" from "Ticks is
         * advanced by something else"; both are live readings of the same run. */
        tk_arm_ok_ = ns_dwell_work::dw_read_ticks(rd_, &tk_arm_, &tk_arm_cons_);
    }

    /* ------------------------------------------------------------- observe */
    void observe(uint32_t r24, double now)
    {
        if (!armed_ || !have_base_) return;
        if (have_prev_ && r24 == prev_r24_) return;   /* one row per 68k insn */
        prev_r24_ = r24; have_prev_ = true;
        dedup_++;
        svc_.witnessed(); install_.witnessed();

        /* window open/close, identical endpoints to ns_dwell_work */
        if (r24 == open_r24()) {
            opens_++;
            /* Only the FIRST window is scored -- the sibling dwell lane reports
             * windows_opened=1 in every run so far, and a second one would have
             * no oracle counterpart.  A later open is COUNTED (so it cannot be
             * silent) and does not disturb the scored window. */
            if (win_state_ == 0) {
                win_state_ = 1; t_open_ = now;
                tk_open_ok_ = ns_dwell_work::dw_read_ticks(rd_, &tk_open_, &tk_open_cons_);
            }
            return;                 /* the unmask itself is not in-window work */
        }
        if (r24 == base_ + (uint32_t)VH_OFF_INSTALL + 2u) install_.hit();

        for (int i = 0; i < VH_EXIT_N; i++) {
            if (r24 == base_ + vh_exit_offsets()[i] + 2u) {
                exit_run_[i]++;
                if (win_state_ == 1) {
                    win_state_ = 2; t_close_ = now; closed_at_ = vh_exit_offsets()[i];
                    t_post_last_ = now;
                    tk_close_ok_ = ns_dwell_work::dw_read_ticks(rd_, &tk_close_, &tk_close_cons_);
                }
                break;
            }
        }

        /* a stub leader?  vector number is carried by the address */
        const uint32_t off = r24 - 2u - base_;
        if (off < (uint32_t)VH_STUB_FIRST) return;
        const uint32_t rel = off - (uint32_t)VH_STUB_FIRST;
        if (rel >= (uint32_t)(VH_STUB_STRIDE * VH_NSTUB)) return;
        /* EVERY word of the stub, leader or not.  The oracle counted words and
         * divided by three to get exceptions (213/3 = 71 = its Ticks delta); the
         * words-per-leader ratio printed from this is the DIRECT check that our
         * leader-only rule is not undercounting dispatches. */
        words_[rel / (uint32_t)VH_STUB_STRIDE]++;
        if (rel % (uint32_t)VH_STUB_STRIDE) return;    /* mid-stub word, not a leader */
        const int v = (int)(rel / (uint32_t)VH_STUB_STRIDE);

        svc_.hit();
        run_[v]++;
        if (win_state_ == 0) {
            if (pre_n_ == 0) t_pre_first_ = now;
            pre_n_++; t_pre_last_ = now;
            pre_[v]++;
        } else if (win_state_ == 1) {
            win_n_++; win_[v]++;
            const double dt = now - t_open_;
            if (win_first_dt_ < 0.0) win_first_dt_ = dt;
            win_last_dt_ = dt;
            if (t_prev_svc_ >= 0.0) {
                const double g = now - t_prev_svc_;
                if (min_gap_ < 0.0 || g < min_gap_) min_gap_ = g;
            }
            t_prev_svc_ = now;
            bin_[vh_bin_of(dt)]++;
            if (nsamp_ < VH_SAMPLES) {
                samp_[nsamp_].vec = (uint8_t)v;
                samp_[nsamp_].dt_s = (float)dt;
                nsamp_++;
            }
        } else {
            post_n_++; post_[v]++; t_post_last_ = now;
        }
    }

    /* -------------------------------------------------------------- report */
    void report(FILE *out, const char *where, double now)
    {
        if (!out) return;
        arm_.emit(out);
        if (arm_.state() == ns_instrument::ARM_NOT_REQUESTED) return;

        fprintf(out, "[VECHIST] %s armed=%d base=0x%08x (from [$1804]-0x6a6e=0x%08x, "
                     "[$0570]-0x4ba8=0x%08x, agree=%d, derive_tries=%llu)\n",
                where, armed_ ? 1 : 0, base_, base_a_, base_b_, base_agree_,
                (unsigned long long)derive_tries_);
        fprintf(out, "[VECHIST] %s vbr_table=+0x%04x stubs=+0x%04x..+0x%04x stride=%d "
                     "n=%d  (stub index == 68k vector number; see header)\n",
                where, VH_VBR_TABLE, VH_STUB_FIRST,
                VH_STUB_FIRST + VH_STUB_STRIDE * VH_NSTUB, VH_STUB_STRIDE, VH_NSTUB);
        fprintf(out, "[VECHIST] %s deduped_68k_dispatches=%llu windows_opened=%llu "
                     "window_state=%s\n",
                where, (unsigned long long)dedup_, (unsigned long long)opens_,
                win_state_ == 0 ? "NEVER-OPENED" :
                win_state_ == 1 ? "OPEN-AT-EXIT (CENSORED)" : "CLOSED");

        /* --- observability controls: a zero below must be interpretable ----- */
        svc_.report(out, "[VECHIST] CONTROL services run-wide");
        install_.report(out, "[VECHIST] CONTROL VBR install +0x459a");
        fprintf(out, "[VECHIST] CONTROL exit-band per member run-wide:");
        for (int i = 0; i < VH_EXIT_N; i++)
            fprintf(out, " +%04x:%llu", vh_exit_offsets()[i],
                    (unsigned long long)exit_run_[i]);
        fprintf(out, "\n");

        if (!svc_.is_measurement()) {
            fprintf(out, "[VECHIST] %s NO VECTOR HISTOGRAM: the liveness witness is 0 "
                         "-- this site never observed a dispatch, so every per-vector "
                         "count below would be a NON-MEASUREMENT\n", where);
            return;
        }

        /* ------------------------------------------------- per-vector table */
        uint64_t run_tot = 0, pre_tot = 0, win_tot = 0, post_tot = 0;
        int nz = 0;
        for (int v = 0; v < VH_NSTUB; v++) {
            run_tot += run_[v]; pre_tot += pre_[v];
            win_tot += win_[v]; post_tot += post_[v];
            if (run_[v]) nz++;
        }
        fprintf(out, "[VECHIST] %s per-vector (only non-zero rows; "
                     "run=pre+in-window+post):\n", where);
        if (run_tot == 0) {
            fprintf(out, "[VECHIST]   NONE -- zero exception dispatches through this "
                         "VBR run-wide, with witness %llu.  Either ptch 420's table "
                         "was never installed (see the install control above) or every "
                         "service on this arm is delivered without a 68k exception "
                         "through it.  This is a BOUNDED negative, not a vector count.\n",
                    (unsigned long long)svc_.witness_count());
        } else {
            for (int v = 0; v < VH_NSTUB; v++) {
                if (!run_[v]) continue;
                fprintf(out, "[VECHIST]   vec %2d (+0x%04x) %-32s run=%llu pre=%llu "
                             "in-window=%llu post=%llu words=%llu words_per_leader=%.2f\n",
                        v, VH_STUB_FIRST + VH_STUB_STRIDE * v, vh_vector_name(v),
                        (unsigned long long)run_[v], (unsigned long long)pre_[v],
                        (unsigned long long)win_[v], (unsigned long long)post_[v],
                        (unsigned long long)words_[v],
                        run_[v] ? (double)words_[v] / (double)run_[v] : 0.0);
            }
            /* LIVE verification of the whole claim, from the guest, in this run.
             * The listing says vector i's table slot at +0x45a0+4i holds the stub
             * at +0x46a2+6i; if the guest disagrees, every vector LABEL above is
             * void and must not be quoted.  A listing is not an oracle for a
             * running guest -- and this lane's entire answer is a label. */
            fprintf(out, "[VECHIST] %s VBR-TABLE LIVE CHECK (guest read of "
                         "base+0x45a0+4i, must equal base+0x46a2+6i):\n", where);
            if (!rd_) {
                fprintf(out, "[VECHIST]   NO READER -- the table was never verified in "
                             "this run; the vector labels rest on the listing alone\n");
            } else {
                int checked = 0, agree = 0, refused = 0;
                int win_checked = 0, win_agree = 0;
                for (int v = 0; v < VH_NSTUB; v++) {
                    if (!run_[v]) continue;
                    uint32_t slot = 0;
                    const uint32_t slot_va = base_ + (uint32_t)VH_VBR_TABLE + 4u * (uint32_t)v;
                    const uint32_t want = base_ + (uint32_t)VH_STUB_FIRST
                                        + (uint32_t)(VH_STUB_STRIDE * v);
                    checked++;
                    if (!rd_(slot_va, &slot)) {
                        refused++;
                        fprintf(out, "[VECHIST]   vec %2d slot@0x%08x REFUSED (guest read "
                                     "failed) -- NOT a mismatch and NOT a confirmation\n",
                                v, slot_va);
                        continue;
                    }
                    const int ok = (slot == want);
                    if (ok) agree++;
                    if (win_[v]) { win_checked++; if (ok) win_agree++; }
                    uint32_t handler = 0;
                    const int hok = rd_(vh_lowmem_vector_addr(v), &handler);
                    fprintf(out, "[VECHIST]   vec %2d slot@0x%08x=0x%08x want=0x%08x %s "
                                 "| forwards through low-mem [0x%02x] = ",
                            v, slot_va, slot, want, ok ? "AGREE" : "*** MISMATCH ***",
                            vh_lowmem_vector_addr(v));
                    if (hok) fprintf(out, "0x%08x\n", handler);
                    else     fprintf(out, "REFUSED\n");
                }
                fprintf(out, "[VECHIST]   checked=%d agree=%d refused=%d "
                             "in-window-vectors checked=%d agree=%d%s\n",
                        checked, agree, refused, win_checked, win_agree,
                        (win_checked && win_agree == win_checked)
                          ? "  <-- every vector that fired IN-WINDOW is live-confirmed: "
                            "stub index == vector number for the vectors this lane's "
                            "answer rests on"
                          : "  <-- AT LEAST ONE IN-WINDOW VECTOR IS NOT CONFIRMED: do not "
                            "quote its number");
                if (agree != checked)
                    fprintf(out, "[VECHIST]   NOTE: a MISMATCHING slot is not an instrument "
                                 "fault -- it means the guest has RE-POINTED that vector away "
                                 "from ptch 420's stub since the table was installed, so any "
                                 "dispatch this lane attributed to it happened under a "
                                 "different table and its label is unwarranted.\n");
            }
        }
        fprintf(out, "[VECHIST] %s totals run=%llu pre=%llu in-window=%llu post=%llu "
                     "distinct_vectors=%d\n",
                where, (unsigned long long)run_tot, (unsigned long long)pre_tot,
                (unsigned long long)win_tot, (unsigned long long)post_tot, nz);

        /* ------------------------------------- backlog versus arrivals ------ */
        const double t_end = now;
        /* THE DENOMINATOR IS THE OBSERVABLE INTERVAL, not first-to-last service.
         * The smoke boot made this concrete: seven pre-window services arrived
         * inside 342 us and first-to-last yielded "17,544/s", a number with no
         * referent as a background rate.  The interval this instrument could have
         * seen a pre-window service in is arm -> window open, and that is what a
         * rate must be divided by. */
        const double pre_span  = (win_state_ != 0 && t_open_ > t_arm_)
                                 ? (t_open_ - t_arm_) : -1.0;
        const double pre_burst = (pre_n_ >= 2) ? (t_pre_last_ - t_pre_first_) : -1.0;
        const double post_span = (win_state_ == 2) ? (t_end - t_close_) : -1.0;
        const double pre_rate  = (pre_span  > 0.0) ? (double)pre_n_ / pre_span : -1.0;
        const double post_rate = (post_span > 0.0 && post_n_ > 0)
                                 ? (double)post_n_ / post_span : -1.0;
        const double gap_before = (pre_n_ > 0 && win_state_ != 0)
                                  ? (t_open_ - t_pre_last_) : -1.0;
        const double dwell = (win_state_ == 2) ? (t_close_ - t_open_) : -1.0;

        fprintf(out, "[VECHIST] %s ARRIVAL background: pre n=%llu over %.6f s "
                     "(arm..open; the services themselves spanned %.6f s) -> ",
                where, (unsigned long long)pre_n_, pre_span, pre_burst);
        if (pre_rate >= 0.0) fprintf(out, "%.1f/s", pre_rate);
        else fprintf(out, "NON-MEASUREMENT (fewer than 2 pre-window services)");
        fprintf(out, " | post n=%llu over %.6f s -> ", (unsigned long long)post_n_, post_span);
        if (post_rate >= 0.0) fprintf(out, "%.1f/s", post_rate);
        else fprintf(out, "NON-MEASUREMENT (window never closed, or no post service)");
        fprintf(out, "\n");

        if (win_state_ == 1) {
            fprintf(out, "[VECHIST] %s WINDOW CENSORED -- it never closed, so the "
                         "in-window rate has no denominator and NO backlog/arrival "
                         "split is offered.  The per-vector in-window column above is "
                         "still a count, over an interval of UNKNOWN length.\n", where);
        } else if (win_state_ == 0) {
            fprintf(out, "[VECHIST] %s WINDOW NEVER OPENED -- the +0x7836 unmask was "
                         "not observed.  Nothing here is about the dwell.\n", where);
        } else {
            const double in_rate = dwell > 0.0 ? (double)win_n_ / dwell : -1.0;
            fprintf(out, "[VECHIST] %s WINDOW closed_at=+0x%04x dwell=%.6f s "
                         "services=%llu in-window rate=%.1f/s (burst factor vs pre "
                         "background = ", where, closed_at_, dwell,
                    (unsigned long long)win_n_, in_rate);
            if (pre_rate > 0.0 && in_rate >= 0.0) fprintf(out, "%.1fx)", in_rate / pre_rate);
            else fprintf(out, "NON-MEASUREMENT)");
            fprintf(out, "\n");

            fprintf(out, "[VECHIST] %s BACKGROUND CHOICE: the POST rate is measured over "
                         "the longest interval in the run and is the background this lane "
                         "quotes; the PRE rate shares its denominator with the boot phase "
                         "the instrument armed in and is printed for contrast, not as the "
                         "refill term.\n", where);
            if (post_rate > 0.0 && dwell > 0.0)
                fprintf(out, "[VECHIST] %s AT THE POST BACKGROUND: arrivals expected during "
                             "the dwell = %.1f, observed %llu (ratio %.1fx)\n",
                        where, dwell * post_rate, (unsigned long long)win_n_,
                        (dwell * post_rate) > 0.0
                          ? (double)win_n_ / (dwell * post_rate) : 0.0);
            /* MEASURED DEFECT IN THIS INSTRUMENT'S OWN FIRST LADDER (report-only,
             * fixed here): this line used to say "backlog UPPER BOUND at the
             * background rate" while computing with the PRE rate -- two lines
             * after the report had declared the POST rate to be the background it
             * quotes.  A reader would have inherited a bound off by two orders of
             * magnitude with the right label on it.  Both rates are now printed
             * and each is NAMED, because they answer different questions: the pre
             * rate says how much traffic this VBR was actually carrying in the
             * seconds before the unmask, and the post rate says how much it
             * carries when the machine is running normally. */
            fprintf(out, "[VECHIST] %s HOLD-OFF gap before the unmask = ", where);
            if (gap_before >= 0.0) fprintf(out, "%.6f s", gap_before);
            else fprintf(out, "NON-MEASUREMENT (no pre-window service)");
            fprintf(out, "\n[VECHIST]   backlog UPPER BOUND over that gap: at the POST "
                         "background (%.1f/s) = ", post_rate);
            if (gap_before >= 0.0 && post_rate > 0.0)
                fprintf(out, "%.1f services", gap_before * post_rate);
            else fprintf(out, "NON-MEASUREMENT");
            fprintf(out, "; at the PRE rate (%.1f/s) = ", pre_rate);
            if (gap_before >= 0.0 && pre_rate > 0.0)
                fprintf(out, "%.1f services", gap_before * pre_rate);
            else fprintf(out, "NON-MEASUREMENT");
            fprintf(out, "\n[VECHIST]   arrivals EXPECTED during the dwell: at the POST "
                         "background = ");
            if (dwell > 0.0 && post_rate > 0.0) fprintf(out, "%.1f", dwell * post_rate);
            else fprintf(out, "NON-MEASUREMENT");
            fprintf(out, "; at the PRE rate = ");
            if (dwell > 0.0 && pre_rate > 0.0) fprintf(out, "%.1f", dwell * pre_rate);
            else fprintf(out, "NON-MEASUREMENT");
            fprintf(out, "  (observed %llu -- if observed >> bound + expected on the "
                         "POST background, it is NEITHER backlog NOR background refill)\n",
                    (unsigned long long)win_n_);

            fprintf(out, "[VECHIST] %s in-window first service at +%.6f s, last at "
                         "+%.6f s, tightest inter-service gap %.6f s\n", where,
                    win_first_dt_, win_last_dt_, min_gap_);
        }

        /* ------------------------------------------- the Ticks cadence ------ */
        /* WHY THIS IS HERE.  The sibling lane counts services as the $016A delta;
         * this lane counts them at the dispatch address.  When the two disagree
         * the reader needs to know whether $016A advances at the guest's own
         * interrupt cadence at all -- so the counter is sampled at ARM, at OPEN
         * and at CLOSE, and BOTH rates are printed.  Ticks is an EVENT COUNT,
         * never a clock; these rates are advances per HOST second and are only
         * comparable with each other, within this one run. */
        {
            uint32_t tk_now = 0; int tk_now_cons = 0;
            const int tk_now_ok = rd_ ? ns_dwell_work::dw_read_ticks(rd_, &tk_now, &tk_now_cons) : 0;
            fprintf(out, "[VECHIST] %s TICKS ($016A) cadence: arm=%s open=%s close=%s "
                         "report=%s\n", where,
                    tk_arm_ok_   ? (tk_arm_cons_   ? "ok" : "INCONSISTENT") : "REFUSED",
                    tk_open_ok_  ? (tk_open_cons_  ? "ok" : "INCONSISTENT") : "REFUSED",
                    tk_close_ok_ ? (tk_close_cons_ ? "ok" : "INCONSISTENT") : "REFUSED",
                    tk_now_ok    ? (tk_now_cons    ? "ok" : "INCONSISTENT") : "REFUSED");
            if (tk_arm_ok_ && tk_open_ok_ && win_state_ != 0 && (t_open_ - t_arm_) > 0.0)
                fprintf(out, "[VECHIST]   arm..open   Ticks %u -> %u = %d over %.6f s "
                             "= %.1f advances/s\n", tk_arm_, tk_open_,
                        (int)(tk_open_ - tk_arm_), t_open_ - t_arm_,
                        (double)(int)(tk_open_ - tk_arm_) / (t_open_ - t_arm_));
            if (tk_open_ok_ && tk_close_ok_ && win_state_ == 2 && (t_close_ - t_open_) > 0.0)
                fprintf(out, "[VECHIST]   IN-WINDOW   Ticks %u -> %u = %d over %.6f s "
                             "= %.1f advances/s, against %llu exception dispatches "
                             "= %.2f Ticks per dispatch\n", tk_open_, tk_close_,
                        (int)(tk_close_ - tk_open_), t_close_ - t_open_,
                        (double)(int)(tk_close_ - tk_open_) / (t_close_ - t_open_),
                        (unsigned long long)win_n_,
                        win_n_ ? (double)(int)(tk_close_ - tk_open_) / (double)win_n_ : 0.0);
            if (tk_close_ok_ && tk_now_ok && win_state_ == 2 && (now - t_close_) > 0.0)
                fprintf(out, "[VECHIST]   close..end  Ticks %u -> %u = %d over %.6f s "
                             "= %.1f advances/s, against %llu exception dispatches "
                             "= %.2f Ticks per dispatch\n", tk_close_, tk_now,
                        (int)(tk_now - tk_close_), now - t_close_,
                        (double)(int)(tk_now - tk_close_) / (now - t_close_),
                        (unsigned long long)post_n_,
                        post_n_ ? (double)(int)(tk_now - tk_close_) / (double)post_n_ : 0.0);
        }

        /* --------------------------------- the shape: log-time bins --------- */
        if (win_n_ > 0) {
            fprintf(out, "[VECHIST] %s in-window TIME PROFILE (bin widths DOUBLE, so a "
                         "flat count column already means a FALLING rate; a drained "
                         "backlog piles into the early bins, steady arrivals give "
                         "roughly constant per-bin RATE):\n", where);
            for (int k = 0; k < VH_NBIN; k++) {
                if (!bin_[k]) continue;
                const double lo = vh_bin_lo_ms(k), hi = vh_bin_hi_ms(k);
                double width_s = (hi > 0.0) ? (hi - lo) / 1000.0 : -1.0;
                if (hi <= 0.0 && dwell > 0.0) width_s = dwell - lo / 1000.0;
                fprintf(out, "[VECHIST]   [%9.3f,%9.3f) ms  n=%llu",
                        lo, hi > 0.0 ? hi : -1.0, (unsigned long long)bin_[k]);
                if (width_s > 0.0)
                    fprintf(out, "  rate=%.1f/s", (double)bin_[k] / width_s);
                fprintf(out, "\n");
            }
        }

        /* ------------------------------- the first N services, verbatim ----- */
        if (nsamp_ > 0) {
            fprintf(out, "[VECHIST] %s first %d in-window services (vec@dt_ms):",
                    where, nsamp_);
            for (int i = 0; i < nsamp_; i++)
                fprintf(out, " %u@%.3f", (unsigned)samp_[i].vec,
                        (double)samp_[i].dt_s * 1000.0);
            fprintf(out, "\n");
        }
    }

    /* Test-only accessors.  Deliberately NOT the counting quantities that can be
     * zero -- those leave only through report(). */
    int window_state() const { return win_state_; }
    uint32_t closed_at() const { return closed_at_; }

private:
    ns_instrument::Arming      arm_;
    ns_instrument::Measure     svc_, install_;
    bool     armed_, have_base_;
    uint32_t base_, base_a_, base_b_;
    int      base_agree_;
    uint64_t derive_tries_;
    double   t0_, t_arm_;
    uint32_t prev_r24_;
    bool     have_prev_;
    uint64_t dedup_;

    int      win_state_;                     /* 0 pre, 1 open, 2 closed        */
    double   t_open_, t_close_;
    uint32_t closed_at_;
    uint64_t opens_;

    uint64_t pre_n_;
    double   t_pre_first_, t_pre_last_;
    uint64_t win_n_, post_n_;
    double   t_post_last_;

    uint64_t run_[VH_NSTUB], pre_[VH_NSTUB], win_[VH_NSTUB], post_[VH_NSTUB];
    uint64_t words_[VH_NSTUB];               /* ALL stub words, leader included */
    Read32   rd_;
    uint32_t tk_arm_, tk_open_, tk_close_;
    int      tk_arm_ok_, tk_open_ok_, tk_close_ok_;
    int      tk_arm_cons_, tk_open_cons_, tk_close_cons_;
    uint64_t bin_[VH_NBIN];
    uint64_t exit_run_[VH_EXIT_N];
    Sample   samp_[VH_SAMPLES];
    int      nsamp_;
    double   win_first_dt_, win_last_dt_, min_gap_, t_prev_svc_;
};

}  /* namespace ns_vector_hist */

#endif  /* NS_VECTOR_HIST_H */
