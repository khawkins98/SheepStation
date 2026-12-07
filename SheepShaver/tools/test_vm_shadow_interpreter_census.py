#!/usr/bin/env python3
"""Fail closed if a PPC interpreter data family bypasses the VM-shadow resolver."""

from pathlib import Path
import re
import sys

SOURCE = Path(__file__).parents[1] / "src/kpx_cpu/src/cpu/ppc/ppc-execute.cpp"
text = SOURCE.read_text()


def body(name: str) -> str:
    match = re.search(r"\b(?:powerpc_cpu::)?" + re.escape(name) + r"\s*\([^;]*?\)\s*\{", text)
    if not match:
        raise AssertionError(f"missing function {name}")
    start = match.end() - 1
    depth = 0
    for pos in range(start, len(text)):
        if text[pos] == "{":
            depth += 1
        elif text[pos] == "}":
            depth -= 1
            if depth == 0:
                return text[start : pos + 1]
    raise AssertionError(f"unterminated function {name}")


families = {
    "execute_loadstore": "ppc_data_",
    "execute_loadstore_multiple": "ppc_data_",
    "execute_fp_loadstore": "ppc_data_",
    "execute_load_string": "ppc_data_",
    "execute_store_string": "ppc_data_",
    "execute_lwarx": "ppc_data_",
    "execute_stwcx": "ppc_data_",
    "execute_dcbz": "ppc_data_zero_cache_line",
    "execute_vector_load": "ppc_data_",
    "execute_vector_store": "ppc_data_",
}

raw = re.compile(r"\bvm_(?:read|write)_memory_[1248](?:_reversed)?\s*\(|\bvm_memset\s*\(")
for function, resolver in families.items():
    source = body(function)
    if raw.search(source):
        raise AssertionError(f"{function} retains a direct vm_* data access")
    if resolver not in source:
        raise AssertionError(f"{function} does not use {resolver}")

required = [
    "NsVmShadowUseEmu(g, msr, ea, width)",
    "ns_m18_natmem_emu_base + ea",
	"ppc_data_needs_canonical_dr1(pc(), regs().msr, ea, SZ, LD ? VM_DATA_READ : VM_DATA_WRITE)",
	"VmDataRealmClassify(request).kind",
	"pml_live_span_is_identity(ea, width)",
	"guest_dsi_live_execute(request)",
	"GuestDsiLiveOutcomeStatus::FaultPrepared",
	"guest_data_mmu_execute_composite_live(request)",
	"PPC_CANONICAL_COMPOSITE_REQUIRE_COMPLETED(composite, ea, zeroes)",
	"PPC_CANONICAL_COMPOSITE_REQUIRE_COMPLETED(composite, ea, no_store)",
	"Reservation identity remains the architectural EA",
	"regs().reserve_addr = ea",
	"NsVmShadowReservationMatches(regs().reserve_addr, ea)",
	"NsVmDirectRamContains(RAMBase, RAMSize, ea, width)",
	"NsVmDirectRamContains(ROMBase, ROM_SIZE, ea, width)",
	"NsVmDirectRamContains(0u, RAMBase, ea, width)",
	"MMIOBusClassifySpan(ea, width, span)",
	"MMIOBusReadResolvedStrict(&span, out)",
	"MMIOBusWriteResolvedStrict(&span, value)",
	"realm-classifier-fatal",
	"dcbz-mmio-overlap",
]
for needle in required:
    if needle not in text:
        raise AssertionError(f"missing fail-closed routing contract: {needle}")

resolver = body("ppc_data_shadow_address")
arena = resolver.find("NsVmArenaInstructionPc(instruction_pc)")
arena_data = resolver.find("NsVmForgeDataContains(ea, width)")
lowmem = resolver.find("NsVmEmuLowmemContains(ea, width)")
publication = resolver.find("ns_m18_vm_shadow_active_flag")
if min(arena, arena_data, lowmem, publication) < 0 or not arena < arena_data < lowmem < publication:
    raise AssertionError("interpreter EMU-owned realms must precede VM-shadow routing")
canonical = body("ppc_data_needs_canonical_dr1")
if "VmDataRealmClassify(request).kind" not in canonical:
    raise AssertionError("canonical DR1 predicate bypasses shared realm classifier")

# A canonical stwcx. DSI is restartable. The sealed outcome macro returns from
# the instruction on FaultPrepared, so CR0 and reservation consumption must be
# textually downstream of it; moving either earlier recreates a guest-visible
# partial instruction before the exception handler runs.
stwcx = body("execute_stwcx")
fault_gate = stwcx.find("PPC_CANONICAL_DR1_REQUIRE_COMPLETED")
reserve_commit = stwcx.find("regs().reserve_valid = 0", fault_gate)
cr_commit = stwcx.find("cr().clear(0)", fault_gate)
if min(fault_gate, reserve_commit, cr_commit) < 0 or not (
    fault_gate < reserve_commit < cr_commit
):
    raise AssertionError("stwcx DSI mutates reservation/CR0 before FaultPrepared")
if "QEMU's gen_conditional_store" not in stwcx:
    raise AssertionError("stwcx reservation-on-fault reference contract missing")

print(f"{Path(__file__).name}: PASS ({len(families)} interpreter families)")
sys.exit(0)
