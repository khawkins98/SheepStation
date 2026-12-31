#!/usr/bin/env python3
"""Offline C++ unit test for multi-peer rpc_unix and bidirectional rpc_server (#3812)."""

import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
SHAVER_UNIX = ROOT / "SheepShaver/src/Unix"
SHARED_UNIX = SHAVER_UNIX
SHAVER_INCLUDE = ROOT / "SheepShaver/src/include"


STUB_HEADERS = {
    "sysdeps.h": r"""#ifndef TEST_SYSDEPS_H
#define TEST_SYSDEPS_H
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
typedef uint8_t uint8;
typedef int8_t int8;
typedef uint16_t uint16;
typedef int16_t int16;
typedef uint32_t uint32;
typedef int32_t int32;
typedef uint64_t uint64;
typedef int64_t int64;
#define SDL_VERSION_ATLEAST(X, Y, Z) 1
#endif
""",
    "debug.h": r"""#ifndef TEST_DEBUG_H
#define TEST_DEBUG_H
#define bug(...) do {} while (0)
#define D(x)
#endif
""",
    "main.h": r"""#pragma once
#include <cstdint>
inline void NSATIRepaintLedgerMarkAction(const char *, uint32_t) {}
""",
    "cpu_emulation.h": r"""#pragma once
#include <cstdint>
inline uint32_t RAMBase = 0;
inline uint32_t RAMSize = 0;
inline uint32_t ROMBase = 0;
inline uint32_t ROMEnd = 0;
inline uint32_t KernelDataAddr = 0;
enum { KERNEL_DATA_BASE = 0x68ffe000u, KERNEL_DATA2_BASE = 0x5fffe000u, KERNEL_AREA_SIZE = 0x2000u, ROM_AREA_SIZE = 0x400000u };
inline void idle_resume(void) {}
""",
    "audio.h": r"""#pragma once
#include <cstddef>
#include <cstdio>
#include <string>
inline bool g_test_main_mute = false;
inline bool g_test_host_rpc_quiet = false;
inline bool g_test_soundin_feature = true;
inline bool g_test_mic_enabled = false;
inline bool g_test_cam_enabled = false;
inline std::string g_test_mic_device;
inline std::string g_test_cam_device;
inline void audio_set_main_mute(bool v) { g_test_main_mute = v; }
inline void audio_set_host_rpc_quiet(bool v) { g_test_host_rpc_quiet = v; }
inline bool audio_get_host_rpc_quiet(void) { return g_test_host_rpc_quiet; }
inline bool SoundInFeatureEnabled(void) { return g_test_soundin_feature; }
inline bool audio_in_set_runtime_capture(bool mic_on, const char *mic_dev, bool cam_on, const char *cam_dev) {
    g_test_mic_enabled = mic_on;
    g_test_mic_device = mic_dev ? mic_dev : "";
    g_test_cam_enabled = cam_on;
    g_test_cam_device = cam_dev ? cam_dev : "";
    return true;
}
inline void audio_in_get_runtime_capture(bool *mic_on, bool *mic_active, char *mic_dev, size_t mic_cap,
                                         bool *cam_on, char *cam_dev, size_t cam_cap) {
    if (mic_on) *mic_on = g_test_mic_enabled;
    if (mic_active) *mic_active = g_test_mic_enabled;
    if (mic_dev && mic_cap) std::snprintf(mic_dev, mic_cap, "%s", g_test_mic_device.c_str());
    if (cam_on) *cam_on = g_test_cam_enabled;
    if (cam_dev && cam_cap) std::snprintf(cam_dev, cam_cap, "%s", g_test_cam_device.c_str());
}
""",
    "webcam.h": r"""#pragma once
#include <cstddef>
#include <cstdio>
inline bool g_test_webcam_enabled = false;
inline std::string g_test_webcam_device;
inline bool webcam_set_runtime_capture(bool cam_on, const char *cam_dev) {
    g_test_webcam_enabled = cam_on;
    g_test_webcam_device = cam_dev ? cam_dev : "";
    return true;
}
inline void webcam_get_runtime_capture(bool *cam_on, bool *cam_active, char *cam_dev, size_t cam_cap) {
    if (cam_on) *cam_on = g_test_webcam_enabled;
    if (cam_active) *cam_active = g_test_webcam_enabled;
    if (cam_dev && cam_cap) std::snprintf(cam_dev, cam_cap, "%s", g_test_webcam_device.c_str());
}
""",
    "video.h": r"""#pragma once
#include <cstddef>
#include <cstdint>
inline bool VideoDynamicModeEnabled(void) { return true; }
inline int VideoArmDiagnosticDMTransaction(void) { return 0; }
inline void VideoRequestDynamicMode(int, int) {}
inline void VideoDisplayResizeCommand(int, uint32_t, int, int, char *reply, size_t cap) {
    if (cap) reply[0] = '\0';
}
""",
    "adb.h": r"""#pragma once
#include <utility>
#include <vector>
inline std::vector<std::pair<int, int>> g_test_mouse_moved;
inline std::vector<std::pair<int, bool>> g_test_mouse_buttons;
inline std::vector<bool> g_test_mouse_rel_modes;
inline std::vector<std::pair<int, bool>> g_test_keys;
inline void HostMouseMoved(int x, int y) { g_test_mouse_moved.emplace_back(x, y); }
inline void HostMouseDown(int button) { g_test_mouse_buttons.emplace_back(button, true); }
inline void HostMouseUp(int button) { g_test_mouse_buttons.emplace_back(button, false); }
inline void HostMouseSetRelMode(bool rel) { g_test_mouse_rel_modes.push_back(rel); }
inline void ADBKeyDown(int code) { g_test_keys.emplace_back(code, true); }
inline void ADBKeyUp(int code) { g_test_keys.emplace_back(code, false); }
inline void ns_dr_input_trace_phase_arm(unsigned) {}
""",
    # This fixture tests peer/event transport, not guest ExtFS execution. Keep
    # the real method-59 handler/parser compiled, but fail if its host boundary
    # is unexpectedly invoked. test_extfs_save_trace covers that method itself.
    "extfs.h": r"""#pragma once
#include <cstddef>
#include <cstdint>
#include <cstdlib>
inline void ExtFSSaveTraceControl(int, uint32_t, const char *, char *, size_t) {
    std::abort();
}
struct ExtFSMountRootInfo {
    uint32_t cnid;
    char name[32];
    char path[1024];
    bool read_only;
    int32_t open_handles;
};
inline bool ss_extfs_is_mounted(void) { return false; }
inline size_t ss_extfs_get_snapshot(bool *m, bool *v, char *p, size_t c, ExtFSMountRootInfo *, size_t) {
    if (m) *m = false;
    if (v) *v = false;
    if (p && c > 0) p[0] = 0;
    return 0;
}
inline bool ss_extfs_add_root(const char *, const char *, bool, ExtFSMountRootInfo *, char *, size_t) {
    return false;
}
inline bool ss_extfs_remove_root(const char *, uint32_t *, char *, size_t) {
    return false;
}
""",
    "disk.h": r"""#pragma once
struct DiskVolumeState {
    char path[256];
    int drive;
    bool read_only;
    bool installed;
    bool host_window;
    unsigned num_blocks;
};
inline bool DiskDriverIsOpen(void) { return false; }
inline int DiskDrvrRefNum = 0;
inline unsigned long long DiskHostWindowRefusals(void) { return 0; }
inline int DiskVolumeCount(void) { return 0; }
inline bool DiskVolumeStateAt(int, DiskVolumeState *) { return false; }
""",
    "rom_patches.h": r"""#pragma once
#include <cstdint>
enum NsVolumeOutcome {
    NS_VOL_OK = 0, NS_VOL_ALREADY, NS_VOL_NOT_ATTACHED, NS_VOL_OPEN_FAILED,
    NS_VOL_BAD_PATH, NS_VOL_NOT_INSTALLED, NS_VOL_BUSY, NS_VOL_UNMOUNT_FAILED,
    NS_VOL_NO_DRIVE, NS_VOL_WINDOW_NOT_OPEN, NS_VOL_TIMEOUT, NS_VOL_QUEUE_FULL
};
struct NsVolumeResult {
    NsVolumeOutcome outcome = NS_VOL_NOT_INSTALLED;
    int drive = 0;
    int os_err = 0;
    bool was_mounted = false;
    unsigned num_blocks = 0;
    char volume_name[32] = "";
    unsigned elapsed_ms = 0;
    uint64_t request_id = 0;
    int mailbox_slot = 0;
    uint64_t enqueue_idle = 0;
    uint64_t dequeue_idle = 0;
    bool mailbox_completed = false;
    bool mailbox_cleaned = false;
    const char *loss_boundary = "none";
};
inline const char *NsVolumeOutcomeName(NsVolumeOutcome) { return "not-installed"; }
inline void NsVolumeRequestAttach(uint64_t, const char *, bool, unsigned, NsVolumeResult *r) { *r = NsVolumeResult{}; }
inline void NsVolumeRequestDetach(uint64_t, const char *, unsigned, NsVolumeResult *r) { *r = NsVolumeResult{}; }
inline void NsVolumeRequestWindowOpen(uint64_t, const char *, unsigned, NsVolumeResult *r) { *r = NsVolumeResult{}; }
inline void NsVolumeRequestWindowClose(uint64_t, const char *, unsigned, NsVolumeResult *r) { *r = NsVolumeResult{}; }
""",
    "timer.h": "#pragma once\n",
    "machine_profile.h": r"""#pragma once
enum MachineCapabilityProfile {
    MACHINE_CAPABILITY_FAITHFUL = 0,
    MACHINE_CAPABILITY_ENHANCED = 1,
};
inline bool MachineProfileIsNewWorld(void) { return true; }
inline bool MachineProfileIsNewClassic(void) { return false; }
inline MachineCapabilityProfile CurrentMachineCapability(void) { return MACHINE_CAPABILITY_FAITHFUL; }
inline const char *MachineCapabilityName(MachineCapabilityProfile cap) {
    return cap == MACHINE_CAPABILITY_ENHANCED ? "enhanced" : "faithful";
}
inline bool MachineGuestAgentArmed(void) { return false; }
inline const char *MachineGuestAgentNonce(void) { return ""; }
""",
    "pseudo_kernel.h": r"""#pragma once
inline bool PkGuestRangeMapped(uint32_t, uint32_t) { return false; }
""",
    "mmio_bus.h": "#pragma once\n",
    "host_mapping_probe.h": r"""#pragma once
inline bool ns_host_span_readable(uintptr_t, size_t) { return false; }
""",
    "paged_mmu.h": "#pragma once\nstruct paged_mmu_arch_state_t {};\n",
    "paged_mmu_live.h": "#pragma once\n",
    "my_sdl.h": "#pragma once\n#define SDL_VERSION_ATLEAST(X, Y, Z) 1\n",
    "console_frame.h": r"""#pragma once
#include <cstdint>
#include <vector>
typedef struct { uint64_t version, session, generation, sequence, width, height, stride, size; } ConsoleFrameHeader;
enum { CONSOLE_FRAME_VERSION = 1, CONSOLE_FRAME_MAX_DIMENSION = 4096, CONSOLE_FRAME_MAX_PIXELS = 4096 * 2160 };
struct ConsoleFrame { uint32_t width = 0, height = 0; uint64_t generation = 0, sequence = 0; std::vector<uint32_t> bgra; };
inline bool take_console_frame(uint32_t, ConsoleFrame &) { return false; }
inline bool console_frame_enabled() { return false; }
void expire_console_frame_channel();
""",
    "input_lockout.h": r"""#pragma once
inline bool g_test_input_lockout = false;
inline bool ns_input_lockout_enabled() { return g_test_input_lockout; }
inline void ns_input_lockout_set(bool v) { g_test_input_lockout = v; }
""",
    "ui_introspect.h": r"""#pragma once
#include <string>
inline void ns_ui_snapshot_set_wake_hook(bool (*)(void)) {}
inline std::string ns_ui_snapshot_rpc(const std::string &) { return "{}"; }
""",
    "guest_agent_bridge.h": r"""#pragma once
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>
typedef bool (*GuestAgentWakeCpuFn)(void *opaque);
inline std::mutex g_test_ga_mu;
inline std::condition_variable g_test_ga_cv;
inline std::atomic<bool> g_test_ga_block{false};
inline std::atomic<bool> g_test_ga_entered{false};
inline std::atomic<bool> g_test_ga_release{false};
inline void ns_guest_agent_configure(bool, const char *) {}
inline int g_test_ga_resets = 0, g_test_ga_quiesces = 0;
inline void ns_guest_agent_reset_guest_session(void) {
    ++g_test_ga_resets;
    {
        std::lock_guard<std::mutex> lk(g_test_ga_mu);
        g_test_ga_release.store(true);
    }
    g_test_ga_cv.notify_all();
}
inline void ns_guest_agent_prepare_snapshot_quiesce(void) { ++g_test_ga_quiesces; }
inline void ns_guest_agent_on_snapshot_restore(void) {}
// Transport tests use an empty request. Nonce validation lives in guest_agent_bridge_test.
inline std::string ns_guest_agent_rpc_busy(const std::string &) {
    return R"({"ok":false,"trust":"guest-cooperative","nonce":"","outcome":"agent-busy","os_err":0,"result":null,"detail":"guest agent worker pool busy"})";
}
inline std::string ns_guest_agent_rpc_request(
    const std::string &, GuestAgentWakeCpuFn = nullptr, void * = nullptr,
    int64_t (*)(void *) = nullptr, void * = nullptr) {
    if (g_test_ga_block.load()) {
        {
            std::lock_guard<std::mutex> lk(g_test_ga_mu);
            g_test_ga_entered.store(true);
        }
        g_test_ga_cv.notify_all();
        std::unique_lock<std::mutex> lk(g_test_ga_mu);
        g_test_ga_cv.wait(lk, [] { return g_test_ga_release.load(); });
    }
    return "{\"ok\":true,\"trust\":\"guest-cooperative\",\"nonce\":\"\",\"outcome\":\"ok\",\"os_err\":0,\"result\":null,\"detail\":\"ok\"}";
}
""",
    "guest_settings_bridge.h": r"""#pragma once
#include <cstdint>
#include <string>
enum {
    NS_GS_FLAG_HOST_AUDIO_MUTED = (1u << 12),
};
inline uint32_t g_test_guest_status_w0 = 0;
inline uint32_t g_test_guest_status_w1 = 0;
inline uint32_t g_test_guest_status_w2 = 0;
inline int g_test_guest_status_calls = 0;
inline std::string g_test_guest_name;
inline int g_test_guest_name_calls = 0;
inline uint32_t g_test_guest_live_flag_mask = 0;
inline uint32_t g_test_guest_live_flag_bits = 0;
inline void ns_guest_settings_set_snapshot(uint32_t w0, uint32_t w1, uint32_t w2) {
    g_test_guest_status_w0 = w0;
    g_test_guest_status_w1 = w1;
    g_test_guest_status_w2 = w2;
    ++g_test_guest_status_calls;
}
inline void ns_guest_settings_set_vm_name(const char *name) {
    g_test_guest_name = name ? name : "";
    ++g_test_guest_name_calls;
}
inline void ns_guest_settings_set_live_flag(uint32_t bit, int value) {
    g_test_guest_live_flag_mask |= bit;
    if (value)
        g_test_guest_live_flag_bits |= bit;
    else
        g_test_guest_live_flag_bits &= ~bit;
}
""",
}


