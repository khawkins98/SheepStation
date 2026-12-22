#!/usr/bin/env python3
"""ASan/UBSan unit test for TimerInterrupt() vs RmvTime() use-after-free.

Compiles the real shared/timer.cpp with -fsanitize=address,undefined against
minimal Mach/POSIX, Mac-memory, and Execute68k stubs, and verifies:
  1. Primary UAF: taskA callback calls RmvTime(taskB) while taskB is next.
  2. Self-removal: taskA callback calls RmvTime(taskA) while taskB is next.
  3. Address reuse: taskA callback calls RmvTime(taskB), then InsTime(taskB) +
     PrimeTime(taskB, future_delay) reusing the same guest TMTask address.
  4. Nested TimerInterrupt(): inner TimerInterrupt() removes a pending task in
     the outer walk, verifying deferred sweep only runs when depth reaches 0.
"""

import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
TIMER_CPP = ROOT / "SheepShaver/src/timer.cpp"
INC_DIR = ROOT / "SheepShaver/src/include"


SYSDEPS_H = r"""#ifndef TEST_SYSDEPS_H
#define TEST_SYSDEPS_H

#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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

#ifdef __APPLE__
#include <mach/mach_types.h>
#define PRECISE_TIMING_MACH 1
typedef mach_timespec_t tm_time_t;
#else
#define PRECISE_TIMING_POSIX 1
typedef struct timespec tm_time_t;
#endif

#endif
"""

