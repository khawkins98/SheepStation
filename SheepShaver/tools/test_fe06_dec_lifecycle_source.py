#!/usr/bin/env python3
"""Static firewall for the passive FE06-owned DEC lifecycle census."""

from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
VC = (ROOT / "src/machine/virt_clock.cpp").read_text()
CPU = (ROOT / "src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp").read_text()
MAIN = (ROOT / "src/Unix/main_unix.cpp").read_text()

assert 'strcmp(e, "1") == 0' in CPU
assert "ns_fe06_dec_lifecycle_resolve();" in CPU
entry = CPU[CPU.index("s_c5_fe06_helper_receipt.accept_entry"):
            CPU.index("s_c5_fe06_helper_receipt.accept_return")]
assert "VirtClockDECLifecycleAuthenticate" in entry
assert "VirtClockDECLifecycleNoteFE06Return" in CPU
assert "VirtClockDECLifecycleNoteProviderResume" in CPU

for name in ("dec_lifecycle_note_write_locked", "dec_latch_condition_locked",
             "VirtClockDECLifecycleNoteKick", "VirtClockDECLifecycleNoteHandle"):
    body = VC[VC.index(name):]
    body = body[:body.index("\n}") + 2]
    for forbidden in ("fprintf", "malloc", "calloc", "realloc", "sleep(",
                      "usleep(", "WriteMac", "ReadMac", "TriggerInterrupt"):
        assert forbidden not in body, (name, forbidden)

assert "if (!dec_lifecycle_on(c))" in VC
assert "Preserve the original default-off machine path exactly" in VC
assert "VIRT_CLOCK_DEC_LIFECYCLE_CAP = 64" in (
    ROOT / "src/include/virt_clock.h").read_text()
for field in ("write_seq", "latch_seq", "kick_seq", "handle_seq",
              "delivery_seq", "clear_seq", "provider_resume_pc"):
    assert field in VC or field in (ROOT / "src/include/virt_clock.h").read_text()
assert "lifecycle-verdict=%s edge-verdict=%s" in VC
assert "s.provider_resume_seq >= s.fe06_return_seq" in VC
assert "r.delivery_seq < s.provider_resume_seq" in VC
assert "ledger-guest-read=0" in VC and "ledger-guest-write=0" in VC

arm = MAIN[MAIN.index("static void vclk_dec_arm"):
           MAIN.index("static void vclk_dump_stats_atexit")]
assert "const bool dec_fired = VirtClockDECExpire" in arm
assert "if (MachineProfileIsNewWorld() && VirtClockDECPending(&g_virt_clock))" in arm
assert "const bool owned_kick = dec_fired" in arm
assert arm.index("VirtClockDECLifecycleNoteKick(&g_virt_clock, gen, false)") < \
       arm.index("TriggerInterrupt();") < \
       arm.index("VirtClockDECLifecycleNoteKick(&g_virt_clock, gen, true)")

# Ledger calls are admitted only from normal execute/pump paths, never from the
# SIGUSR2 handler body itself.
signal_body = MAIN[MAIN.index("void sigusr2_handler(int sig"):]
signal_body = signal_body[:signal_body.index("\n}") + 2]
assert "DECLifecycle" not in signal_body

print("fe06-dec-lifecycle-source: PASS")
