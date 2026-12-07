#!/usr/bin/env python3
"""Source contract for the read-only #331 packet/MainDevice PixMap join."""

from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]
MAIN = (ROOT / "SheepShaver/src/Unix/main_unix.cpp").read_text()
HARNESS = (ROOT / "SheepShaver/tools/ss-rage128ps-game-census.py").read_text()
START = MAIN.index("static void ati_repaint_paint_decision(")
END = MAIN.index("static void ati_repaint_ledger_report", START)
PROBE = MAIN[START:END]
REPORT_START = MAIN.index("static void ati_packet_pixmap_owner_report")
REPORT_END = MAIN.index("static bool ns_ati_rage128_mmio_on", REPORT_START)
REPORT = MAIN[REPORT_START:REPORT_END]


def require(text: str, needle: str, why: str) -> None:
    if needle not in text:
        raise AssertionError(f"missing {why}: {needle}")


require(MAIN, 'MachineEnvFlag("NS_M18_RAGE128PS_PACKET_PIXMAP_OWNER")',
        "default-off owner gate")
require(HARNESS, '"NS_M18_RAGE128PS_PACKET_PIXMAP_OWNER"',
        "explicit census child overlay")
for word in ("0xc0039100u", "0x72f036d0u", "0x00ddddddu",
             "0x005e0079u", "0x00610206u"):
    require(PROBE, word, "exact authenticated five-word paint identity")
require(PROBE, "ReadMacInt32(0x08a4u)", "MainDevice low-memory root")
require(PROBE, "ReadMacInt32(gdevice + 0x16u)", "GDevice gdPMap handle")
require(PROBE, "ReadMacInt32(pixmap_handle)", "PixMap master pointer")
require(PROBE, "ram_range(pixmap, 50u)", "complete PixMap range guard")
require(PROBE, "PCI_ATI_DISPLAY_APER1_BASE +", "packet destination aperture")
require(PROBE, "event->default_pitch * 8u * 4u", "32-bit pitch derivation")
require(PROBE, "(row_raw & 0x8000u) != 0u", "PixMap rowBytes identity bit")
for field in ("pixel_type == 16u", "pixel_size == 32u",
              "cmp_count == 3u", "cmp_size == 8u"):
    require(PROBE, field, "direct xRGB PixMap format")
require(PROBE, "top <= rect_top", "rectangle bounds containment")
require(PROBE, "bottom >= rect_bottom", "rectangle bounds containment")
require(PROBE, "owner_match = surface_match && format_match",
        "surface and format owner predicate")
require(REPORT, "ati_packet_pixmap_owner_changes == 0u",
        "single stable owner object")
require(REPORT, "ati_packet_pixmap_owner_config_valid",
        "exact Rage128Ps execution configuration gate")
require(REPORT, 'relation=%s', "fail-closed relation verdict")
if "WriteMac" in PROBE or "vm_write" in PROBE:
    raise AssertionError("packet/PixMap owner probe is not read-only")

# The authenticated cell lies in the packet rectangle under the independently
# authored default destination state; this guards the pitch-unit arithmetic.
cell = 0x82043B78
base = 0x82000000 + 0x8000
row_bytes = 0x50 * 8 * 4
relative = cell - base
y, byte_x = divmod(relative, row_bytes)
assert (byte_x // 4, y) == (350, 95)
assert 121 <= byte_x // 4 < 518 and 94 <= y < 97

print("PASS: Rage128Ps packet/PixMap owner source contract")
