#!/usr/bin/env python3
"""Red/regression test for shared/timer.cpp PRECISE_TIMING_MACH wake-up & TimerExit join.

Compiles the real shared/timer.cpp and shared/Unix/timer_unix.cpp against a
tiny host harness on macOS and tests:
  1. TimerExit() wakes and joins the Mach timer thread before returning (no
     post-exit TriggerInterrupt() or lingering timer thread).
  2. PrimeTime() every 2 ms while a far (5000 ms) deadline is armed delivers
     prompt wakes on both unpaced host clock and #1981 paced guest clock, and
     TimerExit() breaks out of the paced 10 ms sleep immediately.
"""
from pathlib import Path
import os
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
TIMER_CPP = ROOT / "SheepShaver/src/timer.cpp"
TIMER_UNIX_CPP = ROOT / "SheepShaver/src/Unix/timer_unix.cpp"
INC_DIR = ROOT / "SheepShaver/src/include"


SYSDEPS_H = r"""#ifndef TEST_SYSDEPS_H
#define TEST_SYSDEPS_H

#include <assert.h>
#include <errno.h>
#include <mach/mach_types.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

typedef uint8_t uint8;
typedef int8_t int8;
typedef uint16_t uint16;
typedef int16_t int16;
typedef uint32_t uint32;
typedef int32_t int32;
typedef uint64_t uint64;
typedef int64_t int64;
typedef uintptr_t uintptr;
typedef intptr_t intptr;

#define HAVE_PTHREADS 1
#define HAVE_PTHREAD_COND_INIT 1
#define HAVE_CLOCK_GETTIME 1
#define PRECISE_TIMING 1
#define PRECISE_TIMING_MACH 1

typedef mach_timespec_t tm_time_t;

#endif
"""

MACOS_UTIL_H = r"""#ifndef TEST_MACOS_UTIL_H
#define TEST_MACOS_UTIL_H
#include <time.h>
enum { qLink = 0, qType = 4 };
static inline uint32 TimeToMacTime(time_t t) { return (uint32)t + 2082844800u; }
#endif
"""

MAIN_H = r"""#ifndef TEST_MAIN_H
#define TEST_MAIN_H
#include <atomic>
extern std::atomic<uint32> InterruptFlags;
extern void SetInterruptFlag(uint32 flag);
extern void TriggerInterrupt(void);
enum { INTFLAG_TIMER = 1 };
#endif
"""

CPU_EMULATION_H = r"""#ifndef TEST_CPU_EMULATION_H
#define TEST_CPU_EMULATION_H
struct M68kRegisters { uint32 a[8]; uint32 d[8]; };
extern uint16 ReadMacInt16(uint32 addr);
extern uint32 ReadMacInt32(uint32 addr);
extern void WriteMacInt16(uint32 addr, uint16 val);
extern void WriteMacInt32(uint32 addr, uint32 val);
extern void Execute68k(uint32 addr, M68kRegisters *r);
#endif
"""

NS_DETLOG_H = r"""#ifndef TEST_NS_DETLOG_H
#define TEST_NS_DETLOG_H
enum { NS_DETLOG_K_TM_RMV = 1, NS_DETLOG_K_TM_PRIME = 2, NS_DETLOG_K_TM_INTERRUPT = 3 };
static inline bool ns_detlog_armed(void) { return false; }
static inline void ns_detlog_cpu_here(int, uint32, uint32, int) {}
#endif
"""

