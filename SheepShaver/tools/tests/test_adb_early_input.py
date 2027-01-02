#!/usr/bin/env python3
"""Input that reaches a NewWorld Mac before Mac OS has set up ADB.

A key or a click about 3 s after the start raised INTFLAG_ADB. Nothing in a NewWorld Mac reads
that flag, but the external interrupt it makes arrived while the ROM set up ADB, and the start
stood still for good (black screen). Such input now waits in the hardware queues, without an
interrupt, until Mac OS polls. Input that comes over RPC before ADBInit() is dropped.

This compiles the whole production adb.cpp with small stand-ins for the guest, and runs it with
the production sync half of nw_adb_bridge_service() and the production bring-up lines. It shows
what is raised, kept and handed on. It does not show that Mac OS starts: that needs a guest.
"""
from __future__ import annotations

import os
from pathlib import Path
import shlex
import shutil
import subprocess
import tempfile
import unittest

SRC = Path(__file__).resolve().parents[2] / "src"
ADB = (SRC / "adb.cpp").read_text(encoding="utf-8")
WIRING = (SRC / "Unix/newworld_bus_wiring.cpp").read_text(encoding="utf-8")


def between(source: str, start: str, end: str, after: str = "") -> str:
    at = source.index(start, source.index(after) if after else 0)
    return source[at:source.index(end, at)]


SERVICE = "void nw_adb_bridge_service(bool do_sync, bool do_poll, bool restoring)\n{"
SYNC = (between(WIRING, "\tuint8_t keyboard_addr = 0", "\tCudaADBBridgeTick tick", SERVICE)
        + between(WIRING, "\tif (do_sync) {", "\n}", SERVICE))
BRINGUP = between(WIRING, "\t\tconst bool hle_bridge =", "\t\tns_newworld_configure_core(")
RESTART = between(WIRING, "\tbridge_known = bridge_was_ready = false;", "\treturn",
                  "bool newworld_bus_wiring_reset_for_restart(void)")

STUBS = r"""
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <pthread.h>
typedef uint8_t uint8; typedef uint16_t uint16; typedef int16_t int16; typedef uint32_t uint32;
typedef uint64_t uint64; typedef uint64_t uintptr;
struct M68kRegisters { uint32 d[8], a[8]; };
enum { INTFLAG_ADB = 64, M68K_RTS = 0x4e75 };
typedef pthread_mutex_t B2_mutex;
B2_mutex *B2_create_mutex(); void B2_delete_mutex(B2_mutex *);
void B2_lock_mutex(B2_mutex *); void B2_unlock_mutex(B2_mutex *);
int32_t PrefsFindInt32(const char *);
uint8 ReadMacInt8(uint32); uint16 ReadMacInt16(uint32); uint32 ReadMacInt32(uint32);
void WriteMacInt8(uint32, uint8); void WriteMacInt16(uint32, uint16); void WriteMacInt32(uint32, uint32);
void Execute68k(uint32, M68kRegisters *);
void SetInterruptFlag(uint32); void TriggerInterrupt();
#define D(x)
#define bug printf
#define BUILD_SHEEPSHAVER_PROCEDURE(p) const uint32 p = 0x9000; (void)p##_template
"""

