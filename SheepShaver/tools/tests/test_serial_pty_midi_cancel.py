#!/usr/bin/env python3
"""Synthetic dual-PTY MIDI-paced serial direction-cancel & reopen tests.

Compiles the real extracted ``XSERDPort`` lifecycle/IO/KillIO methods from
``SheepShaver/src/Unix/serial_unix.cpp`` and runs them against two real POSIX
PTY pairs (``openpty()``, raw ``cfmakeraw()``) paced like 31,250 bps MIDI
(320 us/byte). NO hardware MIDI interface qualification is claimed.

Covers:
1. Dual-port isolation under backpressure: cancelling ``.AOut`` or ``.AIn``
   on Port A leaves Port A's opposite direction AND Port B's full-duplex
   MIDI stream intact with exact byte order and zero errors.
2. Close + reopen exact first byte: cancelling under backpressure with stale
   queued bytes, closing Port A, reopening real ``XSERDPort::open()`` on the
   same PTY slave, and verifying the exact first byte and full sequence of a
   fresh MIDI SysEx frame (zero stale leakage).
3. Explicit negative-control mutations against real extracted
   ``serial_unix.cpp`` source: ``wrong_dir``, ``no_tcflush``,
   ``no_quitting_reset``, ``no_drain_cancel``, and ``cross_port_cancel``.

Implementation notes: ``extract_function()`` uses a simple brace counter and
expects extracted methods not to contain unbalanced braces in comments or
string literals; ``HARNESS_PREFIX`` mirrors the ``XSERDPort`` member layout
from ``serial_unix.cpp``.
"""
from __future__ import annotations

import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

SRC_DIR = Path(__file__).resolve().parents[2] / "src"
SOURCE = SRC_DIR / "Unix" / "serial_unix.cpp"


def extract_function(text: str, signature: str) -> str:
    start = text.index(signature)
    i = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[i] == "{") - (text[i] == "}")
        i += 1
    return text[start:i] + "\n"


SIGNATURES = [
    "static bool serial_guest_ram_span_ok(",
    "static uint8 *serial_resolve_guest_buf(",
    "bool XSERDPort::open_pipe_pair(",
    "void XSERDPort::close_pipe_pair(",
    "void XSERDPort::signal_pipe(",
    "void XSERDPort::drain_pipe(",
    "bool XSERDPort::open_cancel_pipes(",
    "void XSERDPort::close_cancel_pipes(",
    "void XSERDPort::signal_cancel_pipe(",
    "void XSERDPort::drain_cancel_pipe(",
    "void XSERDPort::signal_all_cancel_pipes(",
    "void XSERDPort::configure_fd_nonblock(",
    "int XSERDPort::wait_fd_ready(",
    "bool XSERDPort::configure(",
    "int16 XSERDPort::open(",
    "int16 XSERDPort::close(",
    "int16 XSERDPort::prime_in(",
    "int16 XSERDPort::prime_out(",
    "bool XSERDPort::take_completed_read(",
    "bool XSERDPort::take_completed_write(",
    "int16 XSERDPort::control(",
    "void *XSERDPort::input_func(",
    "void *XSERDPort::output_func(",
]

