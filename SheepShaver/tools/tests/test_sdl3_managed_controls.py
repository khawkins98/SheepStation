#!/usr/bin/env python3
"""Offline unit tests for SDL3 managed-mode controls, drop URI normalization, and close RPC."""

from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

from test_rpc_multipeer_events import STUB_HEADERS as RPC_TRANSPORT_STUB_HEADERS

ROOT = Path(__file__).resolve().parents[3]
SHARED_SDL = ROOT / "SheepShaver/src/SDL"
SHARED_UNIX = ROOT / "SheepShaver/src/Unix"
SHAVER_UNIX = ROOT / "SheepShaver/src/Unix"
SHAVER_INCLUDE = ROOT / "SheepShaver/src/include"


STUB_HEADERS = {
    "sysdeps.h": r"""#ifndef TEST_SYSDEPS_H
#define TEST_SYSDEPS_H
#include <cstddef>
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
#define SDL_VERSION_ATLEAST(X, Y, Z) 0
#endif
""",
    "debug.h": "#pragma once\n#define bug(...) do {} while (0)\n#define D(x)\n",
    "main.h": "#pragma once\n",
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
    "audio.h": RPC_TRANSPORT_STUB_HEADERS["audio.h"],
    "webcam.h": RPC_TRANSPORT_STUB_HEADERS["webcam.h"],
    "video.h": "#pragma once\n",
    "adb.h": "#pragma once\n",
    # Share the transport fixture's abort-on-use host boundary. This test still
    # compiles the production RPC handler/parser and does not exercise ExtFS.
    "extfs.h": RPC_TRANSPORT_STUB_HEADERS["extfs.h"],
    "disk.h": r"""#pragma once
struct DiskVolumeState { char path[256]; int drive; bool read_only; bool installed; bool host_window; unsigned num_blocks; };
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
    int drive = 0; int os_err = 0; bool was_mounted = false; unsigned num_blocks = 0;
    char volume_name[32] = ""; unsigned elapsed_ms = 0; uint64_t request_id = 0;
    int mailbox_slot = 0; uint64_t enqueue_idle = 0; uint64_t dequeue_idle = 0;
    bool mailbox_completed = false; bool mailbox_cleaned = false; const char *loss_boundary = "none";
};
inline const char *NsVolumeOutcomeName(NsVolumeOutcome) { return "not-installed"; }
inline void NsVolumeRequestAttach(uint64_t, const char *, bool, unsigned, NsVolumeResult *r) { *r = NsVolumeResult{}; }
inline void NsVolumeRequestDetach(uint64_t, const char *, unsigned, NsVolumeResult *r) { *r = NsVolumeResult{}; }
inline void NsVolumeRequestWindowOpen(uint64_t, const char *, unsigned, NsVolumeResult *r) { *r = NsVolumeResult{}; }
inline void NsVolumeRequestWindowClose(uint64_t, const char *, unsigned, NsVolumeResult *r) { *r = NsVolumeResult{}; }
""",
    "timer.h": "#pragma once\n",
    "machine_profile.h": RPC_TRANSPORT_STUB_HEADERS["machine_profile.h"],
    "pseudo_kernel.h": "#pragma once\ninline bool PkGuestRangeMapped(uint32_t, uint32_t) { return false; }\n",
    "mmio_bus.h": "#pragma once\n",
    "host_mapping_probe.h": "#pragma once\ninline bool ns_host_span_readable(uintptr_t, size_t) { return false; }\n",
    "paged_mmu.h": "#pragma once\nstruct paged_mmu_arch_state_t {};\n",
    "paged_mmu_live.h": "#pragma once\n",
    "my_sdl.h": "#pragma once\n#define SDL_VERSION_ATLEAST(X, Y, Z) 0\n",
    "ui_introspect.h": "#pragma once\n#include <string>\ninline void ns_ui_snapshot_set_wake_hook(bool (*)(void)) {}\ninline std::string ns_ui_snapshot_rpc(const std::string &) { return \"{}\"; }\n",
    "guest_agent_bridge.h": RPC_TRANSPORT_STUB_HEADERS["guest_agent_bridge.h"],
    "guest_settings_bridge.h": RPC_TRANSPORT_STUB_HEADERS["guest_settings_bridge.h"],
}


