#!/usr/bin/env python3
"""ASan/UBSan + warning-clean regression test for ether_unix.cpp & UB fixes.

Covers:
  - Case A (ether_unix.cpp): EtherExit() is a no-op when net_open == false
    (nonet or failed ether_init()), and repeated EtherExit() / ether_exit()
    is idempotent without double-free on net_if_name or double-close EBADF.
  - Case B (ether_unix.cpp): partial ether_init() failure when
    pipe(slirp_input_fds) fails after pipe(fds) succeeds closes fds[0]/fds[1]
    and resets fd/slirp_output_fd to -1 without leaking descriptors.
  - Case C (macos_util.cpp + ether_unix.cpp): compiling macos_util.cpp under
    both EMULATED_PPC=1 and EMULATED_PPC=0 with -Werror=tautological-pointer-compare
    and ether_unix.cpp with -Werror=deprecated-declarations succeeds; calling
    FindLibSymbol() with gsl_tvect == 0 cleanly refuses without invoking
    call_macos6(0, ...).
"""

import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
ETHER_UNIX_CPP = ROOT / "SheepShaver/src/Unix/ether_unix.cpp"
MACOS_UTIL_CPP = ROOT / "SheepShaver/src/macos_util.cpp"
SLIRP_DIR = ROOT / "SheepShaver/src/slirp"
SEMAPHORE_H_REAL = ROOT / "SheepShaver/src/Unix/semaphore.h"

SYSDEPS_H = r"""#ifndef TEST_SYSDEPS_H
#define TEST_SYSDEPS_H

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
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
typedef off_t loff_t;

#define SIZEOF_VOID_P 8
#define HAVE_SLIRP 1
#define HAVE_PTHREAD_CANCEL 1
#define HAVE_PTHREAD_TESTCANCEL 1
#define USE_ETHER_FULL_DRIVER 1

#define CallMacOS(type, tvect) call_macos((uintptr)tvect)
#define CallMacOS1(type, tvect, arg1) call_macos1((uintptr)tvect, (uintptr)arg1)
#define CallMacOS2(type, tvect, arg1, arg2) call_macos2((uintptr)tvect, (uintptr)arg1, (uintptr)arg2)
#define CallMacOS3(type, tvect, arg1, arg2, arg3) call_macos3((uintptr)tvect, (uintptr)arg1, (uintptr)arg2, (uintptr)arg3)
#define CallMacOS4(type, tvect, arg1, arg2, arg3, arg4) call_macos4((uintptr)tvect, (uintptr)arg1, (uintptr)arg2, (uintptr)arg3, (uintptr)arg4)
#define CallMacOS5(type, tvect, arg1, arg2, arg3, arg4, arg5) call_macos5((uintptr)tvect, (uintptr)arg1, (uintptr)arg2, (uintptr)arg3, (uintptr)arg4, (uintptr)arg5)
#define CallMacOS6(type, tvect, arg1, arg2, arg3, arg4, arg5, arg6) call_macos6((uintptr)tvect, (uintptr)arg1, (uintptr)arg2, (uintptr)arg3, (uintptr)arg4, (uintptr)arg5, (uintptr)arg6)
#define CallMacOS7(type, tvect, arg1, arg2, arg3, arg4, arg5, arg6, arg7) call_macos7((uintptr)tvect, (uintptr)arg1, (uintptr)arg2, (uintptr)arg3, (uintptr)arg4, (uintptr)arg5, (uintptr)arg6, (uintptr)arg7)

#ifdef __cplusplus
extern "C" {
#endif
extern uint32 call_macos(uint32 tvect);
extern uint32 call_macos1(uint32 tvect, uint32 arg1);
extern uint32 call_macos2(uint32 tvect, uint32 arg1, uint32 arg2);
extern uint32 call_macos3(uint32 tvect, uint32 arg1, uint32 arg2, uint32 arg3);
extern uint32 call_macos4(uint32 tvect, uint32 arg1, uint32 arg2, uint32 arg3, uint32 arg4);
extern uint32 call_macos5(uint32 tvect, uint32 arg1, uint32 arg2, uint32 arg3, uint32 arg4, uint32 arg5);
extern uint32 call_macos6(uint32 tvect, uint32 arg1, uint32 arg2, uint32 arg3, uint32 arg4, uint32 arg5, uint32 arg6);
extern uint32 call_macos7(uint32 tvect, uint32 arg1, uint32 arg2, uint32 arg3, uint32 arg4, uint32 arg5, uint32 arg6, uint32 arg7);
#ifdef __cplusplus
}
#endif

#endif
"""