HARNESS_PREFIX = r'''
#include <atomic>
#include <cassert>
#include <cerrno>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <mutex>
#include <poll.h>
#include <pthread.h>
#include <semaphore.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <thread>
#include <unistd.h>
#include <vector>
#if defined(__APPLE__)
#include <util.h>
#elif defined(__linux__)
#include <pty.h>
#include <linux/kdev_t.h>
#include <linux/major.h>
#else
#include <libutil.h>
#endif

#define D(x) do {} while (0)
#define MONITOR 0

using uint8 = uint8_t;
using uint16 = uint16_t;
using int16 = int16_t;
using uint32 = uint32_t;
using int32 = int32_t;

enum {
    VMGB_ACCESS_READ = 1,
    VMGB_ACCESS_WRITE = 2,
    noErr = 0,
    openErr = -23,
    readErr = -19,
    writErr = -20,
    paramErr = -50,
    abortErr = -27,
    controlErr = -17,
    ioResult = 16,
    ioBuffer = 32,
    ioReqCount = 36,
    ioActCount = 40,
    dCtlRefNum = 24,
    csParam = 28,
    INTFLAG_SERIAL = 1,
    kSERDConfiguration = 8,
    kSERDInputBuffer = 9,
    kSERDSerHShake = 10,
    kSERDSetBreak = 11,
    kSERDClearBreak = 12,
    kSERDBaudRate = 13,
    kSERDHandshake = 14,
    kSERDHandshakeRS232 = 22,
    kSERD115KBaud = 24,
    kSERD230KBaud = 25,
    kSERDSetHighSpeed = 26,
    kSERDMiscOptions = 16,
    kSERDAssertDTR = 17,
    kSERDNegateDTR = 18,
    kSERDSetPEChar = 19,
    kSERDSetPEAltChar = 20,
    kSERDResetChannel = 21,
    kSERDAssertRTS = 27,
    kSERDNegateRTS = 28,
    kOptionPreserveDTR = 1,
    stop10 = 0x4000,
    stop20 = 0xc000,
    noParity = 0x0000,
    oddParity = 0x1000,
    evenParity = 0x3000,
    data5 = 0x0000,
    data6 = 0x0400,
    data7 = 0x0800,
    data8 = 0x0c00,
    baud150 = 763,
    baud300 = 380,
    baud600 = 189,
    baud1200 = 94,
    baud1800 = 62,
    baud2400 = 46,
    baud4800 = 22,
    baud9600 = 10,
    baud19200 = 4,
    baud38400 = 1,
    baud57600 = 0,
};

// Separate guest address spaces for Port A and Port B so concurrent threads
// never alias parameter blocks or buffers.
static std::mutex mem_mutex;
static uint8 guest_mem[0x100000];
static constexpr uint32 RAMSize = sizeof(guest_mem);
static std::atomic<int> irq_count{0};

static uint8 ReadMacInt8(uint32 a) {
    std::lock_guard<std::mutex> g(mem_mutex);
    return guest_mem[a];
}
static uint16 ReadMacInt16(uint32 a) {
    std::lock_guard<std::mutex> g(mem_mutex);
    return uint16((guest_mem[a] << 8) | guest_mem[a + 1]);
}
static uint32 ReadMacInt32(uint32 a) {
    std::lock_guard<std::mutex> g(mem_mutex);
    return (uint32(guest_mem[a]) << 24) | (uint32(guest_mem[a + 1]) << 16) |
           (uint32(guest_mem[a + 2]) << 8) | uint32(guest_mem[a + 3]);
}
static void WriteMacInt16(uint32 a, uint16 v) {
    std::lock_guard<std::mutex> g(mem_mutex);
    guest_mem[a] = uint8(v >> 8);
    guest_mem[a + 1] = uint8(v & 0xff);
}
static void WriteMacInt32(uint32 a, uint32 v) {
    std::lock_guard<std::mutex> g(mem_mutex);
    guest_mem[a] = uint8(v >> 24);
    guest_mem[a + 1] = uint8(v >> 16);
    guest_mem[a + 2] = uint8(v >> 8);
    guest_mem[a + 3] = uint8(v);
}
static void *Mac2HostAddr(uint32 a) { return &guest_mem[a]; }
static void SetInterruptFlag(uint32) {}
static void TriggerInterrupt() { irq_count++; }

struct XSERDPort {
    enum ReqState { REQ_IDLE = 0, REQ_ACTIVE = 1, REQ_DONE = 2 };
    enum { serial, parallel, pty, midi } protocol = serial;
    const char *device_name = nullptr;
    int fd = -1;
    pid_t pid = 0;
    std::atomic<bool> read_killed{false}, write_killed{false}, quitting{false};
    std::atomic<bool> input_thread_cancel{false}, output_thread_cancel{false};
    std::atomic<bool> read_pending{false}, read_done{false};
    std::atomic<bool> write_pending{false}, write_done{false};
    bool input_thread_active = false, output_thread_active = false;
    pthread_t input_thread{}, output_thread{};
    pthread_attr_t thread_attr{};
    sem_t input_signal{}, output_signal{};
    uint32 input_pb = 0, output_pb = 0;
    uint8 *input_buf = nullptr;
    uint32 input_len = 0;
    const uint8 *output_buf = nullptr;
    uint32 output_len = 0;
    uint32 read_dce = 0, write_dce = 0;
    int16 read_result = 0, write_result = 0;
    std::mutex io_mutex;
    std::condition_variable io_cv;
    ReqState read_state = REQ_IDLE, write_state = REQ_IDLE;
    bool read_worker_busy = false, write_worker_busy = false;
    bool read_worker_exited = false, write_worker_exited = false;
    int input_cancel_pipe[2] = {-1, -1};
    int output_cancel_pipe[2] = {-1, -1};
    struct termios mode{};

    explicit XSERDPort(const char *dev) : device_name(dev) {
        pthread_attr_init(&thread_attr);
    }
    ~XSERDPort() {
        if (input_thread_active || output_thread_active || fd >= 0) close();
        pthread_attr_destroy(&thread_attr);
    }

    static bool open_pipe_pair(int fds[2]);
    static void close_pipe_pair(int fds[2]);
    static void signal_pipe(int fds[2]);
    static void drain_pipe(int fds[2]);

    bool open_pty(void) { return false; }
    void reap_pty_child(void) {}
    bool open_cancel_pipes(void);
    void close_cancel_pipes(void);
    void signal_cancel_pipe(bool is_out);
    void drain_cancel_pipe(bool is_out);
    void signal_all_cancel_pipes(void);
    void configure_fd_nonblock(void);
    int wait_fd_ready(short events, bool is_out);
    bool configure(uint16 config);
    void set_handshake(uint32, bool) {}
    int16 open(uint16 config);
    int16 prime_in(uint32 pb, uint32 dce);
    int16 prime_out(uint32 pb, uint32 dce);
    bool take_completed_read(int16 &result, uint32 &dce);
    bool take_completed_write(int16 &result, uint32 &dce);
    int16 control(uint32 pb, uint32 dce, uint16 code);
    int16 close(void);
    static void *input_func(void *arg);
    static void *output_func(void *arg);
};

// Optional hook for the cross-port negative control mutant.
static XSERDPort *g_cross_port_target = nullptr;
'''

