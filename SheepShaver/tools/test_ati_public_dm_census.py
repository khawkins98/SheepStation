#!/usr/bin/env python3
"""Static contract checks for the authentic ATI public-DM/NDRV join."""

from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
SOURCE = (ROOT / "src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp").read_text()


def require(fragment: str, purpose: str) -> None:
    if fragment not in SOURCE:
        raise AssertionError(f"missing {purpose}: {fragment}")


checks = [
    ("NS_M18_ATI_PUBLIC_DM_CENSUS=1 requires NS_M18_ATI_MODE_CENSUS=1",
     "positive-control dependency"),
    ("enum { ATI_PUBLIC_DM_MAX = 32 }", "bounded retention"),
    ("block_pc != 0x5000dfa2u", "established A-trap dispatcher seam"),
    ("trap_word != 0xabebu", "DisplayDispatch trap identity"),
    ("(r->gpr[8] & 0xffffu) != 0x0a11u", "DMSetDisplayMode selector"),
    ("VideoGetDMProbeSnapshot(&host)", "host-probe exclusion"),
    ("sp + 24u, &e.public_id", "public display-mode argument"),
    ("sp + 20u, &e.depth_ptr", "public depth pointer argument"),
    ("e.joined_entry && e.joined_return", "same-transaction NDRV join"),
    ("INVALID -- missing same-transaction NDRV join", "fail-closed verdict"),
]

for fragment, purpose in checks:
    require(fragment, purpose)

print(f"PASS: ATI public-DM census source contract ({len(checks)}/{len(checks)})")