TEST_DRIVER_CPP = r"""#include <arpa/inet.h>
#include <cassert>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include "../guest_agent_bridge.h"
#include "adb.h"
#include "audio.h"
#include "guest_settings_bridge.h"
#include "../SDL/input_lockout.h"
#include "rpc.h"
#include "rpc_server.h"

uint32_t ns_sheepmem_data_base = 0;
uint32_t ns_sheepmem_data_size = 0;
uint32_t frame_skip = 1;

static std::string g_last_managed_title;
static int g_frame_x = 100, g_frame_y = 200, g_frame_w = 800, g_frame_h = 600;
static int g_frame_dw = 1710, g_frame_dh = 1034;
static bool g_frame_pos_valid = true, g_frame_fs = false, g_seamless = false;
static bool g_last_set_pos = false;
static int g_last_fullscreen_want = -99;
static std::string g_last_chrome_json;
static std::string g_last_activation_token;
static int g_raise_calls = 0;
static bool g_test_mouse_grabbed = false;
static bool g_test_window_focused = false;
static int32_t g_test_yield_pid = 0;
static int g_test_yield_calls = 0;
static uint64_t g_test_present_frames = 42;

bool SDLVideoRequestMouseGrab(bool want) { g_test_mouse_grabbed = want; return true; }
bool SDLVideoIsMouseGrabbed(void) { return g_test_mouse_grabbed; }
bool SDLVideoIsWindowFocused(void) { return g_test_window_focused; }
bool SDLVideoYieldActivationToPid(int32_t target_pid) {
    g_test_yield_pid = target_pid;
    ++g_test_yield_calls;
    return true;
}
bool SDLVideoEnsureMouseUngrabbedSync(void) {
    if (!g_test_mouse_grabbed)
        return true;
    g_test_mouse_grabbed = false;
    HostMouseSetRelMode(false);
    return true;
}
bool SDLVideoGetPublishedHostExtent(int *, int *) { return false; }
void SDLVideoConvertHostPointToGuest(int *, int *) {}
void SDLVideoRecordAbsoluteMotionTrace(int, int) {}
uint64_t ns_sdl3_present_frame_count(void) { return g_test_present_frames; }
bool SDLVideoRequestWindowVisible(bool) { return true; }
bool SDLVideoSetManagedTitle(const char *title) {
    if (!title) return false;
    g_last_managed_title = title;
    return true;
}
bool SDLVideoGetWindowFrame(int *x, int *y, int *w, int *h, bool *pos_valid, bool *fs,
                              int *dw, int *dh) {
    *x = g_frame_x; *y = g_frame_y; *w = g_frame_w; *h = g_frame_h;
    *pos_valid = g_frame_pos_valid; *fs = g_frame_fs;
    if (dw) *dw = g_frame_dw;
    if (dh) *dh = g_frame_dh;
    return true;
}
bool SDLVideoSetWindowFrame(int x, int y, int w, int h, bool set_pos) {
    g_frame_x = x; g_frame_y = y; g_frame_w = w; g_frame_h = h;
    g_last_set_pos = set_pos;
    return true;
}
bool SDLVideoSetFullscreen(int want) {
    if (want < -1 || want > 1) return false;
    g_last_fullscreen_want = want;
    g_frame_fs = (want == -1) ? !g_frame_fs : (want != 0);
    return true;
}
bool SDLVideoSetSeamless(int want) {
    if (want < -1 || want > 1) return false;
    g_seamless = (want == -1) ? !g_seamless : (want != 0);
    return true;
}
bool SDLVideoGetSeamless(void) {
    return g_seamless;
}
bool SDLVideoSyncChrome(const char *json) {
    g_last_chrome_json = json ? json : "";
    return true;
}
bool SDLVideoRaiseWindow(const char *activation_token) {
    g_last_activation_token = activation_token ? activation_token : "";
    ++g_raise_calls;
    return true;
}

int ns_runtime_optical_insert(const char *, char *status, size_t sz) {
    snprintf(status, sz, "{\"ok\":false}");
    return -1;
}
int ns_runtime_optical_eject(char *status, size_t sz) {
    snprintf(status, sz, "{\"ok\":false}");
    return -1;
}
void ns_console_get_stats_snapshot(NSConsoleStatsSnapshot *out) {
    memset(out, 0, sizeof(*out));
}
void ns_ati_hostdata_rpc_snapshot(NSAtiHostdataRpcSnapshot *out) {
    memset(out, 0, sizeof(*out));
}
uint32_t ns_rpc_guest_lowmem_aperture_size(void) { return 0; }
bool ns_rpc_wave1_dr_alias_mapped(void) { return false; }

extern "C" {
bool ns_cpu_pace_set_percent(int) { return true; }
void ns_dump_registers_json(char *buf, int sz) { snprintf(buf, (size_t)sz, "{}"); }
int ns_runtime_pc_publish(uint32_t, uint32_t) { return 0; }
void ns_cpu_state_snapshot_json(char *buf, int sz) { snprintf(buf, (size_t)sz, "{}"); }
unsigned ns_m18_cpu_execute_depth(void) { return 0; }
int ns_request_jit_profile_phase(int, uint64_t *) { return 0; }
int ns_request_jit_sfx_capsule(int, uint64_t *) { return 0; }
void jit_profile_get_json(char *buf, int sz, int) { snprintf(buf, (size_t)sz, "{}"); }
void jit_fallback_get_json(char *buf, int sz, int) { snprintf(buf, (size_t)sz, "{}"); }
void jit_profile_time_get_json(char *buf, int sz, int) { snprintf(buf, (size_t)sz, "{}"); }
void jit_profile_opcode_mix_json(char *buf, int sz) { snprintf(buf, (size_t)sz, "{}"); }
void jit_profile_heatmap_json(char *buf, int sz) { snprintf(buf, (size_t)sz, "{}"); }
}

namespace {

enum {
    WIRE_START = -3000,
    WIRE_END = -3001,
    WIRE_ACK = -3002,
    WIRE_REPLY = -3003,
    WIRE_FAILURE = -3004,
};

static int connect_uds(const char *path) {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    assert(fd >= 0);
    struct sockaddr_un addr = {};
    addr.sun_family = AF_UNIX;
    assert(strlen(path) < sizeof(addr.sun_path));
    strcpy(addr.sun_path, path);
    socklen_t addr_len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + strlen(path) + 1);
    assert(connect(fd, (struct sockaddr *)&addr, addr_len) == 0);
    return fd;
}

static void send_i32(int fd, int32_t v) {
    uint32_t net = htonl((uint32_t)v);
    const uint8_t *p = (const uint8_t *)&net;
    size_t sent = 0;
#ifdef MSG_NOSIGNAL
    const int flags = MSG_NOSIGNAL;
#else
    const int flags = 0;
#endif
    while (sent < sizeof(net)) {
        ssize_t n = send(fd, p + sent, sizeof(net) - sent, flags);
        assert(n > 0);
        sent += (size_t)n;
    }
}

static int32_t recv_i32(int fd) {
    uint32_t net = 0;
    uint8_t *p = (uint8_t *)&net;
    size_t got = 0;
    while (got < sizeof(net)) {
        ssize_t n = recv(fd, p + got, sizeof(net) - got, 0);
        assert(n > 0);
        got += (size_t)n;
    }
    return (int32_t)ntohl(net);
}

static std::string recv_string_reply(int fd) {
    assert(recv_i32(fd) == WIRE_REPLY);
    assert(recv_i32(fd) == RPC_TYPE_STRING);
    int32_t len = recv_i32(fd);
    assert(len >= 0);
    std::string out((size_t)len, '\0');
    size_t got = 0;
    while (got < (size_t)len) {
        ssize_t n = recv(fd, &out[got], (size_t)len - got, 0);
        assert(n > 0);
        got += (size_t)n;
    }
    assert(recv_i32(fd) == WIRE_END);
    assert(recv_i32(fd) == WIRE_ACK);
    return out;
}

static void test_rpc_unix_multipeer_primitives() {
    char ident[64];
    snprintf(ident, sizeof(ident), "test-rpc-mp-%d", (int)getpid());
    rpc_connection_t *srv = rpc_init_server(ident);
    assert(srv != nullptr);
    assert(rpc_server_fd(srv) >= 0);
    assert(rpc_connection_fd(srv) == -1);
    assert(rpc_accept_peer_nb(srv) == nullptr);

    rpc_connection_t *c1 = rpc_init_client(ident);
    rpc_connection_t *c2 = rpc_init_client(ident);
    assert(c1 != nullptr && c2 != nullptr);

    rpc_connection_t *p1 = rpc_accept_peer_nb(srv);
    rpc_connection_t *p2 = rpc_accept_peer_nb(srv);
    assert(p1 != nullptr && p2 != nullptr);
    assert(rpc_connection_fd(p1) >= 0 && rpc_connection_fd(p2) >= 0);
    assert(rpc_server_fd(p1) == -1);
    assert(rpc_peer_is_same_uid(p1) == 1);
    assert(rpc_peer_is_local_process(p1, (int)getpid()) == 1);
    assert(rpc_peer_is_local_process(p1, (int)getpid() + 1) == 0);
    assert(rpc_peer_is_same_uid(p2) == 1);

    assert(rpc_close_peer(p1) == RPC_ERROR_NO_ERROR);
    assert(rpc_close_peer(p2) == RPC_ERROR_NO_ERROR);
    // Listener must still accept after closing accepted peers.
    rpc_connection_t *c3 = rpc_init_client(ident);
    assert(c3 != nullptr);
    rpc_connection_t *p3 = rpc_accept_peer_nb(srv);
    assert(p3 != nullptr);
    assert(rpc_close_peer(p3) == RPC_ERROR_NO_ERROR);

    rpc_exit(c1);
    rpc_exit(c2);
    rpc_exit(c3);
    rpc_exit(srv);
}

static void send_str_arg(int fd, const char *s) {
    send_i32(fd, RPC_TYPE_STRING);
    int32_t len = (int32_t)strlen(s);
    send_i32(fd, len);
    const uint8_t *p = (const uint8_t *)s;
    size_t sent = 0;
#ifdef MSG_NOSIGNAL
    const int flags = MSG_NOSIGNAL;
#else
    const int flags = 0;
#endif
    while (sent < (size_t)len) {
        ssize_t n = send(fd, p + sent, (size_t)len - sent, flags);
        assert(n > 0);
        sent += (size_t)n;
    }
}

static void test_rpc_server_concurrent_peers_and_events(const char *disc_path) {
    setenv("NS_RPC_DISCOVERY_FILE", disc_path, 1);
    ns_rpc_init_server();
    assert(ns_rpc_server != nullptr);

    FILE *f = fopen(disc_path, "r");
    assert(f != nullptr);
    char sock_path[256] = {};
    assert(fgets(sock_path, sizeof(sock_path), f) != nullptr);
    fclose(f);
    sock_path[strcspn(sock_path, "\r\n")] = '\0';

    struct stat st = {};
    assert(stat(sock_path, &st) == 0);
    assert(S_ISSOCK(st.st_mode));
    assert((st.st_mode & 077) == 0);

    int ctrl_fd = connect_uds(sock_path);
    int ev_fd = connect_uds(sock_path);

    // Subscribe on Peer B (EventSubscriber).
    send_i32(ev_fd, WIRE_START);
    send_i32(ev_fd, RPC_METHOD_SUBSCRIBE_EVENTS);
    send_i32(ev_fd, WIRE_END);
    assert(recv_i32(ev_fd) == WIRE_ACK);

    // Control call on Peer A while Peer B is open.
    send_i32(ctrl_fd, WIRE_START);
    send_i32(ctrl_fd, RPC_METHOD_GET_STATS);
    send_i32(ctrl_fd, WIRE_END);
    std::string stats1 = recv_string_reply(ctrl_fd);
    assert(stats1.find("no-jit") != std::string::npos);
    assert(stats1.find("present_frames=42") != std::string::npos);
    assert(stats1.find("ready=false") != std::string::npos);
    assert(stats1.find("cpu_pct=") != std::string::npos);

    // Emit all 6 events (including guest_ready) and verify exact JSON payloads & monotonic seq 1..6.
    ns_rpc_emit_close_requested();
    ns_rpc_emit_resize_requested(1280, 800);
    const char *paths[] = {"/tmp/a\"b.dsk", "/tmp/c.iso"};
    ns_rpc_emit_files_dropped(paths, 2);
    ns_rpc_emit_focus_changed(true);
    ns_rpc_emit_menu_action("toggle_fullscreen");
    ns_rpc_emit_guest_ready(2400);

    assert(recv_string_reply(ev_fd) == "{\"event\":\"close_requested\",\"seq\":1}");
    assert(recv_string_reply(ev_fd) ==
           "{\"event\":\"resize_requested\",\"seq\":2,\"width\":1280,\"height\":800}");
    assert(recv_string_reply(ev_fd) ==
           "{\"event\":\"files_dropped\",\"seq\":3,\"paths\":[\"/tmp/a\\\"b.dsk\",\"/tmp/c.iso\"]}");
    assert(recv_string_reply(ev_fd) == "{\"event\":\"focus_changed\",\"seq\":4,\"focused\":true}");
    assert(recv_string_reply(ev_fd) ==
           "{\"event\":\"menu_action\",\"seq\":5,\"action\":\"toggle_fullscreen\"}");
    assert(recv_string_reply(ev_fd) ==
           "{\"event\":\"guest_ready\",\"seq\":6,\"ticks\":2400}");

    // Subscriber stream must refuse further method dispatch cleanly (closes subscriber).
    const uint32_t bad_req[3] = {
        htonl((uint32_t)WIRE_START),
        htonl((uint32_t)RPC_METHOD_GET_STATS),
        htonl((uint32_t)WIRE_END),
    };
#ifdef MSG_NOSIGNAL
    const int bad_flags = MSG_NOSIGNAL;
#else
    const int bad_flags = 0;
#endif
    const ssize_t bad_sent = send(ev_fd, bad_req, sizeof(bad_req), bad_flags);
    assert(bad_sent > 0);
    char eof_buf[8];
    const ssize_t eof_n = recv(ev_fd, eof_buf, sizeof(eof_buf), 0);
    // Closing a Unix stream with unread client bytes yields EOF (0) on BSD/macOS
    // and ECONNRESET (-1) on Linux; either proves the server closed the stream
    // without sending a reply.
    assert(eof_n == 0 || (eof_n < 0 && errno == ECONNRESET));

    // Control peer still works after subscriber was closed.
    send_i32(ctrl_fd, WIRE_START);
    send_i32(ctrl_fd, RPC_METHOD_GET_STATS);
    send_i32(ctrl_fd, WIRE_END);
    std::string stats2 = recv_string_reply(ctrl_fd);
    assert(stats2.find("no-jit") != std::string::npos);
    assert(stats2.find("ready=true") != std::string::npos);

    // Resetting ready (e.g., on guest Restart) flips stats ready=false again.
    ns_rpc_set_guest_ready(false);
    send_i32(ctrl_fd, WIRE_START);
    send_i32(ctrl_fd, RPC_METHOD_GET_STATS);
    send_i32(ctrl_fd, WIRE_END);
    std::string stats3 = recv_string_reply(ctrl_fd);
    assert(stats3.find("ready=false") != std::string::npos);

    // #3814 Track 2A RPC methods: SET_WINDOW_TITLE, HOST_AUDIO_QUIET,
    // GET_WINDOW_FRAME, SET_WINDOW_FRAME, SET_FULLSCREEN.
    send_i32(ctrl_fd, WIRE_START);
    send_i32(ctrl_fd, RPC_METHOD_SET_WINDOW_TITLE);
    send_str_arg(ctrl_fd, "Mac OS 9.2.2 — Finder");
    send_i32(ctrl_fd, WIRE_END);
    assert(recv_i32(ctrl_fd) == WIRE_ACK);
    assert(g_last_managed_title == "Mac OS 9.2.2 — Finder");

    send_i32(ctrl_fd, WIRE_START);
    send_i32(ctrl_fd, RPC_METHOD_HOST_AUDIO_QUIET);
    send_i32(ctrl_fd, RPC_TYPE_INT32);
    send_i32(ctrl_fd, 1);
    send_i32(ctrl_fd, WIRE_END);
    assert(recv_i32(ctrl_fd) == WIRE_ACK);
    assert(audio_get_host_rpc_quiet() == true);

    send_i32(ctrl_fd, WIRE_START);
    send_i32(ctrl_fd, RPC_METHOD_HOST_AUDIO_QUIET);
    send_i32(ctrl_fd, RPC_TYPE_INT32);
    send_i32(ctrl_fd, 0);
    send_i32(ctrl_fd, WIRE_END);
    assert(recv_i32(ctrl_fd) == WIRE_ACK);
    assert(audio_get_host_rpc_quiet() == false);

    send_i32(ctrl_fd, WIRE_START);
    send_i32(ctrl_fd, RPC_METHOD_SET_WINDOW_FRAME);
    for (int32_t arg : {120, 240, 1024, 768, 1}) {
        send_i32(ctrl_fd, RPC_TYPE_INT32);
        send_i32(ctrl_fd, arg);
    }
    send_i32(ctrl_fd, WIRE_END);
    assert(recv_i32(ctrl_fd) == WIRE_ACK);
    assert(g_frame_x == 120 && g_frame_y == 240 && g_frame_w == 1024 && g_frame_h == 768 && g_last_set_pos);

    send_i32(ctrl_fd, WIRE_START);
    send_i32(ctrl_fd, RPC_METHOD_SET_FULLSCREEN);
    send_i32(ctrl_fd, RPC_TYPE_INT32);
    send_i32(ctrl_fd, 1);
    send_i32(ctrl_fd, WIRE_END);
    assert(recv_i32(ctrl_fd) == WIRE_ACK);
    assert(g_last_fullscreen_want == 1 && g_frame_fs == true);

    send_i32(ctrl_fd, WIRE_START);
    send_i32(ctrl_fd, RPC_METHOD_GET_WINDOW_FRAME);
    send_i32(ctrl_fd, WIRE_END);
    assert(recv_string_reply(ctrl_fd) ==
           "{\"x\":120,\"y\":240,\"width\":1024,\"height\":768,\"position_valid\":true,\"fullscreen\":true,\"display_width\":1710,\"display_height\":1034}");

    // #3814 Track 2B RPC methods: SYNC_CHROME (54) and RAISE_WINDOW (55).
    send_i32(ctrl_fd, WIRE_START);
    send_i32(ctrl_fd, RPC_METHOD_SYNC_CHROME);
    send_str_arg(ctrl_fd, "{\"resolution_locked\":true,\"mac_name\":\"Mac OS 9\"}");
    send_i32(ctrl_fd, WIRE_END);
    assert(recv_i32(ctrl_fd) == WIRE_ACK);
    assert(g_last_chrome_json == "{\"resolution_locked\":true,\"mac_name\":\"Mac OS 9\"}");

    send_i32(ctrl_fd, WIRE_START);
    send_i32(ctrl_fd, RPC_METHOD_RAISE_WINDOW);
    send_str_arg(ctrl_fd, "xdg-token-123");
    send_i32(ctrl_fd, WIRE_END);
    assert(recv_i32(ctrl_fd) == WIRE_ACK);
    assert(g_last_activation_token == "xdg-token-123");
    assert(g_raise_calls == 1);

    send_i32(ctrl_fd, WIRE_START);
    send_i32(ctrl_fd, RPC_METHOD_RAISE_WINDOW);
    send_i32(ctrl_fd, WIRE_END);
    assert(recv_i32(ctrl_fd) == WIRE_ACK);
    assert(g_last_activation_token.empty());
    assert(g_raise_calls == 2);

    // Input RPCs (56-58): happy path, relative-mode exit, bounds rejection, and peer-PID auth.
    g_test_mouse_moved.clear();
    g_test_mouse_buttons.clear();
    g_test_mouse_rel_modes.clear();
    g_test_keys.clear();

    char pid_buf[32];
    snprintf(pid_buf, sizeof(pid_buf), "%d", (int)getpid());
    setenv("NS_CONSOLE_OWNER_PID", pid_buf, 1);

    // Enable relative mode first; RPC_METHOD_INPUT_POINTER must exit relative mode before moving.
    send_i32(ctrl_fd, WIRE_START);
    send_i32(ctrl_fd, RPC_METHOD_MOUSE_REL_MODE);
    send_i32(ctrl_fd, RPC_TYPE_INT32);
    send_i32(ctrl_fd, 1);
    send_i32(ctrl_fd, WIRE_END);
    assert(recv_i32(ctrl_fd) == WIRE_ACK);

    send_i32(ctrl_fd, WIRE_START);
    send_i32(ctrl_fd, RPC_METHOD_INPUT_POINTER);
    send_i32(ctrl_fd, RPC_TYPE_INT32);
    send_i32(ctrl_fd, 320);
    send_i32(ctrl_fd, RPC_TYPE_INT32);
    send_i32(ctrl_fd, 240);
    send_i32(ctrl_fd, WIRE_END);
    assert(recv_i32(ctrl_fd) == WIRE_ACK);
    assert((g_test_mouse_rel_modes == std::vector<bool>{true, false}));
    assert((g_test_mouse_moved == std::vector<std::pair<int, int>>{{320, 240}}));

    // Subsequent INPUT_POINTER in absolute mode must NOT re-emit HostMouseSetRelMode(false).
    send_i32(ctrl_fd, WIRE_START);
    send_i32(ctrl_fd, RPC_METHOD_INPUT_POINTER);
    send_i32(ctrl_fd, RPC_TYPE_INT32);
    send_i32(ctrl_fd, 4096);
    send_i32(ctrl_fd, RPC_TYPE_INT32);
    send_i32(ctrl_fd, 0);
    send_i32(ctrl_fd, WIRE_END);
    assert(recv_i32(ctrl_fd) == WIRE_ACK);
    assert((g_test_mouse_rel_modes == std::vector<bool>{true, false}));
    assert((g_test_mouse_moved.back() == std::pair<int, int>{4096, 0}));

    // Grabbed window + INPUT_POINTER must ungrab synchronously and call HostMouseSetRelMode(false)
    // once before HostMouseMoved (never twice).
    g_test_mouse_grabbed = true;
    send_i32(ctrl_fd, WIRE_START);
    send_i32(ctrl_fd, RPC_METHOD_INPUT_POINTER);
    send_i32(ctrl_fd, RPC_TYPE_INT32);
    send_i32(ctrl_fd, 128);
    send_i32(ctrl_fd, RPC_TYPE_INT32);
    send_i32(ctrl_fd, 96);
    send_i32(ctrl_fd, WIRE_END);
    assert(recv_i32(ctrl_fd) == WIRE_ACK);
    assert(g_test_mouse_grabbed == false);
    assert((g_test_mouse_rel_modes == std::vector<bool>{true, false, false}));
    assert((g_test_mouse_moved.back() == std::pair<int, int>{128, 96}));

    // Lockout enabled must still allow authenticated console-owner RPC input.
    g_test_input_lockout = true;
    send_i32(ctrl_fd, WIRE_START);
    send_i32(ctrl_fd, RPC_METHOD_INPUT_BUTTON);
    send_i32(ctrl_fd, RPC_TYPE_INT32);
    send_i32(ctrl_fd, 0);
    send_i32(ctrl_fd, RPC_TYPE_INT32);
    send_i32(ctrl_fd, 1);
    send_i32(ctrl_fd, WIRE_END);
    assert(recv_i32(ctrl_fd) == WIRE_ACK);

    send_i32(ctrl_fd, WIRE_START);
    send_i32(ctrl_fd, RPC_METHOD_INPUT_BUTTON);
    send_i32(ctrl_fd, RPC_TYPE_INT32);
    send_i32(ctrl_fd, 2);
    send_i32(ctrl_fd, RPC_TYPE_INT32);
    send_i32(ctrl_fd, 0);
    send_i32(ctrl_fd, WIRE_END);
    assert(recv_i32(ctrl_fd) == WIRE_ACK);
    assert((g_test_mouse_buttons == std::vector<std::pair<int, bool>>{{0, true}, {2, false}}));

    send_i32(ctrl_fd, WIRE_START);
    send_i32(ctrl_fd, RPC_METHOD_INPUT_KEY);
    send_i32(ctrl_fd, RPC_TYPE_INT32);
    send_i32(ctrl_fd, 0x37);
    send_i32(ctrl_fd, RPC_TYPE_INT32);
    send_i32(ctrl_fd, 1);
    send_i32(ctrl_fd, WIRE_END);
    assert(recv_i32(ctrl_fd) == WIRE_ACK);

    send_i32(ctrl_fd, WIRE_START);
    send_i32(ctrl_fd, RPC_METHOD_INPUT_KEY);
    send_i32(ctrl_fd, RPC_TYPE_INT32);
    send_i32(ctrl_fd, 0x7f);
    send_i32(ctrl_fd, RPC_TYPE_INT32);
    send_i32(ctrl_fd, 0);
    send_i32(ctrl_fd, WIRE_END);
    assert(recv_i32(ctrl_fd) == WIRE_ACK);
    assert((g_test_keys == std::vector<std::pair<int, bool>>{{0x37, true}, {0x7f, false}}));
    g_test_input_lockout = false;

    // Out-of-bounds rejections (each closes the rejected peer after WIRE_FAILURE).
    const size_t moved_count = g_test_mouse_moved.size();
    const size_t btn_count = g_test_mouse_buttons.size();
    const size_t key_count = g_test_keys.size();
    struct BadCall { int method; int32_t a; int32_t b; };
    for (const BadCall &bad : std::vector<BadCall>{
            {RPC_METHOD_INPUT_POINTER, -1, 10},
            {RPC_METHOD_INPUT_POINTER, 9999, 10},
            {RPC_METHOD_INPUT_POINTER, 10, 4097},
            {RPC_METHOD_INPUT_BUTTON, -1, 1},
            {RPC_METHOD_INPUT_BUTTON, 3, 1},
            {RPC_METHOD_INPUT_BUTTON, 0, 2},
            {RPC_METHOD_INPUT_KEY, -1, 1},
            {RPC_METHOD_INPUT_KEY, 0x80, 1},
            {RPC_METHOD_INPUT_KEY, 0x00, 2},
        }) {
        int bad_fd = connect_uds(sock_path);
        // Argument validation can reject immediately after bad.b, before the
        // dispatcher consumes END. Queue the whole frame together so that the
        // expected peer close cannot race a separate send_i32(WIRE_END).
        uint32_t frame[7] = {
            htonl((uint32_t)WIRE_START),
            htonl((uint32_t)bad.method),
            htonl((uint32_t)RPC_TYPE_INT32),
            htonl((uint32_t)bad.a),
            htonl((uint32_t)RPC_TYPE_INT32),
            htonl((uint32_t)bad.b),
            htonl((uint32_t)WIRE_END),
        };
#ifdef MSG_NOSIGNAL
        const int send_flags = MSG_NOSIGNAL;
#else
        const int send_flags = 0;
#endif
        ssize_t sent = send(bad_fd, frame, sizeof(frame), send_flags);
        assert(sent == (ssize_t)sizeof(frame));
        assert(recv_i32(bad_fd) == WIRE_FAILURE);
        int eof_probe = 0;
        ssize_t n = recv(bad_fd, &eof_probe, sizeof(eof_probe), 0);
        assert(n == 0 || (n < 0 && (errno == ECONNRESET || errno == EPIPE)));
        close(bad_fd);
    }

    // NS_CONSOLE_OWNER_PID mismatch must fail closed with WIRE_FAILURE (RPC_ERROR_GENERIC)
    // and close the unauthorized peer so unread arguments cannot desync a reused stream.
    snprintf(pid_buf, sizeof(pid_buf), "%d", (int)getpid() + 1);
    setenv("NS_CONSOLE_OWNER_PID", pid_buf, 1);
    for (int method : {RPC_METHOD_INPUT_POINTER, RPC_METHOD_INPUT_BUTTON, RPC_METHOD_INPUT_KEY}) {
        int unauth_fd = connect_uds(sock_path);
        // Send the full 7-word request in one syscall so an immediate Linux
        // peer-rejection close after reading the method word cannot EPIPE a
        // later per-word send_i32() call.
        uint32_t frame[7] = {
            htonl((uint32_t)WIRE_START),
            htonl((uint32_t)method),
            htonl((uint32_t)RPC_TYPE_INT32),
            htonl(0u),
            htonl((uint32_t)RPC_TYPE_INT32),
            htonl(1u),
            htonl((uint32_t)WIRE_END),
        };
#ifdef MSG_NOSIGNAL
        const int send_flags = MSG_NOSIGNAL;
#else
        const int send_flags = 0;
#endif
        ssize_t sent = send(unauth_fd, frame, sizeof(frame), send_flags);
        assert(sent > 0 || errno == EPIPE || errno == ECONNRESET);
        assert(recv_i32(unauth_fd) == WIRE_FAILURE);
        int eof_probe = 0;
        ssize_t n = recv(unauth_fd, &eof_probe, sizeof(eof_probe), 0);
        assert(n == 0 || (n < 0 && (errno == ECONNRESET || errno == EPIPE)));
        close(unauth_fd);
    }

    // Central per-dispatch authorization must also fail closed on previously
    // unguarded RPC handlers when NS_CONSOLE_OWNER_PID mismatches the peer PID.
    auto append_i32 = [](std::vector<uint8_t> &buf, int32_t v) {
        const uint32_t net = htonl((uint32_t)v);
        const uint8_t *p = (const uint8_t *)&net;
        buf.insert(buf.end(), p, p + sizeof(net));
    };
    auto append_str = [&](std::vector<uint8_t> &buf, const char *s) {
        append_i32(buf, RPC_TYPE_STRING);
        const int32_t len = (int32_t)strlen(s);
        append_i32(buf, len);
        buf.insert(buf.end(), (const uint8_t *)s, (const uint8_t *)s + len);
    };
    auto expect_unauth_rejected = [&](const std::vector<uint8_t> &frame) {
        int unauth_fd = connect_uds(sock_path);
#ifdef MSG_NOSIGNAL
        const int send_flags = MSG_NOSIGNAL;
#else
        const int send_flags = 0;
#endif
        ssize_t sent = send(unauth_fd, frame.data(), frame.size(), send_flags);
        assert(sent == (ssize_t)frame.size());
        assert(recv_i32(unauth_fd) == WIRE_FAILURE);
        int eof_probe = 0;
        ssize_t n = recv(unauth_fd, &eof_probe, sizeof(eof_probe), 0);
        assert(n == 0 || (n < 0 && (errno == ECONNRESET || errno == EPIPE)));
        close(unauth_fd);
    };

    {
        std::vector<uint8_t> frame;
        append_i32(frame, WIRE_START);
        append_i32(frame, RPC_METHOD_READ_MEMORY);
        append_i32(frame, RPC_TYPE_UINT32);
        append_i32(frame, 0);
        append_i32(frame, RPC_TYPE_UINT32);
        append_i32(frame, 4);
        append_i32(frame, WIRE_END);
        expect_unauth_rejected(frame);
    }
    {
        std::vector<uint8_t> frame;
        append_i32(frame, WIRE_START);
        append_i32(frame, RPC_METHOD_SAVE_SNAPSHOT);
        append_str(frame, "/tmp/unauth-snap");
        append_i32(frame, RPC_TYPE_INT32);
        append_i32(frame, 0);
        append_i32(frame, WIRE_END);
        expect_unauth_rejected(frame);
    }
    {
        std::vector<uint8_t> frame;
        append_i32(frame, WIRE_START);
        append_i32(frame, RPC_METHOD_VOLUME_ATTACH);
        append_str(frame, "/tmp/unauth.dsk");
        append_i32(frame, RPC_TYPE_INT32);
        append_i32(frame, 1);
        append_i32(frame, RPC_TYPE_INT32);
        append_i32(frame, 1);
        append_i32(frame, WIRE_END);
        expect_unauth_rejected(frame);
    }
    {
        std::vector<uint8_t> frame;
        append_i32(frame, WIRE_START);
        append_i32(frame, RPC_METHOD_MOUSE_MOTION_REL);
        append_i32(frame, RPC_TYPE_INT32);
        append_i32(frame, 5);
        append_i32(frame, RPC_TYPE_INT32);
        append_i32(frame, -3);
        append_i32(frame, WIRE_END);
        expect_unauth_rejected(frame);
    }
    {
        std::vector<uint8_t> frame;
        append_i32(frame, WIRE_START);
        append_i32(frame, RPC_METHOD_AUDIO_MUTE);
        append_i32(frame, RPC_TYPE_INT32);
        append_i32(frame, 1);
        append_i32(frame, WIRE_END);
        expect_unauth_rejected(frame);
    }
    {
        std::vector<uint8_t> frame;
        append_i32(frame, WIRE_START);
        append_i32(frame, RPC_METHOD_GET_STATS);
        append_i32(frame, WIRE_END);
        expect_unauth_rejected(frame);
    }
    assert(g_test_main_mute == false);
    unsetenv("NS_CONSOLE_OWNER_PID");
    assert(g_test_mouse_moved.size() == moved_count);
    assert(g_test_mouse_buttons.size() == btn_count);
    assert(g_test_keys.size() == key_count);

    // Authorized control peer continues serving cleanly after unauthorized rejections.
    send_i32(ctrl_fd, WIRE_START);
    send_i32(ctrl_fd, RPC_METHOD_INPUT_KEY);
    send_i32(ctrl_fd, RPC_TYPE_INT32);
    send_i32(ctrl_fd, 0x24);
    send_i32(ctrl_fd, RPC_TYPE_INT32);
    send_i32(ctrl_fd, 1);
    send_i32(ctrl_fd, WIRE_END);
    assert(recv_i32(ctrl_fd) == WIRE_ACK);
    assert((g_test_keys.back() == std::pair<int, bool>{0x24, true}));

    // Guest settings RPCs (methods 60, 61, 62) and guest_settings_action event stream.
    send_i32(ctrl_fd, WIRE_START);
    send_i32(ctrl_fd, RPC_METHOD_SYNC_GUEST_STATUS);
    send_i32(ctrl_fd, RPC_TYPE_INT32);
    send_i32(ctrl_fd, 0x12345678);
    send_i32(ctrl_fd, RPC_TYPE_INT32);
    send_i32(ctrl_fd, 0x00abcdef);
    send_i32(ctrl_fd, RPC_TYPE_INT32);
    send_i32(ctrl_fd, 0x0000000f);
    send_i32(ctrl_fd, WIRE_END);
    assert(recv_i32(ctrl_fd) == WIRE_ACK);
    assert(g_test_guest_status_calls == 1);
    assert(g_test_guest_status_w0 == 0x12345678u);
    assert(g_test_guest_status_w1 == 0x00abcdefu);
    assert(g_test_guest_status_w2 == 0x0000000fu);

    send_i32(ctrl_fd, WIRE_START);
    send_i32(ctrl_fd, RPC_METHOD_SYNC_GUEST_NAME);
    send_str_arg(ctrl_fd, "Mac OS 9.2.2 Studio");
    send_i32(ctrl_fd, WIRE_END);
    assert(recv_i32(ctrl_fd) == WIRE_ACK);
    assert(g_test_guest_name_calls == 1);
    assert(g_test_guest_name == "Mac OS 9.2.2 Studio");

    send_i32(ctrl_fd, WIRE_START);
    send_i32(ctrl_fd, RPC_METHOD_YIELD_ACTIVATION);
    send_i32(ctrl_fd, RPC_TYPE_INT32);
    send_i32(ctrl_fd, (int32_t)getpid());
    send_i32(ctrl_fd, WIRE_END);
    assert(recv_i32(ctrl_fd) == WIRE_ACK);
    assert(g_test_yield_calls == 1);
    assert(g_test_yield_pid == (int32_t)getpid());

    assert(!ns_rpc_emit_guest_settings_action("open_section", "network", -1, nullptr));

    // Fresh subscriber with window already focused must receive seeded focus_changed
    // followed by guest_settings_action events.
    g_test_window_focused = true;
    int ev_fd2 = connect_uds(sock_path);
    send_i32(ev_fd2, WIRE_START);
    send_i32(ev_fd2, RPC_METHOD_SUBSCRIBE_EVENTS);
    send_i32(ev_fd2, WIRE_END);
    assert(recv_i32(ev_fd2) == WIRE_ACK);
    std::string seeded_focus = recv_string_reply(ev_fd2);
    assert(seeded_focus.find("\"event\":\"focus_changed\"") != std::string::npos);
    assert(seeded_focus.find("\"focused\":true") != std::string::npos);

    assert(ns_rpc_emit_guest_settings_action("open_section", "network", -1, nullptr));
    std::string open_ev = recv_string_reply(ev_fd2);
    assert(open_ev.find("\"event\":\"guest_settings_action\"") != std::string::npos);
    assert(open_ev.find("\"kind\":\"open_section\"") != std::string::npos);
    assert(open_ev.find("\"target\":\"network\"") != std::string::npos);

    assert(ns_rpc_emit_guest_settings_action("set_toggle", "audio_mute", 1, nullptr));
    std::string toggle_ev = recv_string_reply(ev_fd2);
    assert(toggle_ev.find("\"kind\":\"set_toggle\"") != std::string::npos);
    assert(toggle_ev.find("\"target\":\"audio_mute\"") != std::string::npos);
    assert(toggle_ev.find("\"value\":true") != std::string::npos);

    assert(ns_rpc_emit_guest_settings_action("set_vm_name", "name", -1, "Power Mac G4"));
    std::string name_ev = recv_string_reply(ev_fd2);
    assert(name_ev.find("\"kind\":\"set_vm_name\"") != std::string::npos);
    assert(name_ev.find("\"value_str\":\"Power Mac G4\"") != std::string::npos);
    close(ev_fd2);
    g_test_window_focused = false;

    // Unauthorized peer must be rejected for SYNC_GUEST_STATUS, SYNC_GUEST_NAME, and YIELD_ACTIVATION.
    snprintf(pid_buf, sizeof(pid_buf), "%d", (int)getpid() + 1);
    setenv("NS_CONSOLE_OWNER_PID", pid_buf, 1);
    {
        int unauth_fd = connect_uds(sock_path);
        uint32_t frame[9] = {
            htonl((uint32_t)WIRE_START),
            htonl((uint32_t)RPC_METHOD_SYNC_GUEST_STATUS),
            htonl((uint32_t)RPC_TYPE_INT32),
            htonl(0xdeadbeefu),
            htonl((uint32_t)RPC_TYPE_INT32),
            htonl(0x00000001u),
            htonl((uint32_t)RPC_TYPE_INT32),
            htonl(0x0000000fu),
            htonl((uint32_t)WIRE_END),
        };
#ifdef MSG_NOSIGNAL
        const int send_flags = MSG_NOSIGNAL;
#else
        const int send_flags = 0;
#endif
        ssize_t sent = send(unauth_fd, frame, sizeof(frame), send_flags);
        assert(sent > 0 || errno == EPIPE || errno == ECONNRESET);
        assert(recv_i32(unauth_fd) == WIRE_FAILURE);
        close(unauth_fd);
    }
    {
        int unauth_fd = connect_uds(sock_path);
        const char *hijack = "Hijacked";
        uint32_t hdr[4] = {
            htonl((uint32_t)WIRE_START),
            htonl((uint32_t)RPC_METHOD_SYNC_GUEST_NAME),
            htonl((uint32_t)RPC_TYPE_STRING),
            htonl(8u),
        };
        uint32_t tail = htonl((uint32_t)WIRE_END);
        unsigned char buf[sizeof(hdr) + 8 + sizeof(tail)];
        memcpy(buf, hdr, sizeof(hdr));
        memcpy(buf + sizeof(hdr), hijack, 8);
        memcpy(buf + sizeof(hdr) + 8, &tail, sizeof(tail));
#ifdef MSG_NOSIGNAL
        const int send_flags = MSG_NOSIGNAL;
#else
        const int send_flags = 0;
#endif
        ssize_t sent = send(unauth_fd, buf, sizeof(buf), send_flags);
        assert(sent > 0 || errno == EPIPE || errno == ECONNRESET);
        assert(recv_i32(unauth_fd) == WIRE_FAILURE);
        close(unauth_fd);
    }
    {
        int unauth_fd = connect_uds(sock_path);
        uint32_t frame[5] = {
            htonl((uint32_t)WIRE_START),
            htonl((uint32_t)RPC_METHOD_YIELD_ACTIVATION),
            htonl((uint32_t)RPC_TYPE_INT32),
            htonl((uint32_t)getpid()),
            htonl((uint32_t)WIRE_END),
        };
#ifdef MSG_NOSIGNAL
        const int send_flags = MSG_NOSIGNAL;
#else
        const int send_flags = 0;
#endif
        ssize_t sent = send(unauth_fd, frame, sizeof(frame), send_flags);
        assert(sent > 0 || errno == EPIPE || errno == ECONNRESET);
        assert(recv_i32(unauth_fd) == WIRE_FAILURE);
        close(unauth_fd);
    }
    unsetenv("NS_CONSOLE_OWNER_PID");
    assert(g_test_guest_status_calls == 1);
    assert(g_test_guest_name_calls == 1);
    assert(g_test_yield_calls == 1);

    close(ctrl_fd);
    close(ev_fd);
    ns_rpc_exit_server();
}

}  // namespace

int main(int argc, char **argv) {
    signal(SIGPIPE, SIG_IGN);
    assert(argc == 2);
    test_rpc_unix_multipeer_primitives();
    test_rpc_server_concurrent_peers_and_events(argv[1]);
    // Verify a blocked guest-agent RPC does not stall the poll loop or user_input_observed events.
    {
        std::string disc = std::string(argv[1]) + ".ga";
        setenv("NS_RPC_DISCOVERY_FILE", disc.c_str(), 1);
        g_test_ga_block.store(true);
        g_test_ga_entered.store(false);
        g_test_ga_release.store(false);
        ns_rpc_init_server();
        char ident[64];
        snprintf(ident, sizeof(ident), "sheepshaver-%d", (int)getpid());
        rpc_connection_t *agent_c = rpc_init_client(ident);
        rpc_connection_t *ev_c = rpc_init_client(ident);
        assert(agent_c != NULL && ev_c != NULL);
        assert(rpc_method_invoke(ev_c, RPC_METHOD_SUBSCRIBE_EVENTS, RPC_TYPE_INVALID) == RPC_ERROR_NO_ERROR);
        assert(rpc_method_wait_for_reply(ev_c, RPC_TYPE_INVALID) == RPC_ERROR_NO_ERROR);
        // Launch blocking guest_agent_request on a client thread.
        std::atomic<bool> agent_done{false};
        std::thread agent_thr([agent_c, &agent_done]() {
            char *reply = NULL;
            assert(rpc_method_invoke(agent_c, RPC_METHOD_GUEST_AGENT_REQUEST,
                                     RPC_TYPE_STRING, "{}", RPC_TYPE_INVALID) == RPC_ERROR_NO_ERROR);
            assert(rpc_method_wait_for_reply(agent_c, RPC_TYPE_STRING, &reply, RPC_TYPE_INVALID) == RPC_ERROR_NO_ERROR);
            assert(reply != NULL && strstr(reply, "\"outcome\":\"ok\"") != NULL);
            free(reply);
            agent_done.store(true);
        });
        {
            std::unique_lock<std::mutex> lk(g_test_ga_mu);
            bool entered = g_test_ga_cv.wait_for(lk, std::chrono::seconds(2), [] {
                return g_test_ga_entered.load();
            });
            assert(entered);
        }
        // The Mac runs on until it hibernates, so its agent has not stopped and is not reset.
        const int resets = g_test_ga_resets;
        ns_rpc_schedule_guest_hibernate(60000);
        assert(g_test_ga_quiesces == 1 && g_test_ga_resets == resets);
        // Poll loop must still deliver user_input_observed immediately while worker is blocked.
        ns_rpc_emit_user_input_observed("mouse_button");
        int ev_fd = rpc_connection_fd(ev_c);
        struct pollfd pfd = { ev_fd, POLLIN, 0 };
        assert(poll(&pfd, 1, 500) > 0 && (pfd.revents & POLLIN) != 0);
        assert(!agent_done.load());
        // Release worker and verify clean exit + reply.
        {
            std::lock_guard<std::mutex> lk(g_test_ga_mu);
            g_test_ga_release.store(true);
        }
        g_test_ga_cv.notify_all();
        agent_thr.join();
        assert(agent_done.load());
        rpc_exit(ev_c);
        rpc_exit(agent_c);
        ns_rpc_exit_server();
        g_test_ga_block.store(false);
    }
    printf("PASS rpc_multipeer_events\n");
    return 0;
}
"""


