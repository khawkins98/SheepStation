#!/usr/bin/env python3
"""Offline C++ unit tests for snapshot desktop-ready persistence & UI restore (#desktop-ready).

Exercises the actual production C++ logic extracted from:
  - SheepShaver/src/emul_op.cpp (EmulOpGuestDesktopReady, ns_emul_op_on_snapshot_restore,
    ns_idle_time_service ready_emitted gating)
  - SheepShaver/src/Unix/vm_snapshot_runtime.cpp (SerializeClocksSection,
    DecodedClocksHeader, PeekClocksHeader, and pre-resave restore ordering)
"""

from __future__ import annotations

import os
from pathlib import Path
import shlex
import shutil
import subprocess
import tempfile
import unittest

TOOLS_DIR = Path(__file__).resolve().parents[1]
SHEEPSHAVER_DIR = TOOLS_DIR.parent
REPO_ROOT = SHEEPSHAVER_DIR.parent
EMUL_OP_CPP = SHEEPSHAVER_DIR / "src" / "emul_op.cpp"
EMUL_OP_H = SHEEPSHAVER_DIR / "src" / "include" / "emul_op.h"
SNAPSHOT_RT_CPP = SHEEPSHAVER_DIR / "src" / "Unix" / "vm_snapshot_runtime.cpp"
SRC_INCLUDE = SHEEPSHAVER_DIR / "src" / "include"


def _cxx() -> list[str]:
    env = os.environ.get("CXX")
    if env:
        return shlex.split(env)
    for name in ("clang++", "c++", "g++"):
        if shutil.which(name):
            return [name]
    raise AssertionError("No C++ compiler found")


def extract_brace_block(source: str, start_marker: str) -> str:
    idx = source.index(start_marker)
    brace = source.index("{", idx)
    depth = 0
    in_str = None
    in_line_comment = False
    in_block_comment = False
    i = brace
    n = len(source)
    while i < n:
        c = source[i]
        nxt = source[i + 1] if i + 1 < n else ""
        if in_line_comment:
            if c == "\n":
                in_line_comment = False
        elif in_block_comment:
            if c == "*" and nxt == "/":
                in_block_comment = False
                i += 1
        elif in_str:
            if c == "\\":
                i += 1
            elif c == in_str:
                in_str = None
        else:
            if c == "/" and nxt == "/":
                in_line_comment = True
                i += 1
            elif c == "/" and nxt == "*":
                in_block_comment = True
                i += 1
            elif c in ('"', "'"):
                in_str = c
            elif c == "{":
                depth += 1
            elif c == "}":
                depth -= 1
                if depth == 0:
                    end = i + 1
                    while end < n and source[end] in (" ", "\t", ";"):
                        if source[end] == ";":
                            end += 1
                            break
                        end += 1
                    return source[idx:end]
        i += 1
    raise AssertionError(f"Unbalanced braces from {start_marker!r}")


