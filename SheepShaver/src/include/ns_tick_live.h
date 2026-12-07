/*
 *  ns_tick_live.h -- is guest Ticks ($16a) advancing, as seen from the CPU thread? (#2604)
 *
 *  WHY THIS EXISTS.  A 2026-10-22 golden boot spun for 30+ s in the ROM boot-volume search
 *  retry loop at 0x50003690 (`cmp.l $16a.w,d0; bcc.b`), whose exit condition is a Ticks
 *  count.  "The host 60 Hz tick stopped" was the first hypothesis, and nothing in the run
 *  could confirm or refute it: [TICK-HEALTH] prints only at a normal exit, and the harness
 *  killed the boot.  (Reading the retained [DR68K] d0 samples afterwards showed Ticks WAS
 *  advancing at ~60/s in that run -- a fact this line now prints directly.)
 *
 *  WHERE IT RUNS, AND WHY THERE.  The sample is taken on the CPU thread by the [HB] heartbeat
 *  (ppc-cpu.cpp), NOT on the tick thread.  A frozen-tick detector hosted on the tick thread
 *  would go silent in exactly the failure it exists to report; hosted on the CPU thread it is
 *  in-band for "the guest is running" and out-of-band for the producer being judged.  Plain
 *  terms: the thing that might stop is not the thing that reports.
 *
 *  WHAT ONE SAMPLE CARRIES (all read, never written):
 *    ticks       host view of the 32-bit word at 0x16a (ReadMacInt32), the same word
 *                tick60_bump_ticks() writes.  Whether the guest's own view of $16a is the
 *                same word is the low-memory alias contract's business, not established here.
 *    wakes       tick_func loop iterations, counted after its sleep returns (inhibited
 *                iterations included).  A delta of 0 means the host tick thread did not
 *                complete a single wake in the window: the host timer, the scheduler, or
 *                (NS_GUEST_CLOCK paced modes) the published guest clock stalled it.
 *    bumps       host rider writes to 0x16a (ticks_unix60, in Ticks units).
 *    owner_guest the host rider is retired because the guest's own VBL writer owns Ticks.
 *    inhibited   tick_inhibit is set (machine restart in progress).
 *
 *  WHAT IT DOES NOT MEASURE.  Tick lateness or jitter ([TICK-HEALTH] owns that), interrupt
 *  delivery to the guest, or whether the guest consumes Ticks.  ADVANCING says only that the
 *  word moved; it does not say it moved at 60 Hz -- the delta is printed so a reader can
 *  judge the rate against the window.  FROZEN is reported only when the CPU retired blocks
 *  in the same window, so an idle or stopped CPU never reads as a frozen clock.
 *
 *  Header-only, allocation-free, no emulator dependencies (unit-tested standalone by
 *  SheepShaver/src/machine/test_ns_tick_live.cpp).
 */

#ifndef NS_TICK_LIVE_H
#define NS_TICK_LIVE_H

#include <stdint.h>
#include <stdio.h>
#include <stddef.h>

