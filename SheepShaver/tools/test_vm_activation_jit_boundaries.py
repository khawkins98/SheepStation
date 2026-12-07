#!/usr/bin/env python3
"""SOURCE-SHAPE (structural) guard: A64 JIT VM-activation exact boundaries.

A green result certifies only that the boundary/chain-refusal seams are
still present in `ppc-jit.cpp` in the stated order. It does NOT certify
that any boundary is ever hit, that a chain is actually refused at run
time, or that the emitted code is correct -- only `make test-jit` can say
anything about that. See `ns_source_shape` and `docs/DIAGNOSTICS.md`,
"Source-shape (structural) tests".
"""

from ns_source_shape import banner, load, passed

NAME = "vm activation A64 exact boundaries"
SOURCE = load("src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit.cpp")
banner(NAME, SOURCE)

boundary = SOURCE.between("static inline bool jit_vm_activation_boundary(",
                          "static inline bool jit_chain_break_target(")
for pc in ("0x00f18640u", "0x00f18c28u", "0x00f18c2cu", "0x00f187bcu",
           "0x00f187c0u", "0x00f187c8u", "0x00f18800u", "0x00f18a74u",
           "0x00f18a78u", "0x00f18c30u"):
    boundary.require_count(pc, 1, "missing or duplicate admitted boundary")
boundary.forbid("0x6806da60",
                "arena callback belongs to uncached interpreter seam")
boundary.require("if (!jit_vm_activation_boundaries_armed)")
boundary.require("pc == sites[i]")
boundary.forbid("pc >=", "nearby PCs must not match")
boundary.forbid("pc <=", "nearby PCs must not match")

predicate = SOURCE.between("static inline bool jit_chain_break_target(",
                           'extern "C"')
predicate.require("jit_vm_activation_boundary(pc)")

# Incoming compile-time direct chains and deferred backpatches must both refuse
# these exact targets, independently of compilation order.
patch = SOURCE.between("static void patch_chain_sites(",
                       "static void jit_bc_invalidate_pc(")
patch.require_order("jit_chain_break_target(pc)", "*site->patch_loc =")

epilogue = SOURCE.between("static void emit_epilogue_with_pc(",
                          "static void emit_unchained_epilogue_with_pc(")
epilogue.require_order("jit_chain_break_target(next_pc)", "jit_bc_lookup(next_pc)")
epilogue.require_order("jit_chain_break_target(next_pc)",
                       "record_chain_site(next_pc, patch_loc)")

# A spanning block splits before fetching the target; a block dispatched at the
# target compiles one instruction, then returns through the dispatcher. Branch
# sites already emitted their own exit and must not receive a duplicate epilogue.
#
# ANCHOR NOTE (#1307): the per-word loop bound was renamed
# PPC_JIT_AARCH64_MAX_BLOCK_INSNS -> compile_insn_limit. The pre-#1307 form of
# this file still named the old bound, so it died with a bare
# `ValueError: substring not found` and had been RED on main for that reason --
# an unread red, not a caught regression. The anchor below is the same loop.
compile_body = SOURCE.after("bool ppc_jit_aarch64_compile(")
loop = compile_body.index("for (int i = 0; i < compile_insn_limit; i++)")
split = compile_body.index("n_compiled > 0 && jit_chain_break_target(cur_pc)", loop)
fetch = compile_body.index("jit_fetch_ptr(cur_pc, ram, ramsize)", loop)
assert split < fetch, "spanning block must split before fetching the admitted target"
single = compile_body.index("jit_chain_break_target(pc) && n_compiled == 1", split)
assert "!compile_one_exits" in compile_body.norm[single:single + 160], (
    "a block starting at an admitted target must not receive a duplicate epilogue")

# Post-shadow execution uses the separate immediate-use canonical compiler. It
# must stop a spanning block before probing the admitted target, and keep a block
# that starts there to one word. Canonical policy already forbids direct chains,
# deferred chain registration, and publication; retain those stronger invariants.
canonical = SOURCE.between("ppc_jit_aarch64_compile_canonical(",
                           "#endif /* SHEEPSHAVER")
entry = canonical.index("const bool activation_exact_entry =")
single = canonical.index("activation_exact_entry && n_compiled == 1", entry)
successor = canonical.index("jit_vm_activation_boundary(cur_pc)", single)
probe = canonical.index("guest_instruction_jit_live_probe(session, cur_pc, &op)",
                        successor)
assert single < successor < probe, (
    "canonical compiler must stop a spanning block before probing the target")
assert "!all_paths_exit" in canonical.norm[single:single + 120]
assert "PpcJitAarch64CanonicalCompileStatus::AuthenticatedPrefix" in \
    canonical.norm[successor:probe]
canonical.require("false, /* allow_chaining */")
canonical.require("false, /* allow_publication */")
canonical.require("result.block.chain_code = NULL")
canonical.forbid("jit_bc_insert(")

passed(NAME)
