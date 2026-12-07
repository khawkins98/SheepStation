#!/usr/bin/env python3
"""Structural firewall for the debug-only WindowList path."""
from pathlib import Path

src = (Path(__file__).parents[1] / "src" / "disk_repair.cpp").read_text()
begin = src.index("void disk_repair_service(void)")
end = src.index("\n}", begin) + 2
body = src[begin:end]

debug_branch = body.index("policy == REPAIR_SERVICE_DEBUG_ONLY")
debug_observe = body.index("disk_repair_find_confirmable_dialog_impl(false);", debug_branch)
debug_return = body.index("return;", debug_observe)
state_machine = body.index("switch (s_state)")
key_down = body.index("ADBKeyDown(0x24)")
key_up = body.index("ADBKeyUp(0x24)")

assert debug_branch < debug_observe < debug_return < state_machine < key_down < key_up
assert "repair_service_policy(" in body
assert "disk_repair_enabled(), disk_repair_ext_ok_enabled(), repair_debug_enabled()" in body
# The input-enabled route must still fall through to the existing state machine;
# only the explicit debug-only policy gets the early return above.
assert body.count("policy == REPAIR_SERVICE_DEBUG_ONLY") == 1
assert "policy == REPAIR_SERVICE_CONFIRM" not in body

detector_begin = src.index("static uint32 disk_repair_find_confirmable_dialog_impl(bool allow_phase_start)")
detector_end = src.index("\n}\n\nuint32 disk_repair_find_confirmable_dialog", detector_begin) + 2
detector = src[detector_begin:detector_end]
phase_guard = detector.index("if (allow_phase_start)")
phase_start = detector.index("repair_phase_start_if_identity(text);")
assert phase_guard < phase_start
assert "return disk_repair_find_confirmable_dialog_impl(true);" in src
print("test_disk_repair_debug_source: PASS")