HARNESS = r"""
#include "sysdeps.h"
#include "@ADB@"
#include <thread>
#include <vector>
#include <sched.h>
// Not assert(): an abort makes macOS write a crash report for every planted mistake.
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); _Exit(1); } } while (0)
uint64 ns_m18_natmem_emu_base = 0;
extern "C" void ns_m18_emu_write16(uint32, uint16) {}
extern "C" void ns_m18_emu_write8(uint32, uint8) {}
extern "C" unsigned long long ns_m18_cursor_sample_index(void) { return 0; }
extern "C" double ns_m18_uptime_s(void) { return 0; }
B2_mutex *B2_create_mutex() { auto *m = new B2_mutex; pthread_mutex_init(m, 0); return m; }
void B2_delete_mutex(B2_mutex *m) { delete m; }
void B2_lock_mutex(B2_mutex *m) { CHECK(m); pthread_mutex_lock(m); }
void B2_unlock_mutex(B2_mutex *m) { CHECK(m); pthread_mutex_unlock(m); }
static bool during_init = false;	// ADBInit() reads a setting: input in the middle of it
int32_t PrefsFindInt32(const char *) {
	if (during_init) { ADBKeyDown(9); ADBMouseDown(1); }
	return 5;
}
static uint8 ram[0x10000];
uint8 ReadMacInt8(uint32 a) { return ram[a & 0xffff]; }
uint16 ReadMacInt16(uint32 a) { return (uint16)(ReadMacInt8(a) << 8 | ReadMacInt8(a + 1)); }
uint32 ReadMacInt32(uint32 a) { return (uint32)ReadMacInt16(a) << 16 | ReadMacInt16(a + 2); }
void WriteMacInt8(uint32 a, uint8 v) { ram[a & 0xffff] = v; }
void WriteMacInt16(uint32 a, uint16 v) { WriteMacInt8(a, v >> 8); WriteMacInt8(a + 1, (uint8)v); }
void WriteMacInt32(uint32 a, uint32 v) { WriteMacInt16(a, v >> 16); WriteMacInt16(a + 2, (uint16)v); }
static std::atomic<int> raised{0};
static int handlers = 0;
void Execute68k(uint32, M68kRegisters *) { handlers++; }	// what ADBInterrupt() hands to the guest
void SetInterruptFlag(uint32 f) { CHECK(f == INTFLAG_ADB); raised++; }
void TriggerInterrupt() {}
extern "C" uint32_t ns_m18_bootstate_read32(uint32_t) { return 0x000f000f; }

static bool newworld = true, bridge_gate = true;
static bool MachineProfileIsNewWorld() { return newworld; }
static bool nw_adb_hle_bridge_enabled() { return bridge_gate; }
static bool bridge_known = false, bridge_was_ready = false;
static uint8_t bridge_keyboard_addr = 0, bridge_mouse_addr = 0;
static void tick(bool restoring = false) {	// the 60 Hz tick thread
	const bool do_sync = true; (void)restoring;
@SYNC@
}
static void power_on(bool nw = true, bool gate = true) {
	newworld = nw; bridge_gate = gate;
	{
@BRINGUP@
	(void)hle_bridge;
	}
	ADBInit();
}
static void restart() {	// ns_newworld_reset_machine(): tick and redraw threads stand still
	ADBResetForRestart();
@RESTART@
}

static void op(uint8 o, uint8 d1 = 0, uint8 d2 = 0) { uint8 data[9] = {2, d1, d2}; ADBOp(o, data); }
static void find_devices(bool tick_between = false) {	// what Mac OS sends to set up ADB
	op(0x00);
	op(0x2f); op(0x3f);					// Talk R3, both devices
	if (tick_between) { op(0x2b, 0x0f, 0xfe); tick(); op(0xfb, 0x02, 0xfe); }	// renumber
	tick();
	op(0x2c);						// the first ordinary command
}
static std::vector<int> poll_keys() {	// Talk R0 until the keyboard has nothing more
	std::vector<int> v; uint8 r[4];
	while (ADBHardwareInputTalk(false, r, 4)) v.push_back(r[0]);
	return v;
}
static std::vector<int> poll_buttons() {
	std::vector<int> v; uint8 r[4];
	while (ADBHardwareInputTalk(true, r, 4)) {
		CHECK((r[0] & 0x7f) == 0 && (r[1] & 0x7f) == 0);	// a button report, no jump
		v.push_back((r[0] & 0x80 ? 0 : 1) | (r[1] & 0x80 ? 0 : 2));
	}
	return v;
}
typedef std::vector<int> V;
#define UP 0x80
#define CASE(name) if (!strcmp(what, name))

int main(int, char **argv) {
	const char *what = argv[1];
	CASE("before") {	// RPC input before and in ADBInit(): there is no lock yet, nothing is taken
		ADBKeyDown(8); ADBKeyUp(8); ADBMouseDown(0); ADBMouseUp(0); ADBMouseMoved(5, 5);
		ADBSetRelMouseMode(true); ADBSetRelMouseMode(false);
		during_init = true; power_on(); during_init = false;
		CHECK(raised == 0);
		ADBKeyDown(1); find_devices(); tick();
		CHECK((poll_keys() == V{1}) && poll_buttons().empty() && raised == 0);
	}
	CASE("early") {		// Shift held, a tap, a click: one interrupt is one too many
		power_on();
		ADBKeyDown(0x38); ADBKeyDown(0); ADBKeyUp(0);
		ADBMouseDown(0); ADBMouseUp(0); ADBMouseDown(1);
		tick();
		CHECK(raised == 0);
		CHECK(poll_keys().empty() && poll_buttons().empty());	// Mac OS is not ready
		find_devices(); tick();
		CHECK((poll_keys() == V{0x38, 0, UP | 0}));
		CHECK((poll_buttons() == V{1, 0, 2}));
		tick(); find_devices(); tick();			// handed on once, never again
		CHECK(poll_keys().empty() && poll_buttons().empty());
		ADBKeyUp(0x38); ADBMouseUp(1);
		CHECK((poll_keys() == V{UP | 0x38}) && (poll_buttons() == V{0}));
		CHECK(raised == 0);
	}
	CASE("renumber") {	// a tick in the middle of the setup sees the bridge "disabled"
		power_on();
		ADBKeyDown(0x38); ADBMouseDown(0);
		find_devices(true); tick();
		CHECK((poll_keys() == V{0x38}) && (poll_buttons() == V{1}) && raised == 0);
	}
	CASE("reset") {		// Mac OS sets ADB up again later
		power_on(); find_devices(); tick();
		ADBKeyDown(1); op(0x00); tick();		// not polled yet, then a bus reset
		ADBKeyUp(1); ADBKeyDown(2);
		CHECK(raised == 0 && poll_keys().empty());
		find_devices(); tick();
		CHECK((poll_keys() == V{1, UP | 1, 2}));
	}
	CASE("restart") {
		power_on(); find_devices(); tick();
		ADBKeyDown(5); ADBMouseDown(0);			// belongs to the Mac that goes down
		restart();
		ADBKeyDown(0x38); ADBMouseDown(1);
		tick(); CHECK(raised == 0);
		find_devices(true); tick();
		CHECK((poll_keys() == V{0x38}) && (poll_buttons() == V{2}) && raised == 0);
		restart(); find_devices(); tick();
		CHECK(poll_keys().empty() && poll_buttons().empty());
	}
	CASE("restore") {	// a saved Mac goes on where it was: no old input, new input at once
		power_on();
		ADBKeyDown(5); ADBMouseDown(0);
		ADBRestoreHardwareInputBridge(2, 3); tick(true);
		CHECK(poll_keys().empty() && poll_buttons().empty());
		ADBKeyUp(5); ADBMouseUp(0); ADBKeyDown(6); ADBMouseDown(1);
		CHECK((poll_keys() == V{UP | 5, 6}) && (poll_buttons() == V{2}) && raised == 0);
	}
	CASE("motion") {	// captured and free movement before there is a pointer
		power_on();
		ADBMouseMoved(300, 300); ADBSetRelMouseMode(true);
		for (int i = 0; i < 100; i++) ADBMouseMoved(40, -40);
		CHECK(raised == 0);
		find_devices(); tick();
		CHECK(poll_buttons().empty());			// no jump when the pointer appears
		ADBMouseMoved(3, 4); uint8 r[4];
		CHECK(ADBHardwareInputTalk(true, r, 4) == 2 && raised == 0);
		CHECK((r[0] & 0x7f) == 4 && (r[1] & 0x7f) == 3);
	}
	CASE("flood") {		// more than the queue holds, and releases without their press
		power_on();
		uint8 held[128] = {}, guest[128] = {};
		ADBKeyUp(0x24);
		for (int i = 0; i < 500; i++) { const int k = i % 90; ADBKeyDown(k); held[k] = 1; }
		for (int k = 0; k < 89; k++) { ADBKeyUp(k); held[k] = 0; }
		for (int i = 0; i < 99; i++) { ADBMouseDown(0); ADBMouseUp(0); }
		find_devices(); tick();
		CHECK(raised == 0);
		for (int code : poll_keys()) guest[code & 0x7f] = !(code & UP);
		for (int k = 0; k < 89; k++) CHECK(guest[k] == held[k]);	// nothing stays pressed
		V b = poll_buttons(); CHECK(!b.empty() && b.back() == 0);
		ADBKeyDown(7); CHECK((poll_keys() == V{7}));
	}
	CASE("other") {		// OldWorld, New Classic, and the bridge switched off: as before
		for (int gate = 0; gate < 2; gate++) {
			raised = 0; handlers = 0;
			if (gate) power_on(true, false); else power_on(false, true);
			ADBKeyDown(1); ADBKeyUp(1); ADBMouseDown(0); ADBMouseUp(0); ADBMouseMoved(5 + gate, 5);
			CHECK(raised == 5);
			tick(); find_devices(); tick();
			ADBKeyDown(2); CHECK(raised == 6);
			CHECK(poll_keys().empty() && poll_buttons().empty());
			WriteMacInt32(0xcf8, 0x2000); WriteMacInt16(0x2000 + 4, 0);
			ADBInterrupt(); CHECK(handlers == 6);	// 3 key edges, 2 button edges, 1 move
		}
	}
	CASE("threads") {	// the sign comes while a key arrives: nothing stays behind
		for (int round = 0; round < 200; round++) {
			power_on(); restart(); ADBSetHardwareInputMode(false);
			std::atomic<bool> go{false}; const int n = 20;
			std::thread window([&] { while (!go) sched_yield();
				for (int i = 0; i < n; i++) { ADBKeyDown(i); ADBKeyUp(i); ADBMouseDown(0); ADBMouseUp(0); } });
			go = true; for (int i = 0; i < round % 7; i++) sched_yield();
			find_devices(round & 1); tick();
			V got = poll_keys();
			window.join(); tick();
			for (int k : poll_keys()) got.push_back(k);
			CHECK((int)got.size() == 2 * n && raised == 0);
			for (int i = 0; i < n; i++) CHECK(got[2 * i] == i && got[2 * i + 1] == (UP | i));
			V b = poll_buttons(); CHECK(!b.empty() && b.back() == 0);
		}
	}
	puts("PASS"); return 0;
}
"""
CASES = ("before", "early", "renumber", "reset", "restart", "restore", "motion", "flood", "other", "threads")