SEMAPHORE_STUB_H = """#if defined(__APPLE__) && defined(__MACH__)
#include "{real_sem}"
#else
#include_next <semaphore.h>
#endif
"""

CPU_EMULATION_H = r"""#ifndef TEST_CPU_EMULATION_H
#define TEST_CPU_EMULATION_H
#include "sysdeps.h"
#include <string.h>
struct M68kRegisters { uint32 a[8]; uint32 d[8]; };
extern uint32 ReadMacInt8(uint32 addr);
extern uint32 ReadMacInt16(uint32 addr);
extern uint32 ReadMacInt32(uint32 addr);
extern void WriteMacInt8(uint32 addr, uint32 v);
extern void WriteMacInt16(uint32 addr, uint32 v);
extern void WriteMacInt32(uint32 addr, uint32 v);
extern uint8 *Mac2HostAddr(uint32 addr);
extern void *Mac_memset(uint32 addr, int c, size_t n);
extern void *Host2Mac_memcpy(uint32 dest, const void *src, size_t n);
extern void *Mac2Mac_memcpy(uint32 dest, uint32 src, size_t n);
extern void Execute68k(uint32 addr, M68kRegisters *r);
#endif
"""

MAIN_H = r"""#ifndef TEST_MAIN_H
#define TEST_MAIN_H
#include "sysdeps.h"
enum { INTFLAG_ETHER = 1 };
extern void SetInterruptFlag(uint32 flag);
extern void TriggerInterrupt(void);
extern void Set_pthread_attr(pthread_attr_t *attr, int prio);
extern uint64 GetTicks_usec(void);
extern void Delay_usec(uint32 usec);
extern void QuitEmulator(void);
extern char *vde_sock;
#endif
"""

PREFS_H = r"""#ifndef TEST_PREFS_H
#define TEST_PREFS_H
extern const char *PrefsFindString(const char *name, int index = 0);
extern bool PrefsFindBool(const char *name);
extern int32 PrefsFindInt32(const char *name);
#endif
"""

USER_STRINGS_H = r"""#ifndef TEST_USER_STRINGS_H
#define TEST_USER_STRINGS_H
enum {
    STR_SLIRP_NO_DNS_FOUND_WARN = 1,
    STR_NO_SHEEP_NET_DRIVER_WARN,
    STR_SHEEP_NET_ATTACH_WARN,
    STR_TUN_TAP_CONFIG_WARN,
    STR_BLOCKING_NET_SOCKET_WARN
};
extern const char *GetString(int num);
extern void WarningAlert(const char *text);
#endif
"""

PRINTER_H = r"""#ifndef TEST_PRINTER_H
#define TEST_PRINTER_H
#include <stdint.h>
#define HOST_SERVICE_ATTACH_REFUSED (-2)
static inline int host_service_attach(uint32_t, uint16_t, uint32_t, unsigned) { return -1; }
#endif
"""

PRINTER_RUNTIME_H = r"""#ifndef TEST_PRINTER_RUNTIME_H
#define TEST_PRINTER_RUNTIME_H
namespace printer {
void runtime_start_from_prefs(const char *pref_printer, const char *env_printer,
                              const char *pref_dir, const char *env_dir,
                              const char *home_dir, bool network_on, const char *backend);
void runtime_restart();
void runtime_stop();
}
#endif
"""

ETHER_H = r"""#ifndef TEST_ETHER_H
#define TEST_ETHER_H
#include "sysdeps.h"
#include <stddef.h>
typedef bool (*EtherFrameConsumer)(void *opaque, const uint8 *frame, size_t len);
extern void EtherInit(void);
extern void EtherExit(void);
extern const char *EtherBackendName(void);
extern void EtherGetMacAddress(uint8 out[6]);
extern void EtherSetMacAddress(const uint8 mac[6]);
extern void EtherResetHostTransport(void);
extern bool EtherVdeReconnectProbe(uint32 timeout_ms);
extern void EtherAttachFrameConsumer(EtherFrameConsumer fn, void *opaque);
extern bool EtherHostSendFrame(const uint8 *frame, size_t len);
extern void EtherBridgeReport(void);
extern bool EtherGuestImportsEnabled(void);
extern void OTEnterInterrupt(void);
extern void OTLeaveInterrupt(void);
extern void ether_dispatch_packet(uint32 p, uint32 length);
extern void OTCopy48BitAddress(const uint8 *src, uint8 *dst);
extern int ether_msgb_to_buffer(uint32 mp, uint8 *p);
extern int32 num_tx_packets;
extern int32 num_tx_buffer_full;
extern int32 num_ether_irq;
extern bool ether_driver_opened;
class EthernetPacket {
    uint32 packet;
public:
    EthernetPacket();
    ~EthernetPacket();
    uint32 addr(void) const { return packet; }
};
#endif
"""