TEST_DRIVER_CPP = r"""#include <arpa/inet.h>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "drop_uri.h"
#include "sdl3_managed_controls.h"
#include "rpc.h"
#include "rpc_server.h"

uint32_t ns_sheepmem_data_base = 0;
uint32_t ns_sheepmem_data_size = 0;
int ns_runtime_optical_insert(const char *, char *status, size_t sz) { snprintf(status, sz, "{}"); return -1; }
int ns_runtime_optical_eject(char *status, size_t sz) { snprintf(status, sz, "{}"); return -1; }
void ns_console_get_stats_snapshot(NSConsoleStatsSnapshot *out) { memset(out, 0, sizeof(*out)); }
void ns_ati_hostdata_rpc_snapshot(NSAtiHostdataRpcSnapshot *out) { memset(out, 0, sizeof(*out)); }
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

static std::mutex subscription_mutex;
static std::condition_variable subscription_cv;
static bool subscription_ack_sent = false;
static bool subscription_release = false;

// Pause the copied production poll thread after dispatch has sent the ACK.
void ns_test_subscription_ack_boundary() {
    std::unique_lock<std::mutex> lock(subscription_mutex);
    subscription_ack_sent = true;
    subscription_cv.notify_one();
    assert(subscription_cv.wait_for(lock, std::chrono::seconds(5), [] { return subscription_release; }));
}

namespace {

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
    assert(recv_i32(fd) == -3003);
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
    assert(recv_i32(fd) == -3001);
    assert(recv_i32(fd) == -3002);
    return out;
}

static void test_drop_uri_normalization() {
    std::string out;

    assert(ns_normalize_drop_path("file:///path/to/My%20File.dsk", out));
    assert(out == "/path/to/My File.dsk");

    assert(ns_normalize_drop_path("file://localhost/tmp/Mac%20OS%209.2.2%2B1.iso", out));
    assert(out == "/tmp/Mac OS 9.2.2+1.iso");

    assert(ns_normalize_drop_path("FILE://LOCALHOST/Users/test/App%2520.img", out));
    assert(out == "/Users/test/App%20.img");

    assert(ns_normalize_drop_path("/plain/posix/path with spaces.dsk", out));
    assert(out == "/plain/posix/path with spaces.dsk");

    assert(ns_normalize_drop_path("file:///tmp/%ZZ%20ok%", out));
    assert(out == "/tmp/%ZZ ok%");

    // Percent-encoded UTF-8 comes back as the original bytes, parentheses encoded or not
    // ("Caf\xc3\xa9 (copie 2).dsk", then a three-byte sequence).
    assert(ns_normalize_drop_path("file:///tmp/Caf%C3%A9%20%28copie%202%29.dsk", out));
    assert(out == "/tmp/Caf\xc3\xa9 (copie 2).dsk");
    assert(ns_normalize_drop_path("file:///tmp/%E3%83%9E%E3%83%83%E3%82%AF(1).iso", out));
    assert(out == "/tmp/\xe3\x83\x9e\xe3\x83\x83\xe3\x82\xaf(1).iso");

    // Reject %00 embedded NUL, remote hosts, null, and empty strings.
    assert(!ns_normalize_drop_path("file:///tmp/evil%00.dsk", out));
    assert(!ns_normalize_drop_path("file://localhost/tmp/%00", out));
    assert(!ns_normalize_drop_path("file://remotehost/share/disk.dsk", out));
    assert(!ns_normalize_drop_path("file://", out));
    assert(!ns_normalize_drop_path("", out));
    assert(!ns_normalize_drop_path(nullptr, out));
}

static void test_managed_mode_and_emerg_quit_gating() {
    assert(ns_console_is_managed_env("1", nullptr));
    assert(ns_console_is_managed_env("1", "0"));
    assert(!ns_console_is_managed_env("0", "1"));
    assert(ns_console_is_managed_env(nullptr, "1"));
    assert(ns_console_is_managed_env("", "1"));
    assert(!ns_console_is_managed_env(nullptr, "0"));
    assert(!ns_console_is_managed_env("", ""));
    assert(!ns_console_is_managed_env(nullptr, nullptr));

    assert(!ns_should_trigger_emerg_quit(true));
    assert(ns_should_trigger_emerg_quit(false));

    // Legacy hidden Novnc launches set NS_SILICONSHEEP_CONSOLE=1 with NS_CONSOLE_MANAGED unset.
    // Option B native chrome / app metadata must activate ONLY when NS_CONSOLE_MANAGED=1.
    assert(ns_console_is_managed_env(nullptr, "1"));
    assert(!ns_console_is_native_sdl3_env(nullptr));
    assert(!ns_console_is_native_sdl3_env(""));
    assert(!ns_console_is_native_sdl3_env("0"));
    assert(ns_console_is_native_sdl3_env("1"));

    assert(ns_should_emit_resize_request(true, false));
    assert(!ns_should_emit_resize_request(true, true));
    assert(ns_should_emit_resize_request(false, true));
    assert(ns_should_emit_resize_request(false, false));

    // Manual size picks in the managed SDL3 Console preserve the host window
    // across non-fullscreen guest mode switches (e.g. 900x800 frame -> 800x600 mode).
    assert(!ns_should_recreate_sdl_window(900, 800, 800, 600, 0u, 0u, true));
    // Fullscreen transitions still recreate even when a manual ticket is active.
    assert(ns_should_recreate_sdl_window(900, 800, 1920, 1080, 0u, 1u, true));
    assert(ns_should_recreate_sdl_window(1920, 1080, 900, 800, 1u, 0u, true));
    // Nearest-fit / standalone switches still recreate on size changes, while
    // same-dimension depth changes preserve the window.
    assert(ns_should_recreate_sdl_window(900, 800, 800, 600, 0u, 0u, false));
    assert(!ns_should_recreate_sdl_window(800, 600, 800, 600, 0u, 0u, false));

    // A magnified window is created at mag * guest size, so a depth change at the
    // same guest size must keep it and a guest size change must still recreate it.
    const int mag_w = ns_window_extent_for_guest(800, 1.5f, false);
    const int mag_h = ns_window_extent_for_guest(600, 1.5f, false);
    assert(mag_w == 1200 && mag_h == 900);
    assert(!ns_should_recreate_sdl_window(1200, 900, mag_w, mag_h, 0u, 0u, false));
    assert(ns_should_recreate_sdl_window(1200, 900,
        ns_window_extent_for_guest(1024, 1.5f, false),
        ns_window_extent_for_guest(768, 1.5f, false), 0u, 0u, false));
    // Fractional extents truncate exactly as the window creation call does.
    assert(ns_window_extent_for_guest(833, 1.3f, false) == static_cast<int>(1.3f * 833));
    // Fullscreen extents are the display's own size; magnification never applies.
    assert(ns_window_extent_for_guest(1920, 2.0f, true) == 1920);
}

static void test_chrome_json_resolution_lock_parsing() {
    bool locked = false;
    assert(ns_parse_chrome_resolution_locked("{\"resolution_locked\":true}", &locked));
    assert(locked == true);

    assert(ns_parse_chrome_resolution_locked(
        "{\"mac_name\":\"\\\"resolution_locked\\\":true\",\"nested\":{\"resolution_locked\":true},\"resolution_locked\" : false }",
        &locked));
    assert(locked == false);

    assert(ns_parse_chrome_resolution_locked(
        "{\"arr\":[1,{\"resolution_locked\":false}],\"resolution_locked\":true}",
        &locked));
    assert(locked == true);

    assert(!ns_parse_chrome_resolution_locked("{\"mac_name\":\"Mac OS 9\"}", &locked));
    assert(!ns_parse_chrome_resolution_locked("not json", &locked));
    assert(!ns_parse_chrome_resolution_locked(nullptr, &locked));
}

static void test_close_requested_return_value(const char *disc_path) {
    // Stopped server -> false.
    assert(!ns_rpc_emit_close_requested());

    setenv("NS_RPC_DISCOVERY_FILE", disc_path, 1);
    ns_rpc_init_server();
    assert(ns_rpc_server != nullptr);

    // Running server with zero subscribers -> false.
    assert(!ns_rpc_emit_close_requested());

    FILE *f = fopen(disc_path, "r");
    assert(f != nullptr);
    char sock_path[256] = {};
    assert(fgets(sock_path, sizeof(sock_path), f) != nullptr);
    fclose(f);
    sock_path[strcspn(sock_path, "\r\n")] = '\0';

    // Rejected subscriptions must never publish event eligibility. Queue the
    // whole request in one send() so an immediate peer close after reading the
    // method/argument cannot EPIPE a subsequent per-word send_i32() call.
#ifdef MSG_NOSIGNAL
    const int rejected_send_flags = MSG_NOSIGNAL;
#else
    const int rejected_send_flags = 0;
#endif
    int bad_fd = connect_uds(sock_path);
    const uint32_t bad_arg_frame[5] = {
        htonl((uint32_t)-3000),
        htonl((uint32_t)RPC_METHOD_SUBSCRIBE_EVENTS),
        htonl((uint32_t)RPC_TYPE_INT32),
        htonl(1u),
        htonl((uint32_t)-3001),
    };
    const ssize_t bad_arg_sent = send(bad_fd, bad_arg_frame, sizeof(bad_arg_frame), rejected_send_flags);
    assert(bad_arg_sent > 0 || errno == EPIPE || errno == ECONNRESET);
    assert(recv_i32(bad_fd) == -3004);
    close(bad_fd);
    assert(!ns_rpc_emit_close_requested());

    char foreign_owner[32];
    snprintf(foreign_owner, sizeof(foreign_owner), "%ld", (long)getpid() + 1);
    setenv("NS_CONSOLE_OWNER_PID", foreign_owner, 1);
    bad_fd = connect_uds(sock_path);
    const uint32_t foreign_frame[3] = {
        htonl((uint32_t)-3000),
        htonl((uint32_t)RPC_METHOD_SUBSCRIBE_EVENTS),
        htonl((uint32_t)-3001),
    };
    const ssize_t foreign_sent = send(bad_fd, foreign_frame, sizeof(foreign_frame), rejected_send_flags);
    assert(foreign_sent > 0 || errno == EPIPE || errno == ECONNRESET);
    assert(recv_i32(bad_fd) == -3004);
    close(bad_fd);
    assert(!ns_rpc_emit_close_requested());
    unsetenv("NS_CONSOLE_OWNER_PID");

    int ev_fd = connect_uds(sock_path);
    send_i32(ev_fd, -3000);
    send_i32(ev_fd, RPC_METHOD_SUBSCRIBE_EVENTS);
    send_i32(ev_fd, -3001);
    assert(recv_i32(ev_fd) == -3002);

    // ACK must establish event eligibility even if the poll thread is descheduled
    // before its next statement. Force that boundary instead of relying on load.
    {
        std::unique_lock<std::mutex> lock(subscription_mutex);
        assert(subscription_cv.wait_for(lock, std::chrono::seconds(5), [] { return subscription_ack_sent; }));
        assert(ns_rpc_emit_close_requested());
        subscription_release = true;
    }
    subscription_cv.notify_one();
    assert(recv_string_reply(ev_fd) == "{\"event\":\"close_requested\",\"seq\":1}");

    close(ev_fd);
    // Give poll loop a brief moment to reap the closed peer via a dummy connect.
    int probe_fd = connect_uds(sock_path);
    send_i32(probe_fd, -3000);
    send_i32(probe_fd, RPC_METHOD_GET_STATS);
    send_i32(probe_fd, -3001);
    (void)recv_string_reply(probe_fd);
    close(probe_fd);

    assert(!ns_rpc_emit_close_requested());
    ns_rpc_exit_server();
    assert(!ns_rpc_emit_close_requested());
}

}  // namespace

int main(int argc, char **argv) {
    signal(SIGPIPE, SIG_IGN);
    assert(argc == 2);
    test_drop_uri_normalization();
    test_managed_mode_and_emerg_quit_gating();
    test_chrome_json_resolution_lock_parsing();
    test_close_requested_return_value(argv[1]);
    printf("PASS sdl3_managed_controls\n");
    return 0;
}
"""