HARNESS_MAIN = r'''
// Disjoint guest memory regions for Port A and Port B.
static constexpr uint32 A_PB_IN = 0x0100, A_DCE_IN = 0x0180, A_BUF_IN = 0x0200;
static constexpr uint32 A_PB_OUT = 0x0300, A_DCE_OUT = 0x0380, A_BUF_OUT = 0x1000;
static constexpr uint32 B_PB_IN = 0x40100, B_DCE_IN = 0x40180, B_BUF_IN = 0x40200;
static constexpr uint32 B_PB_OUT = 0x40300, B_DCE_OUT = 0x40380, B_BUF_OUT = 0x41000;
static constexpr uint32 MIDI_BIG_LEN = 32768; // Exceeds macOS PTY output buffer (1 KiB - 16 KiB)
static constexpr uint16 MIDI_CFG = stop10 | noParity | data8 | baud38400;

static void setup_pb(uint32 pb, uint32 buf, uint32 len) {
    WriteMacInt16(pb + ioResult, 1);
    WriteMacInt32(pb + ioBuffer, buf);
    WriteMacInt32(pb + ioReqCount, len);
    WriteMacInt32(pb + ioActCount, 0xdeadbeefu);
}

static bool wait_flag(const std::atomic<bool> &flag, int timeout_ms) {
    for (int i = 0; i < timeout_ms; i++) {
        if (flag.load()) return true;
        usleep(1000);
    }
    return flag.load();
}

static bool wait_busy(XSERDPort &p, bool is_out, int timeout_ms) {
    for (int i = 0; i < timeout_ms; i++) {
        {
            std::lock_guard<std::mutex> lk(p.io_mutex);
            if (is_out ? p.write_worker_busy : p.read_worker_busy) return true;
        }
        usleep(1000);
    }
    return false;
}

static void open_raw_pty(int &master, int &slave, char slave_name[128]) {
    assert(openpty(&master, &slave, slave_name, nullptr, nullptr) == 0);
    struct termios t{};
    assert(tcgetattr(slave, &t) == 0);
    cfmakeraw(&t);
    t.c_cc[VMIN] = 1;
    t.c_cc[VTIME] = 0;
    assert(tcsetattr(slave, TCSANOW, &t) == 0);
    assert(tcgetattr(master, &t) == 0);
    cfmakeraw(&t);
    assert(tcsetattr(master, TCSANOW, &t) == 0);
    int flags = fcntl(master, F_GETFL, 0);
    assert(flags >= 0 && fcntl(master, F_SETFL, flags | O_NONBLOCK) == 0);
}

static ssize_t write_all_master(int fd, const uint8 *buf, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = ::write(fd, buf + sent, len - sent);
        if (n > 0) { sent += size_t(n); continue; }
        if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) {
            usleep(320); // ~31,250 bps MIDI byte pacing
            continue;
        }
        return -1;
    }
    return ssize_t(sent);
}

int main(int argc, char **argv) {
    bool check_cross = (argc > 1 && strcmp(argv[1], "cross-port") == 0);
    int master_a = -1, slave_a = -1, master_b = -1, slave_b = -1;
    char name_a[128] = {}, name_b[128] = {};
    open_raw_pty(master_a, slave_a, name_a);
    open_raw_pty(master_b, slave_b, name_b);

    // Refnums: -6 = .AIn (is_out=false), -7 = .AOut (is_out=true).
    WriteMacInt16(A_DCE_IN + dCtlRefNum, uint16(-6));
    WriteMacInt16(A_DCE_OUT + dCtlRefNum, uint16(-7));
    WriteMacInt16(B_DCE_IN + dCtlRefNum, uint16(-6));
    WriteMacInt16(B_DCE_OUT + dCtlRefNum, uint16(-7));

    XSERDPort port_a(name_a);
    XSERDPort port_b(name_b);
    if (check_cross) g_cross_port_target = &port_b;

    assert(port_a.open(MIDI_CFG) == noErr);
    assert(port_b.open(MIDI_CFG) == noErr);

    // Phase 1: Port A write backpressure + concurrent Port A read + Port B full-duplex
    // MIDI-paced stream (12 x 3-byte Note-On = 36 bytes at 320 us/byte).
    const uint32 midi_len = 36;
    uint8 midi_b_tx[midi_len], midi_b_rx[midi_len];
    for (uint32 i = 0; i < midi_len; i += 3) {
        midi_b_tx[i] = 0x90;
        midi_b_tx[i + 1] = uint8((0x30 + i / 3) & 0x7f);
        midi_b_tx[i + 2] = uint8((0x40 + i) & 0x7f);
        midi_b_rx[i] = 0x80;
        midi_b_rx[i + 1] = uint8((0x20 + i / 3) & 0x7f);
        midi_b_rx[i + 2] = uint8((0x10 + i) & 0x7f);
    }
    for (uint32 i = 0; i < MIDI_BIG_LEN; i++) {
        guest_mem[A_BUF_OUT + i] = uint8(0xB0 | (i & 0x0f));
    }
    memcpy(&guest_mem[B_BUF_OUT], midi_b_tx, midi_len);

    // Prime Port B full duplex and Port A read + large un-drained write.
    setup_pb(B_PB_IN, B_BUF_IN, midi_len);
    setup_pb(B_PB_OUT, B_BUF_OUT, midi_len);
    assert(port_b.prime_in(B_PB_IN, B_DCE_IN) == 1);
    assert(port_b.prime_out(B_PB_OUT, B_DCE_OUT) == 1);

    setup_pb(A_PB_IN, A_BUF_IN, 3);
    setup_pb(A_PB_OUT, A_BUF_OUT, MIDI_BIG_LEN);
    assert(port_a.prime_in(A_PB_IN, A_DCE_IN) == 1);
    assert(port_a.prime_out(A_PB_OUT, A_DCE_OUT) == 1);

    assert(wait_busy(port_a, true, 1000));
    assert(wait_busy(port_a, false, 1000));
    assert(wait_busy(port_b, false, 1000));
    usleep(10000); // let Port A output block under PTY backpressure

    // Cancel ONLY Port A .AOut under backpressure.
    assert(port_a.control(0, A_DCE_OUT, 1) == noErr);
    assert(int16(ReadMacInt16(A_PB_OUT + ioResult)) == abortErr);
    assert(ReadMacInt32(A_PB_OUT + ioActCount) == 0);
    int16 res = 0; uint32 dce = 0;
    assert(!port_a.take_completed_write(res, dce));

    // Port A .AIn must still be active and receive its exact 3-byte MIDI Note-On.
    {
        std::lock_guard<std::mutex> lk(port_a.io_mutex);
        assert(port_a.read_state == XSERDPort::REQ_ACTIVE);
    }
    const uint8 a_note[3] = {0x90, 0x3c, 0x64};
    assert(write_all_master(master_a, a_note, 3) == 3);
    assert(wait_flag(port_a.read_done, 2000));
    assert(port_a.take_completed_read(res, dce));
    assert(res == noErr && dce == A_DCE_IN && ReadMacInt32(A_PB_IN + ioActCount) == 3);
    assert(memcmp(&guest_mem[A_BUF_IN], a_note, 3) == 0);

    // Port B must remain completely isolated: feed midi_b_rx at 320 us/byte MIDI pacing
    // and collect midi_b_tx from master_b verifying exact order. Because Unix read()
    // returns partial chunks as paced bytes arrive, drive Port B RX by re-priming for
    // remaining bytes until all 36 bytes arrive (matching Mac Serial Manager usage).
    std::atomic<bool> b_tx_ok{true};
    std::thread b_reader([&] {
        uint8 got[midi_len];
        size_t pos = 0;
        for (int tries = 0; tries < 2000 && pos < midi_len; tries++) {
            ssize_t n = ::read(master_b, got + pos, midi_len - pos);
            if (n > 0) pos += size_t(n);
            else usleep(1000);
        }
        if (pos != midi_len || memcmp(got, midi_b_tx, midi_len) != 0) b_tx_ok = false;
    });
    std::thread b_writer([&] {
        for (uint32 i = 0; i < midi_len; i++) {
            assert(write_all_master(master_b, &midi_b_rx[i], 1) == 1);
            usleep(320); // MIDI 31,250 bps byte interval
        }
    });
    uint32 b_rx_pos = 0;
    while (b_rx_pos < midi_len) {
        assert(wait_flag(port_b.read_done, 2000));
        assert(port_b.take_completed_read(res, dce));
        assert(res == noErr && dce == B_DCE_IN);
        uint32 got_n = ReadMacInt32(B_PB_IN + ioActCount);
        assert(got_n > 0 && b_rx_pos + got_n <= midi_len);
        b_rx_pos += got_n;
        if (b_rx_pos < midi_len) {
            setup_pb(B_PB_IN, B_BUF_IN + b_rx_pos, midi_len - b_rx_pos);
            assert(port_b.prime_in(B_PB_IN, B_DCE_IN) == 1);
        }
    }
    b_writer.join();
    b_reader.join();
    assert(b_tx_ok.load() && "Port B TX order or completeness corrupted");
    assert(wait_flag(port_b.write_done, 2000));
    assert(port_b.take_completed_write(res, dce));
    assert(res == noErr && dce == B_DCE_OUT && ReadMacInt32(B_PB_OUT + ioActCount) == midi_len);
    assert(memcmp(&guest_mem[B_BUF_IN], midi_b_rx, midi_len) == 0);

    // Drain Port A master output buffer before Phase 2.
    uint8 junk[4096];
    while (::read(master_a, junk, sizeof(junk)) > 0) {}

    // Phase 2: Blocked read cancel under stale queued bytes -> close -> reopen -> exact first byte.
    setup_pb(A_PB_IN, A_BUF_IN, 5);
    assert(port_a.prime_in(A_PB_IN, A_DCE_IN) == 1);
    assert(wait_busy(port_a, false, 1000));
    usleep(5000);
    assert(port_a.control(0, A_DCE_IN, 1) == noErr);
    assert(int16(ReadMacInt16(A_PB_IN + ioResult)) == abortErr);
    assert(ReadMacInt32(A_PB_IN + ioActCount) == 0);

    // Queue stale bytes into the PTY, then cancel .AIn so tcflush(TCIFLUSH) drops them.
    const uint8 stale[3] = {0xAA, 0xBB, 0xCC};
    assert(write_all_master(master_a, stale, 3) == 3);
    usleep(10000); // ensure bytes land in the PTY slave input queue
    assert(port_a.control(0, A_DCE_IN, 1) == noErr);

    // Immediate post-cancel read (before reopen) must NOT see stale 0xAA 0xBB 0xCC.
    const uint8 fresh_after_kill[3] = {0x91, 0x3C, 0x7F};
    setup_pb(A_PB_IN, A_BUF_IN, 3);
    assert(port_a.prime_in(A_PB_IN, A_DCE_IN) == 1);
    assert(wait_busy(port_a, false, 1000));
    assert(write_all_master(master_a, fresh_after_kill, 3) == 3);
    assert(wait_flag(port_a.read_done, 2000));
    assert(port_a.take_completed_read(res, dce));
    assert(res == noErr && dce == A_DCE_IN && ReadMacInt32(A_PB_IN + ioActCount) == 3);
    assert(guest_mem[A_BUF_IN] == 0x91 && "stale byte leaked past KillIO tcflush");
    assert(memcmp(&guest_mem[A_BUF_IN], fresh_after_kill, 3) == 0);

    // Close and reopen real XSERDPort::open() on the SAME PTY slave.
    assert(port_a.close() == noErr);
    assert(port_a.fd == -1);
    assert(port_a.open(MIDI_CFG) == noErr);

    // Send a distinctive 5-byte MIDI SysEx frame after reopen; exact first byte MUST be 0xF0.
    const uint8 sysex[5] = {0xF0, 0x7D, 0x20, 0x05, 0xF7};
    memset(&guest_mem[A_BUF_IN], 0xEE, 8);
    setup_pb(A_PB_IN, A_BUF_IN, 5);
    assert(port_a.prime_in(A_PB_IN, A_DCE_IN) == 1);
    assert(wait_busy(port_a, false, 1000));
    std::thread sysex_writer([&] {
        for (uint32 i = 0; i < 5; i++) {
            assert(write_all_master(master_a, &sysex[i], 1) == 1);
            usleep(320);
        }
    });
    uint32 a_pos = 0;
    while (a_pos < 5) {
        assert(wait_flag(port_a.read_done, 2000));
        assert(port_a.take_completed_read(res, dce));
        assert(res == noErr && dce == A_DCE_IN);
        uint32 got_n = ReadMacInt32(A_PB_IN + ioActCount);
        assert(got_n > 0 && a_pos + got_n <= 5);
        a_pos += got_n;
        if (a_pos < 5) {
            setup_pb(A_PB_IN, A_BUF_IN + a_pos, 5 - a_pos);
            assert(port_a.prime_in(A_PB_IN, A_DCE_IN) == 1);
        }
    }
    sysex_writer.join();
    assert(guest_mem[A_BUF_IN] == 0xF0 && "exact first byte after reopen mismatched");
    assert(memcmp(&guest_mem[A_BUF_IN], sysex, 5) == 0);

    assert(port_a.close() == noErr);
    assert(port_b.close() == noErr);
    ::close(master_a); ::close(slave_a);
    ::close(master_b); ::close(slave_b);
    puts("DUAL-PTY-MIDI-CANCEL PASS (synthetic PTYs at 320 us/byte; no hardware qualification)");
    return 0;
}
'''