namespace ns_tick_live {

struct Sample {
    uint32_t ticks;        /* [0x16a] host view */
    uint64_t wakes;        /* tick_func iterations, cumulative */
    uint64_t bumps;        /* host rider Ticks units written, cumulative */
    uint64_t cpu_blocks;   /* blocks retired by the CPU thread, cumulative */
    bool     owner_guest;  /* ticks_guest_owner != 0 */
    bool     inhibited;    /* tick_inhibit */
};

enum Verdict {
    TL_FIRST = 0,            /* no previous sample: no delta exists yet (not "0") */
    TL_ADVANCING,            /* [0x16a] changed in the window */
    TL_CPU_STILL,            /* [0x16a] unchanged but the CPU retired no blocks: not judged */
    TL_FROZEN_THREAD_SILENT, /* unchanged, CPU ran, tick thread completed 0 wakes */
    TL_FROZEN_INHIBITED,     /* unchanged, tick thread woke, tick_inhibit set */
    TL_FROZEN_GUEST_OWNER,   /* unchanged, tick thread woke, host rider retired to the guest */
    TL_FROZEN_RIDER_LOST,    /* unchanged although the rider wrote: something rewrote $16a */
    TL_FROZEN_RIDER_OFF      /* unchanged, tick thread woke, rider wrote nothing (opt-out?) */
};

inline bool is_frozen(Verdict v) { return v >= TL_FROZEN_THREAD_SILENT; }

inline const char *cause_text(Verdict v)
{
    switch (v) {
    case TL_FROZEN_THREAD_SILENT: return "tick thread silent";
    case TL_FROZEN_INHIBITED:     return "tick inhibited";
    case TL_FROZEN_GUEST_OWNER:   return "host rider retired, guest writer silent";
    case TL_FROZEN_RIDER_LOST:    return "rider wrote but $16a did not move";
    case TL_FROZEN_RIDER_OFF:     return "tick thread live, rider wrote nothing";
    default:                      return "";
    }
}

/* Pure: verdict for `cur` against `prev`.  `have_prev` false -> TL_FIRST. */
inline Verdict classify(bool have_prev, const Sample &prev, const Sample &cur)
{
    if (!have_prev)
        return TL_FIRST;
    if (cur.ticks != prev.ticks)
        return TL_ADVANCING;
    if (cur.cpu_blocks == prev.cpu_blocks)
        return TL_CPU_STILL;
    if (cur.wakes == prev.wakes)
        return TL_FROZEN_THREAD_SILENT;
    if (cur.inhibited)
        return TL_FROZEN_INHIBITED;
    if (cur.owner_guest)
        return TL_FROZEN_GUEST_OWNER;
    if (cur.bumps != prev.bumps)
        return TL_FROZEN_RIDER_LOST;
    return TL_FROZEN_RIDER_OFF;
}

/* One heartbeat's worth of state.  Owned by the single CPU-thread caller (no locking). */
struct Monitor {
    bool     have_prev;
    Sample   prev;
    uint32_t frozen_streak;   /* consecutive FROZEN verdicts */

    Monitor() : have_prev(false), prev(), frozen_streak(0) {}

    /* Appends " ticks=<v>(+<d>) tkw=+<wakes> own=<host|guest>" and, when frozen,
     * " [SUSPECT: Ticks frozen x<streak>: <cause>]" to buf (NUL-terminated, never overruns).
     * The first sample prints "(+?)" -- a missing delta is not a zero.  Returns the verdict. */
    Verdict observe(const Sample &cur, char *buf, size_t buflen)
    {
        const Verdict v = classify(have_prev, prev, cur);
        frozen_streak = is_frozen(v) ? frozen_streak + 1 : 0;
        size_t n = 0;
        while (n < buflen && buf[n]) n++;
        if (n < buflen) {
            int w;
            if (v == TL_FIRST)
                w = snprintf(buf + n, buflen - n, " ticks=%u(+?) tkw=+? own=%s",
                             (unsigned)cur.ticks, cur.owner_guest ? "guest" : "host");
            else
                w = snprintf(buf + n, buflen - n, " ticks=%u(+%u) tkw=+%llu own=%s",
                             (unsigned)cur.ticks, (unsigned)(cur.ticks - prev.ticks),
                             (unsigned long long)(cur.wakes - prev.wakes),
                             cur.owner_guest ? "guest" : "host");
            if (w > 0) n += (size_t)w < buflen - n ? (size_t)w : buflen - n - 1;
        }
        if (is_frozen(v) && n < buflen)
            snprintf(buf + n, buflen - n, " [SUSPECT: Ticks frozen x%u: %s]",
                     (unsigned)frozen_streak, cause_text(v));
        prev = cur;
        have_prev = true;
        return v;
    }
};

} /* namespace ns_tick_live */

#endif /* NS_TICK_LIVE_H */
