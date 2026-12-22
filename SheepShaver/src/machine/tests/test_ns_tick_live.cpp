/*
 *  test_ns_tick_live.cpp -- the #2604 Ticks-liveness heartbeat suffix (ns_tick_live.h).
 *
 *  Pins the rendered text a reader inherits, and the three properties the instrument
 *  exists for: the first sample is "+?" (no delta is not a zero); a frozen word is
 *  reported only while the CPU ran; and each frozen cause is named.  Includes a replay of
 *  the 2026-10-22 golden boot's [DR68K] d0 progression, where Ticks was advancing.
 *  Standalone: no emulator, no assets, no GUI.  Part of the portable CI subset.
 */
#include "ns_tick_live.h"

#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <string>

using namespace ns_tick_live;

static int g_checks = 0;
#define CHECK(cond, what)                                                    \
    do {                                                                     \
        g_checks++;                                                          \
        if (!(cond)) {                                                       \
            fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, what);     \
            exit(1);                                                         \
        }                                                                    \
    } while (0)

static Sample S(uint32_t ticks, uint64_t wakes, uint64_t bumps, uint64_t blocks,
                bool owner = false, bool inhibited = false)
{
    Sample s;
    s.ticks = ticks; s.wakes = wakes; s.bumps = bumps; s.cpu_blocks = blocks;
    s.owner_guest = owner; s.inhibited = inhibited;
    return s;
}

static std::string feed(Monitor &m, const Sample &s, Verdict *v = NULL)
{
    char buf[160] = " pre";
    Verdict r = m.observe(s, buf, sizeof buf);
    if (v) *v = r;
    return std::string(buf);
}

int main()
{
    /* First sample: no delta exists, and the text must say so rather than print +0. */
    {
        Monitor m; Verdict v;
        std::string t = feed(m, S(853, 1200, 1200, 151000000), &v);
        CHECK(v == TL_FIRST, "first sample is TL_FIRST");
        CHECK(t == " pre ticks=853(+?) tkw=+? own=host", "first-sample rendering, appended");
        CHECK(t.find("SUSPECT") == std::string::npos, "first sample never suspects");
    }

    /* Replay: 2026-10-22 golden01 1792672985.log, d0 (= Ticks+15 at loop entry) sampled
     * at the 20/25/30/35 s heartbeats: 0x355, 0x465, 0x587, 0x6bb.  Ticks advanced every
     * window, so the witness must say ADVANCING with the measured delta. */
    {
        Monitor m; Verdict v;
        feed(m, S(0x355 - 15, 0, 0, 151000000));
        std::string t = feed(m, S(0x465 - 15, 300, 300, 220000000), &v);
        CHECK(v == TL_ADVANCING, "replay window 1 advancing");
        CHECK(t == " pre ticks=1110(+272) tkw=+300 own=host", "replay rendering");
        feed(m, S(0x587 - 15, 600, 600, 285000000), &v);
        CHECK(v == TL_ADVANCING, "replay window 2 advancing");
        feed(m, S(0x6bb - 15, 900, 900, 345000000), &v);
        CHECK(v == TL_ADVANCING && m.frozen_streak == 0, "replay window 3 advancing");
    }

    /* Tick thread silent: the word and the wake counter both stopped while the CPU ran. */
    {
        Monitor m; Verdict v;
        feed(m, S(1000, 500, 500, 1000));
        std::string t = feed(m, S(1000, 500, 500, 2000), &v);
        CHECK(v == TL_FROZEN_THREAD_SILENT, "thread silent verdict");
        CHECK(t.find("[SUSPECT: Ticks frozen x1: tick thread silent]") != std::string::npos,
              "thread silent rendering");
        t = feed(m, S(1000, 500, 500, 3000), &v);
        CHECK(t.find("frozen x2:") != std::string::npos, "streak counts consecutive windows");
        feed(m, S(1001, 501, 501, 4000), &v);
        CHECK(v == TL_ADVANCING && m.frozen_streak == 0, "streak resets on advance");
    }

    /* CPU still: no blocks retired, so a still word is not judged (no false FROZEN). */
    {
        Monitor m; Verdict v;
        feed(m, S(1000, 500, 500, 7777));
        std::string t = feed(m, S(1000, 500, 500, 7777), &v);
        CHECK(v == TL_CPU_STILL, "cpu still verdict");
        CHECK(t.find("SUSPECT") == std::string::npos, "cpu still never suspects");
        CHECK(t.find("(+0)") != std::string::npos, "the zero delta is still printed");
    }

    /* Each tick-thread-live cause, in precedence order. */
    {
        Monitor m; Verdict v;
        feed(m, S(1000, 500, 500, 1000));
        feed(m, S(1000, 560, 560, 2000, false, true), &v);
        CHECK(v == TL_FROZEN_INHIBITED, "inhibited outranks owner/rider");
    }
    {
        Monitor m; Verdict v;
        feed(m, S(1000, 500, 500, 1000, true));
        std::string t = feed(m, S(1000, 560, 500, 2000, true), &v);
        CHECK(v == TL_FROZEN_GUEST_OWNER, "guest-owner verdict");
        CHECK(t.find("own=guest") != std::string::npos &&
              t.find("host rider retired, guest writer silent") != std::string::npos,
              "guest-owner rendering");
    }
    {
        Monitor m; Verdict v;
        feed(m, S(1000, 500, 500, 1000));
        feed(m, S(1000, 560, 560, 2000), &v);
        CHECK(v == TL_FROZEN_RIDER_LOST, "rider wrote but word unchanged");
    }
    {
        Monitor m; Verdict v;
        feed(m, S(1000, 500, 500, 1000));
        feed(m, S(1000, 560, 500, 2000), &v);
        CHECK(v == TL_FROZEN_RIDER_OFF, "rider wrote nothing");
    }

    /* 32-bit wrap of $16a is a delta, not a freeze. */
    {
        Monitor m; Verdict v;
        feed(m, S(0xfffffff0u, 0, 0, 1));
        std::string t = feed(m, S(0x10u, 60, 60, 2), &v);
        CHECK(v == TL_ADVANCING && t.find("(+32)") != std::string::npos, "wrap delta");
    }

    /* Never overruns a short buffer, always NUL-terminates. */
    {
        Monitor m;
        char small[24];
        memset(small, 0, sizeof small);
        strcpy(small, " exc=1/2/3");
        m.observe(S(5, 1, 1, 1), small, sizeof small);
        m.observe(S(5, 1, 1, 9), small, sizeof small);
        CHECK(strlen(small) < sizeof small, "short buffer stays terminated");
    }

    printf("test_ns_tick_live: %d checks passed\n", g_checks);
    return 0;
}