ETHER_DEFS_H = r"""#ifndef TEST_ETHER_DEFS_H
#define TEST_ETHER_DEFS_H
#ifndef OTCopy48BitAddress
#define OTCopy48BitAddress(p1, p2) memcpy((p2), (p1), 6)
#endif
#endif
"""

VM_GUEST_BUFFER_H = r"""#ifndef TEST_VM_GUEST_BUFFER_H
#define TEST_VM_GUEST_BUFFER_H
#include "sysdeps.h"
enum { VMGB_ACCESS_READ = 1, VMGB_ACCESS_WRITE = 2 };
static const uint32 RAMBase = 0;
static const uint32 RAMSize = 0x01000000u;
static inline int ns_m18_hle_guest_buffer_xlate_on(void) { return 1; }
static inline uint8 *vm_guest_buffer_host(uint32, size_t) { return NULL; }
static inline uint8 *vm_guest_buffer_host_access_ex(uint32, size_t, int, void *, void *, void *) { return NULL; }
#endif
"""

OPENFIRMWARE_CI_H = r"""#ifndef TEST_OFCI_H
#define TEST_OFCI_H
#endif
"""

MACOS_UTIL_H = r"""#ifndef TEST_MACOS_UTIL_H
#define TEST_MACOS_UTIL_H
#include "sysdeps.h"
#include <stddef.h>
#include <time.h>
enum {
    noErr = 0,
    qLink = 0, qHead = 2, qTail = 6,
    dsQLink = 6, dsQDrive = 12, dsQRefNum = 14
};
#define FOURCC(a,b,c,d) (((uint32)(a) << 24) | ((uint32)(b) << 16) | ((uint32)(c) << 8) | (uint32)(d))
extern void MacOSUtilReset(void);
extern uint32 FindLibSymbol(const char *lib, const char *sym);
#endif
"""

THUNKS_H = r"""#ifndef TEST_THUNKS_H
#define TEST_THUNKS_H
#include "cpu_emulation.h"
#include <string.h>
struct SheepMem {
    static uint32 data;
    static uint32 proc;
    static uint32 align(uint32 size) { return (size + 3) & ~3u; }
    static uint32 Reserve(uint32 size) { data -= align(size); return data; }
    static void Release(uint32 size) { data += align(size); }
    static uint32 ReserveProc(uint32 size) { uint32 p = proc; proc += align(size); return p; }
};
static inline uint32 SheepProc(const uint8 *proc, uint32 proc_size) {
    uint32 m = SheepMem::ReserveProc(proc_size);
    Host2Mac_memcpy(m, proc, proc_size);
    return m;
}
#define BUILD_SHEEPSHAVER_PROCEDURE(PROC) \
    static uint32 PROC = 0; \
    if (PROC == 0) PROC = SheepProc(PROC##_template, sizeof(PROC##_template))
class SheepVar {
    uint32 m_base;
    uint32 m_size;
public:
    SheepVar(uint32 requested_size) { m_size = SheepMem::align(requested_size); m_base = SheepMem::Reserve(m_size); }
    ~SheepVar() { SheepMem::Release(m_size); }
    uint32 addr() const { return m_base; }
};
template<int N> struct SheepArray : public SheepVar { SheepArray() : SheepVar(N) {} };
struct SheepVar32 : public SheepVar {
    SheepVar32() : SheepVar(4) {}
    SheepVar32(uint32 v) : SheepVar(4) { WriteMacInt32(addr(), v); }
    uint32 value() const { return ReadMacInt32(addr()); }
};
struct SheepString : public SheepVar {
    SheepString(const char *str) : SheepVar(str ? (uint32)strlen(str) + 1 : 1) {
        if (str) Host2Mac_memcpy(addr(), str, strlen(str) + 1);
        else WriteMacInt8(addr(), 0);
    }
    char *value() const { return (char *)Mac2HostAddr(addr()); }
};
#endif
"""

