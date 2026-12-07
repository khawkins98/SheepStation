#!/usr/bin/env python3
"""Source contract for the TraceDB generation ABI and its build dependency."""

from pathlib import Path
import re


ROOT = Path(__file__).resolve().parents[1]
TRACE_HEADER = ROOT / "src/kpx_cpu/src/cpu/jit/aarch64/arena_tracedb.h"
MAKEFILES = (ROOT / "src/Unix/Makefile.in", ROOT / "src/Unix/Makefile")
DEPENDENCY = "$(OBJ_DIR)/ppc-jit.o: $(kpxsrcdir)/cpu/jit/aarch64/arena_tracedb.h"


def function_body(source: str, name: str, next_name: str) -> str:
    start = source.index(f'extern "C" bool {name}')
    end = source.index(f'extern "C" bool {next_name}', start)
    return source[start:end]


source = TRACE_HEADER.read_text()
status = function_body(source, "ppc_jit_tracedb_status", "ppc_jit_tracedb_reset_window")
reset = function_body(source, "ppc_jit_tracedb_reset_window", "ppc_jit_tracedb_match")

assert re.search(
    r"ppc_jit_tracedb_status\(uint64_t \*head, uint64_t \*capacity,\s*"
    r"uint64_t \*overflow, uint64_t \*generation\)",
    status,
), "TraceDB status must retain generation as ABI argument four"
assert "if (generation)" in status
assert "*generation = __atomic_load_n(&s_arena_generation, __ATOMIC_RELAXED);" in status
assert "__atomic_store_n(&s_arena_overflow, 0u, __ATOMIC_RELAXED);" in reset
assert "__atomic_add_fetch(&s_arena_generation, 1u, __ATOMIC_RELAXED);" in reset

for makefile in MAKEFILES:
    text = makefile.read_text()
    assert text.count(DEPENDENCY) == 1, f"{makefile.name}: missing durable TraceDB dependency"
    dyngen_rule = text.index("$(OBJ_DIR)/sheepshaver_glue.o $(OBJ_DIR)/ppc-cpu.o")
    conditional_end = text.index("\nendif", dyngen_rule)
    dependency_at = text.index(DEPENDENCY)
    assert dependency_at > conditional_end, (
        f"{makefile.name}: TraceDB dependency must remain outside USE_DYNGEN for arm64"
    )

print("PASS: TraceDB generation ABI/reset and ppc-jit header dependency")