HARNESS_CPP = r"""
#include "sysdeps.h"
#include "timer.h"
#include "macos_util.h"
#include "main.h"
#include "cpu_emulation.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mach/mach.h>
#include <mach/policy.h>
#include <mach/thread_info.h>
#include <mutex>
#include <vector>

static uint8 g_mem[4096];
uint16 ReadMacInt16(uint32 addr) {
    uint16 v;
    memcpy(&v, g_mem + addr, 2);
    return v;
}
uint32 ReadMacInt32(uint32 addr) {
    uint32 v;
    memcpy(&v, g_mem + addr, 4);
    return v;
}
void WriteMacInt16(uint32 addr, uint16 val) { memcpy(g_mem + addr, &val, 2); }
void WriteMacInt32(uint32 addr, uint32 val) { memcpy(g_mem + addr, &val, 4); }

std::atomic<uint32> InterruptFlags{0};
static std::atomic<int> g_trigger_count{0};
static std::atomic<int> g_callback_count{0};
static std::mutex g_irq_mu;
static std::condition_variable g_irq_cv;

void SetInterruptFlag(uint32 flag) {
    InterruptFlags.fetch_or(flag, std::memory_order_acq_rel);
}

void TriggerInterrupt(void) {
    g_trigger_count.fetch_add(1, std::memory_order_acq_rel);
    std::lock_guard<std::mutex> lk(g_irq_mu);
    g_irq_cv.notify_all();
}

void Execute68k(uint32, M68kRegisters *) {
    g_callback_count.fetch_add(1, std::memory_order_acq_rel);
}

// Track live timer threads via pthread_create interposition inside timer.cpp
// (compiled with -Dpthread_create=ns_test_pthread_create -Dpthread_join=ns_test_pthread_join).
static std::atomic<int> g_live_threads{0};
static std::atomic<int> g_join_calls{0};

struct WrapArg {
    void *(*fn)(void *);
    void *arg;
};

static void *wrap_entry(void *p) {
    WrapArg *w = static_cast<WrapArg *>(p);
    void *(*fn)(void *) = w->fn;
    void *arg = w->arg;
    delete w;
    g_live_threads.fetch_add(1, std::memory_order_acq_rel);
    void *ret = fn(arg);
    g_live_threads.fetch_sub(1, std::memory_order_acq_rel);
    return ret;
}

extern "C" int ns_test_pthread_create(pthread_t *thread, const pthread_attr_t *attr,
                                      void *(*start_routine)(void *), void *arg) {
    WrapArg *w = new WrapArg{start_routine, arg};
    int rc = pthread_create(thread, attr, wrap_entry, w);
    if (rc != 0) delete w;
    return rc;
}

extern "C" int ns_test_pthread_join(pthread_t thread, void **value_ptr) {
    g_join_calls.fetch_add(1, std::memory_order_acq_rel);
    return pthread_join(thread, value_ptr);
}

// Deterministically expose the pre-fix clock_sleep lost-wakeup window: when
// timer_func has read wakeup_time and enters clock_sleep(TIME_ABSOLUTE, ...),
// a PrimeTime() landing just before the kernel sleep sends thread_abort()
// before clock_sleep blocks, so clock_sleep sleeps on the stale 5000 ms
// deadline (missed wake).
static std::atomic<bool> g_arm_sleep_race{false};
static std::atomic<bool> g_sleep_entered{false};
static std::atomic<bool> g_release_sleep{false};

extern "C" kern_return_t ns_test_clock_sleep(clock_serv_t clock_serv,
                                             sleep_type_t sleep_type,
                                             mach_timespec_t sleep_time,
                                             mach_timespec_t *remain_time) {
    if (g_arm_sleep_race.exchange(false, std::memory_order_acq_rel)) {
        g_sleep_entered.store(true, std::memory_order_release);
        while (!g_release_sleep.load(std::memory_order_acquire))
            usleep(100);
        // Bound the stale sleep in the test so the failure reports quickly.
        mach_timespec_t bounded_stale = { 0, 200000000 }; // 200 ms instead of 5000 ms
        if (sleep_type == TIME_ABSOLUTE) {
            return clock_sleep(clock_serv, TIME_RELATIVE, bounded_stale, remain_time);
        }
    }
    return clock_sleep(clock_serv, sleep_type, sleep_time, remain_time);
}

static uint64 now_ns_uptime(void) {
    return clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
}

static uint64 paced_cb_uptime(void) {
    return now_ns_uptime();
}

static std::atomic<uint64> g_frozen_paced_ns{1000000000ull};
static uint64 paced_cb_frozen(void) {
    return g_frozen_paced_ns.load(std::memory_order_acquire);
}

static bool wait_for_trigger(int prev, int timeout_ms) {
    std::unique_lock<std::mutex> lk(g_irq_mu);
    return g_irq_cv.wait_for(lk, std::chrono::milliseconds(timeout_ms), [&] {
        return g_trigger_count.load(std::memory_order_acquire) > prev;
    });
}

// Match test_ns_cost_verdict.h (#219): under taskpolicy -c utility (base_priority <= 20),
// XNU timer coalescing stretches 10 ms condvar waits to ~35-45 ms while live guest
// boots run interactive (base_priority > 20). Keep functional invariants strict
// everywhere and report clamped wall-clock latency > 25 ms as ADVISORY UNMEASURED.
static bool utility_clamped(int *out_base_pri) {
    int base_pri = -1;
    bool clamped = false;
#if defined(__APPLE__)
    struct policy_timeshare_info ti;
    mach_msg_type_number_t n = POLICY_TIMESHARE_INFO_COUNT;
    mach_port_t th = mach_thread_self();
    if (thread_info(th, THREAD_SCHED_TIMESHARE_INFO, (thread_info_t)&ti, &n) == KERN_SUCCESS) {
        base_pri = ti.base_priority;
        clamped = (ti.base_priority <= 20);
    }
    mach_port_deallocate(mach_task_self(), th);
#endif
    if (out_base_pri) *out_base_pri = base_pri;
    return clamped;
}

static bool check_latency(const char *check, double ms, bool clamped, int base_pri) {
    if (ms <= 25.0) return true;
    if (clamped && ms <= 200.0) {
        printf("ADVISORY UNMEASURED: %s: latency %.2f ms > 25.0 ms "
               "(thread QoS clamped: base_priority=%d <= 20)\n",
               check, ms, base_pri);
        return true;
    }
    return false;
}

enum { tmAddr = 6, tmCount = 10, tmWakeUp = 14 };

static void setup_task(uint32 addr, uint32 cb) {
    memset(g_mem + addr, 0, 32);
    WriteMacInt32(addr + tmAddr, cb);
}

int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "all";
    int base_pri = -1;
    const bool clamped = utility_clamped(&base_pri);
    printf("qos_check: base_priority=%d clamped=%d\n", base_pri, clamped ? 1 : 0);
    int fail = 0;

    if (strcmp(mode, "join") == 0 || strcmp(mode, "all") == 0) {
        TimerConfigurePacedClock(NULL);
        g_trigger_count.store(0);
        g_join_calls.store(0);
        TimerInit();
        const uint32 tm1 = 0x100;
        setup_task(tm1, 0x1000);
        InsTime(tm1, 0xa058);
        PrimeTime(tm1, 30);
        usleep(5000);
        const int before_exit = g_trigger_count.load();
        TimerExit();
        const int live_after = g_live_threads.load();
        const int joins = g_join_calls.load();
        usleep(60000);
        const int after_sleep = g_trigger_count.load();
        printf("join_check: live_after_exit=%d join_calls=%d triggers_before=%d triggers_after_sleep=%d\n",
               live_after, joins, before_exit, after_sleep);
        if (live_after != 0 || joins < 1 || after_sleep != before_exit) {
            fprintf(stderr, "FAIL join_check: TimerExit did not join/stop timer thread\n");
            ++fail;
        }
        TimerReset();

        // Tight Init/Exit loop: every spawned thread must be joined.
        for (int k = 0; k < 20; ++k) {
            TimerInit();
            TimerExit();
            if (g_live_threads.load() != 0) {
                fprintf(stderr, "FAIL tight_join[%d]: live_after_exit=%d\n", k, g_live_threads.load());
                ++fail;
                break;
            }
        }
    }

    if (strcmp(mode, "wake") == 0 || strcmp(mode, "all") == 0) {
        // Probe the exact read-before-sleep lost-wakeup window on unpaced clock.
        {
            TimerConfigurePacedClock(NULL);
            g_trigger_count.store(0);
            g_release_sleep.store(false);
            g_sleep_entered.store(false);
            g_arm_sleep_race.store(true);
            TimerInit();
            const uint32 tm_far = 0x200;
            const uint32 tm_fast = 0x300;
            setup_task(tm_far, 0x1000);
            setup_task(tm_fast, 0x2000);
            InsTime(tm_far, 0xa058);
            PrimeTime(tm_far, 5000);
            // Wait briefly to see if timer_func called clock_sleep; post-fix uses condvar.
            for (int w = 0; w < 100 && !g_sleep_entered.load(std::memory_order_acquire); ++w)
                usleep(200);
            InsTime(tm_fast, 0xa058);
            int prev = g_trigger_count.load();
            uint64 t0 = now_ns_uptime();
            PrimeTime(tm_fast, 2);
            if (g_sleep_entered.load(std::memory_order_acquire))
                g_release_sleep.store(true, std::memory_order_release);
            bool fired = wait_for_trigger(prev, clamped ? 150 : 60);
            double dt_ms = (double)(now_ns_uptime() - t0) / 1e6;
            printf("race_probe: fired=%d dt_ms=%.2f\n", fired ? 1 : 0, dt_ms);
            if (!fired || !check_latency("race_probe", dt_ms, clamped, base_pri)) {
                fprintf(stderr, "FAIL race_probe: lost wakeup (fired=%d dt_ms=%.2f)\n",
                        fired ? 1 : 0, dt_ms);
                ++fail;
            }
            g_arm_sleep_race.store(false);
            g_release_sleep.store(true);
            RmvTime(tm_fast);
            RmvTime(tm_far);
            TimerExit();
            TimerReset();
        }

        // Test 2 ms PrimeTime while a far (5000 ms) task is armed, on both
        // unpaced host clock and #1981 paced guest clock.
        for (int paced = 0; paced <= 1; ++paced) {
            TimerConfigurePacedClock(paced ? paced_cb_uptime : NULL);
            g_trigger_count.store(0);
            g_callback_count.store(0);
            TimerInit();
            const uint32 tm_far = 0x200;
            const uint32 tm_fast = 0x300;
            setup_task(tm_far, 0x1000);
            setup_task(tm_fast, 0x2000);
            InsTime(tm_far, 0xa058);
            PrimeTime(tm_far, 5000);

            int missed = 0;
            double max_ms = 0.0;
            for (int i = 0; i < 20; ++i) {
                InsTime(tm_fast, 0xa058);
                int prev = g_trigger_count.load();
                uint64 t0 = now_ns_uptime();
                PrimeTime(tm_fast, 2);
                if (!wait_for_trigger(prev, clamped ? 150 : 100)) {
                    ++missed;
                    RmvTime(tm_fast);
                    break;
                }
                double dt_ms = (double)(now_ns_uptime() - t0) / 1e6;
                if (dt_ms > max_ms) max_ms = dt_ms;
                TimerInterrupt();
                RmvTime(tm_fast);
            }
            RmvTime(tm_far);
            TimerExit();
            TimerReset();
            const int callbacks = g_callback_count.load();
            printf("wake_check(paced=%d): missed=%d max_ms=%.2f callbacks=%d\n",
                   paced, missed, max_ms, callbacks);
            char check_name[32];
            snprintf(check_name, sizeof(check_name), "wake_check(paced=%d)", paced);
            if (missed > 0 || callbacks != 20 || !check_latency(check_name, max_ms, clamped, base_pri)) {
                fprintf(stderr, "FAIL wake_check(paced=%d): missed=%d max_ms=%.2f callbacks=%d\n",
                        paced, missed, max_ms, callbacks);
                ++fail;
            }
        }

        // #1981 paced-clock bounded 10 ms re-check: frozen paced clock must not
        // fire early over 25 ms wall time, and fires within <= 10 ms once it advances.
        {
            g_frozen_paced_ns.store(1000000000ull, std::memory_order_release);
            TimerConfigurePacedClock(paced_cb_frozen);
            g_trigger_count.store(0);
            TimerInit();
            const uint32 tm_paced = 0x400;
            setup_task(tm_paced, 0x3000);
            InsTime(tm_paced, 0xa058);
            PrimeTime(tm_paced, 5); // 1005000000 ns
            usleep(25000);
            int early = g_trigger_count.load();
            int prev = early;
            g_frozen_paced_ns.store(1006000000ull, std::memory_order_release);
            uint64 t0 = now_ns_uptime();
            bool fired = wait_for_trigger(prev, clamped ? 120 : 40);
            double dt_ms = (double)(now_ns_uptime() - t0) / 1e6;
            RmvTime(tm_paced);
            TimerExit();
            TimerReset();
            printf("paced_1981_check: early=%d fired=%d dt_ms=%.2f\n",
                   early, fired ? 1 : 0, dt_ms);
            if (early != 0 || !fired || !check_latency("paced_1981_check", dt_ms, clamped, base_pri)) {
                fprintf(stderr, "FAIL paced_1981_check: early=%d fired=%d dt_ms=%.2f\n",
                        early, fired ? 1 : 0, dt_ms);
                ++fail;
            }
        }
    }

    if (fail) return 1;
    printf("test_mach_timer_bin: PASS\n");
    return 0;
}
"""