MACOS_UTIL_H = r"""#ifndef TEST_MACOS_UTIL_H
#define TEST_MACOS_UTIL_H
enum { qLink = 0, qType = 4 };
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
#include <functional>
#include <map>

static uint8 g_mem[4096];

uint16 ReadMacInt16(uint32 addr) {
    assert(addr + 2 <= sizeof(g_mem));
    uint16 v;
    memcpy(&v, g_mem + addr, 2);
    return v;
}

uint32 ReadMacInt32(uint32 addr) {
    assert(addr + 4 <= sizeof(g_mem));
    uint32 v;
    memcpy(&v, g_mem + addr, 4);
    return v;
}

void WriteMacInt16(uint32 addr, uint16 val) {
    assert(addr + 2 <= sizeof(g_mem));
    memcpy(g_mem + addr, &val, 2);
}

void WriteMacInt32(uint32 addr, uint32 val) {
    assert(addr + 4 <= sizeof(g_mem));
    memcpy(g_mem + addr, &val, 4);
}

std::atomic<uint32> InterruptFlags{0};
static std::atomic<uint64> g_now_ns{1000000000ull};
static std::map<uint32, std::function<void(uint32)>> g_callbacks;

void SetInterruptFlag(uint32 flag) {
    InterruptFlags.fetch_or(flag, std::memory_order_acq_rel);
}

void TriggerInterrupt(void) {}

bool TimerPacedClockActive(void) {
    // Keeps PRECISE_TIMING_POSIX in bounded 10 ms sleeps so TimerExit joins promptly.
    return true;
}

void timer_current_time(tm_time_t &t) {
    uint64 ns = g_now_ns.load(std::memory_order_acquire);
    t.tv_sec = (decltype(t.tv_sec))(ns / 1000000000ull);
    t.tv_nsec = (decltype(t.tv_nsec))(ns % 1000000000ull);
}

void timer_add_time(tm_time_t &res, tm_time_t a, tm_time_t b) {
    int64 sec = (int64)a.tv_sec + (int64)b.tv_sec;
    int64 nsec = (int64)a.tv_nsec + (int64)b.tv_nsec;
    if (nsec >= 1000000000ll) {
        sec += 1;
        nsec -= 1000000000ll;
    }
    res.tv_sec = (decltype(res.tv_sec))sec;
    res.tv_nsec = (decltype(res.tv_nsec))nsec;
}

void timer_sub_time(tm_time_t &res, tm_time_t a, tm_time_t b) {
    int64 sec = (int64)a.tv_sec - (int64)b.tv_sec;
    int64 nsec = (int64)a.tv_nsec - (int64)b.tv_nsec;
    if (nsec < 0) {
        sec -= 1;
        nsec += 1000000000ll;
    }
    res.tv_sec = (decltype(res.tv_sec))sec;
    res.tv_nsec = (decltype(res.tv_nsec))nsec;
}

int timer_cmp_time(tm_time_t a, tm_time_t b) {
    if (a.tv_sec != b.tv_sec)
        return (a.tv_sec < b.tv_sec) ? -1 : 1;
    if (a.tv_nsec != b.tv_nsec)
        return (a.tv_nsec < b.tv_nsec) ? -1 : 1;
    return 0;
}

void timer_mac2host_time(tm_time_t &res, int32 mactime) {
    if (mactime >= 0) {
        res.tv_sec = (decltype(res.tv_sec))(mactime / 1000);
        res.tv_nsec = (decltype(res.tv_nsec))((mactime % 1000) * 1000000ll);
    } else {
        int64 us = -(int64)mactime;
        res.tv_sec = (decltype(res.tv_sec))(us / 1000000ll);
        res.tv_nsec = (decltype(res.tv_nsec))((us % 1000000ll) * 1000ll);
    }
}

int32 timer_host2mac_time(tm_time_t hosttime) {
    if ((int64)hosttime.tv_sec < 0)
        return 0;
    uint64 us = (uint64)hosttime.tv_sec * 1000000ull + (uint64)hosttime.tv_nsec / 1000ull;
    if (us > 0x7fffffffull)
        return (us / 1000ull > 0x7fffffffull) ? 0x7fffffff : (int32)(us / 1000ull);
    return -(int32)us;
}

void Execute68k(uint32 addr, M68kRegisters *r) {
    auto it = g_callbacks.find(addr);
    if (it != g_callbacks.end())
        it->second(r->a[1]);
}

enum { tmAddr = 6 };

static void setup_task(uint32 addr, uint32 cb) {
    memset(g_mem + addr, 0, 32);
    WriteMacInt32(addr + tmAddr, cb);
}

static void reset_env(void) {
    memset(g_mem, 0, sizeof(g_mem));
    g_callbacks.clear();
    g_now_ns.store(1000000000ull, std::memory_order_release);
}

static int run_scenario_1_primary_uaf(void) {
    reset_env();
    TimerInit();
    const uint32 taskA = 0x100;
    const uint32 taskB = 0x200;
    setup_task(taskA, 0x1000);
    setup_task(taskB, 0x2000);

    int callsA = 0;
    int callsB = 0;
    g_callbacks[0x1000] = [&](uint32) {
        ++callsA;
        RmvTime(taskB);
    };
    g_callbacks[0x2000] = [&](uint32) {
        ++callsB;
    };

    InsTime(taskB, 0xa058);
    PrimeTime(taskB, 5);
    InsTime(taskA, 0xa058);
    PrimeTime(taskA, 5);

    g_now_ns.store(1010000000ull, std::memory_order_release);
    TimerInterrupt();

    RmvTime(taskA);
    TimerExit();
    TimerReset();

    if (callsA != 1 || callsB != 0) {
        fprintf(stderr, "FAIL scenario_1: callsA=%d callsB=%d\n", callsA, callsB);
        return 1;
    }
    printf("PASS scenario_1_primary_uaf\n");
    return 0;
}

static int run_scenario_2_self_removal(void) {
    reset_env();
    TimerInit();
    const uint32 taskA = 0x100;
    const uint32 taskB = 0x200;
    setup_task(taskA, 0x1000);
    setup_task(taskB, 0x2000);

    int callsA = 0;
    int callsB = 0;
    g_callbacks[0x1000] = [&](uint32) {
        ++callsA;
        RmvTime(taskA);
    };
    g_callbacks[0x2000] = [&](uint32) {
        ++callsB;
    };

    InsTime(taskB, 0xa058);
    PrimeTime(taskB, 5);
    InsTime(taskA, 0xa058);
    PrimeTime(taskA, 5);

    g_now_ns.store(1010000000ull, std::memory_order_release);
    TimerInterrupt();

    RmvTime(taskB);
    TimerExit();
    TimerReset();

    if (callsA != 1 || callsB != 1) {
        fprintf(stderr, "FAIL scenario_2: callsA=%d callsB=%d\n", callsA, callsB);
        return 1;
    }
    printf("PASS scenario_2_self_removal\n");
    return 0;
}

static int run_scenario_3_address_reuse(void) {
    reset_env();
    TimerInit();
    const uint32 taskA = 0x100;
    const uint32 taskB = 0x200;
    setup_task(taskA, 0x1000);
    setup_task(taskB, 0x2000);

    int callsA = 0;
    int callsOldB = 0;
    int callsNewB = 0;
    g_callbacks[0x1000] = [&](uint32) {
        ++callsA;
        RmvTime(taskB);
        WriteMacInt32(taskB + tmAddr, 0x3000);
        InsTime(taskB, 0xa058);
        PrimeTime(taskB, 50);
    };
    g_callbacks[0x2000] = [&](uint32) {
        ++callsOldB;
    };
    g_callbacks[0x3000] = [&](uint32) {
        ++callsNewB;
    };

    InsTime(taskB, 0xa058);
    PrimeTime(taskB, 5);
    InsTime(taskA, 0xa058);
    PrimeTime(taskA, 5);

    g_now_ns.store(1010000000ull, std::memory_order_release);
    TimerInterrupt();

    if (callsA != 1 || callsOldB != 0 || callsNewB != 0) {
        fprintf(stderr, "FAIL scenario_3 phase1: callsA=%d callsOldB=%d callsNewB=%d\n",
                callsA, callsOldB, callsNewB);
        TimerExit();
        TimerReset();
        return 1;
    }

    g_now_ns.store(1070000000ull, std::memory_order_release);
    TimerInterrupt();

    RmvTime(taskA);
    RmvTime(taskB);
    TimerExit();
    TimerReset();

    if (callsOldB != 0 || callsNewB != 1) {
        fprintf(stderr, "FAIL scenario_3 phase2: callsOldB=%d callsNewB=%d\n",
                callsOldB, callsNewB);
        return 1;
    }
    printf("PASS scenario_3_address_reuse\n");
    return 0;
}

static int run_scenario_4_nested_interrupt(void) {
    reset_env();
    TimerInit();
    const uint32 taskA = 0x100;
    const uint32 taskB = 0x200;
    const uint32 taskC = 0x300;
    const uint32 taskD = 0x400;
    setup_task(taskA, 0x1000);
    setup_task(taskB, 0x2000);
    setup_task(taskC, 0x3000);
    setup_task(taskD, 0x4000);

    int callsA = 0;
    int callsB = 0;
    int callsC = 0;
    int callsD = 0;
    g_callbacks[0x1000] = [&](uint32) {
        ++callsA;
        TimerInterrupt();
    };
    g_callbacks[0x2000] = [&](uint32) {
        ++callsB;
        RmvTime(taskC);
        RmvTime(taskB);
    };
    g_callbacks[0x3000] = [&](uint32) {
        ++callsC;
    };
    g_callbacks[0x4000] = [&](uint32) {
        ++callsD;
    };

    InsTime(taskD, 0xa058);
    PrimeTime(taskD, 50);
    InsTime(taskC, 0xa058);
    PrimeTime(taskC, 5);
    InsTime(taskB, 0xa058);
    PrimeTime(taskB, 5);
    InsTime(taskA, 0xa058);
    PrimeTime(taskA, 5);

    g_now_ns.store(1010000000ull, std::memory_order_release);
    TimerInterrupt();

    if (callsA != 1 || callsB != 1 || callsC != 0 || callsD != 0) {
        fprintf(stderr, "FAIL scenario_4 phase1: callsA=%d callsB=%d callsC=%d callsD=%d\n",
                callsA, callsB, callsC, callsD);
        TimerExit();
        TimerReset();
        return 1;
    }

    g_now_ns.store(1070000000ull, std::memory_order_release);
    TimerInterrupt();

    RmvTime(taskA);
    RmvTime(taskD);
    TimerExit();
    TimerReset();

    if (callsC != 0 || callsD != 1) {
        fprintf(stderr, "FAIL scenario_4 phase2: callsC=%d callsD=%d\n", callsC, callsD);
        return 1;
    }
    printf("PASS scenario_4_nested_interrupt\n");
    return 0;
}

int main(int argc, char **argv) {
    const char *which = argc > 1 ? argv[1] : "all";
    if (strcmp(which, "s1") == 0) return run_scenario_1_primary_uaf();
    if (strcmp(which, "s2") == 0) return run_scenario_2_self_removal();
    if (strcmp(which, "s3") == 0) return run_scenario_3_address_reuse();
    if (strcmp(which, "s4") == 0) return run_scenario_4_nested_interrupt();

    int rc = 0;
    rc |= run_scenario_1_primary_uaf();
    rc |= run_scenario_2_self_removal();
    rc |= run_scenario_3_address_reuse();
    rc |= run_scenario_4_nested_interrupt();
    return rc;
}
"""


class TimerRmvTimeUafTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls._tmp = tempfile.TemporaryDirectory()
        td = Path(cls._tmp.name)
        (td / "sysdeps.h").write_text(SYSDEPS_H, encoding="utf-8")
        (td / "macos_util.h").write_text(MACOS_UTIL_H, encoding="utf-8")
        (td / "main.h").write_text(MAIN_H, encoding="utf-8")
        (td / "cpu_emulation.h").write_text(CPU_EMULATION_H, encoding="utf-8")
        (td / "ns_detlog.h").write_text(NS_DETLOG_H, encoding="utf-8")
        (td / "harness.cpp").write_text(HARNESS_CPP, encoding="utf-8")

        cls._exe = td / "test_timer_rmvtime_uaf"
        cxx = os.environ.get("CXX", "c++")
        cmd = [
            cxx,
            "-std=c++14",
            "-O1",
            "-g",
            "-Wall",
            "-fsanitize=address,undefined",
            "-fno-omit-frame-pointer",
            "-I" + str(td),
            "-I" + str(INC_DIR),
            str(TIMER_CPP),
            str(td / "harness.cpp"),
            "-pthread",
            *(["-lrt"] if sys.platform.startswith("linux") else []),
            "-o",
            str(cls._exe),
        ]
        comp = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
        if comp.returncode != 0:
            raise RuntimeError(f"compile failed:\n{comp.stdout}\n{comp.stderr}")

    @classmethod
    def tearDownClass(cls):
        cls._tmp.cleanup()

    def _run_scenario(self, arg, expected_stdout):
        proc = subprocess.run(
            [str(self._exe), arg],
            capture_output=True,
            text=True,
            timeout=30,
        )
        self.assertEqual(
            proc.returncode,
            0,
            f"scenario {arg} failed (rc={proc.returncode}):\nSTDOUT:\n{proc.stdout}\nSTDERR:\n{proc.stderr}",
        )
        self.assertIn(expected_stdout, proc.stdout)

    def test_1_primary_uaf_rmvtime_next_task(self):
        self._run_scenario("s1", "PASS scenario_1_primary_uaf")

    def test_2_self_removal_preserves_next_task(self):
        self._run_scenario("s2", "PASS scenario_2_self_removal")

    def test_3_address_reuse_after_rmvtime_in_callback(self):
        self._run_scenario("s3", "PASS scenario_3_address_reuse")

    def test_4_reentrant_nested_timer_interrupt(self):
        self._run_scenario("s4", "PASS scenario_4_nested_interrupt")


if __name__ == "__main__":
    unittest.main()
