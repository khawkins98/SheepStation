#!/usr/bin/env python3
from pathlib import Path

root = Path(__file__).resolve().parents[1]
cpu = (root / "src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp").read_text()
runtime = (root / "src/kpx_cpu/src/cpu/ppc/ijit_68k_owner_runtime.cpp").read_text()
jit = (root / "src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit.cpp").read_text()
unix_make = (root / "src/Unix/Makefile.in").read_text()
top_make = (root / "Makefile").read_text()

assert 'strcmp(v, "calibrate") == 0' in runtime
assert "NS_M18_IJIT_OWNER" not in jit
assert "instruction_fetch_valid=0" in cpu
assert "execution_authority=none semantic_ea=none" in cpu
assert "ijit_owner_exact ? 0 : ppc_jit_aarch64_lookup_fast" in cpu
assert "if (!ijit_owner_exact && !fn && ppc_jit_aarch64_compile" in cpu
assert cpu.count("ns_m18_ijit_owner_pre(regs_ptr()") == 2
assert cpu.count("ns_m18_ijit_owner_post(regs_ptr()") == 2
assert "classify(" not in runtime
for pc in ("0x6806d88c", "0x68070000", "0x6807782c", "0x680781ac"):
    assert pc in runtime
assert "NS_EXIT_DUMP(ns_m18_ijit_owner_dump)" in cpu
assert "IJIT_OWNER_SRCS = ../kpx_cpu/src/cpu/ppc/ijit_68k_owner_runtime.cpp" in unix_make
assert "$(IJIT_OWNER_SRCS)" in unix_make
assert "ijit-runtime-link-audit" in top_make
assert "obj/ijit_68k_owner_runtime.o" in top_make
print("ijit owner runtime source audit: ok")
