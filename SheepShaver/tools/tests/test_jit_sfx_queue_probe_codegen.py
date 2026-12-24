#!/usr/bin/env python3
"""Static contracts for the relocation-safe inline SFX queue probe."""

from pathlib import Path


JIT_DIR = Path(__file__).parents[2] / "src/kpx_cpu/src/cpu/jit/aarch64"
SOURCE = JIT_DIR / "ppc-jit.cpp"
RA_SOURCE = JIT_DIR / "ppc-jit-ra.cpp"
ALU_SOURCE = JIT_DIR / "ppc-jit-alu.cpp"


def function_body(text: str, signature: str) -> str:
    start = text.index(signature)
    brace = text.index("{", start)
    depth = 0
    for pos in range(brace, len(text)):
        if text[pos] == "{":
            depth += 1
        elif text[pos] == "}":
            depth -= 1
            if depth == 0:
                return text[brace : pos + 1]
    raise AssertionError(f"unterminated function: {signature}")


def main() -> None:
    text = SOURCE.read_text()
    ra_text = RA_SOURCE.read_text()
    alu_text = ALU_SOURCE.read_text()
    emitter = function_body(
        ra_text, "void emit_sfx_queue_probe(JitCompilerState &jit, int value_reg, int r4_reg, int ea_reg)"
    )
    assert "a64_blr" not in emitter, "hot probe must not call C/native helpers"
    assert "ra_flush_all" not in emitter, "probe must not flush unrelated lazy state"
    assert "ra_materialize_gpr" not in emitter
    assert "PPCR_GPR" not in emitter
    assert all(reg in emitter for reg in ("value_reg", "r4_reg", "ea_reg"))
    assert "Publish last" in emitter

    process_emitter = function_body(ra_text, "void emit_sfx_process_probe(JitCompilerState &jit)")
    assert "a64_blr" not in process_emitter
    assert "ra_flush_all" not in process_emitter
    assert "s_sfx_process_probe_visits" in process_emitter

    addi = alu_text.index("case 14: /* addi / li */")
    addi_tail = alu_text[addi : addi + 1300]
    assert "jit_sfx_process_probe_matches_runtime(pc, op)" in addi_tail
    assert "emit_sfx_process_probe(jit);" in addi_tail

    lbzx = alu_text.index("case 87: /* lbzx rD,rA,rB */")
    tail = alu_text[lbzx : lbzx + 1300]
    assert "s_sfx_queue_probe_enabled &&" in tail
    assert "jit_sfx_queue_probe_matches_runtime(pc, op)" in tail
    assert "hR4 = ra_load(jit, 4);" in tail
    assert "emit_sfx_queue_probe(jit, RTMP1, hR4, RTMP0);" in tail

    poll = function_body(text, "void emit_entry_spcflags_poll(JitCompilerState &jit, uint32_t block_start_pc)")
    assert "if (s_sfx_queue_probe_enabled)" in poll
    assert "placeholder TBNZ Wtmp0, #6, return" in poll
    assert "(6u << 19)" in poll
    getter = function_body(
        ra_text, 'extern "C" int ppc_jit_aarch64_sfx_queue_get_latest('
    )
    assert "Called only after the capsule spcflag" in getter
    reset = function_body(
        ra_text, 'extern "C" void ppc_jit_aarch64_sfx_queue_reset_latest(void)'
    )
    assert all(f"s_sfx_queue_probe.{field} = 0;" in reset for field in
               ("visits", "captured", "r0", "r4", "ea"))
    print("jit-sfx-queue-probe-codegen: PASS")


if __name__ == "__main__":
    main()