SONY_H = r"""#ifndef TEST_SONY_H
#define TEST_SONY_H
static inline bool SonyMountVolume(void *) { return false; }
#endif
"""

DISK_H = r"""#ifndef TEST_DISK_H
#define TEST_DISK_H
static inline bool DiskMountVolume(void *) { return false; }
#endif
"""

CDROM_H = r"""#ifndef TEST_CDROM_H
#define TEST_CDROM_H
static inline bool CDROMMountVolume(void *) { return false; }
#endif
"""

XLOWMEM_H = r"""#ifndef TEST_XLOWMEM_H
#define TEST_XLOWMEM_H
enum { XLM_RUN_MODE = 0x100 };
#endif
"""

EMUL_OP_H = r"""#ifndef TEST_EMUL_OP_H
#define TEST_EMUL_OP_H
enum { MODE_EMUL_OP = 1, MODE_68K = 0, M68K_RTS = 0x4e75 };
#endif
"""

DEBUG_H = r"""#ifndef TEST_DEBUG_H
#define TEST_DEBUG_H
#define D(x)
#define bug(...)
#endif
"""

ETHER_HARNESS_CPP = r"""
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int g_pipe_calls = 0;
static int g_fail_pipe_on_call = 0;
static int g_close_calls = 0;
static int g_close_ebadf = 0;

static int test_pipe(int fds[2]) {
    ++g_pipe_calls;
    if (g_fail_pipe_on_call != 0 && g_pipe_calls == g_fail_pipe_on_call) {
        errno = EMFILE;
        return -1;
    }
    return pipe(fds);
}

static int test_close(int fd_arg) {
    ++g_close_calls;
    int rc = close(fd_arg);
    if (rc < 0 && errno == EBADF)
        ++g_close_ebadf;
    return rc;
}

#define pipe test_pipe
#define close test_close
#include "__ETHER_UNIX_CPP__"
#undef pipe
#undef close

/* Stubs required by ether_unix.cpp */
static const char *g_pref_ether = NULL;
static bool g_pref_nonet = false;
static int g_slirp_init_ret = 0;
static int g_printer_stop_calls = 0;
int32 num_tx_packets = 0;
int32 num_tx_buffer_full = 0;
int32 num_ether_irq = 0;
bool ether_driver_opened = true;
char *vde_sock = NULL;

const char *PrefsFindString(const char *name, int index) {
    (void)index;
    if (strcmp(name, "ether") == 0)
        return g_pref_ether;
    return NULL;
}
bool PrefsFindBool(const char *name) {
    if (strcmp(name, "nonet") == 0)
        return g_pref_nonet;
    return false;
}
int32 PrefsFindInt32(const char *name) { (void)name; return 0; }
const char *GetString(int num) { (void)num; return "warn:%s:%s"; }
void WarningAlert(const char *text) { (void)text; }
void SetInterruptFlag(uint32 flag) { (void)flag; }
void TriggerInterrupt(void) {}
void Set_pthread_attr(pthread_attr_t *attr, int prio) {
    (void)prio;
    pthread_attr_init(attr);
}
uint64 GetTicks_usec(void) { return 1000; }
void Delay_usec(uint32 usec) { usleep(usec); }
void QuitEmulator(void) { abort(); }

uint32 ReadMacInt8(uint32) { return 0; }
uint32 ReadMacInt16(uint32) { return 0; }
uint32 ReadMacInt32(uint32) { return 0; }
void WriteMacInt8(uint32, uint32) {}
void WriteMacInt16(uint32, uint32) {}
void WriteMacInt32(uint32, uint32) {}
uint8 *Mac2HostAddr(uint32) { return NULL; }
void *Mac_memset(uint32, int, size_t) { return NULL; }
void *Host2Mac_memcpy(uint32, const void *, size_t) { return NULL; }
void *Mac2Mac_memcpy(uint32, uint32, size_t) { return NULL; }
void Execute68k(uint32, M68kRegisters *) {}

bool EtherGuestImportsEnabled(void) { return false; }
void OTEnterInterrupt(void) {}
void OTLeaveInterrupt(void) {}
int ether_msgb_to_buffer(uint32, uint8 *) { return 0; }
EthernetPacket::EthernetPacket() : packet(0) {}
EthernetPacket::~EthernetPacket() {}
void ether_dispatch_packet(uint32, uint32) {}

int slirp_init(void) { return g_slirp_init_ret; }
int slirp_select_fill(int *pnfds, fd_set *r, fd_set *w, fd_set *x) {
    (void)r; (void)w; (void)x;
    *pnfds = -1;
    return 5000;
}
void slirp_select_poll(fd_set *, fd_set *, fd_set *) {}
void slirp_input(const uint8 *, int) {}
int slirp_redir(int, int, struct in_addr, int) { return 0; }

namespace printer {
void runtime_start_from_prefs(const char *, const char *, const char *,
                              const char *, const char *, bool, const char *) {}
void runtime_restart() {}
void runtime_stop() { ++g_printer_stop_calls; }
}

static int count_open_fds(void) {
    int count = 0;
    for (int i = 0; i < 1024; ++i) {
        if (fcntl(i, F_GETFD) != -1)
            ++count;
    }
    return count;
}

int main(int argc, char **argv) {
    if (argc < 2)
        return 2;
    const char *mode = argv[1];

    if (strcmp(mode, "case_a") == 0) {
        int failures = 0;
        /* Subcase A1: nonet -> net_open == false; EtherExit() must not run ether_exit() */
        g_pref_nonet = true;
        g_pref_ether = "slirp";
        g_printer_stop_calls = 0;
        EtherInit();
        assert(!net_open);
        EtherExit();
        if (g_printer_stop_calls != 0) {
            fprintf(stderr, "FAIL Case A1: EtherExit() called ether_exit() when net_open==false (printer_stop=%d)\n",
                    g_printer_stop_calls);
            ++failures;
        }

        /* Subcase A2: failed ether_init() -> net_open == false; EtherExit() must not run ether_exit() */
        g_pref_nonet = false;
        g_slirp_init_ret = -1;
        g_printer_stop_calls = 0;
        EtherInit();
        assert(!net_open);
        EtherExit();
        if (g_printer_stop_calls != 0) {
            fprintf(stderr, "FAIL Case A2: EtherExit() called ether_exit() after failed ether_init() (printer_stop=%d)\n",
                    g_printer_stop_calls);
            ++failures;
        }

        /* Subcase A3: successful EtherInit() + strdup net_if_name + repeated EtherExit() / ether_exit() */
        g_slirp_init_ret = 0;
        g_pipe_calls = 0;
        g_fail_pipe_on_call = 0;
        g_close_ebadf = 0;
        const int fds_before = count_open_fds();
        EtherInit();
        assert(net_open);
        net_if_name = strdup("tap0");

        EtherExit();
        assert(!net_open);
        if (net_if_name != NULL || fd != -1 || slirp_output_fd != -1 ||
            slirp_input_fds[0] != -1 || slirp_input_fds[1] != -1 || net_if_type != -1) {
            fprintf(stderr, "FAIL Case A3: ether_exit() did not reset teardown globals\n");
            ++failures;
        }
        /* Second EtherExit() and direct ether_exit() must be idempotent: no double-free, no EBADF */
        EtherExit();
        ether_exit();
        if (g_close_ebadf != 0) {
            fprintf(stderr, "FAIL Case A3: double-close EBADF count=%d\n", g_close_ebadf);
            ++failures;
        }
        const int fds_after = count_open_fds();
        if (fds_after != fds_before) {
            fprintf(stderr, "FAIL Case A3: fd count mismatch before=%d after=%d\n", fds_before, fds_after);
            ++failures;
        }
        if (failures != 0)
            return 1;
        printf("PASS Case A\n");
        return 0;
    }

    if (strcmp(mode, "case_b") == 0) {
        g_pref_nonet = false;
        g_pref_ether = "slirp";
        g_slirp_init_ret = 0;
        g_pipe_calls = 0;
        g_fail_pipe_on_call = 2; /* fail pipe(slirp_input_fds) after pipe(fds) */
        const int fds_before = count_open_fds();
        const bool ok = ether_init();
        const int fds_after = count_open_fds();
        if (ok) {
            fprintf(stderr, "FAIL Case B: ether_init() unexpectedly succeeded\n");
            return 1;
        }
        if (fds_after != fds_before) {
            fprintf(stderr, "FAIL Case B: leaked fds on partial pipe failure: before=%d after=%d\n",
                    fds_before, fds_after);
            return 1;
        }
        if (fd != -1 || slirp_output_fd != -1) {
            fprintf(stderr, "FAIL Case B: fd=%d slirp_output_fd=%d not reset to -1\n",
                    fd, slirp_output_fd);
            return 1;
        }
        printf("PASS Case B\n");
        return 0;
    }

    if (strcmp(mode, "case_e") == 0) {
        /* Cooperative teardown while receive_func is blocked in sem_wait(&int_ack). */
        g_pref_nonet = false;
        g_pref_ether = "slirp";
        g_slirp_init_ret = 0;
        g_pipe_calls = 0;
        g_fail_pipe_on_call = 0;
        g_close_ebadf = 0;
        const int fds_before = count_open_fds();
        ether_driver_opened = true;
        EtherInit();
        assert(net_open);
        const uint8 pkt[4] = {0xaa, 0xbb, 0xcc, 0xdd};
        assert(write(slirp_output_fd, pkt, sizeof(pkt)) == (ssize_t)sizeof(pkt));
        usleep(20000);
        EtherExit();
        ether_driver_opened = false;
        assert(!net_open);
        const int fds_after = count_open_fds();
        if (fds_after != fds_before || g_close_ebadf != 0) {
            fprintf(stderr, "FAIL Case E: fds before=%d after=%d ebadf=%d\n",
                    fds_before, fds_after, g_close_ebadf);
            return 1;
        }
        printf("PASS Case E\n");
        return 0;
    }

    return 2;
}
"""

