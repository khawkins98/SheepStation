#!/usr/bin/env python3
"""Offline C++ unit tests for RPC UDS directory, path bounds, and array bounds."""

from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

from test_rpc_multipeer_events import STUB_HEADERS

ROOT = Path(__file__).resolve().parents[3]
SHAVER_UNIX = ROOT / "SheepShaver/src/Unix"
SHARED_UNIX = SHAVER_UNIX


TEST_DRIVER_CPP = r"""#include <arpa/inet.h>
#include <cassert>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "adb.h"
#include "audio.h"
#include "guest_settings_bridge.h"
#include "../SDL/input_lockout.h"
#include "rpc.h"
#include "rpc_server.h"

uint32_t ns_sheepmem_data_base = 0;
uint32_t ns_sheepmem_data_size = 0;
uint32_t frame_skip = 1;

bool SDLVideoRequestMouseGrab(bool) { return true; }
bool SDLVideoIsMouseGrabbed(void) { return false; }
bool SDLVideoIsWindowFocused(void) { return false; }
bool SDLVideoYieldActivationToPid(int32_t) { return true; }
bool SDLVideoEnsureMouseUngrabbedSync(void) { return true; }
bool SDLVideoGetPublishedHostExtent(int *, int *) { return false; }
void SDLVideoConvertHostPointToGuest(int *, int *) {}
void SDLVideoRecordAbsoluteMotionTrace(int, int) {}
uint64_t ns_sdl3_present_frame_count(void) { return 0; }
bool SDLVideoRequestWindowVisible(bool) { return true; }
bool SDLVideoSetManagedTitle(const char *) { return true; }
bool SDLVideoGetWindowFrame(int *x, int *y, int *w, int *h, bool *pos_valid, bool *fs,
                              int *dw, int *dh) {
    *x = *y = 0; *w = 800; *h = 600;
    *pos_valid = true; *fs = false;
    if (dw) *dw = 800;
    if (dh) *dh = 600;
    return true;
}
bool SDLVideoSetWindowFrame(int, int, int, int, bool) { return true; }
bool SDLVideoSetFullscreen(int) { return true; }
bool SDLVideoSetSeamless(int) { return true; }
bool SDLVideoGetSeamless(void) { return false; }
bool SDLVideoSyncChrome(const char *) { return true; }
bool SDLVideoRaiseWindow(const char *) { return true; }
int ns_runtime_optical_insert(const char *, char *status, size_t sz) {
    snprintf(status, sz, "{\"ok\":false}"); return -1;
}
int ns_runtime_optical_eject(char *status, size_t sz) {
    snprintf(status, sz, "{\"ok\":false}"); return -1;
}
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

namespace {

static void send_i32(int fd, int32_t v) {
    uint32_t net = htonl((uint32_t)v);
    const uint8_t *p = (const uint8_t *)&net;
    size_t sent = 0;
    while (sent < sizeof(net)) {
        ssize_t n = send(fd, p + sent, sizeof(net) - sent, 0);
        assert(n > 0);
        sent += (size_t)n;
    }
}

static void send_u32(int fd, uint32_t v) {
    uint32_t net = htonl(v);
    const uint8_t *p = (const uint8_t *)&net;
    size_t sent = 0;
    while (sent < sizeof(net)) {
        ssize_t n = send(fd, p + sent, sizeof(net) - sent, 0);
        assert(n > 0);
        sent += (size_t)n;
    }
}

static void test_socket_dir_and_permissions(const char *tmp_root) {
    std::string xdg = std::string(tmp_root) + "/xdg-good";
    assert(mkdir(xdg.c_str(), 0700) == 0);
    setenv("XDG_RUNTIME_DIR", xdg.c_str(), 1);

    char ident[64];
    snprintf(ident, sizeof(ident), "hardening-ok-%d", (int)getpid());
    rpc_connection_t *srv = rpc_init_server(ident);
    assert(srv != nullptr);

    std::string expected_dir = xdg + "/sheepshaver-rpc";
    struct stat dir_st = {};
    assert(lstat(expected_dir.c_str(), &dir_st) == 0);
    assert(S_ISDIR(dir_st.st_mode));
    assert(dir_st.st_uid == geteuid());
    assert((dir_st.st_mode & 0777) == 0700);

    std::string expected_sock = expected_dir + "/" + ident;
    assert(rpc_connection_socket_path(srv) != nullptr);
    assert(expected_sock == rpc_connection_socket_path(srv));
    struct stat sock_st = {};
    assert(lstat(expected_sock.c_str(), &sock_st) == 0);
    assert(S_ISSOCK(sock_st.st_mode));
    assert((sock_st.st_mode & 0777) == 0600);

    rpc_connection_t *cli = rpc_init_client(ident);
    assert(cli != nullptr);
    rpc_exit(cli);
    rpc_exit(srv);

    // Symlinked sheepshaver-rpc directory must be refused without unlinking target.
    std::string xdg_sym = std::string(tmp_root) + "/xdg-sym";
    std::string sym_target = std::string(tmp_root) + "/sym-target";
    assert(mkdir(xdg_sym.c_str(), 0700) == 0);
    assert(mkdir(sym_target.c_str(), 0700) == 0);
    std::string sentinel = sym_target + "/keep-me";
    FILE *sf = fopen(sentinel.c_str(), "w");
    assert(sf != nullptr);
    fclose(sf);
    std::string sym_rpc_dir = xdg_sym + "/sheepshaver-rpc";
    assert(symlink(sym_target.c_str(), sym_rpc_dir.c_str()) == 0);
    setenv("XDG_RUNTIME_DIR", xdg_sym.c_str(), 1);
    assert(rpc_init_server("keep-me") == nullptr);
    assert(rpc_init_client("keep-me") == nullptr);
    struct stat keep_st = {};
    assert(lstat(sentinel.c_str(), &keep_st) == 0);

    // Group/world-accessible sheepshaver-rpc directory must be refused.
    std::string xdg_wide = std::string(tmp_root) + "/xdg-wide";
    assert(mkdir(xdg_wide.c_str(), 0700) == 0);
    std::string wide_rpc_dir = xdg_wide + "/sheepshaver-rpc";
    assert(mkdir(wide_rpc_dir.c_str(), 0777) == 0);
    assert(chmod(wide_rpc_dir.c_str(), 0777) == 0);
    setenv("XDG_RUNTIME_DIR", xdg_wide.c_str(), 1);
    assert(rpc_init_server("wide-test") == nullptr);
    assert(rpc_init_client("wide-test") == nullptr);

    // Unsafe XDG_RUNTIME_DIR (0777) must fall back to /tmp/sheepshaver-rpc-<uid>.
    std::string xdg_bad_root = std::string(tmp_root) + "/xdg-bad-root";
    assert(mkdir(xdg_bad_root.c_str(), 0777) == 0);
    assert(chmod(xdg_bad_root.c_str(), 0777) == 0);
    setenv("XDG_RUNTIME_DIR", xdg_bad_root.c_str(), 1);
    char fb_ident[64];
    snprintf(fb_ident, sizeof(fb_ident), "hardening-fb-%d", (int)getpid());
    rpc_connection_t *fb_srv = rpc_init_server(fb_ident);
    assert(fb_srv != nullptr);
    char fb_dir[256];
    snprintf(fb_dir, sizeof(fb_dir), "/tmp/sheepshaver-rpc-%lu", (unsigned long)geteuid());
    struct stat fb_st = {};
    assert(lstat(fb_dir, &fb_st) == 0);
    assert(S_ISDIR(fb_st.st_mode));
    assert((fb_st.st_mode & 0777) == 0700);
    rpc_exit(fb_srv);

    // Overlong valid XDG_RUNTIME_DIR causing sun_path overflow must fail cleanly.
    std::string deep_xdg = std::string(tmp_root) + "/" + std::string(70, 'x');
    assert(mkdir(deep_xdg.c_str(), 0700) == 0);
    setenv("XDG_RUNTIME_DIR", deep_xdg.c_str(), 1);
    assert(rpc_init_server("overflow-ok") == nullptr);
    assert(rpc_init_client("overflow-ok") == nullptr);

    // Overlong or traversal idents must fail cleanly.
    setenv("XDG_RUNTIME_DIR", xdg.c_str(), 1);
    assert(rpc_init_server("") == nullptr);
    assert(rpc_init_server(".") == nullptr);
    assert(rpc_init_server("..") == nullptr);
    assert(rpc_init_server("a/../b") == nullptr);
    assert(rpc_init_client("") == nullptr);
    assert(rpc_init_client("..") == nullptr);
    std::string long_ident(200, 'a');
    assert(rpc_init_server(long_ident.c_str()) == nullptr);
    assert(rpc_init_client(long_ident.c_str()) == nullptr);

    // Discovery file written by ns_rpc_init_server must have mode 0600 and match bound path.
    std::string disc = std::string(tmp_root) + "/rpc_socket";
    setenv("NS_RPC_DISCOVERY_FILE", disc.c_str(), 1);
    ns_rpc_init_server();
    assert(ns_rpc_server != nullptr);
    assert(rpc_connection_socket_path(ns_rpc_server) != nullptr);
    struct stat disc_st = {};
    assert(lstat(disc.c_str(), &disc_st) == 0);
    assert(S_ISREG(disc_st.st_mode));
    assert((disc_st.st_mode & 0777) == 0600);
    FILE *df = fopen(disc.c_str(), "r");
    assert(df != nullptr);
    char disc_buf[256] = {};
    assert(fgets(disc_buf, sizeof(disc_buf), df) != nullptr);
    fclose(df);
    disc_buf[strcspn(disc_buf, "\r\n")] = '\0';
    assert(strcmp(disc_buf, rpc_connection_socket_path(ns_rpc_server)) == 0);
    ns_rpc_exit_server();
    unsetenv("NS_RPC_DISCOVERY_FILE");
    unsetenv("XDG_RUNTIME_DIR");
}

static int g_array_handler_result = 0;

static int handle_int_array(rpc_connection_t *conn) {
    uint32_t count = 0;
    int32_t *vals = nullptr;
    g_array_handler_result = rpc_method_get_args(
        conn, RPC_TYPE_ARRAY, RPC_TYPE_INT32, &count, &vals, RPC_TYPE_INVALID);
    free(vals);
    return g_array_handler_result;
}

static int handle_char_array(rpc_connection_t *conn) {
    uint32_t count = 999;
    unsigned char *vals = reinterpret_cast<unsigned char *>(0x1);
    g_array_handler_result = rpc_method_get_args(
        conn, RPC_TYPE_ARRAY, RPC_TYPE_CHAR, &count, &vals, RPC_TYPE_INVALID);
    if (g_array_handler_result == RPC_ERROR_NO_ERROR && count == 0) {
        assert(vals == nullptr);
    } else {
        free(vals);
    }
    return g_array_handler_result;
}

static int handle_uint_array(rpc_connection_t *conn) {
    uint32_t count = 0;
    unsigned int *vals = nullptr;
    g_array_handler_result = rpc_method_get_args(
        conn, RPC_TYPE_ARRAY, RPC_TYPE_UINT32, &count, &vals, RPC_TYPE_INVALID);
    free(vals);
    return g_array_handler_result;
}

static int handle_string_array(rpc_connection_t *conn) {
    uint32_t count = 0;
    char **vals = nullptr;
    g_array_handler_result = rpc_method_get_args(
        conn, RPC_TYPE_ARRAY, RPC_TYPE_STRING, &count, &vals, RPC_TYPE_INVALID);
    if (g_array_handler_result == RPC_ERROR_NO_ERROR && vals != nullptr) {
        for (uint32_t i = 0; i < count; ++i)
            free(vals[i]);
        free(vals);
    } else {
        assert(vals == nullptr);
        assert(count == 0);
    }
    return g_array_handler_result;
}

static void test_array_bounds(const char *tmp_root) {
    std::string xdg = std::string(tmp_root) + "/xdg-arr";
    assert(mkdir(xdg.c_str(), 0700) == 0);
    setenv("XDG_RUNTIME_DIR", xdg.c_str(), 1);

    char ident[64];
    snprintf(ident, sizeof(ident), "hardening-arr-%d", (int)getpid());
    rpc_connection_t *srv = rpc_init_server(ident);
    assert(srv != nullptr);
    static const rpc_method_descriptor_t methods[] = {
        { 901, handle_int_array },
        { 902, handle_char_array },
        { 903, handle_uint_array },
        { 904, handle_string_array },
    };
    assert(rpc_method_add_callbacks(srv, methods, 4) == RPC_ERROR_NO_ERROR);

    auto run_bad_array = [&](int method_id, int32_t elem_type, uint32_t bad_count) {
        rpc_connection_t *cli = rpc_init_client(ident);
        assert(cli != nullptr);
        rpc_connection_t *peer = rpc_accept_peer_nb(srv);
        assert(peer != nullptr);
        int cli_fd = rpc_connection_fd(cli);
        send_i32(cli_fd, -3000); // RPC_MESSAGE_START
        send_i32(cli_fd, method_id);
        send_i32(cli_fd, RPC_TYPE_ARRAY);
        send_i32(cli_fd, elem_type);
        send_u32(cli_fd, bad_count);
        shutdown(cli_fd, SHUT_WR);
        g_array_handler_result = 0;
        (void)rpc_dispatch(peer);
        assert(g_array_handler_result == RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH);
        rpc_close_peer(peer);
        rpc_exit(cli);
    };

    run_bad_array(901, RPC_TYPE_INT32, 0x40000001u);
    run_bad_array(902, RPC_TYPE_CHAR, 0xffffffffu);
    run_bad_array(903, RPC_TYPE_UINT32, (16u * 1024u * 1024u) / 4u + 1u);
    run_bad_array(904, RPC_TYPE_STRING, (16u * 1024u * 1024u) / (uint32_t)sizeof(char *) + 1u);

    // Mid-array error on RPC_TYPE_STRING frees already-received strings cleanly.
    {
        rpc_connection_t *cli = rpc_init_client(ident);
        assert(cli != nullptr);
        rpc_connection_t *peer = rpc_accept_peer_nb(srv);
        assert(peer != nullptr);
        int cli_fd = rpc_connection_fd(cli);
        send_i32(cli_fd, -3000); // RPC_MESSAGE_START
        send_i32(cli_fd, 904);
        send_i32(cli_fd, RPC_TYPE_ARRAY);
        send_i32(cli_fd, RPC_TYPE_STRING);
        send_u32(cli_fd, 2u);
        send_i32(cli_fd, 3);
        assert(send(cli_fd, "abc", 3, 0) == 3);
        send_i32(cli_fd, -1); // invalid negative string length on element 1
        shutdown(cli_fd, SHUT_WR);
        g_array_handler_result = 0;
        (void)rpc_dispatch(peer);
        assert(g_array_handler_result == RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH);
        rpc_close_peer(peer);
        rpc_exit(cli);
    }

    // Zero-length char array succeeds cleanly with NULL pointer.
    {
        rpc_connection_t *cli = rpc_init_client(ident);
        assert(cli != nullptr);
        rpc_connection_t *peer = rpc_accept_peer_nb(srv);
        assert(peer != nullptr);
        int cli_fd = rpc_connection_fd(cli);
        send_i32(cli_fd, -3000); // RPC_MESSAGE_START
        send_i32(cli_fd, 902);
        send_i32(cli_fd, RPC_TYPE_ARRAY);
        send_i32(cli_fd, RPC_TYPE_CHAR);
        send_u32(cli_fd, 0u);
        send_i32(cli_fd, -3001); // RPC_MESSAGE_END
        g_array_handler_result = -1;
        assert(rpc_dispatch(peer) == 902);
        assert(g_array_handler_result == RPC_ERROR_NO_ERROR);
        rpc_close_peer(peer);
        rpc_exit(cli);
    }

    rpc_exit(srv);
    unsetenv("XDG_RUNTIME_DIR");
}

}  // namespace

int main(int argc, char **argv) {
    assert(argc == 2);
    test_socket_dir_and_permissions(argv[1]);
    test_array_bounds(argv[1]);
    printf("PASS rpc_hardening\n");
    return 0;
}
"""


class RpcHardeningTest(unittest.TestCase):
    def test_socket_dir_path_bounds_and_array_bounds(self):
        with tempfile.TemporaryDirectory() as tmp:
            tdir = Path(tmp)
            sub = tdir / "SheepShaver" / "src" / "Unix"
            sub.mkdir(parents=True)
            shared_include = sub.parent / "include"
            shared_include.mkdir(parents=True)
            metadata_header = SHAVER_UNIX.parent / "include" / "host_logical_ram_read.h"
            shutil.copy2(metadata_header, shared_include / metadata_header.name)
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
            bin_path = tdir / "rpc_hardening_test"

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

            with tempfile.TemporaryDirectory(dir="/tmp", prefix="rpc-h-") as work_tmp:
                run = subprocess.run([str(bin_path), work_tmp], capture_output=True, text=True, timeout=30)
                self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
                self.assertIn("PASS rpc_hardening", run.stdout)


if __name__ == "__main__":
    unittest.main()