class TestSerialPtyMidiCancel(unittest.TestCase):
    def _build_and_run(self, td: str, name: str, extracted: str, run_arg: str | None = None, timeout: int = 25) -> subprocess.CompletedProcess[str]:
        src = Path(td) / f"{name}.cpp"
        exe = Path(td) / name
        src.write_text(HARNESS_PREFIX + extracted + HARNESS_MAIN)
        cmd = ["c++", "-std=c++17", "-O1", "-pthread"]
        if sys.platform == "darwin":
            cmd += ["-I", str(SRC_DIR / "Unix")]
        cmd += [str(src), "-o", str(exe)]
        if sys.platform.startswith("linux"):
            cmd += ["-lutil"]
        build = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
        self.assertEqual(build.returncode, 0, f"{name} compile failed:\n{build.stderr}")
        run_cmd = [str(exe)] + ([run_arg] if run_arg else [])
        return subprocess.run(run_cmd, capture_output=True, text=True, timeout=timeout)

    def _assert_mutant_fails(
        self,
        td: str,
        name: str,
        mutated: str,
        expected_stderr_tokens: tuple[str, ...],
        run_arg: str | None = None,
        timeout: int = 25,
    ) -> None:
        try:
            res = self._build_and_run(td, name, mutated, run_arg=run_arg, timeout=timeout)
        except subprocess.TimeoutExpired as exc:
            stderr = exc.stderr.decode("utf-8", errors="replace") if isinstance(exc.stderr, bytes) else (exc.stderr or "")
            self.fail(f"{name} mutant timed out after {timeout}s instead of asserting cleanly:\n{stderr}")
        self.assertNotEqual(res.returncode, 0, f"{name} mutant unexpectedly exited 0")
        self.assertTrue(
            any(tok in res.stderr for tok in expected_stderr_tokens),
            f"{name} mutant failed without expected assertion token {expected_stderr_tokens!r}; stderr:\n{res.stderr}",
        )

    def test_two_ptys_midi_pacing_direction_cancel_isolation_and_reopen(self) -> None:
        text = SOURCE.read_text()
        extracted = "".join(extract_function(text, sig) for sig in SIGNATURES)

        with tempfile.TemporaryDirectory() as td:
            ok = self._build_and_run(td, "baseline", extracted)
            self.assertEqual(ok.returncode, 0, f"baseline failed:\n{ok.stdout}\n{ok.stderr}")
            self.assertIn("DUAL-PTY-MIDI-CANCEL PASS", ok.stdout)

            # Mutant 1: wrong direction in KillIO breaks .AIn / .AOut isolation.
            mut_dir = extracted.replace(
                "bool is_out = ((-(int16)ReadMacInt16(dce + dCtlRefNum) - 6) & 1) != 0;",
                "bool is_out = false;",
                1,
            )
            self.assertNotEqual(mut_dir, extracted)
            self._assert_mutant_fails(td, "mut_dir", mut_dir, ("A_PB_OUT + ioResult",))

            # Mutant 2: skipping tcflush(fd, TCIFLUSH) leaks stale bytes on the immediate
            # post-cancel read (before reopen, since open() uses TCSAFLUSH).
            mut_flush = extracted.replace("tcflush(fd, TCIFLUSH);", "(void)0;", 1)
            self.assertNotEqual(mut_flush, extracted)
            self._assert_mutant_fails(
                td,
                "mut_flush",
                mut_flush,
                ("stale byte leaked past KillIO tcflush", "wait_busy(port_a, false, 1000)"),
            )

            # Mutant 3: skipping quitting = false in open() breaks reopen after close().
            mut_quit = extracted.replace("\tquitting = false;\n", "\t// mutant: keep quitting=true\n", 1)
            self.assertNotEqual(mut_quit, extracted)
            self._assert_mutant_fails(
                td,
                "mut_quit",
                mut_quit,
                ("wait_busy(port_a, false, 1000)", "wait_flag(port_a.read_done"),
            )

            # Mutant 4: skipping drain_cancel_pipe(false) aborts post-cancel read.
            mut_drain = extracted.replace("drain_cancel_pipe(false);", "(void)0;", 1)
            self.assertNotEqual(mut_drain, extracted)
            self._assert_mutant_fails(
                td,
                "mut_drain",
                mut_drain,
                ("wait_busy(port_a, false, 1000)", "wait_flag(port_a.read_done", "res == noErr"),
            )

            # Mutant 5: cancelling Port A also signals Port B's input cancel pipe -> breaks port isolation.
            mut_cross = extracted.replace(
                "signal_cancel_pipe(true);",
                "signal_cancel_pipe(true); if (g_cross_port_target) g_cross_port_target->signal_cancel_pipe(false);",
                1,
            )
            self.assertNotEqual(mut_cross, extracted)
            self._assert_mutant_fails(
                td,
                "mut_cross",
                mut_cross,
                ("wait_flag(port_b.read_done", "Port B TX", "res == noErr"),
                run_arg="cross-port",
            )


if __name__ == "__main__":
    unittest.main()