MACOS_UTIL_HARNESS_CPP = r"""
#include "sysdeps.h"
#include "cpu_emulation.h"
#include "macos_util.h"
#include "thunks.h"
#include "xlowmem.h"
#include "emul_op.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8 g_guest_mem[4096];
uint32 SheepMem::data = 3584;
uint32 SheepMem::proc = 512;

static int g_call_macos6_calls = 0;

uint32 ReadMacInt8(uint32 addr) { return g_guest_mem[addr]; }
uint32 ReadMacInt16(uint32 addr) {
    return ((uint32)g_guest_mem[addr] << 8) | g_guest_mem[addr + 1];
}
uint32 ReadMacInt32(uint32 addr) {
    return ((uint32)g_guest_mem[addr] << 24) | ((uint32)g_guest_mem[addr + 1] << 16) |
           ((uint32)g_guest_mem[addr + 2] << 8) | g_guest_mem[addr + 3];
}
void WriteMacInt8(uint32 addr, uint32 v) { g_guest_mem[addr] = (uint8)v; }
void WriteMacInt16(uint32 addr, uint32 v) {
    g_guest_mem[addr] = (uint8)(v >> 8);
    g_guest_mem[addr + 1] = (uint8)v;
}
void WriteMacInt32(uint32 addr, uint32 v) {
    g_guest_mem[addr] = (uint8)(v >> 24);
    g_guest_mem[addr + 1] = (uint8)(v >> 16);
    g_guest_mem[addr + 2] = (uint8)(v >> 8);
    g_guest_mem[addr + 3] = (uint8)v;
}
uint8 *Mac2HostAddr(uint32 addr) { return g_guest_mem + addr; }
void *Mac_memset(uint32 addr, int c, size_t n) { return memset(g_guest_mem + addr, c, n); }
void *Host2Mac_memcpy(uint32 dest, const void *src, size_t n) { return memcpy(g_guest_mem + dest, src, n); }
void *Mac2Mac_memcpy(uint32 dest, uint32 src, size_t n) { return memmove(g_guest_mem + dest, g_guest_mem + src, n); }
void Execute68k(uint32, M68kRegisters *) {}
int32 PrefsFindInt32(const char *) { return 0; }
void QuitEmulator(void) { abort(); }

extern "C" {
uint32 call_macos(uint32) { return 0; }
uint32 call_macos1(uint32, uint32) { return 0; }
uint32 call_macos2(uint32, uint32, uint32) { return 0; }
uint32 call_macos3(uint32, uint32, uint32, uint32) { return 0; }
uint32 call_macos4(uint32, uint32, uint32, uint32, uint32) { return 0; }
uint32 call_macos5(uint32, uint32, uint32, uint32, uint32, uint32) { return 0; }
uint32 call_macos6(uint32 tvect, uint32, uint32, uint32, uint32, uint32, uint32) {
    ++g_call_macos6_calls;
    if (tvect == 0) {
        fprintf(stderr, "FAIL Case C: call_macos6 invoked with null tvect\n");
        abort();
    }
    return 0;
}
uint32 call_macos7(uint32, uint32, uint32, uint32, uint32, uint32, uint32, uint32) { return 0; }
}

int main(void) {
    MacOSUtilReset();
    WriteMacInt32(XLM_RUN_MODE, MODE_68K); /* non-EMUL_OP branch */
    const uint32 sym = FindLibSymbol("\014InterfaceLib", "\006allocb");
    if (sym != 0 || g_call_macos6_calls != 0) {
        fprintf(stderr, "FAIL Case C: sym=%u call_macos6_calls=%d\n", sym, g_call_macos6_calls);
        return 1;
    }
    /* Diagnostic #2853 arm preserved when NS_2853_ETHER_NDRV + NS_2853_REFUSE_NULL_CFM set */
    setenv("NS_2853_ETHER_NDRV", "1", 1);
    setenv("NS_2853_REFUSE_NULL_CFM", "1", 1);
    const uint32 sym2 = FindLibSymbol("\014InterfaceLib", "\006allocb");
    if (sym2 != 0 || g_call_macos6_calls != 0) {
        fprintf(stderr, "FAIL Case C (diag arm): sym=%u call_macos6_calls=%d\n", sym2, g_call_macos6_calls);
        return 1;
    }
    printf("PASS Case C\n");
    return 0;
}
"""