class SnapshotRestoreUiReadyTests(unittest.TestCase):
    def test_restoring_ends_when_the_restore_completes(self) -> None:
        # The MCP tools refuse a Mac while `restoring` is true. It used to mean "this run was
        # launched as a restore", so a resumed Mac was refused until it was shut down.
        status = extract_brace_block(SNAPSHOT_RT_CPP.read_text(encoding="utf-8"),
                                     'extern "C" void ss_snapshot_get_restore_status(')
        harness = r"""
#include <atomic>
#include <cassert>
static std::atomic<bool> g_was_restore_launch{false}, g_restore_completed{false};
""" + status + r"""
static bool is(bool restoring, bool completed) {
    bool r = !restoring, c = !completed;
    ss_snapshot_get_restore_status(&r, &c);
    bool only = !restoring;
    ss_snapshot_get_restore_status(&only, nullptr);
    return r == restoring && c == completed && only == restoring;
}
int main() {
    assert(is(false, false));               // cold boot
    g_was_restore_launch = true;
    assert(is(true, false));                // the restore is running
    g_restore_completed = true;
    assert(is(false, true));                // the Mac runs again
}
"""
        with tempfile.TemporaryDirectory() as td:
            subprocess.run([*_cxx(), "-std=c++17", "-x", "c++", "-", "-o", "status"],
                           cwd=td, input=harness, text=True, check=True, timeout=60)
            subprocess.run(["./status"], cwd=td, check=True, timeout=60)

    def test_failed_xpram_save_refuses_snapshot_and_keeps_watchdog_dirty(self) -> None:
        # Exercise the production flush and checkpoint against a real failed write,
        # without requiring a booted VM or relying on permissions under root.
        rt = SNAPSHOT_RT_CPP.read_text(encoding="utf-8")
        unix = (SNAPSHOT_RT_CPP.parent / "xpram_unix.cpp").read_text(encoding="utf-8")
        start = rt.index("if (!SysFlushAll())", rt.index("static bool SaveSnapshotInternal("))
        end = rt.index("const uint64_t emu_base_u", start)
        harness = r"""
#include <atomic>
#include <cassert>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
using std::string;
using uint8 = unsigned char;
#define POWERPC_ROM 1
#include "xpram.h"
uint8 XPRAM[XPRAM_SIZE], checkpoint[XPRAM_SIZE];
struct Machine { bool FlushWritableStorage() { return true; } } machine;
struct Host {
    Machine *newworld_machine = &machine;
    uint8 *last_xpram = checkpoint;
    size_t last_xpram_size = sizeof checkpoint;
} g_host;
bool SysFlushAll() { return true; }
""" + extract_brace_block(unix, "static bool write_xpram_file(") + r"""
bool SaveXPRAM() { return write_xpram_file("vm/nvram"); }
string error;
bool before_capture() {
    auto fail = [](const string &reason) { error = reason; return false; };
""" + rt[start:end] + r"""
    return true;
}
int main() {
    XPRAM[5] = '*';
    assert(!before_capture());
    assert(error.find("XPRAM") != string::npos);
    assert(checkpoint[5] == 0);
    assert(mkdir("vm", 0700) == 0);
    assert(before_capture());
    assert(!memcmp(checkpoint, XPRAM, XPRAM_SIZE));
}
"""
        with tempfile.TemporaryDirectory() as td:
            subprocess.run([*_cxx(), "-std=c++17", "-I", str(SRC_INCLUDE),
                            "-x", "c++", "-", "-o", "flush"],
                           cwd=td, input=harness, text=True, check=True, timeout=60)
            subprocess.run(["./flush"], cwd=td, check=True, timeout=30)
            self.assertEqual((Path(td) / "vm/nvram").read_bytes(), bytes(5) + b"*" + bytes(8192 - 6))

    def test_emul_op_header_and_runtime_restore_ordering(self) -> None:
        header = EMUL_OP_H.read_text(encoding="utf-8")
        self.assertIn('extern "C" void ns_emul_op_on_snapshot_restore(bool desktop_ready);', header)

        rt = SNAPSHOT_RT_CPP.read_text(encoding="utf-8")
        restore_idx = rt.index("ns_emul_op_on_snapshot_restore(clocks_hdr.guest_desktop_ready);")
        park_resave_idx = rt.index("if (!g_cfg.park_and_resave_dir.empty())")
        self.assertLess(
            restore_idx,
            park_resave_idx,
            "ns_emul_op_on_snapshot_restore must run before NS_RESTORE_PARK_AND_RESAVE",
        )

        # MCP tools may use the Mac from this store on, so everything they reach must be up.
        done = "g_restore_completed.store(true"
        self.assertEqual(rt.count(done), 1)
        for earlier in ("guest_clock_unsuspend_after_restore();", "!g_host.start_post_restore_runtime()",
                        "ns_guest_agent_on_snapshot_restore();"):
            self.assertLess(rt.rindex(earlier), rt.index(done), earlier)

        emul_src = EMUL_OP_CPP.read_text(encoding="utf-8")
        idle_block = extract_brace_block(emul_src, "static void ns_idle_time_service(uint32 caller_a5)")
        self.assertIn("const bool ready_emitted = g_ready_emitted;", idle_block)
        self.assertIn("ui_introspect_service(ready_emitted ? ns_process_census::guest_census : nullptr,", idle_block)
        self.assertIn(
            "ns_ui_snapshot_mailbox_service_idle(ready_emitted ? ns_process_census::guest_census : nullptr,",
            idle_block,
        )

    def test_cpp_round_trip_clocks_v1_v2_and_emul_op_restore(self) -> None:
        emul_src = EMUL_OP_CPP.read_text(encoding="utf-8")
        rt_src = SNAPSHOT_RT_CPP.read_text(encoding="utf-8")

        fn_desktop_ready = extract_brace_block(emul_src, "bool EmulOpGuestDesktopReady(void)")
        fn_on_restore = extract_brace_block(emul_src, "void ns_emul_op_on_snapshot_restore(bool desktop_ready)")
        fn_serialize = extract_brace_block(rt_src, "static bool SerializeClocksSection(")
        st_header = extract_brace_block(rt_src, "struct DecodedClocksHeader")
        fn_peek = extract_brace_block(rt_src, "static bool PeekClocksHeader(")

        harness = f"""
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "device_state_codec.h"

struct TlvSection {{
    uint32_t tag = 0;
    std::vector<uint8_t> payload;
}};

struct VirtClockStub {{
    bool SaveState(DeviceStateWriter &) {{ return true; }}
}};
struct GuestClockStub {{
    bool SaveState(DeviceStateWriter &) {{ return true; }}
}};
struct HostStub {{
    VirtClockStub *virt_clock = nullptr;
    GuestClockStub *guest_clock = nullptr;
    bool (*guest_clock_armed)() = nullptr;
}} g_host;

static bool VirtClockReady(VirtClockStub *) {{ return false; }}
static int TimerGetRtcMode(void) {{ return 1; }}
static bool TimerRtcSnapshot(int *m, uint32_t *t, uint32_t *h) {{
    *m = 1;
    *t = 0x12345678u;
    *h = 0u;
    return true;
}}

static bool g_rpc_ready_called = false;
static bool g_rpc_ready_value = false;
static void stub_rpc_set_guest_ready(bool ready) {{
    g_rpc_ready_called = true;
    g_rpc_ready_value = ready;
}}
static void (*ns_rpc_set_guest_ready)(bool) = stub_rpc_set_guest_ready;

struct UnclassicStub {{
    unsigned resets = 0;
    void reset() {{ ++resets; }}
}} unclassic;

// Extracted state latches from emul_op.cpp
static volatile bool g_boot_idle_emitted = false;
static bool g_boot_emitted = false, g_ready_emitted = false, g_finder_seen = false;
static std::atomic<bool> g_guest_desktop_ready{{false}};
static uint32_t g_settled_since = 99, g_last_app_emit = 99;
static char g_last_app[32] = "SimpleText", g_last_title[64] = "Untitled";
static int g_last_modal = 1;

{fn_desktop_ready}

{fn_on_restore}

{fn_serialize}

{st_header}

{fn_peek}

int main() {{
    // 1. Backward-compatible kClocks v1 decodes with guest_desktop_ready == true.
    {{
        DeviceStateWriter w;
        assert(w.WriteU32(1u));
        assert(w.WriteU32(2297u));
        assert(w.WriteU32(0xDEAD1234u));
        assert(w.WriteU32(1u));
        assert(w.WriteU32(0xDEAD1234u));
        assert(w.WriteU64(5000000ull));
        assert(w.WriteBool(false));
        assert(w.WriteBool(false)); // gclk_armed=false

        TlvSection sec;
        sec.payload = w.Data();
        DecodedClocksHeader hdr;
        std::string err;
        assert(PeekClocksHeader(sec, &hdr, &err));
        assert(hdr.ticks_16a == 2297u);
        assert(hdr.guest_desktop_ready == true);
    }}

    // 2. kClocks v2 persists guest_desktop_ready == true and restores all idle latches
    //    even before Finder re-dwells (e.g. SimpleText frontmost).
    {{
        ns_emul_op_on_snapshot_restore(true);
        assert(unclassic.resets == 1u);
        assert(EmulOpGuestDesktopReady() == true);
        assert(g_ready_emitted == true);
        assert(g_finder_seen == true);
        assert(g_boot_emitted == true);
        assert(g_boot_idle_emitted == true);
        assert(g_settled_since == 0);
        assert(g_last_app[0] == '\\0');
        assert(g_last_title[0] == '\\0');
        assert(g_last_modal == -1);
        assert(g_rpc_ready_called && g_rpc_ready_value == true);

        std::vector<uint8_t> payload;
        std::string err;
        assert(SerializeClocksSection(4321u, 0xCAFEBABEu, 9000ull, &payload, &err));

        // Simulate fresh process restore with zero latches initialized.
        g_boot_idle_emitted = false;
        g_boot_emitted = g_finder_seen = g_ready_emitted = false;
        g_guest_desktop_ready.store(false, std::memory_order_release);
        g_rpc_ready_called = false;
        g_rpc_ready_value = false;

        TlvSection sec;
        sec.payload = payload;
        DecodedClocksHeader hdr;
        assert(PeekClocksHeader(sec, &hdr, &err));
        assert(hdr.ticks_16a == 4321u);
        assert(hdr.guest_desktop_ready == true);

        ns_emul_op_on_snapshot_restore(hdr.guest_desktop_ready);
        assert(unclassic.resets == 2u);
        assert(EmulOpGuestDesktopReady() == true);
        assert(g_ready_emitted == true);
        assert(g_rpc_ready_called && g_rpc_ready_value == true);
    }}

    // 3. kClocks v2 preserves guest_desktop_ready == false when saved before [READY].
    {{
        ns_emul_op_on_snapshot_restore(false);
        assert(unclassic.resets == 3u);
        assert(EmulOpGuestDesktopReady() == false);
        assert(g_ready_emitted == false);
        assert(g_rpc_ready_called && g_rpc_ready_value == false);

        std::vector<uint8_t> payload;
        std::string err;
        assert(SerializeClocksSection(120u, 0x11223344u, 100ull, &payload, &err));

        // Simulate opposite prior value so false must actively override it.
        ns_emul_op_on_snapshot_restore(true);
        assert(unclassic.resets == 4u);
        TlvSection sec;
        sec.payload = payload;
        DecodedClocksHeader hdr;
        assert(PeekClocksHeader(sec, &hdr, &err));
        assert(hdr.guest_desktop_ready == false);

        ns_emul_op_on_snapshot_restore(hdr.guest_desktop_ready);
        assert(unclassic.resets == 5u);
        assert(EmulOpGuestDesktopReady() == false);
        assert(g_ready_emitted == false);
        assert(g_rpc_ready_called && g_rpc_ready_value == false);
    }}

    return 0;
}}
"""
        with tempfile.TemporaryDirectory(prefix="ss-snap-ui-ready-") as td:
            td_path = Path(td)
            cpp_path = td_path / "test_restore_ui_ready.cpp"
            bin_path = td_path / "test_restore_ui_ready"
            cpp_path.write_text(harness, encoding="utf-8")

            cmd = [
                *_cxx(),
                "-std=c++17",
                "-O2",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-I", str(SRC_INCLUDE),
                str(cpp_path),
                "-o", str(bin_path),
            ]
            comp = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
            self.assertEqual(
                comp.returncode, 0,
                f"compile failed:\n{comp.stdout}\n{comp.stderr}",
            )
            run = subprocess.run([str(bin_path)], capture_output=True, text=True, timeout=30)
            self.assertEqual(
                run.returncode, 0,
                f"test binary failed:\n{run.stdout}\n{run.stderr}",
            )
            self.assertIn("[DESKTOP-RESTORED] guest_desktop_ready=1", run.stderr)
            self.assertNotIn("[READY]", run.stderr)


if __name__ == "__main__":
    unittest.main()