class Sdl3ManagedControlsTest(unittest.TestCase):
    def test_managed_controls_and_drop_uri(self):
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
            for name, body in STUB_HEADERS.items():
                target = sub.parent if name in ("ui_introspect.h", "guest_agent_bridge.h") else sub
                (target / name).write_text(body)
            shutil.copy2(SHARED_SDL / "drop_uri.h", sub / "drop_uri.h")
            shutil.copy2(SHARED_SDL / "sdl3_managed_controls.h", sub / "sdl3_managed_controls.h")
            shutil.copy2(SHARED_UNIX / "rpc.h", sub / "rpc.h")
            shutil.copy2(SHARED_UNIX / "rpc_unix.cpp", sub / "rpc_unix.cpp")
            shutil.copy2(SHAVER_UNIX / "rpc_server.h", sub / "rpc_server.h")
            server = (SHAVER_UNIX / "rpc_server.cpp").read_text()
            boundary = "const int ret = rpc_dispatch(peers[i].conn);"
            self.assertEqual(server.count(boundary), 1)
            server = "extern void ns_test_subscription_ack_boundary();\n" + server.replace(
                boundary, boundary + "\nif (ret == RPC_METHOD_SUBSCRIBE_EVENTS) ns_test_subscription_ack_boundary();")
            (sub / "rpc_server.cpp").write_text(server)
            shutil.copy2(SHAVER_UNIX / "rpc_mem_guard.h", sub / "rpc_mem_guard.h")
            shutil.copy2(SHAVER_UNIX.parent / "include" / "vm_sleep.h", sub / "vm_sleep.h")
            shutil.copy2(SHAVER_UNIX.parent / "include" / "cpu_pace.h", sub / "cpu_pace.h")
            shutil.copy2(SHAVER_UNIX.parent / "include" / "input_gesture.h", sub / "input_gesture.h")

            driver = sub / "driver.cpp"
            driver.write_text(TEST_DRIVER_CPP)
            bin_path = tdir / "sdl3_managed_controls_test"

            cmd = [
                "c++", "-std=c++17", "-Wall", "-Wextra",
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
            self.assertIn("PASS sdl3_managed_controls", run.stdout)

    def test_video_sdl3_preserves_window_for_manual_choice_mode_switch(self):
        src = (SHARED_SDL / "video_sdl3.cpp").read_text()

        # init_sdl_video must gate delete_sdl_video_window() through the shared
        # ns_should_recreate_sdl_window() helper with keep_host_window.
        init_start = src.index("static SDL_Surface *init_sdl_video(")
        init_end = src.index("static SDL_Surface *init_sdl_video(", init_start)
        del init_end
        init_fn = src[init_start:src.index("\nstatic uint64_t s_present_sdl_video_calls", init_start)]
        self.assertIn("native_sdl3_chrome_enabled() && VideoDisplayResizeKeepsHostWindow()", init_fn)
        self.assertIn("ns_should_recreate_sdl_window(", init_fn)
        self.assertLess(init_fn.index("ns_should_recreate_sdl_window("),
                        init_fn.index("delete_sdl_video_window()"))
        # The comparison must use the size the window is created at, mag_rate included.
        for axis in ("width", "height"):
            self.assertIn(f"ns_window_extent_for_guest(window_{axis}, mag_rate, want_fullscreen)",
                          init_fn[:init_fn.index("delete_sdl_video_window()")])
        self.assertLess(init_fn.index("delete_sdl_video_window()"),
                        init_fn.index("apply_logical_presentation(width, height)"))
        self.assertLess(init_fn.index("apply_logical_presentation(width, height)"),
                        init_fn.index("update_window_aspect_ratio_on_main(width, height)"))

        # driver_base::~driver_base() must only delete surfaces so sdl_window
        # survives mode-switch reopens until init_sdl_video() evaluates
        # ns_should_recreate_sdl_window(), with VideoExit() calling shutdown_sdl_video().
        dtor_start = src.index("driver_base::~driver_base()")
        dtor_fn = src[dtor_start:src.index("\nvoid driver_base::update_palette", dtor_start)]
        self.assertIn("delete_sdl_video_surfaces();", dtor_fn)
        self.assertNotIn("shutdown_sdl_video();", dtor_fn)

        exit_start = src.index("void VideoExit(void)")
        exit_fn = src[exit_start:src.index("\nvoid VideoQuitFullScreen(void)", exit_start)]
        self.assertIn("shutdown_sdl_video();", exit_fn)


if __name__ == "__main__":
    unittest.main()