class MachTimerTest(unittest.TestCase):
    @unittest.skipUnless(sys.platform == "darwin", "PRECISE_TIMING_MACH is macOS-only")
    def test_mach_timer_wake_and_exit_join(self):
        with tempfile.TemporaryDirectory() as tmp:
            td = Path(tmp)
            (td / "sysdeps.h").write_text(SYSDEPS_H, encoding="utf-8")
            (td / "macos_util.h").write_text(MACOS_UTIL_H, encoding="utf-8")
            (td / "main.h").write_text(MAIN_H, encoding="utf-8")
            (td / "cpu_emulation.h").write_text(CPU_EMULATION_H, encoding="utf-8")
            (td / "ns_detlog.h").write_text(NS_DETLOG_H, encoding="utf-8")
            (td / "harness.cpp").write_text(HARNESS_CPP, encoding="utf-8")

            timer_obj = td / "timer.o"
            unix_obj = td / "timer_unix.o"
            harness_obj = td / "harness.o"
            exe = td / "test_mach_timer"

            cxx = os.environ.get("CXX", "c++")
            common_flags = ["-std=c++14", "-O2", "-Wall", "-I" + str(td), "-I" + str(INC_DIR)]
            subprocess.run(
                [cxx, *common_flags,
                 "-Dpthread_create=ns_test_pthread_create",
                 "-Dpthread_join=ns_test_pthread_join",
                 "-Dclock_sleep=ns_test_clock_sleep",
                 "-c", str(TIMER_CPP), "-o", str(timer_obj)],
                check=True,
                timeout=120,
            )
            subprocess.run(
                [cxx, *common_flags, "-c", str(TIMER_UNIX_CPP), "-o", str(unix_obj)],
                check=True,
                timeout=120,
            )
            subprocess.run(
                [cxx, *common_flags, "-c", str(td / "harness.cpp"), "-o", str(harness_obj)],
                check=True,
                timeout=120,
            )
            subprocess.run(
                [cxx, "-pthread", str(timer_obj), str(unix_obj), str(harness_obj), "-o", str(exe)],
                check=True,
                timeout=120,
            )
            proc = subprocess.run([str(exe), "all"], capture_output=True, text=True, timeout=30)
            for line in proc.stdout.splitlines():
                if line.startswith("ADVISORY UNMEASURED:"):
                    print(line, flush=True)
            if proc.returncode != 0:
                self.fail(f"test_mach_timer failed (rc={proc.returncode}):\n{proc.stdout}\n{proc.stderr}")
            self.assertIn("test_mach_timer_bin: PASS", proc.stdout)

    def test_posix_timer_condvar_wake_and_exit_join(self):
        posix_sysdeps = SYSDEPS_H.replace(
            "#include <mach/mach_types.h>\n",
            "",
        ).replace(
            "#define PRECISE_TIMING_MACH 1\n",
            "#define PRECISE_TIMING_POSIX 1\n",
        ).replace(
            "typedef mach_timespec_t tm_time_t;\n",
            "typedef struct timespec tm_time_t;\n",
        )
        posix_harness = r"""
#include "sysdeps.h"
#include "timer.h"
#include "macos_util.h"
#include "main.h"
#include "cpu_emulation.h"

#include <atomic>
#include <chrono>
#include <thread>

static uint8 g_mem[4096];
uint16 ReadMacInt16(uint32 addr) { uint16 v; memcpy(&v, g_mem + addr, 2); return __builtin_bswap16(v); }
uint32 ReadMacInt32(uint32 addr) { uint32 v; memcpy(&v, g_mem + addr, 4); return __builtin_bswap32(v); }
void WriteMacInt16(uint32 addr, uint16 val) { uint16 b = __builtin_bswap16(val); memcpy(g_mem + addr, &b, 2); }
void WriteMacInt32(uint32 addr, uint32 val) { uint32 b = __builtin_bswap32(val); memcpy(g_mem + addr, &b, 4); }
void Execute68k(uint32, M68kRegisters *) {}

void timer_current_time(tm_time_t &t) { clock_gettime(CLOCK_REALTIME, &t); }
void timer_add_time(tm_time_t &res, tm_time_t a, tm_time_t b) {
    res.tv_sec = a.tv_sec + b.tv_sec;
    res.tv_nsec = a.tv_nsec + b.tv_nsec;
    if (res.tv_nsec >= 1000000000L) { res.tv_sec++; res.tv_nsec -= 1000000000L; }
}
void timer_sub_time(tm_time_t &res, tm_time_t a, tm_time_t b) {
    res.tv_sec = a.tv_sec - b.tv_sec;
    res.tv_nsec = a.tv_nsec - b.tv_nsec;
    if (res.tv_nsec < 0) { res.tv_sec--; res.tv_nsec += 1000000000L; }
}
int timer_cmp_time(tm_time_t a, tm_time_t b) {
    if (a.tv_sec != b.tv_sec) return (a.tv_sec > b.tv_sec) ? 1 : -1;
    if (a.tv_nsec != b.tv_nsec) return (a.tv_nsec > b.tv_nsec) ? 1 : -1;
    return 0;
}
void timer_mac2host_time(tm_time_t &res, int32 mactime) {
    if (mactime > 0) {
        res.tv_sec = mactime / 1000;
        res.tv_nsec = (mactime % 1000) * 1000000L;
    } else {
        uint64 us = (uint64)(-mactime);
        res.tv_sec = (time_t)(us / 1000000ull);
        res.tv_nsec = (long)((us % 1000000ull) * 1000ull);
    }
}
int32 timer_host2mac_time(tm_time_t hosttime) {
    if (hosttime.tv_sec < 0) return 0;
    return (int32)(hosttime.tv_sec * 1000 + hosttime.tv_nsec / 1000000L);
}
bool TimerPacedClockActive(void) { return false; }

std::atomic<uint32> InterruptFlags{0};
static std::atomic<int> g_triggers{0};
void SetInterruptFlag(uint32 flag) { InterruptFlags.fetch_or(flag); }
void TriggerInterrupt(void) { g_triggers.fetch_add(1); }

int main() {
    TimerInit();
    // Arm a far (5000 ms) timer, then call TimerExit() immediately.
    // Cooperative condvar teardown must wake and join within milliseconds.
    WriteMacInt16(0x200 + 4, 0);
    InsTime(0x200, 0xa058);
    PrimeTime(0x200, 5000);
    auto t0 = std::chrono::steady_clock::now();
    TimerExit();
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0).count();
    assert(ms < 1000);
    assert(g_triggers.load() == 0);

    // Re-init and verify near (5 ms) timer fires before cooperative exit.
    TimerInit();
    WriteMacInt16(0x200 + 4, 0);
    InsTime(0x200, 0xa058);
    PrimeTime(0x200, 5);
    for (int i = 0; i < 100 && g_triggers.load() == 0; ++i)
        usleep(2000);
    assert(g_triggers.load() >= 1);
    TimerExit();
    printf("test_posix_timer_bin: PASS exit_ms=%lld\n", (long long)ms);
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            td = Path(tmp)
            (td / "sysdeps.h").write_text(posix_sysdeps, encoding="utf-8")
            (td / "macos_util.h").write_text(MACOS_UTIL_H, encoding="utf-8")
            (td / "main.h").write_text(MAIN_H, encoding="utf-8")
            (td / "cpu_emulation.h").write_text(CPU_EMULATION_H, encoding="utf-8")
            (td / "ns_detlog.h").write_text(NS_DETLOG_H, encoding="utf-8")
            (td / "harness.cpp").write_text(posix_harness, encoding="utf-8")
            cxx = os.environ.get("CXX", "c++")
            common_flags = ["-std=c++14", "-O2", "-Wall", "-I" + str(td), "-I" + str(INC_DIR)]
            exe = td / "test_posix_timer"
            subprocess.run(
                [cxx, *common_flags, "-pthread",
                 str(TIMER_CPP), str(td / "harness.cpp"), "-o", str(exe)],
                check=True,
                timeout=120,
            )
            proc = subprocess.run([str(exe)], capture_output=True, text=True, timeout=10)
            self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
            self.assertIn("test_posix_timer_bin: PASS", proc.stdout)

    def test_zero_pthread_cancel_calls_in_src(self):
        src_root = ROOT / "SheepShaver/src"
        for path in src_root.rglob("*"):
            if path.suffix not in (".c", ".cc", ".cpp", ".h", ".hpp", ".m", ".mm"):
                continue
            if path.name == "sheepthreads.c":
                continue
            text = path.read_text(encoding="utf-8", errors="replace")
            self.assertNotIn("pthread_cancel(", text, f"unexpected pthread_cancel( in {path}")
            self.assertNotIn("pthread_testcancel(", text, f"unexpected pthread_testcancel( in {path}")


if __name__ == "__main__":
    unittest.main()