def _write_stubs(inc_dir: Path) -> None:
    inc_dir.mkdir(parents=True, exist_ok=True)
    files = {
        "sysdeps.h": SYSDEPS_H,
        "semaphore.h": SEMAPHORE_STUB_H.format(real_sem=str(SEMAPHORE_H_REAL)),
        "cpu_emulation.h": CPU_EMULATION_H,
        "main.h": MAIN_H,
        "prefs.h": PREFS_H,
        "user_strings.h": USER_STRINGS_H,
        "printer.h": PRINTER_H,
        "printer_runtime.h": PRINTER_RUNTIME_H,
        "ether.h": ETHER_H,
        "ether_defs.h": ETHER_DEFS_H,
        "vm_guest_buffer.h": VM_GUEST_BUFFER_H,
        "openfirmware_ci.h": OPENFIRMWARE_CI_H,
        "macos_util.h": MACOS_UTIL_H,
        "thunks.h": THUNKS_H,
        "sony.h": SONY_H,
        "disk.h": DISK_H,
        "cdrom.h": CDROM_H,
        "xlowmem.h": XLOWMEM_H,
        "emul_op.h": EMUL_OP_H,
        "debug.h": DEBUG_H,
    }
    for name, content in files.items():
        (inc_dir / name).write_text(content, encoding="utf-8")