class RpcMultipeerEventsTest(unittest.TestCase):
    def test_multipeer_and_bidirectional_event_stream(self):
        with tempfile.TemporaryDirectory() as tmp:
            tdir = Path(tmp)
            # Preserve production relative includes entirely inside this fixture.
            sub = tdir / "SheepShaver" / "src" / "Unix"
            sub.mkdir(parents=True)
            shared_include = sub.parent / "include"
            shared_include.mkdir(parents=True)
            metadata_header = SHAVER_INCLUDE / "host_logical_ram_read.h"
            copied_header = shared_include / metadata_header.name
            shutil.copy2(metadata_header, copied_header)
            self.assertEqual(copied_header.read_bytes(), metadata_header.read_bytes())
            sdl_dir = sub.parent / "SDL"
            sdl_dir.mkdir()
            for name, body in STUB_HEADERS.items():
                if name in ("ui_introspect.h", "guest_agent_bridge.h"):
                    target = sub.parent / name
                elif name == "input_lockout.h":
                    target = sdl_dir / name
                else:
                    target = sub / name
                target.write_text(body)
            shutil.copy2(SHARED_UNIX / "rpc.h", sub / "rpc.h")
            shutil.copy2(SHARED_UNIX / "rpc_unix.cpp", sub / "rpc_unix.cpp")
            shutil.copy2(SHAVER_UNIX / "rpc_server.h", sub / "rpc_server.h")
            shutil.copy2(SHAVER_UNIX / "rpc_server.cpp", sub / "rpc_server.cpp")
            shutil.copy2(SHAVER_UNIX / "rpc_mem_guard.h", sub / "rpc_mem_guard.h")
            shutil.copy2(SHAVER_UNIX.parent / "include" / "vm_sleep.h", sub / "vm_sleep.h")
            shutil.copy2(SHAVER_UNIX.parent / "include" / "cpu_pace.h", sub / "cpu_pace.h")
            shutil.copy2(SHAVER_UNIX.parent / "include" / "input_gesture.h", sub / "input_gesture.h")

            driver = sub / "driver.cpp"
            driver.write_text(TEST_DRIVER_CPP)
            bin_path = tdir / "rpc_multipeer_test"

            cmd = [
                "c++", "-std=c++17", "-Wall",
                "-DUSE_SDL=1", "-DUSE_SDL_VIDEO=1",
                "-I", str(sub),
                str(driver),
                str(sub / "rpc_unix.cpp"),
                str(sub / "rpc_server.cpp"),
                "-lpthread",
                *(["-lrt"] if sys.platform.startswith("linux") else []),
                "-o", str(bin_path),
            ]
            comp = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
            self.assertEqual(comp.returncode, 0, comp.stdout + comp.stderr)

            disc = tdir / "rpc_socket"
            run = subprocess.run([str(bin_path), str(disc)], capture_output=True, text=True, timeout=30)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
            self.assertIn("PASS rpc_multipeer_events", run.stdout)


if __name__ == "__main__":
    unittest.main()