class EarlyInputTests(unittest.TestCase):
    def build(self, folder: Path, adb: str = ADB, bringup: str = BRINGUP) -> Path:
        for name in ("cpu_emulation", "emul_op", "main", "prefs", "video", "thunks", "debug"):
            (folder / f"{name}.h").write_text("#pragma once\n")
        (folder / "sysdeps.h").write_text(STUBS)
        (folder / "adb_under_test.cpp").write_text(adb)
        text = HARNESS
        for mark, value in (("ADB", "adb_under_test.cpp"), ("SYNC", SYNC), ("BRINGUP", bringup),
                            ("RESTART", RESTART)):
            text = text.replace(f"@{mark}@", value)
        (folder / "test.cpp").write_text(text)
        cxx = shlex.split(os.environ.get("CXX", "")) or [shutil.which("c++") or "c++"]
        run = subprocess.run([*cxx, "-std=c++17", "-DPOWERPC_ROM=1", "-Wno-unused", "-pthread",
                              "-I", str(folder), "-I", str(SRC / "include"), "-I", str(SRC),
                              str(folder / "test.cpp"), "-o", str(folder / "test")],
                             capture_output=True, text=True, timeout=180)
        self.assertEqual(run.returncode, 0, run.stderr[-3000:])
        return folder / "test"

    def failing(self, binary: Path) -> set[str]:
        """The cases that fail; the emulator's own lines are shown only for a failure."""
        bad = set()
        for case in CASES:
            run = subprocess.run([str(binary), case], capture_output=True, text=True, timeout=60)
            if run.returncode or not run.stdout.endswith("PASS\n"):
                bad.add(case)
                self.said = f"{case}: {run.stderr[-600:]}"
        return bad

    def test_early_input_waits_without_an_interrupt(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            self.assertEqual(self.failing(self.build(Path(folder))), set(), getattr(self, "said", ""))

    def test_planted_mistakes_are_caught(self) -> None:
        polled = "if (hw_input_mode || adb_input_polled) {"
        empties = "\thw_key_reset_queue();\n\thw_key_drop_owed_on_reset();\n"
        mode = "void ADBSetHardwareInputMode(bool enabled)\n{\n"
        restore = between(ADB, "void ADBRestoreHardwareInputBridge(", "\n}")
        reset = between(ADB, "void ADBResetForRestart(void)\n{", "\n}")
        ready = "\t\t\thle_input_bridge_ready = true;\n"
        declare = "ADBSetInputPolled(hle_bridge);"
        guard = "\tif (!mouse_lock)\n\t\treturn;\n\tB2_lock_mutex(mouse_lock);\n"
        click = "void ADBMouseDown(int button)\n{\n"
        publish = "\tmouse_lock = lock;\t// last: from here on other threads may bring input\n"
        create = "\tB2_mutex *const lock = B2_create_mutex();\n"
        setting = "\tm_keyboard_type = (uint8)PrefsFindInt32("
        mistakes = {
            "a click before ADBInit() uses the missing lock": (
                ADB.replace(click + guard, click + "\tB2_lock_mutex(mouse_lock);\n"), BRINGUP,
                {"before"}),
            "the lock is there before ADBInit() is done": (
                ADB.replace(publish, "").replace(create, "").replace(
                    setting, create + publish + setting), BRINGUP, {"before"}),
            "the fault itself": (ADB, BRINGUP.replace(declare, ""), {"early", "threads"}),
            "only keys wait, a click still interrupts": (
                ADB.replace(polled + "\n\t\tif (button", "if (hw_input_mode) {\n\t\tif (button"),
                BRINGUP, {"early"}),
            "captured movement still interrupts": (
                ADB.replace("if (adb_input_polled) {", "if (false) {"), BRINGUP, {"motion"}),
            "the queue is emptied when Mac OS is ready": (
                ADB.replace(mode, mode + empties), BRINGUP, {"early", "restart"}),
            "an interrupt when Mac OS is ready": (
                ADB.replace(ready, ready + "\t\t\tSetInterruptFlag(INTFLAG_ADB);\n"), BRINGUP,
                {"early"}),
            "every machine waits for the sign": (
                ADB, BRINGUP.replace(declare, "ADBSetInputPolled(true);"), {"other"}),
            "a restart keeps old keys": (
                ADB.replace(reset, reset.replace(empties, "")), BRINGUP, {"restart"}),
            "a restored Mac gets old keys": (
                ADB.replace(restore, restore.replace(empties, "")), BRINGUP, {"restore"}),
        }
        for name, (adb, bringup, expected) in mistakes.items():
            with self.subTest(name), tempfile.TemporaryDirectory() as folder:
                self.assertTrue(adb != ADB or bringup != BRINGUP, "the mistake was not planted")
                self.assertLessEqual(expected, self.failing(self.build(Path(folder), adb, bringup)))


if __name__ == "__main__":
    unittest.main()
