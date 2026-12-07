#!/usr/bin/env python3
"""Source contract for the NewSheep low-memory boot ladder."""

from pathlib import Path

src = (Path(__file__).parents[1] / "src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp").read_text()

assert 'getenv("NS_M18_BOOT_LADDER")' in src
assert "MachineProfileIsNewWorld() && PagedMmuEnabled()" in src
assert src.count("ns_boot_ladder_check_periodic(now);") == 2
assert "ns_boot_ladder_check_periodic(jit_elapsed_s());" in src
assert "ns_boot_ladder_rd32(0x016au)" in src  # unaligned, crosses words
assert "ns_boot_ladder_rd16(0x0210u)" in src  # word, not high half of a long
assert "ns_boot_ladder_rd32(0x0352u)" in src  # unaligned, crosses words
assert "ns_boot_ladder_rd32(0x0064u)" in src
assert "ns_boot_ladder_rd32(0x06e4u)" in src
assert "const bool readable = ns_m18_natmem_emu_base != 0" in src
assert "s_boot_ladder.cadence_due(elapsed_s)" in src
assert "s_boot_ladder.admit_line(log_changed)" in src
assert '"[BOOT-LADDER] ARMED view=68k-lowmem cadence=1s "' in src
assert "(void)ns_boot_ladder_enabled();" in src
assert "(changed & ~NS_BOOT_LADDER_TICKS)" in src
assert "ns_boot_ladder_sanitize_pascal" in src
assert "vm_write" not in src[src.index("static void ns_boot_ladder_summary"):src.index("static void ns_boot_ladder_check_periodic") + 3000]

print("boot-ladder-source: PASS")