class EtherTeardownAndUbTest(unittest.TestCase):
    def _cxx(self) -> str:
        env = os.environ.get("CXX")
        if env:
            return env
        for cand in ("c++", "g++", "clang++"):
            found = shutil.which(cand)
            if found:
                return found
        self.skipTest("no C++ compiler found")

    def _is_clang(self, cxx: str) -> bool:
        try:
            ver = subprocess.run(
                [cxx, "--version"], capture_output=True, text=True, timeout=15
            )
            return "clang" in (ver.stdout + ver.stderr).lower()
        except Exception:
            return False

    def _compile_ether_harness(self, tmp: Path, extra_flags=()) -> Path:
        inc = tmp / "inc"
        _write_stubs(inc)
        ether_copy = tmp / "ether_unix.cpp"
        shutil.copy2(ETHER_UNIX_CPP, ether_copy)
        harness = tmp / "ether_harness.cpp"
        harness.write_text(
            ETHER_HARNESS_CPP.replace("__ETHER_UNIX_CPP__", str(ether_copy)),
            encoding="utf-8",
        )
        exe = tmp / "ether_harness"
        res = subprocess.run(
            [
                self._cxx(),
                "-std=c++11",
                "-g",
                "-O1",
                "-fsanitize=address,undefined",
                "-fno-omit-frame-pointer",
                "-DSHEEPSHAVER",
                *extra_flags,
                f"-I{inc}",
                f"-I{SLIRP_DIR}",
                str(harness),
                "-lpthread",
                "-o",
                str(exe),
            ],
            capture_output=True,
            text=True,
            timeout=120,
        )
        self.assertEqual(res.returncode, 0, f"ether_unix compile failed:\n{res.stderr}")
        return exe

    def test_case_a_ether_exit_idempotent_and_noop_when_closed(self):
        with tempfile.TemporaryDirectory() as td:
            exe = self._compile_ether_harness(Path(td))
            res = subprocess.run([str(exe), "case_a"], capture_output=True, text=True, timeout=30)
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
            self.assertIn("PASS Case A", res.stdout)

    def test_case_b_slirp_partial_pipe_failure_no_fd_leak(self):
        with tempfile.TemporaryDirectory() as td:
            exe = self._compile_ether_harness(Path(td))
            res = subprocess.run([str(exe), "case_b"], capture_output=True, text=True, timeout=30)
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
            self.assertIn("PASS Case B", res.stdout)

    def test_case_c_macos_util_warnings_and_null_tvect_refusal(self):
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            self._compile_ether_harness(tmp, extra_flags=("-Werror=deprecated-declarations",))
            inc = tmp / "inc"
            _write_stubs(inc)
            harness = tmp / "macos_util_harness.cpp"
            harness.write_text(MACOS_UTIL_HARNESS_CPP, encoding="utf-8")

            cxx = self._cxx()
            ptr_cmp_flag = (
                "-Werror=tautological-pointer-compare"
                if self._is_clang(cxx)
                else "-Werror=address"
            )
            for emul_ppc in (1, 0):
                exe = tmp / f"macos_util_harness_{emul_ppc}"
                res = subprocess.run(
                    [
                        cxx,
                        "-std=c++11",
                        "-g",
                        "-O1",
                        "-fsanitize=address,undefined",
                        "-fno-omit-frame-pointer",
                        f"-DEMULATED_PPC={emul_ppc}",
                        ptr_cmp_flag,
                        f"-I{inc}",
                        str(MACOS_UTIL_CPP),
                        str(harness),
                        "-o",
                        str(exe),
                    ],
                    capture_output=True,
                    text=True,
                    timeout=120,
                )
                self.assertEqual(
                    res.returncode,
                    0,
                    f"macos_util compile failed (EMULATED_PPC={emul_ppc}):\n{res.stderr}",
                )
                run_res = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30)
                self.assertEqual(run_res.returncode, 0, run_res.stdout + run_res.stderr)
                self.assertIn("PASS Case C", run_res.stdout)

    def test_case_d_sys_unix_and_slirp_misc_cleanup(self):
        sys_unix = (ROOT / "SheepShaver/src/Unix/sys_unix.cpp").read_text(encoding="utf-8")
        self.assertFalse('"%as' in sys_unix, "sys_unix.cpp must use POSIX %ms, not deprecated GNU %as")
        self.assertIn('"%ms %ms %ms"', sys_unix)
        self.assertIn('char *dummy = NULL;', sys_unix)
        self.assertIn('sscanf(line, "%ms', sys_unix)

        misc_c = (ROOT / "SheepShaver/src/slirp/misc.c").read_text(encoding="utf-8")
        misc_h = (ROOT / "SheepShaver/src/slirp/misc.h").read_text(encoding="utf-8")
        self.assertIsNone(re.search(r"(?m)^\s*add_emu\s*\(", misc_c))
        self.assertIsNone(re.search(r"(?m)\badd_emu\b", misc_h))

    def test_case_e_cooperative_shutdown_without_pthread_cancel(self):
        ether_src = ETHER_UNIX_CPP.read_text(encoding="utf-8")
        self.assertNotIn("pthread_cancel(", ether_src)
        self.assertNotIn("pthread_testcancel(", ether_src)
        self.assertNotIn("pthread_setcancelstate(", ether_src)
        with tempfile.TemporaryDirectory() as td:
            exe = self._compile_ether_harness(Path(td))
            res = subprocess.run([str(exe), "case_e"], capture_output=True, text=True, timeout=10)
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
            self.assertIn("PASS Case E", res.stdout)


if __name__ == "__main__":
    unittest.main()
