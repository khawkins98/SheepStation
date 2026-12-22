#!/usr/bin/env python3
"""#2582: Quit() takes the exit RAM image before any guest-pointer-following diagnostic.

T-8 (2026-10-20) faulted in [HWINFO-VEC] inside mmio_dump_stats_atexit(), which Quit()
called before ns_exit_ramdump_now(), so the run lost its NS_EXIT_RAMDUMP image. The image
must come first, and [HWINFO-VEC] must go through the guarded printer, not raw reads.
"""

from pathlib import Path
import re
import unittest


ROOT = Path(__file__).resolve().parents[1]
MAIN = (ROOT / "src/Unix/unix_lifecycle.cpp").read_text()
NW_WIRING = (ROOT / "src/Unix/newworld_bus_wiring.cpp").read_text()


def quit_body() -> str:
    start = MAIN.index("void Quit(void)\n{")
    return MAIN[start:MAIN.index("\n}\n", start)]


class ExitRamdumpOrderTest(unittest.TestCase):
    def test_ramdump_precedes_guest_reading_diagnostics(self):
        body = quit_body()
        ramdump = body.index("ns_exit_ramdump_now();")
        receipt = body.index('ns_power_receipt_at_exit("quit");')
        self.assertLess(receipt, ramdump, "power receipt describes the same state as the image")
        for later in ("VideoNativeDriverPrepareShutdown();", "mmio_dump_stats_atexit();"):
            self.assertLess(ramdump, body.index(later), later)
        # ...and still before guest RAM is released (#1653).
        self.assertLess(ramdump, body.index("vm_mac_release(RAMBase, RAMSize);"))

    def test_hwinfo_vec_uses_the_guarded_printer(self):
        start = NW_WIRING.index("void mmio_dump_stats_atexit(void)")
        body = NW_WIRING[start:NW_WIRING.index("\nstatic bool adb_tail_trace_enabled", start)]
        self.assertIn("ns_diag_dump_hwinfo_vectors(stderr, vlt, vmt, ns_diag_guest_reader());", body)
        self.assertIn("ns_diag_guest_readable(hwinfo_rec, 0x78)", body)
        # No raw dereference of the guest-supplied table pointers survives.
        self.assertIsNone(re.search(r"ReadMac\w+\(\s*(vlt|vmt)\s*\+", body))


if __name__ == "__main__":
    unittest.main()
