#!/usr/bin/env python3
from pathlib import Path

source = (Path(__file__).parents[1] / "src/kpx_cpu/src/cpu/ppc/ppc-execute.cpp").read_text()
cpu_source = (Path(__file__).parents[1] / "src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp").read_text()
hook = "ppc_data_first_interp_shadow_scalar_load_receipt("
gate = '"NS_M18_FIRST_INTERP_SHADOW_SCALAR_LOAD"'
assert source.count(hook) == 2, "expected one definition and one scalar-read call"
assert cpu_source.count(gate) >= 2, "gate must both arm the ledger and activate block observers"

scalar = source[source.index("static inline bool ppc_data_arena_shadow_read("):
                source.index("static inline bool ppc_data_arena_shadow_write(")]
assert scalar.count(hook) == 1
assert "bytes[i] = *pointers[i]" in scalar
assert scalar.index("bytes[i] = *pointers[i]") < scalar.index(hook)

client_begin = "ns_vm_first_interp_shadow_scalar_load_client_begin("
generic = source[source.index("void powerpc_cpu::execute_loadstore(uint32 opcode)"):
                 source.index("void powerpc_cpu::execute_loadstore_multiple(uint32 opcode)")]
assert generic.count(client_begin) == 1, "generic scalar load must publish one client context"
assert "pc(), gpr(16), gpr(24), opcode" in generic
assert generic.index(client_begin) < generic.index("memory_helper<SZ, RX>::load(")
assert generic.index("memory_helper<SZ, RX>::load(") < generic.index(
    "ns_vm_first_interp_shadow_scalar_load_client_end()")

receipt = source[source.index("static inline void ppc_data_first_interp_shadow_scalar_load_receipt("):
                 source.index("static inline bool ppc_data_arena_shadow_ready_or_fatal(")]
assert receipt.index("NS_VM_FIRST_SCALAR_CLIENT_RAW_ONLY_HANDLER_MISMATCH") < receipt.index(
    ".claim(true"), "invalid exact-handler fetch must not consume the one-shot"
assert "receipt_one_shot_consumed=0" in receipt
assert "raw_r16=%08x raw_r24=%08x" in receipt
assert "dr_a0=%08x dr_r24_prefetch=%08x" in receipt
assert "NS_VM_FIRST_SCALAR_CLIENT_AUTHENTICATED" in receipt
assert "client_68k_opcode_view=natmem-emu-r24-minus-2" in receipt
assert "vm_read_memory_2" not in receipt, "receipt emission must not fetch client memory"
assert "ppc_exec_view=decoder-argument" in receipt
assert "bytes[i] = *pointers[i]" not in receipt, "logger must not reread consumed load bytes"

begin = source[source.index("static inline void ns_vm_first_interp_shadow_scalar_load_client_begin("):
               source.index("static inline void ns_vm_first_interp_shadow_scalar_load_client_end(")]
assert begin.index("NsVmFirstInterpShadowScalarCapture(") < begin.index(".valid = true")
assert "ns_m18_natmem_emu_base, RAMBase, RAMSize" in begin

excluded = source[source.index("static inline bool ppc_data_arena_shadow_write("):
                  source.index("static inline MMIOBusSpanClass ppc_data_mmio_span(")]
assert hook not in excluded, "stores/read_bytes must remain explicitly excluded"
print("vm first interpreter shadow scalar load source: exclusions PASS")
